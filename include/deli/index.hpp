#pragma once
// SingleStore-Cost core extracted from BasicLocalBoundedCompactQueryOverlay.
// Fusion, ALEX replicas, baselines and experiment orchestration are excluded.
#include "types.hpp"
#include "projection.hpp"
#include "predicate.hpp"
namespace deli {
struct LocalBoundedOverlayBlock {
  std::uint64_t block_id = 0;
  std::vector<ObjectId> compact_ids;
  std::vector<ObjectId> delta_ids;
  double min_zmin = std::numeric_limits<double>::infinity();
  double max_zmin = -std::numeric_limits<double>::infinity();
  double max_zmax = -std::numeric_limits<double>::infinity();
  geos::geom::Envelope mbr;
  std::size_t live_count = 0;
  std::size_t live_delta_count = 0;
  std::size_t dead_count = 0;
  bool stale = false;
  double query_hits_ema = 0.0;
  double insert_hits_ema = 0.0;
  double delete_hits_ema = 0.0;
  double beta = 0.25;
  double tau = 0.25;
  std::uint64_t last_stats_op = 0;
  std::uint64_t last_compact_op = 0;
};

enum class ConservativePredicateKind {
  QueryRectangleContainsObjectEnvelope,
};

struct ConservativePredicatePlanItem {
  ConservativePredicateKind kind;
  double cost = 1.0;
  double decision_probability = 0.0;

  double score() const {
    return decision_probability / std::max(cost, 1e-12);
  }
};

template <typename Metadata>
class BasicLocalBoundedCompactQueryOverlay {
 public:
  BasicLocalBoundedCompactQueryOverlay(const Options& options,
                                  const std::vector<GeometryPtr>& geometries,
                                  const Metadata& metadata,
                                  bool cost_driven = false,
                                  const std::vector<QueryCase>* calibration_queries =
                                      nullptr)
      : options_(options),
        geometries_(geometries),
        metadata_(metadata),
        calibration_queries_(calibration_queries),
        cost_driven_(cost_driven) {
    if (options_.block_size == 0 ||
        (options_.runtime_budget && options_.runtime_budget_window_ops == 0) ||
        metadata_.size() != geometries_.size()) {
      throw std::invalid_argument("Invalid block/window size or store cardinality");
    }
    live_.assign(geometries.size(), 0);
    in_delta_.assign(geometries.size(), 0);
    object_to_block_.assign(geometries.size(), nullptr);
    local_delta_bound_ = options_.local_delta_bound == 0
                             ? std::max<std::size_t>(64, options_.block_size / 4)
                             : options_.local_delta_bound;
    runtime_budget_target_beta_ = default_beta();
    runtime_budget_target_tau_ = default_tau();
    if (cost_driven_ && options_.runtime_budget) {
      runtime_window_.resize(options_.runtime_budget_window_ops);
    }
    refresh_conservative_predicate_plan(std::vector<ObjectId>());
  }

  void bulk_load(const std::vector<ObjectId>& object_ids) {
    std::vector<ObjectId> ids;
    ids.reserve(object_ids.size());
    for (ObjectId oid : object_ids) {
      if (oid >= geometries_.size()) {
        continue;
      }
      ids.push_back(oid);
      live_[oid] = 1;
    }
    std::sort(ids.begin(), ids.end(), ObjectIdLess(metadata_));
    refresh_conservative_predicate_plan(ids);

    if (should_use_adaptive_partition(ids)) {
      bulk_load_adaptive_partition(ids);
      return;
    }

    for (std::size_t begin = 0; begin < ids.size();
         begin += options_.block_size) {
      create_compact_block(ids, begin,
                           std::min(begin + options_.block_size, ids.size()));
    }
  }

  bool insert(ObjectId oid) {
    if (oid >= geometries_.size() || live_[oid]) {
      return false;
    }
    ++operation_clock_;
    ++insert_ops_;
    record_runtime_operation('i');
    LocalBoundedOverlayBlock* block = find_block_for_zmin(metadata_[oid].zmin);
    if (block == nullptr) {
      block = create_empty_block();
    }
    observe_insert_hit(block);
    block->delta_ids.push_back(oid);
    live_[oid] = 1;
    in_delta_[oid] = 1;
    object_to_block_[oid] = block;
    expand_summary_on_insert(block, metadata_[oid]);
    ++block->live_delta_count;
    if (should_compact_after_insert(*block)) {
      compact_block(block);
    }
    return true;
  }

  bool erase(ObjectId oid) {
    if (oid >= geometries_.size() || !live_[oid]) {
      return false;
    }
    ++operation_clock_;
    ++delete_ops_;
    record_runtime_operation('d');
    LocalBoundedOverlayBlock* block = object_to_block_[oid];
    const GeometryMeta& meta = metadata_[oid];
    const bool summary_critical =
        block != nullptr && is_summary_critical(*block, meta);
    if (block != nullptr) {
      observe_delete_hit(block);
    }
    live_[oid] = 0;
    object_to_block_[oid] = nullptr;
    if (oid < in_delta_.size() && in_delta_[oid]) {
      in_delta_[oid] = 0;
      if (block != nullptr && block->live_delta_count > 0) {
        --block->live_delta_count;
      }
    }
    if (block != nullptr) {
      if (block->live_count > 0) {
        --block->live_count;
      }
      ++block->dead_count;
      block->stale = true;
      if (should_compact_after_delete(*block)) {
        compact_block(block);
      } else if (summary_critical && !options_.defer_delete_summary_refresh) {
        refresh_block_summary(block);
      }
    }
    return true;
  }

  SimpleQueryResult query(const QueryCase& query_case) {
    return query_impl<true>(query_case);
  }

  SimpleQueryResult query_probe(const QueryCase& query_case) {
    return query_impl<false>(query_case);
  }

 private:
  template <bool TrackWorkload>
  SimpleQueryResult query_impl(const QueryCase& query_case) {

    auto start = std::chrono::high_resolution_clock::now();
    SimpleQueryResult result;
    if (TrackWorkload) {
      ++operation_clock_;
      ++query_ops_;
      record_runtime_operation('q');
    }

    double query_zmin = 0.0;
    double query_zmax = 0.0;
    curve_shape_projection(query_case.geometry, "z", options_.cell_xmin,
                           options_.cell_ymin, options_.cell_size,
                           options_.cell_size, query_zmin, query_zmax);
    const geos::geom::Envelope query_envelope =
        *query_case.geometry->getEnvelopeInternal();

    for (LocalBoundedOverlayBlock* block : directory_) {
      ++result.block_checks;
      if (block->live_count == 0) {
        continue;
      }
      if (block->min_zmin > query_zmax) {
        break;
      }
      if (block->max_zmax < query_zmin) {
        continue;
      }
      if (!envelopes_intersect(block->mbr, query_envelope)) {
        continue;
      }
      ++result.visited_blocks;
      if (TrackWorkload) {
        observe_query_hit(block);
      }
      query_compact_ids(*block, query_case, query_zmin, query_zmax,
                        query_envelope, result);
      query_delta_ids(*block, query_case, query_zmin, query_zmax,
                      query_envelope, result);
    }

    auto end = std::chrono::high_resolution_clock::now();
    result.query_ns = ns_count(end - start);
    return result;
  }

 public:

  bool validate_index(std::string* message = nullptr) const {
    auto fail = [&](const std::string& reason) {
      if (message != nullptr) {
        *message = reason;
      }
      return false;
    };

    std::size_t seen_live = 0;
    double previous_max_zmin = -std::numeric_limits<double>::infinity();
    bool have_previous_live_block = false;
    double previous_live_min_zmin = -std::numeric_limits<double>::infinity();
    for (const LocalBoundedOverlayBlock* block : directory_) {
      if (previous_max_zmin > block->min_zmin) {
        return fail("local bounded directory routing bounds overlap out of order");
      }
      previous_max_zmin = block->max_zmin;
      for (std::size_t i = 1; i < block->compact_ids.size(); ++i) {
        if (ObjectIdLess(metadata_)(block->compact_ids[i],
                                    block->compact_ids[i - 1])) {
          return fail("local bounded compact ids are not sorted by zmin");
        }
      }

      bool has_live = false;
      std::size_t true_live = 0;
      std::size_t true_delta_live = 0;
      double true_min_zmin = std::numeric_limits<double>::infinity();
      double true_max_zmax = -std::numeric_limits<double>::infinity();
      geos::geom::Envelope true_mbr;

      auto visit_id = [&](ObjectId oid, bool expect_delta) -> bool {
        if (oid >= live_.size()) {
          return fail("local bounded overlay object id out of range");
        }
        if (!live_[oid]) {
          return true;
        }
        if (object_to_block_[oid] != block) {
          return fail("local bounded object points to a different block");
        }
        if (expect_delta && !in_delta_[oid]) {
          return fail("local bounded delta object is not marked as delta");
        }
        if (!expect_delta && in_delta_[oid]) {
          return fail("local bounded compact object is marked as delta");
        }
        const GeometryMeta& meta = metadata_[oid];
        ++true_live;
        ++seen_live;
        if (expect_delta) {
          ++true_delta_live;
        }
        true_min_zmin = std::min(true_min_zmin, meta.zmin);
        true_max_zmax = std::max(true_max_zmax, meta.zmax);
        if (!has_live) {
          true_mbr = meta.envelope;
          has_live = true;
        } else {
          true_mbr.expandToInclude(&meta.envelope);
        }
        return true;
      };

      for (ObjectId oid : block->compact_ids) {
        if (!visit_id(oid, false)) {
          return false;
        }
      }
      for (ObjectId oid : block->delta_ids) {
        if (!visit_id(oid, true)) {
          return false;
        }
      }

      if (block->live_count != true_live) {
        return fail("local bounded live_count mismatch");
      }
      if (block->live_delta_count != true_delta_live) {
        return fail("local bounded live_delta_count mismatch");
      }
      if (true_live == 0) {
        continue;
      }
      if (have_previous_live_block &&
          block->min_zmin + 1e-9 < previous_live_min_zmin) {
        return fail("local bounded directory is not sorted by min_zmin");
      }
      previous_live_min_zmin = block->min_zmin;
      have_previous_live_block = true;
      const double eps = 1e-9;
      if (block->max_zmax + eps < true_max_zmax) {
        return fail("local bounded max_zmax is not conservative");
      }
      if (block->min_zmin - eps > true_min_zmin) {
        return fail("local bounded min_zmin is not conservative");
      }
      if (!envelope_contains(block->mbr, true_mbr)) {
        return fail("local bounded MBR is not conservative");
      }
    }

    if (seen_live != live_count()) {
      return fail("local bounded overlay live object count mismatch");
    }
    return true;
  }

  std::size_t live_count() const {
    return static_cast<std::size_t>(
        std::count(live_.begin(), live_.end(), static_cast<char>(1)));
  }
  std::size_t block_count() const { return directory_.size(); }
  std::size_t stale_block_count() const {
    std::size_t count = 0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      if (block->stale || block->live_delta_count > 0) {
        ++count;
      }
    }
    return count;
  }
  std::size_t summary_rebuild_count() const { return summary_rebuild_count_; }
  long long summary_rebuild_ns() const { return summary_rebuild_ns_; }
  std::size_t block_split_count() const { return block_split_count_; }
  std::size_t local_compaction_count() const { return local_compaction_count_; }
  long long local_compaction_ns() const { return local_compaction_ns_; }
  std::size_t local_delta_bound() const { return local_delta_bound_; }
  std::size_t delete_compact_bound() const { return delete_compact_bound_; }
  double runtime_budget_target_beta() const {
    return runtime_budget_target_beta_;
  }
  double runtime_budget_target_tau() const {
    return runtime_budget_target_tau_;
  }
  std::size_t runtime_budget_refresh_count() const {
    return runtime_budget_refresh_count_;
  }
  std::size_t runtime_budget_change_count() const {
    return runtime_budget_change_count_;
  }
  double avg_beta() const {
    if (directory_.empty()) {
      return 0.0;
    }
    double total = 0.0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      total += block->beta;
    }
    return total / static_cast<double>(directory_.size());
  }
  double avg_tau() const {
    if (directory_.empty()) {
      return 0.0;
    }
    double total = 0.0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      total += block->tau;
    }
    return total / static_cast<double>(directory_.size());
  }
  double avg_adaptive_delta_bound() const {
    if (directory_.empty()) {
      return 0.0;
    }
    std::size_t total = 0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      total += adaptive_delta_threshold(*block);
    }
    return static_cast<double>(total) / static_cast<double>(directory_.size());
  }
  double avg_adaptive_delete_bound() const {
    if (directory_.empty()) {
      return 0.0;
    }
    std::size_t total = 0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      total += adaptive_delete_threshold(*block);
    }
    return static_cast<double>(total) / static_cast<double>(directory_.size());
  }
  std::size_t max_local_delta_size() const {
    std::size_t value = 0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      value = std::max(value, block->live_delta_count);
    }
    return value;
  }
  double avg_local_delta_size() const {
    if (directory_.empty()) {
      return 0.0;
    }
    std::size_t total = 0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      total += block->live_delta_count;
    }
    return static_cast<double>(total) /
           static_cast<double>(directory_.size());
  }
  std::size_t blocks_with_delta() const {
    std::size_t count = 0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      if (block->live_delta_count > 0) {
        ++count;
      }
    }
    return count;
  }
  double tombstone_ratio() const {
    std::size_t live = 0;
    std::size_t dead = 0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      live += block->live_count;
      dead += block->dead_count;
    }
    const std::size_t denom = live + dead;
    return denom == 0 ? 0.0 : static_cast<double>(dead) /
                                static_cast<double>(denom);
  }

  std::size_t live_delta_ids() const {
    std::size_t total = 0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      total += block->live_delta_count;
    }
    return total;
  }

  std::size_t dead_slots() const {
    std::size_t total = 0;
    for (const LocalBoundedOverlayBlock* block : directory_) {
      total += block->dead_count;
    }
    return total;
  }




 private:
  struct ObjectIdLess {
    explicit ObjectIdLess(const Metadata& metadata)
        : metadata(metadata) {}

    bool operator()(ObjectId lhs, ObjectId rhs) const {
      const auto& a = metadata_interval(metadata, lhs);
      const auto& b = metadata_interval(metadata, rhs);
      if (a.zmin != b.zmin) {
        return a.zmin < b.zmin;
      }
      return lhs < rhs;
    }

    const Metadata& metadata;
  };

  struct PartitionQueryFeature {
    double zmin = 0.0;
    double zmax = 0.0;
    geos::geom::Envelope envelope;
  };

  struct PartitionSegmentSummary {
    double min_zmin = std::numeric_limits<double>::infinity();
    double max_zmin = -std::numeric_limits<double>::infinity();
    double max_zmax = -std::numeric_limits<double>::infinity();
    geos::geom::Envelope mbr;
    bool has_object = false;
  };

  bool should_use_adaptive_partition(const std::vector<ObjectId>& ids) const {
    return cost_driven_ && options_.cost_adaptive_partition &&
           calibration_queries_ != nullptr && !calibration_queries_->empty() &&
           ids.size() > options_.block_size;
  }

  std::size_t adaptive_partition_min_block_size() const {
    if (options_.cost_partition_min_block_size > 0) {
      return options_.cost_partition_min_block_size;
    }
    return std::max<std::size_t>(64, options_.block_size / 2);
  }

  std::size_t adaptive_partition_max_block_size() const {
    if (options_.cost_partition_max_block_size > 0) {
      return options_.cost_partition_max_block_size;
    }
    return std::max<std::size_t>(options_.block_size, options_.block_size * 2);
  }

  std::size_t adaptive_partition_step() const {
    if (options_.cost_partition_step > 0) {
      return options_.cost_partition_step;
    }
    return std::max<std::size_t>(32, options_.block_size / 8);
  }

  LocalBoundedOverlayBlock* create_compact_block(
      const std::vector<ObjectId>& ids, std::size_t begin, std::size_t end) {
    std::unique_ptr<LocalBoundedOverlayBlock> block(
        new LocalBoundedOverlayBlock());
    block->block_id = next_block_id_++;
    block->beta = options_.runtime_budget ? runtime_budget_target_beta_
                                          : default_beta();
    block->tau = options_.runtime_budget ? runtime_budget_target_tau_
                                         : default_tau();
    block->last_stats_op = operation_clock_;
    block->last_compact_op = operation_clock_;
    block->compact_ids.assign(ids.begin() + begin, ids.begin() + end);
    LocalBoundedOverlayBlock* block_ptr = block.get();
    owned_blocks_.push_back(std::move(block));
    directory_.push_back(block_ptr);
    rebuild_block_summary(block_ptr, false);
    return block_ptr;
  }

  std::vector<PartitionQueryFeature> build_partition_query_features() const {
    std::vector<PartitionQueryFeature> features;
    if (calibration_queries_ == nullptr || calibration_queries_->empty()) {
      return features;
    }
    const std::size_t sample_count = std::min(
        options_.cost_partition_query_sample, calibration_queries_->size());
    const std::size_t stride = std::max<std::size_t>(
        1, calibration_queries_->size() / std::max<std::size_t>(1, sample_count));
    features.reserve(sample_count);
    for (std::size_t i = 0; i < calibration_queries_->size() &&
                            features.size() < sample_count;
         i += stride) {
      const QueryCase& query = (*calibration_queries_)[i];
      PartitionQueryFeature feature;
      curve_shape_projection(query.geometry, "z", options_.cell_xmin,
                             options_.cell_ymin, options_.cell_size,
                             options_.cell_size, feature.zmin, feature.zmax);
      feature.envelope = *query.geometry->getEnvelopeInternal();
      features.push_back(feature);
    }
    return features;
  }

  PartitionSegmentSummary summarize_partition_segment(
      const std::vector<ObjectId>& ids, std::size_t begin,
      std::size_t end) const {
    PartitionSegmentSummary summary;
    for (std::size_t i = begin; i < end; ++i) {
      const GeometryMeta& meta = metadata_[ids[i]];
      summary.min_zmin = std::min(summary.min_zmin, meta.zmin);
      summary.max_zmin = std::max(summary.max_zmin, meta.zmin);
      summary.max_zmax = std::max(summary.max_zmax, meta.zmax);
      if (!summary.has_object) {
        summary.mbr = meta.envelope;
        summary.has_object = true;
      } else {
        summary.mbr.expandToInclude(&meta.envelope);
      }
    }
    return summary;
  }

  bool partition_segment_may_match(
      const PartitionSegmentSummary& segment,
      const PartitionQueryFeature& query) const {
    if (!segment.has_object) {
      return false;
    }
    if (segment.min_zmin > query.zmax) {
      return false;
    }
    if (segment.max_zmax < query.zmin) {
      return false;
    }
    return envelopes_intersect(segment.mbr, query.envelope);
  }

  bool query_rectangle_contains_object_envelope(
      const geos::geom::Envelope& query_envelope,
      const geos::geom::Envelope& object_envelope) const {
    return rectangle_query_contains_candidate_envelope(
        options_, query_envelope, object_envelope);
  }

  double estimate_query_rectangle_contains_probability(
      const std::vector<ObjectId>& ids) const {
    if (!options_.predicate_shortcuts || calibration_queries_ == nullptr ||
        calibration_queries_->empty() || ids.empty()) {
      return 1.0;
    }

    const std::size_t query_sample =
        std::min<std::size_t>(calibration_queries_->size(), 64);
    const std::size_t object_sample = std::min<std::size_t>(ids.size(), 4096);
    const std::size_t object_stride =
        std::max<std::size_t>(1, ids.size() / object_sample);
    std::size_t mbr_candidates = 0;
    std::size_t shortcut_decisions = 0;
    for (std::size_t qi = 0; qi < query_sample; ++qi) {
      const geos::geom::Envelope& query_envelope =
          *(*calibration_queries_)[qi].geometry->getEnvelopeInternal();
      std::size_t sampled = 0;
      for (std::size_t pos = 0; pos < ids.size() && sampled < object_sample;
           pos += object_stride, ++sampled) {
        const GeometryMeta& meta = metadata_[ids[pos]];
        if (!envelopes_intersect(meta.envelope, query_envelope)) {
          continue;
        }
        ++mbr_candidates;
        if (envelope_contains(query_envelope, meta.envelope)) {
          ++shortcut_decisions;
        }
      }
    }
    if (mbr_candidates == 0) {
      return 0.0;
    }
    return static_cast<double>(shortcut_decisions) /
           static_cast<double>(mbr_candidates);
  }

  void refresh_conservative_predicate_plan(
      const std::vector<ObjectId>& ids) {
    conservative_predicate_plan_.clear();
    if (options_.predicate_shortcuts) {
      conservative_predicate_plan_.push_back(ConservativePredicatePlanItem{
          ConservativePredicateKind::QueryRectangleContainsObjectEnvelope,
          options_.cost_predicate_shortcut,
          estimate_query_rectangle_contains_probability(ids)});
    }
    std::sort(conservative_predicate_plan_.begin(),
              conservative_predicate_plan_.end(),
              [](const ConservativePredicatePlanItem& lhs,
                 const ConservativePredicatePlanItem& rhs) {
                if (lhs.score() != rhs.score()) {
                  return lhs.score() > rhs.score();
                }
                return lhs.cost < rhs.cost;
              });
  }

  void apply_conservative_predicate_layer(
      const QueryCase& query_case,
      const geos::geom::Envelope& query_envelope, const GeometryMeta& meta,
      ObjectId oid, SimpleQueryResult& result) const {
    if (!query_case.geometry->isRectangle()) {
      if (timed_geos_intersects(query_case.geometry, geometries_[oid].get(),
                                result.exact_calls, result.geos_exact_ns)) {
        result.answers.insert(oid);
      }
      return;
    }
    for (const ConservativePredicatePlanItem& item :
         conservative_predicate_plan_) {
      switch (item.kind) {
        case ConservativePredicateKind::QueryRectangleContainsObjectEnvelope:
          if (query_rectangle_contains_object_envelope(query_envelope,
                                                       meta.envelope)) {
            ++result.predicate_shortcuts;
            ++result.envelope_shortcuts;
            result.answers.insert(oid);
            return;
          }
          break;
      }
    }

    if (account_rectangle_shortcut(
            rectangle_query_candidate_shortcut(
                options_, options_.predicate_shortcuts, query_envelope,
                meta.envelope, geometries_[oid].get()),
            result.predicate_shortcuts, result.envelope_shortcuts,
            result.representative_point_shortcuts)) {
      result.answers.insert(oid);
      return;
    }

    if (timed_geos_intersects(query_case.geometry, geometries_[oid].get(),
                              result.exact_calls,
                              result.geos_exact_ns)) {
      result.answers.insert(oid);
    }
  }

  double adaptive_partition_segment_cost(
      const std::vector<ObjectId>& ids, std::size_t begin, std::size_t end,
      const std::vector<PartitionQueryFeature>& queries) const {
    const std::size_t count = end - begin;
    if (count == 0) {
      return std::numeric_limits<double>::infinity();
    }
    const PartitionSegmentSummary segment =
        summarize_partition_segment(ids, begin, end);
    // A block-summary check only compares a few scalar bounds and one MBR; it
    // is much cheaper than scanning an object entry. Scale it below one record
    // scan so the DP does not over-merge blocks just to reduce metadata checks.
    const double summary_check_unit_cost =
        options_.cost_scan_per_entry /
        std::sqrt(static_cast<double>(
            std::max<std::size_t>(1, options_.block_size)));
    const double block_check_cost =
        static_cast<double>(std::max<std::size_t>(1, queries.size())) *
        summary_check_unit_cost;
    double hit_count = 0.0;
    double scanned_records = 0.0;
    double mbr_candidates = 0.0;
    double predicate_shortcuts = 0.0;
    double exact_calls = 0.0;
    for (const PartitionQueryFeature& query : queries) {
      if (partition_segment_may_match(segment, query)) {
        hit_count += 1.0;
        auto scan_end = std::upper_bound(
            ids.begin() + static_cast<std::ptrdiff_t>(begin),
            ids.begin() + static_cast<std::ptrdiff_t>(end), query.zmax,
            [&](double value, ObjectId oid) {
              return value < metadata_interval(metadata_, oid).zmin;
            });
        scanned_records += static_cast<double>(
            scan_end - (ids.begin() + static_cast<std::ptrdiff_t>(begin)));
        const std::size_t prefix_count = static_cast<std::size_t>(
            scan_end - (ids.begin() + static_cast<std::ptrdiff_t>(begin)));
        if (prefix_count == 0) {
          continue;
        }
        const std::size_t sample_limit = 64;
        const std::size_t stride =
            std::max<std::size_t>(1, (prefix_count + sample_limit - 1) /
                                         sample_limit);
        std::size_t sampled = 0;
        std::size_t sampled_mbr = 0;
        std::size_t sampled_shortcuts = 0;
        std::size_t sampled_exact = 0;
        for (std::size_t offset = 0; offset < prefix_count; offset += stride) {
          const GeometryMeta& meta = metadata_[ids[begin + offset]];
          ++sampled;
          if (meta.zmax < query.zmin) {
            continue;
          }
          if (!envelopes_intersect(meta.envelope, query.envelope)) {
            continue;
          }
          ++sampled_mbr;
          if (query_rectangle_contains_object_envelope(query.envelope,
                                                       meta.envelope)) {
            ++sampled_shortcuts;
          } else {
            ++sampled_exact;
          }
        }
        if (sampled > 0) {
          const double scale =
              static_cast<double>(prefix_count) /
              static_cast<double>(sampled);
          mbr_candidates += static_cast<double>(sampled_mbr) * scale;
          predicate_shortcuts +=
              static_cast<double>(sampled_shortcuts) * scale;
          exact_calls += static_cast<double>(sampled_exact) * scale;
        }
      }
    }
    const double scan_cost =
        scanned_records * options_.cost_scan_per_entry;
    const double predicate_cost =
        mbr_candidates * options_.cost_mbr_per_candidate +
        predicate_shortcuts * options_.cost_predicate_shortcut +
        exact_calls * options_.cost_exact_per_call;
    const double expected_dirty_entries =
        (default_beta() + default_tau()) * static_cast<double>(count);
    const double dirty_query_cost =
        hit_count * expected_dirty_entries * options_.cost_scan_per_entry *
        (options_.mixed_insert_ratio + options_.mixed_delete_ratio) *
        options_.cost_dirty_query_penalty;
    const double maintenance_cost =
        (options_.mixed_insert_ratio + options_.mixed_delete_ratio) *
        options_.cost_compact_per_entry * std::sqrt(static_cast<double>(count));
    return block_check_cost + scan_cost + predicate_cost + dirty_query_cost +
           maintenance_cost;
  }

  void bulk_load_adaptive_partition(const std::vector<ObjectId>& ids) {
    const std::vector<PartitionQueryFeature> queries =
        build_partition_query_features();
    if (queries.empty()) {
      for (std::size_t begin = 0; begin < ids.size();
           begin += options_.block_size) {
        create_compact_block(
            ids, begin, std::min(begin + options_.block_size, ids.size()));
      }
      return;
    }

    const std::size_t min_block = adaptive_partition_min_block_size();
    const std::size_t max_block =
        std::max(min_block, adaptive_partition_max_block_size());
    const std::size_t step =
        std::min(std::max<std::size_t>(1, adaptive_partition_step()),
                 min_block);

    std::vector<std::size_t> positions;
    positions.push_back(0);
    for (std::size_t pos = step; pos < ids.size(); pos += step) {
      positions.push_back(pos);
    }
    if (positions.back() != ids.size()) {
      positions.push_back(ids.size());
    }

    const double infinity = std::numeric_limits<double>::infinity();
    std::vector<double> dp(positions.size(), infinity);
    std::vector<std::size_t> parent(positions.size(),
                                    std::numeric_limits<std::size_t>::max());
    dp[0] = 0.0;

    for (std::size_t j = 1; j < positions.size(); ++j) {
      const std::size_t end = positions[j];
      for (std::size_t i = j; i-- > 0;) {
        const std::size_t begin = positions[i];
        const std::size_t size = end - begin;
        if (size == 0) {
          continue;
        }
        if (size > max_block) {
          break;
        }
        if (end != ids.size() && size < min_block) {
          continue;
        }
        if (!std::isfinite(dp[i])) {
          continue;
        }
        double cost = adaptive_partition_segment_cost(ids, begin, end, queries);
        if (end == ids.size() && size < min_block && begin > 0) {
          cost *= 4.0;
        }
        const double candidate = dp[i] + cost;
        if (candidate < dp[j]) {
          dp[j] = candidate;
          parent[j] = i;
        }
      }
    }

    if (!std::isfinite(dp.back())) {
      for (std::size_t begin = 0; begin < ids.size();
           begin += options_.block_size) {
        create_compact_block(
            ids, begin, std::min(begin + options_.block_size, ids.size()));
      }
      return;
    }

    std::vector<std::pair<std::size_t, std::size_t>> segments;
    for (std::size_t cursor = positions.size() - 1; cursor > 0;) {
      const std::size_t prev = parent[cursor];
      if (prev == std::numeric_limits<std::size_t>::max()) {
        segments.clear();
        break;
      }
      segments.emplace_back(positions[prev], positions[cursor]);
      cursor = prev;
    }
    if (segments.empty()) {
      for (std::size_t begin = 0; begin < ids.size();
           begin += options_.block_size) {
        create_compact_block(
            ids, begin, std::min(begin + options_.block_size, ids.size()));
      }
      return;
    }
    std::reverse(segments.begin(), segments.end());
    for (const auto& segment : segments) {
      create_compact_block(ids, segment.first, segment.second);
    }
  }

  LocalBoundedOverlayBlock* create_empty_block() {
    std::unique_ptr<LocalBoundedOverlayBlock> block(
        new LocalBoundedOverlayBlock());
    block->block_id = next_block_id_++;
    block->beta = options_.runtime_budget ? runtime_budget_target_beta_
                                          : default_beta();
    block->tau = options_.runtime_budget ? runtime_budget_target_tau_
                                         : default_tau();
    block->last_stats_op = operation_clock_;
    block->last_compact_op = operation_clock_;
    LocalBoundedOverlayBlock* block_ptr = block.get();
    owned_blocks_.push_back(std::move(block));
    directory_.push_back(block_ptr);
    return block_ptr;
  }

  LocalBoundedOverlayBlock* find_block_for_zmin(double zmin) const {
    if (directory_.empty()) {
      return nullptr;
    }
    auto it = std::lower_bound(
        directory_.begin(), directory_.end(), zmin,
        [](const LocalBoundedOverlayBlock* block, double value) {
          return block->max_zmin < value;
        });
    if (it == directory_.end()) {
      return directory_.back();
    }
    return *it;
  }

  void expand_summary_on_insert(LocalBoundedOverlayBlock* block,
                                const GeometryMeta& meta) {
    if (block->live_count == 0) {
      block->min_zmin = meta.zmin;
      block->max_zmin = meta.zmin;
      block->max_zmax = meta.zmax;
      block->mbr = meta.envelope;
    } else {
      block->min_zmin = std::min(block->min_zmin, meta.zmin);
      block->max_zmin = std::max(block->max_zmin, meta.zmin);
      block->max_zmax = std::max(block->max_zmax, meta.zmax);
      block->mbr.expandToInclude(&meta.envelope);
    }
    ++block->live_count;
  }

  std::size_t delete_compact_threshold_count() const {
    if (options_.delete_compact_fraction <= 0.0) {
      return 0;
    }
    return std::max<std::size_t>(
        1, static_cast<std::size_t>(
               std::ceil(options_.delete_compact_fraction *
                         static_cast<double>(options_.block_size))));
  }

  double clamp_value(double value, double low, double high) const {
    return std::max(low, std::min(value, high));
  }

  double base_beta() const {
    return local_delta_bound_ == 0
               ? 0.25
               : static_cast<double>(local_delta_bound_) /
                     static_cast<double>(
                         std::max<std::size_t>(1, options_.block_size));
  }

  double base_tau() const { return options_.delete_compact_fraction; }

  double workload_multiplier(double update_query_ratio) const {
    const double eps = 1e-9;
    const double balanced_ratio = 0.15 / 0.70;
    const double normalized = update_query_ratio / std::max(balanced_ratio, eps);
    return std::pow(std::max(1.0, normalized), 0.25);
  }

  double default_beta() const {
    if (!cost_driven_) {
      return base_beta();
    }
    const double query_ratio = std::max(options_.mixed_query_ratio, 1e-9);
    const double beta =
        base_beta() *
        workload_multiplier(options_.mixed_insert_ratio / query_ratio);
    return clamp_value(beta, std::max(base_beta(), options_.cost_beta_min),
                       options_.cost_beta_max);
  }

  double default_tau() const {
    if (!cost_driven_) {
      return base_tau();
    }
    const double query_ratio = std::max(options_.mixed_query_ratio, 1e-9);
    const double tau =
        base_tau() *
        workload_multiplier(options_.mixed_delete_ratio / query_ratio);
    return clamp_value(tau, std::max(base_tau(), options_.cost_tau_min),
                       options_.cost_tau_max);
  }

  void record_runtime_operation(char kind) {
    if (!cost_driven_ || !options_.runtime_budget) {
      return;
    }
    if (runtime_window_size_ == runtime_window_.size()) {
      const char old = runtime_window_[runtime_window_cursor_];
      if (old == 'q') --runtime_window_queries_;
      if (old == 'i') --runtime_window_inserts_;
      if (old == 'd') --runtime_window_deletes_;
    } else {
      ++runtime_window_size_;
    }
    runtime_window_[runtime_window_cursor_] = kind;
    runtime_window_cursor_ =
        (runtime_window_cursor_ + 1) % runtime_window_.size();
    if (kind == 'q') ++runtime_window_queries_;
    if (kind == 'i') ++runtime_window_inserts_;
    if (kind == 'd') ++runtime_window_deletes_;

    const std::size_t refresh_interval =
        std::max<std::size_t>(1, runtime_window_.size() / 4);
    if (runtime_window_size_ != runtime_window_.size() ||
        operation_clock_ % refresh_interval != 0) {
      return;
    }
    const double prior = 32.0;
    const double query = static_cast<double>(runtime_window_queries_) +
                         prior * options_.mixed_query_ratio;
    const double insert = static_cast<double>(runtime_window_inserts_) +
                          prior * options_.mixed_insert_ratio;
    const double remove = static_cast<double>(runtime_window_deletes_) +
                          prior * options_.mixed_delete_ratio;
    const double beta = clamp_value(
        base_beta() * workload_multiplier(insert / std::max(query, 1e-9)),
        std::max(base_beta(), options_.cost_beta_min), options_.cost_beta_max);
    const double tau = clamp_value(
        base_tau() * workload_multiplier(remove / std::max(query, 1e-9)),
        std::max(base_tau(), options_.cost_tau_min), options_.cost_tau_max);
    if (std::abs(beta - runtime_budget_target_beta_) > 0.005 ||
        std::abs(tau - runtime_budget_target_tau_) > 0.005) {
      ++runtime_budget_change_count_;
    }
    runtime_budget_target_beta_ = beta;
    runtime_budget_target_tau_ = tau;
    ++runtime_budget_refresh_count_;
  }

  void decay_stats(LocalBoundedOverlayBlock* block) {
    if (!cost_driven_ || block == nullptr) {
      return;
    }
    if (block->last_stats_op >= operation_clock_) {
      return;
    }
    const std::uint64_t elapsed =
        std::min<std::uint64_t>(operation_clock_ - block->last_stats_op, 1000);
    const double decay =
        std::pow(1.0 - options_.cost_ema_alpha, static_cast<double>(elapsed));
    block->query_hits_ema *= decay;
    block->insert_hits_ema *= decay;
    block->delete_hits_ema *= decay;
    block->last_stats_op = operation_clock_;
  }

  void observe_stat(double* stat) const {
    *stat = (1.0 - options_.cost_ema_alpha) * (*stat) +
            options_.cost_ema_alpha;
  }

  void refresh_adaptive_budget(LocalBoundedOverlayBlock* block) {
    if (!cost_driven_ || block == nullptr) {
      return;
    }
    // A query can touch many blocks while an update touches one block, so raw
    // per-block query-hit counts make every block look read-hot. Use global
    // operation shares as the primary workload signal and only keep block-local
    // counters for diagnostics/future refinements.
    const double prior = 32.0;
    const double query_ops =
        static_cast<double>(query_ops_) + prior * options_.mixed_query_ratio;
    const double insert_ops =
        static_cast<double>(insert_ops_) + prior * options_.mixed_insert_ratio;
    const double delete_ops =
        static_cast<double>(delete_ops_) + prior * options_.mixed_delete_ratio;
    const double eps = 1e-9;
    const double insert_query_ratio = insert_ops / std::max(query_ops, eps);
    const double delete_query_ratio = delete_ops / std::max(query_ops, eps);
    const double beta = base_beta() * workload_multiplier(insert_query_ratio);
    const double tau = base_tau() * workload_multiplier(delete_query_ratio);
    block->beta = clamp_value(beta, std::max(base_beta(), options_.cost_beta_min),
                              options_.cost_beta_max);
    block->tau = clamp_value(tau, std::max(base_tau(), options_.cost_tau_min),
                             options_.cost_tau_max);
  }

  void observe_query_hit(LocalBoundedOverlayBlock* block) {
    if (!cost_driven_ || options_.cost_compaction_horizon <= 0.0) {
      return;
    }
    // Keep query-side instrumentation cheap. Updating beta/tau here used to put
    // pow/sqrt work directly on the foreground query path and amplified query
    // heat by the number of blocks a query visits.
    block->query_hits_ema += 1.0;
  }

  void observe_insert_hit(LocalBoundedOverlayBlock* block) {
    if (!cost_driven_) {
      return;
    }
    if (options_.runtime_budget) {
      block->beta = runtime_budget_target_beta_;
      block->tau = runtime_budget_target_tau_;
    }
    if (options_.cost_compaction_horizon <= 0.0) {
      return;
    }
    decay_stats(block);
    observe_stat(&block->insert_hits_ema);
    if (!options_.runtime_budget) refresh_adaptive_budget(block);
  }

  void observe_delete_hit(LocalBoundedOverlayBlock* block) {
    if (!cost_driven_) {
      return;
    }
    if (options_.runtime_budget) {
      block->beta = runtime_budget_target_beta_;
      block->tau = runtime_budget_target_tau_;
    }
    if (options_.cost_compaction_horizon <= 0.0) {
      return;
    }
    decay_stats(block);
    observe_stat(&block->delete_hits_ema);
    if (!options_.runtime_budget) refresh_adaptive_budget(block);
  }

  std::size_t adaptive_delta_threshold(
      const LocalBoundedOverlayBlock& block) const {
    if (!cost_driven_) {
      return local_delta_bound_;
    }
    const std::size_t base =
        std::max<std::size_t>(1, block.compact_ids.size());
    return std::max<std::size_t>(
        1, static_cast<std::size_t>(
               std::ceil(block.beta *
                         static_cast<double>(base))));
  }

  std::size_t adaptive_delete_threshold(
      const LocalBoundedOverlayBlock& block) const {
    if (!cost_driven_) {
      return delete_compact_bound_;
    }
    const std::size_t base =
        std::max<std::size_t>(1, block.compact_ids.size());
    return std::max<std::size_t>(
        1, static_cast<std::size_t>(
               std::ceil(block.tau *
                         static_cast<double>(base))));
  }

  bool compact_cooldown_elapsed(const LocalBoundedOverlayBlock& block) const {
    if (!cost_driven_) {
      return true;
    }
    return operation_clock_ >= block.last_compact_op &&
           operation_clock_ - block.last_compact_op >=
               options_.cost_min_compact_interval;
  }

  bool compaction_benefit_covers_cost(
      const LocalBoundedOverlayBlock& block) const {
    if (!cost_driven_ || options_.cost_compaction_horizon <= 0.0 ||
        !compact_cooldown_elapsed(block)) {
      return false;
    }
    const double dirty =
        static_cast<double>(block.live_delta_count + block.dead_count);
    if (dirty <= 0.0) {
      return false;
    }
    const std::size_t dirty_floor = std::max<std::size_t>(
        1, std::max(adaptive_delta_threshold(block),
                    adaptive_delete_threshold(block)));
    if (block.live_delta_count + block.dead_count < dirty_floor) {
      return false;
    }
    const double benefit = block.query_hits_ema *
                           options_.cost_compaction_horizon *
                           options_.cost_scan_per_entry * dirty;
    const double cost =
        options_.cost_compact_per_entry *
        static_cast<double>(std::max<std::size_t>(
            1, block.compact_ids.size() + block.live_delta_count));
    return benefit >= cost;
  }

  bool should_compact_after_insert(
      const LocalBoundedOverlayBlock& block) const {
    const std::size_t threshold = adaptive_delta_threshold(block);
    if (threshold == 0 || block.live_delta_count >= threshold) {
      return true;
    }
    return compaction_benefit_covers_cost(block);
  }

  bool should_compact_after_delete(const LocalBoundedOverlayBlock& block) const {
    const std::size_t threshold = adaptive_delete_threshold(block);
    if (threshold == 0) {
      return true;
    }
    return block.dead_count >= threshold || compaction_benefit_covers_cost(block);
  }

  bool is_summary_critical(const LocalBoundedOverlayBlock& block,
                           const GeometryMeta& meta) const {
    if (block.live_count <= 1) {
      return true;
    }
    const double eps = 1e-9;
    if (meta.zmin <= block.min_zmin + eps ||
        meta.zmin >= block.max_zmin - eps ||
        meta.zmax >= block.max_zmax - eps) {
      return true;
    }
    return meta.envelope.getMinX() <= block.mbr.getMinX() + eps ||
           meta.envelope.getMaxX() >= block.mbr.getMaxX() - eps ||
           meta.envelope.getMinY() <= block.mbr.getMinY() + eps ||
           meta.envelope.getMaxY() >= block.mbr.getMaxY() - eps;
  }

  void rebuild_block_summary(LocalBoundedOverlayBlock* block,
                             bool compact_dead) {
    const double previous_min_zmin = block->min_zmin;
    const double previous_max_zmin = block->max_zmin;
    bool has_live = false;
    std::size_t live_count = 0;
    std::size_t live_delta_count = 0;
    std::size_t dead_count = 0;
    std::vector<ObjectId> live_compact_ids;
    std::vector<ObjectId> live_delta_ids;
    if (compact_dead) {
      live_compact_ids.reserve(block->compact_ids.size());
      live_delta_ids.reserve(block->delta_ids.size());
    }

    double min_zmin = std::numeric_limits<double>::infinity();
    double max_zmin = -std::numeric_limits<double>::infinity();
    double max_zmax = -std::numeric_limits<double>::infinity();
    geos::geom::Envelope mbr;

    auto visit = [&](ObjectId oid, bool is_delta) {
      if (oid >= live_.size()) {
        if (!compact_dead) {
          ++dead_count;
        }
        return;
      }
      if (!live_[oid]) {
        if (!compact_dead) {
          ++dead_count;
        } else {
          release_dead_metadata(metadata_, oid);
        }
        return;
      }
      if (compact_dead) {
        if (is_delta) {
          live_delta_ids.push_back(oid);
        } else {
          live_compact_ids.push_back(oid);
        }
      } else if (is_delta) {
        ++live_delta_count;
      }
      object_to_block_[oid] = block;
      const GeometryMeta& meta = metadata_[oid];
      ++live_count;
      min_zmin = std::min(min_zmin, meta.zmin);
      max_zmin = std::max(max_zmin, meta.zmin);
      max_zmax = std::max(max_zmax, meta.zmax);
      if (!has_live) {
        mbr = meta.envelope;
        has_live = true;
      } else {
        mbr.expandToInclude(&meta.envelope);
      }
    };

    for (ObjectId oid : block->compact_ids) {
      visit(oid, false);
    }
    for (ObjectId oid : block->delta_ids) {
      visit(oid, true);
    }

    if (compact_dead) {
      ObjectIdLess less(metadata_);
      std::sort(live_delta_ids.begin(), live_delta_ids.end(), less);
      std::vector<ObjectId> merged_ids;
      merged_ids.reserve(live_compact_ids.size() + live_delta_ids.size());
      std::merge(live_compact_ids.begin(), live_compact_ids.end(),
                 live_delta_ids.begin(), live_delta_ids.end(),
                 std::back_inserter(merged_ids), less);
      for (ObjectId oid : merged_ids) {
        in_delta_[oid] = 0;
        object_to_block_[oid] = block;
      }
      block->compact_ids.swap(merged_ids);
      block->delta_ids.clear();
      live_delta_count = 0;
    }
    block->live_count = live_count;
    block->live_delta_count = live_delta_count;
    block->dead_count = compact_dead ? 0 : dead_count;
    block->stale = block->dead_count > 0;
    if (has_live) {
      block->min_zmin = min_zmin;
      block->max_zmin = max_zmin;
      block->max_zmax = max_zmax;
      block->mbr = mbr;
    } else {
      // Empty blocks remain in the directory and retain their routing slot.
      block->min_zmin = previous_min_zmin;
      block->max_zmin = previous_max_zmin;
      block->max_zmax = -std::numeric_limits<double>::infinity();
      block->mbr = geos::geom::Envelope();
    }
  }

  void compact_block(LocalBoundedOverlayBlock* block) {
    auto start = std::chrono::high_resolution_clock::now();
    rebuild_block_summary(block, true);
    if (block->compact_ids.size() > 2 * options_.block_size) {
      split_block(block);
    }
    auto end = std::chrono::high_resolution_clock::now();
    ++summary_rebuild_count_;
    ++local_compaction_count_;
    block->last_compact_op = operation_clock_;
    const long long elapsed_ns = ns_count(end - start);
    summary_rebuild_ns_ += elapsed_ns;
    local_compaction_ns_ += elapsed_ns;
  }

  void refresh_block_summary(LocalBoundedOverlayBlock* block) {
    auto start = std::chrono::high_resolution_clock::now();
    const double previous_min_zmin = block->min_zmin;
    rebuild_block_summary(block, false);
    if (block->live_count > 0 &&
        previous_min_zmin != std::numeric_limits<double>::infinity()) {
      block->min_zmin = std::min(block->min_zmin, previous_min_zmin);
    }
    auto end = std::chrono::high_resolution_clock::now();
    ++summary_rebuild_count_;
    summary_rebuild_ns_ += ns_count(end - start);
  }

  void split_block(LocalBoundedOverlayBlock* block) {
    std::sort(block->compact_ids.begin(), block->compact_ids.end(),
              ObjectIdLess(metadata_));
    const std::size_t mid = block->compact_ids.size() / 2;
    std::unique_ptr<LocalBoundedOverlayBlock> right(
        new LocalBoundedOverlayBlock());
    right->block_id = next_block_id_++;
    right->beta = block->beta;
    right->tau = block->tau;
    right->query_hits_ema = block->query_hits_ema;
    right->insert_hits_ema = block->insert_hits_ema;
    right->delete_hits_ema = block->delete_hits_ema;
    right->last_stats_op = operation_clock_;
    right->last_compact_op = operation_clock_;
    right->compact_ids.assign(block->compact_ids.begin() + mid,
                              block->compact_ids.end());
    block->compact_ids.erase(block->compact_ids.begin() + mid,
                             block->compact_ids.end());

    LocalBoundedOverlayBlock* right_ptr = right.get();
    owned_blocks_.push_back(std::move(right));

    rebuild_block_summary(block, false);
    rebuild_block_summary(right_ptr, false);

    auto it = std::find(directory_.begin(), directory_.end(), block);
    if (it == directory_.end()) {
      directory_.push_back(right_ptr);
    } else {
      directory_.insert(it + 1, right_ptr);
    }
    ++block_split_count_;
  }

  void query_compact_ids(LocalBoundedOverlayBlock& block,
                         const QueryCase& query_case, double query_zmin,
                         double query_zmax,
                         const geos::geom::Envelope& query_envelope,
                         SimpleQueryResult& result) {

    for (ObjectId oid : block.compact_ids) {
      ++result.physical_compact_slots_scanned;
      if (oid >= metadata_.size()) {
        continue;
      }
      const auto& interval = metadata_interval(metadata_, oid);
      if (interval.zmin > query_zmax) {
        break;
      }
      if (!live_[oid]) {
        continue;
      }
      ++result.compact_records_scanned;
      if (interval.zmax < query_zmin) {
        continue;
      }
      const GeometryMeta& meta = metadata_[oid];
      if (!envelopes_intersect(meta.envelope, query_envelope)) {
        continue;
      }
      ++result.mbr_candidates;
      ++result.candidates;
      apply_conservative_predicate_layer(query_case, query_envelope, meta, oid,
                                         result);
    }
  }

  void query_delta_ids(const LocalBoundedOverlayBlock& block,
                       const QueryCase& query_case, double query_zmin,
                       double query_zmax,
                       const geos::geom::Envelope& query_envelope,
                       SimpleQueryResult& result) const {
    for (ObjectId oid : block.delta_ids) {
      ++result.physical_delta_slots_scanned;
      if (oid >= metadata_.size() || !live_[oid]) {
        continue;
      }
      ++result.delta_records_scanned;
      const auto& interval = metadata_interval(metadata_, oid);
      if (interval.zmin > query_zmax || interval.zmax < query_zmin) {
        continue;
      }
      const GeometryMeta& meta = metadata_[oid];
      if (!envelopes_intersect(meta.envelope, query_envelope)) {
        continue;
      }
      ++result.mbr_candidates;
      ++result.candidates;
      apply_conservative_predicate_layer(query_case, query_envelope, meta, oid,
                                         result);
    }
  }

  const Options& options_;
  const std::vector<GeometryPtr>& geometries_;
  const Metadata& metadata_;
  const std::vector<QueryCase>* calibration_queries_ = nullptr;
  bool cost_driven_ = false;
  std::vector<char> live_;
  std::vector<char> in_delta_;
  std::vector<LocalBoundedOverlayBlock*> object_to_block_;
  std::vector<ConservativePredicatePlanItem> conservative_predicate_plan_;
  std::vector<std::unique_ptr<LocalBoundedOverlayBlock>> owned_blocks_;
  std::vector<LocalBoundedOverlayBlock*> directory_;
  std::uint64_t next_block_id_ = 0;
  std::uint64_t operation_clock_ = 0;
  std::uint64_t query_ops_ = 0;
  std::uint64_t insert_ops_ = 0;
  std::uint64_t delete_ops_ = 0;
  std::vector<char> runtime_window_;
  std::size_t runtime_window_cursor_ = 0;
  std::size_t runtime_window_size_ = 0;
  std::size_t runtime_window_queries_ = 0;
  std::size_t runtime_window_inserts_ = 0;
  std::size_t runtime_window_deletes_ = 0;
  double runtime_budget_target_beta_ = 0.0;
  double runtime_budget_target_tau_ = 0.0;
  std::size_t runtime_budget_refresh_count_ = 0;
  std::size_t runtime_budget_change_count_ = 0;
  std::size_t local_delta_bound_ = 0;
  std::size_t delete_compact_bound_ = delete_compact_threshold_count();
  std::size_t summary_rebuild_count_ = 0;
  long long summary_rebuild_ns_ = 0;
  std::size_t local_compaction_count_ = 0;
  long long local_compaction_ns_ = 0;
  std::size_t block_split_count_ = 0;
};


using DeliIndex = BasicLocalBoundedCompactQueryOverlay<std::vector<GeometryMeta>>;
}  // namespace deli

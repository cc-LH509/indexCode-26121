#pragma once
// Extracted DELI core types; see docs/SOURCE_MAP.md.
#include <geos/geom/Geometry.h>
#include <geos/geom/Envelope.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace deli {
using Geometry = geos::geom::Geometry;
using GeometryPtr = std::unique_ptr<Geometry>;
using ObjectId = std::uint64_t;
struct Options {
  std::size_t block_size = 512;
  std::size_t local_delta_bound = 0;
  double delete_compact_fraction = 0.25;
  double cost_ema_alpha = 0.10;
  double cost_beta_min = 0.25;
  double cost_beta_max = 0.50;
  double cost_tau_min = 0.25;
  double cost_tau_max = 0.50;
  double cost_scan_per_entry = 1.0;
  double cost_mbr_per_candidate = 0.25;
  double cost_predicate_shortcut = 0.05;
  double cost_exact_per_call = 8.0;
  double cost_dirty_query_penalty = 1.0;
  double cost_compact_per_entry = 5.0;
  double cost_compaction_horizon = 0.0;
  bool runtime_budget = false;
  std::size_t runtime_budget_window_ops = 8192;
  std::size_t cost_min_compact_interval = 64;
  bool cost_adaptive_partition = true;
  std::size_t cost_partition_min_block_size = 0;
  std::size_t cost_partition_max_block_size = 0;
  std::size_t cost_partition_step = 0;
  std::size_t cost_partition_query_sample = 128;
  bool predicate_shortcuts = true;
  bool representative_point_shortcuts = true;
  bool defer_delete_summary_refresh = true;
  double mixed_query_ratio = 0.90;
  double mixed_insert_ratio = 0.05;
  double mixed_delete_ratio = 0.05;
  double cell_xmin = -180.0;
  double cell_ymin = -90.0;
  double cell_size = 0.0000005;
};

struct QueryCase {
  std::size_t query_id = 0;
  std::size_t source_geometry_id = 0;
  double xmin = 0.0;
  double ymin = 0.0;
  double xmax = 0.0;
  double ymax = 0.0;
  Geometry* geometry = nullptr;
};

struct GeometryMeta {
  ObjectId object_id = 0;
  double zmin = 0.0;
  double zmax = 0.0;
  geos::geom::Envelope envelope;
};

struct SimpleQueryResult {
  long long query_ns = 0;
  std::size_t block_checks = 0;
  std::size_t visited_blocks = 0;
  std::size_t compact_records_scanned = 0;
  std::size_t delta_records_scanned = 0;
  std::size_t physical_compact_slots_scanned = 0;
  std::size_t physical_delta_slots_scanned = 0;
  std::size_t mbr_candidates = 0;
  std::size_t predicate_shortcuts = 0;
  std::size_t envelope_shortcuts = 0;
  std::size_t representative_point_shortcuts = 0;
  std::size_t candidates = 0;
  std::size_t exact_calls = 0;
  long long geos_exact_ns = 0;
  std::unordered_set<ObjectId> answers;
};


inline const GeometryMeta& metadata_interval(
    const std::vector<GeometryMeta>& metadata, ObjectId oid) {
  return metadata[oid];
}
inline void release_dead_metadata(const std::vector<GeometryMeta>&, ObjectId) {}
template <typename Duration>
inline long long ns_count(Duration duration) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}
}  // namespace deli

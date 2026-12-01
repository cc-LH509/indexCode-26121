#include <deli/index.hpp>
#include <geos/geom/GeometryFactory.h>
#include <geos/io/WKTReader.h>
#include <iostream>
#include <numeric>
#include <random>
#include <sstream>

namespace {
void require(bool ok, const char* what) {
  if (!ok) throw std::runtime_error(what);
}
template <class F> void require_throw(F f) {
  bool threw = false;
  try { f(); } catch (const std::exception&) { threw = true; }
  require(threw, "invalid input was accepted");
}
std::uint64_t reference_morton(std::uint32_t x, std::uint32_t y) {
  std::uint64_t key = 0;
  for (unsigned b = 0; b < 32; ++b) {
    key |= std::uint64_t((x >> b) & 1) << (2 * b);
    key |= std::uint64_t((y >> b) & 1) << (2 * b + 1);
  }
  return key;
}
void projection_test() {
  std::mt19937 random(42);
  for (unsigned i = 0; i < 10000; ++i) {
    const std::uint32_t x = random(), y = random();
    require((deli::spread_morton_bits(x) | (deli::spread_morton_bits(y) << 1))
              == reference_morton(x, y), "Morton interleaving mismatch");
  }
  for (auto x : {0U, 1U, 0xFFFFFFFFU}) {
    for (auto y : {0U, 1U, 0xFFFFFFFFU}) {
      require(deli::morton_key(x, y, 0, 0, 1, 1) ==
                  static_cast<double>(reference_morton(x, y)), "Morton edge mismatch");
    }
  }
  require_throw([] { deli::grid_coordinate(-1, 0, 1); });
  require_throw([] { deli::grid_coordinate(4294967296.0, 0, 1); });
  require_throw([] { deli::grid_coordinate(0, 0, 0); });
  require_throw([] { deli::grid_coordinate(0, 0, -1); });
  require_throw([] { deli::grid_coordinate(
      std::numeric_limits<double>::quiet_NaN(), 0, 1); });
}

struct Fixture {
  decltype(geos::geom::GeometryFactory::create()) factory =
      geos::geom::GeometryFactory::create();
  geos::io::WKTReader reader{*factory};
  std::vector<deli::GeometryPtr> objects;
  std::vector<deli::GeometryPtr> query_geometries;
  std::vector<deli::GeometryMeta> metadata;
  std::vector<deli::QueryCase> queries;
  std::vector<deli::QueryCase> calibration;
  std::vector<char> visible;
  std::size_t checks = 0;

  explicit Fixture(const deli::Options& options) {
    for (unsigned i = 0; i < 600; ++i) {
      const int x = int(i * 13 % 57) - 28;
      const int y = int(i * 7 % 43) - 21;
      std::ostringstream wkt;
      switch (i % 4) {
        case 0: wkt << "POINT (" << x << ' ' << y << ')'; break;
        case 1: wkt << "LINESTRING (" << x << ' ' << y << ", "
                    << x + 17 << ' ' << y + 3 << ')'; break;
        case 2: wkt << "POLYGON ((" << x << ' ' << y << ", "
                    << x + 2 << ' ' << y << ", " << x + 2 << ' ' << y + 4
                    << ", " << x << ' ' << y + 4 << ", " << x << ' ' << y << "))";
                break;
        default: wkt << "POINT (0 0)"; break; // Many equal start keys.
      }
      objects.emplace_back(reader.read(wkt.str()));
      metadata.push_back(deli::make_metadata(i, objects.back().get(), options));
    }
    visible.assign(objects.size(), 0);
    for (const char* wkt : {
        "POLYGON ((-10 -10, 10 -10, 10 10, -10 10, -10 -10))",
        "POLYGON ((-100 -50, 100 -50, 100 50, -100 50, -100 -50))",
        "POLYGON ((-1 -1, 1 -1, 1 1, -1 1, -1 -1))",
        "POLYGON ((80 50, 81 50, 81 51, 80 51, 80 50))",
        "POLYGON ((-5 -5, 5 -5, -5 5, -5 -5))",
        "POLYGON ((-5 -5, 5 -5, 5 5, -5 5, -5 -5),"
                    " (-2 -2, -2 2, 2 2, 2 -2, -2 -2))",
        "POINT (0 0)", "LINESTRING (-20 0, 20 0)"}) {
      query_geometries.emplace_back(reader.read(wkt));
      deli::QueryCase query;
      query.geometry = query_geometries.back().get();
      queries.push_back(query);
    }
    // Separate calibration objects. Evaluation queries are never passed to DP.
    for (const char* wkt : {
        "POLYGON ((-30 -20, 0 -20, 0 10, -30 10, -30 -20))",
        "POLYGON ((1 1, 22 1, 22 19, 1 19, 1 1))"}) {
      query_geometries.emplace_back(reader.read(wkt));
      deli::QueryCase q;
      q.geometry = query_geometries.back().get();
      calibration.push_back(q);
    }
  }
  void check(deli::DeliIndex& index) {
    std::string reason;
    if (!index.validate_index(&reason)) throw std::runtime_error(reason);
    require(index.live_count() == std::count(visible.begin(), visible.end(), 1),
            "live count mismatch");
    for (const auto& query : queries) {
      std::unordered_set<deli::ObjectId> expected;
      for (deli::ObjectId id = 0; id < objects.size(); ++id) {
        if (visible[id] && query.geometry->intersects(objects[id].get())) {
          expected.insert(id);
        }
      }
      auto result = index.query(query);
      require(result.answers == expected, "query differs from exhaustive GEOS");
      require(result.exact_calls + result.predicate_shortcuts == result.candidates,
              "candidate accounting mismatch");
      require(result.answers == index.query_probe(query).answers,
              "query probe changed answers");
      if (!query.geometry->isRectangle()) {
        require(result.predicate_shortcuts == 0, "nonrectangle used rectangle PRL");
      }
      ++checks;
    }
  }
};

std::size_t dynamic_test(bool cost, bool partition, bool shortcuts, bool runtime,
                         bool deferred, bool use_calibration, unsigned seed) {
  deli::Options options;
  options.block_size = 16;
  options.local_delta_bound = 4;
  options.cost_partition_min_block_size = 8;
  options.cost_partition_max_block_size = 32;
  options.cost_partition_step = 4;
  options.cost_adaptive_partition = partition;
  options.predicate_shortcuts = shortcuts;
  options.runtime_budget = runtime;
  options.runtime_budget_window_ops = 16;
  options.defer_delete_summary_refresh = deferred;
  Fixture f(options);
  deli::DeliIndex index(options, f.objects, f.metadata, cost,
                       use_calibration ? &f.calibration : nullptr);
  std::vector<deli::ObjectId> initial(80);
  std::iota(initial.begin(), initial.end(), 0);
  index.bulk_load(initial);
  for (auto id : initial) f.visible[id] = 1;
  f.check(index);
  std::mt19937 random(seed);
  for (deli::ObjectId next = 80; next < f.objects.size(); ++next) {
    require(index.insert(next), "fresh ID insertion failed");
    f.visible[next] = 1;
    require(!index.insert(next), "duplicate live insert accepted");
    if (next % 3 != 0) {
      const deli::ObjectId erased = random() % (next + 1);
      const bool was_live = f.visible[erased];
      require(index.erase(erased) == was_live, "erase visibility mismatch");
      f.visible[erased] = 0;
      require(!index.erase(erased), "repeated delete accepted");
    }
    if (next % 13 == 0) f.check(index);
  }
  f.check(index);
  require(index.local_compaction_count() > 0, "local cleanup was not exercised");
  if (runtime && cost) {
    require(index.runtime_budget_refresh_count() > 0, "runtime budget not exercised");
  }
  for (deli::ObjectId id = 0; id < f.objects.size(); ++id) {
    if (f.visible[id]) require(index.erase(id), "drain failed");
    f.visible[id] = 0;
  }
  f.check(index);
  return f.checks;
}
void split_and_empty_test() {
  deli::Options options;
  options.block_size = 2;
  options.local_delta_bound = 1;
  options.cost_adaptive_partition = false;
  Fixture f(options);
  deli::DeliIndex index(options, f.objects, f.metadata);
  index.bulk_load({});
  f.check(index);
  for (deli::ObjectId id = 0; id < 40; ++id) {
    require(index.insert(id), "empty-index insertion failed");
    f.visible[id] = 1;
  }
  require(index.block_split_count() > 0, "block splitting was not exercised");
  f.check(index);
  require(!index.insert(9999) && !index.erase(9999), "out-of-range ID accepted");
  options.block_size = 0;
  require_throw([&] { deli::DeliIndex invalid(options, f.objects, f.metadata); });
  auto empty = f.reader.read("POINT EMPTY");
  require_throw([&] { deli::make_metadata(0, empty.get(), options); });
}
}  // namespace

int main() {
  try {
    projection_test();
    split_and_empty_test();
    std::size_t checks = 0;
    for (unsigned seed : {7U, 42U, 2026U}) {
      checks += dynamic_test(false, false, false, false, true, false, seed);
      checks += dynamic_test(true, false, true, false, true, false, seed);
      checks += dynamic_test(true, true, true, false, true, true, seed);
      checks += dynamic_test(true, true, false, true, false, true, seed);
      checks += dynamic_test(true, true, true, false, false, false, seed);
    }
    std::cout << "PASS: " << checks << " dynamic query/oracle comparisons; "
              << "Morton, splits, empty blocks and input guards\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}

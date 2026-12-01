#pragma once
#include <deli/types.hpp>
#include <functional>
#include <iomanip>
#include <map>
#include <sstream>

namespace deli_eval {
// Forward every retained core option without duplicating the algorithm.
#define DELI_SIZE_OPTIONS(X) \
 X(block_size) X(local_delta_bound) X(runtime_budget_window_ops) \
 X(cost_min_compact_interval) X(cost_partition_min_block_size) \
 X(cost_partition_max_block_size) X(cost_partition_step) X(cost_partition_query_sample)
#define DELI_DOUBLE_OPTIONS(X) \
 X(delete_compact_fraction) X(cost_ema_alpha) X(cost_beta_min) X(cost_beta_max) \
 X(cost_tau_min) X(cost_tau_max) X(cost_scan_per_entry) X(cost_mbr_per_candidate) \
 X(cost_predicate_shortcut) X(cost_exact_per_call) X(cost_dirty_query_penalty) \
 X(cost_compact_per_entry) X(cost_compaction_horizon) X(mixed_query_ratio) \
 X(mixed_insert_ratio) X(mixed_delete_ratio) X(cell_xmin) X(cell_ymin) X(cell_size)
#define DELI_BOOL_OPTIONS(X) \
 X(runtime_budget) X(cost_adaptive_partition) X(predicate_shortcuts) \
 X(representative_point_shortcuts) X(defer_delete_summary_refresh)

struct Config {
  deli::Options core;
  std::string data_file, query_file, partition_training_query_file, operations_file;
  std::string output_prefix = "deli_results";
  std::string workload_mode = "staged";
  std::size_t limit = 0, query_count = 0, initial_count = 0;
  bool initial_count_set = false;
  double initial_fraction = 0.5, insert_fraction = 0.2, delete_fraction = 0.1;
  std::size_t mixed_operations = 1000;
  std::uint64_t seed = 42;
  bool cost_driven = true, check_correctness = true, export_answers = false;
  std::size_t correctness_every_n = 1, validate_every = 0;
};

inline std::size_t unsigned_value(const std::string& value) {
  if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
    throw std::invalid_argument("Invalid nonnegative integer: " + value);
  try {
    std::size_t end = 0;
    const auto result = std::stoull(value, &end);
    if (end != value.size() || result > std::numeric_limits<std::size_t>::max())
      throw std::out_of_range("integer overflow");
    return static_cast<std::size_t>(result);
  } catch (const std::exception&) {
    throw std::invalid_argument("Invalid nonnegative integer: " + value);
  }
}
inline double real_value(const std::string& value) {
  try {
    std::size_t end = 0;
    const double result = std::stod(value, &end);
    if (end != value.size() || !std::isfinite(result)) throw std::out_of_range("number");
    return result;
  } catch (const std::exception&) {
    throw std::invalid_argument("Invalid finite number: " + value);
  }
}
inline bool bool_value(const std::string& value) {
  if (value != "0" && value != "1")
    throw std::invalid_argument("Invalid boolean (expected 0 or 1): " + value);
  return value == "1";
}
inline void validate_config(Config& c, bool require_files = false) {
  auto valid = [](bool condition, const char* field) {
    if (!condition) throw std::invalid_argument(std::string("Invalid ") + field);
  };
#define CHECK_FINITE(name) valid(std::isfinite(c.core.name), #name);
  DELI_DOUBLE_OPTIONS(CHECK_FINITE)
#undef CHECK_FINITE
#define CHECK_NONNEG(name) valid(c.core.name >= 0, #name);
  // Origins may be negative. All other weights, fractions and grid sizes may not.
  CHECK_NONNEG(delete_compact_fraction) CHECK_NONNEG(cost_beta_min)
  CHECK_NONNEG(cost_beta_max) CHECK_NONNEG(cost_tau_min) CHECK_NONNEG(cost_tau_max)
  CHECK_NONNEG(cost_scan_per_entry) CHECK_NONNEG(cost_mbr_per_candidate)
  CHECK_NONNEG(cost_predicate_shortcut) CHECK_NONNEG(cost_exact_per_call)
  CHECK_NONNEG(cost_dirty_query_penalty) CHECK_NONNEG(cost_compact_per_entry)
  CHECK_NONNEG(cost_compaction_horizon) CHECK_NONNEG(mixed_query_ratio)
  CHECK_NONNEG(mixed_insert_ratio) CHECK_NONNEG(mixed_delete_ratio)
#undef CHECK_NONNEG
  valid(c.core.block_size > 0 && c.core.block_size <=
        std::numeric_limits<std::size_t>::max()/2, "block_size");
  valid(c.core.cell_size > 0, "cell_size");
  valid(c.core.cost_ema_alpha > 0 && c.core.cost_ema_alpha <= 1, "cost_ema_alpha");
  valid(c.core.cost_beta_min <= c.core.cost_beta_max, "cost beta bounds");
  valid(c.core.cost_tau_min <= c.core.cost_tau_max, "cost tau bounds");
  valid(!c.core.runtime_budget || c.core.runtime_budget_window_ops > 0,
        "runtime_budget_window_ops");
  valid(c.core.cost_partition_max_block_size == 0 ||
        c.core.cost_partition_min_block_size <= c.core.cost_partition_max_block_size,
        "partition size bounds");
  for (double v : {c.initial_fraction,c.insert_fraction,c.delete_fraction})
    valid(std::isfinite(v) && v >= 0 && v <= 1, "load/update fraction");
  valid(c.workload_mode=="staged" || c.workload_mode=="mixed" ||
        c.workload_mode=="replay", "workload_mode");
  valid(!c.check_correctness || c.correctness_every_n > 0, "correctness_every_n");
  valid(!c.output_prefix.empty(), "output_prefix");
  if (c.workload_mode == "mixed") {
    const double sum = c.core.mixed_query_ratio + c.core.mixed_insert_ratio +
                       c.core.mixed_delete_ratio;
    valid(std::isfinite(sum) && sum > 0, "mixed operation shares");
    c.core.mixed_query_ratio /= sum;
    c.core.mixed_insert_ratio /= sum;
    c.core.mixed_delete_ratio /= sum;
  }
  if (require_files) {
    valid(!c.data_file.empty() && !c.query_file.empty(), "required data/query files");
    valid((c.workload_mode == "replay") == !c.operations_file.empty(),
          "operations_file (required only in replay mode)");
  }
}
inline Config parse_config(const std::vector<std::string>& args) {
  Config c;
  std::map<std::string,std::function<void(const std::string&)>> setters;
#define SIZE_SET(name) setters["--" #name] = [&](const std::string& v) { c.core.name=unsigned_value(v); };
#define DOUBLE_SET(name) setters["--" #name] = [&](const std::string& v) { c.core.name=real_value(v); };
#define BOOL_SET(name) setters["--" #name] = [&](const std::string& v) { c.core.name=bool_value(v); };
  DELI_SIZE_OPTIONS(SIZE_SET) DELI_DOUBLE_OPTIONS(DOUBLE_SET) DELI_BOOL_OPTIONS(BOOL_SET)
#undef SIZE_SET
#undef DOUBLE_SET
#undef BOOL_SET
#define OWN_STRING(name) setters["--" #name] = [&](const std::string& v) { c.name=v; };
#define OWN_SIZE(name) setters["--" #name] = [&](const std::string& v) { c.name=unsigned_value(v); };
#define OWN_REAL(name) setters["--" #name] = [&](const std::string& v) { c.name=real_value(v); };
#define OWN_BOOL(name) setters["--" #name] = [&](const std::string& v) { c.name=bool_value(v); };
  OWN_STRING(data_file) OWN_STRING(query_file) OWN_STRING(partition_training_query_file)
  OWN_STRING(operations_file) OWN_STRING(output_prefix) OWN_STRING(workload_mode)
  OWN_SIZE(limit) OWN_SIZE(query_count) OWN_SIZE(mixed_operations) OWN_SIZE(seed)
  OWN_SIZE(correctness_every_n) OWN_SIZE(validate_every)
  OWN_REAL(initial_fraction) OWN_REAL(insert_fraction) OWN_REAL(delete_fraction)
  OWN_BOOL(cost_driven) OWN_BOOL(check_correctness) OWN_BOOL(export_answers)
#undef OWN_STRING
#undef OWN_SIZE
#undef OWN_REAL
#undef OWN_BOOL
  setters["--initial_count"] = [&](const std::string& v) {
    c.initial_count=unsigned_value(v); c.initial_count_set=true;
  };
  std::unordered_set<std::string> seen;
  for (std::size_t i=0; i<args.size(); i+=2) {
    const auto found=setters.find(args[i]);
    if (found==setters.end()) throw std::invalid_argument("Unknown option: " + args[i]);
    if (i+1==args.size()) throw std::invalid_argument("Missing value for " + args[i]);
    if (!seen.insert(args[i]).second) throw std::invalid_argument("Duplicate option: " + args[i]);
    try { found->second(args[i+1]); }
    catch (const std::exception& e) { throw std::invalid_argument(args[i]+": "+e.what()); }
  }
  validate_config(c);
  return c;
}
inline std::vector<std::pair<std::string,std::string>> config_values(const Config& c) {
  std::vector<std::pair<std::string,std::string>> rows;
  auto add = [&](const std::string& key, const auto& value) {
    std::ostringstream s; s << std::setprecision(17) << value;
    rows.emplace_back(key,s.str());
  };
#define CORE_ROW(name) add(#name,c.core.name);
  DELI_SIZE_OPTIONS(CORE_ROW) DELI_DOUBLE_OPTIONS(CORE_ROW) DELI_BOOL_OPTIONS(CORE_ROW)
#undef CORE_ROW
#define OWN_ROW(name) add(#name,c.name);
  OWN_ROW(data_file) OWN_ROW(query_file) OWN_ROW(partition_training_query_file)
  OWN_ROW(operations_file) OWN_ROW(output_prefix) OWN_ROW(workload_mode)
  OWN_ROW(limit) OWN_ROW(query_count) OWN_ROW(initial_count) OWN_ROW(initial_count_set)
  OWN_ROW(initial_fraction) OWN_ROW(insert_fraction) OWN_ROW(delete_fraction)
  OWN_ROW(mixed_operations) OWN_ROW(seed) OWN_ROW(cost_driven) OWN_ROW(check_correctness)
  OWN_ROW(export_answers) OWN_ROW(correctness_every_n) OWN_ROW(validate_every)
#undef OWN_ROW
  return rows;
}
inline void print_help(std::ostream& out) {
  out << "DELI standalone evaluation\n"
      << "Usage: deli_bench --data_file objects.wkt --query_file queries.csv [options]\n"
      << "  --workload_mode staged|mixed|replay  (default staged)\n"
      << "  --initial_fraction F / --initial_count N  (default fraction 0.5)\n"
      << "  --insert_fraction F --delete_fraction F  (staged; defaults 0.2, 0.1)\n"
      << "  --mixed_operations N --seed N  (mixed; defaults 1000, 42)\n"
      << "  --operations_file CSV  (replay: operation,id)\n"
      << "  --partition_training_query_file FILE  (optional separate calibration)\n"
      << "  --limit N --query_count N  (0 reads all rows)\n"
      << "  --output_prefix PATH  (default deli_results; parent must exist)\n"
      << "  --export_answers 0|1 --check_correctness 0|1 (defaults 0, 1)\n"
      << "  --correctness_every_n N --validate_every N (defaults 1, 0)\n"
      << "  --cost_driven 0|1  (default 1)\n"
      << "Core options (all take a value; defaults in include/deli/types.hpp):\n";
#define HELP_ROW(name) out << "  --" #name "\n";
  DELI_SIZE_OPTIONS(HELP_ROW) DELI_DOUBLE_OPTIONS(HELP_ROW) DELI_BOOL_OPTIONS(HELP_ROW)
#undef HELP_ROW
}
} // namespace deli_eval

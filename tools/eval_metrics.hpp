#pragma once
#include "eval_config.hpp"
#include <deli/index.hpp>
#include <fstream>

namespace deli_eval {
inline std::string csv_field(const std::string& value) {
  if (value.find_first_of(",\"\r\n")==std::string::npos) return value;
  std::string result="\"";
  for (char c : value) { if (c=='"') result+='"'; result+=c; }
  return result+'"';
}
inline long long percentile(std::vector<long long> values,double fraction) {
  if (values.empty()) return 0;
  std::sort(values.begin(),values.end());
  const auto rank=static_cast<std::size_t>(std::ceil(fraction*values.size()));
  return values[std::min(values.size()-1,std::max<std::size_t>(1,rank)-1)];
}
struct SampleStats {
  std::vector<long long> latencies;
  long long total_ns=0, geos_ns=0;
  std::size_t checked=0, missing=0, extra=0, answers=0;
  std::size_t block_checks=0, visited_blocks=0, compact_slots=0, delta_slots=0;
  std::size_t mbr_candidates=0, shortcuts=0, exact_calls=0;
  void add(long long elapsed,const deli::SimpleQueryResult* q=nullptr,
           bool check=false,std::size_t miss=0,std::size_t extras=0) {
    latencies.push_back(elapsed); total_ns+=elapsed;
    checked+=check; missing+=miss; extra+=extras;
    if (q) {
      answers+=q->answers.size(); block_checks+=q->block_checks;
      visited_blocks+=q->visited_blocks;
      compact_slots+=q->physical_compact_slots_scanned;
      delta_slots+=q->physical_delta_slots_scanned;
      mbr_candidates+=q->mbr_candidates; shortcuts+=q->predicate_shortcuts;
      exact_calls+=q->exact_calls; geos_ns+=q->geos_exact_ns;
    }
  }
};
struct RunSummary {
  std::size_t query_count=0, insert_count=0, delete_count=0, checked_queries=0;
  std::size_t missing_ids=0, extra_ids=0, final_live=0;
  std::size_t loaded_objects=0, loaded_queries=0, initial_objects=0;
  long long load_ns=0, metadata_ns=0, build_ns=0;
};
inline void summary_row(std::ostream& output,const std::string& kind,
    const SampleStats& stats,const RunSummary& run,const deli::DeliIndex& index) {
  const auto n=stats.latencies.size();
  const auto query_count=kind=="query" ? n : (kind=="all" ? run.query_count : 0);
  const std::string status=stats.checked==0 ? "unchecked" :
      (stats.missing || stats.extra ? "mismatch" :
       (stats.checked==query_count ? "matched" : "sampled_matched"));
  output << kind << ',' << n << ',' << stats.total_ns << ','
    << (n ? static_cast<double>(stats.total_ns)/n : 0) << ','
    << percentile(stats.latencies,0.5) << ',' << percentile(stats.latencies,0.95) << ','
    << percentile(stats.latencies,0.99) << ',' << percentile(stats.latencies,1) << ','
    << (stats.total_ns>0 ? static_cast<double>(n)*1e9/stats.total_ns : 0) << ','
    << stats.checked << ',' << stats.missing << ',' << stats.extra << ','
    << status
    << ',' << stats.answers << ',' << stats.block_checks << ',' << stats.visited_blocks
    << ',' << stats.compact_slots << ',' << stats.delta_slots << ',' << stats.mbr_candidates
    << ',' << stats.shortcuts << ',' << stats.exact_calls << ',' << stats.geos_ns
    << ',' << run.final_live << ',' << index.block_count() << ',' << index.dead_slots()
    << ',' << index.live_delta_ids() << ',' << index.local_compaction_count()
    << ',' << index.block_split_count() << ',' << index.summary_rebuild_count()
    << ',' << run.load_ns << ',' << run.metadata_ns << '\n';
}
inline std::ofstream output_file(const std::string& path) {
  std::ofstream output(path,std::ios::out|std::ios::trunc);
  if (!output) throw std::runtime_error("Cannot open output: "+path);
  output.exceptions(std::ios::badbit|std::ios::failbit);
  output << std::setprecision(17);
  return output;
}
} // namespace deli_eval

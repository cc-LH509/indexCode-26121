#pragma once
#include <deli/index.hpp>
#include "eval_io.hpp"
#include "eval_metrics.hpp"
#include <geos/geom/GeometryFactory.h>
#include <numeric>
#include <random>
#include <unordered_map>

namespace deli_eval {
using Clock = std::chrono::steady_clock;
inline long long elapsed_ns(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count();
}
struct Operation {
  char kind; // q: query vector position; i/d: stable object ID.
  std::size_t id;
  std::string phase;
};
inline std::size_t fraction_count(std::size_t n,double fraction) {
  return static_cast<std::size_t>(std::floor(static_cast<double>(n)*fraction));
}
inline std::vector<Operation> prepare_operations(
    const Config& c,std::size_t object_count,const Queries& queries,std::size_t initial) {
  std::vector<Operation> operations;
  std::vector<char> live(object_count,0),ever(object_count,0);
  std::vector<std::size_t> active(initial),position(object_count,0);
  std::iota(active.begin(),active.end(),0);
  for (std::size_t id=0;id<initial;++id) { live[id]=ever[id]=1; position[id]=id; }
  auto add = [&](char kind,std::size_t id,const std::string& phase) {
    if (kind=='q') {
      if (id>=queries.cases.size()) throw std::invalid_argument("Unknown query ID");
    } else {
      if (id>=object_count) throw std::invalid_argument("Object ID outside loaded pool");
      if (kind=='i') {
        if (ever[id]) throw std::invalid_argument("Insert requires a fresh object ID");
        live[id]=ever[id]=1; position[id]=active.size(); active.push_back(id);
      } else {
        if (!live[id]) throw std::invalid_argument("Delete requires a live object ID");
        live[id]=0;
        const auto last=active.back(); active[position[id]]=last;
        position[last]=position[id]; active.pop_back();
      }
    }
    operations.push_back(Operation{kind,id,phase});
  };
  if (c.workload_mode=="replay") {
    std::unordered_map<std::size_t,std::size_t> query_positions;
    for (std::size_t i=0;i<queries.cases.size();++i) query_positions[queries.cases[i].query_id]=i;
    std::ifstream file(c.operations_file);
    if (!file) throw std::runtime_error("Cannot open operations file: "+c.operations_file);
    std::string line; std::size_t line_number=0; bool first=true;
    while (std::getline(file,line)) {
      ++line_number; line=clean_line(line);
      if (line.empty() || line[0]=='#') continue;
      try {
        const auto fields=csv_split(line);
        if (first && fields[0]=="operation") { first=false; continue; }
        first=false;
        if (fields.size()!=2) throw std::invalid_argument("Expected operation,id");
        const auto id=unsigned_value(fields[1]);
        if (fields[0]=="insert") add('i',id,"replay");
        else if (fields[0]=="delete") add('d',id,"replay");
        else if (fields[0]=="query") {
          const auto found=query_positions.find(id);
          if (found==query_positions.end()) throw std::invalid_argument("Unknown query ID");
          add('q',found->second,"replay");
        } else throw std::invalid_argument("Unknown operation: "+fields[0]);
      } catch (const std::exception& e) {
        throw std::runtime_error(c.operations_file+":"+std::to_string(line_number)+": "+e.what());
      }
    }
    if (file.bad()) throw std::runtime_error("Error reading "+c.operations_file);
  } else if (c.workload_mode=="mixed") {
    std::mt19937_64 random(c.seed);
    std::size_t next=initial;
    for (std::size_t i=0;i<c.mixed_operations;++i) {
      const double choice=std::generate_canonical<double,53>(random);
      if (choice<c.core.mixed_query_ratio) {
        std::uniform_int_distribution<std::size_t> pick(0,queries.cases.size()-1);
        add('q',pick(random),"mixed");
      } else if (choice<c.core.mixed_query_ratio+c.core.mixed_insert_ratio) {
        if (next==object_count) throw std::invalid_argument("Fresh object pool exhausted in mixed workload");
        add('i',next++,"mixed");
      } else {
        if (active.empty()) throw std::invalid_argument("Live object pool exhausted in mixed workload");
        std::uniform_int_distribution<std::size_t> pick(0,active.size()-1);
        add('d',active[pick(random)],"mixed");
      }
    }
  } else {
    const auto inserts=fraction_count(object_count,c.insert_fraction);
    const auto deletes=fraction_count(object_count,c.delete_fraction);
    if (inserts>object_count-initial || deletes>initial+inserts)
      throw std::invalid_argument("Invalid staged fractions: insert/delete exceeds available pool");
    auto query_all = [&](const std::string& phase) {
      for (std::size_t i=0;i<queries.cases.size();++i) add('q',i,phase);
    };
    query_all("initial");
    for (std::size_t id=initial;id<initial+inserts;++id) add('i',id,"insert");
    query_all("after_insert");
    for (std::size_t id=0;id<deletes;++id) add('d',id,"delete");
    query_all("after_delete");
  }
  return operations;
}
struct AnswerDiff { std::size_t missing=0, extra=0; };
inline AnswerDiff compare_answers(const std::unordered_set<deli::ObjectId>& expected,
                                 const std::unordered_set<deli::ObjectId>& actual) {
  AnswerDiff diff;
  for (auto id : expected) diff.missing+=actual.count(id)==0;
  for (auto id : actual) diff.extra+=expected.count(id)==0;
  return diff;
}
inline void check_index(const deli::DeliIndex& index) {
  std::string reason;
  if (!index.validate_index(&reason)) throw std::runtime_error("Index invariant failed: "+reason);
}
inline RunSummary run(Config c,std::ostream& log) {
  validate_config(c,true);
  validate_output_paths(c);
  RunSummary result;
  auto factory=geos::geom::GeometryFactory::create();
  geos::io::WKTReader reader(*factory);
  auto start=Clock::now();
  auto objects=load_objects(c.data_file,reader,c.limit);
  auto queries=load_queries(c.query_file,reader,c.query_count);
  Queries training;
  if (!c.partition_training_query_file.empty()) {
    training=load_queries(c.partition_training_query_file,reader,0);
    validate_calibration(queries,training);
  }
  result.load_ns=elapsed_ns(start);
  result.loaded_objects=objects.size(); result.loaded_queries=queries.cases.size();
  result.initial_objects=c.initial_count_set ? c.initial_count : fraction_count(objects.size(),c.initial_fraction);
  if (result.initial_objects>objects.size()) throw std::invalid_argument("Invalid initial_count exceeds loaded objects");
  start=Clock::now();
  std::vector<deli::GeometryMeta> metadata;
  metadata.reserve(objects.size());
  for (deli::ObjectId id=0;id<objects.size();++id) {
    try { metadata.push_back(deli::make_metadata(id,objects[id].get(),c.core)); }
    catch (const std::exception& e) {
      throw std::runtime_error("Object ID "+std::to_string(id)+": "+e.what());
    }
  }
  for (const auto* pool : {&queries,&training}) for (const auto& q : pool->cases) {
    double lower_key,upper_key;
    try {
      deli::curve_shape_projection(q.geometry,"z",c.core.cell_xmin,c.core.cell_ymin,
          c.core.cell_size,c.core.cell_size,lower_key,upper_key);
    } catch (const std::exception& e) {
      throw std::runtime_error("Query ID "+std::to_string(q.query_id)+": "+e.what());
    }
  }
  result.metadata_ns=elapsed_ns(start);
  const auto operations=prepare_operations(c,objects.size(),queries,result.initial_objects);
  // Every input and operation is validated before truncating any result file.
  auto summary_file=output_file(c.output_prefix+".summary.csv");
  auto operation_file=output_file(c.output_prefix+".operations.csv");
  auto config_file=output_file(c.output_prefix+".config.csv");
  std::ofstream answer_file;
  if (c.export_answers) answer_file=output_file(c.output_prefix+".answers.csv");
  config_file << "key,value\n";
  for (const auto& row : config_values(c))
    config_file << csv_field(row.first) << ',' << csv_field(row.second) << '\n';
  config_file << "loaded_objects," << result.loaded_objects << "\nloaded_queries,"
    << result.loaded_queries << "\nloaded_calibration_queries," << training.cases.size()
    << "\nactual_initial_count," << result.initial_objects << "\nplanned_operations," << operations.size() << '\n';
  operation_file << "operation_id,phase,operation,id,duration_ns,live_objects,answer_count,"
    "correctness_checked,missing_ids,extra_ids,block_checks,visited_blocks,"
    "physical_compact_slots,physical_delta_slots,mbr_candidates,predicate_shortcuts,exact_calls,geos_exact_ns\n";
  if (c.export_answers) answer_file << "operation_id,phase,query_id,object_id\n";
  std::vector<deli::ObjectId> initial(result.initial_objects);
  std::iota(initial.begin(),initial.end(),0);
  std::vector<char> visible(objects.size(),0);
  for (auto id : initial) visible[id]=1;
  std::size_t live=initial.size(),updates=0;
  std::map<std::string,SampleStats> stats;
  for (const auto& kind : {"build","query","insert","delete","all"}) stats[kind];
  start=Clock::now();
  std::unique_ptr<deli::DeliIndex> index(new deli::DeliIndex(c.core,objects,metadata,c.cost_driven,
      training.cases.empty() ? nullptr : &training.cases));
  index->bulk_load(initial);
  result.build_ns=elapsed_ns(start);
  check_index(*index);
  stats["build"].add(result.build_ns);
  operation_file << "0,initial,build,," << result.build_ns << ',' << live << ",0,0,0,0,0,0,0,0,0,0,0,0\n";
  for (std::size_t i=0;i<operations.size();++i) {
    const auto& op=operations[i];
    const std::string kind=op.kind=='q' ? "query" : (op.kind=='i' ? "insert" : "delete");
    long long duration=0;
    deli::SimpleQueryResult query_result;
    bool checked=false; std::size_t missing=0,extra=0;
    std::size_t external_id=op.id;
    if (op.kind=='q') {
      const auto& q=queries.cases[op.id]; external_id=q.query_id;
      start=Clock::now();
      query_result=index->query(q);
      duration=elapsed_ns(start); // Stop before the oracle, exports or aggregation.
      ++result.query_count;
      checked=c.check_correctness && (result.query_count-1)%c.correctness_every_n==0;
      if (checked) {
        std::unordered_set<deli::ObjectId> expected;
        for (deli::ObjectId id=0;id<objects.size();++id)
          if (visible[id] && q.geometry->intersects(objects[id].get())) expected.insert(id);
        const auto diff=compare_answers(expected,query_result.answers);
        missing=diff.missing; extra=diff.extra;
        ++result.checked_queries; result.missing_ids+=missing; result.extra_ids+=extra;
        if (missing || extra) log << "Mismatch at operation " << i+1 << ": missing="
                                  << missing << " extra=" << extra << '\n';
      }
    } else {
      start=Clock::now();
      const bool ok=op.kind=='i' ? index->insert(op.id) : index->erase(op.id);
      duration=elapsed_ns(start);
      if (!ok) throw std::runtime_error("Prevalidated update was rejected by core");
      if (op.kind=='i') { visible[op.id]=1; ++live; ++result.insert_count; }
      else { visible[op.id]=0; --live; ++result.delete_count; }
      ++updates;
      if (c.validate_every && updates%c.validate_every==0) check_index(*index);
    }
    const auto* q=op.kind=='q' ? &query_result : nullptr;
    stats[kind].add(duration,q,checked,missing,extra);
    stats["all"].add(duration,q,checked,missing,extra);
    operation_file << i+1 << ',' << op.phase << ',' << kind << ',' << external_id
      << ',' << duration << ',' << live << ',' << query_result.answers.size() << ','
      << checked << ',' << missing << ',' << extra << ',' << query_result.block_checks
      << ',' << query_result.visited_blocks << ',' << query_result.physical_compact_slots_scanned
      << ',' << query_result.physical_delta_slots_scanned << ',' << query_result.mbr_candidates
      << ',' << query_result.predicate_shortcuts << ',' << query_result.exact_calls
      << ',' << query_result.geos_exact_ns << '\n';
    if (c.export_answers && op.kind=='q') {
      std::vector<deli::ObjectId> ids(query_result.answers.begin(),query_result.answers.end());
      std::sort(ids.begin(),ids.end());
      if (ids.empty()) answer_file << i+1 << ',' << op.phase << ',' << external_id << ",\n";
      for (auto id : ids) answer_file << i+1 << ',' << op.phase << ',' << external_id << ',' << id << '\n';
    }
  }
  check_index(*index);
  result.final_live=live;
  if (index->live_count()!=live) throw std::runtime_error("Independent live count disagrees with core");
  summary_file << "operation,count,total_ns,mean_ns,p50_ns,p95_ns,p99_ns,max_ns,"
    "index_service_ops_per_second,checked_queries,missing_ids,extra_ids,correctness_status,"
    "answers,block_checks,visited_blocks,physical_compact_slots,physical_delta_slots,"
    "mbr_candidates,predicate_shortcuts,exact_calls,geos_exact_ns,final_live_objects,"
    "final_blocks,final_dead_slots,final_delta_ids,local_compactions,block_splits,"
    "summary_rebuilds,load_ns,metadata_ns\n";
  for (const auto& kind : {"build","query","insert","delete","all"})
    summary_row(summary_file,kind,stats.at(kind),result,*index);
  config_file << "completed,1\nchecked_queries," << result.checked_queries
    << "\nmissing_ids," << result.missing_ids << "\nextra_ids," << result.extra_ids << '\n';
  // Explicit close reports buffered write failures instead of a false success.
  summary_file.close(); operation_file.close(); config_file.close();
  if (c.export_answers) answer_file.close();
  log << "objects=" << objects.size() << " initial=" << result.initial_objects
      << " queries=" << result.query_count << " inserts=" << result.insert_count
      << " deletes=" << result.delete_count << " final_live=" << result.final_live << '\n'
      << "checked_queries=" << result.checked_queries << '/' << result.query_count
      << " missing_ids=" << result.missing_ids << " extra_ids=" << result.extra_ids << '\n';
  return result;
}
} // namespace deli_eval

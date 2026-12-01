#include "eval_runner.hpp"
#include <geos/geom/GeometryFactory.h>
#include <geos/io/WKTReader.h>
#include <fstream>
#include <iostream>
#include <sstream>
#include <functional>
#include <unistd.h>

using namespace deli_eval;
void expect(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
void throws_with(const std::function<void()>& action, const std::string& fragment) {
  try { action(); } catch (const std::exception& error) {
    expect(std::string(error.what()).find(fragment) != std::string::npos, error.what());
    return;
  }
  throw std::runtime_error("expected rejection: " + fragment);
}
void put(const std::string& path, const std::string& content) {
  std::ofstream file(path); file << content;
  expect(bool(file), "cannot write fixture");
}
std::string get(const std::string& path) {
  std::ifstream file(path); std::ostringstream content; content << file.rdbuf();
  expect(bool(file), "cannot read result"); return content.str();
}
int main(int argc, char** argv) {
  try {
    expect(argc == 2, "test needs a scratch prefix");
    std::string p = argv[1];
    auto factory = geos::geom::GeometryFactory::create();
    geos::io::WKTReader reader(*factory);
    put(p+".wkt", "\xEF\xBB\xBF# synthetic data\r\n"
        "POINT (0 0)\r\nPOINT (10 10)\nLINESTRING (-1 0, 1 0)\nPOINT (1 1)\n");
    put(p+".csv", "id,wkt\n7,\"LINESTRING (0 0, 1 1)\"\n8,\"POINT (2 2)\"\n");
    auto data = load_objects(p+".csv", reader, 0);
    expect(data.size() == 2 && data[0]->getGeometryType() == "LineString", "CSV WKT load");
    put(p+".queries", "\xEF\xBB\xBFquery_id,xmin,ymin,xmax,ymax,source_geometry_id\r\n"
        "10,-2,-2,2,2,0\r\n11,9,9,11,11,1\n");
    auto queries = load_queries(p+".queries", reader, 0);
    expect(queries.cases.size()==2 && queries.cases[0].query_id==10, "query IDs lost");
    put(p+".extended", "query_id,xmin,ymin,xmax,ymax,source_geometry_id,selectivity,k,mode\n"
        "37,-2,-2,2,2,999,0.1,1000,jts_strtree_knn\n");
    const auto extended=load_queries(p+".extended",reader,0);
    expect(extended.cases[0].query_id==37 && extended.cases[0].source_geometry_id==999,
           "original query CSV trailing metadata is unsupported");
    put(p+".q_wkt", "query_id,wkt\n42,\"POLYGON ((-1 -1, 2 -1, -1 2, -1 -1))\"\n");
    expect(load_queries(p+".q_wkt", reader, 0).cases[0].query_id==42, "WKT queries");
    put(p+".bad", "POINT (0 0)\nPOINT BAD\n");
    throws_with([&] { load_objects(p+".bad",reader,0); }, ":2:");
    expect(load_objects(p+".bad",reader,1).size()==1, "limit must bound input prefix");
    put(p+".bad", "POINT EMPTY\n");
    throws_with([&] { load_objects(p+".bad",reader,0); }, "empty");
    put(p+".bad", "query_id,xmin,ymin,xmax,ymax\n1,2,0,1,1\n");
    throws_with([&] { load_queries(p+".bad",reader,0); }, "bounds");
    put(p+".bad", "query_id,xmin,ymin,xmax,ymax\n1,0,0,1,1\n1,2,2,3,3\n");
    throws_with([&] { load_queries(p+".bad",reader,0); }, "duplicate");
    const auto corrupt=compare_answers({1,2},{2,3});
    expect(corrupt.missing==1 && corrupt.extra==1, "oracle must detect wrong answer IDs");
    const auto identical=compare_answers({1,2},{2,1});
    expect(identical.missing==0 && identical.extra==0, "set ordering changed oracle");
    expect(percentile({1,2,3,4},0.95)==4, "nearest-rank percentile");
    expect(percentile({},0.95)==0, "empty percentile");
    expect(csv_field("a,\"b") == "\"a,\"\"b\"", "CSV escaping");
    for (auto args : {std::vector<std::string>{"--block_size","0"},
        {"--initial_count","-1"}, {"--cell_size","nan"},
        {"--cost_beta_min","0.9","--cost_beta_max","0.1"},
        {"--check_correctness","2"}, {"--query_count","1junk"}}) {
      throws_with([&] { parse_config(args); }, "Invalid");
    }
    throws_with([&] { parse_config({"--unknown","1"}); }, "Unknown");
    Config config = parse_config({"--data_file",p+".wkt","--query_file",p+".queries",
        "--initial_count","2","--insert_fraction","0.5","--delete_fraction","0.25",
        "--output_prefix",p+".out","--export_answers","1","--block_size","2",
        "--local_delta_bound","1","--validate_every","1"});
    std::ostringstream log;
    const auto original_prefix=config.output_prefix;
    config.output_prefix=p+".linked";
    const auto alias=config.output_prefix+".summary.csv";
    ::unlink(alias.c_str());
    expect(::symlink((p+".wkt").c_str(),alias.c_str())==0, "cannot create symlink fixture");
    throws_with([&] { run(config,log); }, "overlap");
    ::unlink(alias.c_str());
    expect(::link((p+".wkt").c_str(),alias.c_str())==0, "cannot create hardlink fixture");
    throws_with([&] { run(config,log); }, "overlap");
    ::unlink(alias.c_str());
    config.output_prefix=original_prefix;
    auto staged = run(config, log);
    expect(staged.query_count==6 && staged.insert_count==2 && staged.delete_count==1,
           "staged operation counts");
    expect(staged.checked_queries==6 && staged.missing_ids==0 && staged.extra_ids==0,
           "GEOS oracle coverage");
    expect(staged.final_live==3, "staged final live count");
    auto answers=get(p+".out.answers.csv");
    expect(answers.find("1,initial,10,0")!=std::string::npos, "initial answer export");
    expect(answers.find("5,after_insert,10,2")!=std::string::npos, "inserted answer export");
    expect(get(p+".out.summary.csv").find("p95_ns")!=std::string::npos, "latency summary");
    expect(get(p+".out.config.csv").find("block_size,2")!=std::string::npos, "config export");
    put(p+".ops", "operation,id\nquery,10\ninsert,2\ndelete,0\nquery,10\nquery,11\n");
    config.workload_mode="replay"; config.operations_file=p+".ops";
    auto replay=run(config,log);
    expect(replay.query_count==3 && replay.insert_count==1 && replay.delete_count==1,
           "replay operation counts");
    expect(replay.final_live==2 && replay.checked_queries==3, "replay state");
    const auto before=get(p+".out.summary.csv");
    put(p+".ops", "insert,2\ndelete,2\ninsert,2\n");
    throws_with([&] { run(config,log); }, "fresh");
    expect(get(p+".out.summary.csv")==before, "invalid trace overwrote previous results");
    put(p+".ops", "query,999\n");
    throws_with([&] { run(config,log); }, "query ID");
    config.operations_file.clear(); config.workload_mode="mixed";
    config.mixed_operations=12; config.core.mixed_query_ratio=1;
    config.core.mixed_insert_ratio=0; config.core.mixed_delete_ratio=0;
    auto mixed=run(config,log);
    expect(mixed.query_count==12 && mixed.checked_queries==12, "mixed count");
    const auto deterministic=get(p+".out.answers.csv"); run(config,log);
    expect(get(p+".out.answers.csv")==deterministic, "seed is not reproducible");
    config.check_correctness=false; auto unchecked=run(config,log);
    expect(unchecked.checked_queries==0, "disabled oracle still claims checks");
    config.check_correctness=true; config.correctness_every_n=3;
    expect(run(config,log).checked_queries==4, "sampled oracle frequency");
    {
      std::istringstream rows(get(p+".out.summary.csv")); std::string row;
      std::size_t sampled_groups=0;
      while (std::getline(rows,row)) {
        const auto columns=csv_split(row);
        if (columns[0]=="query" || columns[0]=="all") {
          expect(columns[12]=="sampled_matched", "sampled checks look fully matched");
          ++sampled_groups;
        }
      }
      expect(sampled_groups==2, "missing query/all coverage rows");
    }
    config.core.mixed_query_ratio=0; config.core.mixed_insert_ratio=1;
    config.mixed_operations=3;
    throws_with([&] { run(config,log); }, "exhausted");
    config.workload_mode="staged"; config.output_prefix=p;
    // Existing input aliases a generated output path, which must be rejected.
    config.data_file=p+".summary.csv"; put(config.data_file,"POINT (0 0)\n");
    throws_with([&] { run(config,log); }, "overlap");
    config.data_file=p+".wkt"; config.output_prefix=p+".out";
    config.partition_training_query_file=p+".queries";
    throws_with([&] { run(config,log); }, "Calibration");
    put(p+".training", "query_id,xmin,ymin,xmax,ymax\n90,-3,-3,3,3\n");
    config.partition_training_query_file=p+".training";
    config.correctness_every_n=1;
    config.core.cost_partition_min_block_size=1; config.core.cost_partition_max_block_size=4;
    config.core.cost_partition_step=1;
    expect(run(config,log).checked_queries==6, "held-out calibration run");
    std::cout << "PASS: file loading, config, staged/mixed/replay, oracle and CSV export\n";
  } catch (const std::exception& error) {
    std::cerr << "FAIL: " << error.what() << '\n'; return 1;
  }
}

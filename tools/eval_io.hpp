#pragma once
#include "eval_config.hpp"
#include <geos/io/WKTReader.h>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sys/stat.h>

namespace deli_eval {
inline std::string trim(const std::string& text) {
  auto first=text.find_first_not_of(" \t\r\n");
  return first==std::string::npos ? "" : text.substr(first,text.find_last_not_of(" \t\r\n")-first+1);
}
inline std::string lower(std::string text) {
  for (char& c : text) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}
inline std::string clean_line(std::string text) {
  if (text.compare(0,3,"\xEF\xBB\xBF")==0) text.erase(0,3);
  return trim(text);
}
inline bool starts_wkt(const std::string& text) {
  const auto v=lower(trim(text));
  for (const std::string type : {"point","linestring","polygon","multipoint",
          "multilinestring","multipolygon","geometrycollection"}) {
    if (v.compare(0,type.size(),type)==0 && v.size()>type.size() &&
        (std::isspace(static_cast<unsigned char>(v[type.size()])) || v[type.size()]=='('))
      return true;
  }
  return false;
}
inline std::vector<std::string> csv_split(const std::string& line) {
  std::vector<std::string> result;
  std::string value;
  bool quoted=false, closed=false, started=false;
  for (std::size_t i=0; i<line.size(); ++i) {
    const char c=line[i];
    if (quoted) {
      if (c=='"') {
        if (i+1<line.size() && line[i+1]=='"') { value+='"'; ++i; }
        else { quoted=false; closed=true; }
      } else value+=c;
    } else if (c==',') {
      result.push_back(closed ? value : trim(value));
      value.clear(); closed=false; started=false;
    } else if (c=='"') {
      if (started || closed || !trim(value).empty())
        throw std::invalid_argument("Invalid CSV quote");
      value.clear(); quoted=true; started=true;
    } else if (closed) {
      if (!std::isspace(static_cast<unsigned char>(c)))
        throw std::invalid_argument("Invalid text after CSV closing quote");
    } else {
      value+=c;
      if (!std::isspace(static_cast<unsigned char>(c))) started=true;
    }
  }
  if (quoted) throw std::invalid_argument("Invalid unterminated CSV quote (multiline records unsupported)");
  result.push_back(closed ? value : trim(value));
  return result;
}
inline bool wkt_header(const std::vector<std::string>& fields) {
  for (auto field : fields) {
    field=lower(trim(field));
    if (field=="wkt" || field=="geometry") return true;
  }
  return false;
}
inline std::string wkt_cell(const std::vector<std::string>& fields) {
  std::string result;
  for (const auto& field : fields) {
    if (starts_wkt(field)) {
      if (!result.empty()) throw std::invalid_argument("Multiple WKT columns");
      result=trim(field);
    }
  }
  if (result.empty()) throw std::invalid_argument("No WKT geometry found");
  return result;
}
inline deli::GeometryPtr read_geometry(const std::string& wkt, geos::io::WKTReader& reader) {
  // GEOS readers can stop after one geometry. Reject trailing text explicitly.
  const auto open=wkt.find('(');
  if (open!=std::string::npos) {
    int depth=0; std::size_t end=open;
    for (; end<wkt.size(); ++end) {
      if (wkt[end]=='(') ++depth;
      if (wkt[end]==')' && --depth==0) { ++end; break; }
    }
    if (depth!=0 || !trim(wkt.substr(end)).empty())
      throw std::invalid_argument("Invalid WKT parentheses or trailing text");
  }
  deli::GeometryPtr geometry(reader.read(wkt));
  if (!geometry || geometry->isEmpty()) throw std::invalid_argument("empty geometry");
  if (!geometry->isValid()) throw std::invalid_argument("Invalid geometry topology");
  return geometry;
}
inline std::vector<deli::GeometryPtr> load_objects(
    const std::string& path, geos::io::WKTReader& reader, std::size_t limit) {
  std::ifstream input(path);
  if (!input) throw std::runtime_error("Cannot open data file: "+path);
  std::vector<deli::GeometryPtr> objects;
  std::string line; std::size_t line_number=0; bool first=true;
  while ((!limit || objects.size()<limit) && std::getline(input,line)) {
    ++line_number; line=clean_line(line);
    if (line.empty() || line[0]=='#') continue;
    try {
      std::string wkt;
      if (starts_wkt(line)) wkt=line;
      else {
        const auto fields=csv_split(line);
        if (first && wkt_header(fields)) { first=false; continue; }
        wkt=wkt_cell(fields);
      }
      first=false;
      objects.push_back(read_geometry(wkt,reader));
    } catch (const std::exception& error) {
      throw std::runtime_error(path+":"+std::to_string(line_number)+": "+error.what());
    }
  }
  if (input.bad()) throw std::runtime_error("Error reading "+path);
  if (objects.empty()) throw std::runtime_error("No nonempty geometries in "+path);
  return objects;
}
struct Queries {
  std::vector<deli::GeometryPtr> owned;
  std::vector<deli::QueryCase> cases;
};
inline Queries load_queries(const std::string& path, geos::io::WKTReader& reader,
                            std::size_t limit) {
  std::ifstream input(path);
  if (!input) throw std::runtime_error("Cannot open query file: "+path);
  Queries result;
  std::unordered_set<std::size_t> seen;
  std::string line; std::size_t line_number=0; bool first=true;
  while ((!limit || result.cases.size()<limit) && std::getline(input,line)) {
    ++line_number; line=clean_line(line);
    if (line.empty() || line[0]=='#') continue;
    try {
      deli::QueryCase q; std::string wkt;
      q.query_id=result.cases.size();
      if (starts_wkt(line)) wkt=line;
      else {
        auto fields=csv_split(line);
        if (first && (lower(fields[0])=="query_id" || wkt_header(fields))) {
          first=false; continue;
        }
        if (fields.size()>=5) {
          q.query_id=unsigned_value(fields[0]);
          q.xmin=real_value(fields[1]); q.ymin=real_value(fields[2]);
          q.xmax=real_value(fields[3]); q.ymax=real_value(fields[4]);
          if (q.xmin>=q.xmax || q.ymin>=q.ymax)
            throw std::invalid_argument("Invalid rectangle bounds (min must be below max)");
          if (fields.size()>=6) q.source_geometry_id=unsigned_value(fields[5]);
          std::ostringstream shape; shape << std::setprecision(17)
            << "POLYGON ((" << q.xmin << ' ' << q.ymin << ", " << q.xmax << ' ' << q.ymin
            << ", " << q.xmax << ' ' << q.ymax << ", " << q.xmin << ' ' << q.ymax
            << ", " << q.xmin << ' ' << q.ymin << "))";
          wkt=shape.str();
        } else {
          wkt=wkt_cell(fields);
          if (fields.size()==2) q.query_id=unsigned_value(fields[0]);
          else if (fields.size()!=1) throw std::invalid_argument("Expected query_id,wkt");
        }
      }
      first=false;
      if (!seen.insert(q.query_id).second) throw std::invalid_argument("duplicate query ID");
      result.owned.push_back(read_geometry(wkt,reader));
      q.geometry=result.owned.back().get();
      const auto& e=*q.geometry->getEnvelopeInternal();
      q.xmin=e.getMinX(); q.ymin=e.getMinY(); q.xmax=e.getMaxX(); q.ymax=e.getMaxY();
      result.cases.push_back(q);
    } catch (const std::exception& error) {
      throw std::runtime_error(path+":"+std::to_string(line_number)+": "+error.what());
    }
  }
  if (input.bad()) throw std::runtime_error("Error reading "+path);
  if (result.cases.empty()) throw std::runtime_error("No queries in "+path);
  return result;
}
inline void validate_calibration(const Queries& evaluation, const Queries& training) {
  for (const auto& a : evaluation.cases) for (const auto& b : training.cases) {
    if (a.xmin==b.xmin && a.ymin==b.ymin && a.xmax==b.xmax && a.ymax==b.ymax &&
        a.geometry->equals(b.geometry)) {
      throw std::invalid_argument("Calibration/evaluation contain identical query geometry");
    }
  }
}
inline std::vector<std::string> output_paths(const Config& c) {
  std::vector<std::string> paths{c.output_prefix+".summary.csv",
      c.output_prefix+".operations.csv",c.output_prefix+".config.csv"};
  if (c.export_answers) paths.push_back(c.output_prefix+".answers.csv");
  return paths;
}
// C++14 Linux target: canonicalize parent paths and detect existing hardlinks too.
inline std::string canonical_path(const std::string& path) {
  std::unique_ptr<char,decltype(&std::free)> existing(::realpath(path.c_str(),nullptr),&std::free);
  if (existing) return existing.get();
  const auto slash=path.find_last_of('/');
  const std::string parent=slash==std::string::npos ? "." : (slash==0 ? "/" : path.substr(0,slash));
  const std::string name=slash==std::string::npos ? path : path.substr(slash+1);
  std::unique_ptr<char,decltype(&std::free)> dir(::realpath(parent.c_str(),nullptr),&std::free);
  if (!dir || name.empty()) throw std::runtime_error("Cannot resolve path/parent: "+path);
  return std::string(dir.get())+"/"+name;
}
inline bool same_file(const std::string& a,const std::string& b) {
  if (canonical_path(a)==canonical_path(b)) return true;
  struct stat sa{},sb{};
  return ::stat(a.c_str(),&sa)==0 && ::stat(b.c_str(),&sb)==0 &&
         sa.st_dev==sb.st_dev && sa.st_ino==sb.st_ino;
}
inline void validate_output_paths(const Config& c) {
  const auto paths=output_paths(c);
  for (std::size_t i=0;i<paths.size();++i) {
    for (const auto& input : {c.data_file,c.query_file,c.partition_training_query_file,c.operations_file})
      if (!input.empty() && same_file(paths[i],input))
        throw std::invalid_argument("Input/output paths overlap: "+paths[i]);
    for (std::size_t j=0;j<i;++j)
      if (same_file(paths[i],paths[j])) throw std::invalid_argument("Output paths overlap");
  }
}
} // namespace deli_eval

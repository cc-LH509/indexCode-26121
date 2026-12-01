// Dataset statistics using the exact same loader and double Morton keys as DELI.
#include "eval_io.hpp"
#include <deli/projection.hpp>
#include <geos/geom/GeometryFactory.h>
#include <iostream>

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--help") {
    std::cout << "Usage: deli_characterize --data_file objects.wkt --output_csv metrics.csv\n"
                 "  --limit N (0: all records; default 0)\n"
                 "  --cell_xmin X --cell_ymin Y --cell_size S (DELI grid defaults)\n"
                 "Output: metric,value CSV. Output parent must exist; existing output is replaced.\n";
    return 0;
  }
  try {
    deli::Options options;
    std::string input_path, output_path;
    std::size_t limit = 0;
    std::unordered_set<std::string> seen;
    for (int i = 1; i < argc; i += 2) {
      const std::string key = argv[i];
      if (i + 1 == argc) throw std::invalid_argument("Missing value for " + key);
      if (!seen.insert(key).second) throw std::invalid_argument("Duplicate option: " + key);
      const std::string value = argv[i + 1];
      if (key == "--data_file") input_path = value;
      else if (key == "--output_csv") output_path = value;
      else if (key == "--limit") limit = deli_eval::unsigned_value(value);
      else if (key == "--cell_xmin") options.cell_xmin = deli_eval::real_value(value);
      else if (key == "--cell_ymin") options.cell_ymin = deli_eval::real_value(value);
      else if (key == "--cell_size") options.cell_size = deli_eval::real_value(value);
      else throw std::invalid_argument("Unknown option: " + key);
    }
    if (input_path.empty() || output_path.empty() || options.cell_size <= 0)
      throw std::invalid_argument("Require data_file, output_csv and positive cell_size");
    if (deli_eval::same_file(input_path, output_path))
      throw std::invalid_argument("Output must differ from input");

    auto factory = geos::geom::GeometryFactory::create();
    geos::io::WKTReader reader(*factory);
    const auto objects = deli_eval::load_objects(input_path, reader, limit);
    if (limit && objects.size() != limit)
      throw std::invalid_argument("Dataset shorter than requested --limit");
    std::vector<double> starts, ends;
    starts.reserve(objects.size()); ends.reserve(objects.size());
    std::map<std::string, std::size_t> types;
    geos::geom::Envelope bounds;
    long double vertices = 0, area_sum = 0, span_sum = 0;
    long double max_area = 0, max_span = 0;
    std::size_t max_vertices = 0;
    for (std::size_t i = 0; i < objects.size(); ++i) {
      const auto& geometry = objects[i];
      const auto meta = deli::make_metadata(i, geometry.get(), options);
      const auto& envelope = meta.envelope;
      const long double area = static_cast<long double>(envelope.getWidth()) * envelope.getHeight();
      const long double span = static_cast<long double>(meta.zmax) - meta.zmin;
      if (!std::isfinite(area) || !std::isfinite(span) || span < 0)
        throw std::invalid_argument("Nonfinite area or invalid interval");
      starts.push_back(meta.zmin); ends.push_back(meta.zmax);
      bounds.expandToInclude(envelope);
      ++types[geometry->getGeometryType()];
      const auto points = geometry->getNumPoints();
      vertices += points; max_vertices = std::max(max_vertices, points);
      area_sum += area; max_area = std::max(max_area, area);
      span_sum += span; max_span = std::max(max_span, span);
    }
    auto sorted_starts = starts, sorted_ends = ends;
    std::sort(sorted_starts.begin(), sorted_starts.end());
    std::sort(sorted_ends.begin(), sorted_ends.end());
    std::vector<std::size_t> overlaps;
    overlaps.reserve(objects.size());
    long double overlap_sum = 0;
    for (std::size_t i = 0; i < objects.size(); ++i) {
      // Closed intervals: endpoint equality counts as overlap; exclude self.
      const auto entered = std::upper_bound(sorted_starts.begin(), sorted_starts.end(), ends[i]) - sorted_starts.begin();
      const auto left = std::lower_bound(sorted_ends.begin(), sorted_ends.end(), starts[i]) - sorted_ends.begin();
      const auto count = static_cast<std::size_t>(entered - left - 1);
      overlaps.push_back(count); overlap_sum += count;
    }
    std::sort(overlaps.begin(), overlaps.end());
    const long double n = objects.size();
    const long double domain_area = static_cast<long double>(bounds.getWidth()) * bounds.getHeight();
    const long double domain_span = static_cast<long double>(sorted_ends.back()) - sorted_starts.front();
    std::ofstream output(output_path);
    if (!output) throw std::runtime_error("Cannot open output: " + output_path);
    output << std::setprecision(20) << "metric,value\n";
    auto metric = [&](const std::string& name, long double value) {
      output << name << ',' << value << '\n';
    };
    metric("object_count", n);
    for (const auto& type : types) metric("geometry_type." + type.first, type.second);
    metric("coordinate_count", vertices);
    metric("mean_vertices", vertices / n); metric("max_vertices", max_vertices);
    metric("mean_mbr_area", area_sum / n); metric("max_mbr_area", max_area);
    metric("mean_sfc_span", span_sum / n); metric("max_sfc_span", max_span);
    metric("overlap_pairs", overlap_sum / 2);
    metric("mean_interval_overlaps", overlap_sum / n);
    metric("p95_interval_overlaps", overlaps[static_cast<std::size_t>(std::ceil(.95L * n)) - 1]);
    metric("max_interval_overlaps", overlaps.back());
    metric("pair_overlap_fraction", n > 1 ? overlap_sum / n / (n - 1) : 0);
    output << "mean_normalized_mbr_area,";
    if (domain_area > 0) output << area_sum / n / domain_area;
    output << "\nmean_normalized_sfc_span,";
    if (domain_span > 0) output << span_sum / n / domain_span;
    output << '\n';
    metric("bbox_minx", bounds.getMinX()); metric("bbox_miny", bounds.getMinY());
    metric("bbox_maxx", bounds.getMaxX()); metric("bbox_maxy", bounds.getMaxY());
    metric("zmin", sorted_starts.front()); metric("zmax", sorted_ends.back());
    metric("cell_xmin", options.cell_xmin); metric("cell_ymin", options.cell_ymin);
    metric("cell_size", options.cell_size);
    output.flush();
    if (!output) throw std::runtime_error("Error writing output: " + output_path);
    std::cout << "objects=" << objects.size() << " output=" << output_path << '\n';
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "deli_characterize: " << error.what() << '\n';
    return 1;
  }
}

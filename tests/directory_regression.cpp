#include <deli/index.hpp>
#include <geos/geom/GeometryFactory.h>
#include <geos/io/WKTReader.h>
#include <iostream>
using namespace deli;
using LocalBoundedCompactQueryOverlay = deli::DeliIndex;

namespace endpoint_filter_test {
struct Metadata {
  std::vector<GeometryMeta> rows;
  mutable std::size_t materializations = 0;
  const GeometryMeta& operator[](ObjectId oid) const {
    ++materializations;
    return rows[oid];
  }
  std::size_t size() const { return rows.size(); }
};
const GeometryMeta& metadata_interval(const Metadata& metadata, ObjectId oid) {
  return metadata.rows[oid];
}
void release_dead_metadata(const Metadata&, ObjectId) {}

bool avoids_envelope_materialization() {
  Options options;
  options.block_size = 16;
  options.predicate_shortcuts = false;
  auto factory = geos::geom::GeometryFactory::create();
  geos::io::WKTReader reader(*factory);
  std::vector<GeometryPtr> geometries;
  geometries.emplace_back(reader.read("POINT (0 0)"));
  geometries.emplace_back(reader.read("POINT (100 100)"));
  GeometryPtr query_geometry(reader.read("POINT (50 50)"));
  QueryCase query;
  query.geometry = query_geometry.get();
  double qmin, qmax;
  curve_shape_projection(query.geometry, "z", options.cell_xmin,
                         options.cell_ymin, options.cell_size, options.cell_size, qmin, qmax);
  Metadata metadata;
  for (ObjectId oid : {ObjectId{0}, ObjectId{1}}) {
    GeometryMeta meta;
    meta.object_id = oid;
    meta.zmin = meta.zmax = oid == 0
        ? std::nextafter(qmin, -std::numeric_limits<double>::infinity())
        : std::nextafter(qmax, std::numeric_limits<double>::infinity());
    meta.envelope = geos::geom::Envelope(0, 100, 0, 100);
    metadata.rows.push_back(meta);
  }
  BasicLocalBoundedCompactQueryOverlay<Metadata> index(options, geometries, metadata);
  index.bulk_load({0, 1});
  if (metadata.materializations != 2) return false;
  metadata.materializations = 0;
  const auto result = index.query(query);
  return result.answers.empty() && metadata.materializations == 0;
}
}  // namespace endpoint_filter_test

int main() {
  Options options;
  options.block_size = 1;
  options.local_delta_bound = 1;
  options.delete_compact_fraction = 0.25;
  options.cost_adaptive_partition = false;

  auto factory = geos::geom::GeometryFactory::create();
  geos::io::WKTReader reader(*factory);
  std::vector<GeometryPtr> geometries;
  std::vector<GeometryMeta> metadata;
  for (double z : {1.0, 2.0, 3.0, 0.5}) {
    GeometryPtr geometry(reader.read("POINT (0 0)"));
    GeometryMeta meta;
    meta.object_id = geometries.size();
    meta.zmin = z;
    meta.zmax = z;
    meta.envelope = *geometry->getEnvelopeInternal();
    metadata.push_back(meta);
    geometries.push_back(std::move(geometry));
  }

  LocalBoundedCompactQueryOverlay index(options, geometries, metadata);
  index.bulk_load({0, 1, 2});
  std::string reason;
  if (!index.erase(1) || !index.insert(3) ||
      !index.validate_index(&reason)) {
    std::cerr << "directory lost order after empty-middle-block reuse: "
              << reason << '\n';
    return 1;
  }
  if (!endpoint_filter_test::avoids_envelope_materialization()) {
    std::cerr << "interval-rejected records must not materialize geometry envelopes\n";
    return 2;
  }
  return 0;
}

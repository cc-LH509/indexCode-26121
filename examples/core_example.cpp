#include <deli/index.hpp>
#include <geos/geom/GeometryFactory.h>
#include <geos/io/WKTReader.h>
#include <iostream>

int main() {
  auto factory = geos::geom::GeometryFactory::create();
  geos::io::WKTReader reader(*factory);
  deli::Options options;
  std::vector<deli::GeometryPtr> objects;
  for (const char* wkt : {"POINT (0 0)", "POINT (10 10)",
                          "LINESTRING (-1 0, 1 0)"}) {
    objects.emplace_back(reader.read(wkt));
  }
  std::vector<deli::GeometryMeta> metadata;
  for (deli::ObjectId id = 0; id < objects.size(); ++id) {
    metadata.push_back(deli::make_metadata(id, objects[id].get(), options));
  }
  auto query_geometry = reader.read(
      "POLYGON ((-2 -2, 2 -2, 2 2, -2 2, -2 -2))");
  deli::QueryCase query;
  query.geometry = query_geometry.get();
  std::vector<deli::QueryCase> calibration{query};
  deli::DeliIndex index(options, objects, metadata, true, &calibration);
  index.bulk_load({0, 1});
  if (!index.insert(2) || !index.erase(0)) return 1;
  const auto result = index.query(query);
  if (result.answers != std::unordered_set<deli::ObjectId>{2}) return 2;
  std::string reason;
  if (!index.validate_index(&reason)) {
    std::cerr << reason << '\n';
    return 3;
  }
  std::cout << "answer_ids: 2\n"
            << "live_objects: " << index.live_count() << '\n'
            << "blocks: " << index.block_count() << '\n';
}

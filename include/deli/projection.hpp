#pragma once
#include "types.hpp"

namespace deli {
// Portable 32-bit x/y Morton encoding, equivalent to Encoder<double>::encode_z.
// X occupies the even bits, Y the odd bits. No Hilbert or libmorton dependency.
inline std::uint64_t spread_morton_bits(std::uint32_t coordinate) {
  std::uint64_t v = coordinate;
  v = (v | (v << 16)) & UINT64_C(0x0000FFFF0000FFFF);
  v = (v | (v << 8))  & UINT64_C(0x00FF00FF00FF00FF);
  v = (v | (v << 4))  & UINT64_C(0x0F0F0F0F0F0F0F0F);
  v = (v | (v << 2))  & UINT64_C(0x3333333333333333);
  v = (v | (v << 1))  & UINT64_C(0x5555555555555555);
  return v;
}
inline std::uint32_t grid_coordinate(double v, double origin, double cell) {
  const double scaled = (v - origin) / cell;
  if (!std::isfinite(cell) || cell <= 0 || !std::isfinite(scaled) ||
      scaled < 0 || scaled >= 4294967296.0) {
    throw std::out_of_range("Coordinate outside the configured 32-bit Morton grid");
  }
  return static_cast<std::uint32_t>(scaled);
}
inline double morton_key(double x, double y, double xmin, double ymin,
                         double xcell, double ycell) {
  const auto ix = grid_coordinate(x, xmin, xcell);
  const auto iy = grid_coordinate(y, ymin, ycell);
  // Preserve the original implementation's double key representation.
  return static_cast<double>(spread_morton_bits(ix) | (spread_morton_bits(iy) << 1));
}
inline void curve_shape_projection(Geometry* geometry, const std::string& curve,
    double xmin, double ymin, double xcell, double ycell,
    double& zmin, double& zmax) {
  if (!geometry || geometry->isEmpty() || curve != "z") {
    throw std::invalid_argument("DELI requires nonempty geometry and Z-order");
  }
  const auto& e = *geometry->getEnvelopeInternal();
  zmin = morton_key(e.getMinX(), e.getMinY(), xmin, ymin, xcell, ycell);
  zmax = morton_key(e.getMaxX(), e.getMaxY(), xmin, ymin, xcell, ycell);
}
inline GeometryMeta make_metadata(ObjectId oid, Geometry* geometry,
                                  const Options& options) {
  GeometryMeta result;
  result.object_id = oid;
  curve_shape_projection(geometry, "z", options.cell_xmin, options.cell_ymin,
                         options.cell_size, options.cell_size,
                         result.zmin, result.zmax);
  result.envelope = *geometry->getEnvelopeInternal();
  return result;
}
}  // namespace deli

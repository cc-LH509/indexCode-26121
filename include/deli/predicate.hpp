#ifndef DELI_RECTANGLE_PREDICATE_SHORTCUT_H
#define DELI_RECTANGLE_PREDICATE_SHORTCUT_H

#include <geos/geom/Coordinate.h>
#include <geos/geom/Envelope.h>
#include <geos/geom/Geometry.h>

namespace deli { namespace predicate_detail {

enum class RectangleShortcutKind {
  None = 0,
  EnvelopeContains = 1,
  GeometryVertex = 2,
};

inline bool envelope_contains(const geos::geom::Envelope& outer,
                              const geos::geom::Envelope& inner) {
  return outer.getMinX() <= inner.getMinX() &&
         outer.getMaxX() >= inner.getMaxX() &&
         outer.getMinY() <= inner.getMinY() &&
         outer.getMaxY() >= inner.getMaxY();
}

inline RectangleShortcutKind rectangle_query_candidate_shortcut(
    bool shortcuts_enabled, bool geometry_vertex_witness_enabled,
    const geos::geom::Envelope& query_envelope,
    const geos::geom::Envelope& candidate_envelope,
    const geos::geom::Geometry* candidate) {
  if (!shortcuts_enabled) {
    return RectangleShortcutKind::None;
  }
  if (envelope_contains(query_envelope, candidate_envelope)) {
    return RectangleShortcutKind::EnvelopeContains;
  }
  const geos::geom::Coordinate* vertex =
      geometry_vertex_witness_enabled && candidate != nullptr
          ? candidate->getCoordinate()
          : nullptr;
  if (vertex != nullptr && vertex->x >= query_envelope.getMinX() &&
      vertex->x <= query_envelope.getMaxX() &&
      vertex->y >= query_envelope.getMinY() &&
      vertex->y <= query_envelope.getMaxY()) {
    return RectangleShortcutKind::GeometryVertex;
  }
  return RectangleShortcutKind::None;
}

} }  // namespace deli::predicate_detail

#include "types.hpp"
namespace deli {
using predicate_detail::RectangleShortcutKind;
inline bool envelopes_intersect(const geos::geom::Envelope& a,
                         const geos::geom::Envelope& b) {
  return !(a.getMaxX() < b.getMinX() || b.getMaxX() < a.getMinX() ||
           a.getMaxY() < b.getMinY() || b.getMaxY() < a.getMinY());
}

inline bool envelope_contains(const geos::geom::Envelope& outer,
                       const geos::geom::Envelope& inner) {
  return predicate_detail::envelope_contains(outer, inner);
}

inline bool rectangle_query_contains_candidate_envelope(
    const Options& options, const geos::geom::Envelope& query_envelope,
    const geos::geom::Envelope& candidate_envelope) {
  return options.predicate_shortcuts &&
         predicate_detail::envelope_contains(query_envelope, candidate_envelope);
}

inline RectangleShortcutKind rectangle_query_candidate_shortcut(
    const Options& options, bool enabled,
    const geos::geom::Envelope& query_envelope,
    const geos::geom::Envelope& candidate_envelope,
    const Geometry* candidate) {
  return predicate_detail::rectangle_query_candidate_shortcut(
      enabled && options.predicate_shortcuts,
      options.representative_point_shortcuts, query_envelope,
      candidate_envelope, candidate);
}


inline bool account_rectangle_shortcut(RectangleShortcutKind kind,
                                std::size_t& predicate_shortcuts,
                                std::size_t& envelope_shortcuts,
                                std::size_t& representative_shortcuts) {
  if (kind == RectangleShortcutKind::None) {
    return false;
  }
  ++predicate_shortcuts;
  if (kind == RectangleShortcutKind::EnvelopeContains) {
    ++envelope_shortcuts;
  } else {
    ++representative_shortcuts;
  }
  return true;
}

inline bool timed_geos_intersects(const Geometry* query, const Geometry* candidate,
                           std::size_t& exact_calls,
                           long long& geos_exact_ns) {
  ++exact_calls;
  const auto start = std::chrono::high_resolution_clock::now();
  const bool result = query->intersects(candidate);
  const auto end = std::chrono::high_resolution_clock::now();
  geos_exact_ns += ns_count(end - start);
  return result;
}

}  // namespace deli

#endif

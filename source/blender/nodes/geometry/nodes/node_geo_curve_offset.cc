/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_curves.hh"
#include "FN_field_evaluation.hh"
#include "GEO_foreach_geometry.hh"
#include "GEO_resample_curves.hh"
#include "node_geometry_util.hh"

#include "clipper2/clipper.offset.h"

#include <algorithm>
#include <cmath>
#include <cinttypes>
#include <cstdlib>
#include <map>
#include <optional>
#include <vector>

namespace blender::nodes::node_geo_curve_offset_cc {

static EnumPropertyItem mode_items[] = {
  {GEO_NODE_CURVE_OFFSET_MODE_SINGLE_SIDED,
   "SINGLE_SIDED",
   0,
   N_("Single Sided"),
   N_("Offset the curve to a single parallel curve on one side. Open curves keep a butt end on "
       "that side; cyclic curves become one concentric loop (inset or outset).")},
  {GEO_NODE_CURVE_OFFSET_MODE_DOUBLE_SIDED,
   "DOUBLE_SIDED",
   0,
   N_("Double Sided"),
   N_("Offset the curve on both sides. Open curves become a closed band with end caps; cyclic "
       "curves become a ring (an inner and an outer concentric loop).")},
  {0, nullptr, 0, nullptr, nullptr}
};

static EnumPropertyItem join_items[] = {
  {GEO_NODE_CURVE_OFFSET_JOIN_ROUND, "ROUND", 0, N_("Round"), N_("Round the joins at each corner of the offset curve")},
  {GEO_NODE_CURVE_OFFSET_JOIN_BEVEL, "BEVEL", 0, N_("Bevel"), N_("Flatten the joins at each corner of the offset curve")},
  {GEO_NODE_CURVE_OFFSET_JOIN_MITER, "MITER", 0, N_("Miter"), N_("Extend the joins at each corner of the offset curve to a point")},
  {GEO_NODE_CURVE_OFFSET_JOIN_SQUARE, "SQUARE", 0, N_("Square"), N_("Square the joins at each corner of the offset curve")},
  {0, nullptr, 0, nullptr, nullptr}
};

static EnumPropertyItem end_items[] = {
  {GEO_NODE_CURVE_OFFSET_END_ROUND, "ROUND", 0, N_("Round"), N_("Extend the ends of open curves with a round cap")},
  {GEO_NODE_CURVE_OFFSET_END_SQUARE, "SQUARE", 0, N_("Square"), N_("Extend the ends of open curves with a square cap")},
  {GEO_NODE_CURVE_OFFSET_END_BUTT, "BUTT", 0, N_("Butt"), N_("End the open curve at exactly the offset distance")},
  {0, nullptr, 0, nullptr, nullptr}
};

static void node_declare(NodeDeclarationBuilder &b)
{
  b.use_custom_socket_order();
  b.allow_any_socket_order();
  b.add_input<decl::Geometry>("Curve"_ustr)
    .supported_type({GeometryComponent::Type::Curve})
    .description(N_("Offset the curve by the given distance"));
  b.add_output<decl::Geometry>("Curve"_ustr).propagate_all_geometry().align_with_previous();

  b.add_input<decl::Float>("Offset"_ustr)
    .subtype(PropertySubType::PROP_DISTANCE)
    .default_value(0.1f)
    .evaluated_geometry_field()
    .description(N_("Distance to offset the curve by, evaluated once per curve, so it can be "
                    "driven by any field, for example per instance. This works in 2D using the "
                    "X and Y coordinates."));
  b.add_input<decl::Int>("Group ID"_ustr)
    .default_value(0)
    .evaluated_geometry_field()
    .description(N_("Curves sharing the same group ID are offset together as one polygon set: "
                    "offsets between them are computed with hole and nesting semantics, so a "
                    "group of an outer loop and an inner hole expands or shrinks as one shape. "
                    "The Offset of the first curve in each group is used for the whole group. "
                    "Single Sided open curves are unaffected."));
  b.add_input<decl::Menu>("Mode"_ustr)
    .static_items(mode_items)
    .default_value(GEO_NODE_CURVE_OFFSET_MODE_SINGLE_SIDED)
    .optional_label()
    .description(N_("How to offset the curve. Single Sided produces one parallel curve on a "
                    "single side of the curve. Double Sided offsets the curve on both sides, "
                    "producing an outline on each side of it."));
  b.add_input<decl::Menu>("Join"_ustr)
    .static_items(join_items)
    .default_value(GEO_NODE_CURVE_OFFSET_JOIN_ROUND)
    .optional_label()
    .description(N_("How the corners of the offset curve are joined."));
  b.add_input<decl::Menu>("End"_ustr)
    .static_items(end_items)
    .default_value(GEO_NODE_CURVE_OFFSET_END_ROUND)
    .optional_label()
    .description(N_("How the ends of open curves are capped in Double Sided mode. Single Sided "
                    "open curves always get a butt end; the value is ignored for cyclic curves."));
  b.add_input<decl::Float>("Miter Limit"_ustr)
    .subtype(PropertySubType::PROP_FACTOR)
    .min(0.0f)
    .default_value(2.0f)
    .description(N_("How far miter joins may extend relative to the offset distance. Lower values "
                    "clip long, pointed joins into bevels."));
  b.add_input<decl::Float>("Arc Tolerance"_ustr)
    .subtype(PropertySubType::PROP_DISTANCE)
    .min(0.0f)
    .default_value(0.0f)
    .description(N_("Maximum distance between a round arc and its polyline approximation. Zero "
                    "lets the offset algorithm choose automatically."));
}

namespace {

/**
 * Scale factor used to convert Blender's float curve coordinates into Clipper2's 64-bit integer
 * coordinate space. Clipper2 works entirely in fixed-width integer space, so a consistent scale is
 * required in both directions.
 */
static const int64_t COORD_SCALE = 1000000; // 1e6

static Clipper2Lib::JoinType to_clipper_join(GeometryNodeCurveOffsetJoin join)
{
  switch (join) {
    case GEO_NODE_CURVE_OFFSET_JOIN_ROUND:
      return Clipper2Lib::JoinType::Round;
    case GEO_NODE_CURVE_OFFSET_JOIN_BEVEL:
      return Clipper2Lib::JoinType::Bevel;
    case GEO_NODE_CURVE_OFFSET_JOIN_MITER:
      return Clipper2Lib::JoinType::Miter;
    case GEO_NODE_CURVE_OFFSET_JOIN_SQUARE:
      return Clipper2Lib::JoinType::Square;
  }
  return Clipper2Lib::JoinType::Round;
}

static Clipper2Lib::EndType to_clipper_end(GeometryNodeCurveOffsetEnd end)
{
  switch (end) {
    case GEO_NODE_CURVE_OFFSET_END_ROUND:
      return Clipper2Lib::EndType::Round;
    case GEO_NODE_CURVE_OFFSET_END_SQUARE:
      return Clipper2Lib::EndType::Square;
    case GEO_NODE_CURVE_OFFSET_END_BUTT:
      return Clipper2Lib::EndType::Butt;
  }
  return Clipper2Lib::EndType::Round;
}

/**
 * Result of offsetting one curve: the new points and whether the result is cyclic. Cyclic
 * paths are stored in Clipper2's closed format (first point is NOT repeated at the end);
 * open paths (Single Sided on open curves) have distinct first and last points.
 */
struct CurveOffsetResult {
  Clipper2Lib::Path64 points;
  bool cyclic;
};

/**
 * Run a single Clipper2 offset on one path and return the solution loops. An empty list is
 * returned when Clipper2 reports an error (for example an over-inset loop that disappears).
 */
static Clipper2Lib::Paths64 run_offset(const Clipper2Lib::Path64 &path,
                                       Clipper2Lib::JoinType join,
                                       Clipper2Lib::EndType end,
                                       double miter_limit,
                                       double arc_tolerance,
                                       int64_t delta_s)
{
  Clipper2Lib::Paths64 solution;
  Clipper2Lib::ClipperOffset co(miter_limit, arc_tolerance);
  co.AddPath(path, join, end);
  co.Execute(double(delta_s), solution);
  if (co.ErrorCode() != 0) {
    return {};
  }
  return solution;
}

/**
 * Index of the vertex of `path` closest to point `p`.
 */
static int nearest_index(const Clipper2Lib::Path64 &path, const Clipper2Lib::Point64 &p)
{
  int best = 0;
  double best_d = -1.0;
  for (int i = 0; i < int(path.size()); i++) {
    const double dx = double(path[i].x - p.x);
    const double dy = double(path[i].y - p.y);
    const double d = dx * dx + dy * dy;
    if (best_d < 0.0 || d < best_d) {
      best_d = d;
      best = i;
    }
  }
  return best;
}

/**
 * Position of the butt-end point of an open path's offset curve: the original endpoint shifted
 * by `delta` along the normal of its first/last edge. Clipper2 places the butt-cap vertices at
 * exactly this position (its `DoBevel` j == k branch), so this point is a guaranteed member of
 * the offset band's loop, used to locate the band in the solution.
 */
static Clipper2Lib::Point64 endpoint_offset_target(const Clipper2Lib::Path64 &original,
                                                   bool at_start,
                                                   int64_t delta_s)
{
  const int n = int(original.size());
  int a = 0;
  int b = 1;
  bool found = false;
  if (at_start) {
    a = 0;
    for (b = 1; b < n; b++) {
      if (original[b].x != original[a].x || original[b].y != original[a].y) {
        found = true;
        break;
      }
    }
  }
  else {
    b = n - 1;
    for (a = n - 2; a >= 0; a--) {
      if (original[b].x != original[a].x || original[b].y != original[a].y) {
        found = true;
        break;
      }
    }
  }
  const Clipper2Lib::Point64 anchor = original[at_start ? a : b];
  if (!found) {
    return anchor;
  }
  const double dx = double(original[b].x - original[a].x);
  const double dy = double(original[b].y - original[a].y);
  const double len = std::hypot(dx, dy);
  if (len <= 0.0) {
    return anchor;
  }
  const double nx = dy / len, ny = -dx / len;
  return Clipper2Lib::Point64(
      anchor.x + std::llround(nx * double(delta_s)),
      anchor.y + std::llround(ny * double(delta_s)));
}

/**
 * Fraction of the arc's (non-end) vertices that lie on the (dy, -dx) side of the original
 * curve's nearest edge. For the correct Single Sided side this is near 1, for the opposite
 * side near 0.
 */
static double positive_side_score(const Clipper2Lib::Path64 &original,
                                  const Clipper2Lib::Path64 &arc)
{
  double pos = 0.0;
  double count = 0.0;
  const int n = int(original.size());
  for (int i = 1; i + 1 < int(arc.size()); i++) {
    const Clipper2Lib::Point64 &v = arc[i];
    double best_d = -1.0;
    double best_qx = 0.0, best_qy = 0.0, best_ex = 0.0, best_ey = 0.0;
    for (int s = 0; s + 1 < n; s++) {
      const double ax = double(original[s].x), ay = double(original[s].y);
      const double ex = double(original[s + 1].x - original[s].x);
      const double ey = double(original[s + 1].y - original[s].y);
      const double e_len_sq = ex * ex + ey * ey;
      if (e_len_sq <= 0.0) {
        continue;
      }
      const double t = std::clamp((double(v.x) - ax) * ex + (double(v.y) - ay) * ey,
                                  0.0, e_len_sq);
      const double qx = ax + t / e_len_sq * ex, qy = ay + t / e_len_sq * ey;
      const double dx = double(v.x) - qx, dy = double(v.y) - qy;
      const double d = dx * dx + dy * dy;
      if (best_d < 0.0 || d < best_d) {
        best_d = d;
        best_qx = qx;
        best_qy = qy;
        best_ex = ex;
        best_ey = ey;
      }
    }
    if (best_d < 0.0) {
      continue;
    }
    const double len = std::hypot(best_ex, best_ey);
    if (len <= 0.0) {
      continue;
    }
    const double nx = best_ey / len, ny = -best_ex / len;
    const double side = (double(v.x) - best_qx) * nx + (double(v.y) - best_qy) * ny;
    count += 1.0;
    if (side > 0.0) {
      pos += 1.0;
    }
  }
  return count > 0.0 ? pos / count : 0.5;
}

/**
 * Extract one side's parallel curve from Clipper2's two-sided band for an open Single Sided
 * curve. The band is one closed loop passing through both butt-cap endpoints; the wanted side
 * is the arc between those endpoints whose vertices lie on the (dy, -dx) side of the original
 * curve for a positive delta (the opposite side for a negative delta).
 */
static bool extract_ss_open(const Clipper2Lib::Paths64 &solution,
                            const Clipper2Lib::Path64 &original,
                            int64_t delta_s,
                            CurveOffsetResult &out)
{
  if (solution.empty()) {
    return false;
  }
  const Clipper2Lib::Point64 target_b = endpoint_offset_target(original, true, delta_s);
  const Clipper2Lib::Point64 target_c = endpoint_offset_target(original, false, delta_s);
  int loop_idx = 0;
  double best_d = -1.0;
  for (int i = 0; i < int(solution.size()); i++) {
    const int j = nearest_index(solution[i], target_b);
    const double dx = double(solution[i][j].x - target_b.x);
    const double dy = double(solution[i][j].y - target_b.y);
    const double d = dx * dx + dy * dy;
    if (best_d < 0.0 || d < best_d) {
      best_d = d;
      loop_idx = i;
    }
  }
  const Clipper2Lib::Path64 &loop = solution[loop_idx];
  const int n = int(loop.size());
  if (n < 3) {
    return false;
  }
  const int ib = nearest_index(loop, target_b);
  const int ic = nearest_index(loop, target_c);
  if (ib == ic) {
    return false;
  }
  auto build_arc = [loop, n](int from, int to) {
    Clipper2Lib::Path64 arc;
    const int span = (to > from) ? to - from : n - from + to;
    arc.reserve(span);
    for (int k = from; k != to; k = (k + 1) % n) {
      arc.push_back(loop[k]);
    }
    arc.push_back(loop[to]);
    return arc;
  };
  const Clipper2Lib::Path64 arc_a = build_arc(ib, ic);
  const Clipper2Lib::Path64 arc_b = build_arc(ic, ib);
  const double score_a = positive_side_score(original, arc_a);
  const double score_b = positive_side_score(original, arc_b);
  const bool choose_a = (delta_s >= 0) == (score_a >= score_b);
  Clipper2Lib::Path64 chosen = choose_a ? arc_a : arc_b;
  /* Ensure the result starts at the offset of the original curve's start point. */
  if (chosen.front().x != loop[ib].x || chosen.front().y != loop[ib].y) {
    std::reverse(chosen.begin(), chosen.end());
  }
  while (chosen.size() > 2 && chosen.front().x == chosen.back().x &&
         chosen.front().y == chosen.back().y) {
    chosen.pop_back();
  }
  if (chosen.size() < 2) {
    return false;
  }
  out.points = std::move(chosen);
  out.cyclic = false;
  return true;
}

/**
 * Offset one curve with Clipper2 and return the resulting loops.
 *
 * Cyclic curves: Single Sided produces one concentric loop; Double Sided produces an annulus,
 * one loop offset outwards and one inwards.
 *
 * Open curves: Clipper2 discards the delta's sign (it offsets at |delta|) and always produces a
 * symmetric band on both sides. Double Sided keeps that closed band; Single Sided keeps only the
 * wanted side's parallel arc.
 */
static std::vector<CurveOffsetResult> offset_curve(
    const Clipper2Lib::Path64 &original,
    bool is_cyclic,
    double delta,
    GeometryNodeCurveOffsetMode mode,
    Clipper2Lib::JoinType join,
    Clipper2Lib::EndType end,
    double miter_limit,
    double arc_tolerance)
{
  std::vector<CurveOffsetResult> results;
  const int64_t delta_s = std::llround(delta * double(COORD_SCALE));

  /* A zero offset is a passthrough: Clipper2 emits an empty solution for open curves at zero
   * delta. The original points are stored as-is (Clipper2 closed paths do not repeat the
   * first point). */
  if (delta_s == 0) {
    CurveOffsetResult r;
    r.points = original;
    r.cyclic = is_cyclic;
    results.push_back(std::move(r));
    return results;
  }

  const bool single = (mode == GEO_NODE_CURVE_OFFSET_MODE_SINGLE_SIDED);

  if (is_cyclic) {
    Clipper2Lib::Paths64 loops;
    if (single) {
      loops = run_offset(original, join, Clipper2Lib::EndType::Polygon,
                         miter_limit, arc_tolerance, delta_s);
    }
    else {
      /* Run the two offsets on separate ClipperOffset instances so their solutions cannot
       * interfere. */
      for (const int64_t sign : { int64_t(1), int64_t(-1) }) {
        const Clipper2Lib::Paths64 part = run_offset(
            original, join, Clipper2Lib::EndType::Polygon, miter_limit, arc_tolerance,
            sign * std::llabs(delta_s));
        for (const auto &p : part) {
          loops.push_back(p);
        }
      }
    }
    for (auto &p : loops) {
      if (p.size() < 3) {
        continue;
      }
      CurveOffsetResult r;
      r.points = std::move(p);
      r.cyclic = true;
      results.push_back(std::move(r));
    }
  }
  else {
    const Clipper2Lib::Paths64 band = run_offset(
        original, join, single ? Clipper2Lib::EndType::Butt : end,
        miter_limit, arc_tolerance, std::llabs(delta_s));
    if (single) {
      CurveOffsetResult r;
      if (!extract_ss_open(band, original, delta_s, r)) {
        /* Fallback: pass the original curve through. */
        r.points = original;
        r.cyclic = false;
      }
      results.push_back(std::move(r));
    }
    else {
      for (auto &p : band) {
        if (p.size() < 3) {
          continue;
        }
        CurveOffsetResult r;
        r.points = std::move(p);
        r.cyclic = true;
        results.push_back(std::move(r));
      }
    }
  }
  return results;
}

/**
 * Offset one group of curves added as a single Clipper2 group, using the first curve's
 * delta in the group. Cyclic (polygon) paths are offset on one side of the path; open
 * paths get a symmetric band using the End socket type. For Double Sided,
 * two Execute calls (±|delta|) on the same instance cover both sides.
 */
static std::vector<CurveOffsetResult> offset_group(
    const Clipper2Lib::Paths64 &group_paths,
    bool cyclic,
    double first_delta,
    GeometryNodeCurveOffsetMode mode,
    Clipper2Lib::JoinType join_type,
    Clipper2Lib::EndType end_type,
    double miter_limit,
    double arc_tolerance)
{
  const int64_t delta_s = std::llround(first_delta * double(COORD_SCALE));
  if (delta_s == 0) {
    // No offset: pass the group's paths through unchanged.
    std::vector<CurveOffsetResult> results;
    results.reserve(group_paths.size());
    for (const Clipper2Lib::Path64 &path : group_paths) {
      CurveOffsetResult r;
      r.points = path;
      r.cyclic = cyclic;
      results.push_back(std::move(r));
    }
    return results;
  }

  Clipper2Lib::ClipperOffset co(miter_limit, arc_tolerance);
  co.AddPaths(group_paths, join_type, cyclic ? Clipper2Lib::EndType::Polygon : end_type);

  const int64_t magnitude = std::llabs(delta_s);
  const bool single = (mode == GEO_NODE_CURVE_OFFSET_MODE_SINGLE_SIDED);
  std::vector<int64_t> deltas;
  if (cyclic) {
    if (single) {
      deltas.push_back(delta_s);
    }
    else {
      deltas.push_back(magnitude);
      deltas.push_back(-magnitude);
    }
  }
  else {
    // Open band: symmetric, one Execute covers both sides (a second would duplicate).
    deltas.push_back(magnitude);
  }

  std::vector<CurveOffsetResult> results;
  for (const int64_t d : deltas) {
    Clipper2Lib::Paths64 loops;
    co.Execute(double(d), loops);
    if (co.ErrorCode() != 0) {
      continue;
    }
    for (const Clipper2Lib::Path64 &loop : loops) {
      if (loop.size() < 3) {
        continue;
      }
      CurveOffsetResult r;
      r.points = loop;
      r.cyclic = true;
      results.push_back(std::move(r));
    }
  }
  return results;
}

/**
 * Offset all curves of the resampled geometry with Clipper2.
 *
 * Cyclic curves, and Double Sided open curves, are grouped by Group ID: all curves of a
 * group are added in one AddPaths call to a single Clipper2 instance, so they get
 * offset as one polygon set (with nesting/hole semantics), using the Offset of the
 * first curve in the group. Single Sided open curves are processed per curve, each
 * with its own offset value.
 */
static std::vector<CurveOffsetResult> offset_curves(
    const bke::CurvesGeometry &resampled,
    const std::vector<float> &offset_values,
    const std::vector<int64_t> &group_ids,
    GeometryNodeCurveOffsetMode mode,
    Clipper2Lib::JoinType join_type,
    Clipper2Lib::EndType end_type,
    double miter_limit,
    double arc_tolerance)
{
  std::vector<CurveOffsetResult> solution;
  const Span<float3> positions = resampled.positions();
  const OffsetIndices<int> points_by_curve = resampled.points_by_curve();
  const VArray<bool> cyclic = resampled.cyclic();
  const bool single = (mode == GEO_NODE_CURVE_OFFSET_MODE_SINGLE_SIDED);

  const int curves_num = resampled.curves_num();
  std::vector<Clipper2Lib::Path64> paths(curves_num);
  std::vector<bool> has_path(curves_num, false);
  for (const int curve_idx : resampled.curves_range()) {
    const IndexRange points = points_by_curve[curve_idx];
    if (points.size() < 2) {
      continue;
    }
    Clipper2Lib::Path64 &path = paths[curve_idx];
    path.reserve(points.size());
    for (const int point_idx : points) {
      const float3 p = positions[point_idx];
      path.push_back(
          Clipper2Lib::Point64(std::llround(p.x * double(COORD_SCALE)),
                               std::llround(p.y * double(COORD_SCALE))));
    }
    has_path[curve_idx] = true;
  }

  // Bucket the curves offset as groups (all cyclic, and DS open) by Group ID, preserving
  // input order both in bucket order and in membership within each bucket.
  std::map<int64_t, std::vector<int>> cyclic_buckets;
  std::vector<int64_t> cyclic_order;
  std::map<int64_t, std::vector<int>> open_buckets;
  std::vector<int64_t> open_order;
  for (const int curve_idx : resampled.curves_range()) {
    if (!has_path[curve_idx]) {
      continue;
    }
    if (cyclic[curve_idx]) {
      const int64_t group_id = group_ids[curve_idx];
      if (cyclic_buckets.find(group_id) == cyclic_buckets.end()) {
        cyclic_order.push_back(group_id);
      }
      cyclic_buckets[group_id].push_back(curve_idx);
    }
    else if (!single) {
      // Single Sided open curves are handled per curve below.
      const int64_t group_id = group_ids[curve_idx];
      if (open_buckets.find(group_id) == open_buckets.end()) {
        open_order.push_back(group_id);
      }
      open_buckets[group_id].push_back(curve_idx);
    }
  }

  const auto offset_buckets = [&](std::map<int64_t, std::vector<int>> &buckets,
                                  const std::vector<int64_t> &order,
                                  bool group_cyclic) {
    for (const int64_t group_id : order) {
      const std::vector<int> &members = buckets[group_id];
      Clipper2Lib::Paths64 group_paths;
      group_paths.reserve(members.size());
      for (const int curve_idx : members) {
        group_paths.push_back(paths[curve_idx]);
      }
      const double first_delta = double(offset_values[members[0]]);
      const std::vector<CurveOffsetResult> group_results = offset_group(
          group_paths, group_cyclic, first_delta, mode, join_type, end_type,
          miter_limit, arc_tolerance);
      solution.insert(solution.end(), group_results.begin(), group_results.end());
    }
  };

  offset_buckets(cyclic_buckets, cyclic_order, true);
  offset_buckets(open_buckets, open_order, false);

  // Single Sided open curves: per curve, each with its own offset value.
  for (const int curve_idx : resampled.curves_range()) {
    if (!has_path[curve_idx] || cyclic[curve_idx] || !single) {
      continue;
    }
    const std::vector<CurveOffsetResult> curve_results = offset_curve(
        paths[curve_idx], false, double(offset_values[curve_idx]), mode,
        join_type, end_type, miter_limit, arc_tolerance);
    solution.insert(solution.end(), curve_results.begin(), curve_results.end());
  }

  return solution;
}

} // namespace

static void node_geo_exec(GeoNodeExecParams params)
{
  GeometrySet geometry_set = params.extract_input<GeometrySet>("Curve"_ustr);
  const Field<float> offset_field = params.extract_input<Field<float>>("Offset"_ustr);
  const Field<int> group_field = params.extract_input<Field<int>>("Group ID"_ustr);
  const float miter_limit_value = params.extract_input<float>("Miter Limit"_ustr);
  const float arc_tolerance_value = params.extract_input<float>("Arc Tolerance"_ustr);
  const GeometryNodeCurveOffsetJoin join = params.extract_input<GeometryNodeCurveOffsetJoin>("Join"_ustr);
  const GeometryNodeCurveOffsetEnd end = params.extract_input<GeometryNodeCurveOffsetEnd>("End"_ustr);
  const GeometryNodeCurveOffsetMode mode = params.extract_input<GeometryNodeCurveOffsetMode>("Mode"_ustr);

  geometry::foreach_real_geometry(geometry_set, [&](GeometrySet &gs) {
    if (!gs.has_curves()) {
      return;
    }

    const Curves &curves_id = *gs.get_curves();
    const bke::CurvesGeometry &src = curves_id.geometry.wrap();

    /* Evaluate Bezier/NURBS curves to Poly segments so we offset the actual curve shape rather
     * than its control points. Resampling also interpolates all point attributes (radius,
     * material index, custom attributes) onto the resampled points. */
    bke::CurvesGeometry resampled = geometry::resample_to_evaluated(
        src, bke::CurvesFieldContext(curves_id, AttrDomain::Curve), fn::Field<bool>(true));

    /* Evaluate the offset field once per curve, so it can be driven by any per-curve field
     * (for example a per-instance attribute on instanced curves). A field driven by a
     * per-point value collapses to the per-curve value, which is the only interpretation a
     * whole-curve offset can have. */
    /*
     * Copy the evaluated values into owned storage immediately: get_evaluated() returns a view
     * over the evaluator's internal buffer, which is destroyed with the evaluator.
     */
    std::vector<float> offset_values;
    std::vector<int64_t> group_ids;
    if (resampled.curves_num() > 0) {
      fn::FieldEvaluator evaluator(bke::CurvesFieldContext(curves_id, AttrDomain::Curve),
                                   resampled.curves_num());
      evaluator.add(offset_field);
      evaluator.add(group_field);
      evaluator.evaluate();
      const VArray<float> values = evaluator.get_evaluated<float>(0);
      offset_values.reserve(values.size());
      for (int64_t i = 0; i < values.size(); i++) {
        offset_values.push_back(values[i]);
      }
      const VArray<int> groups = evaluator.get_evaluated<int>(1);
      group_ids.reserve(groups.size());
      for (int64_t i = 0; i < groups.size(); i++) {
        group_ids.push_back(int64_t(groups[i]));
      }
    }

    if (offset_values.empty()) {
      return;
    }

    /* Clipper2's arc tolerance is in coordinate units, i.e. scene units scaled by COORD_SCALE. A
     * value of zero selects Clipper2's automatic tolerance. */
    const double arc_tolerance = (arc_tolerance_value > 0.0f) ?
        double(arc_tolerance_value) * double(COORD_SCALE) :
        0.0;

    std::vector<CurveOffsetResult> solution = offset_curves(
        resampled,
        offset_values,
        group_ids,
        mode,
        to_clipper_join(join),
        to_clipper_end(end),
        double(miter_limit_value),
        arc_tolerance);

    const int n_out = int(solution.size());
    std::vector<bool> out_cyclic(n_out);
    int total_points = 0;
    for (int i = 0; i < n_out; i++) {
      out_cyclic[i] = solution[i].cyclic;
      total_points += int(solution[i].points.size());
    }

    bke::CurvesGeometry dst(total_points, n_out);
    dst.fill_curve_types(CURVE_TYPE_POLY);
    MutableSpan<bool> cyclic_out = dst.cyclic_for_write();
    for (int i = 0; i < n_out; i++) {
      cyclic_out[i] = out_cyclic[i];
    }

    // When there are no output curves (e.g. shrinking past zero area) the offsets
    // array is null/empty, so guard the [0] write.
    MutableSpan<int> offsets = dst.offsets_for_write();
    if (offsets.size() > 0) {
      offsets[0] = 0;
    }
    MutableSpan<float3> dst_positions = dst.positions_for_write();
    int point_cursor = 0;
    int offset_cursor = 1;
    for (int i = 0; i < n_out; i++) {
      const Clipper2Lib::Path64 &path = solution[i].points;
      const int n_points = int(path.size());
      for (int p = 0; p < n_points; p++) {
        const Clipper2Lib::Point64 &pt = path[p];
        dst_positions[point_cursor] = float3(float(pt.x) / float(COORD_SCALE),
                                             float(pt.y) / float(COORD_SCALE),
                                             0.0f);
        point_cursor++;
      }
      offsets[offset_cursor] = point_cursor;
      offset_cursor++;
    }

    Curves *dst_curves_id = bke::curves_new_nomain(std::move(dst));
    bke::curves_copy_parameters(curves_id, *dst_curves_id);
    gs.replace_curves(dst_curves_id);
  });

  params.set_output("Curve"_ustr, std::move(geometry_set));
}

static void node_register()
{
  static bke::bNodeType ntype;

  geo_node_type_base(&ntype, "GeometryNodeOffsetCurve"_ustr);

  ntype.ui_name = "2D Curve Offset";
  ntype.ui_description = N_("Offset a curve by a given distance, producing a single parallel curve "
                            "on one side or a closed outline on both sides");
  ntype.nclass = NODE_CLASS_GEOMETRY;
  ntype.declare = node_declare;
  ntype.geometry_node_execute = node_geo_exec;

  bke::node_register_type(ntype);
}

NOD_REGISTER_NODE(node_register)

} // namespace blender::nodes::node_geo_curve_offset_cc

/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Shape CPU.
 *
 * Ghoti.io Shape CPU is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Shape CPU is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * A pattern whose tile may draw past its cell (shape-scene pattern.h, PT15), drawn by shape-cpu: the copies a pixel is looked for in are those
 * whose extent meets it, each copy is clipped to its extent and not to its cell, and the copies are composited in lattice order.  The references
 * are hand-derived and independent of the renderer: a pixel covered by k copies of a tile of constant alpha a has the alpha 1 - (1 - a)^k, and
 * for a turned lattice a pixel's center is mapped back to pattern space and the copies whose rectangle holds it are counted.
 */

#include <gtest/gtest.h>

#include "../clipunion_helpers.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace cuh;

namespace {

const double kTileAlpha = 0.5;

struct Case {
  double cell_w, cell_h;   // the cell, at (0, 0)
  double step_x, step_y;
  double tile_x0, tile_y0, tile_x1, tile_y1;  // the tile's one rectangle
  uint32_t overflow;
  GSHGEOM_Map map;
  GSHSCENE_Antialias antialias = GSHSCENE_ANTIALIAS_AREA;
};

/** A list that fills the whole target with the pattern of @p c, the tile one rectangle of constant alpha. */
GSHSCENE_List * list_of(Scene & s, const Case & c, uint32_t w, uint32_t h) {
  GSHSCENE_List * t = s.open();
  GSHSCENE_Paint ink = rh::solid(0.9, 0.2, 0.1, kTileAlpha);
  EXPECT_EQ(gshscene_list_fill_antialias(t, s.rect(c.tile_x0, c.tile_y0, c.tile_x1, c.tile_y1), nullptr, GSHGEOM_FILL_NONZERO, &ink,
                c.antialias, 0, 0.0),
      GSHSCENE_OK);
  const GSHSCENE_Resource * tile = s.picture(t);
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  pt.tile = tile;
  pt.w = c.cell_w;
  pt.h = c.cell_h;
  pt.x_step = c.step_x;
  pt.y_step = c.step_y;
  pt.overflow = c.overflow;
  pt.map = c.map;
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(gshscene_store_intern_pattern(s.store, &pt, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_List * l = s.open();
  GSHSCENE_Paint use = rh::solid(0, 0, 0, 1.0);
  use.kind = GSHSCENE_PAINT_PATTERN;
  use.resource = r;
  EXPECT_EQ(gshscene_list_fill_antialias(l, s.rect(0, 0, (double)w, (double)h), nullptr, GSHGEOM_FILL_NONZERO, &use, c.antialias, 0, 0.0),
      GSHSCENE_OK);
  EXPECT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  return l;
}

Case axis_case(uint32_t overflow) {
  Case c{};
  c.cell_w = c.cell_h = 4;
  c.step_x = c.step_y = 4;
  c.tile_x0 = c.tile_y0 = 0;
  c.tile_x1 = c.tile_y1 = 6;
  c.overflow = overflow;
  gshgeom_map_identity(2, &c.map);
  return c;
}

/** The byte of the alpha 1 - (1 - a)^k, as the renderer rounds (within one). */
int expect_alpha(int k) {
  return (int)std::lround(255.0 * (1.0 - std::pow(1.0 - kTileAlpha, k)));
}

}  // namespace

TEST(RenderPatternOverflow, TheCopiesThatSpillAreDrawnOverTheirNeighbours) {
  // Tile [0, 6]^2 in a 4 x 4 cell on steps of 4: copy (i, j) covers [4i, 4i + 6) x [4j, 4j + 6), so along an axis the pixels 0 and 1
  // are under copies -1 and 0, 2 and 3 under copy 0, 4 and 5 under copies 0 and 1, 6 and 7 under copy 1.  The copies are the product.
  const int along[8] = {2, 2, 1, 1, 2, 2, 1, 1};
  Scene s;
  Draw d = draw(list_of(s, axis_case(1), 8, 8), 8, 8);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  for (uint32_t y = 0; y < 8; y++) {
    for (uint32_t x = 0; x < 8; x++) {
      const int k = along[x] * along[y];
      EXPECT_NEAR((int)d.at8(x, y, 3), expect_alpha(k), 1) << x << "," << y << " under " << k << " copies";
    }
  }
}

TEST(RenderPatternOverflow, ThePatternThatClipsIsDrawnOnceEverywhere) {
  Scene s;
  Draw d = draw(list_of(s, axis_case(0), 8, 8), 8, 8);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  for (uint32_t y = 0; y < 8; y++) {
    for (uint32_t x = 0; x < 8; x++) {
      EXPECT_NEAR((int)d.at8(x, y, 3), expect_alpha(1), 1) << x << "," << y;
    }
  }
}

TEST(RenderPatternOverflow, ATileThatStaysInItsCellDrawsTheSameEitherWay) {
  Case c = axis_case(0);
  c.tile_x1 = c.tile_y1 = 3;
  Scene s0;
  Draw a = draw(list_of(s0, c, 12, 12), 12, 12);
  c.overflow = 1;
  Scene s1;
  Draw b = draw(list_of(s1, c, 12, 12), 12, 12);
  ASSERT_EQ(a.result, GSHSCENE_OK);
  ASSERT_EQ(b.result, GSHSCENE_OK);
  EXPECT_EQ(a.bytes, b.bytes);
  EXPECT_NE(a.at8(3, 3, 3), a.at8(1, 1, 3)) << "the tile leaves a one pixel gap, so the render is not a flat color";
}

TEST(RenderPatternOverflow, AGapBetweenTheCellsIsBridgedByTheSpill) {
  // Cells of 4 on steps of 8, the tile [0, 6) wide: along x the pixels 0..5 of each 8 are drawn, and 6 and 7 are the gap.
  Case c = axis_case(1);
  c.step_x = c.step_y = 8;
  Scene s;
  Draw d = draw(list_of(s, c, 16, 16), 16, 16);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  for (uint32_t y = 0; y < 16; y++) {
    for (uint32_t x = 0; x < 16; x++) {
      const bool in = x % 8 < 6 && y % 8 < 6;
      EXPECT_EQ((int)d.at8(x, y, 3), in ? (int)std::lround(255.0 * kTileAlpha) : 0) << x << "," << y;
    }
  }
  Case clipped = c;
  clipped.overflow = 0;
  Scene s0;
  Draw e = draw(list_of(s0, clipped, 16, 16), 16, 16);
  EXPECT_EQ((int)e.at8(5, 5, 3), 0) << "clipped to the 4 x 4 cell, pixel 5 is in the gap";
  EXPECT_NE((int)d.at8(5, 5, 3), 0);
}

TEST(RenderPatternOverflow, ATurnedLatticeAgainstThePointReference) {
  // Each pixel's center, mapped back by the inverse of the pattern's map, is in the copies (i, j) whose rectangle [4i, 4i + 6) x [4j, 4j + 6)
  // holds it.  No pixel center is on an edge for this angle, so the crisp rule's tie never decides one.
  const double angle = 0.4;  // radians
  const double cs = std::cos(angle);
  const double sn = std::sin(angle);
  Case c = axis_case(1);
  c.antialias = GSHSCENE_ANTIALIAS_NONE;
  const double m[4] = {cs, -sn, sn, cs};
  const double t[2] = {1.3, 0.7};
  ASSERT_EQ(gshgeom_map_from_matrix(2, m, t, &c.map), GSHGEOM_OK);
  const uint32_t n = 24;
  Scene s;
  Draw d = draw(list_of(s, c, n, n), n, n);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  size_t drawn = 0, several = 0, skipped = 0;
  for (uint32_t y = 0; y < n; y++) {
    for (uint32_t x = 0; x < n; x++) {
      const double px = (double)x + 0.5 - t[0];
      const double py = (double)y + 0.5 - t[1];
      const double qx = cs * px + sn * py;   // the inverse of a rotation is its transpose
      const double qy = -sn * px + cs * py;
      int cx = 0, cy = 0;
      double nearest = 1e9;  // the distance from the center to the nearest edge of any copy, in pattern units
      for (int i = -4; i <= 8; i++) {
        cx += (qx >= 4.0 * i && qx < 4.0 * i + 6.0) ? 1 : 0;
        cy += (qy >= 4.0 * i && qy < 4.0 * i + 6.0) ? 1 : 0;
        for (double e : {4.0 * i, 4.0 * i + 6.0}) {
          nearest = std::fmin(nearest, std::fmin(std::fabs(qx - e), std::fabs(qy - e)));
        }
      }
      if (nearest < 0.02) {
        skipped++;  // the scan converter rounds a vertex to 1/64 of a pixel, so a center that close to an edge may be on either side
        continue;
      }
      const int k = cx * cy;
      drawn += k > 0;
      several += k > 1;
      EXPECT_NEAR((int)d.at8(x, y, 3), k ? expect_alpha(k) : 0, 1) << x << "," << y << " under " << k << " copies";
    }
  }
  EXPECT_GT(several, 40u) << "the reference does exercise the overlap";
  EXPECT_GT(drawn, 300u);
  EXPECT_LT(skipped, 40u) << "the pixels too near an edge to be judged by a point reference are a few percent";
}

TEST(RenderPatternOverflow, ASinkThatDrawsItReportsNothingAndAnUnknownExtentIsReportedAndDrawnClipped) {
  Scene s;
  Draw d = draw(list_of(s, axis_case(1), 8, 8), 8, 8);
  EXPECT_EQ(d.count(GSHSCENE_ENTRY_APPROXIMATED, GSHSCENE_REASON_PATTERN_OVERFLOW), 0u);

  // A tile of a device-width stroke has no known extent: the planning pass says so, and the pattern is drawn as clipped.
  Scene s2;
  GSHSCENE_Stroke_Style st;
  gshscene_stroke_style_init(&st);
  st.width = 1.0;
  st.width_space = GSHSCENE_STROKE_WIDTH_DEVICE;
  const GSHSCENE_Resource * style = nullptr;
  ASSERT_EQ(gshscene_store_intern_stroke_style(s2.store, &st, &style), GSHSCENE_OK);
  s2.held.push_back(style);
  GSHSCENE_List * t = s2.open();
  GSHSCENE_Paint ink = rh::solid(0.9, 0.2, 0.1, 1.0);
  ASSERT_EQ(gshscene_list_stroke(t, s2.rect(0, 0, 6, 6), style, nullptr, &ink, 0, 0.0), GSHSCENE_OK);
  const GSHSCENE_Resource * tile = s2.picture(t);
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  pt.tile = tile;
  pt.w = pt.h = pt.x_step = pt.y_step = 4;
  pt.overflow = 1;
  const GSHSCENE_Resource * r = nullptr;
  ASSERT_EQ(gshscene_store_intern_pattern(s2.store, &pt, &r), GSHSCENE_OK);
  s2.held.push_back(r);
  GSHSCENE_List * l = s2.open();
  GSHSCENE_Paint use = rh::solid(0, 0, 0, 1.0);
  use.kind = GSHSCENE_PAINT_PATTERN;
  use.resource = r;
  ASSERT_EQ(gshscene_list_fill(l, s2.rect(0, 0, 8, 8), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  Draw e = draw(l, 8, 8);
  ASSERT_EQ(e.result, GSHSCENE_OK);
  EXPECT_EQ(e.count(GSHSCENE_ENTRY_APPROXIMATED, GSHSCENE_REASON_PATTERN_OVERFLOW), 1u);
  pt.overflow = 0;
  const GSHSCENE_Resource * r0 = nullptr;
  ASSERT_EQ(gshscene_store_intern_pattern(s2.store, &pt, &r0), GSHSCENE_OK);
  s2.held.push_back(r0);
  GSHSCENE_List * l0 = s2.open();
  use.resource = r0;
  ASSERT_EQ(gshscene_list_fill(l0, s2.rect(0, 0, 8, 8), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(l0), GSHSCENE_OK);
  Draw f = draw(l0, 8, 8);
  EXPECT_EQ(e.bytes, f.bytes) << "the approximation is the clipped pattern, byte for byte";
}

namespace {

/** How the tile holds the filtered group (the sibling cases of a filter in a tile: a group of an instance's picture, a group under a soft mask). */
enum class Wrap { kPlain, kInstance, kMasked, kNested };

/**
 * A pattern whose tile is the rectangle [0, size)^2 (moved by (@p ox, @p oy) when it is in an instance's picture) in a group with a filter of one
 * OFFSET primitive (@p dx, @p dy), over the region @p region_mode / @p region (in the space of the group's items), the cell and the steps 4 and
 * both axes' `repeat` as given.  What the filter paints is limited to its region and, for kMasked, to the soft mask's interval [mask_lo, mask_hi)
 * along x (in the tile's space, every y).
 */
struct Filtered {
  double dx = 0.0, dy = 0.0;
  double size = 2.0;
  uint32_t overflow = 1;
  uint32_t repeat_x = 1, repeat_y = 1;
  uint32_t region_mode = GSHSCENE_FILTER_REGION_EXPLICIT;
  double region[4] = {-6, -6, 16, 16};
  Wrap wrap = Wrap::kPlain;
  double ox = 0.0, oy = 0.0;       // kInstance: the instance's translation
  double mask_lo = -100.0, mask_hi = 100.0;
  double fill[4] = {0, 0, (double)16, (double)8};  // the rectangle the pattern is painted into (the target, but for the fill's case)
  double ty = 0.0;                 // the pattern's map: a translation along y (a lattice that is not on whole pixels)
  bool stroke = false;             // the pattern paints the outline of the fill's rectangle (a stroke's geometry is the use's own, held while the pass runs)
  size_t extra = 0;                // OFFSET primitives after the first that move nothing: each holds a result of the canvas's size while the filter runs
};

const double kStep = 4.0;
const uint32_t kW = 16, kH = 8;    // the target

const GSHSCENE_Resource * filter_of(Scene & s, const Filtered & c) {
  static const GSHSCENE_Filter_Input previous = {GSHSCENE_FILTER_INPUT_PREVIOUS, 0};
  GSHSCENE_Filter_Primitive prim[GSHSCENE_FILTER_MAX_PRIMITIVES];
  std::memset(prim, 0, sizeof prim);
  EXPECT_LT(c.extra, (size_t)GSHSCENE_FILTER_MAX_PRIMITIVES);
  for (size_t i = 0; i <= c.extra && i < (size_t)GSHSCENE_FILTER_MAX_PRIMITIVES; i++) {
    prim[i].kind = GSHSCENE_FILTER_OFFSET;
    prim[i].input_count = 1;
    prim[i].inputs = &previous;
    prim[i].dx = i == 0 ? c.dx : 0.0;
    prim[i].dy = i == 0 ? c.dy : 0.0;
  }
  GSHSCENE_Filter f;
  std::memset(&f, 0, sizeof f);
  f.region_mode = c.region_mode;
  if (c.region_mode == GSHSCENE_FILTER_REGION_EXPLICIT) {
    std::memcpy(f.region, c.region, sizeof f.region);  // (the region of an AUTO filter is zero)
  }
  f.color_space = GSHSCENE_FILTER_SPACE_SRGB;
  f.primitive_count = c.extra + 1u;
  f.primitives = prim;
  const GSHSCENE_Resource * filter = nullptr;
  EXPECT_EQ(gshscene_store_intern_filter(s.store, &f, &filter), GSHSCENE_OK);
  s.held.push_back(filter);
  return filter;
}

/** The tile's list: the filtered group of the rectangle, in the wrapping @p c names. */
GSHSCENE_List * filtered_tile(Scene & s, const Filtered & c) {
  GSHSCENE_Group g;
  std::memset(&g, 0, sizeof g);
  g.opacity = 1.0;
  g.filter = filter_of(s, c);
  GSHSCENE_Paint ink = rh::solid(0.9, 0.2, 0.1, kTileAlpha);
  GSHSCENE_List * t = s.open();
  if (c.wrap == Wrap::kMasked) {
    GSHSCENE_Paint full = rh::solid(0, 0, 0, 1.0);
    g.soft_mask = s.alpha_mask(s.picture_of(s.rect(c.mask_lo, -100, c.mask_hi, 100), full));
  }
  GSHSCENE_List * inner = c.wrap == Wrap::kInstance ? s.open() : t;
  EXPECT_EQ(gshscene_list_group_push(inner, &g, 0, 0.0), GSHSCENE_OK);
  EXPECT_EQ(gshscene_list_fill(inner, s.rect(0, 0, c.size, c.size), nullptr, GSHGEOM_FILL_NONZERO, &ink, 0, 0.0), GSHSCENE_OK);
  EXPECT_EQ(gshscene_list_group_pop(inner), GSHSCENE_OK);
  if (c.wrap == Wrap::kInstance) {
    const GSHGEOM_Map m = translate(c.ox, c.oy);
    EXPECT_EQ(gshscene_list_instance(t, s.picture(inner), &m, 0, 0.0), GSHSCENE_OK);
  }
  return t;
}

/** The copies of the pattern of @p c that a render of the 16 x 8 target looks for, in lattice order: index ranges that hold every copy that reaches it. */
void copy_range(const Filtered & c, int * i0, int * i1, int * j0, int * j1) {
  *i0 = c.repeat_x ? -6 : 0;
  *i1 = c.repeat_x ? 8 : 0;
  *j0 = c.repeat_y ? -6 : 0;
  *j1 = c.repeat_y ? 8 : 0;
}

/** A list that fills the rectangle `c.fill` with the pattern of @p c. */
GSHSCENE_List * pattern_list(Scene & s, const Filtered & c) {
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  pt.tile = s.picture(filtered_tile(s, c));
  pt.w = pt.h = pt.x_step = pt.y_step = kStep;
  pt.repeat_x = c.repeat_x;
  pt.repeat_y = c.repeat_y;
  pt.overflow = c.overflow;
  pt.map = translate(0.0, c.ty);
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(gshscene_store_intern_pattern(s.store, &pt, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_List * l = s.open();
  GSHSCENE_Paint use = rh::solid(0, 0, 0, 1.0);
  use.kind = GSHSCENE_PAINT_PATTERN;
  use.resource = r;
  if (c.stroke) {
    GSHSCENE_Stroke_Style st;
    gshscene_stroke_style_init(&st);
    st.width = 3.0;
    const GSHSCENE_Resource * style = nullptr;
    EXPECT_EQ(gshscene_store_intern_stroke_style(s.store, &st, &style), GSHSCENE_OK);
    s.held.push_back(style);
    EXPECT_EQ(gshscene_list_stroke(l, s.rect(c.fill[0] + 1, c.fill[1] + 1, c.fill[2] - 1, c.fill[3] - 1), style, nullptr, &use, 0, 0.0), GSHSCENE_OK);
  } else {
    EXPECT_EQ(gshscene_list_fill(l, s.rect(c.fill[0], c.fill[1], c.fill[2], c.fill[3]), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
  }
  EXPECT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  return l;
}

/**
 * The same picture without the pattern: the tile as an instance at each lattice position in lattice order (SVG 2: the tile drawn unclipped at
 * every position, later over earlier), so each copy is a filtered group of its own over the same target; under a clip to the cell for a pattern that
 * clips its tile, and the whole under a clip to the fill's rectangle.
 */
GSHSCENE_List * instance_list(Scene & s, const Filtered & c) {
  const GSHSCENE_Resource * tile = s.picture(filtered_tile(s, c));
  int i0, i1, j0, j1;
  copy_range(c, &i0, &i1, &j0, &j1);
  GSHSCENE_List * l = s.open();
  EXPECT_EQ(gshscene_list_clip_push(l, s.rect(c.fill[0], c.fill[1], c.fill[2], c.fill[3]), nullptr, GSHGEOM_FILL_NONZERO, 0, 0.0), GSHSCENE_OK);
  for (int j = j0; j <= j1; j++) {
    for (int i = i0; i <= i1; i++) {
      const GSHGEOM_Map m = translate(kStep * i, kStep * j + c.ty);
      if (!c.overflow) {
        EXPECT_EQ(gshscene_list_clip_push(l, s.rect(0, 0, kStep, kStep), &m, GSHGEOM_FILL_NONZERO, 0, 0.0), GSHSCENE_OK);
      }
      EXPECT_EQ(gshscene_list_instance(l, tile, &m, 0, 0.0), GSHSCENE_OK);
      if (!c.overflow) {
        EXPECT_EQ(gshscene_list_clip_pop(l), GSHSCENE_OK);
      }
    }
  }
  EXPECT_EQ(gshscene_list_clip_pop(l), GSHSCENE_OK);
  EXPECT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  return l;
}

/**
 * The number of copies that paint the pixel (x, y) of the target, from the definitions alone.  Copy (i, j) is the tile moved by (4 i, 4 j); the group
 * of the tile is drawn into the target's extent, so a pixel of its source is there only where it is in the target (the source outside the target, shape-scene's
 * filter section); the offset takes the source pixel (x - dx, y - dy) to (x, y), and the filter's region and the soft mask limit what is painted.
 */
int copies_over(const Filtered & c, int x, int y) {
  int i0, i1, j0, j1;
  copy_range(c, &i0, &i1, &j0, &j1);
  const bool explicit_region = c.region_mode == GSHSCENE_FILTER_REGION_EXPLICIT;
  const double rx0 = explicit_region ? c.region[0] + c.ox : -1e9, rw = explicit_region ? c.region[2] : 2e9;
  const double ry0 = explicit_region ? c.region[1] + c.oy : -1e9, rh_ = explicit_region ? c.region[3] : 2e9;
  const int sx = x - (int)c.dx, sy = y - (int)c.dy;
  if (sx < 0 || sx >= (int)kW || sy < 0 || sy >= (int)kH || x < (int)c.fill[0] || x >= (int)c.fill[2] || y < (int)c.fill[1] || y >= (int)c.fill[3]) {
    return 0;
  }
  const double cell_lo = c.overflow ? -1e9 : 0.0, cell_hi = c.overflow ? 1e9 : kStep;  // a pattern that clips paints inside the copy's cell [0, 4)
  int kx = 0, ky = 0;
  for (int i = i0; i <= i1; i++) {
    const double at = x - kStep * i, from = sx - kStep * i;
    kx += from >= c.ox && from < c.ox + c.size && at >= rx0 && at < rx0 + rw && (c.wrap != Wrap::kMasked || (at >= c.mask_lo && at < c.mask_hi)) &&
        at >= cell_lo && at < cell_hi ? 1 : 0;
  }
  for (int j = j0; j <= j1; j++) {
    const double at = y - kStep * j, from = sy - kStep * j;
    ky += from >= c.oy && from < c.oy + c.size && at >= ry0 && at < ry0 + rh_ && at >= cell_lo && at < cell_hi ? 1 : 0;
  }
  return kx * ky;
}

double alpha_of(const Draw & d, uint32_t x, uint32_t y) {
  return d.bpp == 16u ? (double)d.atf(x, y, 3) * 255.0 : (double)d.at8(x, y, 3);
}

/** Draw @p c as a pattern and as its instances, and hold both to the pixels the definitions give. */
size_t expect_filtered(const Filtered & c, const char * what, GSHCPU_Format format = GSHCPU_FORMAT_RGBA8_PREMULTIPLIED, unsigned tiers = GSHCPU_RENDER_TIERS_ALL) {
  Options o;
  o.format = format;
  o.tiers = tiers;
  Scene sp;
  Draw p = draw(pattern_list(sp, c), kW, kH, o);
  Scene si;
  Draw r = draw(instance_list(si, c), kW, kH, o);
  EXPECT_EQ(p.result, GSHSCENE_OK) << what;
  EXPECT_EQ(r.result, GSHSCENE_OK) << what;
  if (p.result != GSHSCENE_OK || r.result != GSHSCENE_OK) {
    return 0;
  }
  if (c.overflow && c.region_mode == GSHSCENE_FILTER_REGION_EXPLICIT) {
    EXPECT_EQ(p.count(GSHSCENE_ENTRY_APPROXIMATED, GSHSCENE_REASON_PATTERN_OVERFLOW), 0u) << what << ": the extent is known";
  }
  EXPECT_EQ(p.counters.pattern_period, 0u) << what << ": a filter's source is the copy's, which a period window does not hold";
  size_t painted = 0;
  for (uint32_t y = 0; y < kH; y++) {
    for (uint32_t x = 0; x < kW; x++) {
      const int k = copies_over(c, (int)x, (int)y);
      painted += k > 0;
      EXPECT_NEAR(alpha_of(r, x, y), k ? expect_alpha(k) : 0, 1) << what << ": the instances at " << x << "," << y << " under " << k << " copies";
      EXPECT_NEAR(alpha_of(p, x, y), k ? expect_alpha(k) : 0, 1) << what << ": the pattern at " << x << "," << y << " under " << k << " copies";
    }
  }
  EXPECT_EQ(p.bytes, r.bytes) << what << ": the pattern is its tile at every position";
  return painted;
}

}  // namespace

TEST(RenderPatternOverflow, AFilteredGroupInATileDrawsWhereverItsResultFallsInTheExtent) {
  // The tile [0, 2)^2 in a group that offsets by dx (or dy): the result falls beside the cell, inside the cell's neighbour or outside the target, and is
  // drawn where it is in the extent, as an unfiltered item of the tile is.  Both axes, both signs, a step inside the cell and steps out of it.
  const double offsets[4] = {-5, -1, 1, 5};
  const uint32_t repeats[4][2] = {{1, 1}, {0, 1}, {1, 0}, {0, 0}};
  size_t painted = 0;
  for (const auto & rep : repeats) {
    for (int axis = 0; axis < 2; axis++) {
      for (double d : offsets) {
        Filtered c;
        c.repeat_x = rep[0];
        c.repeat_y = rep[1];
        (axis == 0 ? c.dx : c.dy) = d;
        const std::string what = "offset " + std::to_string((int)d) + (axis == 0 ? " in x" : " in y") + ", repeat " + std::to_string(rep[0]) + std::to_string(rep[1]);
        const size_t n = expect_filtered(c, what.c_str());
        painted += n;
        if (rep[0] && rep[1]) {
          EXPECT_GT(n, 0u) << what << ": a lattice that repeats on both axes paints (the sources of some copies are in the target)";
        }
      }
    }
  }
  EXPECT_GT(painted, 0u);
}

TEST(RenderPatternOverflow, AFilteredGroupInATileDrawsTheSameInEveryTierAndFormat) {
  const unsigned no_period = GSHCPU_RENDER_TIERS_ALL & ~(unsigned)GSHCPU_RENDER_TIER_PERIOD;
  for (double d : {-5.0, -1.0, 1.0, 5.0}) {
    Filtered c;
    c.dx = d;
    c.dy = -d;
    const std::string what = "offset " + std::to_string((int)d) + " both ways";
    expect_filtered(c, what.c_str(), GSHCPU_FORMAT_RGBA8_PREMULTIPLIED, no_period);
    expect_filtered(c, what.c_str(), GSHCPU_FORMAT_RGBA8_STRAIGHT, GSHCPU_RENDER_TIERS_ALL);
    expect_filtered(c, what.c_str(), GSHCPU_FORMAT_RGBAF32_PREMULTIPLIED, GSHCPU_RENDER_TIERS_ALL);
  }
}

TEST(RenderPatternOverflow, AFilteredGroupWhoseResultsOverlapIsDrawnCopyOverCopy) {
  // The tile [0, 5)^2 on steps of 4 overlaps its neighbours before and after the offset: a pixel is under up to two copies on an axis.
  for (double d : {-3.0, 1.0, 5.0}) {
    Filtered c;
    c.size = 5;
    c.dx = d;
    c.dy = 1;
    const std::string what = "overlapping, offset " + std::to_string((int)d);
    expect_filtered(c, what.c_str());
  }
}

TEST(RenderPatternOverflow, AFilterRegionThatCutsTheResultCutsEveryCopy) {
  // The region [0, 6) x [-6, 10) of each copy: the result [5, 7) of an offset by 5 is cut to the pixel 5 of each copy.
  Filtered c;
  c.dx = 5;
  c.region[0] = 0;
  c.region[2] = 6;
  expect_filtered(c, "a region that cuts the result");
}

TEST(RenderPatternOverflow, AFilteredGroupInAnInstanceOrUnderAMaskInATileIsDrawnAtEveryCopy) {
  for (double d : {-5.0, -1.0, 1.0, 5.0}) {
    Filtered c;
    c.dx = d;
    c.wrap = Wrap::kInstance;
    c.ox = 1;
    c.oy = 2;
    c.region[0] = -5;  // in the instance's picture: the region follows the instance's translation
    c.region[1] = -8;
    expect_filtered(c, ("an instance, offset " + std::to_string((int)d)).c_str());
    Filtered m;
    m.dx = d;
    m.wrap = Wrap::kMasked;
    m.mask_lo = 0;
    m.mask_hi = 6;  // the soft mask limits the result, in the tile's space, to the pixels [0, 6) of each copy
    expect_filtered(m, ("a soft mask, offset " + std::to_string((int)d)).c_str());
  }
}

TEST(RenderPatternOverflow, AFilteredGroupInATileIsDrawnWhereverTheFillIsAndNotOnlyInTheFill) {
  // The pattern fills the rectangle [6, 13) x [1, 7) of the target: what is painted is limited to it, but the source of a copy outside the rectangle is
  // there for the filter that brings it in (the render's extent is the filter's canvas, not the fill's rectangle).
  for (double d : {-5.0, -1.0, 1.0, 5.0}) {
    Filtered c;
    c.dx = d;
    c.dy = d == 1.0 || d == -5.0 ? 1.0 : 0.0;
    c.fill[0] = 6;
    c.fill[1] = 1;
    c.fill[2] = 13;
    c.fill[3] = 7;
    EXPECT_GT(expect_filtered(c, ("a fill of part of the target, offset " + std::to_string((int)d)).c_str()), 0u);
  }
}

TEST(RenderPatternOverflow, AFilteredGroupInATileThatClipsIsCutToItsCell) {
  // `overflow` 0: the result of the filter is outside the cell [0, 4) where the offset takes it there, and the pattern is clipped to the cell.
  for (double d : {-5.0, -1.0, 1.0, 5.0}) {
    Filtered c;
    c.dx = d;
    c.dy = d == 5.0 ? -1.0 : d == -5.0 ? 1.0 : 0.0;
    c.overflow = 0;
    c.size = 3;
    expect_filtered(c, ("a clipped tile, offset " + std::to_string((int)d)).c_str());
    c.dy = 0;
    expect_filtered(c, ("a clipped tile, offset " + std::to_string((int)d) + " in x").c_str());
    c.wrap = Wrap::kInstance;
    c.ox = 1;
    c.oy = 1;
    c.region[0] = c.region[1] = -5;
    expect_filtered(c, ("a clipped tile, an instance, offset " + std::to_string((int)d)).c_str());
    c.wrap = Wrap::kMasked;
    c.ox = c.oy = 0;
    c.region[0] = c.region[1] = -6;
    c.mask_lo = 1;
    c.mask_hi = 3;
    expect_filtered(c, ("a clipped tile, a soft mask, offset " + std::to_string((int)d)).c_str());
  }
}

TEST(RenderPatternOverflow, AClippedTileWeighsAFilterResultByTheCoverageOfItsCell) {
  // The pattern is moved by half a pixel along y, so its cell [0.5, 4.5) covers the rows 0 and 4 of a copy by half.  The tile [0, 2)^2 drawn there
  // covers the rows 0, 1, 2 of the copy by a half, one and a half, and the offset by 3 puts the filter's result on the rows 3, 4 and 5: the row 3 is
  // in the cell, the row 4 half of it, the row 5 none, and the alpha 0.5 of the tile is 1/4, 1/4 and nothing there.  Rows 3 and 4 of copy 0, row 7 of copy 1.
  Filtered c;
  c.overflow = 0;
  c.dy = 3;
  c.ty = 0.5;
  Scene sp;
  Draw p = draw(pattern_list(sp, c), kW, kH);
  Scene si;
  Draw r = draw(instance_list(si, c), kW, kH);
  ASSERT_EQ(p.result, GSHSCENE_OK);
  ASSERT_EQ(r.result, GSHSCENE_OK);
  for (uint32_t y = 0; y < kH; y++) {
    for (uint32_t x = 0; x < kW; x++) {
      const bool on = x % 4u < 2u && (y == 3u || y == 4u || y == 7u);
      EXPECT_NEAR((int)p.at8(x, y, 3), on ? 64 : 0, 1) << "the pattern at " << x << "," << y;
      EXPECT_NEAR((int)r.at8(x, y, 3), on ? 64 : 0, 1) << "the instances at " << x << "," << y;
      EXPECT_NEAR((int)p.at8(x, y, 3), (int)r.at8(x, y, 3), 1) << x << "," << y;
    }
  }
}

TEST(RenderPatternOverflow, ATileWhoseExtentIsKnownIsNotCutByItsExtentWhereTheFilterRoundsItsRegionOut) {
  // The pattern is moved by half a pixel along y and `overflow` is 1.  The filter's region is the cell [0, 4)^2 of the tile, which the device rounds
  // outward to the rows 0 to 4 of a copy (a filter's region is cut on the pixel grid), and the tile [0, 4)^2 covers the rows 0 and 4 of a copy by half:
  // alpha 1/4 there.  The tile is drawn unclipped (SVG 2), so the row 4 of a copy is the filter's result and the row 0 of the next one: two copies of
  // alpha 1/4, 1 - (3/4)^2, and not each of them weighed again by the half of the extent's quadrilateral that the row holds.  The instances of the tile
  // are the same, and the rows 1 to 3 are the tile's own alpha.
  Filtered c;
  c.size = 4;
  c.region[0] = c.region[1] = 0;
  c.region[2] = c.region[3] = 4;
  c.ty = 0.5;
  Scene sp;
  Draw p = draw(pattern_list(sp, c), kW, kH);
  Scene si;
  Draw r = draw(instance_list(si, c), kW, kH);
  ASSERT_EQ(p.result, GSHSCENE_OK);
  ASSERT_EQ(r.result, GSHSCENE_OK);
  EXPECT_EQ(p.count(GSHSCENE_ENTRY_APPROXIMATED, GSHSCENE_REASON_PATTERN_OVERFLOW), 0u) << "the extent is known";
  const int seam = (int)std::lround(255.0 * (1.0 - 0.75 * 0.75));
  for (uint32_t y = 0; y < kH; y++) {
    for (uint32_t x = 0; x < kW; x++) {
      const int want = y % 4u == 0u ? seam : expect_alpha(1);
      EXPECT_NEAR((int)r.at8(x, y, 3), want, 1) << "the instances at " << x << "," << y;
      EXPECT_NEAR((int)p.at8(x, y, 3), want, 1) << "the pattern at " << x << "," << y;
    }
  }
}

TEST(RenderPatternOverflow, AFilteredGroupInTheMaskOfATileIsDrawnAtEveryCopy) {
  // The tile is a fill of [0, 4)^2 under a soft mask whose picture is a group with an offset by 2 of the square [0, 2)^2: the mask is [2, 4) x [0, 2) of
  // each copy.  The filter is in the mask's picture, which is drawn in each copy as the tile's own units are.
  for (uint32_t overflow = 0; overflow < 2; overflow++) {
    Scene s;
    Filtered c;
    c.dx = 2;
    GSHSCENE_Paint opaque = rh::solid(0, 0, 0, 1.0);
    GSHSCENE_List * mp = s.open();
    GSHSCENE_Group mg;
    std::memset(&mg, 0, sizeof mg);
    mg.opacity = 1.0;
    mg.filter = filter_of(s, c);
    ASSERT_EQ(gshscene_list_group_push(mp, &mg, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_fill(mp, s.rect(0, 0, 2, 2), nullptr, GSHGEOM_FILL_NONZERO, &opaque, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_group_pop(mp), GSHSCENE_OK);
    GSHSCENE_Group g = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, s.alpha_mask(s.picture(mp)));
    GSHSCENE_Paint ink = rh::solid(0.9, 0.2, 0.1, 1.0);
    GSHSCENE_List * t = s.open();
    ASSERT_EQ(gshscene_list_group_push(t, &g, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_fill(t, s.rect(0, 0, 4, 4), nullptr, GSHGEOM_FILL_NONZERO, &ink, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_group_pop(t), GSHSCENE_OK);
    const GSHSCENE_Resource * tile = s.picture(t);
    GSHSCENE_Pattern pt;
    gshscene_pattern_init(&pt);
    pt.tile = tile;
    pt.w = pt.h = pt.x_step = pt.y_step = kStep;
    pt.overflow = overflow;
    const GSHSCENE_Resource * pr = nullptr;
    ASSERT_EQ(gshscene_store_intern_pattern(s.store, &pt, &pr), GSHSCENE_OK);
    s.held.push_back(pr);
    GSHSCENE_List * l = s.open();
    GSHSCENE_Paint use = rh::solid(0, 0, 0, 1.0);
    use.kind = GSHSCENE_PAINT_PATTERN;
    use.resource = pr;
    ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, kW, kH), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    Draw d = draw(l, kW, kH);
    ASSERT_EQ(d.result, GSHSCENE_OK) << overflow;
    for (uint32_t y = 0; y < kH; y++) {
      for (uint32_t x = 0; x < kW; x++) {
        const bool on = x % 4u >= 2u && y % 4u < 2u;
        EXPECT_NEAR((int)d.at8(x, y, 3), on ? 255 : 0, 1) << "overflow " << overflow << " at " << x << "," << y;
      }
    }
  }
}

TEST(RenderPatternOverflow, AFilteredTileIsDrawnInTheCallersMemoryAsInTheSinks) {
  // The filter's scratch comes from the caller's workspace, above the use's own geometry: the sizing counts it, and a pass does not reset the arena below it.
  for (double d : {-5.0, 5.0}) for (size_t extra : {(size_t)0, (size_t)6}) {
    // (a filter of several primitives holds a result of the canvas's size for each: its scratch is what the size of the caller's memory is then decided by)
    Filtered c;
    c.dx = d;
    c.dy = -d / 5.0;
    c.extra = extra;
    Options own;
    Options caller;
    caller.flags = GSHSCENE_RENDER_CALLER_MEMORY;
    Scene s0;
    Draw a = draw(pattern_list(s0, c), kW, kH, own);
    Scene s1;
    Draw b = draw(pattern_list(s1, c), kW, kH, caller);
    ASSERT_EQ(a.result, GSHSCENE_OK) << d << " " << extra;
    ASSERT_EQ(b.result, GSHSCENE_OK) << d << " " << extra;
    EXPECT_EQ(a.bytes, b.bytes) << d << " " << extra;
    Filtered n = c;
    n.overflow = 0;
    Scene s2;
    Draw e = draw(pattern_list(s2, n), kW, kH, own);
    Scene s3;
    Draw f = draw(pattern_list(s3, n), kW, kH, caller);
    ASSERT_EQ(e.result, GSHSCENE_OK) << d << " " << extra;
    ASSERT_EQ(f.result, GSHSCENE_OK) << d << " " << extra;
    EXPECT_EQ(e.bytes, f.bytes) << d << " " << extra;
  }
}

TEST(RenderPatternOverflow, AStrokePaintedWithAFilteredTileIsDrawnInTheCallersMemoryAsInTheSinks) {
  // A stroke's outline is held in the arena while the pattern that paints it is drawn: the filter of the tile takes its scratch above that and
  // does not reset the arena under it, and the render is the sink's own memory's, byte for byte.
  for (double d : {-5.0, 5.0}) for (size_t extra : {(size_t)0, (size_t)6}) {
    Filtered c;
    c.dx = d;
    c.dy = -d / 5.0;
    c.extra = extra;
    c.stroke = true;
    Options caller;
    caller.flags = GSHSCENE_RENDER_CALLER_MEMORY;
    caller.workspace_fill = 0xA5;
    Scene s0;
    Draw a = draw(pattern_list(s0, c), kW, kH);
    Scene s1;
    Draw b = draw(pattern_list(s1, c), kW, kH, caller);
    ASSERT_EQ(a.result, GSHSCENE_OK) << d << " " << extra;
    ASSERT_EQ(b.result, GSHSCENE_OK) << d << " " << extra;
    EXPECT_EQ(a.bytes, b.bytes) << d << " " << extra;
    size_t painted = 0;
    for (uint32_t y = 0; y < kH; y++) {
      for (uint32_t x = 0; x < kW; x++) {
        painted += a.at8(x, y, 3) != 0;
      }
    }
    EXPECT_GT(painted, 0u) << d << " " << extra;
  }
}

TEST(RenderPatternOverflow, AFilteredGroupInATileThatIsInATileIsDrawnAtEveryCopyOfBoth) {
  // The outer pattern (cell 8) is a fill of the 8 x 8 square with the filtered pattern, which is the inner one's copies drawn into it.  The reference is
  // the outer copies as instances of a picture of the inner tile's instances under a clip to the square.
  // The outer fill is the whole target or a part of it: a filter that takes its source from outside the fill still has it (the pass's window is the
  // render's, in the outer tile as in the inner one, which holds the filter only through the outer's tile), and what is painted is the fill's.
  for (uint32_t th : {kH, 2u * kH}) for (double d : {-5.0, -1.0, 1.0, 5.0}) for (double fx0 : {0.0, 4.0}) for (int axis : {0, 1, 2}) {
    // (a target of two rows of the outer cell: the outer copies of the second row are moved along y, which a filter's canvas follows)
    // the offset along x, along y, and along both (the pass of the inner tile is moved by a copy of the outer one along y too)
    Filtered c;
    c.dx = axis != 1 ? d : 0.0;
    c.dy = axis != 0 ? d : 0.0;
    const double fx1 = fx0 == 0.0 ? (double)kW : 12.0;
    Scene sp;
    GSHSCENE_Pattern inner;
    gshscene_pattern_init(&inner);
    inner.tile = sp.picture(filtered_tile(sp, c));
    inner.w = inner.h = inner.x_step = inner.y_step = kStep;
    inner.overflow = 1;
    const GSHSCENE_Resource * ir = nullptr;
    ASSERT_EQ(gshscene_store_intern_pattern(sp.store, &inner, &ir), GSHSCENE_OK);
    sp.held.push_back(ir);
    GSHSCENE_Paint iuse = rh::solid(0, 0, 0, 1.0);
    iuse.kind = GSHSCENE_PAINT_PATTERN;
    iuse.resource = ir;
    GSHSCENE_List * ot = sp.open();
    ASSERT_EQ(gshscene_list_fill(ot, sp.rect(0, 0, 8, 8), nullptr, GSHGEOM_FILL_NONZERO, &iuse, 0, 0.0), GSHSCENE_OK);
    GSHSCENE_Pattern outer;
    gshscene_pattern_init(&outer);
    outer.tile = sp.picture(ot);
    outer.w = outer.h = outer.x_step = outer.y_step = 8;
    outer.overflow = 1;
    const GSHSCENE_Resource * orr = nullptr;
    ASSERT_EQ(gshscene_store_intern_pattern(sp.store, &outer, &orr), GSHSCENE_OK);
    sp.held.push_back(orr);
    GSHSCENE_Paint ouse = rh::solid(0, 0, 0, 1.0);
    ouse.kind = GSHSCENE_PAINT_PATTERN;
    ouse.resource = orr;
    GSHSCENE_List * l = sp.open();
    ASSERT_EQ(gshscene_list_fill(l, sp.rect(fx0, 0, fx1, th), nullptr, GSHGEOM_FILL_NONZERO, &ouse, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    Draw p = draw(l, kW, th);
    Options caller;
    caller.flags = GSHSCENE_RENDER_CALLER_MEMORY;
    Draw pc = draw(l, kW, th, caller);

    Scene si;
    const GSHSCENE_Resource * tile = si.picture(filtered_tile(si, c));
    GSHSCENE_List * square = si.open();
    ASSERT_EQ(gshscene_list_clip_push(square, si.rect(0, 0, 8, 8), nullptr, GSHGEOM_FILL_NONZERO, 0, 0.0), GSHSCENE_OK);
    for (int b = -4; b <= 4; b++) {
      for (int a = -4; a <= 4; a++) {
        const GSHGEOM_Map m = translate(kStep * a, kStep * b);
        ASSERT_EQ(gshscene_list_instance(square, tile, &m, 0, 0.0), GSHSCENE_OK);
      }
    }
    ASSERT_EQ(gshscene_list_clip_pop(square), GSHSCENE_OK);
    const GSHSCENE_Resource * sq = si.picture(square);
    GSHSCENE_List * r = si.open();
    ASSERT_EQ(gshscene_list_clip_push(r, si.rect(fx0, 0, fx1, th), nullptr, GSHGEOM_FILL_NONZERO, 0, 0.0), GSHSCENE_OK);
    for (int j = -4; j <= 4; j++) {
      for (int i = -4; i <= 4; i++) {
        const GSHGEOM_Map m = translate(8.0 * i, 8.0 * j);
        ASSERT_EQ(gshscene_list_instance(r, sq, &m, 0, 0.0), GSHSCENE_OK);
      }
    }
    ASSERT_EQ(gshscene_list_clip_pop(r), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(r), GSHSCENE_OK);
    Draw e = draw(r, kW, th);
    ASSERT_EQ(p.result, GSHSCENE_OK) << d;
    ASSERT_EQ(e.result, GSHSCENE_OK) << d;
    EXPECT_EQ(p.count(GSHSCENE_ENTRY_APPROXIMATED, GSHSCENE_REASON_PATTERN_OVERFLOW), 0u) << d;
    size_t painted = 0;
    for (uint32_t y = 0; y < th; y++) {
      for (uint32_t x = 0; x < kW; x++) {
        // The source of a pixel is the target's pixel x - d, which an inner copy's tile holds when its position modulo 4 is 0 or 1 (the outer cell is
        // a whole number of inner steps), and which is in the target; the result is in the region of that copy and in the outer cell by its own position.
        const int sx = (int)x - (int)d;
        const int kx = sx >= 0 && sx < (int)kW && ((sx % 4) + 4) % 4 < 2 ? 1 : 0;
        const int ky = (y % 4u) < 2u ? 1 : 0;
        const int k = (double)x >= fx0 && (double)x < fx1 ? kx * ky : 0;
        painted += k > 0;
        if (axis == 0) {
          EXPECT_NEAR(alpha_of(e, x, y), k ? expect_alpha(k) : 0, 1) << d << ": the instances at " << x << "," << y;
        }
      }
    }
    if (axis == 0) {
      EXPECT_GT(painted, 0u);
    }
    EXPECT_EQ(p.bytes, e.bytes) << "axis " << axis << " offset " << d << " from " << fx0 << ": the nested pattern is the tile at every position of both";
    ASSERT_EQ(pc.result, GSHSCENE_OK) << d << " " << fx0;
    EXPECT_EQ(pc.bytes, p.bytes) << "axis " << axis << " offset " << d << " from " << fx0 << ": the same in the caller's memory";
  }
}

TEST(RenderPatternOverflow, AFilterWhoseRegionIsAutoIsReportedAndDrawnClipped) {
  Filtered c;
  c.dx = -5;
  c.region_mode = GSHSCENE_FILTER_REGION_AUTO;
  Scene s;
  Draw e = draw(pattern_list(s, c), kW, kH);
  ASSERT_EQ(e.result, GSHSCENE_OK);
  EXPECT_EQ(e.count(GSHSCENE_ENTRY_APPROXIMATED, GSHSCENE_REASON_PATTERN_OVERFLOW), 1u) << "the sink derives the region: the extent is not known";
  c.overflow = 0;
  Scene s0;
  Draw f = draw(pattern_list(s0, c), kW, kH);
  ASSERT_EQ(f.result, GSHSCENE_OK);
  EXPECT_EQ(e.bytes, f.bytes) << "the approximation is the clipped pattern, byte for byte";
}

TEST(RenderPatternOverflow, ACopyThatIsOutsideTheTargetButSpillsIntoItIsDrawn) {
  // A big spill: the tile [0, 20) in a cell of 4 on steps of 4 reaches the target from copies up to five cells before it.
  Case c = axis_case(1);
  c.tile_x1 = c.tile_y1 = 20;
  Scene s;
  Draw d = draw(list_of(s, c, 4, 4), 4, 4);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  // Pixel 0 along an axis is under copies -4 to 0 (copy i covers [4i, 4i + 20): i >= -4), five of them; likewise pixels 1 to 3.
  EXPECT_NEAR((int)d.at8(0, 0, 3), expect_alpha(25), 1);
  EXPECT_NEAR((int)d.at8(3, 3, 3), expect_alpha(25), 1);
}

TEST(RenderPatternOverflow, TheFastTiersDrawTheSpillAsTheGeneralOneDoes) {
  // Whole-pixel steps are what the period tier draws from one window; with the spill the copies overlap, and the window must hold them.  The cases
  // are the axis lattice and a skewed one, a stroke in the tile, and a target larger than a period; the bytes are the same with and without
  // the period tier (and with only the exact general tier), and the count of the tier's use says the period tier took part where it can.
  for (int variant = 0; variant < 3; variant++) {
    Case c = axis_case(1);
    if (variant == 1) {
      const double m[4] = {1.0, 0.0, 2.0, 1.0};  // a skew by whole pixels: the lattice stays integer
      const double t[2] = {0.0, 0.0};
      ASSERT_EQ(gshgeom_map_from_matrix(2, m, t, &c.map), GSHGEOM_OK);
    } else if (variant == 2) {
      c.step_x = 5;
      c.step_y = 3;
      c.tile_x1 = 9;
    }
    const uint32_t n = 40;
    Options all;
    Options none;
    none.tiers = GSHCPU_RENDER_TIERS_ALL & ~(unsigned)GSHCPU_RENDER_TIER_PERIOD;
    Scene s0;
    Draw a = draw(list_of(s0, c, n, n), n, n, all);
    Scene s1;
    Draw b = draw(list_of(s1, c, n, n), n, n, none);
    ASSERT_EQ(a.result, GSHSCENE_OK) << variant;
    ASSERT_EQ(b.result, GSHSCENE_OK) << variant;
    EXPECT_EQ(a.bytes, b.bytes) << "variant " << variant;
    EXPECT_EQ(a.summary.counted, b.summary.counted) << variant;
    EXPECT_GT(a.counters.pattern_period, 0u) << "variant " << variant << ": the period tier drew it";
    EXPECT_EQ(b.counters.pattern_period, 0u) << variant;
  }
}

TEST(RenderPatternOverflow, ASpillToTheLeftAndAboveIsDrawnToo) {
  // The tile [-2, 4)^2 in a 4 x 4 cell: copy i covers [4i - 2, 4i + 4), so along an axis pixels 0 and 1 are under copy 0 alone, 2 and 3 under
  // copies 0 and 1, 4 and 5 under copy 1, 6 and 7 under copies 1 and 2.
  const int along[8] = {1, 1, 2, 2, 1, 1, 2, 2};
  Case c = axis_case(1);
  c.tile_x0 = c.tile_y0 = -2;
  c.tile_x1 = c.tile_y1 = 4;
  Scene s;
  Draw d = draw(list_of(s, c, 8, 8), 8, 8);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  for (uint32_t y = 0; y < 8; y++) {
    for (uint32_t x = 0; x < 8; x++) {
      EXPECT_NEAR((int)d.at8(x, y, 3), expect_alpha(along[x] * along[y]), 1) << x << "," << y;
    }
  }
}

TEST(RenderPatternOverflow, ASpillAlongOneAxisOnlyIsDrawnOverItsNeighboursOnThatAxis) {
  const int along[8] = {2, 2, 1, 1, 2, 2, 1, 1};
  for (int axis = 0; axis < 2; axis++) {
    Case c = axis_case(1);
    (axis == 0 ? c.tile_x1 : c.tile_y1) = 6;
    (axis == 0 ? c.tile_y1 : c.tile_x1) = 4;
    Scene s;
    Draw d = draw(list_of(s, c, 8, 8), 8, 8);
    ASSERT_EQ(d.result, GSHSCENE_OK);
    for (uint32_t y = 0; y < 8; y++) {
      for (uint32_t x = 0; x < 8; x++) {
        const int k = along[axis == 0 ? x : y];
        EXPECT_NEAR((int)d.at8(x, y, 3), expect_alpha(k), 1) << "axis " << axis << " at " << x << "," << y;
      }
    }
  }
}

/** A pattern paint of @p tile in a cell of 8, not overflowing. */
static GSHSCENE_Paint tile_paint(Scene & s, const GSHSCENE_Resource * tile, double cell) {
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  pt.tile = tile;
  pt.w = pt.h = pt.x_step = pt.y_step = cell;
  pt.overflow = 1;
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(gshscene_store_intern_pattern(s.store, &pt, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Paint use = rh::solid(0, 0, 0, 1.0);
  use.kind = GSHSCENE_PAINT_PATTERN;
  use.resource = r;
  return use;
}

TEST(RenderPatternOverflow, AFilteredTileUnderAStrokeThatAPatternPaintsInATileIsDrawnPerCopyAndNotByThePeriodTier) {
  // The outer tile is the outline of a square, painted with the inner pattern, whose tile is a filtered group: the outer pass holds a filter
  // through a stroke as it does through a fill, so the period tier (which reads a window of one period) is not its tier.
  for (bool stroke : {false, true}) {
    Filtered c;
    c.dx = 1.0;
    Scene s;
    GSHSCENE_Paint inner = tile_paint(s, s.picture(filtered_tile(s, c)), kStep);
    GSHSCENE_List * ot = s.open();
    if (stroke) {
      GSHSCENE_Stroke_Style st;
      gshscene_stroke_style_init(&st);
      st.width = 4.0;
      const GSHSCENE_Resource * style = nullptr;
      ASSERT_EQ(gshscene_store_intern_stroke_style(s.store, &st, &style), GSHSCENE_OK);
      s.held.push_back(style);
      ASSERT_EQ(gshscene_list_stroke(ot, s.rect(2, 2, 6, 6), style, nullptr, &inner, 0, 0.0), GSHSCENE_OK);
    } else {
      ASSERT_EQ(gshscene_list_fill(ot, s.rect(0, 0, 8, 8), nullptr, GSHGEOM_FILL_NONZERO, &inner, 0, 0.0), GSHSCENE_OK);
    }
    GSHSCENE_Paint outer = tile_paint(s, s.picture(ot), 8.0);
    GSHSCENE_List * l = s.open();
    ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, (double)kW, (double)kH), nullptr, GSHGEOM_FILL_NONZERO, &outer, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    const Draw on = draw(l, kW, kH);
    Options no_period;
    no_period.tiers = GSHCPU_RENDER_TIERS_ALL & ~(unsigned)GSHCPU_RENDER_TIER_PERIOD;
    const Draw off = draw(l, kW, kH, no_period);
    ASSERT_EQ(on.result, GSHSCENE_OK) << stroke;
    EXPECT_EQ(on.count(GSHSCENE_ENTRY_REFUSED), 0u) << stroke;
    EXPECT_EQ(on.counters.pattern_period, 0u) << stroke << ": a filter's source is the copy's, which a period window does not hold";
    EXPECT_EQ(on.bytes, off.bytes) << stroke;
    size_t painted = 0;
    for (uint32_t y = 0; y < kH; y++) {
      for (uint32_t x = 0; x < kW; x++) {
        painted += on.at8(x, y, 3) != 0;
      }
    }
    EXPECT_GT(painted, 0u) << stroke;
  }
}

TEST(RenderPatternOverflow, AClippedTilesFilterResultIsCutToItsCellWithoutLeavingAnythingBehind) {
  // The cut weighs the result of a filter by the coverage of the cell's quadrilateral, which the item's geometry and the accumulator take: both are
  // given back (the allocator holds nothing after the render), and a fill drawn by the fast sweep after it is what the general tier draws.
  for (double d : {-5.0, 1.0, 5.0}) {
    Filtered c;
    c.dx = d;
    c.overflow = 0;
    Scene s;
    GSHSCENE_Paint blue = rh::solid(0, 0, 1, 1);
    const std::vector<double> octagon = {2, 0, 6, 0, 8, 2, 8, 6, 6, 8, 2, 8, 0, 6, 0, 2};
    GSHSCENE_Pattern pt;
    gshscene_pattern_init(&pt);
    pt.tile = s.picture(filtered_tile(s, c));
    pt.w = pt.h = pt.x_step = pt.y_step = kStep;
    pt.overflow = 0;
    const GSHSCENE_Resource * r = nullptr;
    ASSERT_EQ(gshscene_store_intern_pattern(s.store, &pt, &r), GSHSCENE_OK);
    s.held.push_back(r);
    GSHSCENE_Paint use = rh::solid(0, 0, 0, 1.0);
    use.kind = GSHSCENE_PAINT_PATTERN;
    use.resource = r;
    GSHSCENE_List * l = s.open();
    ASSERT_EQ(gshscene_list_fill(l, s.polygon(octagon), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, (double)kW, (double)kH), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_fill(l, s.polygon(octagon), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    tracker::Tracker t;
    GSHSCENE_Allocator alloc = tracker::allocator_for(&t);
    Options tracked;
    tracked.alloc = &alloc;
    const Draw a = draw(l, kW, kH, tracked);
    ASSERT_EQ(a.result, GSHSCENE_OK) << d;
    EXPECT_EQ(a.count(GSHSCENE_ENTRY_REFUSED), 0u) << d;
    EXPECT_TRUE(t.live.empty()) << d << ": " << t.live.size() << " blocks left";
    EXPECT_GT(t.calls, 0);
    GSHCPU_Limits lim;
    gshcpu_limits_default(&lim);
    lim.fill_coverage = GSHCPU_FILL_COVERAGE_FAST;
    Options quick;
    quick.limits = &lim;
    quick.alloc = &alloc;
    const Draw f = draw(l, kW, kH, quick);
    Options slow;
    slow.limits = &lim;
    slow.tiers = GSHCPU_RENDER_TIERS_ALL & ~(unsigned)GSHCPU_RENDER_TIER_SPARSE;
    const Draw b = draw(l, kW, kH, slow);
    ASSERT_EQ(f.result, GSHSCENE_OK) << d;
    for (size_t i = 0; i < f.bytes.size() && i < b.bytes.size(); i++) {
      EXPECT_LE(std::abs((int)(uint8_t)f.bytes[i] - (int)(uint8_t)b.bytes[i]), 2) << d << " byte " << i;
    }
    EXPECT_TRUE(t.live.empty()) << d;
    EXPECT_NE(a.at8(4, 4, 3), 0);
  }
}

/** A tile of one group with a filter, holding (by default) one pixel the flood replaces: the flood of the filter's region (@p region) in white, in the group's space. */
const GSHSCENE_Resource * flood_tile(Scene & s, const double region[4], bool unit = true) {
  GSHSCENE_Filter_Primitive prim;
  std::memset(&prim, 0, sizeof prim);
  prim.kind = GSHSCENE_FILTER_FLOOD;
  prim.color.rgba[0] = prim.color.rgba[1] = prim.color.rgba[2] = prim.color.rgba[3] = 1.0;
  prim.opacity = 1.0;
  GSHSCENE_Filter f;
  std::memset(&f, 0, sizeof f);
  f.region_mode = GSHSCENE_FILTER_REGION_EXPLICIT;
  std::memcpy(f.region, region, sizeof f.region);
  f.color_space = GSHSCENE_FILTER_SPACE_SRGB;
  f.primitive_count = 1;
  f.primitives = &prim;
  const GSHSCENE_Resource * filter = nullptr;
  EXPECT_EQ(gshscene_store_intern_filter(s.store, &f, &filter), GSHSCENE_OK);
  s.held.push_back(filter);
  GSHSCENE_Group g;
  std::memset(&g, 0, sizeof g);
  g.opacity = 1.0;
  g.filter = filter;
  GSHSCENE_List * t = s.open();
  const GSHSCENE_Paint source = rh::solid(0, 0, 0, 1.0);
  EXPECT_EQ(gshscene_list_group_push(t, &g, 0, 0.0), GSHSCENE_OK);
  if (unit) {
    EXPECT_EQ(gshscene_list_fill(t, s.rect(0, 0, 1, 1), nullptr, GSHGEOM_FILL_NONZERO, &source, 0, 0.0), GSHSCENE_OK); /* (what the flood replaces) */
  }
  EXPECT_EQ(gshscene_list_group_pop(t), GSHSCENE_OK);
  return s.picture(t);
}

/** The pattern of @p tile (cell and steps 4, clipped to its cell, under @p map), as the paint of a use. */
GSHSCENE_Paint tile_use(Scene & s, const GSHSCENE_Resource * tile, const GSHGEOM_Map * map = nullptr, double cell = kStep) {
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  pt.tile = tile;
  pt.w = pt.h = pt.x_step = pt.y_step = cell;
  pt.overflow = 0;
  if (map) {
    pt.map = *map;
  }
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(gshscene_store_intern_pattern(s.store, &pt, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Paint use = rh::solid(0, 0, 0, 1.0);
  use.kind = GSHSCENE_PAINT_PATTERN;
  use.resource = r;
  return use;
}

TEST(RenderPatternOverflow, TheFilterResultOfAClippedCopyIsCutToItsCellAndNothingElseIsTouched) {
  // A flood of the whole canvas (the result's rectangle is the target's, as wide as the layer) is cut in each copy to the copy's cell, so the
  // target is the flood whole: a cut that took one pixel too many in a row would take the first pixel of the next, which is a pixel of the flood.  A
  // flood of a region that reaches past the cell is the cell's part of it: a pixel is white where its place in the cell is inside the region and the
  // cell.  The fills before and after are the sparse sweep's (the fast coverage), which takes the accumulator the cut used as it finds it: they are
  // what the general tier draws, to rounding.  The group holds a pixel the flood replaces, or nothing.
  struct Region {
    double r[4];
    bool whole;
  };
  /* (a filter's region is x, y, width and height) */
  const Region regions[] = {{{-100, -100, 200, 200}, true}, {{1, 1, 4, 4}, false}, {{1, 0, 2, 4}, false}};
  for (const bool unit : {true, false}) {
    for (const Region & rg : regions) {
      Scene s;
      const GSHSCENE_Paint use = tile_use(s, flood_tile(s, rg.r, unit));
      const GSHSCENE_Paint blue = rh::solid(0, 0, 1, 1);
      const std::vector<double> octagon = {2, 0, 6, 0, 8, 2, 8, 6, 6, 8, 2, 8, 0, 6, 0, 2};
      GSHSCENE_List * l = s.open();
      ASSERT_EQ(gshscene_list_fill(l, s.polygon(octagon), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, (double)kW, (double)kH), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_fill(l, s.polygon(octagon), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
      tracker::Tracker t;
      GSHSCENE_Allocator alloc = tracker::allocator_for(&t);
      GSHCPU_Limits lim;
      gshcpu_limits_default(&lim);
      lim.fill_coverage = GSHCPU_FILL_COVERAGE_FAST;
      Options quick;
      quick.limits = &lim;
      quick.alloc = &alloc;
      const Draw f = draw(l, kW, kH, quick);
      Options slow;
      slow.limits = &lim;
      slow.tiers = GSHCPU_RENDER_TIERS_ALL & ~(unsigned)GSHCPU_RENDER_TIER_SPARSE;
      const Draw b = draw(l, kW, kH, slow);
      ASSERT_EQ(f.result, GSHSCENE_OK);
      ASSERT_EQ(b.result, GSHSCENE_OK);
      EXPECT_EQ(f.count(GSHSCENE_ENTRY_REFUSED), 0u);
      EXPECT_TRUE(t.live.empty());
      for (size_t i = 0; i < f.bytes.size() && i < b.bytes.size(); i++) {
        EXPECT_LE(std::abs((int)(uint8_t)f.bytes[i] - (int)(uint8_t)b.bytes[i]), 2) << "byte " << i;
      }
      for (uint32_t y = 0; y < kH; y++) {
        for (uint32_t x = 0; x < kW; x++) {
          if (x < 8 && y < 8 && !((x == 0 || x == 7) && (y == 0 || y == 7))) {
            continue; /* (the octagons' square, but for its four corners, which no fill reaches: compared with the general tier above) */
          }
          const double cx = (double)(x % 4u) + 0.5, cy = (double)(y % 4u) + 0.5;
          const bool white = rg.whole || (cx > rg.r[0] && cx < rg.r[0] + rg.r[2] && cy > rg.r[1] && cy < rg.r[1] + rg.r[3]);
          EXPECT_EQ(b.px(x, y), white ? std::string(4, '\xff') : std::string(4, '\0'))
              << x << "," << y << " region " << rg.r[0] << "," << rg.r[1] << " unit " << unit;
        }
      }
    }
  }
}

TEST(RenderPatternOverflow, AFilteredTileUnderASkewThatSpreadsTheCanvasPastSixteenTimesTheRegionIsTheSinksLimit) {
  // The pass of a copy filters its group over the copy's canvas, which a skew spreads: the canonical canvas past sixteen times the region is the
  // limit (FL5), met in the sizing as in the drawing, so the need cannot be given, and the limit is the limit and not an invalid request.
  for (int skew = 0; skew < 2; skew++) {
    Scene s;
    GSHGEOM_Map shear;
    gshgeom_map_identity(2, &shear);
    shear.m[0][1] = skew ? 100.0 : 1.0;
    const double region[4] = {-100, -100, 200, 200};
    const GSHSCENE_Paint use = tile_use(s, flood_tile(s, region), &shear);
    GSHSCENE_List * l = s.open();
    ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, (double)kW, (double)kH), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    SinkRef sink;
    ReportRef report;
    RasterRef r(blank(GSHCPU_FORMAT_RGBA8_PREMULTIPLIED, kW, kH));
    GSHSCENE_Target target = target_of(r.raster);
    GSHSCENE_Render_Request req = request_of(l, &target, report.report);
    size_t need = 0;
    const GSHSCENE_Result sized = gshscene_sink_workspace_bytes(sink.sink, &req, &need);
    EXPECT_EQ(sized, skew ? GSHSCENE_ERR_LIMIT : GSHSCENE_OK) << "skew " << skew;
  }
}

TEST(RenderPatternOverflow, TheCopiesOfAUseAreCountedOverTheFillAndOnlyAFilteredTileCountsThemOverTheWindow) {
  // PC8 and PC12: a tile that holds a filter is drawn over the render's whole window (the filter reads what the fill does not reach), so its copies
  // are counted there; every other tile's are those the fill's rectangle meets.  A tile whose group has a soft mask, or whose pattern fill's tile
  // holds a filter, is counted by what it holds: the mask's picture and the nested tile are scanned, and a fill or a stroke of a pattern is looked in.
  const double region[4] = {-100, -100, 200, 200};
  struct Case {
    const char * what;
    bool filtered;
  };
  const Case cases[] = {{"plain", false}, {"soft mask", false}, {"soft mask holding a filter", true}, {"nested pattern", false},
      {"nested pattern holding a filter", true}, {"stroke with nested pattern holding a filter", true}};
  for (int which = 0; which < 6; which++) {
    /* whether the use of the tile, in a fill of 8 by 8 or of 32 by 32 on a target of 32 by 32, is refused when its copies are at most @p cap */
    auto refused = [&](bool large, uint64_t cap) {
      Scene s;
      const GSHSCENE_Paint ink = rh::solid(0.9, 0.2, 0.1, 1.0);
      GSHSCENE_List * t = s.open();
      const GSHSCENE_Resource * inner_tile = flood_tile(s, region);
      const GSHSCENE_Resource * plain_tile = s.picture_of(s.rect(0, 0, 2, 2), ink);
      switch (which) {
        case 0:
          EXPECT_EQ(gshscene_list_fill(t, s.rect(0, 0, 2, 2), nullptr, GSHGEOM_FILL_NONZERO, &ink, 0, 0.0), GSHSCENE_OK);
          break;
        case 1:
        case 2: {
          GSHSCENE_Group g = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, s.alpha_mask(which == 2 ? inner_tile : plain_tile));
          EXPECT_EQ(gshscene_list_group_push(t, &g, 0, 0.0), GSHSCENE_OK);
          EXPECT_EQ(gshscene_list_fill(t, s.rect(0, 0, 2, 2), nullptr, GSHGEOM_FILL_NONZERO, &ink, 0, 0.0), GSHSCENE_OK);
          EXPECT_EQ(gshscene_list_group_pop(t), GSHSCENE_OK);
          break;
        }
        default: {
          const GSHSCENE_Paint nested = tile_use(s, which == 3 ? plain_tile : inner_tile, nullptr, 2.0);
          if (which == 5) {
            GSHSCENE_Stroke_Style st;
            gshscene_stroke_style_init(&st);
            st.width = 1.0;
            const GSHSCENE_Resource * style = nullptr;
            EXPECT_EQ(gshscene_store_intern_stroke_style(s.store, &st, &style), GSHSCENE_OK);
            s.held.push_back(style);
            EXPECT_EQ(gshscene_list_stroke(t, s.rect(0.5, 0.5, 3.5, 3.5), style, nullptr, &nested, 0, 0.0), GSHSCENE_OK);
          } else {
            EXPECT_EQ(gshscene_list_fill(t, s.rect(0, 0, 4, 4), nullptr, GSHGEOM_FILL_NONZERO, &nested, 0, 0.0), GSHSCENE_OK);
          }
          break;
        }
      }
      const GSHSCENE_Paint use = tile_use(s, s.picture(t));
      GSHSCENE_List * l = s.open();
      EXPECT_EQ(gshscene_list_fill(l, s.rect(0, 0, large ? 32.0 : 8.0, large ? 32.0 : 8.0), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0),
          GSHSCENE_OK);
      EXPECT_EQ(gshscene_list_close(l), GSHSCENE_OK);
      GSHCPU_Limits lim;
      gshcpu_limits_default(&lim);
      lim.max_pattern_cells = cap;
      Options o;
      o.limits = &lim;
      const Draw d = draw(l, 32, 32, o);
      EXPECT_EQ(d.result, GSHSCENE_OK) << cases[which].what;
      return d.count(GSHSCENE_ENTRY_REFUSED) != 0u;
    };
    uint64_t least[2] = {0, 0};
    for (int large = 0; large < 2; large++) {
      uint64_t lo = 1, hi = 1u << 20; /* refused at lo (a fill of at least two copies), not refused at hi */
      ASSERT_TRUE(refused(large != 0, lo)) << cases[which].what;
      ASSERT_FALSE(refused(large != 0, hi)) << cases[which].what;
      while (hi - lo > 1) {
        const uint64_t mid = lo + (hi - lo) / 2;
        (refused(large != 0, mid) ? lo : hi) = mid;
      }
      least[large] = hi;
    }
    if (cases[which].filtered) {
      EXPECT_EQ(least[0], least[1]) << cases[which].what << ": counted over the window, whatever the fill's rectangle";
    } else {
      EXPECT_LT(least[0], least[1]) << cases[which].what << ": counted over what the fill meets";
    }
  }
}

TEST(RenderPatternOverflow, ACopyPastTheRangeTheSinkDrawsIsTheLimitOfItsUseAndNotAFailure) {
  // The lattice puts a copy's cell far from the pass's origin: a cell so large that the target is inside the first copy, whose corner is far to the
  // left (the pattern's map scales by @p scale, so that the filter's region, which is bounded in the group's space, reaches the target).  Its position
  // in the cell (what the filter's result is cut by) passes what the scan converter takes, or the copy's shift passes the lattice's own bound (2^40
  // pixels): either is the sink's limit, which refuses the use that is painted with the pattern and goes on, as a use that is too large in any other
  // way is.
  struct Far {
    double cell, scale, shift;
  };
  const Far fars[] = {{3.0e4, 1.0e3, -2.0e7}, {4.0e4, 1.0e8, -2.0e12}};
  for (const Far & far : fars) {
    Scene s;
    const double region[4] = {-far.shift / far.scale - 10.0, -10, 50, 50};
    GSHGEOM_Map move = scale(far.scale, far.scale);
    move.t[0] = far.shift;
    const GSHSCENE_Paint use = tile_use(s, flood_tile(s, region, false), &move, far.cell); /* (no unit in the group: a unit's geometry is out of range first) */
    GSHSCENE_List * l = s.open();
    ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, (double)kW, (double)kH), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    const Draw d = draw(l, kW, kH);
    EXPECT_EQ(d.result, GSHSCENE_OK) << far.cell;
    EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), 1u) << far.cell;
    EXPECT_EQ(d.bytes, std::string((size_t)kW * kH * 4u, '\0')) << far.cell;
  }
}

TEST(RenderPatternOverflow, TheCutOfAClippedCopysFilterResultCountsTheCellsOfItsQuadrilateralAndThePixelsItIsCutOver) {
  // The work between two checks of a copy is what the copy does: its group's layer, the filter, and the cut.  The cut is the cells of the cell's
  // quadrilateral over the filter result's rectangle (here the whole canvas, 16 by 8: a cell of four rows has eight cells, the crossings of its two
  // vertical sides) and the pixels of that rectangle (128).  The figures are measured (the whole flood: four passes over the 128 pixels of the
  // canvas and the cut's eight cells); each of the cut's two terms is in them.
  struct Probe {
    double region[4];
    uint64_t work;
  };
  const Probe probes[] = {{{-100, -100, 200, 200}, 4u * 128u + 8u}, {{1, 1, 4, 4}, 294}, {{1, 0, 2, 4}, 276}};
  for (const Probe & probe : probes) {
    Scene s;
    const GSHSCENE_Paint use = tile_use(s, flood_tile(s, probe.region));
    GSHSCENE_List * l = s.open();
    ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, (double)kW, (double)kH), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    const Draw d = draw(l, kW, kH);
    ASSERT_EQ(d.result, GSHSCENE_OK);
    EXPECT_EQ(d.summary.work_max, probe.work) << probe.region[0] << "," << probe.region[1] << "," << probe.region[2] << "," << probe.region[3];
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

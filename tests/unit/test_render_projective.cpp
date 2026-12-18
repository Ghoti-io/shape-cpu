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
 * The planar projective item (shape-scene's projective.h, PJ1 to PJ12): the source of a pixel against an oracle in exact rational arithmetic
 * (tools/gen-projective-vectors.py), and the sink's wiring of it: the capability, the placement by the chain (PJ2), the texel grid and its
 * window (PJ4), the coverage and the clips, damage, caller memory, the refusals (PJ8), and an item that draws nothing (PJ6, PJ7).
 */

#include <gtest/gtest.h>

#include "../../src/render/render_internal.h"
#include "../mask_helpers.h"
#include "../projective_vectors.h"

#include <ghoti.io/shape-cpu/shape-cpu.h>
#include <ghoti.io/shape-geometry/shape-geometry.h>
#include <ghoti.io/shape-scene/shape-scene.h>

#include <algorithm>
#include <cmath>
#include <vector>

using namespace mh;

namespace {

/* --- the pixel, against the oracle -------------------------------------------------------------------------- */

TEST(RenderProjective, ThePixelMatchesTheExactOracle) {
  size_t checked = 0;
  size_t nothing = 0;
  for (const pjvec::Case & c : pjvec::cases()) {
    GSHCPU_Projective pj;
    ASSERT_EQ(gshcpu_render_projective_open(&pj, c.p.data()), 1) << c.name;
    double image[2 * GSHSCENE_PROJECTIVE_MAX_VERTICES];
    ASSERT_EQ(gshcpu_render_projective_image(&pj, c.poly.data(), (size_t)c.n, image), (size_t)c.n) << c.name;
    GSHCPU_Texture t{c.tex.data(), 4u * (size_t)c.w, c.w, c.h, c.x0, c.y0};
    for (const pjvec::Pixel & px : c.pixels) {
      double got[4] = {0, 0, 0, 0};
      uint64_t cells = 0;
      const int r = gshcpu_render_projective_pixel(&pj, &t, (uint32_t)c.magnify, (uint32_t)c.minify, px.x, px.y, image, (size_t)c.n,
          UINT64_MAX, &cells, got);
      ASSERT_NE(r, -1) << c.name;
      ASSERT_EQ(r == 1, px.draws != 0) << c.name << " pixel " << px.x << "," << px.y;
      checked++;
      if (!px.draws) {
        nothing++;
        continue;
      }
      for (int k = 0; k < 4; k++) {
        EXPECT_NEAR(got[k], px.v[k], 1e-12 * std::max(1.0, std::fabs(px.v[k])))
            << c.name << " pixel " << px.x << "," << px.y << " component " << k;
      }
    }
  }
  EXPECT_GT(checked, 2000u);
  EXPECT_GT(nothing, 100u) << "the pixels that draw nothing (outside the image, past the horizon) are in the population";
}

TEST(RenderProjective, ACountingCallVisitsTheSameCellsAsTheDrawingOne) {
  const pjvec::Case & c = pjvec::cases()[3]; /* translate-area */
  GSHCPU_Projective pj;
  ASSERT_EQ(gshcpu_render_projective_open(&pj, c.p.data()), 1);
  double image[2 * GSHSCENE_PROJECTIVE_MAX_VERTICES];
  ASSERT_EQ(gshcpu_render_projective_image(&pj, c.poly.data(), (size_t)c.n, image), (size_t)c.n);
  GSHCPU_Texture t{c.tex.data(), 4u * (size_t)c.w, c.w, c.h, c.x0, c.y0};
  uint64_t counted = 0;
  uint64_t drawn = 0;
  double out[4];
  ASSERT_EQ(gshcpu_render_projective_pixel(&pj, &t, 3, 3, 3, 4, image, (size_t)c.n, UINT64_MAX, &counted, nullptr), 1);
  ASSERT_EQ(gshcpu_render_projective_pixel(&pj, &t, 3, 3, 3, 4, image, (size_t)c.n, UINT64_MAX, &drawn, out), 1);
  EXPECT_EQ(counted, drawn);
  EXPECT_GE(counted, 1u);
  /* and a limit below the count is the pixel's limit, before any texel is read */
  uint64_t over = 0;
  EXPECT_EQ(gshcpu_render_projective_pixel(&pj, &t, 3, 3, 3, 4, image, (size_t)c.n, counted - 1u, &over, nullptr), counted > 1u ? -1 : 1);
  EXPECT_EQ(gshcpu_render_projective_pixel(&pj, &t, 3, 3, 3, 4, image, (size_t)c.n, counted, &over, nullptr), 1) << "a limit passes exactly at the count";
}

TEST(RenderProjective, AHomographyThatIsNotInvertibleOrNotFiniteIsNotOpened) {
  const double singular[9] = {1, 2, 0, 2, 4, 0, 0, 0, 1};
  GSHCPU_Projective pj;
  EXPECT_EQ(gshcpu_render_projective_open(&pj, singular), 0);
  const double huge[9] = {1e200, 0, 0, 0, 1e200, 0, 0, 0, 1e200};
  EXPECT_EQ(gshcpu_render_projective_open(&pj, huge), 0) << "the adjugate overflows";
  const double fine[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  EXPECT_EQ(gshcpu_render_projective_open(&pj, fine), 1);
}

/* --- the sink ----------------------------------------------------------------------------------------------- */

const double kPerspective[9] = {1.25, 0.125, 3, -0.125, 1.0, 2, 0.0078125, 0.00390625, 1};
const double kQuad[8] = {0, 0, 16, 0, 16, 12, 0, 12};

/** A picture of one rectangle fill in @p paint; the picture's items are the texels. */
const GSHSCENE_Resource * flat(Scene & s, double w, double h, const GSHSCENE_Paint & paint) {
  return s.picture_of(s.rect(0, 0, w, h), paint);
}

/** A list of the projective item of @p pic. */
GSHSCENE_List * item_list(Scene & s, const GSHSCENE_Resource * pic, const int32_t * window, const double * h, const double * poly, size_t n,
    GSHSCENE_Image_Filter mag, GSHSCENE_Image_Filter mn) {
  GSHSCENE_List * l = s.open();
  EXPECT_EQ(gshscene_list_projective(l, pic, window, h, poly, n, mag, mn, 0, 0.0), GSHSCENE_OK);
  EXPECT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  return l;
}

/** The fill of the image of the polygon (the double arithmetic of the item's own) in @p paint. */
GSHSCENE_List * image_fill(Scene & s, const double * h, const double * poly, size_t n, const GSHSCENE_Paint & paint) {
  std::vector<double> xy;
  for (size_t i = 0; i < n; i++) {
    const double x = poly[2 * i], y = poly[2 * i + 1];
    const double w = h[6] * x + h[7] * y + h[8];
    xy.push_back((h[0] * x + h[1] * y + h[2]) / w);
    xy.push_back((h[3] * x + h[4] * y + h[5]) / w);
  }
  GSHSCENE_List * l = s.open();
  EXPECT_EQ(gshscene_list_fill(l, s.polygon(xy), nullptr, GSHGEOM_FILL_NONZERO, &paint, 0, 0.0), GSHSCENE_OK);
  EXPECT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  return l;
}

int max_diff(const Draw & a, const Draw & b) {
  EXPECT_EQ(a.bytes.size(), b.bytes.size());
  int worst = 0;
  for (size_t i = 0; i < a.bytes.size() && i < b.bytes.size(); i++) {
    worst = std::max(worst, std::abs((int)(uint8_t)a.bytes[i] - (int)(uint8_t)b.bytes[i]));
  }
  return worst;
}

static GSHSCENE_Sink_Caps caps_of_cpu() {
  SinkRef sink;
  RasterRef r(blank(GSHCPU_FORMAT_RGBA8_PREMULTIPLIED, 4, 4));
  GSHSCENE_Target t = target_of(r.raster);
  GSHSCENE_Sink_Caps caps{};
  EXPECT_EQ(gshscene_sink_caps(sink.sink, &t, &caps), GSHSCENE_OK);
  return caps;
}

TEST(RenderProjective, TheSinkClaimsTheKindAndTheCapability) {
  const GSHSCENE_Sink_Caps caps = caps_of_cpu();
  EXPECT_NE(caps.item_kinds & (UINT32_C(1) << GSHSCENE_ITEM_PROJECTIVE), 0u);
  EXPECT_NE(caps.flags & GSHSCENE_CAP_PROJECTIVE, 0u);
  EXPECT_EQ(caps.image_filters & ((UINT32_C(1) << GSHSCENE_IMAGE_FILTER_COUNT) - 1u), (UINT32_C(1) << GSHSCENE_IMAGE_FILTER_COUNT) - 1u);
}

TEST(RenderProjective, AUniformPictureIsTheFillOfTheImageOfThePolygonUnderEveryFilter) {
  /* the coverage, the clip-free composition and the polygon's rounding are a fill's: a picture of one color drawn through a homography is that
   * color over the image of the polygon, the anti-aliased edge included */
  const GSHSCENE_Image_Filter filters[] = {GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_CUBIC,
      GSHSCENE_IMAGE_FILTER_AREA};
  const double tri[6] = {1, 1, 15, 2, 6, 11};
  for (GSHSCENE_Image_Filter f : filters) {
    for (int shape = 0; shape < 2; shape++) {
      Scene s;
      const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
      const GSHSCENE_Resource * pic = flat(s, 16, 12, red);
      const int32_t window[4] = {0, 0, 16, 12};
      const double * poly = shape ? tri : kQuad;
      const size_t n = shape ? 3 : 4;
      Options o;
      o.backdrop = false;
      const Draw got = draw(item_list(s, pic, window, kPerspective, poly, n, f, f), 32, 32, o);
      const Draw want = draw(image_fill(s, kPerspective, poly, n, red), 32, 32, o);
      ASSERT_EQ(got.result, GSHSCENE_OK);
      EXPECT_EQ(got.count(GSHSCENE_ENTRY_REFUSED), 0u);
      EXPECT_LE(max_diff(got, want), 1) << "filter " << f << " shape " << shape;
      size_t partial = 0;
      for (uint32_t y = 0; y < 32; y++) {
        for (uint32_t x = 0; x < 32; x++) {
          const uint8_t a = got.at8(x, y, 3);
          partial += a != 0 && a != 255 ? 1u : 0u;
        }
      }
      EXPECT_GT(partial, 8u) << "the edge is anti-aliased";
    }
  }
}

TEST(RenderProjective, TheChainAppliesAfterTheHomographyAndNotToTheTexels) {
  /* PJ2: an instance's map is applied after H; PJ4: the picture's texels are the same wherever the item is placed.  So the item under an
   * instance that translates is the item with the translation folded into H, bit for bit, with a picture that is not uniform. */
  Scene s;
  GSHSCENE_List * pl = s.open();
  const GSHSCENE_Paint a = rh::solid(1, 0, 0, 1), b = rh::solid(0, 0, 1, 1), c = rh::solid(0, 0.5, 0, 1);
  ASSERT_EQ(gshscene_list_fill(pl, s.rect(0, 0, 8, 6), nullptr, GSHGEOM_FILL_NONZERO, &a, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(pl, s.rect(8, 0, 16, 6), nullptr, GSHGEOM_FILL_NONZERO, &b, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(pl, s.rect(0, 6, 16, 12), nullptr, GSHGEOM_FILL_NONZERO, &c, 0, 0.0), GSHSCENE_OK);
  const GSHSCENE_Resource * pic = s.picture(pl);
  const int32_t window[4] = {0, 0, 16, 12};
  const double h[9] = {1.25, 0.125, 0, -0.125, 1.0, 0, 0.0078125, 0.00390625, 1};
  /* the translation by (5, 3) after H: row 0 gains 5 * row 2, row 1 gains 3 * row 2 */
  const double folded[9] = {h[0] + 5 * h[6], h[1] + 5 * h[7], h[2] + 5 * h[8], h[3] + 3 * h[6], h[4] + 3 * h[7], h[5] + 3 * h[8], h[6], h[7], h[8]};
  GSHSCENE_List * inner = item_list(s, pic, window, h, kQuad, 4, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_AREA);
  const GSHSCENE_Resource * inner_pic = s.picture(inner);
  GSHSCENE_List * outer = s.open();
  const GSHGEOM_Map move = translate(5, 3);
  ASSERT_EQ(gshscene_list_instance(outer, inner_pic, &move, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(outer), GSHSCENE_OK);
  GSHSCENE_List * flat_list = item_list(s, pic, window, folded, kQuad, 4, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_AREA);
  const Draw x = draw(outer, 40, 40);
  const Draw y = draw(flat_list, 40, 40);
  ASSERT_EQ(x.result, GSHSCENE_OK);
  ASSERT_EQ(y.result, GSHSCENE_OK);
  EXPECT_EQ(x.bytes, y.bytes);
  EXPECT_NE(x.px(12, 12), std::string(4, '\0')) << "something is drawn";
}

TEST(RenderProjective, TheWindowsCornerIsTheGridsOriginAndTheTargetsMapDoesNotMoveTheTexels) {
  /* the same picture drawn at the origin and shifted by (10, 20), the window following it and H taking the shift back: the same pixels */
  const GSHSCENE_Paint a = rh::solid(1, 0, 0, 1), b = rh::solid(0, 0, 1, 1);
  Draw out[2];
  for (int shifted = 0; shifted < 2; shifted++) {
    Scene s;
    const double dx = shifted ? 10 : 0, dy = shifted ? 20 : 0;
    GSHSCENE_List * pl = s.open();
    ASSERT_EQ(gshscene_list_fill(pl, s.rect(dx, dy, dx + 4, dy + 8), nullptr, GSHGEOM_FILL_NONZERO, &a, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_fill(pl, s.rect(dx + 4, dy, dx + 8, dy + 8), nullptr, GSHGEOM_FILL_NONZERO, &b, 0, 0.0), GSHSCENE_OK);
    const GSHSCENE_Resource * pic = s.picture(pl);
    const int32_t window[4] = {(int32_t)dx, (int32_t)dy, (int32_t)dx + 8, (int32_t)dy + 8};
    /* H takes the shifted picture space to where the unshifted one went: H' = H T(-dx, -dy) */
    const double h0[9] = {2.0, 0.25, 4, -0.25, 2.0, 3, 0.015625, 0.0078125, 1};
    double h[9];
    for (int i = 0; i < 3; i++) {
      h[3 * i] = h0[3 * i];
      h[3 * i + 1] = h0[3 * i + 1];
      h[3 * i + 2] = h0[3 * i] * -dx + h0[3 * i + 1] * -dy + h0[3 * i + 2];
    }
    const double poly[8] = {dx, dy, dx + 8, dy, dx + 8, dy + 8, dx, dy + 8};
    out[shifted] = draw(item_list(s, pic, window, h, poly, 4, GSHSCENE_IMAGE_FILTER_CUBIC, GSHSCENE_IMAGE_FILTER_LINEAR), 32, 32);
    ASSERT_EQ(out[shifted].result, GSHSCENE_OK);
  }
  EXPECT_EQ(out[0].bytes, out[1].bytes);
  EXPECT_NE(out[0].px(8, 8), std::string(4, '\0'));
  /* and under the target's own map, the texels are the grid's and the polygon follows the map: scaled 2 by 2, the item covers a larger area */
  Scene s;
  const GSHSCENE_Resource * pic = flat(s, 8, 8, a);
  const int32_t window[4] = {0, 0, 8, 8};
  const double poly[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  const double h[9] = {1, 0, 1, 0, 1, 1, 0, 0, 1};
  Options o;
  const GSHGEOM_Map two = scale(2, 2);
  o.map = &two;
  const Draw d = draw(item_list(s, pic, window, h, poly, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST), 32, 32, o);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.px(2, 2), std::string("\xff\x00\x00\xff", 4));
  EXPECT_EQ(d.px(17, 17), std::string("\xff\x00\x00\xff", 4));
  EXPECT_EQ(d.px(18, 18), std::string(4, '\0')) << "the image is (2, 2) to (18, 18)";
  EXPECT_EQ(d.px(1, 1), std::string(4, '\0'));
}

TEST(RenderProjective, AClipAndAGroupWeighTheItemAsTheyWeighAFill) {
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const double tri[6] = {1, 1, 15, 2, 6, 11};
  Draw got;
  Draw want;
  for (int fill = 0; fill < 2; fill++) {
    Scene s;
    const GSHSCENE_Resource * pic = flat(s, 16, 12, red);
    const int32_t window[4] = {0, 0, 16, 12};
    GSHSCENE_List * l = s.open();
    GSHSCENE_Group g = s.group(0.5);
    ASSERT_EQ(gshscene_list_group_push(l, &g, 0, 0.0), GSHSCENE_OK);
    /* the clip is inside the group, so that it is the item's own pixels it weighs (a clip outside is the group pop's) */
    ASSERT_EQ(gshscene_list_clip_push(l, s.rect(9.5, 6.25, 24, 20), nullptr, GSHGEOM_FILL_NONZERO, 0, 0.0), GSHSCENE_OK);
    if (fill) {
      std::vector<double> xy;
      for (int i = 0; i < 3; i++) {
        const double x = tri[2 * i], y = tri[2 * i + 1];
        const double w = kPerspective[6] * x + kPerspective[7] * y + kPerspective[8];
        xy.push_back((kPerspective[0] * x + kPerspective[1] * y + kPerspective[2]) / w);
        xy.push_back((kPerspective[3] * x + kPerspective[4] * y + kPerspective[5]) / w);
      }
      ASSERT_EQ(gshscene_list_fill(l, s.polygon(xy), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
    } else {
      ASSERT_EQ(gshscene_list_projective(l, pic, window, kPerspective, tri, 3, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_LINEAR, 0, 0.0),
          GSHSCENE_OK);
    }
    ASSERT_EQ(gshscene_list_clip_pop(l), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_group_pop(l), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    (fill ? want : got) = draw(l, 32, 32);
    ASSERT_EQ((fill ? want : got).result, GSHSCENE_OK);
  }
  EXPECT_LE(max_diff(got, want), 1);
  EXPECT_NE(got.px(10, 8), std::string(4, '\0'));
}

TEST(RenderProjective, ADamageIsTheWholeRendersPixelsAndCallerMemoryChangesNothing) {
  Scene s;
  GSHSCENE_List * pl = s.open();
  const GSHSCENE_Paint a = rh::solid(1, 0, 0, 1), b = rh::solid(0, 0, 1, 1);
  ASSERT_EQ(gshscene_list_fill(pl, s.rect(0, 0, 8, 12), nullptr, GSHGEOM_FILL_NONZERO, &a, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(pl, s.rect(8, 0, 16, 12), nullptr, GSHGEOM_FILL_NONZERO, &b, 0, 0.0), GSHSCENE_OK);
  const GSHSCENE_Resource * pic = s.picture(pl);
  const int32_t window[4] = {0, 0, 16, 12};
  GSHSCENE_List * l = item_list(s, pic, window, kPerspective, kQuad, 4, GSHSCENE_IMAGE_FILTER_CUBIC, GSHSCENE_IMAGE_FILTER_AREA);
  const Draw whole = draw(l, 32, 32);
  ASSERT_EQ(whole.result, GSHSCENE_OK);
  const GSHSCENE_Rect damage = {9, 7, 21, 19};
  Options o;
  o.damage = &damage;
  const Draw part = draw(l, 32, 32, o);
  ASSERT_EQ(part.result, GSHSCENE_OK);
  EXPECT_EQ(part.need, whole.need) << "the texels are drawn over the whole extent, whatever the damage: the same layers";
  for (uint32_t y = 0; y < 32; y++) {
    for (uint32_t x = 0; x < 32; x++) {
      const bool in = x >= 9 && x < 21 && y >= 7 && y < 19;
      EXPECT_EQ(part.px(x, y), in ? whole.px(x, y) : std::string(4, '\0')) << x << "," << y;
    }
  }
  Options caller;
  caller.flags = GSHSCENE_RENDER_CALLER_MEMORY;
  const Draw mem = draw(l, 32, 32, caller);
  ASSERT_EQ(mem.result, GSHSCENE_OK);
  EXPECT_EQ(mem.bytes, whole.bytes);
  EXPECT_GT(mem.need, 0u);
  /* a damage that misses the image draws nothing, and is not an error */
  const GSHSCENE_Rect far_away = {30, 30, 32, 32};
  Options miss;
  miss.damage = &far_away;
  const Draw none = draw(l, 32, 32, miss);
  EXPECT_EQ(none.result, GSHSCENE_OK);
  EXPECT_EQ(none.bytes, std::string(32 * 32 * 4, '\0'));
  /* ... and what comes after it is where it was: the stack of frames is what it was before the item */
  GSHSCENE_List * after = s.open();
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * pic2 = flat(s, 16, 12, red);
  ASSERT_EQ(gshscene_list_projective(after, pic2, window, kPerspective, kQuad, 4, GSHSCENE_IMAGE_FILTER_CUBIC, GSHSCENE_IMAGE_FILTER_AREA, 0, 0.0),
      GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(after, s.rect(30, 30, 32, 32), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(after), GSHSCENE_OK);
  const Draw tail = draw(after, 32, 32, miss);
  ASSERT_EQ(tail.result, GSHSCENE_OK);
  EXPECT_EQ(tail.px(31, 31), std::string("\xff\x00\x00\xff", 4));
  EXPECT_EQ(tail.px(30, 30), std::string("\xff\x00\x00\xff", 4));
  EXPECT_EQ(tail.px(29, 29), std::string(4, '\0'));
}

TEST(RenderProjective, ANestOfItemsInPicturesUnderDeepInstancesIsDrawnWhateverItsDepth) {
  /* the item is under 24 instances and its picture holds the next item, four deep: each texel pass sets aside the maps of everything above
   * it, so the room the layout reserves is by the passes and the levels, not by either alone */
  Scene s;
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const int32_t w8[4] = {0, 0, 8, 8};
  const double q8[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const GSHSCENE_Resource * pic = flat(s, 8, 8, red);
  for (int depth = 0; depth < 3; depth++) {
    pic = s.picture(item_list(s, pic, w8, ident, q8, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST));
  }
  /* the picture of the first item, then 24 instances above the item that holds it */
  const GSHSCENE_Resource * under = s.picture(item_list(s, pic, w8, ident, q8, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST));
  const GSHGEOM_Map shift = translate(1, 0);
  for (int depth = 0; depth < 24; depth++) {
    GSHSCENE_List * l = s.open();
    ASSERT_EQ(gshscene_list_instance(l, under, &shift, 0, 0.0), GSHSCENE_OK);
    under = s.picture(l);
  }
  GSHSCENE_List * top = s.open();
  const GSHGEOM_Map none = translate(0, 0);
  ASSERT_EQ(gshscene_list_instance(top, under, &none, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(top), GSHSCENE_OK);
  Options caller;
  caller.flags = GSHSCENE_RENDER_CALLER_MEMORY;
  caller.workspace_fill = 0x7f;
  const Draw d = draw(top, 40, 12, caller);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  /* the 24 shifts of one pixel each, the maps of the instances are not the texels': the texels are at the origin, the instances place the image */
  for (uint32_t y = 0; y < 12; y++) {
    for (uint32_t x = 0; x < 40; x++) {
      EXPECT_EQ(d.px(x, y), x >= 24 && x < 32 && y < 8 ? std::string("\xff\x00\x00\xff", 4) : std::string(4, '\0')) << x << "," << y;
    }
  }
  EXPECT_EQ(draw(top, 40, 12).bytes, d.bytes);
}

TEST(RenderProjective, AnItemInAPictureInAnItemIsDrawnAndTheMapsComeBack) {
  /* a projective item whose picture holds a projective item, inside an instance, then a fill after it: the enclosing instance's map is set aside
   * for the texel passes and is back for the fill, which lands where the instance puts it */
  Scene s;
  const GSHSCENE_Paint g = rh::solid(0, 0.5, 0, 1), red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * leaf = flat(s, 8, 8, g);
  const int32_t w8[4] = {0, 0, 8, 8};
  const double q8[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  const double half[9] = {0.5, 0, 0, 0, 0.5, 0, 0, 0, 1};
  GSHSCENE_List * mid = item_list(s, leaf, w8, half, q8, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST);
  const GSHSCENE_Resource * mid_pic = s.picture(mid);
  const double bigger[9] = {2, 0, 0, 0, 2, 0, 0, 0, 1};
  GSHSCENE_List * inner = s.open();
  ASSERT_EQ(gshscene_list_projective(inner, mid_pic, w8, bigger, q8, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST, 0, 0.0),
      GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(inner, s.rect(0, 0, 2, 2), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
  const GSHSCENE_Resource * inner_pic = s.picture(inner);
  GSHSCENE_List * top = s.open();
  const GSHGEOM_Map move = translate(20, 20);
  ASSERT_EQ(gshscene_list_instance(top, inner_pic, &move, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(top), GSHSCENE_OK);
  const Draw d = draw(top, 40, 40);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  /* the leaf at half size on the middle's grid (4 by 4), doubled: 8 by 8 of green at the instance's origin, the red 2 by 2 over its corner */
  EXPECT_EQ(d.px(21, 21), std::string("\xff\x00\x00\xff", 4)) << "the fill after the nest is under the instance's map";
  EXPECT_EQ(d.px(27, 27), std::string("\x00\x80\x00\xff", 4));
  EXPECT_EQ(d.px(28, 28), std::string(4, '\0'));
  EXPECT_EQ(d.px(19, 19), std::string(4, '\0'));
  Options caller;
  caller.flags = GSHSCENE_RENDER_CALLER_MEMORY;
  EXPECT_EQ(draw(top, 40, 40, caller).bytes, d.bytes);
}

TEST(RenderProjective, TheTargetMapOfAnOuterPassComesBackAfterAnInnerOne) {
  /* the outer item's picture holds an item and then a fill: the fill is still under the outer pass's translation onto its grid */
  Scene s;
  const GSHSCENE_Paint green = rh::solid(0, 0.5, 0, 1), red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * leaf = flat(s, 8, 8, green);
  const int32_t w0[4] = {0, 0, 8, 8};
  const int32_t w4[4] = {4, 4, 12, 12};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double q8[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  const double q4[8] = {4, 4, 12, 4, 12, 12, 4, 12};
  GSHSCENE_List * inner = s.open();
  ASSERT_EQ(gshscene_list_projective(inner, leaf, w0, ident, q8, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST, 0, 0.0),
      GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(inner, s.rect(4, 4, 6, 6), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
  const GSHSCENE_Resource * inner_pic = s.picture(inner);
  const Draw d = draw(item_list(s, inner_pic, w4, ident, q4, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST), 16, 16);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.px(4, 4), std::string("\xff\x00\x00\xff", 4)) << "the fill is at the outer window's corner";
  EXPECT_EQ(d.px(5, 5), std::string("\xff\x00\x00\xff", 4));
  EXPECT_EQ(d.px(7, 7), std::string("\x00\x80\x00\xff", 4)) << "the inner item's texels, shifted by the outer grid";
  EXPECT_EQ(d.px(9, 9), std::string(4, '\0'));
}

TEST(RenderProjective, AnItemWhoseImageIsOutsideAMasksPopRegionDrawsNothingAndTheMasksFrameStays) {
  Scene s;
  const GSHSCENE_Paint white = rh::solid(1, 1, 1, 1), red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * leaf = flat(s, 4, 4, white);
  const int32_t window[4] = {0, 0, 4, 4};
  const double move[9] = {1, 0, 20, 0, 1, 20, 0, 0, 1};
  const double q4[8] = {0, 0, 4, 0, 4, 4, 0, 4};
  GSHSCENE_List * ml = s.open();
  ASSERT_EQ(gshscene_list_projective(ml, leaf, window, move, q4, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST, 0, 0.0),
      GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(ml, s.rect(0, 0, 8, 8), nullptr, GSHGEOM_FILL_NONZERO, &white, 0, 0.0), GSHSCENE_OK);
  const GSHSCENE_Resource * mask = s.alpha_mask(s.picture(ml));
  GSHSCENE_List * l = s.open();
  GSHSCENE_Group g = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, mask);
  ASSERT_EQ(gshscene_list_group_push(l, &g, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, 8, 8), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_group_pop(l), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  const Draw d = draw(l, 32, 32);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.px(3, 3), std::string("\xff\x00\x00\xff", 4));
  EXPECT_EQ(d.px(21, 21), std::string(4, '\0'));
}

TEST(RenderProjective, AWindowTheExtentCannotHoldIsTheSinksLimitAndNothingElseIsRefused) {
  Scene s;
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * pic = flat(s, 40, 8, red);
  const int32_t wide[4] = {0, 0, 40, 8};
  const double poly[8] = {0, 0, 40, 0, 40, 8, 0, 8};
  const double id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  GSHSCENE_List * l = item_list(s, pic, wide, id, poly, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST);
  const Draw d = draw(l, 32, 32);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), 1u);
  EXPECT_EQ(d.bytes, std::string(32 * 32 * 4, '\0'));
  Options strict;
  strict.flags = GSHSCENE_RENDER_STRICT;
  EXPECT_EQ(draw(l, 32, 32, strict).result, GSHSCENE_ERR_REFUSED);
  /* the same item on an extent that holds it draws */
  const Draw ok = draw(l, 40, 8);
  EXPECT_EQ(ok.count(GSHSCENE_ENTRY_REFUSED), 0u);
  EXPECT_EQ(ok.px(3, 3), std::string("\xff\x00\x00\xff", 4));
}

TEST(RenderProjective, TheCellsOfAnAreaPixelAreBoundedBeforeAnythingIsDrawn) {
  Scene s;
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * pic = flat(s, 16, 16, red);
  const int32_t w[4] = {0, 0, 16, 16};
  const double poly[8] = {0, 0, 16, 0, 16, 16, 0, 16};
  const double shrink[9] = {0.25, 0, 1, 0, 0.25, 1, 0, 0, 1}; /* each pixel is a 4 by 4 texels preimage: at least 16 cells */
  GSHSCENE_List * l = item_list(s, pic, w, shrink, poly, 4, GSHSCENE_IMAGE_FILTER_AREA, GSHSCENE_IMAGE_FILTER_AREA);
  GSHCPU_Limits lim;
  gshcpu_limits_default(&lim);
  Options o;
  o.limits = &lim;
  const Draw fine = draw(l, 16, 16, o);
  EXPECT_EQ(fine.count(GSHSCENE_ENTRY_REFUSED), 0u);
  EXPECT_NE(fine.px(2, 2), std::string(4, '\0'));
  lim.max_area_pixel_work = 8;
  const Draw per_pixel = draw(l, 16, 16, o);
  EXPECT_EQ(per_pixel.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), 1u);
  EXPECT_EQ(per_pixel.bytes, std::string(16 * 16 * 4, '\0')) << "refused whole, before any pixel";
  gshcpu_limits_default(&lim);
  lim.max_image_work = 64;
  const Draw total = draw(l, 16, 16, o);
  EXPECT_EQ(total.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), 1u);
  /* a point filter visits no cells, so neither limit touches it */
  GSHSCENE_List * point = item_list(s, pic, w, shrink, poly, 4, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_LINEAR);
  EXPECT_EQ(draw(point, 16, 16, o).count(GSHSCENE_ENTRY_REFUSED), 0u);
}

TEST(RenderProjective, AnItemWhoseMapIsSingularOrWhoseImageMissesTheExtentDrawsNothingAndIsNoRefusal) {
  Scene s;
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * pic = flat(s, 8, 8, red);
  const int32_t w[4] = {0, 0, 8, 8};
  const double poly[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  const double id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double away[9] = {1, 0, 100, 0, 1, 100, 0, 0, 1};
  EXPECT_EQ(draw(item_list(s, pic, w, away, poly, 4, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_LINEAR), 16, 16).count(GSHSCENE_ENTRY_REFUSED), 0u);
  EXPECT_EQ(draw(item_list(s, pic, w, away, poly, 4, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_LINEAR), 16, 16).bytes,
      std::string(16 * 16 * 4, '\0'));
  /* under an instance that flattens the plane to a line, P is singular */
  GSHSCENE_List * inner = item_list(s, pic, w, id, poly, 4, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_LINEAR);
  const GSHSCENE_Resource * inner_pic = s.picture(inner);
  GSHSCENE_List * top = s.open();
  const GSHGEOM_Map flat_map = scale(1, 0);
  ASSERT_EQ(gshscene_list_instance(top, inner_pic, &flat_map, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(top), GSHSCENE_OK);
  const Draw d = draw(top, 16, 16);
  EXPECT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.bytes, std::string(16 * 16 * 4, '\0'));
}


/** The closed polygon of @p n points on a circle: a path of many points, which the geometry of a fill takes room for. */
std::vector<double> ngon(size_t n, double cx, double cy, double r) {
  std::vector<double> xy;
  for (size_t i = 0; i < n; i++) {
    const double a = 6.283185307179586 * (double)i / (double)n;
    xy.push_back(cx + r * std::cos(a));
    xy.push_back(cy + r * std::sin(a));
  }
  return xy;
}

TEST(RenderProjective, EveryUnitOfTheItemsPictureIsMeasuredAndNotOnlyTheFirst) {
  Scene s;
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * small = s.rect(0, 0, 2, 2);
  const GSHSCENE_Resource * big = s.polygon(ngon(600, 8, 8, 7));
  const int32_t window[4] = {0, 0, 16, 16};
  const double id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double quad[8] = {0, 0, 16, 0, 16, 16, 0, 16};
  /* the memory a render needs is the most that any unit's geometry takes, so it cannot depend on the order the units are in */
  auto need_of = [&](const GSHSCENE_Resource * first, const GSHSCENE_Resource * second) {
    GSHSCENE_List * pl = s.open();
    EXPECT_EQ(gshscene_list_fill(pl, first, nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
    EXPECT_EQ(gshscene_list_fill(pl, second, nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
    const Draw d = draw(item_list(s, s.picture(pl), window, id, quad, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST), 16, 16);
    EXPECT_EQ(d.result, GSHSCENE_OK);
    return d.need;
  };
  const size_t small_only = need_of(small, small);
  const size_t big_first = need_of(big, small);
  const size_t big_last = need_of(small, big);
  EXPECT_GT(big_first, small_only) << "the unit of many points takes more room than the unit of four";
  EXPECT_EQ(big_last, big_first) << "a unit after the first is measured too";
  EXPECT_EQ(need_of(big, big), big_first);
}

TEST(RenderProjective, TheRangeOfTheImagesCoordinatesIsClosedAndTheNextSixtyFourthOfAPixelIsTheSinksLimit) {
  Scene s;
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * pic = flat(s, 8, 8, red);
  const int32_t window[4] = {0, 0, 8, 8};
  const double poly[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  const double limit = 16777216.0; /* 2^24 pixels: the sink's range in 26.6 points is 2^30 */
  const double step = 1.0 / 64.0;
  /* how many times the item is refused for the sink's limit, for the homography [kx 0 tx; 0 ky ty; 0 0 1] on a 8 by 8 texel polygon */
  auto refused = [&](double kx, double tx, double ky, double ty) {
    const double h[9] = {kx, 0, tx, 0, ky, ty, 0, 0, 1};
    const Draw d = draw(item_list(s, pic, window, h, poly, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST), 8, 8);
    EXPECT_EQ(d.result, GSHSCENE_OK) << "a refusal is an entry of the report and not an error";
    return d.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT);
  };
  EXPECT_EQ(refused(limit / 8, 0, 1, 0), 0u) << "x at exactly +2^24 pixels";
  EXPECT_EQ(refused((limit + step) / 8, 0, 1, 0), 1u);
  EXPECT_EQ(refused(1, -limit, 1, 0), 0u) << "x at exactly -2^24 pixels";
  EXPECT_EQ(refused(1, -limit - step, 1, 0), 1u);
  EXPECT_EQ(refused(1, 0, limit / 8, 0), 0u) << "y at exactly +2^24 pixels";
  EXPECT_EQ(refused(1, 0, (limit + step) / 8, 0), 1u);
  EXPECT_EQ(refused(1, 0, 1, -limit), 0u) << "y at exactly -2^24 pixels";
  EXPECT_EQ(refused(1, 0, 1, -limit - step), 1u);
}

TEST(RenderProjective, AnImageThatLeavesTheRangeOfADoubleIsTheSinksLimitNotAnError) {
  Scene s;
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * pic = flat(s, 8, 8, red);
  const int32_t window[4] = {0, 0, 8, 8};
  const double poly[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  /* every vertex has a positive divisor, a tiny one, and the quotient of the others is past the largest double */
  const double tiny[9] = {1e10, 0, 0, 0, 1e10, 0, 0, 0, 1e-300};
  const Draw d = draw(item_list(s, pic, window, tiny, poly, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST), 8, 8);
  EXPECT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), 1u);
  EXPECT_EQ(d.bytes, std::string(8 * 8 * 4, '\0'));
}

TEST(RenderProjective, TheTexelsNoUnitReachedAreTransparentWhateverTheMemoryHeld) {
  /* the picture fills the left half of its window only; the right half of the grid is what no unit drew.  The caller's memory holds 0x40 bytes, which read as doubles are 32.5 */
  Scene s;
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * pic = flat(s, 8, 8, red);
  const int32_t window[4] = {0, 0, 16, 8};
  const double poly[8] = {0, 0, 16, 0, 16, 8, 0, 8};
  const double h[9] = {1, 0, 2, 0, 1, 3, 0, 0, 1};
  GSHSCENE_List * l = item_list(s, pic, window, h, poly, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST);
  Options o;
  o.flags = GSHSCENE_RENDER_CALLER_MEMORY;
  o.workspace_fill = 0x40;
  const Draw d = draw(l, 24, 16, o);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.px(5, 6), std::string("\xff\x00\x00\xff", 4));
  EXPECT_EQ(d.px(9, 6), std::string("\xff\x00\x00\xff", 4));
  EXPECT_EQ(d.px(10, 6), std::string(4, '\0')) << "the texels the picture did not draw";
  EXPECT_EQ(d.px(15, 6), std::string(4, '\0'));
  EXPECT_EQ(d.px(17, 6), std::string(4, '\0'));
}

TEST(RenderProjective, AnItemInAPatternsTileIsTheSinksLimitForTheUseThatIsPaintedWithIt) {
  Scene s;
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * pic = flat(s, 4, 4, red);
  const int32_t window[4] = {0, 0, 4, 4};
  const double poly[8] = {0, 0, 4, 0, 4, 4, 0, 4};
  const double id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  GSHSCENE_List * tile = item_list(s, pic, window, id, poly, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST);
  const GSHSCENE_Resource * tile_pic = s.picture(tile);
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  pt.tile = tile_pic;
  pt.x = 0;
  pt.y = 0;
  pt.w = 4;
  pt.h = 4;
  pt.x_step = 4;
  pt.y_step = 4;
  pt.repeat_x = 1;
  pt.repeat_y = 1;
  const GSHSCENE_Resource * pattern = nullptr;
  ASSERT_EQ(gshscene_store_intern_pattern(s.store, &pt, &pattern), GSHSCENE_OK);
  s.held.push_back(pattern);
  GSHSCENE_Paint use{};
  use.kind = GSHSCENE_PAINT_PATTERN;
  use.resource = pattern;
  use.rgba[3] = 1.0;
  GSHSCENE_List * l = s.open();
  ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, 16, 16), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  const Draw d = draw(l, 16, 16);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), 1u);
  EXPECT_EQ(d.bytes, std::string(16 * 16 * 4, '\0'));
}


/* --- the work and the memory of the item ------------------------------------------------------------------------- */

struct Box {
  int64_t x0, y0, x1, y1;
};

/** The whole pixels the image of @p poly under @p h touches: each vertex is rounded to a 64th of a pixel, the box is rounded outward. */
Box image_box(const double * h, const double * poly, size_t n) {
  GSHCPU_Projective pj;
  EXPECT_EQ(gshcpu_render_projective_open(&pj, h), 1);
  double image[2 * GSHSCENE_PROJECTIVE_MAX_VERTICES];
  EXPECT_EQ(gshcpu_render_projective_image(&pj, poly, n, image), n);
  Box b{INT64_MAX, INT64_MAX, INT64_MIN, INT64_MIN};
  for (size_t i = 0; i < n; i++) {
    const int64_t x = std::llround(image[2 * i] * 64.0);
    const int64_t y = std::llround(image[2 * i + 1] * 64.0);
    b.x0 = std::min(b.x0, x >> 6);
    b.y0 = std::min(b.y0, y >> 6);
    b.x1 = std::max(b.x1, -((-x) >> 6));
    b.y1 = std::max(b.y1, -((-y) >> 6));
  }
  return b;
}

/** The unit circle's path, its centre at (@p cx, @p cy) and its radius @p r. */
const GSHSCENE_Resource * circle(Scene & s, double cx, double cy, double r) {
  GSHGEOM_Path * p = nullptr;
  EXPECT_EQ(gshgeom_path_create(nullptr, nullptr, 2, &p), GSHGEOM_OK);
  const double k = 0.5522847498307936 * r;
  gshgeom_path_move_to(p, GSHGEOM_Point{cx + r, cy, 0});
  gshgeom_path_cubic_to(p, GSHGEOM_Point{cx + r, cy + k, 0}, GSHGEOM_Point{cx + k, cy + r, 0}, GSHGEOM_Point{cx, cy + r, 0});
  gshgeom_path_cubic_to(p, GSHGEOM_Point{cx - k, cy + r, 0}, GSHGEOM_Point{cx - r, cy + k, 0}, GSHGEOM_Point{cx - r, cy, 0});
  gshgeom_path_cubic_to(p, GSHGEOM_Point{cx - r, cy - k, 0}, GSHGEOM_Point{cx - k, cy - r, 0}, GSHGEOM_Point{cx, cy - r, 0});
  gshgeom_path_cubic_to(p, GSHGEOM_Point{cx + k, cy - r, 0}, GSHGEOM_Point{cx + r, cy - k, 0}, GSHGEOM_Point{cx + r, cy, 0});
  gshgeom_path_close(p);
  return s.path(p);
}

TEST(RenderProjective, TheWorkBetweenTwoChecksIsThePointsTheCellsTheTexelsAndThePixelsOfTheItem) {
  /* The picture is one small fill, so that its own unit's work is far below the item's.  The item's work is what a fill of its image counts
   * (the cells and the pixels of its box) and the texels its pass visits. */
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const int32_t window[4] = {0, 0, 16, 12};
  const Box box = image_box(kPerspective, kQuad, 4);
  ASSERT_GE(box.x0, 0);
  ASSERT_LE(box.x1, 32);
  ASSERT_GE(box.y0, 0);
  ASSERT_LE(box.y1, 32);
  Options plain;
  plain.backdrop = false;
  const GSHSCENE_Image_Filter filters[] = {GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_AREA};
  for (GSHSCENE_Image_Filter f : filters) {
    const bool area = f == GSHSCENE_IMAGE_FILTER_AREA;
    Scene s;
    const GSHSCENE_Resource * pic = s.picture_of(s.rect(0, 0, 2, 2), red);
    GSHSCENE_List * l = item_list(s, pic, window, kPerspective, kQuad, 4, f, f);
    const Draw whole = draw(l, 32, 32, plain);
    const Draw fill = draw(image_fill(s, kPerspective, kQuad, 4, red), 32, 32, plain);
    ASSERT_EQ(whole.result, GSHSCENE_OK);
    ASSERT_EQ(fill.result, GSHSCENE_OK);
    /* the texels AREA visits: the cells of each pixel the image covers (a uniform picture: the pixels of the fill that are not transparent) */
    uint64_t visited = 0;
    if (area) {
      GSHCPU_Projective pj;
      ASSERT_EQ(gshcpu_render_projective_open(&pj, kPerspective), 1);
      double image[2 * GSHSCENE_PROJECTIVE_MAX_VERTICES];
      ASSERT_EQ(gshcpu_render_projective_image(&pj, kQuad, 4, image), 4u);
      std::vector<double> texels(4u * 16u * 12u, 0.0);
      GSHCPU_Texture t{texels.data(), 4u * 16u, 16, 12, 0.0, 0.0};
      for (uint32_t y = 0; y < 32; y++) {
        for (uint32_t x = 0; x < 32; x++) {
          uint64_t cells = 0;
          if (fill.at8(x, y, 3) != 0 &&
              gshcpu_render_projective_pixel(&pj, &t, f, f, x, y, image, 4, UINT64_MAX, &cells, nullptr) == 1) {
            visited += cells;
          }
        }
      }
      EXPECT_GT(visited, 100u);
    }
    /* what the item counts is what the fill of its image counts (the points, the cells and the pixels of the box), the pixels of the whole part
     * for `AREA` (the pass that bounds the cells), and the texels its pixels visit: the picture's unit does not clear what the item had counted */
    const uint64_t pixels = (uint64_t)(box.x1 - box.x0) * (uint64_t)(box.y1 - box.y0);
    EXPECT_EQ(whole.summary.work_max, fill.summary.work_max + visited + (area ? pixels : 0u));
    EXPECT_GT(whole.summary.work_max, 4u);
  }
}

TEST(RenderProjective, EveryAllocationOfAnItemIsGivenBackAndAFailingOneIsOutOfMemoryAndNotARefusal) {
  for (int variant = 0; variant < 2; variant++) {
    const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
    const int32_t window[4] = {0, 0, 16, 12};
    Scene s;
    /* (variant 1: the picture's fill is in a non-isolated group, whose entry on the nest's stack is an allocation of the sizing too) */
    GSHSCENE_List * pl = s.open();
    if (variant == 1) {
      GSHSCENE_Group g = s.group();
      g.isolation = GSHSCENE_ISOLATION_NON_ISOLATED;
      ASSERT_EQ(gshscene_list_group_push(pl, &g, 0, 0.0), GSHSCENE_OK);
    }
    ASSERT_EQ(gshscene_list_fill(pl, s.rect(0, 0, 16, 12), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
    if (variant == 1) {
      ASSERT_EQ(gshscene_list_group_pop(pl), GSHSCENE_OK);
    }
    const GSHSCENE_Resource * pic = s.picture(pl);
    GSHSCENE_List * l = item_list(s, pic, window, kPerspective, kQuad, 4, GSHSCENE_IMAGE_FILTER_CUBIC, GSHSCENE_IMAGE_FILTER_AREA);
    const Draw want = draw(l, 32, 32);
    ASSERT_EQ(want.result, GSHSCENE_OK);
    ASSERT_EQ(want.count(GSHSCENE_ENTRY_REFUSED), 0u);
    long total = 0;
    size_t oom = 0;
    for (long fail = -1; fail < 600; fail++) {
      tracker::Tracker t;
      GSHSCENE_Allocator alloc = tracker::allocator_for(&t);
      {
        SinkRef sink(nullptr, &alloc);
        ReportRef report(&alloc);
        RasterRef r(blank(GSHCPU_FORMAT_RGBA8_PREMULTIPLIED, 32, 32));
        GSHSCENE_Target target = target_of(r.raster);
        GSHSCENE_Render_Request req = request_of(l, &target, report.report);
        const long before = t.calls;
        t.fail_from = fail < 0 ? -1 : before + fail;
        /* the sizing allocates too (the measure takes the geometry from the sink's allocator): it is out of memory or it is the need */
        size_t need = 0;
        const GSHSCENE_Result sized = gshscene_sink_workspace_bytes(sink.sink, &req, &need);
        EXPECT_TRUE(sized == GSHSCENE_OK || sized == GSHSCENE_ERR_OOM) << "allocation " << fail << " failing: sizing gave " << (int)sized;
        if (sized == GSHSCENE_OK) {
          EXPECT_EQ(need, want.need) << "allocation " << fail;
        }
        const GSHSCENE_Result got = gshscene_sink_render(sink.sink, &req);
        EXPECT_TRUE(got == GSHSCENE_OK || got == GSHSCENE_ERR_OOM) << "allocation " << fail << " failing gave " << (int)got;
        if (got == GSHSCENE_OK) {
          EXPECT_EQ(r.bytes(), want.bytes) << "allocation " << fail;
          EXPECT_EQ(gshscene_report_count(report.report), 0u) << "an allocation that fails is no refusal (allocation " << fail << ")";
        }
        oom += (sized == GSHSCENE_ERR_OOM || got == GSHSCENE_ERR_OOM) ? 1u : 0u;
        if (fail < 0) {
          total = t.calls - before;
          ASSERT_GT(total, 0);
          ASSERT_LT(total, 590);
        } else if (!t.failed) {
          EXPECT_GE(fail, total) << "an allocation that was made did not fail";
        }
      }
      EXPECT_TRUE(t.live.empty()) << "allocation " << fail << " failing leaves " << t.live.size() << " blocks";
      if (fail >= 0 && fail >= total) {
        break;
      }
    }
    EXPECT_GT(oom, 4u) << "failing each allocation in turn reaches the sink's out of memory";

  }
}

/** The item of a picture of @p unit_list's resource, 24 by 24 on a 24 by 24 render. */
GSHSCENE_List * grid_item(Scene & s, const GSHSCENE_Resource * pic) {
  const int32_t window[4] = {0, 0, 24, 24};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double quad[8] = {0, 0, 24, 0, 24, 24, 0, 24};
  return item_list(s, pic, window, ident, quad, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST);
}

/** The render of @p l in the caller's memory, the exact amount, with a poisoned workspace; it must equal the render in the sink's own. */
size_t exact_memory_draws(GSHSCENE_List * l, const char * what) {
  const Draw ref = draw(l, 24, 24);
  EXPECT_EQ(ref.result, GSHSCENE_OK) << what;
  Options caller;
  caller.flags = GSHSCENE_RENDER_CALLER_MEMORY;
  caller.workspace_fill = 0xc5;
  const Draw out = draw(l, 24, 24, caller);
  EXPECT_EQ(out.result, GSHSCENE_OK) << what << ": the exact memory holds the picture's largest unit";
  EXPECT_EQ(out.bytes, ref.bytes) << what;
  EXPECT_EQ(out.need, ref.need) << what;
  EXPECT_NE(ref.px(12, 12), std::string(4, '\0')) << what << ": something is drawn";
  return ref.need;
}

TEST(RenderProjective, TheMemoryOfAnItemCoversTheLargestUnitOfEveryKindInItsPicture) {
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1), white = rh::solid(1, 1, 1, 1);
  size_t small_need = 0;
  {
    Scene s;
    small_need = exact_memory_draws(grid_item(s, s.picture_of(circle(s, 12, 12, 1.5), red)), "a small circle");
  }
  /* a unit's geometry in the instance of the picture: a circle of radius one, placed at the scale of eleven */
  {
    Scene s;
    GSHSCENE_List * host = s.open();
    GSHGEOM_Map at = scale(11, 11);
    at.t[0] = 12;
    at.t[1] = 12;
    ASSERT_EQ(gshscene_list_instance(host, s.picture_of(circle(s, 0, 0, 1), red), &at, 0, 0.0), GSHSCENE_OK);
    EXPECT_GT(exact_memory_draws(grid_item(s, s.picture(host)), "the instance in the picture"), small_need + 200u)
        << "the circle is measured at the scale the instance places it at";
  }
  /* the mask's picture of a masked group in the picture */
  {
    Scene s;
    GSHSCENE_List * host = s.open();
    GSHSCENE_Group g = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, s.alpha_mask(s.picture_of(circle(s, 12, 12, 11), white)));
    ASSERT_EQ(gshscene_list_group_push(host, &g, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_fill(host, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_group_pop(host), GSHSCENE_OK);
    EXPECT_GT(exact_memory_draws(grid_item(s, s.picture(host)), "the mask in the picture"), small_need + 200u);
  }
  /* the tile of a pattern that paints a fill of the picture */
  {
    Scene s;
    GSHSCENE_Pattern pt;
    gshscene_pattern_init(&pt);
    pt.tile = s.picture_of(circle(s, 16, 16, 15), red);
    pt.x = 0;
    pt.y = 0;
    pt.w = 32;
    pt.h = 32;
    pt.x_step = 32;
    pt.y_step = 32;
    pt.repeat_x = 1;
    pt.repeat_y = 1;
    const GSHSCENE_Resource * pattern = nullptr;
    ASSERT_EQ(gshscene_store_intern_pattern(s.store, &pt, &pattern), GSHSCENE_OK);
    s.held.push_back(pattern);
    GSHSCENE_Paint use{};
    use.kind = GSHSCENE_PAINT_PATTERN;
    use.resource = pattern;
    use.rgba[3] = 1.0;
    GSHSCENE_List * host = s.open();
    ASSERT_EQ(gshscene_list_fill(host, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
    EXPECT_GT(exact_memory_draws(grid_item(s, s.picture(host)), "the pattern in the picture"), small_need + 200u);
  }
  /* an item in the picture, whose own picture holds the geometry */
  {
    Scene s;
    GSHSCENE_List * host = grid_item(s, s.picture_of(circle(s, 12, 12, 11), red));
    EXPECT_GT(exact_memory_draws(grid_item(s, s.picture(host)), "the item in the picture"), small_need + 200u);
  }
  /* the largest unit is not the first: the need does not depend on the order of the units */
  for (int order = 0; order < 2; order++) {
    Scene s;
    GSHSCENE_List * host = s.open();
    const GSHSCENE_Resource * units[2] = {circle(s, 12, 12, 1.5), circle(s, 12, 12, 11)};
    for (int i = 0; i < 2; i++) {
      ASSERT_EQ(gshscene_list_fill(host, units[order ? 1 - i : i], nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
    }
    EXPECT_GT(exact_memory_draws(grid_item(s, s.picture(host)), "two units"), small_need + 200u) << "order " << order;
  }
}


/** A picture of the gradient fill of the whole grid, in four stops. */
const GSHSCENE_Paint gradient_paint(Scene & s) {
  GSHSCENE_Gradient_Stop stops[4] = {{0.0, rh::solid(1, 0, 0, 1)}, {0.3, rh::solid(0, 1, 0, 1)}, {0.6, rh::solid(0, 0, 1, 1)},
      {1.0, rh::solid(1, 1, 1, 1)}};
  GSHSCENE_Gradient grad{};
  grad.kind = GSHSCENE_GRADIENT_LINEAR;
  gshgeom_map_identity(2, &grad.map);
  grad.p1[0] = 24;
  grad.stop_count = 4;
  grad.stops = stops;
  const GSHSCENE_Resource * gradient = nullptr;
  EXPECT_EQ(gshscene_store_intern_gradient(s.store, &grad, &gradient), GSHSCENE_OK);
  s.held.push_back(gradient);
  GSHSCENE_Paint gp{};
  gp.kind = GSHSCENE_PAINT_GRADIENT;
  gp.resource = gradient;
  gp.rgba[3] = 1.0;
  return gp;
}

TEST(RenderProjective, TheLayoutCountsEveryGroupClipPatternGradientAndMaskThePictureOfAnItemHolds) {
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1), white = rh::solid(1, 1, 1, 1);
  const int kinds = 7;
  size_t base = 0;
  for (int kind = -1; kind < kinds; kind++) {
    Scene s;
    GSHSCENE_List * host = s.open();
    const char * what = "nothing";
    GSHSCENE_Group g = s.group(0.75);
    switch (kind) {
      case 0: /* groups open at once */
        what = "six nested groups";
        for (int i = 0; i < 6; i++) {
          ASSERT_EQ(gshscene_list_group_push(host, &g, 0, 0.0), GSHSCENE_OK);
        }
        ASSERT_EQ(gshscene_list_fill(host, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
        for (int i = 0; i < 6; i++) {
          ASSERT_EQ(gshscene_list_group_pop(host), GSHSCENE_OK);
        }
        break;
      case 1: /* clips open at once */
        what = "six nested clips";
        for (int i = 0; i < 6; i++) {
          ASSERT_EQ(gshscene_list_clip_push(host, s.rect(0.5 * i, 0.5 * i, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, 0, 0.0), GSHSCENE_OK);
        }
        ASSERT_EQ(gshscene_list_fill(host, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
        for (int i = 0; i < 6; i++) {
          ASSERT_EQ(gshscene_list_clip_pop(host), GSHSCENE_OK);
        }
        break;
      case 2: /* non-isolated groups */
        what = "non-isolated groups";
        g.isolation = GSHSCENE_ISOLATION_NON_ISOLATED;
        for (int i = 0; i < 3; i++) {
          ASSERT_EQ(gshscene_list_group_push(host, &g, 0, 0.0), GSHSCENE_OK);
        }
        ASSERT_EQ(gshscene_list_fill(host, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
        for (int i = 0; i < 3; i++) {
          ASSERT_EQ(gshscene_list_group_pop(host), GSHSCENE_OK);
        }
        break;
      case 3: /* a knockout group around groups */
        what = "knockout";
        g.knockout = 1;
        ASSERT_EQ(gshscene_list_group_push(host, &g, 0, 0.0), GSHSCENE_OK);
        g.knockout = 0;
        for (int i = 0; i < 3; i++) {
          ASSERT_EQ(gshscene_list_group_push(host, &g, 0, 0.0), GSHSCENE_OK);
        }
        ASSERT_EQ(gshscene_list_fill(host, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
        for (int i = 0; i < 4; i++) {
          ASSERT_EQ(gshscene_list_group_pop(host), GSHSCENE_OK);
        }
        break;
      case 4: { /* gradients and their stops */
        what = "gradient fills";
        const GSHSCENE_Paint gp = gradient_paint(s);
        for (int i = 0; i < 3; i++) {
          ASSERT_EQ(gshscene_list_fill(host, s.rect(0, 8.0 * i, 24, 8.0 * i + 8), nullptr, GSHGEOM_FILL_NONZERO, &gp, 0, 0.0), GSHSCENE_OK);
        }
        break;
      }
      case 5: { /* a masked group in the picture, its mask's picture one more walk */
        what = "a masked group";
        GSHSCENE_Group m = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, s.alpha_mask(s.picture_of(circle(s, 12, 12, 11), white)));
        ASSERT_EQ(gshscene_list_group_push(host, &m, 0, 0.0), GSHSCENE_OK);
        ASSERT_EQ(gshscene_list_fill(host, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
        ASSERT_EQ(gshscene_list_group_pop(host), GSHSCENE_OK);
        break;
      }
      case 6: { /* a pattern, and a pattern in its tile */
        what = "nested patterns";
        const GSHSCENE_Resource * tile = s.picture_of(s.rect(0, 0, 6, 6), red);
        for (int level = 0; level < 2; level++) {
          GSHSCENE_Pattern pt;
          gshscene_pattern_init(&pt);
          pt.tile = tile;
          pt.x = 0;
          pt.y = 0;
          pt.w = level ? 12 : 6;
          pt.h = level ? 12 : 6;
          pt.x_step = pt.w;
          pt.y_step = pt.h;
          pt.repeat_x = 1;
          pt.repeat_y = 1;
          const GSHSCENE_Resource * pattern = nullptr;
          ASSERT_EQ(gshscene_store_intern_pattern(s.store, &pt, &pattern), GSHSCENE_OK);
          s.held.push_back(pattern);
          GSHSCENE_Paint use{};
          use.kind = GSHSCENE_PAINT_PATTERN;
          use.resource = pattern;
          use.rgba[3] = 1.0;
          GSHSCENE_List * outer = s.open();
          ASSERT_EQ(gshscene_list_fill(outer, s.rect(0, 0, level ? 24 : 12, level ? 24 : 12), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0),
              GSHSCENE_OK);
          tile = s.picture(outer);
        }
        const GSHGEOM_Map here = translate(0, 0);
        ASSERT_EQ(gshscene_list_instance(host, tile, &here, 0, 0.0), GSHSCENE_OK);
        break;
      }
      default:
        ASSERT_EQ(gshscene_list_fill(host, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
        break;
    }
    GSHSCENE_List * l = grid_item(s, s.picture(host));
    const size_t need = exact_memory_draws(l, what);
    if (kind < 0) {
      base = need;
    } else {
      EXPECT_GT(need, base) << what << " takes more than a fill";
    }
  }
}

/** The number of crossings the cover counts of the image of @p poly over @p walk, as an item with nothing to draw counts them. */
uint64_t cells_of(const double * h, const double * poly, size_t n, const Box & walk) {
  GSHCPU_Projective pj;
  EXPECT_EQ(gshcpu_render_projective_open(&pj, h), 1);
  double image[2 * GSHSCENE_PROJECTIVE_MAX_VERTICES];
  EXPECT_EQ(gshcpu_render_projective_image(&pj, poly, n, image), n);
  GSHGEOM_Device_Point pts[GSHSCENE_PROJECTIVE_MAX_VERTICES];
  for (size_t i = 0; i < n; i++) {
    EXPECT_EQ(gshgeom_round_26_6(image[2 * i], &pts[i].x), GSHGEOM_OK);
    EXPECT_EQ(gshgeom_round_26_6(image[2 * i + 1], &pts[i].y), GSHGEOM_OK);
  }
  const GSHGEOM_Flat_Subpath sub = {0, n, 1};
  GSHGEOM_Flat_Path * path = nullptr;
  EXPECT_EQ(gshgeom_flat_path_from_points(pts, n, &sub, 1, nullptr, nullptr, &path), GSHGEOM_OK);
  const GSHGEOM_Flat_Path * paths[1] = {path};
  GSHCPU_Limits lim;
  gshcpu_limits_default(&lim);
  const GSHCPU_Rect none = {walk.x0, walk.y0, walk.x0, walk.y0};
  const GSHCPU_Rect w = {walk.x0, walk.y0, walk.x1, walk.y1};
  uint64_t cells = 0;
  std::vector<uint8_t> out(1u << 12);
  std::vector<int64_t> acc(1u << 16);
  EXPECT_EQ(gshcpu_render_cover_counted(paths, 1, GSHGEOM_FILL_NONZERO, none, w, out.data(), acc.data(), UINT64_C(1) << 30, &cells), GSHCPU_OK);
  gshgeom_flat_path_destroy(path);
  return cells;
}

TEST(RenderProjective, TheImagesBoxIsTheExtremesOfEveryVertexWhereverItIsAndNotTheOriginOrTheLastVertex) {
  /* The same item moved by whole pixels from the origin (its homography composes a translation) is the same work and the same picture: a box
   * that reached for the origin, or took its far edge from the last vertex, would count the pixels between.  The last vertex is neither the
   * greatest nor the least in either axis. */
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const int32_t window[4] = {0, 0, 24, 24};
  const double poly[10] = {20, 0, 20, 14, 10, 17, 0, 14, 2, 0};
  const double at0[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double at8[9] = {1, 0, 8, 0, 1, 8, 0, 0, 1};
  const GSHSCENE_Image_Filter filters[] = {GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_AREA};
  for (GSHSCENE_Image_Filter f : filters) {
    Scene s;
    const GSHSCENE_Resource * pic = flat(s, 24, 24, red);
    const Draw a = draw(item_list(s, pic, window, at0, poly, 5, f, f), 40, 40);
    const Draw b = draw(item_list(s, pic, window, at8, poly, 5, f, f), 40, 40);
    ASSERT_EQ(a.result, GSHSCENE_OK);
    ASSERT_EQ(b.result, GSHSCENE_OK);
    EXPECT_EQ(a.summary.work_max, b.summary.work_max) << "moved by whole pixels the item is the same work";
    EXPECT_GT(a.summary.work_max, 100u);
    size_t drawn = 0;
    for (uint32_t y = 0; y < 24; y++) {
      for (uint32_t x = 0; x < 24; x++) {
        EXPECT_EQ(b.px(x + 8, y + 8), a.px(x, y)) << x << "," << y;
        drawn += a.px(x, y) != std::string(4, '\0') ? 1u : 0u;
      }
    }
    EXPECT_GT(drawn, 100u);
  }
}

TEST(RenderProjective, AnItemThatDrawsNothingCountsItsPointsItsCellsAndForAreaTheWholePartsPixels) {
  /* The item is in the picture of a soft mask whose group is one pixel: the pop region meets the image on one axis only, or on neither.  It
   * draws no texels and the render goes on; what it counted is the points of the image, the cells of the polygon over the whole part, and for
   * `AREA` the pixels of the whole part (the group's own fill is of one pixel and counts less than the item). */
  const GSHSCENE_Paint white = rh::solid(1, 1, 1, 1), red = rh::solid(1, 0, 0, 1);
  const int32_t window[4] = {0, 0, 24, 24};
  const double poly[10] = {20, 0, 20, 14, 10, 17, 0, 14, 2, 0};
  struct Spot {
    double dx, dy;
  };
  const Spot spots[] = {{24, 0}, {0, 24}, {24, 24}, {30, 2}, {3, 30}};
  struct Combo {
    GSHSCENE_Image_Filter mag, mn;
    bool area;
  };
  const Combo combos[] = {{GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST, false},
      {GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_CUBIC, false}, {GSHSCENE_IMAGE_FILTER_AREA, GSHSCENE_IMAGE_FILTER_NEAREST, true},
      {GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_AREA, true}, {GSHSCENE_IMAGE_FILTER_AREA, GSHSCENE_IMAGE_FILTER_AREA, true}};
  for (const Spot & sp : spots) {
    const double move[9] = {1, 0, sp.dx, 0, 1, sp.dy, 0, 0, 1};
    const Box box = image_box(move, poly, 5);
    ASSERT_LE(box.x1, 64);
    ASSERT_LE(box.y1, 64);
    const uint64_t pixels = (uint64_t)(box.x1 - box.x0) * (uint64_t)(box.y1 - box.y0);
    const uint64_t cells = cells_of(move, poly, 5, box);
    for (const Combo & c : combos) {
      Scene s;
      const GSHSCENE_Resource * leaf = flat(s, 24, 24, white);
      GSHSCENE_List * ml = s.open();
      ASSERT_EQ(gshscene_list_projective(ml, leaf, window, move, poly, 5, c.mag, c.mn, 0, 0.0), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_fill(ml, s.rect(0, 0, 1, 1), nullptr, GSHGEOM_FILL_NONZERO, &white, 0, 0.0), GSHSCENE_OK);
      const GSHSCENE_Resource * mask = s.alpha_mask(s.picture(ml));
      GSHSCENE_List * l = s.open();
      GSHSCENE_Group g = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, mask);
      ASSERT_EQ(gshscene_list_group_push(l, &g, 0, 0.0), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, 1, 1), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_group_pop(l), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
      const Draw d = draw(l, 64, 64);
      ASSERT_EQ(d.result, GSHSCENE_OK) << sp.dx << "," << sp.dy;
      EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED), 0u);
      EXPECT_EQ(d.px(0, 0), std::string("\xff\x00\x00\xff", 4)) << "the group's pixel under the mask";
      /* (the item's own count, 5 + cells + for `AREA` the pixels, is below the pop's, which the maximum reads) */
      EXPECT_GE(d.summary.work_max, 5u + cells + (c.area ? pixels : 0u)) << sp.dx << "," << sp.dy << " " << (int)c.mag << "," << (int)c.mn;
    }
  }
}

TEST(RenderProjective, AnItemDoesTheSameWorkWhateverTheDamageAndDrawsNothingOutsideIt) {
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const int32_t window[4] = {0, 0, 24, 24};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double poly[10] = {20, 0, 20, 14, 10, 17, 0, 14, 2, 0};
  const GSHSCENE_Rect right_of_it = {30, 0, 40, 40};
  const GSHSCENE_Rect below_it = {0, 30, 40, 40};
  const GSHSCENE_Rect nowhere = {30, 30, 40, 40};
  const GSHSCENE_Rect * damages[3] = {&right_of_it, &below_it, &nowhere};
  const GSHSCENE_Image_Filter filters[] = {GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_AREA};
  for (GSHSCENE_Image_Filter f : filters) {
    Scene s;
    const GSHSCENE_Resource * pic = flat(s, 24, 24, red);
    GSHSCENE_List * l = item_list(s, pic, window, ident, poly, 5, f, f);
    const Draw all = draw(l, 40, 40);
    ASSERT_EQ(all.result, GSHSCENE_OK);
    EXPECT_NE(all.px(10, 5), std::string(4, '\0'));
    for (const GSHSCENE_Rect * dm : damages) {
      Options o;
      o.damage = dm;
      const Draw d = draw(l, 40, 40, o);
      ASSERT_EQ(d.result, GSHSCENE_OK);
      EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED), 0u);
      EXPECT_EQ(d.bytes, std::string(40 * 40 * 4, '\0')) << "nothing of the item is in the damage";
    }
  }
}

TEST(RenderProjective, TheLimitsOfAnAreaItemAreMetExactlyAndByEitherFilter) {
  /* The cells of each pixel the image covers, summed: a limit at the sum passes, one less is refused; the same for the greatest of a pixel.
   * The filter that applies at a pixel is the minify one where the image is smaller than its texels and the magnify one where it is larger:
   * each is bounded when it is `AREA`, and a point filter visits no cells. */
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const int32_t window[4] = {0, 0, 16, 16};
  const double poly[8] = {0, 0, 16, 0, 16, 16, 0, 16};
  const double shrink[9] = {0.25, 0, 1.5, 0, 0.25, 1.5, 0, 0, 1};
  const double grow[9] = {1.5, 0, 1, 0, 1.5, 1, 0, 0, 1};
  const double edge[9] = {1.5, 0, 26, 0, 1.5, 26, 0, 0, 1}; /* the image passes the render's right and bottom edges: the part inside is bounded */
  struct Case {
    const double * h;
    GSHSCENE_Image_Filter mag, mn;
    bool bounded;
  };
  const GSHSCENE_Image_Filter AREA = GSHSCENE_IMAGE_FILTER_AREA, NEAR = GSHSCENE_IMAGE_FILTER_NEAREST;
  const Case cases[] = {{shrink, AREA, AREA, true}, {shrink, NEAR, AREA, true}, {shrink, AREA, NEAR, false}, {shrink, NEAR, NEAR, false},
      {grow, AREA, AREA, true}, {grow, AREA, NEAR, true}, {grow, NEAR, AREA, false}, {grow, NEAR, NEAR, false}, {edge, AREA, AREA, true},
      {edge, AREA, NEAR, true}};
  for (const Case & c : cases) {
    const Box box = image_box(c.h, poly, 4);
    ASSERT_GE(box.x0, 0);
    ASSERT_LE(box.x1, c.h == edge ? 60 : 40);
    GSHCPU_Projective pj;
    ASSERT_EQ(gshcpu_render_projective_open(&pj, c.h), 1);
    double image[2 * GSHSCENE_PROJECTIVE_MAX_VERTICES];
    ASSERT_EQ(gshcpu_render_projective_image(&pj, poly, 4, image), 4u);
    GSHCPU_Texture t{nullptr, 0, 16, 16, 0.0, 0.0};
    uint64_t total = 0;
    uint64_t greatest = 0;
    for (int64_t y = box.y0; y < std::min<int64_t>(box.y1, 40); y++) {
      for (int64_t x = box.x0; x < std::min<int64_t>(box.x1, 40); x++) {
        uint64_t cells = 0;
        if (gshcpu_render_projective_pixel(&pj, &t, (uint32_t)c.mag, (uint32_t)c.mn, x, y, image, 4, UINT64_MAX, &cells, nullptr) >= 0) {
          total += cells;
          greatest = std::max(greatest, cells);
        }
      }
    }
    if (c.bounded) {
      ASSERT_GT(total, greatest);
      ASSERT_GT(greatest, 1u);
    } else {
      ASSERT_EQ(total, 0u) << "a point filter visits no cells";
    }
    Scene s;
    const GSHSCENE_Resource * pic = flat(s, 16, 16, red);
    GSHSCENE_List * l = item_list(s, pic, window, c.h, poly, 4, c.mag, c.mn);
    for (int which = 0; which < 2; which++) {
      for (int over = 0; over < 2; over++) {
        GSHCPU_Limits lim;
        gshcpu_limits_default(&lim);
        const uint64_t at = which == 0 ? total : greatest;
        (which == 0 ? lim.max_image_work : lim.max_area_pixel_work) = c.bounded ? at - (uint64_t)over : 0;
        Options o;
        o.limits = &lim;
        const Draw d = draw(l, 40, 40, o);
        const bool refused = c.bounded && over == 1;
        EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), refused ? 1u : 0u)
            << (c.h == grow) << (c.h == edge) << " " << (int)c.mag << "," << (int)c.mn << " which=" << which << " over=" << over;
        EXPECT_EQ(d.bytes == std::string(40 * 40 * 4, '\0'), refused);
      }
    }
  }
}

TEST(RenderProjective, AnItemWhoseCoverPassesTheDepositLimitIsTheSinksLimitAndNothingElse) {
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  Scene s;
  const GSHSCENE_Resource * pic = flat(s, 16, 12, red);
  const int32_t window[4] = {0, 0, 16, 12};
  GSHSCENE_List * l = item_list(s, pic, window, kPerspective, kQuad, 4, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_LINEAR);
  EXPECT_EQ(draw(l, 32, 32).count(GSHSCENE_ENTRY_REFUSED), 0u);
  GSHCPU_Limits lim;
  gshcpu_limits_default(&lim);
  lim.max_deposits = 1;
  Options o;
  o.limits = &lim;
  const Draw d = draw(l, 32, 32, o);
  EXPECT_EQ(d.result, GSHSCENE_OK);
  EXPECT_GE(d.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), 1u) << "refused, and the render goes on";
  EXPECT_EQ(d.bytes, std::string(32 * 32 * 4, '\0'));
}

TEST(RenderProjective, AFillAfterAnItemIsTheSameWhateverTheItemLeftInTheAccumulator) {
  /* The item's coverage is a dense sweep, which leaves the accumulator written; the sparse sweep of the fill after it takes the first bytes
   * to be zero only when the item says it did not leave them so. */
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Paint blue = rh::solid(0, 0, 1, 1);
  const int32_t window[4] = {0, 0, 24, 24};
  const double quad[8] = {0, 0, 24, 0, 24, 24, 0, 24};
  const double shear[9] = {1, 0.4, 2, 0.3, 1, 1, 0.002, 0.001, 1};
  Scene s;
  const GSHSCENE_Resource * pic = flat(s, 24, 24, red);
  GSHSCENE_List * l = s.open();
  /* (a fill first: the accumulator is zero over what it used, and the item then writes it) */
  ASSERT_EQ(gshscene_list_fill(l, circle(s, 14, 14, 12), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_projective(l, pic, window, shear, quad, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST, 0, 0.0),
      GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(l, circle(s, 12, 12, 9), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  GSHCPU_Limits lim;
  gshcpu_limits_default(&lim);
  lim.fill_coverage = GSHCPU_FILL_COVERAGE_FAST; /* the fills are the sparse sweep's, which keeps the accumulator it uses zero */
  Options quick;
  quick.limits = &lim;
  Options slow = quick;
  slow.tiers = GSHCPU_RENDER_TIERS_ALL & ~(unsigned)GSHCPU_RENDER_TIER_SPARSE;
  const Draw fast = draw(l, 40, 40, quick);
  const Draw ref = draw(l, 40, 40, slow);
  ASSERT_EQ(fast.result, GSHSCENE_OK);
  EXPECT_LE(max_diff(fast, ref), 2) << "a stale accumulator would be coverage of the item, not a rounding";
  EXPECT_NE(fast.px(12, 12), std::string(4, '\0'));
  /* and the fill alone, over the same pixels, is what the fast sweep draws of it over the item */
  GSHSCENE_List * alone = s.open();
  ASSERT_EQ(gshscene_list_fill(alone, circle(s, 12, 12, 9), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(alone), GSHSCENE_OK);
  const Draw only = draw(alone, 40, 40);
  EXPECT_EQ(only.px(12, 12), fast.px(12, 12));
}

TEST(RenderProjective, AnItemInAGeneralLayerIsCountedAsAGeneralFill) {
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  Scene s;
  const GSHSCENE_Resource * pic = s.picture_of(s.rect(0, 0, 2, 2), red);
  const int32_t window[4] = {0, 0, 24, 24};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double quad[8] = {0, 0, 24, 0, 24, 24, 0, 24};
  GSHSCENE_List * l = item_list(s, pic, window, ident, quad, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST);
  const Draw plain = draw(l, 24, 24);
  EXPECT_EQ(plain.counters.general_fills, 0u);
  Options general;
  general.tiers = GSHCPU_RENDER_TIERS_ALL | GSHCPU_RENDER_FORCE_GENERAL;
  const Draw forced = draw(l, 24, 24, general);
  EXPECT_EQ(forced.counters.general_fills, 2u) << "the picture's fill and the item's own";
  EXPECT_EQ(forced.bytes, plain.bytes);
}

TEST(RenderProjective, ItemsOneAfterAnotherInDeepInstancesEachSetTheirMapsAsideAndPutThemBack) {
  /* The maps a texel pass sets aside are given back, so the room the layout reserves for the passes is enough for any number in a row. */
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  Scene s;
  const GSHSCENE_Resource * pic = flat(s, 8, 8, red);
  const int32_t window[4] = {0, 0, 8, 8};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double quad[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  GSHSCENE_List * inner = s.open();
  for (int i = 0; i < 6; i++) {
    ASSERT_EQ(gshscene_list_projective(inner, pic, window, ident, quad, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST, 0, 0.0),
        GSHSCENE_OK);
  }
  const GSHSCENE_Resource * under = s.picture(inner);
  const GSHGEOM_Map shift = translate(2, 0);
  for (int depth = 0; depth < 4; depth++) {
    GSHSCENE_List * l = s.open();
    ASSERT_EQ(gshscene_list_instance(l, under, &shift, 0, 0.0), GSHSCENE_OK);
    under = s.picture(l);
  }
  GSHSCENE_List * top = s.open();
  const GSHGEOM_Map none = translate(0, 0);
  ASSERT_EQ(gshscene_list_instance(top, under, &none, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(top), GSHSCENE_OK);
  Options caller;
  caller.flags = GSHSCENE_RENDER_CALLER_MEMORY;
  caller.workspace_fill = 0x3c;
  const Draw d = draw(top, 24, 12, caller);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED), 0u);
  for (uint32_t y = 0; y < 12; y++) {
    for (uint32_t x = 0; x < 24; x++) {
      EXPECT_EQ(d.px(x, y), x >= 8 && x < 16 && y < 8 ? std::string("\xff\x00\x00\xff", 4) : std::string(4, '\0')) << x << "," << y;
    }
  }
  EXPECT_EQ(draw(top, 24, 12).bytes, d.bytes);
}

/** A pattern fill of the whole 16 by 16 target, its tile the 8 by 8 square under @p depth instances of the picture before it. */
GSHSCENE_List * deep_tile(Scene & s, size_t depth) {
  const GSHSCENE_Paint ink = rh::solid(1, 0, 0, 1);
  const GSHSCENE_Resource * pic = s.picture_of(s.rect(0, 0, 8, 8), ink);
  const GSHGEOM_Map none = translate(0, 0);
  for (size_t i = 0; i < depth; i++) {
    GSHSCENE_List * l = s.open();
    EXPECT_EQ(gshscene_list_instance(l, pic, &none, 0, 0.0), GSHSCENE_OK);
    pic = s.picture(l);
  }
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  pt.tile = pic;
  pt.w = pt.h = pt.x_step = pt.y_step = 8;
  gshgeom_map_identity(2, &pt.map);
  const GSHSCENE_Resource * r = nullptr;
  EXPECT_EQ(gshscene_store_intern_pattern(s.store, &pt, &r), GSHSCENE_OK);
  s.held.push_back(r);
  GSHSCENE_Paint use = rh::solid(0, 0, 0, 1.0);
  use.kind = GSHSCENE_PAINT_PATTERN;
  use.resource = r;
  GSHSCENE_List * l = s.open();
  EXPECT_EQ(gshscene_list_fill(l, s.rect(0, 0, 16, 16), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
  EXPECT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  return l;
}

TEST(RenderProjective, ATileOfSixtyThreePicturesIsDrawnByThePeriodTierAndOneOfSixtyFourIsTheSinksLimit) {
  /* The scan of a tile for a filter is bounded by 64 levels, which the render's own chain limit meets first: the tile that is scanned to its
   * end and holds none is drawn by the period tier, and one a level deeper is refused before anything is drawn. */
  GSHSCENE_Limits limits;
  gshscene_limits_default(&limits);
  limits.max_picture_depth = 80;
  for (size_t depth : {size_t{1}, size_t{63}, size_t{64}, size_t{65}}) {
    Scene s(&limits);
    GSHSCENE_List * l = deep_tile(s, depth);
    const Draw d = draw(l, 16, 16);
    ASSERT_EQ(d.result, GSHSCENE_OK) << depth;
    if (depth <= 63) {
      EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED), 0u) << depth;
      EXPECT_EQ(d.px(3, 3), std::string("\xff\x00\x00\xff", 4)) << depth;
      EXPECT_GE(d.counters.pattern_period, 1u) << depth << ": scanned to its end, no filter";
    } else {
      EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED), 1u) << depth;
      EXPECT_EQ(d.bytes, std::string(16 * 16 * 4, '\0')) << depth;
    }
  }
}

/** A pattern paint whose tile is the picture of a circle of radius 15 in a 32 by 32 cell. */
GSHSCENE_Paint big_tile_paint(Scene & s, const GSHSCENE_Paint & ink) {
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  pt.tile = s.picture_of(circle(s, 16, 16, 15), ink);
  pt.w = pt.h = pt.x_step = pt.y_step = 32;
  const GSHSCENE_Resource * pattern = nullptr;
  EXPECT_EQ(gshscene_store_intern_pattern(s.store, &pt, &pattern), GSHSCENE_OK);
  s.held.push_back(pattern);
  GSHSCENE_Paint use{};
  use.kind = GSHSCENE_PAINT_PATTERN;
  use.resource = pattern;
  use.rgba[3] = 1.0;
  return use;
}

TEST(RenderProjective, TheMemoryOfAnItemInASoftMasksPictureAndOfAStrokeThatPatternPaintsCoversTheirPictures) {
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1), white = rh::solid(1, 1, 1, 1);
  const int32_t window[4] = {0, 0, 24, 24};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double quad[8] = {0, 0, 24, 0, 24, 24, 0, 24};
  /* the item is in the picture of a soft mask, and its own picture holds a unit of many points (or of few) */
  size_t masked[2] = {0, 0};
  for (int big = 0; big < 2; big++) {
    Scene s;
    const GSHSCENE_Resource * texture = s.picture_of(circle(s, 12, 12, big ? 11.0 : 1.5), white);
    GSHSCENE_List * ml = item_list(s, texture, window, ident, quad, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST);
    GSHSCENE_List * l = s.open();
    GSHSCENE_Group g = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, s.alpha_mask(s.picture(ml)));
    ASSERT_EQ(gshscene_list_group_push(l, &g, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_group_pop(l), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    masked[big] = exact_memory_draws(l, "an item in a soft mask's picture");
  }
  EXPECT_GT(masked[1], masked[0] + 200u) << "the unit of the item's picture is measured where the item is in a mask's picture";
  /* ... and the mask is in the picture of another mask, as a group of it (the layout of the inner one is taken over by the outer) */
  size_t nested[2] = {0, 0};
  for (int big = 0; big < 2; big++) {
    Scene s;
    const GSHSCENE_Resource * texture = s.picture_of(circle(s, 12, 12, big ? 11.0 : 1.5), white);
    GSHSCENE_List * inner_mask = item_list(s, texture, window, ident, quad, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST);
    GSHSCENE_List * mid = s.open();
    GSHSCENE_Group g2 = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, s.alpha_mask(s.picture(inner_mask)));
    ASSERT_EQ(gshscene_list_group_push(mid, &g2, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_fill(mid, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &white, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_group_pop(mid), GSHSCENE_OK);
    GSHSCENE_List * l = s.open();
    GSHSCENE_Group g1 = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, s.alpha_mask(s.picture(mid)));
    ASSERT_EQ(gshscene_list_group_push(l, &g1, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, 24, 24), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_group_pop(l), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    nested[big] = exact_memory_draws(l, "an item in a mask's picture in a mask's picture");
  }
  EXPECT_GT(nested[1], nested[0] + 200u);
  /* a stroke painted with a pattern, and a fill painted with one, in the item's picture: the tile's unit is measured for each */
  size_t small_need = 0;
  {
    Scene s;
    small_need = exact_memory_draws(grid_item(s, s.picture_of(circle(s, 12, 12, 1.5), red)), "a small circle");
  }
  {
    Scene s;
    GSHSCENE_Stroke_Style st;
    gshscene_stroke_style_init(&st);
    st.width = 24.0;
    const GSHSCENE_Resource * style = nullptr;
    ASSERT_EQ(gshscene_store_intern_stroke_style(s.store, &st, &style), GSHSCENE_OK);
    s.held.push_back(style);
    const GSHSCENE_Paint use = big_tile_paint(s, red);
    GSHSCENE_List * host = s.open();
    ASSERT_EQ(gshscene_list_stroke(host, s.rect(4, 4, 20, 20), style, nullptr, &use, 0, 0.0), GSHSCENE_OK);
    EXPECT_GT(exact_memory_draws(grid_item(s, s.picture(host)), "the stroke painted with a pattern, in the picture"), small_need + 200u);
  }
}

TEST(RenderProjective, TheMemoryOfAListIsTheLargestItemAndNoItemTakesMoreForThoseBeforeIt) {
  /* Each item's geometry is measured from an empty arena: the need of a list is the largest of its items', whatever came before them. */
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  const int32_t window[4] = {0, 0, 16, 16};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double quad[8] = {0, 0, 16, 0, 16, 16, 0, 16};
  enum Kind { kItem, kBigFill, kPatternFill };
  auto need_of = [&](std::initializer_list<Kind> kinds) {
    Scene s;
    const GSHSCENE_Resource * pic = flat(s, 16, 16, red);
    const GSHSCENE_Paint use = big_tile_paint(s, red);
    GSHSCENE_List * l = s.open();
    for (Kind k : kinds) {
      if (k == kItem) {
        EXPECT_EQ(gshscene_list_projective(l, pic, window, ident, quad, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST, 0, 0.0),
            GSHSCENE_OK);
      } else if (k == kBigFill) {
        EXPECT_EQ(gshscene_list_fill(l, s.polygon(ngon(600, 8, 8, 7)), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
      } else {
        EXPECT_EQ(gshscene_list_fill(l, s.rect(0, 0, 16, 16), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
      }
    }
    EXPECT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    const Draw d = draw(l, 16, 16);
    EXPECT_EQ(d.result, GSHSCENE_OK);
    return d.need;
  };
  const size_t one = need_of({kItem});
  EXPECT_EQ(need_of({kItem, kItem, kItem, kItem, kItem}), one) << "an item after an item takes nothing more";
  const size_t both = need_of({kBigFill, kItem});
  EXPECT_GT(both, one);
  EXPECT_EQ(need_of({kItem, kBigFill}), both) << "the order of the items is not what decides it";
  EXPECT_EQ(need_of({kBigFill, kItem, kBigFill, kItem}), both);
  const size_t pat = need_of({kBigFill, kPatternFill});
  EXPECT_EQ(need_of({kPatternFill, kBigFill}), pat);
  EXPECT_EQ(need_of({kBigFill, kPatternFill, kBigFill, kPatternFill}), pat) << "the tile of a pattern is measured from the same base each time";
  EXPECT_EQ(need_of({kItem, kBigFill, kPatternFill}), need_of({kBigFill, kItem, kPatternFill}));
}

TEST(RenderProjective, AnItemWhoseMapIsSingularCountsNoWorkAndMakesNoTexels) {
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1);
  Scene s;
  const GSHSCENE_Resource * pic = flat(s, 8, 8, red);
  const int32_t w[4] = {0, 0, 8, 8};
  const double poly[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  const double id[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  GSHSCENE_List * inner = item_list(s, pic, w, id, poly, 4, GSHSCENE_IMAGE_FILTER_AREA, GSHSCENE_IMAGE_FILTER_AREA);
  const GSHSCENE_Resource * inner_pic = s.picture(inner);
  GSHSCENE_List * top = s.open();
  const GSHGEOM_Map flat_map = scale(1, 0); /* under an instance that flattens the plane to a line, P is singular */
  ASSERT_EQ(gshscene_list_instance(top, inner_pic, &flat_map, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(top), GSHSCENE_OK);
  const Draw d = draw(top, 16, 16);
  ASSERT_EQ(d.result, GSHSCENE_OK);
  EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED), 0u);
  EXPECT_EQ(d.bytes, std::string(16 * 16 * 4, '\0'));
  EXPECT_EQ(d.summary.work_max, 0u) << "P is not invertible: nothing is counted, nothing is drawn";
}


TEST(RenderProjective, AnItemDrawsNothingBeyondTheBoxOfItsImageWhateverTheCoverageBufferHeld) {
  /* The window is larger than the polygon, so that a pixel just outside the polygon's box still has its preimage in the picture: only the coverage
   * (zero there) keeps it from being drawn.  A fill of the whole target before the item leaves the coverage buffer at 255 past the item's rows, and
   * the item's rows are not each as wide as the box (the column past it reads the next row's first entry).  The reference is the fill of the image. */
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1), blue = rh::solid(0, 0, 1, 1);
  const int32_t window[4] = {0, 0, 24, 24};
  const double poly[10] = {20, 0, 20, 14, 10, 17, 0, 14, 2, 0};
  const double move[9] = {1, 0, 6, 0, 1, 6, 0, 0, 1};
  const Box box = image_box(move, poly, 5);
  ASSERT_GE(box.x0, 1);
  ASSERT_LE(box.x1, 39);
  ASSERT_GE(box.y0, 1);
  ASSERT_LE(box.y1, 39);
  const GSHSCENE_Image_Filter filters[] = {GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_AREA};
  for (GSHSCENE_Image_Filter f : filters) {
    Scene s;
    const GSHSCENE_Resource * pic = flat(s, 24, 24, red);
    GSHSCENE_List * l = s.open();
    ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, 40, 40), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_projective(l, pic, window, move, poly, 5, f, f, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    GSHSCENE_List * r = s.open();
    ASSERT_EQ(gshscene_list_fill(r, s.rect(0, 0, 40, 40), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
    std::vector<double> xy;
    for (size_t i = 0; i < 5; i++) {
      xy.push_back(poly[2 * i] + 6.0);
      xy.push_back(poly[2 * i + 1] + 6.0);
    }
    ASSERT_EQ(gshscene_list_fill(r, s.polygon(xy), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(r), GSHSCENE_OK);
    const Draw got = draw(l, 40, 40);
    const Draw want = draw(r, 40, 40);
    ASSERT_EQ(got.result, GSHSCENE_OK);
    EXPECT_EQ(got.count(GSHSCENE_ENTRY_REFUSED), 0u);
    EXPECT_LE(max_diff(got, want), 2) << "filter " << (int)f;
    for (uint32_t y = 0; y < 40; y++) {
      for (uint32_t x = 0; x < 40; x++) {
        if ((int64_t)x < box.x0 || (int64_t)x >= box.x1 || (int64_t)y < box.y0 || (int64_t)y >= box.y1) {
          EXPECT_EQ(got.px(x, y), want.px(x, y)) << "outside the box of the image: " << x << "," << y << " filter " << (int)f;
        }
      }
    }
  }
}

TEST(RenderProjective, AnItemThatDrawsNothingMeetsTheDepositLimitOverTheWholePartAndNothingMore) {
  /* The item is in the picture of a soft mask whose group is one pixel, so that it meets the pop's region on one axis only, or on neither, and
   * draws no texel; the cells of its polygon over the part the whole render would draw are met against max_deposits as a drawing item's are: a
   * limit at their number passes (the walk is not counted twice), and one less is the sink's limit. */
  const GSHSCENE_Paint white = rh::solid(1, 1, 1, 1), red = rh::solid(1, 0, 0, 1);
  const int32_t window[4] = {0, 0, 24, 24};
  const double poly[10] = {20, 0, 20, 14, 10, 17, 0, 14, 2, 0};
  const double spots[][2] = {{24, 0}, {0, 24}, {24, 24}, {30, 2}, {3, 30}};
  for (const auto & sp : spots) {
    const double move[9] = {1, 0, sp[0], 0, 1, sp[1], 0, 0, 1};
    const Box box = image_box(move, poly, 5);
    const Box whole{std::max<int64_t>(box.x0, 0), std::max<int64_t>(box.y0, 0), std::min<int64_t>(box.x1, 64), std::min<int64_t>(box.y1, 64)};
    const uint64_t cells = cells_of(move, poly, 5, whole);
    ASSERT_GT(cells, 8u);
    for (int over = 0; over < 2; over++) {
      Scene s;
      const GSHSCENE_Resource * leaf = flat(s, 24, 24, white);
      GSHSCENE_List * ml = s.open();
      ASSERT_EQ(gshscene_list_projective(ml, leaf, window, move, poly, 5, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST, 0, 0.0),
          GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_fill(ml, s.rect(0, 0, 1, 1), nullptr, GSHGEOM_FILL_NONZERO, &white, 0, 0.0), GSHSCENE_OK);
      const GSHSCENE_Resource * mask = s.alpha_mask(s.picture(ml));
      GSHSCENE_List * l = s.open();
      GSHSCENE_Group g = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, mask);
      ASSERT_EQ(gshscene_list_group_push(l, &g, 0, 0.0), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, 1, 1), nullptr, GSHGEOM_FILL_NONZERO, &red, 0, 0.0), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_group_pop(l), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
      GSHCPU_Limits lim;
      gshcpu_limits_default(&lim);
      lim.max_deposits = cells - (uint64_t)over;
      Options o;
      o.limits = &lim;
      const Draw d = draw(l, 64, 64, o);
      ASSERT_EQ(d.result, GSHSCENE_OK) << sp[0] << "," << sp[1];
      EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), (size_t)over) << sp[0] << "," << sp[1] << " over " << over;
    }
  }
}

TEST(RenderProjective, AnItemRefusedForItsCoverLeavesTheNextItemWhereItWouldHaveBeen) {
  /* The cover of the item passes max_deposits after its texels are drawn: the item is refused whole, its layer is given back, and the fill after it
   * is drawn into the target's layer, as it is when the item is not there. */
  const GSHSCENE_Paint red = rh::solid(1, 0, 0, 1), blue = rh::solid(0, 0, 1, 1);
  const int32_t window[4] = {0, 0, 16, 12};
  Scene s;
  const GSHSCENE_Resource * pic = flat(s, 16, 12, red);
  const Box box = image_box(kPerspective, kQuad, 4);
  const uint64_t item_cells = cells_of(kPerspective, kQuad, 4, box);
  const double tiny[8] = {30, 30, 34, 30, 34, 34, 30, 34};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const Box tiny_box = image_box(ident, tiny, 4);
  const uint64_t fill_cells = cells_of(ident, tiny, 4, tiny_box);
  ASSERT_GT(item_cells, fill_cells + 8u);
  GSHCPU_Limits lim;
  gshcpu_limits_default(&lim);
  lim.max_deposits = item_cells / 2u; /* the fill passes it, the item does not */
  ASSERT_LT(fill_cells + 4u, lim.max_deposits);
  Options o;
  o.limits = &lim;
  GSHSCENE_List * l = s.open();
  ASSERT_EQ(gshscene_list_projective(l, pic, window, kPerspective, kQuad, 4, GSHSCENE_IMAGE_FILTER_LINEAR, GSHSCENE_IMAGE_FILTER_LINEAR, 0, 0.0),
      GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(l, s.rect(30, 30, 34, 34), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  GSHSCENE_List * alone = s.open();
  ASSERT_EQ(gshscene_list_fill(alone, s.rect(30, 30, 34, 34), nullptr, GSHGEOM_FILL_NONZERO, &blue, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(alone), GSHSCENE_OK);
  const Draw got = draw(l, 40, 40, o);
  const Draw want = draw(alone, 40, 40, o);
  ASSERT_EQ(got.result, GSHSCENE_OK);
  ASSERT_EQ(want.result, GSHSCENE_OK);
  EXPECT_EQ(got.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), 1u) << "only the item is refused";
  EXPECT_EQ(want.count(GSHSCENE_ENTRY_REFUSED), 0u);
  EXPECT_EQ(got.px(31, 31), std::string("\x00\x00\xff\xff", 4)) << "the fill after the refused item is drawn";
  EXPECT_EQ(got.bytes, want.bytes);
}

TEST(RenderProjective, APictureThatIsATileAndAMasksPictureIsMeasuredForTheMaskAsForAnyItemInIt) {
  /* One picture holds a projective item and is both a pattern's tile and a soft mask's picture.  Where it is a tile the item is refused (a tile's
   * copies are cut to a cell, which the grid is not); where it is a mask's picture the item draws its texels, and the layout has room for the maps
   * its pass sets aside.  The pattern is met first, so that what the layout learned of the picture there is what it knows of it for the mask. */
  const GSHSCENE_Paint white = rh::solid(1, 1, 1, 1), green = rh::solid(0, 1, 0, 1);
  const int32_t window[4] = {0, 0, 8, 8};
  const double ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  const double quad[8] = {0, 0, 8, 0, 8, 8, 0, 8};
  Scene s;
  const GSHSCENE_Resource * leaf = flat(s, 8, 8, white);
  GSHSCENE_List * pl = s.open();
  ASSERT_EQ(gshscene_list_projective(pl, leaf, window, ident, quad, 4, GSHSCENE_IMAGE_FILTER_NEAREST, GSHSCENE_IMAGE_FILTER_NEAREST, 0, 0.0),
      GSHSCENE_OK);
  const GSHSCENE_Resource * both = s.picture(pl);
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  pt.tile = both;
  pt.w = pt.h = pt.x_step = pt.y_step = 8;
  const GSHSCENE_Resource * pattern = nullptr;
  ASSERT_EQ(gshscene_store_intern_pattern(s.store, &pt, &pattern), GSHSCENE_OK);
  s.held.push_back(pattern);
  GSHSCENE_Paint use = rh::solid(0, 0, 0, 1);
  use.kind = GSHSCENE_PAINT_PATTERN;
  use.resource = pattern;
  GSHSCENE_List * l = s.open();
  ASSERT_EQ(gshscene_list_fill(l, s.rect(0, 0, 8, 8), nullptr, GSHGEOM_FILL_NONZERO, &use, 0, 0.0), GSHSCENE_OK);
  GSHSCENE_Group g = s.group(1.0, GSHSCENE_COMPOSITE_SRC_OVER, s.alpha_mask(both));
  ASSERT_EQ(gshscene_list_group_push(l, &g, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(l, s.rect(2, 2, 6, 6), nullptr, GSHGEOM_FILL_NONZERO, &green, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_group_pop(l), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  const Draw d = draw(l, 32, 32);
  ASSERT_EQ(d.result, GSHSCENE_OK) << "the layout holds the nest of the mask's picture, whichever use of it came first";
  EXPECT_EQ(d.count(GSHSCENE_ENTRY_REFUSED, GSHSCENE_REASON_RESOURCE_LIMIT), 1u) << "the item in the tile";
  EXPECT_EQ(d.px(3, 3), std::string("\x00\xff\x00\xff", 4)) << "the mask's picture is the item's image: white over the group's pixels";
  EXPECT_EQ(d.px(1, 1), std::string(4, '\0')) << "the tile's use is refused: nothing is drawn";
  EXPECT_EQ(d.px(10, 10), std::string(4, '\0'));
}

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

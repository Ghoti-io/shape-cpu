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

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

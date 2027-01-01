/**
 * @file
 *
 * Shared helpers for the sink's tests (story 13b): rendering a list on a raster
 * with a request of the test's choosing, reading the committed goldens, and
 * comparing pixels.
 *
 * Copyright 2026 by Corey Pennycuff
 */

/**
 * Meshes (shape-scene's ME1 to ME7; documentation/design.md): no pixel left between elements, the color at a pixel
 * center, which element a pixel takes, what is refused and before what, and that damage and caller memory change nothing.
 */

#include <gtest/gtest.h>

#include "../render_helpers.h"
#include "../../src/render/int64_double.h"

#include <ghoti.io/shape-cpu/shape-cpu.h>
#include <ghoti.io/shape-geometry/shape-geometry.h>
#include <ghoti.io/shape-scene/shape-scene.h>

#include <ghoti.io/shape-geometry/orient.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

using namespace rh;

namespace {

GSHSCENE_Paint color(double r, double g, double b, double a = 1.0) {
  return solid(r, g, b, a);
}

struct Mesh {
  GSHSCENE_Mesh m{};
  std::vector<double> points, params;
  std::vector<GSHSCENE_Paint> colors;
  std::vector<GSHSCENE_Gradient_Stop> stops;
  explicit Mesh(uint32_t kind) {
    m.kind = kind;
    gshgeom_map_identity(2, &m.map);
  }
  Mesh & add(const std::vector<double> & xy, const std::vector<GSHSCENE_Paint> & c) {
    points.insert(points.end(), xy.begin(), xy.end());
    colors.insert(colors.end(), c.begin(), c.end());
    m.element_count++;
    return *this;
  }
  GSHSCENE_Mesh * get() {
    m.points = points.data();
    m.stop_count = stops.size();
    m.stops = stops.empty() ? nullptr : stops.data();
    m.colors = stops.empty() ? colors.data() : nullptr;
    m.params = stops.empty() ? nullptr : params.data();
    return &m;
  }
};

/** A Coons patch with straight sides from its corners, in the order of points 1, 4, 7, 10. */
std::vector<double> straight(double x1, double y1, double x4, double y4, double x7, double y7, double x10, double y10) {
  const double c[4][2] = {{x1, y1}, {x4, y4}, {x7, y7}, {x10, y10}};
  std::vector<double> out;
  for (int side = 0; side < 4; side++) {
    for (int i = 0; i < 3; i++) {
      for (int k = 0; k < 2; k++) {
        out.push_back(c[side][k] + (c[(side + 1) % 4][k] - c[side][k]) * i / 3.0);
      }
    }
  }
  return out;
}

struct Drawn {
  std::string bytes;
  uint32_t width = 0;
  size_t refused = 0, resource_limits = 0;
  GSHSCENE_Result result = GSHSCENE_ERR_INTERNAL;
  const float * at(uint32_t x, uint32_t y) const {
    return reinterpret_cast<const float *>(bytes.data()) + 4u * ((size_t)y * width + x);
  }
};

struct Canvas {
  Store s;
  GSHSCENE_List * list = nullptr;
  uint32_t width, height;
  Canvas(Mesh & mesh, uint32_t w = 64, uint32_t h = 64, double alpha = 1.0) : width(w), height(h) {
    const GSHSCENE_Resource * r = nullptr;
    EXPECT_EQ(gshscene_store_intern_mesh(s.store, mesh.get(), &r), GSHSCENE_OK);
    s.held.push_back(r);
    list = s.open();
    GSHSCENE_Paint p{};
    p.kind = GSHSCENE_PAINT_MESH;
    p.resource = r;
    p.rgba[3] = alpha;
    EXPECT_EQ(gshscene_list_fill(list, s.rect(0, 0, w, h), nullptr, GSHGEOM_FILL_NONZERO, &p, 0, 0.0), GSHSCENE_OK);
    EXPECT_EQ(gshscene_list_close(list), GSHSCENE_OK);
  }
  Drawn draw(const GSHCPU_Limits * limits = nullptr, const GSHCPU_Rect * damage = nullptr, uint32_t flags = 0,
      const GSHSCENE_Allocator * alloc = nullptr) {
    Drawn out;
    out.width = width;
    RasterRef raster(rf_raster(GSHCPU_FORMAT_RGBAF32_PREMULTIPLIED, width, height));
    std::memset(gimg_raster_pixels(raster.raster), 0, gimg_raster_stride_bytes(raster.raster) * height);
    ReportRef report;
    GSHSCENE_Sink * sink = nullptr;
    if (gshcpu_sink_create(alloc, nullptr, limits, &sink) != GSHCPU_OK) {
      out.result = GSHSCENE_ERR_OOM;
      return out;
    }
    GSHSCENE_Target t = target_of(raster.raster);
    t.damage = damage;
    GSHSCENE_Render_Request req = request_of(list, &t, report.report);
    req.flags = flags;
    std::vector<unsigned char> workspace;
    if (flags & GSHSCENE_RENDER_CALLER_MEMORY) {
      size_t need = 0;
      EXPECT_EQ(gshscene_sink_workspace_bytes(sink, &req, &need), GSHSCENE_OK);
      workspace.resize(need);
      req.workspace = workspace.data();
      req.workspace_bytes = need;
    }
    out.result = gshscene_sink_render(sink, &req);
    out.bytes = raster.bytes();
    for (const GSHSCENE_Report_Entry & e : report.entries()) {
      out.refused += e.entry_class == GSHSCENE_ENTRY_REFUSED;
      out.resource_limits += e.entry_class == GSHSCENE_ENTRY_REFUSED && e.reason == GSHSCENE_REASON_RESOURCE_LIMIT;
    }
    EXPECT_EQ(gshscene_sink_destroy(sink), GSHSCENE_OK);
    return out;
  }
};

size_t unpainted(const Drawn & d, uint32_t h) {
  size_t n = 0;
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < d.width; x++) {
      n += d.at(x, y)[3] != 1.0f;
    }
  }
  return n;
}

const std::vector<GSHSCENE_Paint> RGB = {color(1, 0, 0), color(0, 1, 0), color(0, 0, 1)};
const std::vector<GSHSCENE_Paint> FOUR = {color(1, 0, 0), color(0, 1, 0), color(0, 0, 1), color(1, 1, 1)};

/* A jittered lattice of triangles over [0, 64]^2, its outer vertices on the edges. */
Mesh lattice(int n, unsigned seed) {
  std::vector<double> v;
  srand(seed);
  for (int j = 0; j <= n; j++) {
    for (int i = 0; i <= n; i++) {
      const double step = 64.0 / n;
      v.push_back(i * step + (i > 0 && i < n ? (rand() % 1000 - 500) / 1300.0 * step : 0.0));
      v.push_back(j * step + (j > 0 && j < n ? (rand() % 1000 - 500) / 1300.0 * step : 0.0));
    }
  }
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  auto p = [&](int i, int j) { return &v[2u * (size_t)(j * (n + 1) + i)]; };
  auto tri = [&](const double * a, const double * b, const double * c) {
    m.add({a[0], a[1], b[0], b[1], c[0], c[1]}, RGB);
  };
  for (int j = 0; j < n; j++) {
    for (int i = 0; i < n; i++) {
      tri(p(i, j), p(i + 1, j), p(i, j + 1));
      tri(p(i, j + 1), p(i + 1, j), p(i + 1, j + 1));
    }
  }
  return m;
}

}  // namespace

TEST(RenderMesh, NoPixelIsLeftBetweenTriangles) {
  for (int n : {1, 2, 7, 16, 63}) {
    Mesh m = lattice(n, (unsigned)n);
    Canvas c(m);
    Drawn d = c.draw();
    EXPECT_EQ(unpainted(d, 64), 0u) << n;
  }
  /* shared edges through pixel centers: the diagonal of a square */
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 64, 0, 64, 64}, RGB).add({0, 0, 64, 64, 0, 64}, RGB);
  Canvas c(m);
  EXPECT_EQ(unpainted(c.draw(), 64), 0u);
}

TEST(RenderMesh, NoPixelIsLeftBetweenPatches) {
  /* Three patches across the canvas; the shared sides curve, and the neighbors differ widely in size and so in level. */
  std::vector<double> a = straight(0, 0, 0, 64, 20, 64, 20, 0);
  std::vector<double> b = straight(20, 0, 20, 64, 44, 64, 44, 0);
  std::vector<double> cc = straight(44, 0, 44, 64, 900, 64, 900, 0);
  const double left[8] = {20, 0, 38, 18, 2, 45, 20, 64};  /* from (20, 0) up */
  const double right[8] = {44, 0, 20, 30, 62, 33, 44, 64};
  for (int i = 0; i < 4; i++) {
    a[2 * (6 + i)] = left[2 * (3 - i)];
    a[2 * (6 + i) + 1] = left[2 * (3 - i) + 1];
    b[2 * (6 + i)] = right[2 * (3 - i)];
    b[2 * (6 + i) + 1] = right[2 * (3 - i) + 1];
    b[2 * i] = left[2 * i];
    b[2 * i + 1] = left[2 * i + 1];
    cc[2 * i] = right[2 * i];
    cc[2 * i + 1] = right[2 * i + 1];
  }
  Mesh m(GSHSCENE_MESH_COONS);
  m.add(a, FOUR).add(b, FOUR).add(cc, FOUR);
  Canvas c(m);
  Drawn d = c.draw();
  EXPECT_EQ(d.refused, 0u);
  EXPECT_EQ(unpainted(d, 64), 0u);
}

TEST(RenderMesh, ATriangleIsBarycentricAndNothingIsOutsideIt) {
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 32, 0, 0, 32}, RGB);
  Canvas c(m);
  Drawn d = c.draw();
  for (uint32_t y = 0; y < 64; y++) {
    for (uint32_t x = 0; x < 64; x++) {
      const double u = (x + 0.5) / 32.0, v = (y + 0.5) / 32.0;
      const float * px = d.at(x, y);
      if (u + v > 1.0) {
        ASSERT_EQ(px[3], 0.0f) << x << " " << y;
        continue;
      }
      ASSERT_NEAR(px[0], 1.0 - u - v, 1e-6) << x << " " << y;
      ASSERT_NEAR(px[1], u, 1e-6);
      ASSERT_NEAR(px[2], v, 1e-6);
      ASSERT_EQ(px[3], 1.0f);
    }
  }
}

TEST(RenderMesh, APatchIsBilinearInItsParameters) {
  /* The corners c1 (0,0), c2 (0,64), c3 (64,64), c4 (64,0): u runs down, v across (Table 85's point order). */
  Mesh m(GSHSCENE_MESH_COONS);
  m.add(straight(0, 0, 0, 64, 64, 64, 64, 0), FOUR);
  Canvas c(m);
  Drawn d = c.draw();
  for (uint32_t y = 0; y < 64; y += 7) {
    for (uint32_t x = 0; x < 64; x += 5) {
      const double v = (y + 0.5) / 64.0, u = (x + 0.5) / 64.0; /* points 1 to 4 are u = 0, along v */
      const double w1 = (1 - u) * (1 - v), w2 = (1 - u) * v, w3 = u * v, w4 = u * (1 - v);
      const float * px = d.at(x, y);
      ASSERT_NEAR(px[0], w1 + w4, 1e-6) << x << " " << y;
      ASSERT_NEAR(px[1], w2 + w4, 1e-6);
      ASSERT_NEAR(px[2], w3 + w4, 1e-6);
    }
  }
}

TEST(RenderMesh, AColorLineIsAskedAtTheInterpolatedParameter) {
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 64, 0, 0, 64}, {}).add({64, 0, 64, 64, 0, 64}, {});
  m.params = {0, 1, 0, 1, 1, 0};
  m.stops = {{0.0, color(0, 0, 0)}, {0.5, color(0, 0, 0)}, {0.5, color(1, 0, 0)}, {1.0, color(1, 1, 0)}};
  Canvas c(m);
  Drawn d = c.draw();
  for (uint32_t x = 0; x < 64; x++) {
    const double t = (x + 0.5) / 64.0; /* both triangles: t = x / 64 */
    const float * px = d.at(x, 10);
    ASSERT_NEAR(px[0], t < 0.5 ? 0.0 : 1.0, 1e-6) << x; /* a step stays a step: the parameter is interpolated */
    ASSERT_NEAR(px[1], t < 0.5 ? 0.0 : (t - 0.5) * 2.0, 1e-6) << x;
    ASSERT_EQ(px[3], 1.0f);
  }
  /* outside [first, last]: the ends */
  m.params = {-1, 3, -1, 3, 3, -1};
  Canvas wide(m);
  Drawn e = wide.draw();
  EXPECT_EQ(e.at(0, 0)[0], 0.0f);
  EXPECT_EQ(e.at(63, 0)[1], 1.0f);
}

TEST(RenderMesh, ALaterElementReplacesTheOneUnderIt) {
  const std::vector<GSHSCENE_Paint> red = {color(1, 0, 0), color(1, 0, 0), color(1, 0, 0)};
  const std::vector<GSHSCENE_Paint> thin = {color(0, 0, 1, 0.25), color(0, 0, 1, 0.25), color(0, 0, 1, 0.25)};
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 64, 0, 0, 64}, red).add({0, 0, 32, 0, 0, 32}, thin);
  Canvas c(m);
  Drawn d = c.draw();
  EXPECT_EQ(d.at(5, 5)[0], 0.0f) << "no red shows through";
  EXPECT_EQ(d.at(5, 5)[2], 0.25f);
  EXPECT_EQ(d.at(5, 5)[3], 0.25f);
  EXPECT_EQ(d.at(40, 5)[0], 1.0f);
}

TEST(RenderMesh, AFoldedPatchShowsItsLargestV) {
  /* A tensor patch folded along v: y(v) = 192 v (1 - v) + 16 v^3 goes down and comes back; corners at v = 0 black, v = 1 white. */
  std::vector<double> p;
  const double ys[4] = {0, 64, 64, 16};
  /* stream order: p00..p03, p13 p23, p33..p30, p20 p10, p11 p12 p22 p21 */
  const int order[16][2] = {{0, 0}, {0, 1}, {0, 2}, {0, 3}, {1, 3}, {2, 3}, {3, 3}, {3, 2}, {3, 1}, {3, 0}, {2, 0}, {1, 0}, {1, 1}, {1, 2}, {2, 2}, {2, 1}};
  for (const auto & ij : order) {
    p.push_back(ij[0] * 64.0 / 3.0);
    p.push_back(ys[ij[1]]);
  }
  Mesh m(GSHSCENE_MESH_TENSOR);
  m.add(p, {color(0, 0, 0), color(1, 1, 1), color(1, 1, 1), color(0, 0, 0)});
  Canvas c(m);
  Drawn d = c.draw();
  auto y_of = [&](double v) { return 3 * v * (1 - v) * (1 - v) * 64 + 3 * v * v * (1 - v) * 64 + v * v * v * 16; };
  for (uint32_t y : {20u, 30u, 40u}) {
    double v = 1.0; /* the largest v that reaches the pixel's center */
    while (y_of(v) < y + 0.5) {
      v -= 1e-5;
    }
    ASSERT_GT(v, 0.5);
    EXPECT_NEAR(d.at(32, y)[0], v, 0.02) << y;
  }
}

TEST(RenderMesh, InterpolationFollowsTheStatedSpaceAndPremultiplication) {
  GSHSCENE_Color_Space linear{};
  linear.primaries = GCOL_PRIMARIES_SRGB;
  linear.transfer = GCOL_TRANSFER_LINEAR;
  auto in_srgb = [](double v, double a = 1.0) {
    GSHSCENE_Paint p = color(v, v, v, a);
    p.space.primaries = GCOL_PRIMARIES_SRGB;
    p.space.transfer = GCOL_TRANSFER_SRGB;
    return p;
  };
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 64, 0, 0, 640}, {in_srgb(0), in_srgb(1), in_srgb(0)});
  m.m.space = linear;
  Canvas c(m);
  /* halfway in linear light is about 0.735 in sRGB */
  EXPECT_NEAR(c.draw().at(32, 0)[0], 0.738, 0.01);
  Mesh n(GSHSCENE_MESH_TRIANGLES);
  n.add({0, 0, 64, 0, 0, 640}, {color(1, 0, 0, 0), color(0, 1, 0, 1), color(1, 0, 0, 0)});
  n.m.premultiplied = 1;
  Canvas e(n);
  Drawn d = e.draw();
  EXPECT_EQ(d.at(32, 0)[0], 0.0f) << "a transparent corner gives no color";
  EXPECT_NEAR(d.at(32, 0)[1], 32.5 / 64.0, 0.01);
}

TEST(RenderMesh, ThePaintAlphaMultiplies) {
  Mesh m = lattice(2, 3);
  Canvas c(m, 64, 64, 0.5);
  EXPECT_EQ(c.draw().at(20, 20)[3], 0.5f);
}

TEST(RenderMesh, DamageAndCallerMemoryChangeNoPixel) {
  Mesh m = lattice(9, 4);
  Canvas c(m);
  const Drawn whole = c.draw();
  EXPECT_EQ(c.draw(nullptr, nullptr, GSHSCENE_RENDER_CALLER_MEMORY).bytes, whole.bytes);
  const GSHCPU_Rect damage = {5, 21, 40, 55};
  const Drawn part = c.draw(nullptr, &damage);
  for (uint32_t y = 21; y < 55; y++) {
    for (uint32_t x = 5; x < 40; x++) {
      ASSERT_EQ(std::memcmp(part.at(x, y), whole.at(x, y), 4 * sizeof(float)), 0) << x << " " << y;
    }
  }
}

TEST(RenderMesh, WorkPastTheLimitIsRefusedBeforeAnyPixel) {
  Mesh m = lattice(4, 5);
  Canvas c(m);
  GSHCPU_Limits limits;
  gshcpu_limits_default(&limits);
  limits.max_image_work = 4000;
  Drawn d = c.draw(&limits);
  EXPECT_EQ(d.resource_limits, 1u);
  EXPECT_EQ(unpainted(d, 64), 64u * 64u);
  /* a patch that needs more cells than the tessellation makes */
  std::vector<double> p = straight(0, 0, 0, 64, 64, 64, 64, 0);
  p[2] = -1e8;
  Mesh far(GSHSCENE_MESH_COONS);
  far.add(p, FOUR);
  Canvas f(far);
  EXPECT_EQ(f.draw().resource_limits, 1u);
  /* many elements out of sight cost one unit each a band, no more */
  Mesh many(GSHSCENE_MESH_TRIANGLES);
  for (int i = 0; i < 1000; i++) {
    many.add({1e6, 1e6, 2e6, 1e6, 1e6, 2e6}, RGB);
  }
  Canvas g(many);
  EXPECT_EQ(g.draw().refused, 0u);
  gshcpu_limits_default(&limits);
  limits.max_image_work = 4000;
  EXPECT_EQ(g.draw(&limits).resource_limits, 1u);
}

namespace {

struct Failing {
  long left;
};
void * f_malloc(void * ctx, size_t n) {
  return static_cast<Failing *>(ctx)->left-- > 0 ? std::malloc(n ? n : 1) : nullptr;
}
void * f_calloc(void * ctx, size_t c, size_t n) {
  return static_cast<Failing *>(ctx)->left-- > 0 ? std::calloc(c ? c : 1, n ? n : 1) : nullptr;
}
void * f_realloc(void * ctx, void * old, size_t n) {
  return static_cast<Failing *>(ctx)->left-- > 0 ? std::realloc(old, n ? n : 1) : nullptr;
}
void f_free(void *, void * p) {
  std::free(p);
}

}  // namespace

TEST(RenderMesh, EveryAllocationFailureIsReported) {
  Mesh m = lattice(2, 6);
  Canvas c(m);
  bool done = false;
  for (long n = 0; !done; n++) {
    Failing f{n};
    GSHSCENE_Allocator alloc{};
    alloc.ctx = &f;
    alloc.malloc_fn = f_malloc;
    alloc.calloc_fn = f_calloc;
    alloc.realloc_fn = f_realloc;
    alloc.free_fn = f_free;
    const Drawn d = c.draw(nullptr, nullptr, 0, &alloc);
    done = f.left >= 0;
    if (done) {
      EXPECT_EQ(d.result, GSHSCENE_OK);
    } else {
      EXPECT_TRUE(d.result == GSHSCENE_ERR_OOM || d.result == GSHSCENE_OK) << n << " " << d.result;
    }
    ASSERT_LT(n, 200);
  }
}

TEST(RenderMesh, AStrokeAndAPatternTileTakeTheSameColors) {
  Mesh m = lattice(5, 8);
  Canvas c(m);
  const Drawn whole = c.draw();
  GSHSCENE_Paint p{};
  p.kind = GSHSCENE_PAINT_MESH;
  p.resource = c.s.held[0];
  p.rgba[3] = 1.0;

  GSHGEOM_Path * line = nullptr;
  gshgeom_path_create(nullptr, nullptr, 2, &line);
  gshgeom_path_move_to(line, GSHGEOM_Point{4, 32, 0});
  gshgeom_path_line_to(line, GSHGEOM_Point{60, 32, 0});
  const GSHSCENE_Resource * path = c.s.path(line);
  GSHSCENE_Stroke_Style st;
  gshscene_stroke_style_init(&st);
  st.width = 10;
  const GSHSCENE_Resource * style = nullptr;
  ASSERT_EQ(gshscene_store_intern_stroke_style(c.s.store, &st, &style), GSHSCENE_OK);
  c.s.held.push_back(style);
  GSHSCENE_List * stroked = c.s.open();
  ASSERT_EQ(gshscene_list_stroke(stroked, path, style, nullptr, &p, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(stroked), GSHSCENE_OK);

  /* a tile of the mesh's first 16 by 16, repeated */
  GSHSCENE_List * tile = c.s.open();
  ASSERT_EQ(gshscene_list_fill(tile, c.s.rect(0, 0, 16, 16), nullptr, GSHGEOM_FILL_NONZERO, &p, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(tile), GSHSCENE_OK);
  GSHSCENE_Pattern pt;
  gshscene_pattern_init(&pt);
  const GSHSCENE_Resource * picture = nullptr;
  ASSERT_EQ(gshscene_store_intern_picture(c.s.store, tile, &picture), GSHSCENE_OK);
  c.s.held.push_back(picture);
  pt.tile = picture;
  pt.w = pt.h = pt.x_step = pt.y_step = 16;
  const GSHSCENE_Resource * pattern = nullptr;
  ASSERT_EQ(gshscene_store_intern_pattern(c.s.store, &pt, &pattern), GSHSCENE_OK);
  c.s.held.push_back(pattern);
  GSHSCENE_Paint pp{};
  pp.kind = GSHSCENE_PAINT_PATTERN;
  pp.resource = pattern;
  pp.rgba[3] = 1.0;
  GSHSCENE_List * patterned = c.s.open();
  ASSERT_EQ(gshscene_list_fill(patterned, c.s.rect(0, 0, 64, 64), nullptr, GSHGEOM_FILL_NONZERO, &pp, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(patterned), GSHSCENE_OK);

  c.list = stroked;
  for (uint32_t flags : {0u, (uint32_t)GSHSCENE_RENDER_CALLER_MEMORY}) {
    const Drawn d = c.draw(nullptr, nullptr, flags);
    ASSERT_EQ(d.refused, 0u);
    for (uint32_t x = 6; x < 58; x++) {
      ASSERT_EQ(std::memcmp(d.at(x, 32), whole.at(x, 32), 4 * sizeof(float)), 0) << x;
    }
    EXPECT_EQ(d.at(32, 10)[3], 0.0f);
  }
  c.list = patterned;
  const Drawn d = c.draw();
  ASSERT_EQ(d.refused, 0u);
  for (uint32_t y = 0; y < 64; y += 3) {
    for (uint32_t x = 0; x < 64; x += 3) {
      for (int k = 0; k < 4; k++) {
        ASSERT_NEAR(d.at(x, y)[k], whole.at(x % 16, y % 16)[k], 1e-6) << x << " " << y;
      }
    }
  }
}

/* Coverage against the exact predicate, for corners off the pixel grid and on it. */
TEST(RenderMesh, ExactlyTheCentersInsideATriangleArePainted) {
  const double t[3][3][2] = {{{10.3, 5.7}, {50.4, 8.2}, {20.6, 49.7}}, {{10.5, 5.5}, {50.5, 8.5}, {20.5, 49.5}},
      {{7.7, 40.2}, {60.9, 41.1}, {33.3, 47.6}}};
  for (const auto & v : t) {
    Mesh m(GSHSCENE_MESH_TRIANGLES);
    m.add({v[0][0], v[0][1], v[1][0], v[1][1], v[2][0], v[2][1]}, RGB);
    Canvas c(m);
    const Drawn d = c.draw();
    for (uint32_t y = 0; y < 64; y++) {
      for (uint32_t x = 0; x < 64; x++) {
        int plus = 0, minus = 0;
        for (int k = 0; k < 3; k++) {
          const double * a = v[k];
          const double * b = v[(k + 1) % 3];
          int sign = 0;
          gshgeom_orient2d(GSHGEOM_Point{a[0], a[1], 0}, GSHGEOM_Point{b[0], b[1], 0}, GSHGEOM_Point{x + 0.5, y + 0.5, 0}, &sign);
          plus += sign > 0;
          minus += sign < 0;
        }
        ASSERT_EQ(d.at(x, y)[3], plus && minus ? 0.0f : 1.0f) << x << " " << y;
      }
    }
  }
}

/* A side that passes every center of a diagonal by less than the rounding of the plain determinant. */
TEST(RenderMesh, ASideJustBesideACenterLeavesItOut) {
  const double low = 64.0 - std::ldexp(1.0, -46);
  for (const std::vector<double> & xy : {std::vector<double>{0, 0, 64, low, 64, 0}, std::vector<double>{0, 0, 64, 0, 64, low},
           std::vector<double>{0, 0, low, 64, 0, 64}, std::vector<double>{0, 0, 0, 64, low, 64}}) {
    Mesh m(GSHSCENE_MESH_TRIANGLES);
    m.add(xy, RGB);
    Canvas c(m);
    const Drawn d = c.draw();
    for (uint32_t i = 0; i < 64; i++) {
      ASSERT_EQ(d.at(i, i)[3], 0.0f) << i;
    }
  }
}

TEST(RenderMesh, ATriangleWithNoAreaPaintsNothing) {
  const std::vector<GSHSCENE_Paint> red = {color(1, 0, 0), color(1, 0, 0), color(1, 0, 0)};
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 64, 0, 0, 64}, red).add({0.5, 0.5, 20.5, 20.5, 10.5, 10.5}, RGB);
  Canvas c(m);
  const Drawn d = c.draw();
  for (uint32_t i = 0; i < 20; i++) {
    ASSERT_EQ(d.at(i, i)[0], 1.0f) << i;
    ASSERT_EQ(d.at(i, i)[3], 1.0f) << i;
  }
}

TEST(RenderMesh, AColorLineTakesThePaintAlphaAndThePremultiplication) {
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 64, 0, 0, 640}, {});
  m.params = {0, 1, 0};
  m.stops = {{0.0, color(1, 0, 0, 0)}, {1.0, color(0, 1, 0, 1)}};
  m.m.premultiplied = 1;
  Canvas c(m, 64, 64, 0.5);
  const Drawn d = c.draw();
  EXPECT_NEAR(d.at(32, 0)[0], 0.0, 1e-4) << "a transparent stop gives no color";
  EXPECT_NEAR(d.at(32, 0)[1], 0.5 * 32.5 / 64.0, 0.01);
  EXPECT_NEAR(d.at(32, 0)[3], 0.5 * 32.5 / 64.0, 0.01);
}

TEST(RenderMesh, TheMeshMapPlacesIt) {
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 8, 0, 0, 8}, RGB);
  m.m.map.m[0][0] = 2.0;
  m.m.map.t[0] = 20.0;
  Canvas c(m);
  const Drawn d = c.draw();
  EXPECT_EQ(d.at(2, 1)[3], 0.0f);
  EXPECT_EQ(d.at(22, 1)[3], 1.0f);
  EXPECT_EQ(d.at(32, 1)[3], 1.0f);
}

TEST(RenderMesh, AClipWeighsItsPixels) {
  Mesh m = lattice(3, 11);
  Canvas c(m);
  const Drawn whole = c.draw();
  GSHSCENE_Paint p{};
  p.kind = GSHSCENE_PAINT_MESH;
  p.resource = c.s.held[0];
  p.rgba[3] = 1.0;
  GSHSCENE_List * l = c.s.open();
  ASSERT_EQ(gshscene_list_clip_push(l, c.s.rect(8, 8, 32.5, 40), nullptr, GSHGEOM_FILL_NONZERO, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_fill(l, c.s.rect(0, 0, 64, 64), nullptr, GSHGEOM_FILL_NONZERO, &p, 0, 0.0), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_clip_pop(l), GSHSCENE_OK);
  ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
  c.list = l;
  const Drawn d = c.draw();
  EXPECT_EQ(d.at(4, 20)[3], 0.0f);
  EXPECT_EQ(d.at(20, 20)[3], 1.0f);
  EXPECT_NEAR(d.at(32, 20)[3], 0.5, 0.005);
  EXPECT_NEAR(d.at(32, 20)[0], 0.5 * whole.at(32, 20)[0], 0.005);
}

/* One triangle over a 64 by 64 canvas: the element and its 4 bands, the triangle and its 4096 centers, and its 5 bands met. */
TEST(RenderMesh, TheWorkOfAFillIsCountedAsDocumented) {
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 200, 0, 0, 200}, RGB);
  Canvas c(m);
  GSHCPU_Limits limits;
  gshcpu_limits_default(&limits);
  const uint64_t work = (1 + 4) + (1 + 64 * 64) + 5;
  limits.max_image_work = work;
  EXPECT_EQ(c.draw(&limits).refused, 0u);
  limits.max_image_work = work - 1;
  EXPECT_EQ(c.draw(&limits).resource_limits, 1u);
}

namespace {

size_t workspace_of(Canvas & c, GSHSCENE_List * list, uint32_t width) {
  RasterRef raster(rf_raster(GSHCPU_FORMAT_RGBAF32_PREMULTIPLIED, width, 4));
  ReportRef report;
  GSHSCENE_Sink * sink = nullptr;
  EXPECT_EQ(gshcpu_sink_create(nullptr, nullptr, nullptr, &sink), GSHCPU_OK);
  GSHSCENE_Target t = target_of(raster.raster);
  GSHSCENE_Render_Request req = request_of(list, &t, report.report);
  req.flags = GSHSCENE_RENDER_CALLER_MEMORY;
  size_t need = 0;
  EXPECT_EQ(gshscene_sink_workspace_bytes(sink, &req, &need), GSHSCENE_OK);
  EXPECT_EQ(gshscene_sink_destroy(sink), GSHSCENE_OK);
  (void)c;
  return need;
}

}  // namespace

/* The band of rows is counted in the memory a render needs wherever the walk can reach a mesh. */
TEST(RenderMesh, TheWorkspaceHoldsTheBandWhereverAMeshIsReached) {
  Mesh m = lattice(1, 12);
  Canvas c(m);
  const uint32_t W = 4096;
  const size_t band = (size_t)W * 4 * 16 * sizeof(double);
  auto list = [&](auto && record) {
    GSHSCENE_List * l = c.s.open();
    record(l);
    EXPECT_EQ(gshscene_list_close(l), GSHSCENE_OK);
    return l;
  };
  auto held = [&](const GSHSCENE_Resource * r) {
    c.s.held.push_back(r);
    return r;
  };
  auto picture = [&](GSHSCENE_List * l) {
    const GSHSCENE_Resource * r = nullptr;
    EXPECT_EQ(gshscene_store_intern_picture(c.s.store, l, &r), GSHSCENE_OK);
    return held(r);
  };
  auto fill = [&](GSHSCENE_List * l, const GSHSCENE_Paint & paint) {
    EXPECT_EQ(gshscene_list_fill(l, c.s.rect(0, 0, 4, 4), nullptr, GSHGEOM_FILL_NONZERO, &paint, 0, 0.0), GSHSCENE_OK);
  };
  auto tile = [&](const GSHSCENE_Paint & paint) {
    GSHSCENE_Pattern pt;
    gshscene_pattern_init(&pt);
    pt.tile = picture(list([&](GSHSCENE_List * l) { fill(l, paint); }));
    pt.w = pt.h = pt.x_step = pt.y_step = 4;
    const GSHSCENE_Resource * r = nullptr;
    EXPECT_EQ(gshscene_store_intern_pattern(c.s.store, &pt, &r), GSHSCENE_OK);
    GSHSCENE_Paint pp{};
    pp.kind = GSHSCENE_PAINT_PATTERN;
    pp.resource = held(r);
    pp.rgba[3] = 1.0;
    return pp;
  };
  auto masked = [&](GSHSCENE_List * l, const GSHSCENE_Paint & inside) {
    GSHSCENE_Mask mask{};
    mask.picture = picture(list([&](GSHSCENE_List * t) { fill(t, inside); }));
    mask.mode = GSHSCENE_MASK_ALPHA;
    const GSHSCENE_Resource * r = nullptr;
    ASSERT_EQ(gshscene_store_intern_mask(c.s.store, &mask, &r), GSHSCENE_OK);
    GSHSCENE_Group g{};
    g.opacity = 1.0;
    g.composite = GSHSCENE_COMPOSITE_SRC_OVER;
    g.soft_mask = held(r);
    ASSERT_EQ(gshscene_list_group_push(l, &g, 0, 0.0), GSHSCENE_OK);
    fill(l, color(0, 0, 0));
    ASSERT_EQ(gshscene_list_group_pop(l), GSHSCENE_OK);
  };
  GSHSCENE_Paint mesh{};
  mesh.kind = GSHSCENE_PAINT_MESH;
  mesh.resource = c.s.held[0];
  mesh.rgba[3] = 1.0;
  const GSHSCENE_Paint plain = color(1, 0, 0);
  auto grows = [&](auto && make) { return workspace_of(c, list([&](GSHSCENE_List * l) { make(l, mesh); }), W) >=
      workspace_of(c, list([&](GSHSCENE_List * l) { make(l, plain); }), W) + band; };
  EXPECT_TRUE(grows([&](GSHSCENE_List * l, const GSHSCENE_Paint & p) { fill(l, p); })) << "a fill";
  EXPECT_TRUE(grows([&](GSHSCENE_List * l, const GSHSCENE_Paint & p) { fill(l, tile(p)); })) << "a pattern's tile";
  EXPECT_TRUE(grows([&](GSHSCENE_List * l, const GSHSCENE_Paint & p) { fill(l, tile(tile(p))); })) << "a tile in a tile";
  EXPECT_TRUE(grows([&](GSHSCENE_List * l, const GSHSCENE_Paint & p) { masked(l, p); })) << "a mask";
  EXPECT_TRUE(grows([&](GSHSCENE_List * l, const GSHSCENE_Paint & p) { masked(l, tile(p)); })) << "a tile in a mask";
  EXPECT_TRUE(grows([&](GSHSCENE_List * l, const GSHSCENE_Paint & p) {
    const GSHSCENE_Paint of = p;
    fill(l, tile(color(0, 0, 0)));
    GSHSCENE_List * inner = c.s.open();
    masked(inner, of);
    EXPECT_EQ(gshscene_list_close(inner), GSHSCENE_OK);
    fill(l, color(0, 0, 0));
    const double h[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const double quad[8] = {0, 0, 4, 0, 4, 4, 0, 4};
    const int32_t window[4] = {0, 0, 4, 4};
    ASSERT_EQ(gshscene_list_projective(l, picture(inner), window, h, quad, 4, GSHSCENE_IMAGE_FILTER_LINEAR,
                  GSHSCENE_IMAGE_FILTER_LINEAR, 0, 0.0), GSHSCENE_OK);
  })) << "a projective picture";

  /* and a color line's stops are in the pool */
  auto lined = [&](size_t stops) {
    Mesh line(GSHSCENE_MESH_TRIANGLES);
    line.add({0, 0, 4, 0, 0, 4}, {});
    line.params = {0, 1, 0};
    for (size_t i = 0; i < stops; i++) {
      line.stops.push_back({(double)i, color(0, 0, 0)});
    }
    const GSHSCENE_Resource * r = nullptr;
    EXPECT_EQ(gshscene_store_intern_mesh(c.s.store, line.get(), &r), GSHSCENE_OK);
    GSHSCENE_Paint p = mesh;
    p.resource = held(r);
    return workspace_of(c, list([&](GSHSCENE_List * l) { fill(l, p); }), 64);
  };
  EXPECT_GE(lined(1002), lined(2) + 1000 * 5 * sizeof(double));
}

TEST(RenderMesh, AHalfTransparentCornerIsStoredPremultiplied) {
  const std::vector<GSHSCENE_Paint> red = {color(1, 0, 0, 0.25), color(1, 0, 0, 0.25), color(1, 0, 0, 0.25)};
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 64, 0, 0, 64}, red);
  Canvas c(m);
  EXPECT_EQ(c.draw().at(5, 5)[0], 0.25f);
}

TEST(RenderMesh, TheWorkOfEveryElementAddsUp) {
  Mesh m(GSHSCENE_MESH_TRIANGLES);
  m.add({0, 0, 200, 0, 0, 200}, RGB).add({0, 0, 200, 0, 0, 200}, RGB);
  Canvas c(m);
  GSHCPU_Limits limits;
  gshcpu_limits_default(&limits);
  const uint64_t one = (1 + 4) + (1 + 64 * 64) + 5;
  limits.max_image_work = 2 * one;
  EXPECT_EQ(c.draw(&limits).refused, 0u);
  limits.max_image_work = 2 * one - 1;
  EXPECT_EQ(c.draw(&limits).resource_limits, 1u);
}

/* A tile is kept between renders by what it reads; a mesh in it may read the list's foreground, by a corner or by a stop. */
TEST(RenderMesh, ATileThatReadsTheForegroundIsDrawnAgainForAnother) {
  for (int stopped = 0; stopped < 2; stopped++) {
    GSHSCENE_Paint fg{};
    fg.kind = GSHSCENE_PAINT_FOREGROUND;
    fg.rgba[3] = 1.0;
    Mesh m(GSHSCENE_MESH_TRIANGLES);
    if (stopped) {
      m.add({0, 0, 16, 0, 0, 16}, {}).add({16, 0, 16, 16, 0, 16}, {});
      m.params = {0, 0, 0, 0, 0, 0};
      m.stops = {{0.0, fg}};
    } else {
      m.add({0, 0, 16, 0, 0, 16}, {fg, fg, fg}).add({16, 0, 16, 16, 0, 16}, {fg, fg, fg});
    }
    Canvas c(m);
    GSHSCENE_Paint p{};
    p.kind = GSHSCENE_PAINT_MESH;
    p.resource = c.s.held[0];
    p.rgba[3] = 1.0;
    GSHSCENE_List * tile = c.s.open();
    ASSERT_EQ(gshscene_list_fill(tile, c.s.rect(0, 0, 16, 16), nullptr, GSHGEOM_FILL_NONZERO, &p, 0, 0.0), GSHSCENE_OK);
    ASSERT_EQ(gshscene_list_close(tile), GSHSCENE_OK);
    GSHSCENE_Pattern pt;
    gshscene_pattern_init(&pt);
    const GSHSCENE_Resource * picture = nullptr;
    ASSERT_EQ(gshscene_store_intern_picture(c.s.store, tile, &picture), GSHSCENE_OK);
    c.s.held.push_back(picture);
    pt.tile = picture;
    pt.w = pt.h = pt.x_step = pt.y_step = 16;
    const GSHSCENE_Resource * pattern = nullptr;
    ASSERT_EQ(gshscene_store_intern_pattern(c.s.store, &pt, &pattern), GSHSCENE_OK);
    c.s.held.push_back(pattern);
    GSHSCENE_Paint pp{};
    pp.kind = GSHSCENE_PAINT_PATTERN;
    pp.resource = pattern;
    pp.rgba[3] = 1.0;

    GSHSCENE_Sink * sink = nullptr;
    ASSERT_EQ(gshcpu_sink_create(nullptr, nullptr, nullptr, &sink), GSHCPU_OK);
    for (int green = 0; green < 2; green++) {
      GSHSCENE_List * l = c.s.open();
      const GSHSCENE_Color colors = {{green ? 0.0 : 1.0, green ? 1.0 : 0.0, 0.0, 1.0}, {}};
      ASSERT_EQ(gshscene_list_set_foreground(l, &colors), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_fill(l, c.s.rect(0, 0, 64, 64), nullptr, GSHGEOM_FILL_NONZERO, &pp, 0, 0.0), GSHSCENE_OK);
      ASSERT_EQ(gshscene_list_close(l), GSHSCENE_OK);
      RasterRef raster(rf_raster(GSHCPU_FORMAT_RGBAF32_PREMULTIPLIED, 64, 64));
      std::memset(gimg_raster_pixels(raster.raster), 0, gimg_raster_stride_bytes(raster.raster) * 64);
      ReportRef report;
      GSHSCENE_Target t = target_of(raster.raster);
      GSHSCENE_Render_Request req = request_of(l, &t, report.report);
      ASSERT_EQ(gshscene_sink_render(sink, &req), GSHSCENE_OK);
      const std::string bytes = raster.bytes();
      const float * px = reinterpret_cast<const float *>(bytes.data()) + 4 * (64 * 40 + 40);
      EXPECT_EQ(px[green], 1.0f) << stopped << " " << green;
    }
    EXPECT_EQ(gshscene_sink_destroy(sink), GSHSCENE_OK);
  }
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

/* Every int64 where the conversion could round another way than the cast: both sides of each width, and the halfway cases
 * at and above 2^53; then a walk over every magnitude. */
static std::vector<int64_t> conversion_values() {
  std::vector<int64_t> values = {0, INT64_MAX, INT64_MIN, INT64_MIN + 1};
  for (int bit = 0; bit < 63; bit++) {
    const int64_t power = (int64_t)(UINT64_C(1) << bit);
    const int64_t half = bit >= 53 ? (int64_t)(UINT64_C(1) << (bit - 53)) : 0;
    for (int64_t step : {INT64_C(0), INT64_C(1), INT64_C(2), INT64_C(3), half, half + 1, 3 * half, 3 * half + 1}) {
      for (int64_t v : {power - step, power + (step < power ? step : 0)}) {
        values.push_back(v);
        values.push_back(-v);
      }
    }
  }
  for (int64_t step : {INT64_C(511), INT64_C(512), INT64_C(513), INT64_C(1535), INT64_C(1536)}) {
    values.push_back(INT64_MAX - step);
    values.push_back(INT64_MIN + step);
  }
  uint64_t state = UINT64_C(0x9e3779b97f4a7c15);
  for (int i = 0; i < 20000; i++) {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    values.push_back((int64_t)state >> (i % 64));
  }
  return values;
}

TEST(MeshConversion, Int64ToDoubleHasTheBitsOfTheCast) {
  for (int64_t v : conversion_values()) {
    volatile int64_t in = v;
    const double cast = (double)in;
    ASSERT_EQ(gshgeom_f64_bits(gshcpu_i64_to_double(v)), gshgeom_f64_bits(cast)) << v;
  }
}

TEST(MeshConversion, DoubleToInt64TruncatesAsTheCastDoes) {
  std::vector<double> values = {0.0, 4.9e-324, 0.5, 0.9999999999999999, 1.0, 1.5, 2147483647.5, 2147483648.0, 4294967295.5,
      4294967296.0, 4503599627370495.5, 4503599627370496.0, 9007199254740992.0, 9223372036854774784.0};
  for (int64_t v : conversion_values()) {
    const double d = (double)v;
    if (d < 9223372036854775808.0) {
      values.push_back(d);
      values.push_back(d / 1024.0);
    }
  }
  values.push_back(-9223372036854775808.0); /* the one magnitude the positive side has not */
  for (double v : values) {
    for (double signed_value : {v, -v}) {
      if (signed_value >= 9223372036854775808.0) {
        continue;
      }
      volatile double in = signed_value;
      ASSERT_EQ(gshcpu_double_to_i64(signed_value), (int64_t)in) << signed_value;
    }
  }
}

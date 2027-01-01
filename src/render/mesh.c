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
 * @file
 *
 * The mesh paint (shape-scene's mesh.h): each element's triangles, from shape-scene's one tessellation, rasterized at
 * pixel centers into a band of rows, a later triangle over an earlier one.  A center is inside a triangle by the exact
 * orientation of its three edges, boundary included, so two triangles that share an edge leave no pixel between them.
 */

#include <ghoti.io/shape-cpu/macros.h>

#include "int64_double.h"
#include "render_internal.h"

#include <ghoti.io/math/basic.h>
#include <ghoti.io/shape-geometry/orient.h>

#include <string.h>

/** The pixels of [lo, hi) whose centers lie in [min, max]: from *a to before *b. */
static void centers(double min, double max, int64_t lo, int64_t hi, int64_t * a, int64_t * b) {
  const double first = gmath_ceil(min - 0.5);
  const double last = gmath_floor(max - 0.5);
  *a = !(first > gshcpu_i64_to_double(lo)) ? lo : (first >= gshcpu_i64_to_double(hi) ? hi : gshcpu_double_to_i64(first));
  *b = !(last >= gshcpu_i64_to_double(lo)) ? lo : (last >= gshcpu_i64_to_double(hi - 1) ? hi : gshcpu_double_to_i64(last) + 1);
  if (*b < *a) {
    *b = *a;
  }
}

static double least(double a, double b, double c) {
  return a < b ? (a < c ? a : c) : (b < c ? b : c);
}

static double most(double a, double b, double c) {
  return a > b ? (a > c ? a : c) : (b > c ? b : c);
}

/** Twice the signed area of (a, b, p), with its exact sign (the filtered value, or the exact predicate where it cannot tell). */
static double side(const GSHSCENE_Mesh_Vertex * a, const GSHSCENE_Mesh_Vertex * b, double px, double py, int * sign) {
  const double l = (b->x - a->x) * (py - a->y);
  const double r = (b->y - a->y) * (px - a->x);
  const double det = l - r;
  const double bound = 3.3306690738754716e-16 * ((l < 0.0 ? -l : l) + (r < 0.0 ? -r : r));
  if (det > bound) {
    *sign = 1;
  } else if (-det > bound) {
    *sign = -1;
  } else {
    const GSHGEOM_Point pa = {a->x, a->y, 0.0};
    const GSHGEOM_Point pb = {b->x, b->y, 0.0};
    const GSHGEOM_Point pc = {px, py, 0.0};
    if (gshgeom_orient2d(pa, pb, pc, sign) != GSHGEOM_OK) {
      *sign = 0;
    }
  }
  return det;
}

/* --- the cost (before any pixel) ------------------------------------------------------ */

typedef struct Cost {
  GSHCPU_Rect rect;
  uint64_t total, limit;
  uint64_t triangles; /* of the element at hand */
} Cost;

static int cost_triangle(void * ctx, const GSHSCENE_Mesh_Vertex v[3]) {
  Cost * c = ctx;
  int64_t x0, x1, y0, y1;
  centers(least(v[0].x, v[1].x, v[2].x), most(v[0].x, v[1].x, v[2].x), c->rect.x0, c->rect.x1, &x0, &x1);
  centers(least(v[0].y, v[1].y, v[2].y), most(v[0].y, v[1].y, v[2].y), c->rect.y0, c->rect.y1, &y0, &y1);
  c->triangles++;
  c->total += 1u + (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0); /* at most 2^48 + 1: no overflow before the test below */
  return c->total > c->limit;
}

int gshcpu_render_mesh_fits(const GSHSCENE_Resource * resource, const GSHGEOM_Map * composed, GSHCPU_Rect rect,
    uint64_t limit, uint64_t * work) {
  GSHSCENE_Mesh m;
  if (gshscene_resource_mesh(resource, &m) != GSHSCENE_OK) {
    return 0;
  }
  Cost c = {rect, 0, limit > (UINT64_MAX >> 1) ? (UINT64_MAX >> 1) : limit, 0};
  const uint64_t bands = ((uint64_t)(rect.y1 - rect.y0) + GSHCPU_RENDER_MESH_ROWS - 1u) / GSHCPU_RENDER_MESH_ROWS;
  for (size_t e = 0; e < m.element_count; e++) {
    double box[4];
    if (gshscene_mesh_element_bounds(resource, e, composed, box) != GSHSCENE_OK) {
      return 0;
    }
    c.total += 1u + bands;
    int64_t x0, x1, y0, y1;
    centers(box[0], box[2], rect.x0, rect.x1, &x0, &x1);
    centers(box[1], box[3], rect.y0, rect.y1, &y0, &y1);
    if (x0 < x1 && y0 < y1) {
      c.triangles = 0;
      if (gshscene_mesh_tessellate(resource, e, composed, GSHCPU_RENDER_MESH_TOLERANCE, cost_triangle, &c) != GSHSCENE_OK) {
        return 0;
      }
      /* The element is tessellated again for each band it meets. */
      const uint64_t met = (uint64_t)(y1 - y0) / GSHCPU_RENDER_MESH_ROWS + 1u;
      if (c.total <= c.limit && c.triangles > (c.limit - c.total) / met) {
        return 0;
      }
      c.total += c.triangles * met;
    }
    if (c.total > c.limit) {
      return 0;
    }
  }
  *work = c.total;
  return 1;
}

/* --- the colors --------------------------------------------------------------------------- */

GSHCPU_Result gshcpu_render_mesh_prepare(GSHCPU_Mesh * out, const GSHSCENE_Resource * resource,
    const GSHGEOM_Map * composed, const GSHCPU_Stop * stops, const GSHSCENE_Color_Space * space,
    const GSHSCENE_Color_Space * layer, const GSHSCENE_Color_Space * target_space, const GSHSCENE_Color * foreground,
    const GSHSCENE_Resource * palette, double alpha, GSHCPU_Rect rect, double * band) {
  memset(out, 0, sizeof *out);
  if (gshscene_resource_mesh(resource, &out->m) != GSHSCENE_OK) {
    return GSHCPU_ERR_LIMIT;
  }
  out->resource = resource;
  out->composed = *composed;
  out->alpha = alpha;
  out->foreground = foreground;
  out->palette = palette;
  out->target_space = target_space;
  out->rect = rect;
  out->band = band;
  out->band_y = INT64_MIN;
  gshcpu_render_convert_prepare(&out->conv, space, layer);
  if (out->m.stop_count) {
    /* The color line is a gradient's line, padded at both ends: prepared as a linear gradient, asked by parameter only. */
    GSHSCENE_Gradient g;
    memset(&g, 0, sizeof g);
    g.kind = GSHSCENE_GRADIENT_LINEAR;
    g.extend_start = GSHSCENE_EXTEND_PAD;
    g.extend_end = GSHSCENE_EXTEND_PAD;
    g.premultiplied = out->m.premultiplied;
    g.stop_count = out->m.stop_count;
    g.p1[0] = 1.0;
    gshgeom_map_identity(2, &g.map);
    return gshcpu_render_gradient_prepare(&out->line, &g, stops, &g.map, alpha);
  }
  return GSHCPU_OK;
}

/** A band being filled, and the element's corner values: the interpolants (G4), or the parameters. */
typedef struct Fill {
  GSHCPU_Mesh * g;
  GSHCPU_Rect rows;
  double corner[GSHSCENE_MESH_CORNERS_MAX][4];
  const double * params;
} Fill;

static void pixel_color(const Fill * f, double u, double v, double s[4]) {
  const GSHCPU_Mesh * g = f->g;
  double w[GSHSCENE_MESH_CORNERS_MAX];
  u = u < 0.0 ? 0.0 : (u > 1.0 ? 1.0 : u);
  v = v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
  gshscene_mesh_weights(g->m.kind, u, v, w);
  const size_t corners = gshscene_mesh_corners(g->m.kind);
  double c[4] = {0.0, 0.0, 0.0, 0.0};
  if (f->params) {
    double t = 0.0;
    for (size_t i = 0; i < corners; i++) {
      t += w[i] * f->params[i];
    }
    gshcpu_render_gradient_color(&g->line, t, c);
  } else {
    for (size_t i = 0; i < corners; i++) {
      for (int k = 0; k < 4; k++) {
        c[k] += w[i] * f->corner[i][k];
      }
    }
    if (g->m.premultiplied) {
      for (int k = 0; k < 3; k++) {
        c[k] = c[3] > 0.0 ? c[k] / c[3] : 0.0;
      }
    }
    c[3] *= g->alpha;
  }
  c[3] = c[3] > 0.0 ? (c[3] < 1.0 ? c[3] : 1.0) : 0.0;
  gshcpu_render_convert_straight(&g->conv, c, c);
  s[0] = c[0] * c[3];
  s[1] = c[1] * c[3];
  s[2] = c[2] * c[3];
  s[3] = c[3];
}

static int fill_triangle(void * ctx, const GSHSCENE_Mesh_Vertex v[3]) {
  Fill * f = ctx;
  int64_t x0, x1, y0, y1;
  centers(least(v[0].y, v[1].y, v[2].y), most(v[0].y, v[1].y, v[2].y), f->rows.y0, f->rows.y1, &y0, &y1);
  if (y0 >= y1) {
    return 0;
  }
  centers(least(v[0].x, v[1].x, v[2].x), most(v[0].x, v[1].x, v[2].x), f->rows.x0, f->rows.x1, &x0, &x1);
  const size_t width = (size_t)(f->rows.x1 - f->rows.x0);
  for (int64_t y = y0; y < y1; y++) {
    double * row = f->g->band + 4u * width * (size_t)(y - f->rows.y0);
    const double py = gshcpu_i64_to_double(y) + 0.5;
    for (int64_t x = x0; x < x1; x++) {
      const double px = gshcpu_i64_to_double(x) + 0.5;
      int s0, s1, s2;
      /* The value of each edge is the weight of the corner across from it. */
      const double a0 = side(&v[1], &v[2], px, py, &s0);
      const double a1 = side(&v[2], &v[0], px, py, &s1);
      const double a2 = side(&v[0], &v[1], px, py, &s2);
      if ((s0 < 0 || s1 < 0 || s2 < 0) && (s0 > 0 || s1 > 0 || s2 > 0)) {
        continue;
      }
      const double sum = a0 + a1 + a2;
      if ((!s0 && !s1 && !s2) || sum == 0.0 || sum - sum != 0.0) {
        continue; /* a triangle of no area: its neighbors hold its points */
      }
      const double u = (a0 * v[0].u + a1 * v[1].u + a2 * v[2].u) / sum;
      const double w = (a0 * v[0].v + a1 * v[1].v + a2 * v[2].v) / sum;
      pixel_color(f, u, w, row + 4u * (size_t)(x - f->rows.x0));
    }
  }
  return 0;
}

static void fill_band(GSHCPU_Mesh * g, int64_t y) {
  Fill f;
  f.g = g;
  f.rows = g->rect;
  f.rows.y0 = y;
  f.rows.y1 = y + GSHCPU_RENDER_MESH_ROWS < g->rect.y1 ? y + GSHCPU_RENDER_MESH_ROWS : g->rect.y1;
  g->band_y = y;
  const size_t width = (size_t)(g->rect.x1 - g->rect.x0);
  for (size_t p = 0; p < width * (size_t)(f.rows.y1 - y); p++) {
    g->band[4u * p + 3u] = -1.0;
  }
  const size_t corners = gshscene_mesh_corners(g->m.kind);
  for (size_t e = 0; e < g->m.element_count; e++) {
    double box[4];
    int64_t x0, x1, y0, y1;
    if (gshscene_mesh_element_bounds(g->resource, e, &g->composed, box) != GSHSCENE_OK) {
      continue; /* mesh_fits refused such a mesh */
    }
    centers(box[0], box[2], f.rows.x0, f.rows.x1, &x0, &x1);
    centers(box[1], box[3], f.rows.y0, f.rows.y1, &y0, &y1);
    if (x0 >= x1 || y0 >= y1) {
      continue;
    }
    f.params = NULL;
    if (g->m.stop_count) {
      f.params = g->m.params + corners * e;
    } else {
      if (gshscene_mesh_corner_colors(g->resource, e, g->foreground, g->palette, g->target_space, NULL, f.corner) != GSHSCENE_OK) {
        continue; /* the plan refused a missing palette entry */
      }
      for (size_t i = 0; g->m.premultiplied && i < corners; i++) {
        for (int k = 0; k < 3; k++) {
          f.corner[i][k] *= f.corner[i][3];
        }
      }
    }
    (void)gshscene_mesh_tessellate(g->resource, e, &g->composed, GSHCPU_RENDER_MESH_TOLERANCE, fill_triangle, &f);
  }
}

int gshcpu_render_mesh_at(GSHCPU_Mesh * g, int64_t x, int64_t y, double s[4]) {
  if (x < g->rect.x0 || x >= g->rect.x1 || y < g->rect.y0 || y >= g->rect.y1) {
    return 0;
  }
  const int64_t band = y - (y - g->rect.y0) % GSHCPU_RENDER_MESH_ROWS;
  if (band != g->band_y) {
    fill_band(g, band);
  }
  const size_t width = (size_t)(g->rect.x1 - g->rect.x0);
  const double * v = g->band + 4u * ((size_t)(y - band) * width + (size_t)(x - g->rect.x0));
  if (v[3] < 0.0) {
    return 0;
  }
  memcpy(s, v, 4u * sizeof(double));
  return 1;
}

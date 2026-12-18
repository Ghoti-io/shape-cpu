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
 * The planar projective item's pixel (PJ5, PJ6; shape-scene's projective.h): the source of one device pixel, found by sampling the
 * texels of the picture at the preimage of the pixel under a homography.  The texels are a grid of premultiplied `double` values
 * (the picture drawn on the texel grid, PJ4), read in place; the edge is `PAD`.  `NEAREST`, `LINEAR` and `CUBIC` are IP7's functions of
 * the point `P^-1(center)`; `AREA` is the exact mean over the preimage of the pixel's square cut by the image of the polygon, a convex
 * polygon, by clipping it to each cell of the extended grid.  The sums are compensated and taken in a fixed order, and nothing is fused.
 */

#include <ghoti.io/shape-cpu/macros.h>

#include "render_internal.h"

#include <ghoti.io/math/basic.h>

#include <string.h>

/** The half-width of the sampling domain in texels (IP12): a preimage point beyond it draws nothing. */
#define DOMAIN 4294967296.0

/** The most vertices a clipped preimage can have: the polygon's, the pixel's four sides, and a cell's four. */
#define MAX_POLY (GSHSCENE_PROJECTIVE_MAX_VERTICES + 16u)

/* --- the point filters (IP7) -------------------------------------------------------------------------------- */

/** IP7's kernel piece for `0 <= d < 2`, by Horner's rule. */
static double kernel(double d) {
  if (d < 1.0) {
    return (((21.0 * d - 36.0) * d) * d + 16.0) / 18.0;
  }
  return (((-7.0 * d + 36.0) * d - 60.0) * d + 32.0) / 18.0;
}

static int64_t clamp_index(int64_t k, int64_t n) {
  return k < 0 ? 0 : (k >= n ? n - 1 : k);
}

/** Texel @p i, @p j with the edge repeated (PAD). */
static const double * texel(const GSHCPU_Texture * t, int64_t i, int64_t j) {
  return t->base + (size_t)clamp_index(j, t->h) * t->row + 4u * (size_t)clamp_index(i, t->w);
}

/** The taps of one coordinate @p c (in texels) for @p filter, as the image paint's: the first index and the weights. */
static int64_t taps(uint32_t filter, double c, double w[4]) {
  if (filter == (uint32_t)GSHSCENE_IMAGE_FILTER_NEAREST) {
    return gshcpu_render_floor_i64(c);
  }
  const double s = c - 0.5;
  const int64_t fi = gshcpu_render_floor_i64(s);
  const double f = s - gshcpu_render_i64_to_double(fi);
  if (filter == (uint32_t)GSHSCENE_IMAGE_FILTER_LINEAR) {
    w[0] = 1.0 - f;
    w[1] = f;
    return fi;
  }
  w[0] = kernel(f + 1.0);
  w[1] = kernel(f);
  w[2] = kernel(1.0 - f);
  w[3] = kernel(2.0 - f);
  return fi;
}

void gshcpu_render_texture_point(const GSHCPU_Texture * t, uint32_t filter, double u, double v, double out[4]) {
  double wx[4] = {0.0, 0.0, 0.0, 0.0};
  double wy[4] = {0.0, 0.0, 0.0, 0.0};
  const int64_t i0 = taps(filter, u, wx);
  const int64_t j0 = taps(filter, v, wy);
  if (filter == (uint32_t)GSHSCENE_IMAGE_FILTER_NEAREST) {
    memcpy(out, texel(t, i0, j0), 4u * sizeof(double));
    return;
  }
  const int n = filter == (uint32_t)GSHSCENE_IMAGE_FILTER_LINEAR ? 2 : 4;
  const int64_t first = filter == (uint32_t)GSHSCENE_IMAGE_FILTER_LINEAR ? 0 : -1;
  double lo[4];
  double hi[4];
  double sum[4] = {0.0, 0.0, 0.0, 0.0};
  int any = 0;
  for (int b = 0; b < n; b++) {
    double row[4] = {0.0, 0.0, 0.0, 0.0};
    for (int a = 0; a < n; a++) {
      const double * x = texel(t, i0 + first + a, j0 + first + b);
      for (int c = 0; c < 4; c++) {
        row[c] = row[c] + wx[a] * x[c];
        if (!any || x[c] < lo[c]) {
          lo[c] = x[c];
        }
        if (!any || x[c] > hi[c]) {
          hi[c] = x[c];
        }
      }
      any = 1;
    }
    for (int c = 0; c < 4; c++) {
      sum[c] = sum[c] + wy[b] * row[c];
    }
  }
  for (int c = 0; c < 4; c++) {
    /* CUBIC is clamped componentwise to the range of its taps (IP7); LINEAR's weights are convex, and the clamp only removes rounding. */
    out[c] = sum[c] < lo[c] ? lo[c] : (sum[c] > hi[c] ? hi[c] : sum[c]);
  }
}

/* --- AREA: the exact mean over a convex preimage ------------------------------------------------------------ */

/** A compensated sum (Neumaier). */
typedef struct Sum {
  double s, c;
} Sum;

static void sum_add(Sum * a, double x) {
  const double t = a->s + x;
  if (gmath_fabs(a->s) >= gmath_fabs(x)) {
    a->c += (a->s - t) + x;
  } else {
    a->c += (x - t) + a->s;
  }
  a->s = t;
}

static double sum_value(const Sum * a) {
  return a->s + a->c;
}

/**
 * Clip the convex polygon @p in (@p n points, x then y interleaved) to the half-plane `coordinate(axis) >= bound` (@p keep_high) or
 * `<= bound`, into @p out; the points of the result.  Sutherland and Hodgman's step on one axis-aligned line.
 */
static size_t clip_axis(const double * in, size_t n, int axis, double bound, int keep_high, double * out) {
  size_t m = 0;
  for (size_t i = 0; i < n; i++) {
    const double * a = in + 2u * i;
    const double * b = in + 2u * ((i + 1u) % n);
    const double da = keep_high ? a[axis] - bound : bound - a[axis];
    const double db = keep_high ? b[axis] - bound : bound - b[axis];
    if (da >= 0.0) {
      out[2u * m] = a[0];
      out[2u * m + 1u] = a[1];
      m++;
    }
    if ((da > 0.0 && db < 0.0) || (da < 0.0 && db > 0.0)) {
      const double t = da / (da - db);
      out[2u * m] = a[0] + t * (b[0] - a[0]);
      out[2u * m + 1u] = a[1] + t * (b[1] - a[1]);
      out[2u * m + (size_t)axis] = bound; /* exactly on the line */
      m++;
    }
  }
  return m;
}

/** The area of the polygon (shoelace, positive for either winding). */
static double area_of(const double * p, size_t n) {
  double s = 0.0;
  for (size_t i = 0; i < n; i++) {
    const double * a = p + 2u * i;
    const double * b = p + 2u * ((i + 1u) % n);
    s += a[0] * b[1] - a[1] * b[0];
  }
  return gmath_fabs(s) / 2.0;
}

/**
 * The mean of the extended texel grid over the polygon @p r (@p n points, in texels).  The extended grid is the window's texels, the edge
 * repeated, so the first and last column and row of cells reach to infinity.  @p cells gets the cells the polygon's box touches, which is
 * what is visited; @return -1 where they pass @p limit, 1 for a mean (and with @p out NULL, only the count is made), 0 where the polygon
 * has no area.
 */
static int area_mean(const GSHCPU_Texture * t, const double * r, size_t n, uint64_t limit, uint64_t * cells, double out[4]) {
  double x0 = r[0];
  double x1 = r[0];
  double y0 = r[1];
  double y1 = r[1];
  for (size_t i = 1; i < n; i++) {
    x0 = r[2u * i] < x0 ? r[2u * i] : x0;
    x1 = r[2u * i] > x1 ? r[2u * i] : x1;
    y0 = r[2u * i + 1u] < y0 ? r[2u * i + 1u] : y0;
    y1 = r[2u * i + 1u] > y1 ? r[2u * i + 1u] : y1;
  }
  const int64_t ci0 = clamp_index(gshcpu_render_floor_i64(x0), t->w);
  const int64_t ci1 = clamp_index(gshcpu_render_floor_i64(x1), t->w);
  const int64_t cj0 = clamp_index(gshcpu_render_floor_i64(y0), t->h);
  const int64_t cj1 = clamp_index(gshcpu_render_floor_i64(y1), t->h);
  *cells = (uint64_t)(ci1 - ci0 + 1) * (uint64_t)(cj1 - cj0 + 1);
  if (*cells > limit) {
    return -1;
  }
  if (!out) {
    return 1;
  }
  Sum acc[4] = {{0.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}, {0.0, 0.0}};
  Sum total = {0.0, 0.0};
  double strip[2u * MAX_POLY];
  double cell[2u * MAX_POLY];
  double tmp[2u * MAX_POLY];
  for (int64_t j = cj0; j <= cj1; j++) {
    /* the row of cells: the polygon cut to the row (the first and last rows reach past the window) */
    const double * src = r;
    size_t m = n;
    double a[2u * MAX_POLY];
    if (j > 0) {
      m = clip_axis(src, m, 1, gshcpu_render_i64_to_double(j), 1, a);
      src = a;
    }
    if (m && j < t->h - 1) {
      m = clip_axis(src, m, 1, gshcpu_render_i64_to_double(j + 1), 0, strip);
      src = strip;
    }
    if (m < 3) {
      continue;
    }
    if (src != strip) {
      memcpy(strip, src, 2u * m * sizeof(double));
    }
    for (int64_t i = ci0; i <= ci1; i++) {
      size_t k = m;
      const double * s2 = strip;
      if (i > 0) {
        k = clip_axis(s2, k, 0, gshcpu_render_i64_to_double(i), 1, tmp);
        s2 = tmp;
      }
      if (k && i < t->w - 1) {
        k = clip_axis(s2, k, 0, gshcpu_render_i64_to_double(i + 1), 0, cell);
        s2 = cell;
      }
      if (k < 3) {
        continue;
      }
      const double w = area_of(s2, k);
      if (w <= 0.0) {
        continue;
      }
      const double * x = texel(t, i, j);
      for (int c = 0; c < 4; c++) {
        sum_add(&acc[c], w * x[c]);
      }
      sum_add(&total, w);
    }
  }
  const double area = sum_value(&total);
  if (!(area > 0.0)) {
    return 0;
  }
  for (int c = 0; c < 4; c++) {
    out[c] = sum_value(&acc[c]) / area;
  }
  return 1;
}

/* --- the pixel ---------------------------------------------------------------------------------------------- */

/** The adjugate of the 3 by 3 @p p (row major) into @p g, and its determinant; 0 where it is not finite or zero. */
int gshcpu_render_projective_open(GSHCPU_Projective * pj, const double p[9]) {
  memcpy(pj->p, p, sizeof pj->p);
  double * g = pj->g;
  g[0] = p[4] * p[8] - p[5] * p[7];
  g[1] = p[2] * p[7] - p[1] * p[8];
  g[2] = p[1] * p[5] - p[2] * p[4];
  g[3] = p[5] * p[6] - p[3] * p[8];
  g[4] = p[0] * p[8] - p[2] * p[6];
  g[5] = p[2] * p[3] - p[0] * p[5];
  g[6] = p[3] * p[7] - p[4] * p[6];
  g[7] = p[1] * p[6] - p[0] * p[7];
  g[8] = p[0] * p[4] - p[1] * p[3];
  pj->det = p[0] * g[0] + p[1] * g[3] + p[2] * g[6];
  for (int i = 0; i < 9; i++) {
    if (!(gmath_fabs(g[i]) <= 1.7976931348623157e308)) {
      return 0;
    }
  }
  return gmath_fabs(pj->det) <= 1.7976931348623157e308 && pj->det != 0.0;
}

/** The point of the preimage of the device point (@p qx, @p qy): picture-space (@p px, @p py) and `W` of the homography there (> 0 for the front). */
static int preimage(const GSHCPU_Projective * pj, double qx, double qy, double * px, double * py, double * w) {
  const double * g = pj->g;
  const double a = g[0] * qx + g[1] * qy + g[2];
  const double b = g[3] * qx + g[4] * qy + g[5];
  const double c = g[6] * qx + g[7] * qy + g[8];
  /* G (q, 1) = det (p, 1) / W, so the point is in front exactly when c has the sign of det */
  if (!((c > 0.0 && pj->det > 0.0) || (c < 0.0 && pj->det < 0.0))) {
    return 0;
  }
  *px = a / c;
  *py = b / c;
  *w = pj->det / c;
  return gmath_fabs(*px) <= 1.7976931348623157e308 && gmath_fabs(*py) <= 1.7976931348623157e308;
}

/** Whether the texel coordinates (@p u, @p v) are inside the sampling domain (IP12). */
static int in_domain(double u, double v) {
  return gmath_fabs(u) <= DOMAIN && gmath_fabs(v) <= DOMAIN;
}

/** PJ6: whether the Jacobian of the homography at the device point @p q (whose preimage has @p w) stretches every direction. */
static int stretches(const GSHCPU_Projective * pj, double qx, double qy, double w) {
  const double * p = pj->p;
  const double m[4] = {(p[0] - qx * p[6]) / w, (p[1] - qx * p[7]) / w, (p[3] - qy * p[6]) / w, (p[4] - qy * p[7]) / w};
  const double t[2] = {0.0, 0.0};
  GSHGEOM_Map map;
  return gshgeom_map_from_matrix(2, m, t, &map) == GSHGEOM_OK && gshgeom_map_stretches_every_direction(&map);
}

int gshcpu_render_projective_pixel(const GSHCPU_Projective * pj, const GSHCPU_Texture * t, uint32_t magnify, uint32_t minify, int64_t x,
    int64_t y, const double * poly, size_t n, uint64_t limit, uint64_t * cells, double out[4]) {
  *cells = 0;
  const double qx = gshcpu_render_i64_to_double(x) + 0.5;
  const double qy = gshcpu_render_i64_to_double(y) + 0.5;
  double px;
  double py;
  double w;
  if (!preimage(pj, qx, qy, &px, &py, &w)) {
    return 0; /* beyond the horizon of the plane: draws nothing (PJ6) */
  }
  if (!in_domain(px - t->x0, py - t->y0)) {
    return 0; /* past the sampling domain: draws nothing (PJ6) */
  }
  const uint32_t filter = stretches(pj, qx, qy, w) ? magnify : minify;
  if (filter != (uint32_t)GSHSCENE_IMAGE_FILTER_AREA) {
    if (out) {
      gshcpu_render_texture_point(t, filter, px - t->x0, py - t->y0, out);
    }
    return 1;
  }
  /* The image of the polygon cut by the pixel's square, then taken back through the inverse. */
  double a[2u * MAX_POLY];
  double b[2u * MAX_POLY];
  size_t m = clip_axis(poly, n, 0, gshcpu_render_i64_to_double(x), 1, a);
  if (m) {
    m = clip_axis(a, m, 0, gshcpu_render_i64_to_double(x) + 1.0, 0, b);
  }
  if (m) {
    m = clip_axis(b, m, 1, gshcpu_render_i64_to_double(y), 1, a);
  }
  if (m) {
    m = clip_axis(a, m, 1, gshcpu_render_i64_to_double(y) + 1.0, 0, b);
  }
  if (m < 3) {
    return 0; /* the square misses the image of the polygon */
  }
  for (size_t i = 0; i < m; i++) {
    double vx;
    double vy;
    double vw;
    if (!preimage(pj, b[2u * i], b[2u * i + 1u], &vx, &vy, &vw)) {
      return 0;
    }
    a[2u * i] = vx - t->x0;
    a[2u * i + 1u] = vy - t->y0;
    if (!in_domain(a[2u * i], a[2u * i + 1u])) {
      return 0;
    }
  }
  return area_mean(t, a, m, limit, cells, out);
}

size_t gshcpu_render_projective_image(const GSHCPU_Projective * pj, const double * poly, size_t n, double * out) {
  const double * p = pj->p;
  for (size_t i = 0; i < n; i++) {
    const double x = poly[2u * i];
    const double y = poly[2u * i + 1u];
    const double w = p[6] * x + p[7] * y + p[8];
    if (!(w > 0.0)) {
      return 0;
    }
    out[2u * i] = (p[0] * x + p[1] * y + p[2]) / w;
    out[2u * i + 1u] = (p[3] * x + p[4] * y + p[5]) / w;
    if (!(gmath_fabs(out[2u * i]) <= 1.7976931348623157e308) || !(gmath_fabs(out[2u * i + 1u]) <= 1.7976931348623157e308)) {
      return 0;
    }
  }
  return n;
}

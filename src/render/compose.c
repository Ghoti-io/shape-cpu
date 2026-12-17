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
 * The compositing primitives of S11 (render.h): the transfer functions (N2), the
 * conversion between spaces (N3), the operators and the one primitive `apply`
 * (N4, N5), the D8 weight, and the loads and stores of the four target formats.
 * Every value is a `double`; the power function is `math`'s; the only `float` is
 * the float store.
 */

#include <ghoti.io/shape-cpu/macros.h>

#include "render_internal.h"

#include <ghoti.io/math/basic.h>
#include <ghoti.io/math/elementary.h>

#include <string.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

/* --- N1: the saturation ------------------------------------------------------------- */

double gshcpu_render_saturate(double x) {
  return x > GSHSCENE_COLOR_SATURATION ? GSHSCENE_COLOR_SATURATION
      : x < -GSHSCENE_COLOR_SATURATION ? -GSHSCENE_COLOR_SATURATION : x;
}

double gshcpu_render_unpremultiply(double c, double a) {
  /* Past the bound the quotient is never formed, so no infinity is: 2^64 |a| is exact (a power-of-two scaling). */
  double mc = c < 0.0 ? -c : c;
  double ma = a < 0.0 ? -a : a;
  if (mc >= GSHSCENE_COLOR_SATURATION * ma) {
    return (c < 0.0) != (a < 0.0) ? -GSHSCENE_COLOR_SATURATION : GSHSCENE_COLOR_SATURATION;
  }
  return c / a;
}

/* --- N2: the transfer functions ----------------------------------------------------- */

/** sRGB: the encoded value below which the curve is linear. */
#define SRGB_DECODE_KNEE 0.04045
/** sRGB: the linear value below which the curve is linear. */
#define SRGB_ENCODE_KNEE 0.0031308
/** sRGB: the slope of the linear segment. */
#define SRGB_SLOPE 12.92
/** sRGB: the offset of the power segment. */
#define SRGB_OFFSET 0.055
/** sRGB: the scale of the power segment. */
#define SRGB_SCALE 1.055
/** sRGB: the exponent. */
#define SRGB_EXPONENT 2.4

/** N2: the sRGB decode at and above zero. */
static double srgb_decode(double x) {
  return x <= SRGB_DECODE_KNEE ? x / SRGB_SLOPE : gmath_pow((x + SRGB_OFFSET) / SRGB_SCALE, SRGB_EXPONENT);
}

/** N2: the sRGB encode at and above zero. */
static double srgb_encode(double y) {
  return y <= SRGB_ENCODE_KNEE ? y * SRGB_SLOPE : SRGB_SCALE * gmath_pow(y, 1.0 / SRGB_EXPONENT) - SRGB_OFFSET;
}

double gshcpu_render_decode(const GSHSCENE_Color_Space * space, double x) {
  if (space->transfer == GCOL_TRANSFER_LINEAR) {
    return x;
  }
  if (space->transfer == GCOL_TRANSFER_SRGB) {
    /* Odd about zero (N2). */
    return x < 0.0 ? -srgb_decode(-x) : srgb_decode(x);
  }
  /* A plain gamma, odd about zero: sign(x) |x|^g. */
  if (x == 0.0) {
    return 0.0;
  }
  return x < 0.0 ? -gmath_pow(-x, space->gamma) : gmath_pow(x, space->gamma);
}

double gshcpu_render_encode(const GSHSCENE_Color_Space * space, double y) {
  if (space->transfer == GCOL_TRANSFER_LINEAR) {
    return y;
  }
  if (space->transfer == GCOL_TRANSFER_SRGB) {
    return y < 0.0 ? -srgb_encode(-y) : srgb_encode(y);
  }
  if (y == 0.0) {
    return 0.0;
  }
  return y < 0.0 ? -gmath_pow(-y, 1.0 / space->gamma) : gmath_pow(y, 1.0 / space->gamma);
}

/* --- N3: the conversion ---------------------------------------------------------------- */

/** The white of every gamut, D65 (CIE xy). */
#define WHITE_X 0.3127
#define WHITE_Y 0.3290

/** N1: the chromaticities (x, y) of red, green and blue of a gamut. */
static void chromaticities(int primaries, double xy[3][2]) {
  static const double table[4][3][2] = {
      {{0.64, 0.33}, {0.30, 0.60}, {0.15, 0.06}},       /* sRGB */
      {{0.64, 0.33}, {0.21, 0.71}, {0.15, 0.06}},       /* Adobe RGB */
      {{0.680, 0.320}, {0.265, 0.690}, {0.150, 0.060}}, /* Display P3 */
      {{0.708, 0.292}, {0.170, 0.797}, {0.131, 0.046}}, /* BT.2020 */
  };
  int row = 0;
  switch (primaries) {
    case GCOL_PRIMARIES_ADOBE_RGB:
      row = 1;
      break;
    case GCOL_PRIMARIES_DISPLAY_P3:
      row = 2;
      break;
    case GCOL_PRIMARIES_BT2020:
      row = 3;
      break;
    default: /* sRGB; the contract admits no other gamut */
      row = 0;
      break;
  }
  memcpy(xy, table[row], sizeof table[row]);
}

static double det3(const GSHCPU_Mat3 * a) {
  const double (*m)[3] = a->m;
  return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
      m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

/** The inverse by the adjugate. */
static void inverse3(const GSHCPU_Mat3 * a, GSHCPU_Mat3 * out) {
  const double (*m)[3] = a->m;
  double d = det3(a);
  for (int i = 0; i < 3; i++) {
    for (int j = 0; j < 3; j++) {
      int r0 = (j + 1) % 3;
      int r1 = (j + 2) % 3;
      int c0 = (i + 1) % 3;
      int c1 = (i + 2) % 3;
      out->m[i][j] = (m[r0][c0] * m[r1][c1] - m[r0][c1] * m[r1][c0]) / d;
    }
  }
}

static void mul3(const GSHCPU_Mat3 * a, const double v[3], double out[3]) {
  double r[3];
  for (int i = 0; i < 3; i++) {
    r[i] = a->m[i][0] * v[0] + a->m[i][1] * v[1] + a->m[i][2] * v[2];
  }
  memcpy(out, r, sizeof r);
}

void gshcpu_render_rgb_to_xyz(int primaries, GSHCPU_Mat3 * out) {
  double xy[3][2];
  GSHCPU_Mat3 p;
  chromaticities(primaries, xy);
  for (int c = 0; c < 3; c++) {
    p.m[0][c] = xy[c][0] / xy[c][1];
    p.m[1][c] = 1.0;
    p.m[2][c] = (1.0 - xy[c][0] - xy[c][1]) / xy[c][1];
  }
  const double white[3] = {WHITE_X / WHITE_Y, 1.0, (1.0 - WHITE_X - WHITE_Y) / WHITE_Y};
  GSHCPU_Mat3 pi;
  double s[3];
  inverse3(&p, &pi);
  mul3(&pi, white, s);
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      out->m[r][c] = s[c] * p.m[r][c];
    }
  }
}

static int space_equal(const GSHSCENE_Color_Space * a, const GSHSCENE_Color_Space * b) {
  return a->primaries == b->primaries && a->transfer == b->transfer && a->gamma == b->gamma;
}

void gshcpu_render_convert_prepare(GSHCPU_Convert * c, const GSHSCENE_Color_Space * from, const GSHSCENE_Color_Space * to) {
  memset(c, 0, sizeof *c);
  c->from = *from;
  c->to = *to;
  c->same = space_equal(from, to);
  c->matrix = !c->same && from->primaries != to->primaries;
  if (c->matrix) {
    GSHCPU_Mat3 dest;
    gshcpu_render_rgb_to_xyz((int)from->primaries, &c->to_xyz);
    gshcpu_render_rgb_to_xyz((int)to->primaries, &dest);
    inverse3(&dest, &c->from_xyz);
  }
}

void gshcpu_render_convert_straight(const GSHCPU_Convert * c, const double in[3], double out[3]) {
  if (c->same) {
    /* Untouched, exactly (N3). */
    memmove(out, in, 3 * sizeof *in);
    return;
  }
  /* N1: saturated after each step, so that a power only ever takes a value of magnitude at most 2^64. */
  double lin[3];
  for (int i = 0; i < 3; i++) {
    lin[i] = gshcpu_render_saturate(gshcpu_render_decode(&c->from, in[i]));
  }
  if (c->matrix) {
    /* When only the transfers differ the two matrices cancel and are not applied (N3). */
    mul3(&c->to_xyz, lin, lin);
    mul3(&c->from_xyz, lin, lin);
    for (int i = 0; i < 3; i++) {
      lin[i] = gshcpu_render_saturate(lin[i]);
    }
  }
  for (int i = 0; i < 3; i++) {
    out[i] = gshcpu_render_saturate(gshcpu_render_encode(&c->to, lin[i]));
  }
}

void gshcpu_render_convert_premultiplied(const GSHCPU_Convert * c, const double in[4], double out[4]) {
  if (c->same) {
    memmove(out, in, 4 * sizeof *in);
    return;
  }
  double a = in[3];
  if (a == 0.0) {
    out[0] = out[1] = out[2] = out[3] = 0.0;
    return;
  }
  double straight[3] = {gshcpu_render_unpremultiply(in[0], a), gshcpu_render_unpremultiply(in[1], a),
      gshcpu_render_unpremultiply(in[2], a)};
  gshcpu_render_convert_straight(c, straight, straight);
  out[0] = straight[0] * a;
  out[1] = straight[1] * a;
  out[2] = straight[2] * a;
  out[3] = a;
}

/* --- B1 to B12: the blend modes, in S11's order of operations ------------------------------- */

/** B9: the magnitude past which dodge's and burn's quotients are not formed. */
#define QUOTIENT_CAP 0x1p66
/** B8: Lum's coefficients, the doubles nearest W3C's 0.3, 0.59 and 0.11. */
#define LUM_R 0.3
#define LUM_G 0.59
#define LUM_B 0.11

/** B9: @p n / @p d, taken as sign * 2^66 once |n| >= 2^66 |d| (@p d is not 0), so no infinity is formed. */
static double capped_quotient(double n, double d) {
  double mn = n < 0.0 ? -n : n;
  double md = d < 0.0 ? -d : d;
  if (mn >= QUOTIENT_CAP * md) {
    return (n < 0.0) != (d < 0.0) ? -QUOTIENT_CAP : QUOTIENT_CAP;
  }
  return n / d;
}

static double mix_screen(double b, double s) {
  return b + s - b * s;
}

static double mix_hard_light(double b, double s) {
  return s <= 0.5 ? b * (2.0 * s) : mix_screen(b, 2.0 * s - 1.0);
}

/** B7: one channel of a separable mode (W3C's, literally, on any real value). */
static double mix_separable(uint32_t op, double b, double s) {
  switch (op) {
    case GSHSCENE_COMPOSITE_MULTIPLY:
      return b * s;
    case GSHSCENE_COMPOSITE_SCREEN:
      return mix_screen(b, s);
    case GSHSCENE_COMPOSITE_OVERLAY:
      return mix_hard_light(s, b); /* hard-light with backdrop and source exchanged */
    case GSHSCENE_COMPOSITE_DARKEN:
      return b < s ? b : s;
    case GSHSCENE_COMPOSITE_LIGHTEN:
      return b > s ? b : s;
    case GSHSCENE_COMPOSITE_COLOR_DODGE: {
      if (b == 0.0) {
        return 0.0;
      }
      if (s == 1.0) {
        return 1.0;
      }
      double q = capped_quotient(b, 1.0 - s);
      return q < 1.0 ? q : 1.0; /* B10: a negative quotient is kept */
    }
    case GSHSCENE_COMPOSITE_COLOR_BURN: {
      if (b == 1.0) {
        return 1.0;
      }
      if (s == 0.0) {
        return 0.0;
      }
      double q = capped_quotient(1.0 - b, s);
      return 1.0 - (q < 1.0 ? q : 1.0);
    }
    case GSHSCENE_COMPOSITE_HARD_LIGHT:
      return mix_hard_light(b, s);
    case GSHSCENE_COMPOSITE_SOFT_LIGHT: {
      if (s <= 0.5) {
        return b - (1.0 - 2.0 * s) * b * (1.0 - b);
      }
      /* B10: the root only where b > 1/4, so its argument is positive; the polynomial for every other b. */
      double d = b <= 0.25 ? ((16.0 * b - 12.0) * b + 4.0) * b : gmath_sqrt(b);
      return b + (2.0 * s - 1.0) * (d - b);
    }
    case GSHSCENE_COMPOSITE_DIFFERENCE:
      return b - s < 0.0 ? s - b : b - s;
    default: /* GSHSCENE_COMPOSITE_EXCLUSION: the callers pass only separable modes */
      return b + s - 2.0 * b * s;
  }
}

static double lum(const double c[3]) {
  return LUM_R * c[0] + LUM_G * c[1] + LUM_B * c[2];
}

/**
 * B8: L, n and x read once, on entry.  The offsets `C - L` and the denominators `L - n` and `x - L` are formed from
 * the differences `C - n` (B10): `L - n` is `Lum(C - n)`, a sum of terms that are not negative, so it is positive
 * whenever the components are not all equal, where `lum(c) - n` can round to 0 (and the step to 0 / 0).  A step is
 * taken only when its denominator is positive, which also leaves an all-equal triple alone (B10's 0/0 form).
 */
static void clip_color(double c[3]) {
  double l = lum(c);
  double n = c[0] < c[1] ? c[0] : c[1];
  n = c[2] < n ? c[2] : n;
  double x = c[0] > c[1] ? c[0] : c[1];
  x = c[2] > x ? c[2] : x;
  if (!(n < 0.0) && !(x > 1.0)) {
    return;
  }
  double d[3] = {c[0] - n, c[1] - n, c[2] - n};
  double ln = lum(d);    /* L - n */
  double xl = x - n - ln; /* x - L */
  double t[3] = {d[0] - ln, d[1] - ln, d[2] - ln}; /* C - L */
  int moved = 0;
  if (n < 0.0 && ln > 0.0) {
    for (int i = 0; i < 3; i++) {
      t[i] = t[i] * l / ln;
    }
    moved = 1;
  }
  if (x > 1.0 && xl > 0.0) {
    for (int i = 0; i < 3; i++) {
      t[i] = t[i] * (1.0 - l) / xl;
    }
    moved = 1;
  }
  if (moved) {
    for (int i = 0; i < 3; i++) {
      c[i] = l + t[i];
    }
  }
}

static void set_lum(double c[3], double l) {
  double d = l - lum(c);
  for (int i = 0; i < 3; i++) {
    c[i] += d;
  }
  clip_color(c);
}

static double sat_of(const double c[3]) {
  double n = c[0] < c[1] ? c[0] : c[1];
  double x = c[0] > c[1] ? c[0] : c[1];
  return (c[2] > x ? c[2] : x) - (c[2] < n ? c[2] : n);
}

/** B8: the components holding the smallest, middle and largest values; how ties are named changes nothing. */
static void set_sat(double c[3], double s) {
  int i0 = 0, i1 = 1, i2 = 2, t;
  if (c[i0] > c[i1]) {
    t = i0;
    i0 = i1;
    i1 = t;
  }
  if (c[i1] > c[i2]) {
    t = i1;
    i1 = i2;
    i2 = t;
  }
  if (c[i0] > c[i1]) {
    t = i0;
    i0 = i1;
    i1 = t;
  }
  double out[3] = {0.0, 0.0, 0.0};
  if (c[i2] > c[i0]) {
    out[i1] = (c[i1] - c[i0]) * s / (c[i2] - c[i0]);
    out[i2] = s;
  }
  memcpy(c, out, sizeof out);
}

static inline __attribute__((always_inline)) int is_blend(uint32_t op) {
  return op >= GSHSCENE_COMPOSITE_SCREEN && op <= GSHSCENE_COMPOSITE_LUMINOSITY;
}

int gshcpu_render_blends(uint32_t op) {
  return is_blend(op);
}

void gshcpu_render_mix(uint32_t op, const double cb[3], const double cs[3], double out[3]) {
  double c[3];
  switch (op) {
    case GSHSCENE_COMPOSITE_HUE:
      memcpy(c, cs, sizeof c);
      set_sat(c, sat_of(cb));
      set_lum(c, lum(cb));
      break;
    case GSHSCENE_COMPOSITE_SATURATION:
      memcpy(c, cb, sizeof c);
      set_sat(c, sat_of(cs));
      set_lum(c, lum(cb));
      break;
    case GSHSCENE_COMPOSITE_COLOR:
      memcpy(c, cs, sizeof c);
      set_lum(c, lum(cb));
      break;
    case GSHSCENE_COMPOSITE_LUMINOSITY:
      memcpy(c, cb, sizeof c);
      set_lum(c, lum(cs));
      break;
    default:
      for (int i = 0; i < 3; i++) {
        c[i] = mix_separable(op, cb[i], cs[i]);
      }
      break;
  }
  for (int i = 0; i < 3; i++) {
    out[i] = gshcpu_render_saturate(c[i]); /* B9 */
  }
}

/** B2: op_X(S, D) on premultiplied values: `cs (1 - Ab) + cb (1 - As) + As Ab sat(B(Cb, Cs))`, source-over's alpha. */
static void blend(uint32_t op, const double s[4], const double d[4], double o[4]) {
  const double sa = s[3];
  const double da = d[3];
  double b[3] = {0.0, 0.0, 0.0};
  if (sa * da != 0.0) {
    double cs[3];
    double cb[3];
    for (int i = 0; i < 3; i++) {
      cs[i] = gshcpu_render_unpremultiply(s[i], sa); /* N1: saturated, never formed past it */
      cb[i] = gshcpu_render_unpremultiply(d[i], da);
    }
    gshcpu_render_mix(op, cb, cs, b);
  }
  for (int i = 0; i < 3; i++) {
    o[i] = s[i] * (1.0 - da) + d[i] * (1.0 - sa) + sa * da * b[i];
  }
  o[3] = sa + da * (1.0 - sa);
}

/* --- N4, N5: the operators and apply ---------------------------------------------------- */

int gshcpu_render_bounded(uint32_t op) {
  switch (op) {
    case GSHSCENE_COMPOSITE_DEST:
    case GSHSCENE_COMPOSITE_SRC_OVER:
    case GSHSCENE_COMPOSITE_DEST_OVER:
    case GSHSCENE_COMPOSITE_DEST_OUT:
    case GSHSCENE_COMPOSITE_SRC_ATOP:
    case GSHSCENE_COMPOSITE_XOR:
    case GSHSCENE_COMPOSITE_PLUS:
    /* B3: every blend mode is bounded. */
    case GSHSCENE_COMPOSITE_SCREEN:
    case GSHSCENE_COMPOSITE_OVERLAY:
    case GSHSCENE_COMPOSITE_DARKEN:
    case GSHSCENE_COMPOSITE_LIGHTEN:
    case GSHSCENE_COMPOSITE_COLOR_DODGE:
    case GSHSCENE_COMPOSITE_COLOR_BURN:
    case GSHSCENE_COMPOSITE_HARD_LIGHT:
    case GSHSCENE_COMPOSITE_SOFT_LIGHT:
    case GSHSCENE_COMPOSITE_DIFFERENCE:
    case GSHSCENE_COMPOSITE_EXCLUSION:
    case GSHSCENE_COMPOSITE_MULTIPLY:
    case GSHSCENE_COMPOSITE_HUE:
    case GSHSCENE_COMPOSITE_SATURATION:
    case GSHSCENE_COMPOSITE_COLOR:
    case GSHSCENE_COMPOSITE_LUMINOSITY:
      return 1;
    default:
      return 0;
  }
}

/**
 * N4: the factors of a Porter-Duff operator, `op(S, D) = fa S + fb D` componentwise.  @return 1 for an operator of the
 * family; 2 for ::GSHSCENE_COMPOSITE_PLUS, which has none (it adds and clamps); 0 for any other.  Used by both composites, the
 * plain step (`apply_core`) and the general layers' (KC4), so that the factors are written once.
 */
static inline __attribute__((always_inline)) int pd_factors(uint32_t op, double sa, double da, double * fa, double * fb) {
  *fa = 0.0;
  *fb = 0.0;
  switch (op) {
    case GSHSCENE_COMPOSITE_CLEAR:
      return 1;
    case GSHSCENE_COMPOSITE_SRC:
      *fa = 1.0;
      return 1;
    case GSHSCENE_COMPOSITE_DEST:
      *fb = 1.0;
      return 1;
    case GSHSCENE_COMPOSITE_SRC_OVER:
      *fa = 1.0;
      *fb = 1.0 - sa;
      return 1;
    case GSHSCENE_COMPOSITE_DEST_OVER:
      *fa = 1.0 - da;
      *fb = 1.0;
      return 1;
    case GSHSCENE_COMPOSITE_SRC_IN:
      *fa = da;
      return 1;
    case GSHSCENE_COMPOSITE_DEST_IN:
      *fb = sa;
      return 1;
    case GSHSCENE_COMPOSITE_SRC_OUT:
      *fa = 1.0 - da;
      return 1;
    case GSHSCENE_COMPOSITE_DEST_OUT:
      *fb = 1.0 - sa;
      return 1;
    case GSHSCENE_COMPOSITE_SRC_ATOP:
      *fa = da;
      *fb = 1.0 - sa;
      return 1;
    case GSHSCENE_COMPOSITE_DEST_ATOP:
      *fa = 1.0 - da;
      *fb = sa;
      return 1;
    case GSHSCENE_COMPOSITE_XOR:
      *fa = 1.0 - da;
      *fb = 1.0 - sa;
      return 1;
    case GSHSCENE_COMPOSITE_PLUS:
      return 2;
    default:
      return 0;
  }
}

static inline __attribute__((always_inline)) int apply_core(double d[4], const double s[4], double m, uint32_t op) {
  const double sa = s[3];
  const double da = d[3];
  double fa = 0.0;
  double fb = 0.0;
  double o[4];
  if (is_blend(op)) {
    /* B2, inside N5's apply unchanged. */
    blend(op, s, d, o);
    for (int i = 0; i < 4; i++) {
      d[i] = gshcpu_render_saturate((1.0 - m) * d[i] + m * o[i]); /* N1 */
    }
    return 1;
  }
  const int family = pd_factors(op, sa, da, &fa, &fb);
  if (!family) {
    /* No silent default: an operator this does not know is never drawn as another (it would be CLEAR).  The caps
     * claim exactly the operators named above, so the planning pass refuses every other before a render reaches
     * here; the caller fails the render if one does. */
    return 0;
  }
  for (int i = 0; i < 4; i++) {
    if (family == 2) {
      double sum = s[i] + d[i];
      o[i] = sum < 1.0 ? sum : 1.0;
    } else {
      o[i] = fa * s[i] + fb * d[i];
    }
  }
  for (int i = 0; i < 4; i++) {
    d[i] = gshcpu_render_saturate((1.0 - m) * d[i] + m * o[i]); /* N1 */
  }
  return 1;
}

int gshcpu_render_apply(double d[4], const double s[4], double m, uint32_t op) {
  return apply_core(d, s, m, op);
}

void gshcpu_render_composite_row(uint32_t op, double opacity, const double * src, double * dst, size_t n, uint8_t * touched) {
  const int bounded = gshcpu_render_bounded(op);
  /* One loop for each operator, its constant folded into the body: the same operations, in the same order, as apply. */
#define ROW_CASE(OP) \
  case OP: \
    for (size_t i = 0; i < n; i++) { \
      double s[4]; \
      for (int k = 0; k < 4; k++) { \
        s[k] = opacity * src[4u * i + (size_t)k]; \
      } \
      if (bounded && s[0] == 0.0 && s[1] == 0.0 && s[2] == 0.0 && s[3] == 0.0) { \
        continue; \
      } \
      (void)apply_core(&dst[4u * i], s, 1.0, OP); \
      if (touched) { \
        touched[i] = 1; \
      } \
    } \
    return;
  switch (op) {
    ROW_CASE(GSHSCENE_COMPOSITE_SRC_OVER)
    ROW_CASE(GSHSCENE_COMPOSITE_SCREEN)
    ROW_CASE(GSHSCENE_COMPOSITE_OVERLAY)
    ROW_CASE(GSHSCENE_COMPOSITE_DARKEN)
    ROW_CASE(GSHSCENE_COMPOSITE_LIGHTEN)
    ROW_CASE(GSHSCENE_COMPOSITE_COLOR_DODGE)
    ROW_CASE(GSHSCENE_COMPOSITE_COLOR_BURN)
    ROW_CASE(GSHSCENE_COMPOSITE_HARD_LIGHT)
    ROW_CASE(GSHSCENE_COMPOSITE_SOFT_LIGHT)
    ROW_CASE(GSHSCENE_COMPOSITE_DIFFERENCE)
    ROW_CASE(GSHSCENE_COMPOSITE_EXCLUSION)
    ROW_CASE(GSHSCENE_COMPOSITE_MULTIPLY)
    default:
      for (size_t i = 0; i < n; i++) {
        double s[4];
        for (int k = 0; k < 4; k++) {
          s[k] = opacity * src[4u * i + (size_t)k];
        }
        if (bounded && s[0] == 0.0 && s[1] == 0.0 && s[2] == 0.0 && s[3] == 0.0) {
          continue;
        }
        (void)apply_core(&dst[4u * i], s, 1.0, op);
        if (touched) {
          touched[i] = 1;
        }
      }
      return;
  }
#undef ROW_CASE
}

/* --- D8: the weight under a clip ------------------------------------------------------------- */

uint32_t gshcpu_render_weigh(uint32_t m8, uint32_t c8) {
  return (m8 * c8 + 127u) / 255u;
}

/* --- the stores and loads --------------------------------------------------------------------- */

uint8_t gshcpu_render_store8(double v) {
  double t = v * 255.0;
  if (!(t > 0.0)) {
    return 0; /* below zero, and a NaN, are 0 */
  }
  if (t >= 255.0) {
    return 255;
  }
  /* floor(t + 1/2) without adding: t is in (0, 255), so the conversion is exact and is the floor, and t - n is
   * exact too.  A 32-bit conversion, never a 64-bit one (AD-17: i686 would use the x87 stack for that). */
  int32_t n = (int32_t)t;
  double fraction = t - (double)n;
  return (uint8_t)(n + (fraction >= 0.5 ? 1 : 0));
}

float gshcpu_render_store_float(double v) {
  return (float)v;
}

size_t gshcpu_render_pixel_bytes(GSHCPU_Format format) {
  return format == GSHCPU_FORMAT_RGBAF32_STRAIGHT || format == GSHCPU_FORMAT_RGBAF32_PREMULTIPLIED ? 16u : 4u;
}

static int premultiplied(GSHCPU_Format format) {
  return format == GSHCPU_FORMAT_RGBA8_PREMULTIPLIED || format == GSHCPU_FORMAT_RGBAF32_PREMULTIPLIED;
}

/** `level / 255.0` for each of the 256 levels: the doubles the division gives, without it. */
const double gshcpu_k_level[256] = {
    0/255.0, 1/255.0, 2/255.0, 3/255.0, 4/255.0, 5/255.0, 6/255.0, 7/255.0,
    8/255.0, 9/255.0, 10/255.0, 11/255.0, 12/255.0, 13/255.0, 14/255.0, 15/255.0,
    16/255.0, 17/255.0, 18/255.0, 19/255.0, 20/255.0, 21/255.0, 22/255.0, 23/255.0,
    24/255.0, 25/255.0, 26/255.0, 27/255.0, 28/255.0, 29/255.0, 30/255.0, 31/255.0,
    32/255.0, 33/255.0, 34/255.0, 35/255.0, 36/255.0, 37/255.0, 38/255.0, 39/255.0,
    40/255.0, 41/255.0, 42/255.0, 43/255.0, 44/255.0, 45/255.0, 46/255.0, 47/255.0,
    48/255.0, 49/255.0, 50/255.0, 51/255.0, 52/255.0, 53/255.0, 54/255.0, 55/255.0,
    56/255.0, 57/255.0, 58/255.0, 59/255.0, 60/255.0, 61/255.0, 62/255.0, 63/255.0,
    64/255.0, 65/255.0, 66/255.0, 67/255.0, 68/255.0, 69/255.0, 70/255.0, 71/255.0,
    72/255.0, 73/255.0, 74/255.0, 75/255.0, 76/255.0, 77/255.0, 78/255.0, 79/255.0,
    80/255.0, 81/255.0, 82/255.0, 83/255.0, 84/255.0, 85/255.0, 86/255.0, 87/255.0,
    88/255.0, 89/255.0, 90/255.0, 91/255.0, 92/255.0, 93/255.0, 94/255.0, 95/255.0,
    96/255.0, 97/255.0, 98/255.0, 99/255.0, 100/255.0, 101/255.0, 102/255.0, 103/255.0,
    104/255.0, 105/255.0, 106/255.0, 107/255.0, 108/255.0, 109/255.0, 110/255.0, 111/255.0,
    112/255.0, 113/255.0, 114/255.0, 115/255.0, 116/255.0, 117/255.0, 118/255.0, 119/255.0,
    120/255.0, 121/255.0, 122/255.0, 123/255.0, 124/255.0, 125/255.0, 126/255.0, 127/255.0,
    128/255.0, 129/255.0, 130/255.0, 131/255.0, 132/255.0, 133/255.0, 134/255.0, 135/255.0,
    136/255.0, 137/255.0, 138/255.0, 139/255.0, 140/255.0, 141/255.0, 142/255.0, 143/255.0,
    144/255.0, 145/255.0, 146/255.0, 147/255.0, 148/255.0, 149/255.0, 150/255.0, 151/255.0,
    152/255.0, 153/255.0, 154/255.0, 155/255.0, 156/255.0, 157/255.0, 158/255.0, 159/255.0,
    160/255.0, 161/255.0, 162/255.0, 163/255.0, 164/255.0, 165/255.0, 166/255.0, 167/255.0,
    168/255.0, 169/255.0, 170/255.0, 171/255.0, 172/255.0, 173/255.0, 174/255.0, 175/255.0,
    176/255.0, 177/255.0, 178/255.0, 179/255.0, 180/255.0, 181/255.0, 182/255.0, 183/255.0,
    184/255.0, 185/255.0, 186/255.0, 187/255.0, 188/255.0, 189/255.0, 190/255.0, 191/255.0,
    192/255.0, 193/255.0, 194/255.0, 195/255.0, 196/255.0, 197/255.0, 198/255.0, 199/255.0,
    200/255.0, 201/255.0, 202/255.0, 203/255.0, 204/255.0, 205/255.0, 206/255.0, 207/255.0,
    208/255.0, 209/255.0, 210/255.0, 211/255.0, 212/255.0, 213/255.0, 214/255.0, 215/255.0,
    216/255.0, 217/255.0, 218/255.0, 219/255.0, 220/255.0, 221/255.0, 222/255.0, 223/255.0,
    224/255.0, 225/255.0, 226/255.0, 227/255.0, 228/255.0, 229/255.0, 230/255.0, 231/255.0,
    232/255.0, 233/255.0, 234/255.0, 235/255.0, 236/255.0, 237/255.0, 238/255.0, 239/255.0,
    240/255.0, 241/255.0, 242/255.0, 243/255.0, 244/255.0, 245/255.0, 246/255.0, 247/255.0,
    248/255.0, 249/255.0, 250/255.0, 251/255.0, 252/255.0, 253/255.0, 254/255.0, 255/255.0,
};

void gshcpu_render_load(GSHCPU_Format format, const unsigned char * row, size_t x, double out[4]) {
  if (gshcpu_render_pixel_bytes(format) == 4u) {
    const unsigned char * p = row + x * 4u;
    const double a = gshcpu_k_level[p[3]];
    if (premultiplied(format)) {
      out[0] = gshcpu_k_level[p[0]];
      out[1] = gshcpu_k_level[p[1]];
      out[2] = gshcpu_k_level[p[2]];
    } else {
      out[0] = gshcpu_k_level[p[0]] * a;
      out[1] = gshcpu_k_level[p[1]] * a;
      out[2] = gshcpu_k_level[p[2]] * a;
    }
    out[3] = a;
    return;
  }
  float f[4];
  memcpy(f, row + x * 16u, sizeof f);
  double v[4];
  for (int i = 0; i < 4; i++) {
    v[i] = (double)f[i];
  }
  if (!premultiplied(format)) {
    for (int i = 0; i < 3; i++) {
      v[i] = v[i] * v[3];
    }
  }
  memcpy(out, v, sizeof v);
}

void gshcpu_render_store(GSHCPU_Format format, unsigned char * row, size_t x, const double v[4]) {
  double w[4];
  memcpy(w, v, sizeof w);
  if (!premultiplied(format)) {
    if (w[3] == 1.0) {
      /* An opaque pixel (the usual one): c / 1 is c, so the quotient is not formed; only the saturation of unpremultiply stays. */
      for (int i = 0; i < 3; i++) {
        const double mc = w[i] < 0.0 ? -w[i] : w[i];
        if (mc >= GSHSCENE_COLOR_SATURATION) {
          w[i] = w[i] < 0.0 ? -GSHSCENE_COLOR_SATURATION : GSHSCENE_COLOR_SATURATION;
        }
      }
    } else {
      for (int i = 0; i < 3; i++) {
        w[i] = w[3] == 0.0 ? 0.0 : gshcpu_render_unpremultiply(w[i], w[3]); /* N1 */
      }
    }
  }
  if (gshcpu_render_pixel_bytes(format) == 4u) {
    unsigned char * p = row + x * 4u;
#if defined(__SSE2__)
    /* gshcpu_render_store8's arithmetic on four lanes: v * 255, a NaN or a value below zero to 0 and one past 255 to 255 (max and min
     * return their second operand for a NaN, which is the zero), the 32-bit truncation, and one more where the fraction is at least
     * a half.  Every step is the scalar's, so the byte is the same one. */
    const __m128d k = _mm_set1_pd(255.0);
    const __m128d zero = _mm_setzero_pd();
    const __m128d half = _mm_set1_pd(0.5);
    __m128d t01 = _mm_min_pd(_mm_max_pd(_mm_mul_pd(_mm_loadu_pd(&w[0]), k), zero), k);
    __m128d t23 = _mm_min_pd(_mm_max_pd(_mm_mul_pd(_mm_loadu_pd(&w[2]), k), zero), k);
    const __m128i n = _mm_unpacklo_epi64(_mm_cvttpd_epi32(t01), _mm_cvttpd_epi32(t23));
    const __m128d ge01 = _mm_cmpge_pd(_mm_sub_pd(t01, _mm_cvtepi32_pd(_mm_cvttpd_epi32(t01))), half);
    const __m128d ge23 = _mm_cmpge_pd(_mm_sub_pd(t23, _mm_cvtepi32_pd(_mm_cvttpd_epi32(t23))), half);
    const __m128i up = _mm_castps_si128(_mm_shuffle_ps(_mm_castpd_ps(ge01), _mm_castpd_ps(ge23), _MM_SHUFFLE(2, 0, 2, 0)));
    const __m128i r = _mm_sub_epi32(n, up); /* a mask is -1 */
    const __m128i b16 = _mm_packs_epi32(r, r);
    const uint32_t out = (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(b16, b16));
    memcpy(p, &out, 4);
#else
    for (int i = 0; i < 4; i++) {
      p[i] = gshcpu_render_store8(w[i]);
    }
#endif
  } else {
    float f[4];
    for (int i = 0; i < 4; i++) {
      f[i] = gshcpu_render_store_float(w[i]);
    }
    memcpy(row + x * 16u, f, sizeof f);
  }
}

/* --- KC4: the element step of a general layer ------------------------------------------------------ */

int gshcpu_render_pdf_operator(uint32_t op) {
  return op == GSHSCENE_COMPOSITE_SRC_OVER || is_blend(op);
}

int gshcpu_render_element(double l[4], const double bk[4], const double s[4], double m, double shape, uint32_t op) {
  double b[4];
  memcpy(b, bk, sizeof b); /* the backdrop may be the layer itself */
  if (gshcpu_render_pdf_operator(op)) {
    /* `op_X(m S, Bk)` is B2's operator, which apply makes of the weight and the source (B4); the layer then keeps what the
     * element's shape leaves of what it holds beyond its backdrop: with Bk = L the difference is exactly 0 and the step is
     * apply's, bit for bit. */
    double t[4];
    memcpy(t, b, sizeof t);
    if (!apply_core(t, s, m, op)) {
      return 0;
    }
    const double keep = 1.0 - shape;
    for (int i = 0; i < 4; i++) {
      l[i] = gshcpu_render_saturate(keep * (l[i] - b[i]) + t[i]);
    }
    return 1;
  }
  /* Every other operator: `(1 - f) L + f op(S, Bk)` with S the opacity source alone. */
  double fa;
  double fb;
  const int family = pd_factors(op, s[3], b[3], &fa, &fb);
  if (!family) {
    return 0;
  }
  const double keep = 1.0 - m;
  for (int i = 0; i < 4; i++) {
    double o;
    if (family == 2) {
      const double sum = s[i] + b[i];
      o = sum < 1.0 ? sum : 1.0;
    } else {
      o = fa * s[i] + fb * b[i];
    }
    l[i] = gshcpu_render_saturate(keep * l[i] + m * o);
  }
  return 1;
}

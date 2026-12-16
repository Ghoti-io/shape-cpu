#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Shape CPU.
#
# Ghoti.io Shape CPU is free software: you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 3 as
# published by the Free Software Foundation.
"""Generate tests/projective_vectors.h: the source of a device pixel of a planar projective item (shape-scene's PJ5 and PJ6).

An oracle that shares nothing with the C: every number is an exact rational (Python's ``Fraction``, built from the doubles' exact
values), so there is no rounding to disagree about.  For a pixel with center q, the preimage point is ``G (q, 1) / c`` with ``G`` the
adjugate of the 3 by 3 ``P``; the filter is IP7's, chosen by PJ6's rule (the smallest singular value of the Jacobian of ``P`` at that point
exceeds 1, decided exactly by the positive definiteness of ``J^T J - I``); ``AREA`` is the exact mean of the edge-repeated texel grid over the
preimage of the pixel's square cut by the image of the polygon, by clipping to every cell.  Only the final value is rounded, to a double.

A pixel whose answer the double arithmetic of the C could put on the other side of a discontinuity (``NEAREST``'s texel boundary, the
Jacobian's threshold, the horizon, the polygon's edge) is left out unless the case is exact by construction (its entries are small dyadic
rationals, which both sides compute without rounding); the list says which were left out so that a case cannot go quietly thin.

    python3 tools/gen-projective-vectors.py > tests/projective_vectors.h
"""

import sys
from fractions import Fraction as Fr

DOMAIN = Fr(2 ** 32)
FILTERS = {"NEAREST": 0, "LINEAR": 1, "CUBIC": 2, "AREA": 3}


def adjugate(p):
    p = [Fr(v) for v in p]
    g = [
        p[4] * p[8] - p[5] * p[7], p[2] * p[7] - p[1] * p[8], p[1] * p[5] - p[2] * p[4],
        p[5] * p[6] - p[3] * p[8], p[0] * p[8] - p[2] * p[6], p[2] * p[3] - p[0] * p[5],
        p[3] * p[7] - p[4] * p[6], p[1] * p[6] - p[0] * p[7], p[0] * p[4] - p[1] * p[3],
    ]
    det = p[0] * g[0] + p[1] * g[3] + p[2] * g[6]
    return g, det


def preimage(p, q):
    """The picture-space point under P^-1 of the device point q (exact), and W there; None where it is not in front."""
    g, det = adjugate(p)
    a = g[0] * q[0] + g[1] * q[1] + g[2]
    b = g[3] * q[0] + g[4] * q[1] + g[5]
    c = g[6] * q[0] + g[7] * q[1] + g[8]
    if c == 0 or (c > 0) != (det > 0):
        return None
    return (a / c, b / c), det / c


def image(p, pt):
    p = [Fr(v) for v in p]
    w = p[6] * pt[0] + p[7] * pt[1] + p[8]
    return ((p[0] * pt[0] + p[1] * pt[1] + p[2]) / w, (p[3] * pt[0] + p[4] * pt[1] + p[5]) / w)


def stretches(p, q, w):
    """Whether the Jacobian of the map at the device point q (W = w) has its smallest singular value above 1."""
    p = [Fr(v) for v in p]
    j = [(p[0] - q[0] * p[6]) / w, (p[1] - q[0] * p[7]) / w, (p[3] - q[1] * p[6]) / w, (p[4] - q[1] * p[7]) / w]
    a = j[0] * j[0] + j[2] * j[2]
    b = j[0] * j[1] + j[2] * j[3]
    c = j[1] * j[1] + j[3] * j[3]
    # J^T J - I positive definite
    return a - 1 > 0 and (a - 1) * (c - 1) - b * b > 0


def margin_ok(p, q, w):
    """Whether the threshold decision is not within 2^-30 of the boundary (the C's doubles could land on the other side)."""
    p = [Fr(v) for v in p]
    j = [(p[0] - q[0] * p[6]) / w, (p[1] - q[0] * p[7]) / w, (p[3] - q[1] * p[6]) / w, (p[4] - q[1] * p[7]) / w]
    a = j[0] * j[0] + j[2] * j[2]
    b = j[0] * j[1] + j[2] * j[3]
    c = j[1] * j[1] + j[3] * j[3]
    eps = Fr(1, 1 << 30)
    d = (a - 1) * (c - 1) - b * b
    return abs(a - 1) > eps and abs(c - 1) > eps and abs(d) > eps or (a == 1 and c == 1 and b == 0)


def kernel(d):
    if d < 1:
        return (21 * d ** 3 - 36 * d ** 2 + 16) / 18
    return (-7 * d ** 3 + 36 * d ** 2 - 60 * d + 32) / 18


def floor_fr(x):
    return x.numerator // x.denominator


def texel(tex, w, h, i, j):
    i = min(max(i, 0), w - 1)
    j = min(max(j, 0), h - 1)
    return tex[j * w + i]


def point_sample(tex, w, h, filt, u, v):
    if filt == "NEAREST":
        return [Fr(c) for c in texel(tex, w, h, floor_fr(u), floor_fr(v))]
    n = 2 if filt == "LINEAR" else 4
    first = 0 if filt == "LINEAR" else -1

    def taps(c):
        s = c - Fr(1, 2)
        i = floor_fr(s)
        f = s - i
        if filt == "LINEAR":
            return i, [1 - f, f]
        return i, [kernel(f + 1), kernel(f), kernel(1 - f), kernel(2 - f)]

    i0, wx = taps(u)
    j0, wy = taps(v)
    out = [Fr(0)] * 4
    lo = [None] * 4
    hi = [None] * 4
    for b in range(n):
        for a in range(n):
            t = texel(tex, w, h, i0 + first + a, j0 + first + b)
            for c in range(4):
                out[c] += wy[b] * wx[a] * Fr(t[c])
                lo[c] = Fr(t[c]) if lo[c] is None or Fr(t[c]) < lo[c] else lo[c]
                hi[c] = Fr(t[c]) if hi[c] is None or Fr(t[c]) > hi[c] else hi[c]
    return [min(max(out[c], lo[c]), hi[c]) for c in range(4)]


def clip(poly, axis, bound, keep_high):
    """Sutherland-Hodgman against axis-aligned half-plane (exact)."""
    out = []
    n = len(poly)
    for i in range(n):
        a = poly[i]
        b = poly[(i + 1) % n]
        da = (a[axis] - bound) if keep_high else (bound - a[axis])
        db = (b[axis] - bound) if keep_high else (bound - b[axis])
        if da >= 0:
            out.append(a)
        if (da > 0 and db < 0) or (da < 0 and db > 0):
            t = da / (da - db)
            pt = (a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1]))
            pt = (bound, pt[1]) if axis == 0 else (pt[0], bound)
            out.append(pt)
    return out


def area(poly):
    s = Fr(0)
    n = len(poly)
    for i in range(n):
        a = poly[i]
        b = poly[(i + 1) % n]
        s += a[0] * b[1] - a[1] * b[0]
    return abs(s) / 2


def area_mean(tex, w, h, region):
    total = Fr(0)
    acc = [Fr(0)] * 4
    xs = [p[0] for p in region]
    ys = [p[1] for p in region]
    ci0 = min(max(floor_fr(min(xs)), 0), w - 1)
    ci1 = min(max(floor_fr(max(xs)), 0), w - 1)
    cj0 = min(max(floor_fr(min(ys)), 0), h - 1)
    cj1 = min(max(floor_fr(max(ys)), 0), h - 1)
    for j in range(cj0, cj1 + 1):
        row = region
        if j > 0:
            row = clip(row, 1, Fr(j), True)
        if row and j < h - 1:
            row = clip(row, 1, Fr(j + 1), False)
        if len(row) < 3:
            continue
        for i in range(ci0, ci1 + 1):
            cell = row
            if i > 0:
                cell = clip(cell, 0, Fr(i), True)
            if cell and i < w - 1:
                cell = clip(cell, 0, Fr(i + 1), False)
            if len(cell) < 3:
                continue
            a = area(cell)
            if a <= 0:
                continue
            t = texel(tex, w, h, i, j)
            for c in range(4):
                acc[c] += a * Fr(t[c])
            total += a
    if total <= 0:
        return None
    return [a / total for a in acc]


def pixel(case, x, y):
    """The expected source of pixel (x, y): a list of four Fractions, or None (draws nothing), or 'skip' (not decidable in doubles)."""
    p, tex, w, h, x0, y0 = case["p"], case["tex"], case["w"], case["h"], case["x0"], case["y0"]
    q = (Fr(x) + Fr(1, 2), Fr(y) + Fr(1, 2))
    pre = preimage(p, q)
    if pre is None:
        return None
    (px, py), wv = pre
    if not case["exact"] and not margin_ok(p, q, wv):
        return "skip"
    filt = case["mag"] if stretches(p, q, wv) else case["min"]
    u, v = px - x0, py - y0
    if abs(u) > DOMAIN or abs(v) > DOMAIN:
        return None
    if filt != "AREA":
        if filt == "NEAREST" and not case["exact"]:
            if min(abs(u - round(u)), abs(v - round(v))) < Fr(1, 1 << 30):
                return "skip"
        return point_sample(tex, w, h, filt, u, v)
    poly = [image(p, pt) for pt in case["poly"]]
    sq = poly
    sq = clip(sq, 0, Fr(x), True)
    sq = clip(sq, 0, Fr(x + 1), False) if sq else sq
    sq = clip(sq, 1, Fr(y), True) if sq else sq
    sq = clip(sq, 1, Fr(y + 1), False) if sq else sq
    if len(sq) < 3 or area(sq) == 0:
        return None
    region = []
    for pt in sq:
        r = preimage(p, pt)
        if r is None:
            return None
        region.append((r[0][0] - x0, r[0][1] - y0))
        if abs(region[-1][0]) > DOMAIN or abs(region[-1][1]) > DOMAIN:
            return None
    return area_mean(tex, w, h, region)


def hexf(x):
    return float(x).hex()


def cpp_case(name, case, pixels):
    out = []
    for (x, y) in pixels:
        r = pixel(case, x, y)
        if r == "skip":
            continue
        if r is None:
            out.append("{%d, %d, 0, {0, 0, 0, 0}}" % (x, y))
        else:
            out.append("{%d, %d, 1, {%s}}" % (x, y, ", ".join(hexf(c) for c in r)))
    s = '  {"%s", %d, %d, %s, %s,\n   {%s},\n   {%s},\n   %d, {%s},\n   %d, %d,\n   {%s}},\n' % (
        name, case["w"], case["h"], hexf(case["x0"]), hexf(case["y0"]),
        ", ".join(hexf(v) for v in case["p"]),
        ", ".join(hexf(c) for t in case["tex"] for c in t),
        len(case["poly"]), ", ".join(hexf(c) for pt in case["poly"] for c in pt),
        FILTERS[case["mag"]], FILTERS[case["min"]],
        ",\n    ".join(out))
    return s, len(out), len(pixels)


def texture(w, h, seed):
    """A texture of premultiplied values that are small dyadic rationals (so that every tap is exact)."""
    t = []
    s = seed
    for _ in range(w * h):
        s = (s * 1103515245 + 12345) & 0x7FFFFFFF
        a = Fr((s >> 8) % 17, 16)
        rr = Fr((s >> 12) % 17, 16) * a
        gg = Fr((s >> 16) % 17, 16) * a
        bb = Fr((s >> 20) % 17, 16) * a
        t.append((rr, gg, bb, a))
    return t


def build():
    cases = []

    def add(name, w, h, x0, y0, p, poly, mag, mn, pixels, seed, exact=False):
        cases.append((name, dict(w=w, h=h, x0=Fr(x0), y0=Fr(y0), p=[Fr(v) for v in p], poly=[(Fr(a), Fr(b)) for a, b in poly],
                                 tex=texture(w, h, seed), mag=mag, min=mn, exact=exact), pixels))

    full = lambda x0, y0, w, h: [(x0, y0), (x0 + w, y0), (x0 + w, y0 + h), (x0, y0 + h)]
    grid = lambda xs, ys: [(x, y) for y in ys for x in xs]
    # 1. the unit scale, a translation: exactly the texels (minify is chosen at an exactly unit scale), every filter in turn
    for k, f in enumerate(["NEAREST", "LINEAR", "CUBIC", "AREA"]):
        add("translate-" + f.lower(), 5, 4, 0, 0, [1, 0, 2, 0, 1, 3, 0, 0, 1], full(0, 0, 5, 4), f, f, grid(range(1, 9), range(2, 8)), 11 + k, True)
    # 2. a magnification by three: the magnify filter
    add("magnify", 4, 4, 0, 0, [3, 0, 1, 0, 3, 1, 0, 0, 1], full(0, 0, 4, 4), "CUBIC", "AREA", grid(range(0, 14), range(0, 14)), 21, True)
    add("magnify-linear", 4, 4, 0, 0, [3, 0, 1, 0, 3, 1, 0, 0, 1], full(0, 0, 4, 4), "LINEAR", "AREA", grid(range(0, 14), range(0, 14)), 22, True)
    # 3. a minification: AREA over several texels, and the point filters
    add("minify-area", 8, 8, 0, 0, [Fr(3, 8), 0, 1, 0, Fr(3, 8), 1, 0, 0, 1], full(0, 0, 8, 8), "CUBIC", "AREA", grid(range(0, 6), range(0, 6)), 31, True)
    add("minify-linear", 8, 8, 0, 0, [Fr(3, 8), 0, 1, 0, Fr(3, 8), 1, 0, 0, 1], full(0, 0, 8, 8), "CUBIC", "LINEAR", grid(range(0, 6), range(0, 6)), 32, True)
    # 4. a perspective tilt: foreshortening, the filter chosen per pixel, the horizon on the far side
    p = [1, 0, 2, 0, Fr(1, 2), 1, 0, Fr(1, 32), 1]
    add("tilt-mixed", 8, 8, 0, 0, p, full(0, 0, 8, 8), "LINEAR", "AREA", grid(range(0, 12), range(0, 14)), 41)
    add("tilt-nearest", 8, 8, 0, 0, p, full(0, 0, 8, 8), "NEAREST", "NEAREST", grid(range(0, 12), range(0, 14)), 42)
    add("tilt-cubic", 8, 8, 0, 0, p, full(0, 0, 8, 8), "CUBIC", "CUBIC", grid(range(0, 12), range(0, 14)), 43)
    # 5. a window that is not at the origin, a rotation and a perspective, a convex pentagon smaller than the window
    q = [Fr(3, 4), Fr(-1, 2), 6, Fr(1, 2), Fr(3, 4), 1, Fr(1, 64), Fr(1, 128), 1]
    add("offset-pentagon", 9, 7, 3, -2, q, [(4, -1), (10, -2), (12, 2), (8, 5), (4, 3)], "LINEAR", "AREA", grid(range(0, 16), range(0, 12)), 51)
    add("offset-pentagon-cubic", 9, 7, 3, -2, q, [(4, -1), (10, -2), (12, 2), (8, 5), (4, 3)], "CUBIC", "CUBIC", grid(range(0, 16), range(0, 12)), 52)
    # 6. the polygon is the whole window: the pixels at its edge read the edge texel (PAD), every filter
    r = [Fr(5, 4), Fr(1, 8), 2, Fr(-1, 8), Fr(5, 4), 2, Fr(1, 64), 0, 1]
    for k, f in enumerate(["NEAREST", "LINEAR", "CUBIC", "AREA"]):
        add("window-edge-" + f.lower(), 6, 6, 0, 0, r, full(0, 0, 6, 6), f, f, grid(range(0, 12), range(0, 12)), 61 + k)
    # 7. the horizon passes through the pixel grid: pixels beyond it draw nothing
    h = [1, 0, 0, 0, 1, 0, Fr(-1, 8), 0, 1]
    add("horizon", 4, 4, 0, 0, h, full(0, 0, 4, 4), "LINEAR", "LINEAR", grid(range(0, 12), range(0, 4)), 71)
    # 8. a vertical strip (a needle) so that the preimage of a pixel is a thin, long region
    add("needle", 8, 8, 0, 0, [Fr(1, 8), 0, 1, 0, 2, 1, 0, 0, 1], full(0, 0, 8, 8), "LINEAR", "AREA", grid(range(0, 3), range(0, 18)), 81, True)
    # 9. a mirror (a negative determinant): the sign of the determinant is part of which side the horizon is on
    add("mirror", 5, 4, 0, 0, [-1, 0, 10, 0, 1, 2, 0, 0, 1], full(0, 0, 5, 4), "LINEAR", "AREA", grid(range(2, 12), range(0, 8)), 91, True)
    add("mirror-tilt", 8, 8, 0, 0, [-1, 0, 12, 0, Fr(1, 2), 1, 0, Fr(1, 32), 1], full(0, 0, 8, 8), "LINEAR", "AREA", grid(range(2, 14), range(0, 12)), 92)
    # 10. the sampling domain: a preimage past 2^32 texels draws nothing, and an AREA pixel that holds the whole polygon is the mean of the texels
    tiny = Fr(1, 2 ** 40)
    add("domain-point", 4, 4, 0, 0, [tiny, 0, 0, 0, tiny, 0, 0, 0, 1], full(0, 0, 4, 4), "LINEAR", "LINEAR", [(0, 0), (1, 0), (100, 100)], 101, True)
    add("domain-area", 4, 4, 0, 0, [tiny, 0, 0, 0, tiny, 0, 0, 0, 1], full(0, 0, 4, 4), "AREA", "AREA", [(0, 0), (1, 0), (100, 100)], 102, True)
    # 11. a polygon past the window on every side: a pixel whose preimage reaches past the window reads the edge texels (PAD), AREA included
    add("past-window", 6, 5, 0, 0, [Fr(3, 4), 0, 2, 0, Fr(3, 4), 1, 0, 0, 1], [(0, 0), (12, 0), (12, 10), (0, 10)], "LINEAR", "AREA",
        grid(range(0, 12, 1), range(0, 10, 1)), 111)
    add("past-window-magnify", 6, 5, 0, 0, [Fr(3, 2), 0, 2, 0, Fr(3, 2), 1, 0, 0, 1], [(0, 0), (16, 0), (16, 14), (0, 14)], "CUBIC", "AREA",
        grid(range(0, 16, 1), range(0, 14, 1)), 112)
    # 12. a strong perspective with no zero in the third row's first two entries: the magnify and minify filters meet within the image, the
    # determinant has every term, and the Jacobian's rows differ
    add("steep", 16, 16, 0, 0, [2, 0, 3, 0, 2, 1, Fr(1, 32), Fr(1, 8), 1], [(2, 1), (30, 1), (30, 30), (2, 30)], "LINEAR", "AREA",
        grid(range(2, 30, 1), range(1, 30, 1)), 121)
    add("steep-mirrored", 16, 16, 0, 0, [-2, 0, 40, 0, 2, 1, Fr(1, 64), Fr(1, 8), 1], [(2, 1), (40, 1), (40, 30), (2, 30)], "CUBIC", "AREA",
        grid(range(2, 40, 1), range(1, 30, 1)), 122)
    # 13. the domain by one axis only: the x preimage is past 2^32 and the y one is not
    add("domain-x", 4, 4, 0, 0, [tiny, 0, 0, 0, 1, 0, 0, 0, 1], full(0, 0, 4, 4), "LINEAR", "LINEAR", [(0, 0), (1, 1), (2, 3)], 131, True)
    return cases


def main():
    cases = build()
    out = []
    out.append("""/*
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

/* GENERATED by tools/gen-projective-vectors.py: do not edit.  The source of a device pixel of a planar projective item (PJ5, PJ6), computed in
 * exact rational arithmetic and rounded once to a double.  A case is a texture, a window corner, the composed homography P (row major), the
 * polygon in picture space, the two filters (the order of GSHSCENE_Image_Filter: NEAREST LINEAR CUBIC AREA) and the pixels, each with whether
 * it draws a source and its four premultiplied components. */

#ifndef GHOTI_IO_GSHCPU_TEST_PROJECTIVE_VECTORS_H
#define GHOTI_IO_GSHCPU_TEST_PROJECTIVE_VECTORS_H

#include <vector>

namespace pjvec {

struct Pixel {
  int x, y;
  int draws;
  double v[4];
};

struct Case {
  const char * name;
  int w, h;
  double x0, y0;
  std::vector<double> p;    // nine
  std::vector<double> tex;  // w * h * 4
  int n;
  std::vector<double> poly; // 2 n
  int magnify, minify;
  std::vector<Pixel> pixels;
};

inline const std::vector<Case> & cases() {
  static const std::vector<Case> all = {
""")
    notes = []
    for name, case, pixels in cases:
        s, kept, total = cpp_case(name, case, pixels)
        out.append(s)
        notes.append("%s: %d of %d pixels" % (name, kept, total))
    out.append("""  };
  return all;
}

} // namespace pjvec

#endif /* GHOTI_IO_GSHCPU_TEST_PROJECTIVE_VECTORS_H */
""")
    sys.stdout.write("".join(out))
    for n in notes:
        sys.stderr.write(n + "\n")


if __name__ == "__main__":
    main()

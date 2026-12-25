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
#
# Ghoti.io Shape CPU is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
# or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
# License for more details.
#
# You should have received a copy of the GNU Lesser General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
"""
The filter oracle and its vectors (shape-scene filter.h, FL1 to FL20): an independent statement, in exact rationals, of what a
filter does to a layer, and the cases it commits as tests/filter_vectors.h.  It shares no code with the library.

Usage: gen-filter-vectors.py [--check]    writes (or checks) tests/filter_vectors.h

The model.  A layer is a canvas of W by H device pixels of premultiplied RGBA in the group's blend space, here sRGB.  A filter
region and a primitive subregion are rectangles in user space; the group's map takes the user space to the device by a scale, a
mirror or a quarter turn and a translation (D-FL8).  A rectangle is taken outward to whole device pixels and a pixel's weight in it is 1 or 0 (FL8: the
references, Chromium, Firefox and resvg, cut a region on the pixel grid).  A length in user units becomes device pixels by the map's scale on the axis it lands on, an offset by the map's linear
part, a fraction of a pixel shifting by the linear weights of the two pixels it falls between (FL10).  Each primitive works in its own color space and its result is clipped to its
subregion; the filter's result is converted back to the layer's space and clipped to the region (FL20).

The transcendentals (the sRGB transfer, the Gaussian weights) are Decimal at 60 digits and the vectors carry their rounding to
double; the library is within 1e-12 of them.
"""

import math
import os
import sys
from decimal import Decimal, getcontext
from fractions import Fraction as F

getcontext().prec = 60

# --- exact helpers ---------------------------------------------------------------------------------------------------


def dec(x):
    return Decimal(x.numerator) / Decimal(x.denominator)


def frac(d):
    return F(d)


def clamp01(x):
    return F(0) if x < 0 else (F(1) if x > 1 else x)


def srgb_decode(c):
    """N2: x / 12.92 up to 0.04045, else ((x + 0.055) / 1.055)^2.4; odd about zero."""
    if c < 0:
        return -srgb_decode(-c)
    if c <= F(4045, 100000):
        return c / F(1292, 100)
    return frac((dec(c + F(55, 1000)) / Decimal("1.055")) ** Decimal("2.4"))


def srgb_encode(y):
    if y < 0:
        return -srgb_encode(-y)
    if y <= F(31308, 10000000):
        return y * F(1292, 100)
    return frac(Decimal("1.055") * dec(y) ** (Decimal(1) / Decimal("2.4")) - Decimal("0.055"))


def convert(px, src, dst):
    """A premultiplied pixel from space src to dst ('srgb' or 'linear'); alpha 0 is 0."""
    if src == dst:
        return list(px)
    r, g, b, a = px
    if a == 0:
        return [F(0)] * 4
    c = [r / a, g / a, b / a]
    if src == "srgb":
        c = [srgb_decode(v) for v in c]
    if dst == "srgb":
        c = [srgb_encode(v) for v in c]
    return [c[0] * a, c[1] * a, c[2] * a, a]


# --- the geometry ----------------------------------------------------------------------------------------------------


class Map:
    """x_dev = a x + b y + e, y_dev = c x + d y + f; axis aligned (b = c = 0 or a = d = 0)."""

    def __init__(self, a, b, c, d, e, f):
        self.a, self.b, self.c, self.d, self.e, self.f = [F(v) for v in (a, b, c, d, e, f)]
        assert (self.b == 0 and self.c == 0) or (self.a == 0 and self.d == 0)
        self.swap = self.a == 0 and self.d == 0

    def point(self, x, y):
        return (self.a * x + self.b * y + self.e, self.c * x + self.d * y + self.f)

    def inverse_point(self, X, Y):
        det = self.a * self.d - self.b * self.c
        X, Y = X - self.e, Y - self.f
        return ((self.d * X - self.b * Y) / det, (-self.c * X + self.a * Y) / det)

    def rect_to_device(self, r):
        pts = [self.point(r[0], r[1]), self.point(r[2], r[1]), self.point(r[2], r[3]), self.point(r[0], r[3])]
        return (min(p[0] for p in pts), min(p[1] for p in pts), max(p[0] for p in pts), max(p[1] for p in pts))

    def rect_to_user(self, r):
        pts = [self.inverse_point(r[0], r[1]), self.inverse_point(r[2], r[1]), self.inverse_point(r[2], r[3]),
               self.inverse_point(r[0], r[3])]
        return (min(p[0] for p in pts), min(p[1] for p in pts), max(p[0] for p in pts), max(p[1] for p in pts))

    def device_lengths(self, ux, uy):
        """A pair of lengths along the user axes, as lengths along the device axes."""
        if not self.swap:
            return (abs(self.a) * ux, abs(self.d) * uy)
        return (abs(self.b) * uy, abs(self.c) * ux)

    def device_vector(self, ux, uy):
        return (self.a * ux + self.b * uy, self.c * ux + self.d * uy)


def pixel_weights(lo, hi, n):
    """The area of each pixel (width n) the interval [lo, hi] covers."""
    out = []
    for i in range(n):
        out.append(max(F(0), min(F(i + 1), hi) - max(F(i), lo)))
    return out


def snap_out(lo, hi):
    """The interval taken outward to whole pixels."""
    return F(math.floor(lo)), F(math.ceil(hi))


def clip(img, rect_dev, W, H):
    """Cut the layer to the rectangle taken outward to whole device pixels (FL8)."""
    x0, x1 = snap_out(rect_dev[0], rect_dev[2])
    y0, y1 = snap_out(rect_dev[1], rect_dev[3])
    wx = pixel_weights(x0, x1, W)
    wy = pixel_weights(y0, y1, H)
    out = []
    for j in range(H):
        for i in range(W):
            w = wx[i] * wy[j]
            p = img[j * W + i]
            out.append([c * w for c in p])
    return out


# --- the primitives -------------------------------------------------------------------------------------------------


def unpremultiply(p):
    r, g, b, a = p
    if a == 0:
        return [F(0), F(0), F(0), F(0)]
    return [r / a, g / a, b / a, a]


def premultiply(c):
    return [c[0] * c[3], c[1] * c[3], c[2] * c[3], c[3]]


def shift(img, dx, dy, W, H):
    """The image moved by (dx, dy) device pixels, rational: a fraction takes the linear weights of the two pixels it falls between (FL10)."""
    dx, dy = F(dx), F(dy)
    fx, fy = math.floor(dx), math.floor(dy)
    tx, ty = dx - fx, dy - fy
    out = []
    for j in range(H):
        for i in range(W):
            acc = [F(0)] * 4
            for b in (0, 1):
                wy = ty if b else 1 - ty
                sj = j - fy - b
                if wy == 0 or not 0 <= sj < H:
                    continue
                for a in (0, 1):
                    wt = (tx if a else 1 - tx) * wy
                    si = i - fx - a
                    if wt == 0 or not 0 <= si < W:
                        continue
                    px = img[sj * W + si]
                    acc = [acc[k] + wt * px[k] for k in range(4)]
            out.append(acc)
    return out


def over(top, bottom):
    ta = top[3]
    return [top[k] + bottom[k] * (1 - ta) for k in range(4)]


def blend_function(mode, cb, cs):
    if mode == 0:  # normal
        return cs
    if mode == 23:  # multiply
        return cb * cs
    if mode == 13:  # screen
        return cb + cs - cb * cs
    if mode == 21:  # difference
        return abs(cb - cs)
    raise ValueError(mode)


def blend_pixel(mode, top, back):
    ab, as_ = back[3], top[3]
    out = []
    ub, us = unpremultiply(back), unpremultiply(top)
    for k in range(3):
        b_term = blend_function(mode, ub[k], us[k]) if (ab != 0 and as_ != 0) else F(0)
        out.append(top[k] * (1 - ab) + back[k] * (1 - as_) + as_ * ab * b_term)
    out.append(as_ + ab - as_ * ab)
    return out


def composite_pixel(op, k, i1, i2):
    a1, a2 = i1[3], i2[3]
    if op == "over":
        return [i1[c] + i2[c] * (1 - a1) for c in range(4)]
    if op == "in":
        return [i1[c] * a2 for c in range(4)]
    if op == "out":
        return [i1[c] * (1 - a2) for c in range(4)]
    if op == "atop":
        return [i1[c] * a2 + i2[c] * (1 - a1) for c in range(4)]
    if op == "xor":
        return [i1[c] * (1 - a2) + i2[c] * (1 - a1) for c in range(4)]
    assert op == "arithmetic"
    out = [k[0] * i1[c] * i2[c] + k[1] * i1[c] + k[2] * i2[c] + k[3] for c in range(4)]
    out[3] = clamp01(out[3])
    for c in range(3):
        out[c] = max(F(0), min(out[c], out[3]))
    return out


def matrix_pixel(mtype, vals, p):
    u = unpremultiply(p)
    r, g, b, a = u
    if mtype == "matrix":
        out = []
        for row in range(4):  # four rows of five over (r, g, b, a, 1)
            base = 5 * row
            out.append(vals[base] * r + vals[base + 1] * g + vals[base + 2] * b + vals[base + 3] * a + vals[base + 4])
    elif mtype == "saturate":
        s = vals[0]
        out = [(F(213, 1000) + F(787, 1000) * s) * r + (F(715, 1000) - F(715, 1000) * s) * g + (F(72, 1000) - F(72, 1000) * s) * b,
               (F(213, 1000) - F(213, 1000) * s) * r + (F(715, 1000) + F(285, 1000) * s) * g + (F(72, 1000) - F(72, 1000) * s) * b,
               (F(213, 1000) - F(213, 1000) * s) * r + (F(715, 1000) - F(715, 1000) * s) * g + (F(72, 1000) + F(928, 1000) * s) * b,
               a]
    elif mtype == "hue":
        th = math.radians(float(vals[0]))
        c, s = F(math.cos(th)), F(math.sin(th))
        out = [(F(213, 1000) + c * F(787, 1000) - s * F(213, 1000)) * r + (F(715, 1000) - c * F(715, 1000) - s * F(715, 1000)) * g +
               (F(72, 1000) - c * F(72, 1000) + s * F(928, 1000)) * b,
               (F(213, 1000) - c * F(213, 1000) + s * F(143, 1000)) * r + (F(715, 1000) + c * F(285, 1000) + s * F(140, 1000)) * g +
               (F(72, 1000) - c * F(72, 1000) - s * F(283, 1000)) * b,
               (F(213, 1000) - c * F(213, 1000) - s * F(787, 1000)) * r + (F(715, 1000) - c * F(715, 1000) + s * F(715, 1000)) * g +
               (F(72, 1000) + c * F(928, 1000) + s * F(72, 1000)) * b,
               a]
    else:
        assert mtype == "lum"
        out = [F(0), F(0), F(0), F(2125, 10000) * r + F(7154, 10000) * g + F(721, 10000) * b]
    out = [clamp01(v) for v in out]
    return premultiply(out)


def transfer_value(t, c):
    kind = t[0]
    if kind == "identity":
        return c
    if kind == "table":
        v = t[1]
        n = len(v)
        if n == 1:
            return v[0]
        k = min(int(math.floor(c * (n - 1))), n - 2)
        return v[k] + (c - F(k, n - 1)) * (n - 1) * (v[k + 1] - v[k])
    if kind == "discrete":
        v = t[1]
        n = len(v)
        k = min(int(math.floor(c * n)), n - 1)
        return v[k]
    if kind == "linear":
        return t[1] * c + t[2]
    if kind == "gamma":
        amp, ex, off = t[1], t[2], t[3]
        return amp * F(float(c) ** float(ex)) + off if c != 0 or ex != 0 else amp + off
    raise ValueError(kind)


def transfer_pixel(ts, p):
    u = unpremultiply(p)
    out = [clamp01(transfer_value(ts[k], u[k])) for k in range(4)]
    return premultiply(out)


def edge_value(line, j, mode):
    n = len(line)
    if 0 <= j < n:
        return line[j]
    if mode == "duplicate":
        return line[0] if j < 0 else line[n - 1]
    if mode == "wrap":
        return line[j % n]
    if mode == "mirror":
        m = j % (2 * n)
        return line[m] if m < n else line[2 * n - 1 - m]
    return F(0)


def box_blur_line(line, w, off, mode="none"):
    n = len(line)
    out = []
    for i in range(n):
        s = F(0)
        for t in range(w):
            s += edge_value(line, i - off + t, mode)
        out.append(s / w)
    return out


def gaussian_kernel(s):
    r = int(math.ceil(float(s) * 3))
    ds = Decimal(s.numerator) / Decimal(s.denominator)
    weights = [frac((-(Decimal(k) ** 2) / (2 * ds * ds)).exp()) for k in range(-r, r + 1)]
    total = sum(weights, F(0))
    return r, [w / total for w in weights]


def gauss_line(line, s, mode="none"):
    r, ker = gaussian_kernel(s)
    n = len(line)
    out = []
    for i in range(n):
        acc = F(0)
        for t in range(-r, r + 1):
            acc += ker[t + r] * edge_value(line, i + t, mode)
        out.append(acc)
    return out


def blur_axis_line(line, s, mode="none"):
    """One axis of a blur by deviation s (device pixels, a Fraction)."""
    if s == 0:
        return line
    if s >= 2:
        d = int(math.floor(float(s) * 3 * math.sqrt(2 * math.pi) / 4 + 0.5))
        if d % 2 == 1:
            for _ in range(3):
                line = box_blur_line(line, d, (d - 1) // 2, mode)
        else:
            line = box_blur_line(line, d, d // 2, mode)
            line = box_blur_line(line, d, d // 2 - 1, mode)
            line = box_blur_line(line, d + 1, d // 2, mode)
        return line
    return gauss_line(line, s, mode)


def blur(img, sx, sy, W, H, mode="none", span=None):
    if sx == 0 and sy == 0:
        return [list(p) for p in img]
    x0, y0, x1, y1 = (0, 0, W, H) if mode == "none" or span is None else span
    if x1 <= x0 or y1 <= y0:
        return [list(p) for p in img]
    out = [list(p) for p in img]
    for c in range(4):
        if sx != 0:
            for j in range(y0, y1):
                row = blur_axis_line([out[j * W + i][c] for i in range(x0, x1)], sx, mode)
                for i in range(x0, x1):
                    out[j * W + i][c] = row[i - x0]
        if sy != 0:
            for i in range(x0, x1):
                col = blur_axis_line([out[j * W + i][c] for j in range(y0, y1)], sy, mode)
                for j in range(y0, y1):
                    out[j * W + i][c] = col[j - y0]
    return out


def whole_px(v):
    return int(math.floor(v + F(1, 2)))


def morphology(img, rx, ry, dilate, W, H):
    out = []
    for j in range(H):
        for i in range(W):
            px = []
            for c in range(4):
                best = None
                for dy in range(-ry, ry + 1):
                    for dx in range(-rx, rx + 1):
                        x, y = i + dx, j + dy
                        v = img[y * W + x][c] if 0 <= x < W and 0 <= y < H else F(0)
                        if best is None or (v > best if dilate else v < best):
                            best = v
                px.append(best)
            out.append(px)
    return out


def edge_pixel(img, W, r, x, y, mode):
    if x < r[0] or x >= r[2] or y < r[1] or y >= r[3]:
        if mode == "duplicate":
            x = min(max(x, r[0]), r[2] - 1)
            y = min(max(y, r[1]), r[3] - 1)
        elif mode == "wrap":
            x = r[0] + (x - r[0]) % (r[2] - r[0])
            y = r[1] + (y - r[1]) % (r[3] - r[1])
        elif mode == "mirror":
            nx, ny = r[2] - r[0], r[3] - r[1]
            mx, my = (x - r[0]) % (2 * nx), (y - r[1]) % (2 * ny)
            x = r[0] + (mx if mx < nx else 2 * nx - 1 - mx)
            y = r[1] + (my if my < ny else 2 * ny - 1 - my)
        else:
            return [F(0)] * 4
    return list(img[y * W + x])


def convolve(img, pr, W, H, r):
    ox, oy = pr["order"]
    tx, ty = pr["target"]
    k = [F(v) for v in pr["kernel"]]
    div, bias = F(pr["divisor"]), F(pr.get("bias", 0))
    out = []
    for j in range(H):
        for i in range(W):
            sm = [F(0)] * 4
            for ky in range(oy):
                for kx in range(ox):
                    p = edge_pixel(img, W, r, i - tx + kx, j - ty + ky, pr["edge"])
                    if pr["preserve"]:
                        p = unpremultiply(p)
                    kv = k[(oy - 1 - ky) * ox + (ox - 1 - kx)]
                    for c in range(4):
                        sm[c] += p[c] * kv
            if pr["preserve"]:
                a = img[j * W + i][3]
                out.append(premultiply([clamp01(sm[0] / div + bias), clamp01(sm[1] / div + bias), clamp01(sm[2] / div + bias), a]))
            else:
                a = clamp01(sm[3] / div + bias)
                px = [max(F(0), min(sm[c] / div + bias, a)) for c in range(3)]
                out.append(px + [a])
    return out


def tile(img, W, H, r):
    rw, rh = r[2] - r[0], r[3] - r[1]
    out = []
    for j in range(H):
        for i in range(W):
            if rw <= 0 or rh <= 0:
                out.append([F(0)] * 4)
            else:
                out.append(list(img[(r[1] + (j - r[1]) % rh) * W + r[0] + (i - r[0]) % rw]))
    return out


def displace(img, mp, scale_x, scale_y, xch, ych, W, H):
    out = []
    for j in range(H):
        for i in range(W):
            u = unpremultiply(mp[j * W + i])
            sx = whole_px(i + scale_x * (u[xch] - F(1, 2)))
            sy = whole_px(j + scale_y * (u[ych] - F(1, 2)))
            out.append(list(img[sy * W + sx]) if 0 <= sx < W and 0 <= sy < H else [F(0)] * 4)
    return out


# --- turbulence (the standard's reference implementation, in double) and lighting -------------------------------------------

RAND_M, RAND_A, RAND_Q, RAND_R = 2147483647, 16807, 127773, 2836
BSIZE, BM, PN = 0x100, 0xff, 0x1000


def rnd(seed):
    r = RAND_A * (seed % RAND_Q) - RAND_R * (seed // RAND_Q)
    return r + RAND_M if r <= 0 else r


def noise_init(seed_value):
    seed = int(math.trunc(seed_value))  # truncated toward zero (Filter Effects 1, feTurbulence `seed`)
    if seed <= 0:
        seed = -(seed % (RAND_M - 1)) + 1
    if seed > RAND_M - 1:
        seed = RAND_M - 1
    lattice = [0] * (BSIZE + BSIZE + 2)
    grad = [[[0.0, 0.0] for _ in range(BSIZE + BSIZE + 2)] for _ in range(4)]
    for k in range(4):
        for i in range(BSIZE):
            lattice[i] = i
            for j in range(2):
                seed = rnd(seed)
                grad[k][i][j] = float((seed % (BSIZE + BSIZE)) - BSIZE) / BSIZE
            n = math.sqrt(grad[k][i][0] ** 2 + grad[k][i][1] ** 2)
            if n > 0:
                grad[k][i][0] /= n
                grad[k][i][1] /= n
    for i in range(BSIZE - 1, 0, -1):
        k = lattice[i]
        seed = rnd(seed)
        j = seed % BSIZE
        lattice[i] = lattice[j]
        lattice[j] = k
    for i in range(BSIZE + 2):
        lattice[BSIZE + i] = lattice[i]
        for k in range(4):
            grad[k][BSIZE + i] = list(grad[k][i])
    return lattice, grad


def noise2(nz, ch, vx, vy, st):
    lattice, grad = nz
    t = vx + PN
    bx0 = int(t)
    bx1 = bx0 + 1
    rx0 = t - int(t)
    rx1 = rx0 - 1.0
    t = vy + PN
    by0 = int(t)
    by1 = by0 + 1
    ry0 = t - int(t)
    ry1 = ry0 - 1.0
    if st:
        if bx0 >= st["wx"]:
            bx0 -= st["w"]
        if bx1 >= st["wx"]:
            bx1 -= st["w"]
        if by0 >= st["wy"]:
            by0 -= st["h"]
        if by1 >= st["wy"]:
            by1 -= st["h"]
    bx0 &= BM
    bx1 &= BM
    by0 &= BM
    by1 &= BM
    i, j = lattice[bx0], lattice[bx1]
    b00, b10, b01, b11 = lattice[i + by0], lattice[j + by0], lattice[i + by1], lattice[j + by1]
    sc = lambda x: x * x * (3.0 - 2.0 * x)
    sx, sy = sc(rx0), sc(ry0)
    g = grad[ch]
    lerp = lambda t_, a, b: a + t_ * (b - a)
    u = rx0 * g[b00][0] + ry0 * g[b00][1]
    v = rx1 * g[b10][0] + ry0 * g[b10][1]
    a = lerp(sx, u, v)
    u = rx0 * g[b01][0] + ry1 * g[b01][1]
    v = rx1 * g[b11][0] + ry1 * g[b11][1]
    b = lerp(sx, u, v)
    return lerp(sy, a, b)


def turb_sum(nz, ch, px, py, fx, fy, octaves, fractal, stitch, tile):
    st = None
    tw, th = tile[2] - tile[0], tile[3] - tile[1]
    if stitch:
        if fx != 0:
            lo, hi = math.floor(tw * fx) / tw, math.ceil(tw * fx) / tw
            fx = lo if (lo > 0 and fx / lo < hi / fx) else hi
        if fy != 0:
            lo, hi = math.floor(th * fy) / th, math.ceil(th * fy) / th
            fy = lo if (lo > 0 and fy / lo < hi / fy) else hi
        w, h = int(tw * fx + 0.5), int(th * fy + 0.5)
        st = {"w": w, "h": h, "wx": int(tile[0] * fx + PN + w), "wy": int(tile[1] * fy + PN + h)}
    total, ratio, vx, vy = 0.0, 1.0, px * fx, py * fy
    for _ in range(octaves):
        nv = noise2(nz, ch, vx, vy, st)
        total += (nv if fractal else abs(nv)) / ratio
        vx *= 2.0
        vy *= 2.0
        ratio *= 2.0
        if st:
            st["w"] *= 2
            st["wx"] = 2 * st["wx"] - PN
            st["h"] *= 2
            st["wy"] = 2 * st["wy"] - PN
    return total


def to_float(x):
    return float(x)


def turbulence_img(pr, m, W, H, tile_u):
    nz = noise_init(float(pr["seed"]))
    fractal = pr["noise"] == "fractal"
    out = []
    for j in range(H):
        for i in range(W):
            # the pixel's corner in user space
            ux, uy = m.inverse_point(F(i), F(j))
            ux, uy = float(ux), float(uy)
            c = []
            for ch in range(4):
                v = turb_sum(nz, ch, ux, uy, float(pr["fx"]), float(pr["fy"]), pr["octaves"], fractal, pr.get("stitch", 0),
                             [float(x) for x in tile_u])
                v = (v + 1.0) / 2.0 if fractal else v
                c.append(min(max(v, 0.0), 1.0))
            out.append([F(c[0] * c[3]), F(c[1] * c[3]), F(c[2] * c[3]), F(c[3])])
    return out


def surface_normal(hgt, W, r, x, y, ss):
    left, right, top, bottom = x == r[0], x == r[2] - 1, y == r[1], y == r[3] - 1
    if r[2] - r[0] < 2 or r[3] - r[1] < 2:
        return 0.0, 0.0
    I = lambda dx, dy: hgt[(y + dy) * W + x + dx]
    if top and left:
        fx, fy = 2 / 3, 2 / 3
        ax = (2 * I(1, 0) + I(1, 1)) - (2 * I(0, 0) + I(0, 1)); ay = (2 * I(0, 1) + I(1, 1)) - (2 * I(0, 0) + I(1, 0))
    elif top and right:
        fx, fy = 2 / 3, 2 / 3
        ax = (2 * I(0, 0) + I(0, 1)) - (2 * I(-1, 0) + I(-1, 1)); ay = (I(-1, 1) + 2 * I(0, 1)) - (I(-1, 0) + 2 * I(0, 0))
    elif top:
        fx, fy = 1 / 3, 1 / 2
        ax = (2 * I(1, 0) + I(1, 1)) - (2 * I(-1, 0) + I(-1, 1)); ay = (I(-1, 1) + 2 * I(0, 1) + I(1, 1)) - (I(-1, 0) + 2 * I(0, 0) + I(1, 0))
    elif bottom and left:
        fx, fy = 2 / 3, 2 / 3
        ax = (I(1, -1) + 2 * I(1, 0)) - (I(0, -1) + 2 * I(0, 0)); ay = (2 * I(0, 0) + I(1, 0)) - (2 * I(0, -1) + I(1, -1))
    elif bottom and right:
        fx, fy = 2 / 3, 2 / 3
        ax = (I(0, -1) + 2 * I(0, 0)) - (I(-1, -1) + 2 * I(-1, 0)); ay = (I(-1, 0) + 2 * I(0, 0)) - (I(-1, -1) + 2 * I(0, -1))
    elif bottom:
        fx, fy = 1 / 3, 1 / 2
        ax = (I(1, -1) + 2 * I(1, 0)) - (I(-1, -1) + 2 * I(-1, 0)); ay = (I(-1, 0) + 2 * I(0, 0) + I(1, 0)) - (I(-1, -1) + 2 * I(0, -1) + I(1, -1))
    elif left:
        fx, fy = 1 / 2, 1 / 3
        ax = (I(1, -1) + 2 * I(1, 0) + I(1, 1)) - (I(0, -1) + 2 * I(0, 0) + I(0, 1)); ay = (2 * I(0, 1) + I(1, 1)) - (2 * I(0, -1) + I(1, -1))
    elif right:
        fx, fy = 1 / 2, 1 / 3
        ax = (I(0, -1) + 2 * I(0, 0) + I(0, 1)) - (I(-1, -1) + 2 * I(-1, 0) + I(-1, 1)); ay = (I(-1, 1) + 2 * I(0, 1)) - (I(-1, -1) + 2 * I(0, -1))
    else:
        fx, fy = 1 / 4, 1 / 4
        ax = (I(1, -1) + 2 * I(1, 0) + I(1, 1)) - (I(-1, -1) + 2 * I(-1, 0) + I(-1, 1)); ay = (I(-1, 1) + 2 * I(0, 1) + I(1, 1)) - (I(-1, -1) + 2 * I(0, -1) + I(1, -1))
    return -ss * fx * ax, -ss * fy * ay


def lighting_img(pr, m, inp, W, H, rect, color, specular):
    lt = pr["light"]
    hgt = [float(p[3]) for p in inp]
    ss = float(pr["surface"])
    kc = float(pr["kconst"])
    deg = math.pi / 180.0
    lx = ly = lz = px = py = pz = 0.0
    if lt["kind"] != "distant":
        lx, ly = [float(v) for v in m.point(F(lt["pos"][0]), F(lt["pos"][1]))]
        sx, sy = [float(v) for v in m.device_lengths(F(1), F(1))]
        zs = math.sqrt(sx * sy)
        lz = float(lt["pos"][2]) * zs
        at = lt.get("at", [0, 0, 0])
        px, py = [float(v) for v in m.point(F(at[0]), F(at[1]))]
        pz = float(at[2]) * zs
    dl = (0.0, 0.0, 1.0)
    if lt["kind"] == "distant":
        az, el = lt["az"] * deg, lt["el"] * deg
        dl = (math.cos(az) * math.cos(el), math.sin(az) * math.cos(el), math.sin(el))
    sd = [0.0, 0.0, 0.0]
    if lt["kind"] == "spot":
        sd = [px - lx, py - ly, pz - lz]
        sl = math.sqrt(sum(c * c for c in sd))
        if sl > 0:
            sd = [c / sl for c in sd]
    out = []
    for j in range(H):
        for i in range(W):
            if i < rect[0] or i >= rect[2] or j < rect[1] or j >= rect[3]:
                out.append([F(0)] * 4)
                continue
            nx, ny = surface_normal(hgt, W, rect, i, j, ss)
            nl = math.sqrt(nx * nx + ny * ny + 1.0)
            n = (nx / nl, ny / nl, 1.0 / nl)
            lc = [float(c) for c in color]
            if lt["kind"] == "distant":
                l = dl
            else:
                z = ss * hgt[j * W + i]
                l = [lx - float(i), ly - float(j), lz - z]
                ll = math.sqrt(sum(c * c for c in l))
                if ll > 0:
                    l = [c / ll for c in l]
                if lt["kind"] == "spot":
                    sdot = -(l[0] * sd[0] + l[1] * sd[1] + l[2] * sd[2])
                    f = 0.0
                    if sdot > 0.0 and not (lt.get("cone") is not None and sdot < math.cos(abs(lt["cone"]) * deg)):
                        f = sdot ** float(lt["spot_exp"])
                    lc = [c * f for c in lc]
            if not specular:
                ndl = n[0] * l[0] + n[1] * l[1] + n[2] * l[2]
                f = kc * (ndl if ndl > 0 else 0.0)
                px_ = [min(max(f * c, 0.0), 1.0) for c in lc]
                out.append([F(px_[0]), F(px_[1]), F(px_[2]), F(1)])
            else:
                hv = (l[0], l[1], l[2] + 1.0)
                hl = math.sqrt(sum(c * c for c in hv))
                f = 0.0
                if hl > 0:
                    ndh = (n[0] * hv[0] + n[1] * hv[1] + n[2] * hv[2]) / hl
                    f = kc * (ndh ** float(pr["spec_exp"]) if ndh > 0 else 0.0)
                px_ = [min(max(f * c, 0.0), 1.0) for c in lc]
                out.append([F(px_[0]), F(px_[1]), F(px_[2]), F(max(px_))])
    return out


# --- the filter ------------------------------------------------------------------------------------------------------


def floor_half(v):
    return int(math.floor(v + F(1, 2)))


def pixel_rect(m, u, rnd, W, H):
    d = m.rect_to_device(u)
    o = [d[0], d[1], d[2], d[3]]
    out = []
    for k in range(4):
        v = math.floor(o[k] + F(1, 2)) if rnd else (math.floor(o[k]) if k < 2 else math.ceil(o[k]))
        lim = W if k % 2 == 0 else H
        out.append(int(min(max(v, 0), lim)))
    return out


def apply_sub(pr, base):
    """The primitive's own x y width height over a default rectangle (user space)."""
    sub = list(base)
    if "sub" in pr:
        for k in range(4):
            v = pr["sub"][k]
            if v is None:
                continue
            if k == 0:
                sub[0] = F(v)
            elif k == 1:
                sub[1] = F(v)
            elif k == 2:
                sub[2] = sub[0] + F(v)
            else:
                sub[3] = sub[1] + F(v)
    return tuple(sub)


def run_filter(case):
    """The case's result: the layer after the filter, in the layer's space (sRGB)."""
    W, H = case["w"], case["h"]
    m = case["map"]
    layer_space = "srgb"
    fspace = case["space"]
    canvas_dev = (F(0), F(0), F(W), F(H))
    if case["region"] is None:
        region_u = m.rect_to_user(canvas_dev)
    else:
        x, y, w, h = [F(v) for v in case["region"]]
        region_u = (x, y, x + w, y + h)
    region_d = m.rect_to_device(region_u)
    source = clip(case["src"], region_d, W, H)
    results = []  # (pixels, space, subregion in user space)

    def get(spec, i):
        kind = spec[0]
        if kind == "prev":
            return get(("src",), i) if i == 0 else get(("res", i - 1), i)
        if kind == "src":
            return (source, layer_space, region_u)
        if kind == "alpha":
            return ([[F(0), F(0), F(0), p[3]] for p in source], None, region_u)
        return results[spec[1]]

    for i, pr in enumerate(case["prims"]):
        space = pr.get("space") or fspace
        ins = []
        for spec in pr["inputs"]:
            px, sp, sub = get(spec, i)
            if sp is not None and sp != space:
                px = [convert(p, sp, space) for p in px]
            ins.append((px, sub))
        default = region_u
        if ins and pr["kind"] != "tile":
            default = (min(s[0] for _, s in ins), min(s[1] for _, s in ins), max(s[2] for _, s in ins), max(s[3] for _, s in ins))
        sub = list(default)
        if "sub" in pr:
            for k in range(4):
                v = pr["sub"][k]
                if v is None:
                    continue
                if k == 0:
                    sub[0] = F(v)
                elif k == 1:
                    sub[1] = F(v)
                elif k == 2:
                    sub[2] = sub[0] + F(v)
                else:
                    sub[3] = sub[1] + F(v)
        # A subregion outside the filter region is empty there (intermediate results live in the region only).
        sub[0], sub[1] = max(sub[0], region_u[0]), max(sub[1], region_u[1])
        sub[2], sub[3] = min(sub[2], region_u[2]), min(sub[3], region_u[3])
        sub[2], sub[3] = max(sub[2], sub[0]), max(sub[3], sub[1])
        sub = tuple(sub)
        kind = pr["kind"]
        if kind == "offset":
            ddx, ddy = m.device_vector(F(pr["dx"]), F(pr["dy"]))
            out = shift(ins[0][0], ddx, ddy, W, H)
        elif kind == "flood":
            col = pr["color"]
            cs = pr.get("color_space", "srgb")
            c = convert([F(col[0]) * F(col[3]), F(col[1]) * F(col[3]), F(col[2]) * F(col[3]), F(col[3])], cs, space)
            op = F(pr["opacity"])
            px = [v * op for v in c]
            out = [list(px) for _ in range(W * H)]
        elif kind == "merge":
            out = [list(p) for p in ins[0][0]]
            for px, _ in ins[1:]:
                out = [over(px[q], out[q]) for q in range(W * H)]
        elif kind == "blend":
            out = [blend_pixel(pr["mode"], ins[0][0][q], ins[1][0][q]) for q in range(W * H)]
        elif kind == "composite":
            k = [F(v) for v in pr.get("k", [0, 0, 0, 0])]
            out = [composite_pixel(pr["op"], k, ins[0][0][q], ins[1][0][q]) for q in range(W * H)]
        elif kind == "matrix":
            vals = [F(v) for v in pr["values"]]
            out = [matrix_pixel(pr["type"], vals, p) for p in ins[0][0]]
        elif kind == "transfer":
            ts = []
            for t in pr["funcs"]:
                if t[0] == "identity":
                    ts.append(("identity",))
                elif t[0] in ("table", "discrete"):
                    ts.append((t[0], [F(v) for v in t[1]]))
                else:
                    ts.append((t[0],) + tuple(F(v) for v in t[1:]))
            out = [transfer_pixel(ts, p) for p in ins[0][0]]
        elif kind == "blur":
            sx, sy = m.device_lengths(F(pr["sx"]), F(pr["sy"]))
            box = ins[0][1]
            if pr.get("edge") == "mirror":
                own = apply_sub(pr, box)
                box = (max(box[0], own[0]), max(box[1], own[1]), min(box[2], own[2]), min(box[3], own[3]))
            span = pixel_rect(m, box, 0, W, H)
            out = blur(ins[0][0], sx, sy, W, H, pr.get("edge", "none"), span)
        elif kind == "morph":
            dx, dy = m.device_lengths(F(pr["rx"]), F(pr["ry"]))
            rx, ry = whole_px(dx), whole_px(dy)
            if rx <= 0 and ry <= 0:
                out = [list(p) for p in ins[0][0]]
            else:
                out = morphology(ins[0][0], max(rx, 0), max(ry, 0), pr["op"] == "dilate", W, H)
        elif kind == "convolve":
            edge = ins[0][1] if pr["edge"] == "none" else apply_sub(pr, ins[0][1])
            r = pixel_rect(m, edge, 0, W, H)
            out = convolve(ins[0][0], pr, W, H, r) if r[2] > r[0] and r[3] > r[1] else [[F(0)] * 4 for _ in range(W * H)]
        elif kind == "turb":
            out = turbulence_img(pr, m, W, H, apply_sub(pr, default))
        elif kind in ("diffuse", "specular"):
            rect = pixel_rect(m, ins[0][1], 0, W, H)
            lc = pr["lcolor"]
            lcol = convert([F(lc[0]), F(lc[1]), F(lc[2]), F(1)], pr.get("color_space", "srgb"), space)
            # a straight color converted: premultiplied with alpha 1 is the color itself
            out = lighting_img(pr, m, ins[0][0], W, H, rect, lcol[:3], kind == "specular")
        elif kind == "tile":
            out = tile(ins[0][0], W, H, pixel_rect(m, ins[0][1], 1, W, H))
        elif kind == "displace":
            dx, dy = m.device_lengths(F(pr["scale"]), F(pr["scale"]))
            out = displace(ins[0][0], ins[1][0], dx, dy, pr["xch"], pr["ych"], W, H)
        elif kind == "shadow":
            sx, sy = m.device_lengths(F(pr["sx"]), F(pr["sy"]))
            alpha = [[F(0), F(0), F(0), p[3]] for p in ins[0][0]]
            bl = blur(alpha, sx, sy, W, H)
            ddx, ddy = m.device_vector(F(pr["dx"]), F(pr["dy"]))
            sh = shift(bl, ddx, ddy, W, H)
            col = pr["color"]
            cs = pr.get("color_space", "srgb")
            c = convert([F(col[0]) * F(col[3]), F(col[1]) * F(col[3]), F(col[2]) * F(col[3]), F(col[3])], cs, space)
            op = F(pr["opacity"])
            shadow = []
            for p in sh:
                a = p[3]
                shadow.append([c[0] * op * a, c[1] * op * a, c[2] * op * a, c[3] * op * a])
            out = [[ins[0][0][q][k2] + shadow[q][k2] * (1 - ins[0][0][q][3]) for k2 in range(4)] for q in range(W * H)]
        else:
            raise ValueError(kind)
        out = clip(out, m.rect_to_device(sub), W, H)
        results.append((out, space, sub))
    px, sp, _ = results[-1]
    if sp != layer_space:
        px = [convert(p, sp, layer_space) for p in px]
    return clip(px, region_d, W, H)


# --- the cases ------------------------------------------------------------------------------------------------------


def ramp(W, H):
    """A premultiplied sRGB source: an opaque red block, a half-transparent green block and a faint blue pixel."""
    img = [[F(0)] * 4 for _ in range(W * H)]
    for j in range(H):
        for i in range(W):
            p = img[j * W + i]
            if 1 <= i <= 3 and 1 <= j <= 3:
                img[j * W + i] = [F(1), F(1, 4), F(0), F(1)]
            elif 5 <= i <= 6 and 2 <= j <= 4:
                a = F(1, 2)
                img[j * W + i] = [F(1, 4) * a, F(3, 4) * a, F(1, 2) * a, a]
    img[0] = [F(0), F(0), F(1, 8), F(1, 8)]
    return img


IDENT = Map(1, 0, 0, 1, 0, 0)
W0, H0 = 8, 6


def case(name, prims, w=W0, h=H0, m=IDENT, region=None, space="linear", src=None):
    c = {"name": name, "w": w, "h": h, "map": m, "region": region, "space": space, "prims": prims,
         "src": src if src is not None else ramp(w, h)}
    c["want"] = run_filter(c)
    return c


PREV = ("prev",)
SRC = ("src",)
ALPHA = ("alpha",)


def res(i):
    return ("res", i)


def cases():
    out = []
    out.append(case("offset-whole", [{"kind": "offset", "inputs": [PREV], "dx": 2, "dy": 1}]))
    out.append(case("offset-fractional", [{"kind": "offset", "inputs": [PREV], "dx": 1.5, "dy": -0.25}], space="srgb"))
    out.append(case("offset-under-scale", [{"kind": "offset", "inputs": [PREV], "dx": 1, "dy": 1}],
                    m=Map(2, 0, 0, 3, 0, 0)))
    out.append(case("offset-under-quarter-turn", [{"kind": "offset", "inputs": [PREV], "dx": 1, "dy": 0}],
                    m=Map(0, -1, 1, 0, 7, 0)))
    out.append(case("flood-in-srgb", [{"kind": "flood", "inputs": [], "color": [1, F(1, 2), 0, F(3, 4)], "opacity": F(1, 2)}],
                    space="srgb"))
    out.append(case("flood-in-linear", [{"kind": "flood", "inputs": [], "color": [1, F(1, 2), 0, 1], "opacity": 1}]))
    out.append(case("flood-region-snapped-outward", [{"kind": "flood", "inputs": [], "color": [0, 0, 1, 1], "opacity": 1}],
                    region=(F(3, 2), F(1, 2), F(13, 4), F(11, 4)), space="srgb"))  # x 1.5 to 4.75, y 0.5 to 3.25: both edges fractional
    out.append(case("flood-subregion", [{"kind": "flood", "inputs": [], "color": [0, 1, 0, 1], "opacity": 1,
                                         "sub": [2, 1, 3, 2]}], space="srgb"))
    out.append(case("merge-flood-under-source", [
        {"kind": "flood", "inputs": [], "color": [0, 0, 1, 1], "opacity": F(1, 2)},
        {"kind": "merge", "inputs": [res(0), SRC]}]))
    for mode, name in ((0, "normal"), (23, "multiply"), (13, "screen"), (21, "difference")):
        out.append(case("blend-" + name, [
            {"kind": "flood", "inputs": [], "color": [F(1, 2), F(1, 2), F(3, 4), F(3, 4)], "opacity": 1},
            {"kind": "blend", "inputs": [SRC, res(0)], "mode": mode}]))
    for op in ("over", "in", "out", "atop", "xor"):
        out.append(case("composite-" + op, [
            {"kind": "offset", "inputs": [SRC], "dx": 1, "dy": 1},
            {"kind": "composite", "inputs": [SRC, res(0)], "op": op}], space="srgb"))
    out.append(case("composite-arithmetic", [
        {"kind": "offset", "inputs": [SRC], "dx": 1, "dy": 0},
        {"kind": "composite", "inputs": [SRC, res(0)], "op": "arithmetic", "k": [F(1, 2), F(1, 4), F(1, 4), F(1, 10)]}],
        space="srgb"))
    out.append(case("matrix-matrix", [{"kind": "matrix", "inputs": [PREV], "type": "matrix", "values": [
        0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, F(1, 4), 0, 0, 0, F(1, 2), F(1, 10)]}]))
    out.append(case("matrix-saturate", [{"kind": "matrix", "inputs": [PREV], "type": "saturate", "values": [F(1, 2)]}]))
    out.append(case("matrix-saturate-over", [{"kind": "matrix", "inputs": [PREV], "type": "saturate", "values": [3]}], space="srgb"))
    out.append(case("matrix-hue-rotate", [{"kind": "matrix", "inputs": [PREV], "type": "hue", "values": [90]}], space="srgb"))
    out.append(case("matrix-luminance-to-alpha", [{"kind": "matrix", "inputs": [PREV], "type": "lum", "values": []}]))
    out.append(case("transfer-table-discrete", [{"kind": "transfer", "inputs": [PREV], "funcs": [
        ("table", [0, F(1, 4), 1]), ("discrete", [F(1, 2), 1]), ("identity",), ("identity",)]}], space="srgb"))
    out.append(case("transfer-linear-gamma", [{"kind": "transfer", "inputs": [PREV], "funcs": [
        ("linear", F(1, 2), F(1, 4)), ("gamma", 1, F(1, 2), 0), ("gamma", 2, 2, F(-1, 10)), ("linear", 1, 0)]}], space="srgb"))
    out.append(case("blur-gaussian-small", [{"kind": "blur", "inputs": [PREV], "sx": F(1), "sy": F(1, 2)}], space="srgb"))
    out.append(case("blur-box-odd", [{"kind": "blur", "inputs": [PREV], "sx": F(2), "sy": 0}], w=12, h=4, space="srgb"))
    out.append(case("blur-box-even", [{"kind": "blur", "inputs": [PREV], "sx": F(5, 2), "sy": F(5, 2)}], w=14, h=10,
                    space="srgb"))
    out.append(case("blur-zero-is-pass-through", [{"kind": "blur", "inputs": [PREV], "sx": 0, "sy": 0}]))
    out.append(case("blur-under-scale", [{"kind": "blur", "inputs": [PREV], "sx": F(1), "sy": F(1)}],
                    m=Map(2, 0, 0, F(1, 2), 0, 0), space="srgb"))
    out.append(case("blur-under-quarter-turn", [{"kind": "blur", "inputs": [PREV], "sx": F(2), "sy": F(1, 2)}],
                    m=Map(0, 2, -1, 0, 0, 7), space="srgb", w=10, h=8))
    out.append(case("drop-shadow", [{"kind": "shadow", "inputs": [PREV], "dx": 2, "dy": 1, "sx": F(1), "sy": F(1),
                                     "color": [0, 0, 0, 1], "opacity": F(3, 4)}], space="srgb"))
    out.append(case("drop-shadow-fractional-offset", [{"kind": "shadow", "inputs": [PREV], "dx": F(5, 4), "dy": F(-1, 2), "sx": F(1, 2), "sy": F(1, 2),
                                                      "color": [0, 0, 0, 1], "opacity": 1}], space="srgb"))
    out.append(case("drop-shadow-linear", [{"kind": "shadow", "inputs": [PREV], "dx": 1, "dy": 1, "sx": F(1, 2), "sy": F(1, 2),
                                            "color": [1, F(1, 2), 0, F(1, 2)], "opacity": 1}]))
    out.append(case("chain-blur-offset-flood-merge", [
        {"kind": "blur", "inputs": [ALPHA], "sx": F(1), "sy": F(1)},
        {"kind": "offset", "inputs": [PREV], "dx": 1, "dy": 1},
        {"kind": "flood", "inputs": [], "color": [0, 0, 0, 1], "opacity": F(1, 2)},
        {"kind": "composite", "inputs": [res(2), res(1)], "op": "in"},
        {"kind": "merge", "inputs": [res(3), SRC]}]))
    out.append(case("per-primitive-space", [
        {"kind": "matrix", "inputs": [SRC], "type": "saturate", "values": [F(1, 2)], "space": "srgb"},
        {"kind": "blend", "inputs": [res(0), SRC], "mode": 23, "space": "linear"}]))
    out.append(case("blur-duplicate-edge", [{"kind": "blur", "inputs": [PREV], "sx": F(1), "sy": F(1), "edge": "duplicate"}],
                    space="srgb"))
    out.append(case("blur-wrap-edge-box", [{"kind": "blur", "inputs": [PREV], "sx": F(2), "sy": 0, "edge": "wrap"}], w=12, h=4,
                    space="srgb"))
    out.append(case("morphology-erode", [{"kind": "morph", "inputs": [PREV], "rx": 1, "ry": 0, "op": "erode"}], space="srgb"))
    out.append(case("morphology-dilate", [{"kind": "morph", "inputs": [PREV], "rx": 1, "ry": 1, "op": "dilate"}], space="srgb"))
    out.append(case("morphology-under-scale", [{"kind": "morph", "inputs": [PREV], "rx": F(1, 2), "ry": F(1, 2), "op": "dilate"}],
                    m=Map(2, 0, 0, 2, 0, 0), w=10, h=8, space="srgb"))
    out.append(case("morphology-tiny-radius-is-pass-through", [{"kind": "morph", "inputs": [PREV], "rx": F(1, 4), "ry": F(1, 4), "op": "erode"}]))
    out.append(case("blur-mirror-edge", [{"kind": "blur", "inputs": [PREV], "sx": F(1), "sy": F(1), "edge": "mirror"}], space="srgb"))
    out.append(case("blur-mirror-edge-box", [{"kind": "blur", "inputs": [PREV], "sx": F(3), "sy": F(2), "edge": "mirror"}], w=12, h=8,
                    space="srgb"))
    out.append(case("blur-mirror-own-subregion", [{"kind": "blur", "inputs": [PREV], "sx": F(2), "sy": F(1), "edge": "mirror",
                                                   "sub": [2, 1, 6, 4]}], w=10, h=7, space="srgb"))
    for edge in ("none", "duplicate", "wrap", "mirror"):
        out.append(case("convolve-" + edge, [{"kind": "convolve", "inputs": [PREV], "order": (3, 3), "target": (1, 1),
                                              "kernel": [0, 1, 0, 1, -4, 1, 0, 1, 0], "divisor": 1, "bias": F(1, 4),
                                              "edge": edge, "preserve": False}], space="srgb"))
    for edge in ("none", "duplicate", "wrap", "mirror"):
        out.append(case("convolve-own-subregion-" + edge, [{"kind": "convolve", "inputs": [PREV], "order": (5, 1), "target": (0, 0),
                                                            "kernel": [1, 0, 0, 0, 0], "divisor": 1, "edge": edge, "preserve": False,
                                                            "sub": [2, 1, 4, 3]}], w=10, h=6, space="srgb"))
    out.append(case("convolve-preserve-alpha", [{"kind": "convolve", "inputs": [PREV], "order": (2, 2), "target": (0, 1),
                                                 "kernel": [1, 2, 3, 4], "divisor": 10, "bias": F(1, 20), "edge": "duplicate",
                                                 "preserve": True}], space="srgb"))
    out.append(case("tile-subregion", [
        {"kind": "offset", "inputs": [SRC], "dx": 0, "dy": 0, "sub": [1, 1, 3, 3]},
        {"kind": "tile", "inputs": [PREV]}], space="srgb"))
    out.append(case("tile-of-a-subregion-outside-the-region", [
        {"kind": "flood", "inputs": [], "color": [1, 0, 0, 1], "opacity": 1, "sub": [0, 0, 1, 1]},
        {"kind": "offset", "inputs": [PREV], "dx": 1, "dy": 1, "sub": [0, 0, 4, 4]},
        {"kind": "tile", "inputs": [PREV]}], region=(2, 2, 6, 5), space="srgb"))
    out.append(case("displacement-map", [
        {"kind": "flood", "inputs": [], "color": [F(3, 4), F(1, 4), 0, 1], "opacity": 1, "color_space": "srgb"},
        {"kind": "displace", "inputs": [SRC, res(0)], "scale": 3, "xch": 0, "ych": 1}], space="srgb"))
    out.append(case("displacement-map-from-the-source", [{"kind": "displace", "inputs": [SRC, SRC], "scale": 4, "xch": 1, "ych": 0}],
                    space="srgb"))
    out.append(case("turbulence", [{"kind": "turb", "inputs": [], "fx": F(1, 8), "fy": F(1, 8), "octaves": 2, "seed": 3, "noise": "turbulence"}],
                    space="srgb", w=12, h=10))
    out.append(case("fractal-noise", [{"kind": "turb", "inputs": [], "fx": F(1, 5), "fy": F(1, 7), "octaves": 3, "seed": 7, "noise": "fractal"}],
                    space="linear", w=12, h=10))
    out.append(case("turbulence-stitched-under-scale", [{"kind": "turb", "inputs": [], "fx": F(1, 4), "fy": F(1, 4), "octaves": 2, "seed": 1,
                                                          "noise": "turbulence", "stitch": 1, "sub": [0, 0, 6, 5]}],
                    m=Map(2, 0, 0, 2, 0, 0), space="srgb", w=12, h=10))
    for kind in ("diffuse", "specular"):
        for lt in ({"kind": "distant", "az": 45, "el": 60}, {"kind": "point", "pos": [4, 3, 5]},
                   {"kind": "spot", "pos": [2, 2, 6], "at": [6, 5, 0], "spot_exp": 2, "cone": 40}):
            out.append(case("%s-%s-light" % (kind, lt["kind"]), [{"kind": kind, "inputs": [SRC], "surface": 3, "kconst": F(3, 2),
                                                               "spec_exp": 4, "lcolor": [F(9, 10), F(7, 10), F(1, 2)], "light": lt}],
                            space="srgb", w=10, h=8))
    out.append(case("region-clips-the-result", [{"kind": "offset", "inputs": [PREV], "dx": 2, "dy": 0}],
                    region=(2, 1, 4, 3), space="srgb"))
    return out


# --- the header -----------------------------------------------------------------------------------------------------

KINDS = {"turb": 15, "diffuse": 16, "specular": 17, "offset": 1, "flood": 2, "merge": 3, "blend": 4, "composite": 5, "matrix": 6, "transfer": 7, "blur": 8, "shadow": 9,
         "morph": 10, "convolve": 11, "tile": 12, "displace": 14}
EDGES = {"none": 0, "duplicate": 1, "wrap": 2, "mirror": 3}
OPS = {"over": 0, "in": 1, "out": 2, "atop": 3, "xor": 4, "arithmetic": 5}
MTYPES = {"matrix": 0, "saturate": 1, "hue": 2, "lum": 3}
TTYPES = {"identity": 0, "table": 1, "discrete": 2, "linear": 3, "gamma": 4}
SPACES = {None: 0, "linear": 1, "srgb": 2}
INKINDS = {"prev": (0, 0), "src": (1, 0), "alpha": (2, 0)}


def d(v):
    return repr(float(v))


def emit_extra2(p):
    lt = p.get("light", {})
    lk = {"distant": 0, "point": 1, "spot": 2}.get(lt.get("kind"), 0)
    arr = [lt.get("az", 0), lt.get("el", 0)] + list(lt.get("pos", [0, 0, 0])) + list(lt.get("at", [0, 0, 0])) + [lt.get("spot_exp", 0), lt.get("cone") or 0]
    arr = [lt.get("az", 0), lt.get("el", 0), lt.get("pos", [0, 0, 0])[0], lt.get("pos", [0, 0, 0])[1], lt.get("pos", [0, 0, 0])[2],
           lt.get("at", [0, 0, 0])[0], lt.get("at", [0, 0, 0])[1], lt.get("at", [0, 0, 0])[2], lt.get("spot_exp", 0), lt.get("cone") or 0]
    return ", %d, %d, %d, %s, %s, %s, %s, %d, %d, {%s}" % (
        p.get("octaves", 0), p.get("stitch", 0), 1 if p.get("noise") == "fractal" else 0, d(p.get("seed", 0)), d(p.get("surface", 0)),
        d(p.get("kconst", 0)), d(p.get("spec_exp", 0)), lk, 1 if lt.get("cone") is not None else 0, ", ".join(d(v) for v in arr))


def emit_extra(p):
    """The fields of the stage 3 primitives, after `mode`: edge, orders, target, divisor, bias, preserve, scale, channels, radii, op."""
    k = p["kind"]
    ox, oy = p.get("order", (0, 0))
    tx, ty = p.get("target", (0, 0))
    return ", %d, %d, %d, %d, %d, %s, %s, %d, %s, %d, %d, %s, %s, %d" % (
        EDGES[p.get("edge", "none")], ox, oy, tx, ty, d(p.get("divisor", 0)), d(p.get("bias", 0)), 1 if p.get("preserve") else 0,
        d(p.get("scale", 0)), p.get("xch", 0), p.get("ych", 0), d(p.get("rx", 0)), d(p.get("ry", 0)), 1 if p.get("op") == "dilate" else 0)


def emit_prim(p):
    ins = p["inputs"]
    kinds, idx = [0, 0, 0], [0, 0, 0]
    for n, spec in enumerate(ins):
        if spec[0] == "res":
            kinds[n], idx[n] = 3, spec[1]
        else:
            kinds[n], idx[n] = INKINDS[spec[0]]
    sub = p.get("sub")
    mask = 0
    subv = [0, 0, 0, 0]
    if sub:
        for k in range(4):
            if sub[k] is not None:
                mask |= 1 << k
                subv[k] = sub[k]
    k = p["kind"]
    fields = {
        "kind": KINDS[k], "space": SPACES[p.get("space")], "n_in": len(ins), "in_kind": kinds, "in_idx": idx,
        "sub_mask": mask, "sub": subv, "dx": p.get("dx", 0), "dy": p.get("dy", 0),
        "color": [0, 0, 0, 0], "color_space": SPACES[p.get("color_space", "srgb")] if "color" in p else 0, "opacity": p.get("opacity", 0),
        "mode": 0, "k": [0, 0, 0, 0], "nvals": 0, "vals": [0] * 20, "ttype": [0] * 4, "tcount": [0] * 4,
        "tvals": [[0] * 4 for _ in range(4)], "tparam": [[0] * 3 for _ in range(4)], "sx": p.get("sx", p.get("fx", 0)), "sy": p.get("sy", p.get("fy", 0)),
    }
    if "color" in p:
        fields["color"] = [F(v) for v in p["color"]]
    if "lcolor" in p:
        fields["color"] = [F(v) for v in p["lcolor"]] + [F(1)]
        fields["color_space"] = SPACES["srgb"]
    if k == "blend":
        fields["mode"] = p["mode"]
    if k == "composite":
        fields["mode"] = OPS[p["op"]]
        fields["k"] = p.get("k", [0, 0, 0, 0])
    if k == "matrix":
        fields["mode"] = MTYPES[p["type"]]
        fields["nvals"] = len(p["values"])
        for n, v in enumerate(p["values"]):
            fields["vals"][n] = v
    if k == "convolve":
        fields["nvals"] = len(p["kernel"])
        for n, v in enumerate(p["kernel"]):
            fields["vals"][n] = v
    if k == "transfer":
        for n, t in enumerate(p["funcs"]):
            fields["ttype"][n] = TTYPES[t[0]]
            if t[0] in ("table", "discrete"):
                fields["tcount"][n] = len(t[1])
                for q, v in enumerate(t[1]):
                    fields["tvals"][n][q] = v
            elif t[0] == "linear":
                fields["tparam"][n][0], fields["tparam"][n][1] = t[1], t[2]
            elif t[0] == "gamma":
                fields["tparam"][n] = [t[1], t[2], t[3]]

    def arr(vs):
        return "{" + ", ".join(d(v) for v in vs) + "}"

    extra = emit_extra(p)
    return ("{%d, %d, %d, {%s}, {%s}, %d, %s, %s, %s, %s, %d, %s, %s, %d, %s, {%s}, {%s}, {%s}, {%s}, %s, %s}" % (
        fields["kind"], fields["space"], fields["n_in"], ", ".join(map(str, kinds)), ", ".join(map(str, idx)),
        fields["sub_mask"], arr(fields["sub"]), d(fields["dx"]), d(fields["dy"]), arr(fields["color"]),
        fields["color_space"], d(fields["opacity"]), arr(fields["k"]), fields["nvals"],
        arr(fields["vals"]), ", ".join(map(str, fields["ttype"])), ", ".join(map(str, fields["tcount"])),
        ", ".join(arr(t) for t in fields["tvals"]), ", ".join(arr(t) for t in fields["tparam"]), d(fields["sx"]),
        d(fields["sy"])))


def header():
    cs = cases()
    lines = ["// Generated by tools/gen-filter-vectors.py (exact rationals; independent of the library).  Do not edit; run the",
             "// generator.  A layer is premultiplied sRGB RGBA; map is (a, b, c, d, e, f): x' = a x + b y + e, y' = c x + d y + f.",
             "#ifndef GHOTI_IO_GSHCPU_TEST_FILTER_VECTORS_H", "#define GHOTI_IO_GSHCPU_TEST_FILTER_VECTORS_H", "",
             "namespace filter_vectors {", "",
             "// kind: 1 offset, 2 flood, 3 merge, 4 blend, 5 composite, 6 color matrix, 7 component transfer, 8 blur, 9 drop shadow;",
             "// space: 0 inherit, 1 linearRGB, 2 sRGB; in_kind: 0 previous, 1 source graphic, 2 source alpha, 3 result in_idx;",
             "// mode: a blend mode (0 normal, 13 screen, 21 difference, 23 multiply), a composite operator, a matrix type; the",
             "// transfers' parameters are (slope, intercept) or (amplitude, exponent, offset).",
             "struct FPrim {", "  int kind, space, n_in;", "  int in_kind[3], in_idx[3];", "  int sub_mask;", "  double sub[4];",
             "  double dx, dy;", "  double color[4];", "  int color_space;", "  double opacity;", "  double k[4];", "  int nvals;",
             "  double vals[20];", "  int ttype[4], tcount[4];", "  double tvals[4][4];", "  double tparam[4][3];", "  double sx, sy;",
             "  int mode;", "  int edge, order_x, order_y, target_x, target_y;", "  double divisor, bias;", "  int preserve;", "  double scale;",
             "  int xch, ych;", "  double rx, ry;", "  int dilate;", "  int octaves, stitch, noise;", "  double seed, surface, kconst, spec_exp;",
             "  int light_kind, has_cone;", "  double light[10];", "};", "",
             "struct FCase {", "  const char * name;", "  int w, h;", "  double map[6];", "  int region_mode;  // 0 explicit, 1 auto",
             "  double region[4];", "  int space;  // the filter's: 1 linearRGB, 2 sRGB", "  int nprims;", "  const FPrim * prims;",
             "  const double * src;   // w * h * 4", "  const double * want;  // w * h * 4", "};", ""]
    for n, c in enumerate(cs):
        for kind in ("src", "want"):
            vals = []
            for p in (c[kind]):
                vals.extend(float(v) for v in p)
            lines.append("static const double kPix_%d_%s[] = {%s};" % (n, kind, ", ".join(repr(v) for v in vals)))
        lines.append("static const FPrim kPrims_%d[] = {" % n)
        for p in c["prims"]:
            lines.append("    " + emit_prim(p).rstrip("}") + ", %d%s%s}," % (mode_of(p), emit_extra(p), emit_extra2(p)))
        lines.append("};")
    lines.append("")
    lines.append("static const FCase kCases[] = {")
    for n, c in enumerate(cs):
        m = c["map"]
        region = c["region"]
        lines.append('    {"%s", %d, %d, {%s}, %d, {%s}, %d, %d, kPrims_%d, kPix_%d_src, kPix_%d_want},' % (
            c["name"], c["w"], c["h"], ", ".join(d(v) for v in (m.a, m.b, m.c, m.d, m.e, m.f)), 1 if region is None else 0,
            ", ".join(d(v) for v in (region or (0, 0, 0, 0))), SPACES[c["space"]], len(c["prims"]), n, n, n))
    lines += ["};", "", "}  // namespace filter_vectors", "", "#endif", ""]
    return "\n".join(lines)


def mode_of(p):
    if p["kind"] == "blend":
        return p["mode"]
    if p["kind"] == "composite":
        return OPS[p["op"]]
    if p["kind"] == "matrix":
        return MTYPES[p["type"]]
    return 0


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    path = os.path.join(here, "..", "tests", "filter_vectors.h")
    text = header()
    if "--check" in sys.argv:
        with open(path) as f:
            if f.read() != text:
                print("filter_vectors.h is not what gen-filter-vectors.py writes", file=sys.stderr)
                return 1
        print("filter vectors: current")
        return 0
    with open(path, "w") as f:
        f.write(text)
    print("filter vectors: wrote %d cases" % len(cases()))
    return 0


if __name__ == "__main__":
    sys.exit(main())

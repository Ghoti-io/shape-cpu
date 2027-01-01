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
 * Conversions between int64 and double that compile to no x87 instruction (AD-17): a 32-bit x86 target converts both ways
 * through the x87 stack, and from a double to an int64 through its control word as well.
 */
#ifndef GHOTI_IO_GSHCPU_INT64_DOUBLE_H
#define GHOTI_IO_GSHCPU_INT64_DOUBLE_H

#include <ghoti.io/shape-cpu/macros.h>

#include <ghoti.io/shape-geometry/hash.h>

#include <stdint.h>

/**
 * (double)v for every int64, made of its 32-bit halves.  The high half times 2^32 and the low half are both exact, so their
 * sum is rounded once, in the current rounding mode: the bits of the plain conversion.
 */
static inline __attribute__((always_inline)) double gshcpu_i64_to_double(int64_t v) {
  const int32_t hi = (int32_t)(v >> 32);
  const uint32_t lo = (uint32_t)v;
  return (double)hi * 4294967296.0 + ((double)(int32_t)(lo ^ UINT32_C(0x80000000)) + 2147483648.0);
}

/** (int64_t)v, truncating toward zero, for v in [-2^63, 2^63), read from its bits.  Outside that range, as for the cast, no result. */
static inline __attribute__((always_inline)) int64_t gshcpu_double_to_i64(double v) {
  const uint64_t bits = gshgeom_f64_bits(v);
  const int exponent = (int)((bits >> 52) & 0x7ff) - 1023;
  if (exponent < 0) {
    return 0;
  }
  const uint64_t mantissa = (bits & ((UINT64_C(1) << 52) - 1)) | (UINT64_C(1) << 52);
  const uint64_t magnitude = exponent <= 52 ? mantissa >> (52 - exponent) : mantissa << (exponent - 52);
  return (int64_t)(bits >> 63 ? 0u - magnitude : magnitude);
}

#endif /* GHOTI_IO_GSHCPU_INT64_DOUBLE_H */

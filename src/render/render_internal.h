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
 * The sink's internals, shared by its source files and read by its tests (which
 * link the static archive, where a hidden symbol resolves): the compositing
 * primitives (compose.c), the clipped scan converter (cover.c), the geometry of
 * an item (geometry.c), the workspace arena (arena.c) and the render (sink.c).
 * Nothing here is part of the library's interface.
 */

#ifndef GHOTI_IO_GSHCPU_RENDER_INTERNAL_H
#define GHOTI_IO_GSHCPU_RENDER_INTERNAL_H

#include <ghoti.io/shape-cpu/macros.h>

#include <ghoti.io/shape-cpu/core.h>
#include <ghoti.io/shape-cpu/render.h>

#include <ghoti.io/math/basic.h>
#include <ghoti.io/shape-geometry/flatten.h>
#include <ghoti.io/shape-geometry/stroke.h>
#include <ghoti.io/shape-scene/filter.h>
#include <ghoti.io/shape-scene/image.h>
#include <ghoti.io/shape-scene/image_paint.h>
#include <ghoti.io/shape-scene/projective.h>
#include <ghoti.io/shape-scene/list.h>
#include <ghoti.io/shape-scene/mask.h>
#include <ghoti.io/shape-scene/mesh.h>
#include <ghoti.io/shape-scene/paint.h>
#include <ghoti.io/shape-scene/resource.h>
#include <ghoti.io/shape-scene/sink.h>

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --- compositing (compose.c) ------------------------------------------------------ */

/** N1: `sat(x)`, @p x clamped to `[-2^64, 2^64]` (a value inside is returned bit for bit). */
double gshcpu_render_saturate(double x);

/** N1: `sat(c / a)` for a nonzero @p a, never forming an infinity (past the bound nothing is divided). */
double gshcpu_render_unpremultiply(double c, double a);

/** N2: an encoded component to linear light, in @p space (a concrete space). */
double gshcpu_render_decode(const GSHSCENE_Color_Space * space, double x);

/** N2: linear light to an encoded component. */
double gshcpu_render_encode(const GSHSCENE_Color_Space * space, double y);

/** A 3 by 3 matrix, row major (a struct, so that a const one can be passed in C17). */
typedef struct GSHCPU_Mat3 {
  double m[3][3];
} GSHCPU_Mat3;

/** N3: the matrix taking linear RGB of a gamut to XYZ (`GCOL_PRIMARIES_SRGB` to `_BT2020`). */
void gshcpu_render_rgb_to_xyz(int primaries, GSHCPU_Mat3 * out);

/** A conversion between two concrete spaces, prepared once (N3). */
typedef struct GSHCPU_Convert {
  int same;                 /* the spaces are equal: nothing is done */
  int matrix;               /* the gamuts differ: the two matrices apply */
  GSHSCENE_Color_Space from;
  GSHSCENE_Color_Space to;
  GSHCPU_Mat3 to_xyz;       /* the source gamut's */
  GSHCPU_Mat3 from_xyz;     /* the inverse of the destination gamut's */
} GSHCPU_Convert;

/** Prepare the conversion from @p from to @p to (both concrete). */
void gshcpu_render_convert_prepare(GSHCPU_Convert * c, const GSHSCENE_Color_Space * from, const GSHSCENE_Color_Space * to);

/** N3: a straight color.  @p in and @p out may be the same array. */
void gshcpu_render_convert_straight(const GSHCPU_Convert * c, const double in[3], double out[3]);

/** N3: a premultiplied value (un-premultiplied, converted, premultiplied again; alpha 0 gives 0). */
void gshcpu_render_convert_premultiplied(const GSHCPU_Convert * c, const double in[4], double out[4]);

/**
 * N5: `d = (1 - m) d + m op(s, d)`, componentwise; @p op a ::GSHSCENE_Composite.
 *
 * @return 1; or 0, with @p d untouched, for an operator it does not composite.  The caps claim exactly the operators
 *   it composites, so the planning pass refuses every other first and a render never meets one.
 */
int gshcpu_render_apply(double d[4], const double s[4], double m, uint32_t op);

/**
 * @p n pixels of a group's layer (@p src, four doubles each) composited onto @p dst with the operator @p op at the full weight,
 * each scaled by @p opacity first: for each pixel what ::gshcpu_render_apply gives with `m = 1`, in the same operations.  A
 * pixel of a bounded operator whose scaled source is all zero is left alone; @p touched (or NULL) is set where one is not.
 * The layer is already in the destination's space.
 */
void gshcpu_render_composite_row(uint32_t op, double opacity, const double * src, double * dst, size_t n, uint8_t * touched);

/** N4: nonzero for an operator with `op(0, D) = D` for every `D` (every blend mode, B3). */
int gshcpu_render_bounded(uint32_t op);

/** Nonzero for PDF's operators, which T3 and T5 give their own form: source-over and the blend modes. */
int gshcpu_render_pdf_operator(uint32_t op);

/**
 * KC4: the element step of a general layer.  @p l, the layer's value, becomes `sat((1 - shape)(L - Bk) + op_X(m S, Bk))` for PDF's
 * operators (`op_X(m S, Bk)` being what ::gshcpu_render_apply makes of @p bk, @p s, @p m and @p op, by B4), and
 * `sat((1 - m) L + m op(S, Bk))` for every other.  @p bk may be @p l itself; with `Bk = L` and `shape = m` the first is
 * ::gshcpu_render_apply's result bit for bit.
 *
 * @param s The opacity source, premultiplied.
 * @param m The weight the source takes in the composite (a fill's shape; a group's clips times a mask's shape value).
 * @param shape The element's shape `f` for the `(1 - f)` term: `m` for a fill and for every operator but PDF's, `m fg` for the
 *   pop of a group under one of PDF's.
 * @return 1; or 0, with @p l untouched, for an operator it does not composite.
 */
int gshcpu_render_element(double l[4], const double bk[4], const double s[4], double m, double shape, uint32_t op);

/* --- general layers (group.c; masks-images-patterns story M3) ----------------------------------------------- */

/**
 * KC4, KC3: one pixel of a general layer takes one element.  @p l is the layer's value, @p bk its backdrop for the element (the layer
 * itself, or its initial backdrop in a knockout group), @p ag the group alpha (NULL where the layer's alpha is it) and @p fg the group
 * shape (NULL where none is carried), @p s, @p m, @p shape and @p op as ::gshcpu_render_element.  An element of no shape, and a
 * bounded operator's source of nothing that cannot change the layer, are skipped (the definition's consequence: the plain step skips
 * the second too).
 *
 * @return 1 where the layer was composited; 0 where the element was skipped (the group shape is still stepped where it is
 *   carried); -1 for an operator it does not composite.
 */
int gshcpu_render_group_step(double l[4], const double bk[4], double * ag, double * fg, int knockout, const double s[4], double m,
    double shape, uint32_t op);

/**
 * KC6: the group's own result `G` from its layer's value @p l, its group alpha @p ag, and its initial backdrop @p l0 (in the group's
 * space): `sat(L - (1 - Ag) L0)` with alpha `Ag`; an @p isolated group's is its layer.
 */
void gshcpu_render_group_result(const double l[4], double ag, int isolated, const double l0[4], double g[4]);

/* --- masks (mask.c; masks-images-patterns story M2) -------------------------------------------- */

/**
 * A mask made ready for one masked group's pop (render.h, MC3): the waist's coefficients and spaces resolved once
 * (::gshscene_mask_resolve), the backdrop in the luminance space, and the conversion of the mask frame's space into it.
 * The value of every pixel of the pop is ::gshcpu_render_mask_value on this.
 */
typedef struct GSHCPU_Mask_Eval {
  const GSHSCENE_Resource * mask;  /* the transfer is the waist's: ::gshscene_mask_transfer */
  int alpha;                       /* ::GSHSCENE_MASK_ALPHA: the value is the picture's alpha */
  int identity;                    /* the transfer is the identity (FT-M2 may skip the call) */
  int shape;                       /* the value acts on the shape (::GSHSCENE_MASK_ACTS_ON_SHAPE), not the opacity */
  double k[3];                     /* MK3, as the waist resolves them */
  double backdrop[3];              /* the backdrop converted into the luminance space (N3) */
  GSHSCENE_Color_Space frame_space; /* R: the space of the mask frame */
  GSHCPU_Convert to_l;             /* R to L */
} GSHCPU_Mask_Eval;

/**
 * Make @p mask ready for a group that composites into a layer whose blend space is @p enclosing (a concrete space).
 *
 * @return 1; 0 where the waist cannot resolve it (a mask that is not one: the plan refused what it could not draw).
 */
int gshcpu_render_mask_prepare(GSHCPU_Mask_Eval * e, const GSHSCENE_Resource * mask, const GSHSCENE_Color_Space * enclosing);

/**
 * MC3: the mask's value `v` in `[0, 1]` for the premultiplied pixel @p g of the mask frame (in the frame's space), in `double`.
 * @p identity_tier: skip the transfer's call where it is the identity (FT-M2); the result is the same bit for bit.
 */
double gshcpu_render_mask_value(const GSHCPU_Mask_Eval * e, const double g[4], int identity_tier);

/** B1: nonzero for a blend mode (13 to 27). */
int gshcpu_render_blends(uint32_t op);

/** B7 to B9: the mixing function of blend mode @p op on straight colors, each component saturated. */
void gshcpu_render_mix(uint32_t op, const double cb[3], const double cs[3], double out[3]);

/** D8: the weight of a coverage under one more clip, `(m8 * c8 + 127) / 255`. */
uint32_t gshcpu_render_weigh(uint32_t m8, uint32_t c8);

/** The write to 8 bits: `floor(v * 255 + 1/2)` clamped to `[0, 255]`. */
uint8_t gshcpu_render_store8(double v);

/** The write to `float`: rounded once. */
float gshcpu_render_store_float(double v);

/**
 * Read pixel @p x of an 8-bit or float row of @p format as a premultiplied value.
 */
void gshcpu_render_load(GSHCPU_Format format, const unsigned char * row, size_t x, double out[4]);

/** Write the premultiplied value @p v as pixel @p x of a row of @p format. */
void gshcpu_render_store(GSHCPU_Format format, unsigned char * row, size_t x, const double v[4]);

/** Bytes of a pixel of @p format (4 or 16). */
size_t gshcpu_render_pixel_bytes(GSHCPU_Format format);

/* --- the clipped scan converter (cover.c) ------------------------------------------ */

/** A rectangle of whole pixels, half open (the same as a `GSHSCENE_Rect`). */
typedef GSHSCENE_Rect GSHCPU_Rect;

/** Nonzero if @p r is empty. */
int gshcpu_render_rect_empty(GSHCPU_Rect r);

/** The intersection. */
GSHCPU_Rect gshcpu_render_rect_meet(GSHCPU_Rect a, GSHCPU_Rect b);

/** The union (either may be empty). */
GSHCPU_Rect gshcpu_render_rect_join(GSHCPU_Rect a, GSHCPU_Rect b);

/* --- a group's filter (filter.c; shape-scene's filter.h, FL1 to FL20) ------------------------------------------------- */

/**
 * The doubles of scratch ::gshcpu_filter_apply needs for a canvas of @p width by @p height pixels: the result buffers the graph holds at
 * once, two temporaries, and the work lines.  `SIZE_MAX` when the size does not fit.
 */
size_t gshcpu_filter_scratch_doubles(const GSHSCENE_Filter * f, size_t width, size_t height);

/** The bounds a filter's image primitive holds to: the sink's IC9 limits (the most one pixel of an `AREA` image visits, and the most one primitive visits). */
typedef struct GSHCPU_Filter_Limits {
  uint64_t max_area_pixel_work;
  uint64_t max_image_work;
} GSHCPU_Filter_Limits;

/**
 * Run the filter @p f over @p layer: a canvas @p canvas of whole device pixels, four premultiplied `double`s each in @p layer_space,
 * which the filtered result replaces.  @p map is the group's composed map (the user space to the device), a scale, a mirror or a quarter
 * turn and a translation.  @p scratch holds @p scratch_doubles `double`s, at least ::gshcpu_filter_scratch_doubles of them.
 *
 * @param limits The image primitive's bounds (IC9); NULL for the defaults.
 * @param slots FL25: for each primitive, by its index, that draws a slot of the filter's picture, the slot's picture drawn over @p canvas (four
 *   premultiplied `double`s a pixel, in @p layer_space), which is the primitive's result (its subregion clips it); NULL for the others.
 *   NULL when the filter has no picture.
 * @param slot_count The number of entries of @p slots: the filter's primitive count.
 * @param dirty The pixels the result may touch: the region met with the canvas.
 * @return ::GSHCPU_OK; ::GSHCPU_ERR_UNSUPPORTED for a primitive, an edge mode or a map this build does not draw (the planning pass does not
 *   let one through); ::GSHCPU_ERR_LIMIT if the scratch is too small; ::GSHCPU_ERR_INVALID for a NULL.
 */
GSHCPU_Result gshcpu_filter_apply(const GSHSCENE_Filter * f, const GSHGEOM_Map * map, const GSHSCENE_Color_Space * layer_space,
    GSHCPU_Rect canvas, double * layer, double * scratch, size_t scratch_doubles, const GSHCPU_Filter_Limits * limits,
    const double * const * slots, size_t slot_count, GSHCPU_Rect * dirty);


/** The most a 26.6 coordinate of an item may be in magnitude: 2^24 pixels. */
#define GSHCPU_RENDER_COORD_LIMIT ((int64_t)1 << 30)

/**
 * A pixel coordinate as a double, through 32 bits: a 64-bit integer converts through the x87 on a 32-bit x86 build, which the
 * build refuses (its results would depend on the x87's precision control), and a coordinate is within GSHCPU_RENDER_COORD_LIMIT.
 */
static inline double gshcpu_render_i2d(int64_t v) {
  return (double)(int32_t)v;
}

/** A whole-valued double as a pixel coordinate, through 32 bits for the same reason; clamped to the coordinate limit, and NaN is its negative end. */
static inline int64_t gshcpu_render_d2i(double v) {
  const double limit = (double)GSHCPU_RENDER_COORD_LIMIT;
  if (!(v > -limit)) {
    v = -limit;
  } else if (v > limit) {
    v = limit;
  }
  return (int64_t)(int32_t)v;
}

/**
 * The coverage of the union of @p count flattened paths (their windings add) inside @p rect, by @p rule: what
 * gshcpu_coverage_fill gives for those pixels, wherever the paths lie.
 *
 * @param out `width * height` bytes of @p rect, row by row; written in full.
 * @param acc The cell accumulator: `2 * (width + 1) * GSHCPU_RENDER_BAND_ROWS` `int64_t`.
 * @param max_deposits The most cell deposits (a crossing of one cell with a nonzero height) allowed.
 * @param cells The deposits made, counted until the limit.
 * @return ::GSHCPU_OK; ::GSHCPU_ERR_LIMIT when a deposit would pass @p max_deposits (@p out is then not complete).
 */
GSHCPU_Result gshcpu_render_cover(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHGEOM_Fill_Rule rule,
    GSHCPU_Rect rect, uint8_t * out, int64_t * acc, uint64_t max_deposits, uint64_t * cells);

/**
 * ::gshcpu_render_cover over @p rect, with the cell deposits counted (and @p max_deposits met) over @p walk, which holds
 * @p rect (S4: the rectangle the whole render would draw of the item, so that the item's refusal does not depend on
 * the damage).  @p out is what ::gshcpu_render_cover over @p rect writes; @p cells is what it counts over @p walk.
 * @p rect may be empty (nothing is drawn, and @p walk is counted).
 */
/**
 * CU18: the dense sweep of @p paths with the magnitude fold and without the final shift, added into a shared plane.  @p plane holds a
 * `uint16` for each pixel of @p prect (row by row, `prect.x1 - prect.x0` to a row), which contains @p rect; each pixel of @p rect gets
 * `min(8192, plane + a)`, `a` the rule-reduced area of the paths there in units of 1/8192 of a pixel.  Otherwise as
 * ::gshcpu_render_cover_counted: @p walk, @p acc, @p max_deposits and @p cells are the same; ::GSHCPU_ERR_LIMIT past the cap.
 */
GSHCPU_Result gshcpu_render_cover_area(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHGEOM_Fill_Rule rule,
    GSHCPU_Rect rect, GSHCPU_Rect walk, uint16_t * plane, GSHCPU_Rect prect, int64_t * acc, uint64_t max_deposits,
    uint64_t * cells);

GSHCPU_Result gshcpu_render_cover_counted(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHGEOM_Fill_Rule rule,
    GSHCPU_Rect rect, GSHCPU_Rect walk, uint8_t * out, int64_t * acc, uint64_t max_deposits, uint64_t * cells);


/**
 * ::gshcpu_render_cover_counted, and for each pixel of @p rect the area its byte leaves out in @p rem (`gshcpu_fold_split`, fold.h):
 * the pixel's rule-reduced area in 1/8192 pixel is `32 * out + rem`.  The copies of a pattern's tile add these areas (PC4), so that a
 * pixel several cells share has the byte of the sum of their areas and not the sum of their bytes.  @p rem has the size of @p out.
 */
GSHCPU_Result gshcpu_render_cover_split(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHGEOM_Fill_Rule rule,
    GSHCPU_Rect rect, GSHCPU_Rect walk, uint8_t * out, uint8_t * rem, int64_t * acc, uint64_t max_deposits, uint64_t * cells);

/**
 * AA2, AA3 (shape-scene's list.h): the whole-or-nothing coverage of the union of @p count flattened paths (their windings add) inside
 * @p rect, by @p rule: each pixel of @p out is 255 when its center `(64 x + 32, 64 y + 32)` is inside by the exact winding of the edges,
 * a center on an edge or a vertex decided by the rule @p top_left picks (AA3): nonzero, the top-left rule, the winding of the point moved
 * by an infinitely small `(e, e^2)`; zero, the bottom-right rule, the winding of the point moved by `-(e, e^2)`; and 0 otherwise.  With @p mask (one flattened path, the nonzero rule: a pattern cell's quadrilateral) a pixel is 255 only where its center is
 * inside the mask too, by the same rule, so that the cells of a lattice meet at their edges without overlap or gap.  The arithmetic is
 * in `int64` and needs every point within ::GSHCPU_RENDER_COORD_LIMIT of the origin.
 *
 * The work is counted as the cell deposits of ::gshcpu_render_cover_counted are: a deposit is one edge's crossing of one row's center
 * line, in the rows of @p walk (which holds @p rect, S4), and a count past @p max_deposits is ::GSHCPU_ERR_LIMIT before anything is
 * written.  @p out is `width * height` bytes of @p rect, row by row, written in full; @p acc is as ::gshcpu_render_cover's.
 *
 * @param cells The deposits counted, up to a count past the cap.
 */
GSHCPU_Result gshcpu_render_cover_center(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHGEOM_Fill_Rule rule,
    const GSHGEOM_Flat_Path * mask, int top_left, GSHCPU_Rect rect, GSHCPU_Rect walk, uint8_t * out, int64_t * acc,
    uint64_t max_deposits, uint64_t * cells);

/** The memory and settings of the exact step (below). */
typedef struct GSHCPU_Exact GSHCPU_Exact;



/**
 * ::gshcpu_render_cover_counted for a stroke part under the nonzero rule, with the exact step (UC1 to UC7): where a cell
 * holds two or more pieces its coverage is the area of the union of what lies in it, not the saturating sum.  @p ex holds
 * the step's memory (its count arrays are as wide as @p walk); `NULL` is ::gshcpu_render_cover_counted.  A cell with more
 * pieces than `ex->max_pieces`, a winding past the bound, or a cell whose pieces do not reproduce the rasterizer's sums is
 * ::GSHCPU_ERR_LIMIT.
 */
GSHCPU_Result gshcpu_render_cover_exact(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHGEOM_Fill_Rule rule,
    GSHCPU_Rect rect, GSHCPU_Rect walk, uint8_t * out, int64_t * acc, uint64_t max_deposits, uint64_t * cells,
    GSHCPU_Exact * ex);

/**
 * A bound, from the edges alone, of the cell deposits of the paths over @p walk (what ::gshcpu_render_cover over
 * @p walk counts): never less than that count, and found without a pass over the cells.  It stops adding once it
 * passes @p limit (a result past @p limit says only that).  @p walk lies within ::GSHCPU_RENDER_COORD_LIMIT.
 */
uint64_t gshcpu_render_cells_bound(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHCPU_Rect walk,
    uint64_t limit);

/* --- the exact step (exact.c, cover.c; strokes story S4b, UC1 to UC11) ------------------------------------------ */

/**
 * One piece of an edge inside one cell of the accumulator, both ends in the cell's frame (26.6, `0..64`, y down), directed
 * along the contour.  A piece of nonzero height is a fragment; one of height 0 that touches the cell's left side is a flat
 * piece (UC2).
 */
typedef struct GSHCPU_Piece {
  uint8_t x0, y0, x1, y1;
} GSHCPU_Piece;

/**
 * What a group's pixel keeps of one member (CG7): the pixel's place in the group's rectangle, the member's number in the group, the
 * cover to the left of the pixel and the dense area there (as the step's cell takes them), and the member's pieces in the pixel, which are
 * `count` from `first` in the capture's array.
 */
typedef struct GSHCPU_Group_Record {
  uint32_t cell;
  uint32_t part;
  uint32_t first;
  uint32_t count;
  int64_t a_left;
  int64_t dense;
} GSHCPU_Group_Record;

/**
 * The records a group's sweeps keep for the pixels that hold two or more pieces of the group in all (CG7), and the marks that choose
 * them.  The arrays are the caller's, of the capacities named; a sweep that would pass them is ::GSHCPU_ERR_LIMIT.
 * `mark` has a byte for each pixel of `rect`: the low seven bits count the pieces of the group in the pixel (held at 127), the high bit
 * says a member without a piece in the pixel covers it whole.
 */
typedef struct GSHCPU_Group_Capture {
  GSHCPU_Group_Record * records;   /* room for `piece_cap` records: a record keeps at least one piece */
  size_t record_n;
  GSHCPU_Piece * pieces;
  size_t piece_cap, piece_n;
  uint8_t * mark;
  GSHCPU_Rect rect;
  uint32_t part;   /* the member being swept */
  uint8_t min_pieces; /* a pixel is kept when the marks count at least this many pieces: 0 is 2, a union of plain members', whose pixels with one piece the dense sum settles; 1 for a group with a member of several parts */
} GSHCPU_Group_Capture;

#define GSHCPU_GROUP_FULL 0x80u /* set by the second pass; the first pass's counts never carry into it */
#define GSHCPU_GROUP_COUNT 0x7fu

/**
 * The first pass of a union group's member (CG7): the pieces of @p paths in each pixel of @p rect counted into the marks of
 * @p cap (the member's rectangle lies in `cap->rect`), nothing drawn.  @p ex is the group's exact memory.  A pixel with more pieces
 * of this member than `ex->max_pieces`, or a count of cells past @p max_deposits, is ::GSHCPU_ERR_LIMIT.
 */
GSHCPU_Result gshcpu_render_cover_marks(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHCPU_Rect rect, GSHCPU_Group_Capture * cap,
    GSHCPU_Exact * ex, uint64_t max_deposits, uint64_t * cells);

/**
 * The second pass of a union group's member (CG7): as ::gshcpu_render_cover_area, the rule-reduced area of each pixel of @p rect added
 * into @p plane (held at 8192), and in addition the high mark of a pixel the member covers whole without a piece in it, and a record
 * (see ::GSHCPU_Group_Record) of the member's pieces in every pixel the first pass's marks chose (two or more pieces of the group).
 * ::GSHCPU_ERR_LIMIT also when the capture is full.
 */
GSHCPU_Result gshcpu_render_cover_group(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHGEOM_Fill_Rule rule, GSHCPU_Rect rect,
    uint16_t * plane, GSHCPU_Rect prect, GSHCPU_Group_Capture * cap, GSHCPU_Exact * ex, int64_t * acc, uint64_t max_deposits,
    uint64_t * cells);

/**
 * The sign `eps` of the expansion's orientation (UC4): `w = eps W` where `W` counts an edge directed down +1 and `w` is 1
 * inside a positively wound piece.  Positive winding goes from +x toward +y around the inside (shape-geometry's orient.h),
 * so the edge on the left of a piece's inside is directed up and `W` is -1 there.
 */
#define GSHCPU_RENDER_EXACT_EPS (-1)

/** The most pieces a cell may be allowed to hold: `GSHCPU_Limits.max_exact_fragments` is accepted up to this. */
#define GSHCPU_EXACT_FRAGMENTS_CEILING ((uint64_t)1 << 20)

/** The smallest pool of pieces a render keeps for the cells of one window (a cell holds at most `max_exact_fragments`). */
#define GSHCPU_EXACT_PIECES_MIN 4096u

/** What ::gshcpu_exact_cell reports. */
enum {
  GSHCPU_EXACT_OK = 0,
  GSHCPU_EXACT_LIMIT,    /* the cell's crossings past the budget (UC19) or a winding past the internal limit: the sink's resource limit */
  GSHCPU_EXACT_IDENTITY  /* the cell's pieces do not reproduce what the rasterizer summed: a defect, refused rather than guessed */
};

/**
 * What the weight of a gap is: the overlap `(|w| - 1)^+` of one nonzero part (UC6), UC8's area of the three parts' region, or
 * (in an aligned stroke) the area of the clip's own region by its rule, where the clip alone has pieces in a cell.
 */
enum { GSHCPU_EXACT_OVERLAP = 0, GSHCPU_EXACT_UNION3 = 1, GSHCPU_EXACT_REGION = 2, GSHCPU_EXACT_GROUP = 3 };

/**
 * ::GSHCPU_EXACT_GROUP (a union clip's general tier, story A3b, CG5): the area of the union of the regions of up to
 * ::GSHCPU_EXACT_GROUP_PARTS parts, each region the points where the part's own rule holds at the part's own winding (nonzero, or
 * odd).  The parts are the members that have pieces in the cell; a part's orientation is arbitrary.
 */
#define GSHCPU_EXACT_GROUP_PARTS 1024u

/**
 * The most the winding of a part may be in magnitude at the top of a cell's left side (UC20): the sum of everything left of
 * the cell, and in a render of at most `GSHCPU_EXACT_FRAGMENTS_CEILING` pieces of a cell a winding is held in an `int32_t`
 * with room to spare.  No outline measured comes within a thousandth of it; the weight of the sweep depends on whether a
 * winding is zero (or odd), never on how deep it is, so no depth is a reason to refuse a cell.
 */
#define GSHCPU_EXACT_WINDING_LIMIT ((int64_t)1 << 28)

/** The largest ::GSHCPU_Limits.max_exact_crossings the sink accepts: 2^32.  A larger value is refused at sink creation. */
#define GSHCPU_EXACT_CROSSINGS_CEILING ((uint64_t)1 << 32)

/** A fragment oriented top to bottom: its upper end, `dx` to its lower end, its height, sign and multiplicity (UC13). */
typedef struct GSHCPU_Exact_Frag {
  int16_t px, py;
  int16_t dx, dy;
  int8_t s;       /* +1 when the contour goes down along it */
  uint16_t part;
  uint32_t mu;    /* the equal copies of the segment it stands for */
} GSHCPU_Exact_Frag;

/** The winding of the gap before a fragment (the three parts' components) and its weight (UC15), in a slab's order. */
typedef struct GSHCPU_Exact_Gap {
  int32_t w[3];
  int32_t om;
} GSHCPU_Exact_Gap;

/**
 * The gap of a ::GSHCPU_EXACT_GROUP slab (CG5), the same size as ::GSHCPU_Exact_Gap so that the two share the scratch's array: the number
 * of parts whose rule holds in the gap (`om` is 2 when it is not zero), and the winding, in the gap, of the part of the fragment on
 * its left (`wl`) and of the fragment on its right (`wr`), which is all an exchange of two neighbours needs to know of the windings.
 */
typedef struct GSHCPU_Exact_UGap {
  int32_t cnt;
  int32_t wl;
  int32_t wr;
  int32_t om;
} GSHCPU_Exact_UGap;

/**
 * One cell's working memory, carved from a block of ::gshcpu_exact_scratch_bytes (per piece slot of the cell: the piece's key,
 * the fragment, its offset in the slab, five lists of ids (the fragments by their tops, the order carried, the order being
 * made, the starters and a sort's second half), a gap, and the heap of meetings with its places and the meeting of each pair).  The totals are
 * what the cells since the memory was set up did, for the tests and the census; the last cell's figures are in `last_*`.
 */
typedef struct GSHCPU_Exact_Scratch {
  size_t capacity;            /* pieces of the cell, all parts */
  GSHCPU_Exact_Frag * frag;
  int32_t * a;
  uint64_t * key;
  uint32_t * byy;
  uint32_t * ord;
  uint32_t * ord2;
  uint32_t * st;
  uint32_t * sc;
  GSHCPU_Exact_Gap * gap;     /* capacity + 1 */
  uint32_t * heap;
  uint32_t * hpos;
  uint32_t * evn;
  uint32_t * evd;
  int64_t last_wmax;          /* the largest winding the last cell met in magnitude */
  uint64_t last_pieces, last_distinct, last_slabs, last_crossings, last_events, last_end_evals;
  uint64_t events, end_evals, crossings; /* totals: exchanges at meetings, evaluations at a slab's end, meetings of the cells made */
  uint64_t pieces_max, distinct_max, crossings_max, wmax_max; /* the largest cell met */
} GSHCPU_Exact_Scratch;

/** Bytes of scratch for cells of up to @p max_pieces pieces in each of @p parts parts (1 or 3). */
size_t gshcpu_exact_scratch_bytes(uint64_t max_pieces, int parts);

/** Carve @p s from @p memory (@p gshcpu_exact_scratch_bytes bytes). */
void gshcpu_exact_scratch_init(GSHCPU_Exact_Scratch * s, void * memory, uint64_t max_pieces, int parts);

/**
 * The scratch of ::GSHCPU_EXACT_GROUP cells (CG8): the scratch of one part's cell for as many pieces as the cell may hold in all
 * (`base`, first so that a pointer to it is a pointer to the whole), and, for each of up to `parts_cap` parts, the record of its steps
 * and windings that the three-part cells keep in the step's own frame; and the gaps of a group, in the base's memory.  It is a separate
 * type so that the memory of a render with no union is what it was.
 */
typedef struct GSHCPU_Group_Scratch {
  GSHCPU_Exact_Scratch base;
  GSHCPU_Exact_UGap * ugap;   /* the memory of base.gap, for a group's cells */
  size_t parts_cap;
  uint64_t * jm;              /* per part: bit h set when the steps of its winding on the left side at height h are valid */
  uint8_t * j64;
  int64_t * wtop;
  int64_t * wleft;
  int64_t * wind0;
  int32_t * cur;              /* per part: its winding in the gap being made */
  int32_t * jn;               /* parts_cap * 65: the steps */
  int32_t * mcnt;             /* per member (a member has at least one part: parts_cap of them at most): the parts of it inside, in the gap being made */
} GSHCPU_Group_Scratch;

/** Bytes of ::GSHCPU_Group_Scratch's arrays for cells of up to @p max_pieces pieces in all over up to @p max_parts parts. */
size_t gshcpu_exact_group_scratch_bytes(uint64_t max_pieces, size_t max_parts);

/** Carve @p gs from @p memory (::gshcpu_exact_group_scratch_bytes bytes, aligned to 16). */
void gshcpu_exact_group_scratch_init(GSHCPU_Group_Scratch * gs, void * memory, uint64_t max_pieces, size_t max_parts);

/** What the exact step is to compute for a cell. */
typedef struct GSHCPU_Exact_Params {
  int parts;                  /* 1, or 3 (body, aligned, clip) */
  int mode;                   /* GSHCPU_EXACT_OVERLAP or GSHCPU_EXACT_UNION3 */
  int eps[3];                 /* each part's orientation sign: `w = eps W` */
  int even_odd;               /* UNION3: the clip part's rule */
  int complement;             /* UNION3: the region is the clip's complement */
  uint64_t max_crossings;     /* UC19: a cell with more meetings than this is the limit; 0 is none (the tests' own) */
  const uint8_t * rule_of;    /* GROUP: for each of `parts` parts, 1 when its rule is even-odd (the region is the odd windings) and 0 for nonzero */
  GSHCPU_Group_Scratch * gscratch; /* GROUP: the scratch the cell is made with, of which the scratch handed to the step is the base */
  /**
   * GROUP: the members of the union, when a member is the intersection of several parts (clip_union.h, CI1): `member_of[part]` is the
   * member (0 to `members` - 1) a part belongs to and `member_size[m]` how many parts the cell holds of it.  The region of the union is the
   * set where some member has every one of its parts inside, each under its own rule.  NULL (with `members` 0) makes every part a member of its
   * own, the union of the parts, which is what the cell computed before a member could have several (the same code path is not taken).
   */
  const uint16_t * member_of;
  const uint16_t * member_size;
  size_t members;
} GSHCPU_Exact_Params;

/** One cell as the exact step sees it, per part: its pieces, the cover to its left and the dense area summed there. */
typedef struct GSHCPU_Exact_Cell {
  const GSHCPU_Piece * pieces[3];
  size_t count[3];
  int64_t a_left[3];          /* the sum of the covers of the cells strictly left of this one, the fold column included */
  int64_t dense[3];           /* `eps (accumulated - area)`: the dense doubled area of the part's winding, signed */
  /* GROUP: the same four, for each of `parts` parts (arrays of that many), in place of the three above */
  const GSHCPU_Piece * const * gpieces;
  const size_t * gcount;
  const int64_t * ga_left;
  const int64_t * gdense;
} GSHCPU_Exact_Cell;

/**
 * UC4 to UC7: the exact area of one cell.  @p out receives `2 O` in doubled units (OVERLAP: what the pieces share of the
 * dense area) or the doubled area of the region (UNION3).  @p work is incremented by the steps taken (SC11).
 *
 * @return ::GSHCPU_EXACT_OK, or one of the codes above.
 */
int gshcpu_exact_cell(const GSHCPU_Exact_Params * params, GSHCPU_Exact_Scratch * s, const GSHCPU_Exact_Cell * cell,
    int64_t * out, uint64_t * work);

/** The shape of ::gshcpu_exact_cell, for the hook below. */
typedef int (*GSHCPU_Exact_Cell_Fn)(const GSHCPU_Exact_Params * params, GSHCPU_Exact_Scratch * s,
    const GSHCPU_Exact_Cell * cell, int64_t * out, uint64_t * work);

/**
 * A test hook: when set, ::gshcpu_exact_cell calls it in place of the step (but for a ::GSHCPU_EXACT_GROUP cell, which the second engine does not have).  Nothing in the library sets it; a test program
 * sets it to a second engine (the earlier step, kept in the tests) to render the same list with both and compare the pixels
 * (the dual render).  Read without a lock: set it before the renders it is to apply to, from the thread that makes them.
 */
extern GSHCPU_Exact_Cell_Fn gshcpu_exact_hook;

/**
 * The most crossings a ::GSHCPU_EXACT_GROUP cell may have (CG6): the offset that makes the floor of an area come out right is `8 K + 2 E + 1` units of
 * `2^-30` for `K` meetings and `E` evaluations at slabs' ends, and it must stay under half a unit; `K` is held at `2^25` here (`E` is below `2^27`
 * for the largest cell), whatever UC19's budget the sink was given.  A test switch lowers it (the library never sets it).
 */
#define GSHCPU_EXACT_GROUP_CROSSINGS ((uint64_t)1 << 25)
extern uint64_t gshcpu_exact_group_crossings;

/**
 * The most pixels a group's rectangle may have in a union push (CG9): a kept record names its pixel by a 32-bit index.  A test switch lowers it
 * (the library never sets it).
 */
extern uint64_t gshcpu_union_pixels_max;

/**
 * A test switch: when nonzero the step checks itself as it goes (UC16 iii): each slab's order, after its meetings, is sorted
 * by the order at its end, and the meetings the sweep made equal the meetings the count found (UC19); a violation is
 * ::GSHCPU_EXACT_IDENTITY.  The library never sets it.
 */
extern int gshcpu_exact_check;
/** Test counters of the stroke sink: the bounds read from the cache, and the ones the check found different from a fresh one. */
extern unsigned long gshcpu_bound_cached;
extern unsigned long gshcpu_bound_mismatches;

/**
 * A test switch for cover.c's shortcuts: each bit set turns one off, and the coverage is the same either way.  The library never
 * sets it.  ::GSHCPU_COVER_NO_REPLAY: the exact step's windows cut the edges again to keep the pieces of their cells, as they
 * did before the first pass wrote them down; ::GSHCPU_COVER_NO_RANGES: a band visits every subpath of the outline.
 */
extern unsigned gshcpu_cover_shortcuts_off;
#define GSHCPU_COVER_NO_REPLAY 1u
#define GSHCPU_COVER_NO_RANGES 2u

/**
 * The meetings of a cell (UC19), counted without the area: the pieces of every part of @p cell collected as the step
 * collects them, and the inversions between each slab's order at its top and at its end summed.  @p crossings receives the
 * count, or a count past `params->max_crossings` at which it stopped, with ::GSHCPU_EXACT_LIMIT.  A cell that cannot pass
 * the budget (`n' (n' - 1) / 2` within it) is not counted and gives 0.  Reads no cover (`a_left`, `dense` unused).
 */
int gshcpu_exact_crossings(const GSHCPU_Exact_Params * params, GSHCPU_Exact_Scratch * s, const GSHCPU_Exact_Cell * cell,
    uint64_t * crossings, uint64_t * work);

/**
 * The fewest fragments a cell must hold to be able to pass a crossings budget (UC19): the least `n` with `n (n - 1) / 2 >
 * budget`, since two fragments meet once.  `UINT64_MAX` for no budget (0).  A cell with fewer pieces than this is never counted.
 */
uint64_t gshcpu_exact_cross_threshold(uint64_t budget);

/** The most work (SC11's units) one cell of @p pieces pieces and @p crossings meetings may cost (UC17): `W_cell`. */
uint64_t gshcpu_exact_cell_work_bound(uint64_t pieces, uint64_t crossings);

/**
 * The memory and the settings of the exact step inside a cover (cover.c): per accumulator cell the number of pieces,
 * a pool for the pieces of the cells of one window, and the scratch of ::gshcpu_exact_cell.
 */
struct GSHCPU_Exact {
  uint64_t max_pieces;        /* a cell with more pieces than this is refused (UC9) */
  uint64_t max_crossings;     /* ... and with more meetings (UC19) */
  int eps;                    /* the orientation sign of the part covered */
  uint32_t * count;           /* GSHCPU_RENDER_BAND_ROWS rows of the walk's width */
  uint32_t * slot;            /* the same: where a cell's pieces are in the pool */
  GSHCPU_Piece * pool;
  size_t pool_cap;            /* pieces */
  GSHCPU_Exact_Scratch scratch;
  uint16_t * union_k;         /* aligned strokes, the first of the three only: a cell's UC8 coverage, or 0xffff for none */
  uint16_t * clip_k;          /* ... and the clip's own coverage in a cell only it has pieces in, or 0xffff for none */
  int64_t * prefix;           /* ... and a row's running sums of cover, for each of the three parts */
  /* what happened, added to as covers run */
  uint64_t work;              /* SC11's units */
  uint64_t cells;             /* cells made exact */
  uint64_t failures;          /* IDENTITY results (a defect: the cover then refuses) */
  uint64_t replays;           /* windows whose pieces came from the first pass's log and not from cutting the edges again */
};

/**
 * The most work (SC11's units) the exact step may do in one item whose cells are capped at @p max_deposits, whose outlines
 * have at most @p max_points points and whose raster is at most @p max_dimension wide, with cells of at most
 * @p max_pieces pieces: held at `UINT64_MAX`.
 */
uint64_t gshcpu_exact_work_bound(uint64_t max_deposits, uint64_t max_points, uint64_t max_dimension, uint64_t max_pieces,
    uint64_t max_crossings);

/**
 * The bytes of the arrays of an ::GSHCPU_Exact for walks up to @p width cells wide and @p max_pieces.  @p parts is the
 * parts whose pieces its scratch holds at once: 1 for a part's own overlap, 3 for the cells of an aligned stroke where
 * the parts share a pixel (UC8, which also takes the arrays of its composition), 0 for none (the second and third part's
 * memory in an aligned stroke only keeps counts and pieces).
 */
size_t gshcpu_exact_bytes(size_t width, uint64_t max_pieces, int parts);

/** Set @p ex up over @p memory (::gshcpu_exact_bytes bytes, aligned to 16). */
void gshcpu_exact_init(GSHCPU_Exact * ex, void * memory, size_t width, uint64_t max_pieces, int parts);

/**
 * The bytes of the memory of a group's sweeps and cells (CG8): an ::GSHCPU_Exact for walks up to @p width wide and cells of up to
 * @p max_pieces pieces in all, and a ::GSHCPU_Group_Scratch for up to @p max_parts parts.
 */
size_t gshcpu_exact_group_bytes(size_t width, uint64_t max_pieces, size_t max_parts);

/**
 * Set @p ex and @p gs up over @p memory (::gshcpu_exact_group_bytes bytes, aligned to 16) for a group's sweeps; `ex->scratch` is a copy of
 * `gs->base`, so that the sweeps' log and the cells' step use the same arrays.
 */
void gshcpu_exact_group_init(GSHCPU_Exact * ex, GSHCPU_Group_Scratch * gs, void * memory, size_t width, uint64_t max_pieces, size_t max_parts);

/** The place a cell has in the pool when none of its pieces are kept. */
#define GSHCPU_EXACT_NO_SLOT UINT32_MAX

/** One part of an aligned stroke for ::gshcpu_render_cover_aligned (body, aligned, clip: the order of GSHCPU_STROKE_*). */
typedef struct GSHCPU_Aligned_Input {
  const GSHGEOM_Flat_Path * path;  /* NULL when the part is absent */
  GSHCPU_Rect walk;                /* the cells counted: holds the rectangle drawn */
  GSHGEOM_Fill_Rule rule;
  int64_t * acc;                   /* the part's accumulator, as ::gshcpu_render_cover_counted's */
  uint8_t * out;                   /* the part's coverage over the rectangle drawn, row by row */
  GSHCPU_Exact * ex;               /* the part's exact memory; the first part's holds the step's scratch for three parts */
} GSHCPU_Aligned_Input;

/**
 * UC8: the coverage of an aligned stroke over @p joint, the three parts covered together a band at a time, written to
 * @p result: in a cell where two of them have pieces the area of `{w_b != 0} U ({w_a != 0} & F')` with `F'` the clip's
 * region (or its complement when @p complement), exactly; in every other the three coverages composed as SC5 does
 * (::gshcpu_render_stroke_compose), each part's own overlap made exact.  The parts' own coverages are left in
 * their `out`.  The cells are counted over each part's walk and met against @p max_deposits together.
 *
 * @return ::GSHCPU_OK or ::GSHCPU_ERR_LIMIT (the cell cap, the pieces of a cell, a winding, the identity).
 */
GSHCPU_Result gshcpu_render_cover_aligned(const GSHCPU_Aligned_Input in[3], GSHCPU_Rect joint, int complement,
    uint8_t * result, uint64_t max_deposits, uint64_t * cells);

/* --- the workspace arena (arena.c) ------------------------------------------------- */

/**
 * A bump allocator over caller memory, or a measure of one over another allocator (`measure` set): every block
 * takes a 16-byte header and its size rounded up to 16; a free is kept; a realloc of the last block grows it in
 * place.  The measure gives the bytes the same calls take from an arena of unbounded size, which is the size that
 * makes an arena reproduce them exactly.
 */
typedef struct GSHCPU_Arena {
  unsigned char * base;     /* aligned to 16; NULL in a measure */
  size_t capacity;
  size_t used;
  size_t peak;
  void * last;              /* the last block handed out (its payload) */
  size_t last_offset;       /* where its header starts */
  const GSHGEOM_Allocator * measure; /* a measure: real memory comes from here */
  GSHGEOM_Allocator self;   /* this arena as an allocator */
} GSHCPU_Arena;

/** An arena over @p bytes at @p memory (aligned to 16 by the caller). */
void gshcpu_render_arena_init(GSHCPU_Arena * arena, void * memory, size_t bytes);

/** A measure over @p real. */
void gshcpu_render_arena_measure(GSHCPU_Arena * arena, const GSHGEOM_Allocator * real);

/** Start again from empty (the peak is kept). */
void gshcpu_render_arena_reset(GSHCPU_Arena * arena);

/**
 * Count a block of @p bytes at the top of @p arena in its peak without taking it (the measure of a filter's scratch, which a render takes
 * from the arena and gives back whole): the footprint a malloc of @p bytes would have.  0 where it does not fit a real arena.
 */
int gshcpu_render_arena_charge(GSHCPU_Arena * arena, size_t bytes);

/** What a block of @p bytes takes of an arena: its payload rounded up to 16 and the 16-byte header; SIZE_MAX where that overflows. */
size_t gshcpu_render_arena_footprint(size_t bytes);

/** Release everything allocated after the arena held @p mark bytes (its `used` then): what a pass of a pattern's tile does between copies, so that the item that is painted with the pattern keeps its own memory. */
void gshcpu_render_arena_rewind(GSHCPU_Arena * arena, size_t mark);

/* --- the geometry of one item (geometry.c) ------------------------------------------- */

/** What became of one glyph of a run from a font (glyph.h): its entry, if it has one. */
typedef struct GSHCPU_Glyph_Note {
  uint32_t entry_class; /* 0, HINT_STATUS or REFUSED */
  uint32_t reason;
} GSHCPU_Glyph_Note;

/** An item's flattened paths in device space. */
typedef struct GSHCPU_Item_Geometry {
  GSHGEOM_Flat_Path ** paths; /* one per path or glyph; NULL entries are none */
  size_t count;
  size_t points;              /* their points */
  GSHCPU_Rect box;            /* the pixels their points touch (empty for none) */
  int has_lattice;            /* 1 when some path has a point */
  int64_t lattice[4];         /* x0, y0, x1, y1: the least and greatest of their points, in 26.6 (CU24: a font member's box) */
  GSHCPU_Glyph_Note * notes;  /* a run from a font: one per glyph (count of them); else NULL */
} GSHCPU_Item_Geometry;

/**
 * Convert and flatten the resource of a fill or clip push: @p chain holds the maps of the enclosing instances, room
 * for two more, and @p count of them are set (the item's map is added here, and a glyph's translation).  A run
 * from a font goes by its route (glyph.h): the fast tier's device path from the face's provider, or the unhinted
 * outline under the glyph's map; what became of each glyph is in `notes`, and a refused glyph has no path.
 *
 * @return ::GSHCPU_OK; ::GSHCPU_ERR_OOM; ::GSHCPU_ERR_LIMIT for anything else that stops it (the sink's resource
 *   limits: a map, a coordinate, the points); on failure @p out holds what must still be released.
 */
GSHCPU_Result gshcpu_render_geometry(const GSHSCENE_Item * item, GSHGEOM_Map * chain, size_t count,
    const GSHGEOM_Map * target, const GSHGEOM_Allocator * alloc, const GSHGEOM_Limits * limits,
    GSHCPU_Item_Geometry * out);

/** The route of a fill or clip push of a run from a font under the maps of @p chain (as above); 0 for any other item. */
int gshcpu_render_glyph_route(const GSHSCENE_Item * item, GSHGEOM_Map * chain, size_t count, const GSHGEOM_Map * target,
    GSHSCENE_Glyph_Route * out);

/** Release what ::gshcpu_render_geometry made. */
void gshcpu_render_geometry_release(GSHCPU_Item_Geometry * g, const GSHGEOM_Allocator * alloc);

/* --- gradients (gradient.c; color-paint story P2) ------------------------------------------ */

/** The parameter a sink takes at the ends of the double's reach (P2-4): `2^431`, past every `t` G14 allows. */
#define GSHCPU_RENDER_T_LIMIT 0x1p431

/**
 * A stop of a resolved color line: what gshscene_gradient_resolve writes (its offset and straight color in the
 * interpolation space), made in place its interpolant (G4: premultiplied when the gradient is) in `rgba`.
 */
typedef GSHSCENE_Resolved_Stop GSHCPU_Stop;

/**
 * The constants of the single-precision rows of a gradient padded at both ends (gradient.c), made once when the gradient is prepared:
 * a row sets only where it starts (x0, y0 or ua0).
 */
typedef struct GSHCPU_Row_F {
  uint32_t kind;
  int a_zero;        /* radial: a is zero */
  float x0, y0, dx, dy;
  float n0, n1, r0, dr, ra, r0dr, r0sq;
  float ua0, ub;     /* linear: the offset of a pixel is ua0 + ub k, already in table points */
  float turn, a0, k; /* sweep: the angle's unit, a0, 1 / (a1 - a0) */
  float first, scale;
} GSHCPU_Row_F;

/** A gradient prepared for one fill: its inverse map, its kind's constants and its color line. */
typedef struct GSHCPU_Gradient {
  uint32_t kind;
  uint32_t extend_start, extend_end; /* G5: each end's mode */
  uint32_t premultiplied;
  uint32_t unit;             /* sweep: the angle unit */
  int degenerate;            /* G10 by this sink's arithmetic (the plan's notice skips these first) */
  double inv[6];             /* p = L^-1 (q - t): inv[0..3] row major, inv[4..5] the composed map's translation */
  double p[2];               /* p0, c0 or the center */
  double n[2];               /* linear: n_d; radial: c1 - c0 */
  double den;                /* linear: (p1 - p0) . n_d, from its exact value */
  double r0, dr, a;          /* radial: r0, r1 - r0, |c1 - c0|^2 - (r1 - r0)^2 (zero exactly when it is) */
  double a0, a1, turn;       /* sweep: the angles and one turn in their unit */
  const GSHCPU_Stop * stops;
  size_t count;
  double o_first, o_last, period;
  double inv_period, scale;  /* 1 / period, and the table's points to a unit of the parameter (the fast fill coverage's) */
  double alpha;              /* the paint's alpha multiplier (G12) */
  double dt_dx;              /* linear: the parameter's step to the next pixel to the right */
  GSHCPU_Row_F rowf;         /* the constants of the single-precision rows */
} GSHCPU_Gradient;

/** Make @p count resolved stops, in place, their interpolants (G4). */
void gshcpu_render_gradient_stops(GSHCPU_Stop * stops, size_t count, uint32_t premultiplied);

/**
 * Prepare @p g (its stops' interpolants @p stops, sorted) for a fill whose chain composes to @p composed (the target's
 * map last, the gradient's map first).
 *
 * @return ::GSHCPU_OK; ::GSHCPU_ERR_LIMIT where the composed map's inverse is not finite or its determinant is zero in
 *   doubles (the sink's own limit, S6).
 */
GSHCPU_Result gshcpu_render_gradient_prepare(GSHCPU_Gradient * out, const GSHSCENE_Gradient * g,
    const GSHCPU_Stop * stops, const GSHGEOM_Map * composed, double alpha);

/** Nonzero if the centers of @p r's pixels map into G14's sampling domain (half of it, for the rounding between). */
int gshcpu_render_gradient_in_domain(const GSHCPU_Gradient * g, GSHCPU_Rect r);

/** The gradient-space point of the device point (@p qx, @p qy). */
void gshcpu_render_gradient_unmap(const GSHCPU_Gradient * g, double qx, double qy, double * px, double * py);

/** G7 to G9: the parameter at gradient-space point (@p px, @p py); 0 where nothing is drawn (G8's outside, G10). */
int gshcpu_render_gradient_param(const GSHCPU_Gradient * g, double px, double py, double * t);

/** G4, G5, G12: the straight color at @p t in the interpolation space, its alpha times the paint's. */
void gshcpu_render_gradient_color(const GSHCPU_Gradient * g, double t, double out[4]);

/** Both: the straight color at device point (@p qx, @p qy); 0 where nothing is drawn. */
int gshcpu_render_gradient_at(const GSHCPU_Gradient * g, double qx, double qy, double out[4]);

/** The entries after the first of a gradient's color table (the fast fill coverage): the line is sampled at `n + 1` points. */
#define GSHCPU_RENDER_GRADIENT_TABLE 1024u
/** The index ::gshcpu_render_gradient_table_row gives a pixel the gradient draws nothing at. */
#define GSHCPU_RENDER_GRADIENT_NONE UINT32_MAX

/**
 * The color line of @p g sampled at `GSHCPU_RENDER_GRADIENT_TABLE + 1` points of its extent: in @p out, four doubles each, the
 * color at the point converted by @p c to the layer's space and premultiplied (what a pixel's source is), the first and
 * the last at the line's ends.  The table stands in for G4, G5 and G12 up to the spacing of its points.
 */
void gshcpu_render_gradient_table(const GSHCPU_Gradient * g, const GSHCPU_Convert * c, double * out);

/**
 * The table index of each of the @p count pixels of row @p qy from @p qx0 (centers one apart) where @p cov is not 0, else
 * ::GSHCPU_RENDER_GRADIENT_NONE, which is also where the gradient draws nothing.
 */
void gshcpu_render_gradient_table_row(const GSHCPU_Gradient * g, double qx0, double qy, size_t count, const uint8_t * cov,
    uint32_t * index);

/** Turn the vector kernel of ::gshcpu_render_gradient_table_row off (0) or on (1, the default): a test's way to compare it with its scalar twin. */
void gshcpu_render_gradient_vector(int enable);

/* --- meshes (mesh.c; shape-scene's mesh.h, ME1 to ME7) -------------------------------------- */

/** The rows a mesh's colors are made for at once. */
#define GSHCPU_RENDER_MESH_ROWS 16
/** The most a flattened patch is from its surface, in pixels. */
#define GSHCPU_RENDER_MESH_TOLERANCE 0.125

/** A mesh prepared for one fill: the composed map, its color line, and the band of rows last made. */
typedef struct GSHCPU_Mesh {
  const GSHSCENE_Resource * resource;
  GSHSCENE_Mesh m;
  GSHGEOM_Map composed;             /* mesh space to the frame's pixels */
  GSHCPU_Gradient line;             /* the color line, when the corners carry parameters */
  GSHCPU_Convert conv;              /* the interpolation space to the layer's */
  double alpha;                     /* the paint's alpha multiplier */
  const GSHSCENE_Color * foreground;
  const GSHSCENE_Resource * palette;
  const GSHSCENE_Color_Space * target_space;
  GSHCPU_Rect rect;                 /* the pixels the fill may ask for */
  double * band;                    /* GSHCPU_RENDER_MESH_ROWS rows of rect's width: premultiplied sources, alpha -1 for nothing */
  int64_t band_y;                   /* the first row of the band; INT64_MIN before the first */
} GSHCPU_Mesh;

/**
 * Prepare @p out to paint @p rect with @p resource under @p composed (the mesh's map first), its color line's interpolants
 * @p stops (NULL with corner colors), @p space the interpolation space and @p layer the layer's.  @p band holds
 * `4 * GSHCPU_RENDER_MESH_ROWS` doubles a column of @p rect.
 *
 * @return ::GSHCPU_OK; ::GSHCPU_ERR_LIMIT where the composed map takes a point out of the doubles.
 */
GSHCPU_Result gshcpu_render_mesh_prepare(GSHCPU_Mesh * out, const GSHSCENE_Resource * resource,
    const GSHGEOM_Map * composed, const GSHCPU_Stop * stops, const GSHSCENE_Color_Space * space,
    const GSHSCENE_Color_Space * layer, const GSHSCENE_Color_Space * target_space, const GSHSCENE_Color * foreground,
    const GSHSCENE_Resource * palette, double alpha, GSHCPU_Rect rect, double * band);

/**
 * Nonzero if painting @p rect with the mesh takes no more than @p limit: a unit for an element and each band of rows it is
 * looked at for, for each triangle of each band it meets, and for each pixel center of each triangle's box; and no patch
 * needs more cells than gshscene_mesh_tessellate makes.  A function of the mesh, the map and the rectangle only.
 * @p work gets the units when it fits.
 */
int gshcpu_render_mesh_fits(const GSHSCENE_Resource * resource, const GSHGEOM_Map * composed, GSHCPU_Rect rect,
    uint64_t limit, uint64_t * work);

/** The premultiplied source in the layer's space at the center of pixel (@p x, @p y); 0 where the mesh paints nothing. */
int gshcpu_render_mesh_at(GSHCPU_Mesh * g, int64_t x, int64_t y, double s[4]);

/* --- images (image.c; masks-images-patterns story I3) -------------------------------------- */

/** The inverse of @p f's 2x2 part scaled by the power of two of its largest entry (exact), and its translation: `p = L^-1 (q - t)`. @return 0 where it cannot be formed. */
int gshcpu_render_map_invert(const GSHGEOM_Map * f, double inv[6]);

/** `a b - c d`, the exact value rounded once (an exact sum of exact products): zero exactly when the value is. */
double gshcpu_render_det2(double a, double b, double c, double d);

/** The texels the last bilinear or bicubic pixel read, with the index of the first one: a magnified image reads the same block for several pixels in a row. */
typedef struct GSHCPU_Image_Block {
  int valid;
  int64_t i, j;
  double t[4][4][4]; /* [row][column][channel] of the texels (i - 1 + a, j - 1 + b) for cubic, (i + a, j + b) for linear */
  double lo[4], hi[4]; /* cubic: the channelwise extremes of the sixteen */
} GSHCPU_Image_Block;

/** The decode of an 8-bit sample the general tier computes, tabulated (FT-3). */
#define GSHCPU_IMAGE_LUT 256u

/** The taps one coordinate takes (IC6): the texel index it starts from and the weights of the filter at its fraction. */
typedef struct GSHCPU_Image_Taps {
  int64_t i;
  double w[4];
} GSHCPU_Image_Taps;

/** How an image is drawn: the general tier, or one of the shapes FT-1 and FT-2 detect. */
#define GSHCPU_IMAGE_GENERAL 0
#define GSHCPU_IMAGE_COPY 1
#define GSHCPU_IMAGE_DIAGONAL 2 /* image u depends on the pixel's x and v on its y */
#define GSHCPU_IMAGE_ANTI 3     /* image u depends on the pixel's y and v on its x */

/** Rows of an image whose sum over the window is kept for `AREA` under a repeating axis (a direct-mapped table). */
#define GSHCPU_IMAGE_ROW_SUMS 32u

/** The sum of one row of the window, premultiplied in the filter space (IC7), kept for the next pixel. */
typedef struct GSHCPU_Image_Row_Sum {
  int64_t row;
  int valid;
  double sum[4];
} GSHCPU_Image_Row_Sum;

/** An image paint prepared for one fill (IC1 to IC8): the image read in place, the edge modes, the filter chosen, the conversions and the inverse map. */
struct GSHCPU_Image;
/** The pixel function of a placed image: IC8's source of the pixel whose center is (qx, qy). */
typedef void (*GSHCPU_Image_Pixel_Fn)(struct GSHCPU_Image * im, double qx, double qy, double src[4]);

typedef struct GSHCPU_Image {
  const unsigned char * rows;  /* the first row; a row is stride bytes after the last */
  size_t stride;
  uint32_t width, height, layout, bits;
  int is_float, straight, alpha_only;
  uint32_t x0, y0, x1, y1;     /* the window, in texels */
  uint32_t extend_x, extend_y, filter;
  int convert_in;              /* the image's space is not the filter space (IP5) */
  int convert_out;             /* the filter space is not the layer's */
  GSHCPU_Convert in, out;
  double inv[6];               /* p = L^-1 (q - t), as ::gshcpu_render_map_invert writes it */
  double mult;                 /* the paint's alpha multiplier m */
  double tint[3];              /* an alpha-only image's tint, straight, in the layer's space */
  double tint_alpha;
  GSHCPU_Image_Pixel_Fn pixel; /* the specialization of gshcpu_render_image_at for this placement (set by gshcpu_render_image_tiers), or NULL */
  const double * lut;          /* FT-3: the decode of an 8-bit sample, or NULL */
  unsigned tiers;              /* GSHCPU_RENDER_TIER_*: the image tiers in force */
  int mode;                    /* GSHCPU_IMAGE_GENERAL, _COPY, _DIAGONAL or _ANTI */
  int64_t copy_dx, copy_dy;    /* FT-1: the texel under pixel (x, y) is (x - copy_dx, y - copy_dy) */
  GSHCPU_Image_Taps hoisted;   /* FT-2: the taps of the coordinate that depends on the row */
  double hoisted_key;          /* ... for the row whose center is this */
  int hoisted_valid;
  GSHCPU_Image_Block block;    /* the last block of texels a LINEAR or CUBIC pixel read (valid until the image is opened or its tier chosen again) */
  uint64_t visits;             /* texels read and cells clipped by `AREA`, counted whether or not a sum was kept (IC9) */
  GSHCPU_Image_Row_Sum row_sums[GSHCPU_IMAGE_ROW_SUMS];
} GSHCPU_Image;

/**
 * Read the image resource @p image for sampling: its window (all zero: the whole image), edge modes and filter, the filter
 * space (zero: the image's own, which is @p target_space where the image says zero) and the layer's space.
 * @return ::GSHCPU_OK; ::GSHCPU_ERR_INVALID (not an image, a window past it, an enum out of range); ::GSHCPU_ERR_UNSUPPORTED (a filter this build lacks).
 */
GSHCPU_Result gshcpu_render_image_open(GSHCPU_Image * im, const GSHSCENE_Resource * image, const uint32_t window[4],
    uint32_t extend_x, uint32_t extend_y, uint32_t filter, const GSHSCENE_Color_Space * filter_space,
    const GSHSCENE_Color_Space * target_space, const GSHSCENE_Color_Space * layer_space);

/** IC3: place the image under @p composed (`T I_1 .. I_k M G`).  @return 0 where its inverse cannot be formed. */
int gshcpu_render_image_place(GSHCPU_Image * im, const GSHGEOM_Map * composed);

/**
 * IC10: find the tier the placed image is drawn by among those of @p tiers that are on, and (FT-3) point the decode at @p lut,
 * a table of 256 doubles this fills, for an 8-bit image.  @return the `GSHCPU_RENDER_TIER_IMAGE_*` bits taken.
 */
unsigned gshcpu_render_image_tiers(GSHCPU_Image * im, unsigned tiers, double lut[GSHCPU_IMAGE_LUT]);

/**
 * @p v as a `double`, for a magnitude below 2^51 (a larger one is clamped to +-(2^51 - 1), the largest the 32-bit high part holds), without a 64-bit-integer-to-double
 * instruction: on i686 that is an x87 one (fild), which the determinism gate refuses. The value splits into a high part
 * (`v >> 20`, exact below 2^31 there) and the low 20 bits, each converted through a 32-bit integer (SSE2) and joined by
 * one exact scale and one exact sum, so the result is the nearest double, which here is the value itself.
 */
static inline double gshcpu_render_i64_to_double(int64_t v) {
  const int64_t limit = ((int64_t)1 << 51) - 1;
  if (v >= limit) {
    v = limit;
  } else if (v <= -limit) {
    v = -limit;
  }
  const int64_t hi = v >> 20; /* floor, so the low part is in [0, 2^20) */
  const int64_t lo = v - hi * ((int64_t)1 << 20);
  return (double)(int32_t)hi * 0x1p20 + (double)(int32_t)lo;
}

/**
 * @p w truncated toward zero, as an `int64_t`, for a magnitude below 2^40 (a larger one is clamped to +-2^40 and a NaN
 * is 0, where the cast is undefined). It is the conversion without a double-to-64-bit-integer instruction: on i686 that
 * is an x87 one, which the determinism gate refuses, so the magnitude splits into 20-bit halves by exact operations and
 * each half converts through a 32-bit integer (SSE2). Every coordinate of an image paint is far below the bound (the
 * sampling domain is 2^33 texels).
 */
static inline int64_t gshcpu_render_trunc_i64(double w) {
  if (w > -2147483648.0 && w < 2147483648.0) {
    return (int32_t)w; /* the common case: a 32-bit conversion truncates toward zero, and is the value the split below forms */
  }
  const double limit = 0x1p40;
  if (!(w > -limit && w < limit)) {
    return w > 0.0 ? (int64_t)1 << 40 : (w < 0.0 ? -((int64_t)1 << 40) : 0);
  }
  const int neg = w < 0.0;
  const double m = neg ? 0.0 - w : w;
  const double hi = gmath_floor(m * 0x1p-20);
  const double lo = m - hi * 0x1p20;
  const int64_t v = ((int64_t)(int32_t)hi << 20) + (int64_t)(int32_t)lo;
  return neg ? -v : v;
}

/**
 * `trunc_i64(gmath_floor(c))`, without the two calls: for a magnitude below 2^31 the 32-bit conversion truncates and one compare
 * steps a negative non-integer down to its floor.  Outside it (and for a NaN) the long form is taken.
 */
static inline int64_t gshcpu_render_floor_i64(double c) {
  if (c > -2147483648.0 && c < 2147483648.0) {
    const int32_t n = (int32_t)c;
    return (int64_t)n - ((double)n > c ? 1 : 0);
  }
  return gshcpu_render_trunc_i64(gmath_floor(c));
}

/**
 * `trunc_i64(-gmath_floor(-c))`: the ceiling as an integer.  Below 2^31 it is the truncation stepped up for a positive non-integer;
 * beyond it (and for a NaN) the long form is taken, which clamps where the short one does not apply.
 */
static inline int64_t gshcpu_render_ceil_i64(double c) {
  if (c > -2147483648.0 && c < 2147483648.0) {
    const int32_t n = (int32_t)c;
    return (int64_t)n + ((double)n < c ? 1 : 0); /* in 64 bits: 2^31 - 1 plus one */
  }
  return gshcpu_render_trunc_i64(-gmath_floor(-c));
}

/**
 * `trunc_i64(gmath_floor(c)) + (c > gmath_floor(c) ? 1 : 0)`: one past the last integer a span ending at @p c covers.  Below 2^31 that is
 * the ceiling; beyond it the long form is taken (a clamp of the floor, then a one that the clamp does not remove).
 */
static inline int64_t gshcpu_render_floor_up_i64(double c) {
  if (c > -2147483648.0 && c < 2147483648.0) {
    const int32_t n = (int32_t)c;
    return (int64_t)n + ((double)n < c ? 1 : 0); /* in 64 bits: 2^31 - 1 plus one */
  }
  return gshcpu_render_trunc_i64(gmath_floor(c)) + (c > gmath_floor(c) ? 1 : 0);
}

/** IC9: whether every point of the device rectangle @p r maps inside the sampling domain. */
int gshcpu_render_image_in_domain(const GSHCPU_Image * im, GSHCPU_Rect r);

/** IC8: the alpha multiplier @p m, and for an alpha-only image the tint (straight, in the layer's space) and its alpha. */
void gshcpu_render_image_source(GSHCPU_Image * im, double m, const double tint[3], double tint_alpha);

/** IC6: the filtered value at the image-space point (@p u, @p v), premultiplied in the layer's space, no multiplier; `NEAREST`, `LINEAR` or `CUBIC`. */
void gshcpu_render_image_point(const GSHCPU_Image * im, double u, double v, double out[4]);

/**
 * IC7: the filtered value of the parallelogram `origin + s ea + t eb`, s and t in [0, 1], in image space: the exact mean of
 * the extended image over it, premultiplied in the layer's space, no multiplier.  Only for the filter ::GSHSCENE_IMAGE_FILTER_AREA.
 */
void gshcpu_render_image_region(GSHCPU_Image * im, const double origin[2], const double ea[2], const double eb[2], double out[4]);

/**
 * IC9: the most texels and cells one pixel's `AREA` visits under the placed map, a function of the map and the window alone
 * (the bound the limits are asserted by).  @return 0 where the preimage of a pixel is past the sampling domain, and then
 * @p out is untouched.
 */
int gshcpu_render_image_area_bound(const GSHCPU_Image * im, uint64_t * out);

/** IC8: the source of the pixel whose center is the device point (@p qx, @p qy): premultiplied, in the layer's space, times the multiplier. */
void gshcpu_render_image_at(GSHCPU_Image * im, double qx, double qy, double src[4]);

/** IC5: the texel index tap @p k reads along the window `[lo, hi)` under @p mode, or -1 for the transparent texel of `NONE`. */
int64_t gshcpu_render_image_edge(int64_t k, int64_t lo, int64_t hi, uint32_t mode);

/** The value tap (@p tx, @p ty) reads, premultiplied in the filter space (IC4, IC5). */
void gshcpu_render_image_tap(const GSHCPU_Image * im, int64_t tx, int64_t ty, double out[4]);

/** The texel (@p ix, @p iy) of the window, premultiplied in the filter space (IC4). */
void gshcpu_render_image_window_texel(const GSHCPU_Image * im, uint32_t ix, uint32_t iy, double out[4]);

/** The texel (@p x, @p y) as IP4 decodes it, read the way the sink reads it; for the gate against ::gshscene_image_decode. */
void gshcpu_render_image_texel(const GSHCPU_Image * im, uint32_t x, uint32_t y, double out[4]);

/* --- strokes (stroke.c, stroke_cache.c; strokes story S4) -------------------------------------- */

/** Tiers a test can switch off to force the general tier (render.h, SC8).  Every tier is on by default. */
#define GSHCPU_RENDER_TIER_CACHE 1u   /* FT-1: the cached expansion */
#define GSHCPU_RENDER_TIER_SPARSE 2u  /* FT-2: the sparse composite of a solid single-part stroke */
/**
 * UC1 to UC11: the exact union coverage of a stroke.  Not an optimization (a render without it is the sum of partial
 * coverages that credits an overlap twice, the stopgap F4 bounded): the control of the gates, which show the bracket and
 * the union gate fail on the build that has it off.
 */
#define GSHCPU_RENDER_TIER_EXACT 4u
/**
 * UC8: the three parts of an aligned stroke covered together, a pixel two of them have pieces in the area of the region.
 * Off (with the exact step on), each part is exact for its own overlap and SC5's formula composes them, which treats the
 * three as independent: the control of the gate that holds a thin aligned stroke to the union.
 */
#define GSHCPU_RENDER_TIER_JOINT 8u
/** IC10, FT-1: an image drawn at an integer translation is a copy of its texels, for `NEAREST`, `LINEAR` and `AREA`. */
#define GSHCPU_RENDER_TIER_IMAGE_COPY 16u
/** IC10, FT-2: an image drawn under a scale, mirror or quarter turn finds the taps of the coordinate that depends on the row once for the row. */
#define GSHCPU_RENDER_TIER_IMAGE_SEPARABLE 32u
/** IC10, FT-3: an 8-bit sample is decoded through a table of the doubles the general tier computes. */
#define GSHCPU_RENDER_TIER_IMAGE_TABLE 64u
/** MC8, FT-M1: a pixel of a masked group's pop outside the mask frame's dirty rectangle takes the mask's outside value (MK5), found once for the pop. */
#define GSHCPU_RENDER_TIER_MASK_OUTSIDE 128u
/** MC8, FT-M2: an identity transfer is not called (the clamp remains). */
#define GSHCPU_RENDER_TIER_MASK_IDENTITY 256u
/**
 * A test switch, not a tier (it is not in ::GSHCPU_RENDER_TIERS_ALL or in the general tier): every layer, the root's too, composites
 * its elements by KC4's element step (render.h), the gate of KC9 that the plain step is the same function in the reals.
 */
#define GSHCPU_RENDER_FORCE_GENERAL 512u
/**
 * PC9, FT-P1: a pattern whose step vectors are whole device pixels is drawn by rendering one period of its lattice picture and reading the
 * rest of the layer from it by integer arithmetic (the cache of PC10 keeps the period under TIER_CACHE).  Off, the general tier draws every copy.
 */
#define GSHCPU_RENDER_TIER_PERIOD 1024u
/**
 * FT-U1 (CU22): a union clip whose members the planning predicate shows disjoint is drawn by summing the members' areas in a shared
 * plane and quantizing once.  Off, the sink does not claim ::GSHSCENE_CAP_CLIP_UNION, so every union clip is refused, `CLIP_UNION`.
 */
#define GSHCPU_RENDER_TIER_UNION 2048u
/**
 * CU25, CG10: the general tier of a union clip: any union, the members whose boxes overlap made exact by the exact step.  Off, the sink
 * does not claim ::GSHSCENE_CAP_CLIP_UNION_GENERAL and an overlapping union is refused, `UNION_OVERLAP`.  With FT-U1 off and this on, every union
 * (the disjoint ones too) is drawn by this tier: the switch that forces it, so that the two tiers can be compared on every input they share.
 * Both off, the sink claims neither capability.
 */
#define GSHCPU_RENDER_TIER_UNION_GENERAL 4096u
/**
 * A test switch, not a tier (as ::GSHCPU_RENDER_FORCE_GENERAL): the general tier takes the members of a union as one group (CG2), so the
 * exact step is made to compute the union of members whose boxes are disjoint, where it must give the fast tier's areas.  Only a member
 * that does not overlap itself inside a pixel is the same either way (CG3), which is what the gate that uses it draws.
 */
#define GSHCPU_RENDER_FORCE_ONE_GROUP 8192u
#define GSHCPU_RENDER_TIERS_ALL \
  (GSHCPU_RENDER_TIER_UNION | GSHCPU_RENDER_TIER_UNION_GENERAL | GSHCPU_RENDER_TIER_CACHE | GSHCPU_RENDER_TIER_SPARSE | GSHCPU_RENDER_TIER_EXACT | GSHCPU_RENDER_TIER_JOINT | \
      GSHCPU_RENDER_TIER_IMAGE_COPY | GSHCPU_RENDER_TIER_IMAGE_SEPARABLE | GSHCPU_RENDER_TIER_IMAGE_TABLE | \
      GSHCPU_RENDER_TIER_MASK_OUTSIDE | GSHCPU_RENDER_TIER_MASK_IDENTITY | GSHCPU_RENDER_TIER_PERIOD)
/** What the general tier is: the coverage (the exact step and UC8, and the general tier of a union clip), none of the fast tiers. */
#define GSHCPU_RENDER_TIERS_GENERAL (GSHCPU_RENDER_TIER_EXACT | GSHCPU_RENDER_TIER_JOINT | GSHCPU_RENDER_TIER_UNION_GENERAL)

/**
 * What a sink counted (render.h, SC7, SC8): how often each tier was taken.  A test reads it after the renders it
 * made, to show a tier taken; the counts are kept under the cache's lock.
 */
typedef struct GSHCPU_Render_Counters {
  uint64_t strokes;          /* strokes drawn (their expansion drew something) */
  uint64_t cache_hits;       /* FT-1: an expansion found in the cache */
  uint64_t cache_misses;     /* an expansion made because the cache had none */
  uint64_t cache_kept;       /* ... and kept */
  uint64_t cache_evictions;  /* entries dropped to make room, by an eviction or by the sink's destruction */
  uint64_t cache_scanned;    /* entries looked at by the walks that make room: the work of eviction */
  uint64_t cache_probed;     /* entries compared with a stroke's key by a look up or a store: the work of the table */
  uint64_t sparse_hairline;  /* FT-2 for a solid hairline (device width 1) */
  uint64_t sparse_plain;     /* FT-2 for any other solid stroke */
  uint64_t exact_cells;      /* cells the exact step made exact (UC3), whichever part or parts */
  uint64_t exact_failures;   /* cells whose pieces did not reproduce the rasterizer's sums (UC4): a defect, refused */
  uint64_t exact_events;     /* exchanges of neighbours at their meetings (UC14), over the cells made exact */
  uint64_t exact_end_evals;  /* evaluations of a fragment's antiderivative at a slab's end (UC15) */
  uint64_t exact_crossings;  /* the meetings of the cells made exact (UC19): the sum over the cells of the count of each */
  uint64_t exact_pieces_max;   /* the most pieces of a part any cell made exact held (the figure UC9's cap bounds) */
  uint64_t exact_distinct_max; /* the most fragments any cell held once pieces and their reverses cancelled (UC13) */
  uint64_t exact_crossings_max; /* the most meetings of any cell (the figure UC19's budget bounds) */
  uint64_t exact_winding_max;   /* the deepest winding any cell met */
  uint64_t images;           /* fills and strokes of an image paint begun */
  uint64_t image_copy;       /* ... of them drawn by FT-1, the copy */
  uint64_t image_separable;  /* ... by FT-2, the taps of the coordinate that depends on the row found once for the row */
  uint64_t image_table;      /* ... with FT-3, the table of decoded 8-bit samples */
  uint64_t masks;            /* masked groups composited (MC2: a mask frame rendered and its value found for each pixel) */
  uint64_t mask_outside;     /* ... of them with a pixel that took FT-M1, the outside value */
  uint64_t mask_identity;    /* ... of them whose transfer is the identity and not called (FT-M2) */
  uint64_t mask_pixels;      /* the pixels of the pop regions P (MC2) of the masked groups, added up */
  uint64_t mask_dirty;       /* the pixels the mask frames were drawn on: their dirty rectangles, which MC2 holds inside P */
  uint64_t mask_pictures;    /* the pictures of masks the layout counted: one for each picture it met, however many masks name it (MC5) */
  uint64_t general_layers;   /* layers made general (KC2): a group that is non-isolated or knockout (or every one, under the test switch) */
  uint64_t general_fills;    /* fills and strokes whose paint began in a general layer (KC4) */
  uint64_t general_pops;     /* pops composited by the general step (KC4 to KC6): the group or its parent is a general layer */
  uint64_t group_alpha_slots; /* the most group alpha channels the layout counted for a render (KC8): non-isolated groups open at once */
  uint64_t group_shape_slots; /* ... and group shape channels: groups open at once with a knockout proper ancestor */
  uint64_t hatches;          /* hatch fills drawn (their expansion drew something): HX13 */
  uint64_t hatch_lines;      /* the lines of the use of those fills, added up (HX12) */
  uint64_t patterns;         /* passes of a pattern's tile drawn (PC2): a lattice layer made, however many copies */
  uint64_t pattern_copies;   /* the (unit, copy) pairs those passes drew */
  uint64_t pattern_period;   /* ... of the passes, those drawn by the period tier (PC9): the layer read from a window of one period */
  uint64_t period_aborts;    /* ... and those the tier began and gave up for the general tier (a copy it could not vouch for) */
  uint64_t period_hits;      /* PC10: a period raster found in the cache */
  uint64_t period_misses;    /* ... a window rendered because the cache had none (and the cache was in use) */
  uint64_t period_kept;      /* ... and kept */
  uint64_t union_fast;       /* FT-U1 (CU22): union clip pushes drawn by the fast tier */
  uint64_t union_sweeps;     /* ... the members swept into a plane */
  uint64_t union_tests;      /* ... the box comparisons of the predicate, summed over the pushes */
  uint64_t union_general;    /* CG10: union clip pushes drawn by the general tier */
  uint64_t union_groups;     /* ... the groups of two or more members it made exact (CG2) */
  uint64_t union_exact;      /* ... the pixels made exact by the exact step (CG7) */
  uint64_t union_pieces;     /* ... the pieces kept for them */
} GSHCPU_Render_Counters;

/**
 * PC10: what identifies a period raster in the cache: the pattern and its tile (ids are never reused), the canonical map's linear part
 * and the fraction `f` (the lattice's step vectors, and so its period, are functions of these and the pattern), the layer's and the
 * target's color spaces, the list's foreground and palette when the tile holds a paint that reads them, and the revisions of the
 * pieces whose bits the raster contains.  The tint, the alpha multiplier, the damage and the region are not in it.
 */
typedef struct GSHCPU_Period_Key {
  uint64_t pattern_id;
  uint64_t tile_id;
  uint64_t linear[4];        /* the bit patterns of the canonical map's linear part, row major */
  uint64_t fraction[2];      /* ... and of its translation, in [0, 1) */
  uint64_t layer_space[2];   /* the lattice layer's color space: primaries and transfer, then the bits of gamma */
  uint64_t target_space[2];  /* the target's */
  uint64_t foreground[4];    /* the bits of the list's foreground (0 when the tile reads none) */
  uint64_t foreground_space[2];
  uint64_t palette_id;       /* the list's palette (0 when the tile reads none) */
  int32_t reads_foreground;  /* the tile holds a FOREGROUND or PALETTE paint */
  int32_t revisions[4];      /* GSHGEOM_STROKE_REVISION, GSHGEOM_FLATTEN_REVISION, GSHGEOM_CLIP_REVISION, GSHGEOM_LATTICE_REVISION */
  int32_t reserved;          /* zero: the key has no padding, so that it is compared as bytes */
} GSHCPU_Period_Key;

/** What identifies an expansion in the cache (SC7). */
typedef struct GSHCPU_Stroke_Key {
  uint64_t path_id;          /* the centerline's resource id */
  uint64_t style_id;         /* the style's */
  uint64_t linear[4];        /* the bit patterns of the canonical map's linear part, row major */
  uint64_t fraction[2];      /* ... and of its translation, in [0, 1) */
  int32_t revision;          /* GSHGEOM_STROKE_REVISION */
  int32_t hatch_revision;    /* GSHGEOM_HATCH_REVISION for a hatch fill, else 0 */
  uint64_t hatch_id;         /* a hatch fill: the hatch resource's id (its path_id is the region's); 0 for a stroke */
  uint64_t rule;             /* ... and the fill rule (HX4: RULE reads it); 0 for a stroke */
} GSHCPU_Stroke_Key;

/** The parts of an outline, in the order of its accessors. */
enum { GSHCPU_STROKE_BODY = 0, GSHCPU_STROKE_ALIGNED = 1, GSHCPU_STROKE_CLIP = 2, GSHCPU_STROKE_PARTS = 3 };

/** What became of one glyph of a stroked run that has an entry (ST1, ST8): its index and the note ::gshscene_glyph_run_centerline gave. */
typedef struct GSHCPU_Run_Note {
  uint64_t index;
  uint32_t entry_class;
  uint32_t reason;
} GSHCPU_Run_Note;

/**
 * What is known of an outline without a pass over it: each part's points and the extent of its 26.6 coordinates, and for
 * a stroke of a run (ST8) what the construction of its centerline said (the glyphs' notes, and the elements of the
 * centerline: the glyph outlines' elements that went into it), which a hit replays so that it equals a miss in the report.
 */
typedef struct GSHCPU_Stroke_Meta {
  int present[GSHCPU_STROKE_PARTS];
  uint64_t points[GSHCPU_STROKE_PARTS];
  int64_t lo_x[GSHCPU_STROKE_PARTS], lo_y[GSHCPU_STROKE_PARTS], hi_x[GSHCPU_STROKE_PARTS], hi_y[GSHCPU_STROKE_PARTS];
  uint64_t bound[GSHCPU_STROKE_PARTS]; /* each part's bound of deposits (gshcpu_render_cells_bound) over its own box in the canonical frame */
  size_t bytes;              /* what the cache accounts for it (stroke_cache.c) */
  uint64_t run_elements;     /* a run: the elements of its centerline (0 for a path) */
  uint64_t lines;            /* a hatch fill: the lines of the use (HX12), which a hit replays; 0 for a stroke */
  size_t note_count;         /* a run: the glyphs that have an entry */
  const GSHCPU_Run_Note * notes; /* ... and their notes; the cache entry's own, valid while pinned (else the stroke's) */
} GSHCPU_Stroke_Meta;

/** A receiver of the pixels one row of a sparse sweep covers: `n` coverages from pixel @p x (in the paths' frame). */
/** `i / 255.0` for each 8-bit level `i`: the division, once. */
extern const double gshcpu_k_level[256];

typedef void (*GSHCPU_Span_Fn)(void * ctx, int64_t y, int64_t x, size_t n, const uint8_t * m8);

/**
 * Where a sparse sweep's pixels will be composed, so that the cover can ask for them early: the pixel at (x, y) of the cover's
 * frame is at `base + y * row + x * pixel`.  It is a hint, read by nothing but a prefetch: a pixel it names that is not there
 * is harmless, and the pixels drawn are the same without it.
 */
typedef struct GSHCPU_Prefetch {
  char * base;
  int64_t row;
  int64_t pixel;
} GSHCPU_Prefetch;

/** The cache of stroke expansions (SC7). */
typedef struct GSHCPU_Stroke_Cache GSHCPU_Stroke_Cache;

/**
 * A cache bounded to @p bound bytes (0 is the default, 1 keeps nothing, `UINT64_MAX` no cap), its counters in
 * @p counters.  Entries are made from @p alloc.  @return ::GSHCPU_OK or ::GSHCPU_ERR_OOM.
 */
GSHCPU_Result gshcpu_stroke_cache_create(const GSHGEOM_Allocator * alloc, uint64_t bound,
    GSHCPU_Render_Counters * counters, GSHCPU_Stroke_Cache ** out);

/** Free every entry (no render is in flight) and the cache. */
void gshcpu_stroke_cache_destroy(GSHCPU_Stroke_Cache * cache);

/**
 * A render begins: the entries it finds or keeps from now on are not evicted to make room for another while it is the
 * latest render begun (stroke_cache.c).  Which entries are kept is all it changes.
 */
void gshcpu_stroke_cache_begin_render(GSHCPU_Stroke_Cache * cache);

/** The bytes held by the entries in the table (static_bytes, S9). */
uint64_t gshcpu_stroke_cache_bytes(GSHCPU_Stroke_Cache * cache);

/** Drop every entry that names resource @p id as its centerline or its style; one in use goes at its last release. */
void gshcpu_stroke_cache_evict(GSHCPU_Stroke_Cache * cache, uint64_t id);

/**
 * Find the expansion for @p key and pin it.  @return 1 and the entry, its outline and its meta; 0 when there is none.
 * A hit counts.
 */
int gshcpu_stroke_cache_acquire(GSHCPU_Stroke_Cache * cache, const GSHCPU_Stroke_Key * key, void ** entry,
    GSHGEOM_Stroke_Outline ** outline, GSHCPU_Stroke_Meta * meta);

/**
 * Offer a fresh expansion for @p key.  @return 1 when the cache took it (it owns @p outline now, which is pinned until
 * ::gshcpu_stroke_cache_release); 2 when an entry for the key was there already (that one is pinned, @p entry and
 * @p outline are it, and the caller still owns, and must free, its own); 0 when it was not kept (larger than the
 * bound, or nothing could be dropped to make room): the caller keeps it; -1 when the entry could not be allocated
 * (out of memory: the caller still owns the outline).  A miss counts.
 */
int gshcpu_stroke_cache_store(GSHCPU_Stroke_Cache * cache, const GSHCPU_Stroke_Key * key, GSHGEOM_Stroke_Outline * outline,
    const GSHCPU_Stroke_Meta * meta, void ** entry, GSHGEOM_Stroke_Outline ** held);

/**
 * PC10: look @p key up among the period rasters.  A hit pins the entry (::gshcpu_stroke_cache_release unpins it), sets @p raster to its
 * `p * s` pixels of four doubles each in class order, and counts; a miss counts nothing here (::gshcpu_period_cache_store counts it).
 * @return 1 on a hit, else 0.
 */
int gshcpu_period_cache_acquire(GSHCPU_Stroke_Cache * cache, const GSHCPU_Period_Key * key, void ** entry, const double ** raster);

/** ::gshcpu_period_cache_acquire, and @p weight is set to the weight (PC8) the pass that made the raster kept with it. */
int gshcpu_period_cache_acquire_weighted(GSHCPU_Stroke_Cache * cache, const GSHCPU_Period_Key * key, void ** entry, const double ** raster,
    uint64_t * weight);

/** PC10: whether a raster of @p pixels pixels could be kept (the bound), so that a render that cannot keep it does not copy it out. */
int gshcpu_period_cache_fits(GSHCPU_Stroke_Cache * cache, size_t pixels);

/** PC10: room for a raster of @p pixels pixels from the cache's allocator, or NULL (out of memory); ::gshcpu_period_cache_store takes it. */
double * gshcpu_period_cache_make(GSHCPU_Stroke_Cache * cache, size_t pixels);

/** PC10: free a raster ::gshcpu_period_cache_make made and ::gshcpu_period_cache_store did not take (it returned 0 or 2 or -1). */
void gshcpu_period_cache_free(GSHCPU_Stroke_Cache * cache, double * raster);

/**
 * PC10: offer the raster made for @p key (a miss, counted).  @return 1 when the cache took it (it owns @p raster now, and the entry
 * is pinned: @p entry); 2 when an entry for the key was there already (pinned; the caller still owns @p raster); 0 when it was not kept
 * (larger than the bound, or nothing could be dropped to make room): the caller still owns it; -1 when the entry could not be
 * allocated (out of memory).
 */
int gshcpu_period_cache_store(GSHCPU_Stroke_Cache * cache, const GSHCPU_Period_Key * key, double * raster, size_t pixels, void ** entry);

/**
 * ::gshcpu_period_cache_store with the weight (PC8) of the tile's strokes for each copy of the pass that made the raster, kept with it so that a
 * hit charges the use what drawing the window would have: the raster is the same for every use of the key and the copies are not.
 */
int gshcpu_period_cache_store_weighted(GSHCPU_Stroke_Cache * cache, const GSHCPU_Period_Key * key, double * raster, size_t pixels, void ** entry,
    uint64_t weight);

/** Unpin an entry; the last release of one that was dropped frees it. */
void gshcpu_stroke_cache_release(GSHCPU_Stroke_Cache * cache, void * entry);

/** Count a tier taken (stroke.c): one of the counters of ::GSHCPU_Render_Counters, by offset. */
void gshcpu_stroke_cache_count(GSHCPU_Stroke_Cache * cache, size_t offset);

/** Add @p amount to one of the counters, by offset. */
void gshcpu_stroke_cache_add(GSHCPU_Stroke_Cache * cache, size_t offset, uint64_t amount);

/** Raise the counter at @p offset to @p value if it is lower (a maximum, not a sum). */
void gshcpu_stroke_cache_raise(GSHCPU_Stroke_Cache * cache, size_t offset, uint64_t value);

/** A stroke ready to cover: its outline (pinned in the cache, or owned), the whole-pixel shift and its meta (SC3). */
typedef struct GSHCPU_Stroke {
  GSHGEOM_Stroke_Outline * outline;
  GSHGEOM_Stroke_Outline * owned;  /* the outline to destroy at the end; NULL when the cache holds it */
  void * pin;                      /* the cache entry to release; NULL when none */
  int drawn;                       /* the outline's status is DRAWN: parts to cover */
  int64_t shift_x, shift_y;        /* whole pixels (SC3) */
  GSHCPU_Stroke_Meta meta;
  GSHCPU_Rect box[GSHCPU_STROKE_PARTS]; /* each part's pixels, shifted (empty when absent) */
  int hairline;                    /* a solid device width of 1 (FT-2's detection) */
  int sparse_ok;                   /* the style and paint admit FT-2 (the outline has one part is decided from the parts) */
  const GSHGEOM_Allocator * alloc; /* the allocator of `notes` */
  GSHCPU_Run_Note * notes;         /* a run: the glyph notes of its centerline (ST8), the stroke's own copy; NULL for none */
  size_t note_count;
  uint64_t run_elements;           /* a run: the elements of its centerline */
  /* PC5: the stroke cut to a cell's quadrilateral (::gshcpu_render_stroke_cut): the body and the aligned part replaced by the part of
   * each inside the cell, which this stroke owns; the clip path is the outline's own (the aligned part is cut already). */
  int cut_set[GSHCPU_STROKE_PARTS];
  GSHGEOM_Flat_Path * cut[GSHCPU_STROKE_PARTS];
} GSHCPU_Stroke;

/**
 * SC2 to SC7: expand @p item's centerline under @p composed (the chain composed, in pixels) at the canonical
 * translation, from the cache (@p cache not NULL) or made from @p alloc.  @p limits' `max_points` bounds each part.
 *
 * A centerline that is a run is ST1's path, made by ::gshscene_glyph_run_centerline on a miss only and cached with its
 * glyphs' notes under the run's resource id.  The notes are the stroke's own on return (`notes`, even when nothing is
 * drawn) and ::gshcpu_render_stroke_close frees them, so a caller always closes a stroke that opened.
 *
 * @return ::GSHCPU_OK (a status other than DRAWN leaves `drawn` 0: nothing to draw); ::GSHCPU_ERR_LIMIT (a part past
 *   `max_points`, the depth cap, a shifted coordinate past ::GSHCPU_RENDER_COORD_LIMIT: the sink's resource limit);
 *   ::GSHCPU_ERR_OOM; ::GSHCPU_ERR_INTERNAL.  Nothing is held on failure.
 */
/**
 * HX13: a hatch fill opened as a stroke.  @p item is the synthetic stroke item a hatch fill is drawn as (hatch_fill_item in sink.c): its
 * `style` names the hatch resource, its `resource` the region, its `fill_rule` the rule, its paint the ink times the hatch paint's alpha.  The
 * expansion is shape-geometry's hatch expansion at the canonical map, cached under a key that has the hatch and the rule; `meta.lines` is
 * the lines of the use, which more than @p max_lines refuses (::GSHCPU_ERR_LIMIT), on a hit as on a miss.
 */
GSHCPU_Result gshcpu_render_stroke_open_lines(GSHCPU_Stroke_Cache * cache, const GSHGEOM_Allocator * alloc,
    const GSHGEOM_Limits * limits, uint64_t max_lines, const GSHSCENE_Item * item, const GSHGEOM_Map * composed, GSHCPU_Stroke * out);

GSHCPU_Result gshcpu_render_stroke_open(GSHCPU_Stroke_Cache * cache, const GSHGEOM_Allocator * alloc,
    const GSHGEOM_Limits * limits, const GSHSCENE_Item * item, const GSHGEOM_Map * composed, GSHCPU_Stroke * out);

/** Release what ::gshcpu_render_stroke_open holds. */
void gshcpu_render_stroke_close(GSHCPU_Stroke_Cache * cache, GSHCPU_Stroke * s);

/**
 * PC5: cut the opened stroke @p s to the convex quadrilateral @p quad (a cell, in the canonical frame, 26.6 coordinates): the body and
 * the aligned part are replaced, in this stroke only, by the winding-preserving cut of each by `gshgeom_flat_path_clip_convex` (CK1),
 * so that the coverage composed from the cut parts by SC5 is the stroke's coverage inside the quadrilateral and the two sides of a cell
 * edge add to the whole.  The cached outline is not touched.  A stroke with nothing left inside is `drawn == 0`.  The cut paths are
 * made from @p alloc and freed by ::gshcpu_render_stroke_close.
 *
 * @return ::GSHCPU_OK; ::GSHCPU_ERR_LIMIT (a cut past `max_points` or the crossings' bound, a coordinate past the range);
 *   ::GSHCPU_ERR_OOM.  On a failure the stroke is still closed by ::gshcpu_render_stroke_close.
 */
GSHCPU_Result gshcpu_render_stroke_cut(GSHCPU_Stroke * s, const GSHGEOM_Device_Point quad[4], const GSHGEOM_Allocator * alloc,
    const GSHGEOM_Limits * limits);

/**
 * AA2: the cell @p quad (the device's, in 26.6) as a closed flattened path in the outline's frame, which
 * ::GSHCPU_Stroke_Buffers::mask names for a stroke covered by the centers of its pixels in a pattern's copy; the stroke is not cut.  The
 * caller destroys @p out.  @return ::GSHCPU_OK, ::GSHCPU_ERR_LIMIT or ::GSHCPU_ERR_OOM.
 */
GSHCPU_Result gshcpu_render_stroke_cell(const GSHCPU_Stroke * s, const GSHGEOM_Device_Point quad[4], const GSHGEOM_Allocator * alloc,
    const GSHGEOM_Limits * limits, GSHGEOM_Flat_Path ** out);

/** The arrays a stroke's coverage is built in: the region's pixels each; the last three only for an aligned stroke. */
typedef struct GSHCPU_Stroke_Buffers {
  uint8_t * body;
  uint8_t * aligned;
  uint8_t * clip;
  uint8_t * result;
  /** AA2: the parts are covered by the centers of the pixels (::gshcpu_render_cover_center) and the exact step is not used. */
  int center;
  /** With @p center: the tie rule of the item's mode (AA3), nonzero for top-left, zero for bottom-right. */
  int top_left;
  /** With @p center: a pattern cell's quadrilateral (one flattened path) that the body and the aligned part are met with, or NULL. */
  const GSHGEOM_Flat_Path * mask;
} GSHCPU_Stroke_Buffers;

/**
 * SC5, SC6: the coverage of @p s composed to one 8-bit `k` over the pixels it can reach.
 *
 * @param reach The pixels the clips in force allow, in the drawn region; @p whole the same in the whole render (S4).
 * @param acc The cell accumulators: one of @p acc_stride elements, or three in a row when the stroke aligns (UC8).
 * @param ex The exact step's memory, NULL for none (the stopgap build): three in a row when the stroke aligns.
 * @param joint Whether an aligned stroke is covered by UC8 (nonzero) or composed from its parts by SC5's formula.
 * @param k Receives the array holding the composed coverage (`body`, or `result` for an aligned stroke), row by row over @p rect.
 * @param rect Receives the pixels `k` is for (reach meet the parts' boxes); @p whole_rect the rectangle of the whole render.
 * @param cells Receives the cell deposits counted, over what the whole render draws of the item.
 * @return ::GSHCPU_OK; ::GSHCPU_ERR_LIMIT when the deposits of all its parts pass @p max_deposits.
 */
GSHCPU_Result gshcpu_render_stroke_cover(const GSHCPU_Stroke * s, GSHCPU_Rect reach, GSHCPU_Rect whole,
    uint64_t max_deposits, int64_t * acc, size_t acc_stride, GSHCPU_Exact * ex, int joint, const GSHCPU_Stroke_Buffers * buffers,
    uint8_t ** k, GSHCPU_Rect * rect, GSHCPU_Rect * whole_rect, uint64_t * cells);

/**
 * FT-2 (SC8): whether @p s qualifies for the sparse composite: a single part, and `cells_bound` of its rectangle at
 * most @p max_deposits (so the cap cannot be met and the stroke cannot be refused for its cells).  A function of the outline, the shift and the cap only, never of the damage or the clips.
 */
int gshcpu_render_stroke_sparse_ok(const GSHCPU_Stroke * s, uint64_t max_deposits, const GSHCPU_Exact * ex);

/** The outline of the body part a cover draws: without the edges that cancel when it has them. */
const GSHGEOM_Flat_Path * gshcpu_render_stroke_cover_path(const GSHCPU_Stroke * s);

/** The pixels ::gshcpu_render_stroke_cover would cover (@p rect) and the whole render's (@p whole_rect), without covering. */
void gshcpu_render_stroke_rects(const GSHCPU_Stroke * s, GSHCPU_Rect reach, GSHCPU_Rect whole, GSHCPU_Rect * rect,
    GSHCPU_Rect * whole_rect);

/**
 * FT-2: ::gshcpu_render_stroke_cover for a qualifying stroke, handing each row's coverages to @p fn (in the destination's
 * frame) instead of building `k`.  @p acc must be all zero and is left so; @p line is `rect`'s width bytes.
 */
GSHCPU_Result gshcpu_render_stroke_cover_sparse(const GSHCPU_Stroke * s, GSHCPU_Rect reach, GSHCPU_Rect whole,
    uint64_t max_deposits, int64_t * acc, GSHCPU_Exact * ex, uint8_t * line, GSHCPU_Span_Fn fn, void * ctx,
    GSHCPU_Rect * rect, GSHCPU_Rect * whole_rect, uint64_t * cells, const GSHCPU_Prefetch * pf);

/**
 * SC5's composition of three coverages, one pixel: `t = (a * c' + 127) / 255` with `c'` the clip's coverage or
 * its complement, then `k = 255 - ((255 - b) * (255 - t) + 127) / 255`.
 */
uint32_t gshcpu_render_stroke_compose(uint32_t b, uint32_t a, uint32_t c, int complement);

/**
 * The lean cover (lean.c): the coverage of @p path under the nonzero rule, summed in floats by rows of sparse cells, handed to
 * @p fn as runs of nonzero coverage like the sparse sweep does, for the cells of @p rect (the destination's, @p shift_x and
 * @p shift_y the paths' frame to it).  @p scratch is the accumulator (`gshcpu_lean_bytes` of the rectangle's width, and it
 * holds zero before and after), @p line a row of coverages.  Overlaps are summed and held at one, not made exact.
 */
GSHCPU_Result gshcpu_render_lean_cover(const GSHGEOM_Flat_Path * path, int64_t shift_x, int64_t shift_y, GSHCPU_Rect rect,
    void * scratch, size_t scratch_bytes, uint8_t * line, GSHCPU_Span_Fn fn, void * ctx);

/**
 * The coverage of a fill, by the lean cover: every one of the @p count @p paths under the rule (nonzero, or even-odd when
 * @p even_odd), moved by (@p shift_x, @p shift_y) whole pixels, into @p out (the cells of @p rect, a row after the other, all written).  @p scratch is the accumulator as for
 * ::gshcpu_render_lean_cover (the last row's width of it is the row of coverages the sweep makes, and is left zero).  Overlaps are summed and held at one (folded, for
 * even-odd), not made exact.
 */
/** ::gshcpu_render_lean_fill into spans: each run of nonzero coverages is handed to @p fn (the rectangle's own coordinates), row by row; nothing is written elsewhere. */
GSHCPU_Result gshcpu_render_lean_fill_spans(const GSHGEOM_Flat_Path * const * paths, size_t count, int even_odd, int64_t shift_x,
    int64_t shift_y, GSHCPU_Rect rect, void * scratch, size_t scratch_bytes, GSHCPU_Span_Fn fn, void * ctx);

GSHCPU_Result gshcpu_render_lean_fill(const GSHGEOM_Flat_Path * const * paths, size_t count, int even_odd, int64_t shift_x,
    int64_t shift_y, GSHCPU_Rect rect, void * scratch, size_t scratch_bytes, uint8_t * out);

/**
 * ::gshcpu_render_lean_cover for an outline given as its points and subpaths, so that a copy of them (a queued stroke's) can be
 * drawn after the stroke is closed.  The pieces are the same; @p subpaths index @p points.
 */
GSHCPU_Result gshcpu_render_lean_cover_points(const GSHGEOM_Device_Point * points, const GSHGEOM_Flat_Subpath * subpaths,
    size_t subpath_count, int64_t shift_x, int64_t shift_y, GSHCPU_Rect rect, void * scratch, size_t scratch_bytes, uint8_t * line,
    GSHCPU_Span_Fn fn, void * ctx);

/** The scratch bytes of the lean cover for a rectangle @p width cells wide and a band of @p rows rows. */
size_t gshcpu_lean_bytes(size_t width, size_t rows);

/**
 * The bytes from the start of the scratch that the lean cover (gshcpu_render_lean_cover) of a window @p width by @p height in
 * @p scratch_bytes of it reads and writes, and so the bytes that must be zero when it starts (it leaves them so).
 */
size_t gshcpu_lean_cover_extent(size_t width, size_t height, size_t scratch_bytes);

/** gshcpu_lean_cover_extent for the lean fill (gshcpu_render_lean_fill_spans), whose row of coverages lies past this and is not read. */
size_t gshcpu_lean_fill_extent(size_t width, size_t height, size_t scratch_bytes);

/** The scratch to give the lean cover (and a fill's row of coverages after it) of a window @p width by @p height: as many rows in a band as the window has, within a cap. */
size_t gshcpu_lean_scratch(size_t width, size_t height);

/**
 * FT-2: what ::gshcpu_render_cover_counted computes, handed to @p fn a row at a time and only where it can be
 * nonzero, with the cells counted as it counts them.  @p acc must be all zero on entry and is left so.  @p line holds
 * `rect`'s width bytes.  @return as ::gshcpu_render_cover_counted.
 */
GSHCPU_Result gshcpu_render_cover_sparse(const GSHGEOM_Flat_Path * const * paths, size_t count, GSHGEOM_Fill_Rule rule,
    GSHCPU_Rect rect, GSHCPU_Rect walk, int64_t * acc, uint8_t * line, uint64_t max_deposits, uint64_t * cells,
    GSHCPU_Span_Fn fn, void * ctx, GSHCPU_Exact * ex, const GSHCPU_Prefetch * pf);

/* --- the sink (sink.c) ---------------------------------------------------------------- */

/**
 * A test's view of a render, called just before the write with the root layer (premultiplied doubles, four a
 * pixel, row by row over @p region) and the touched map: how the gate reads the values before their one rounding.
 */
typedef void (*GSHCPU_Render_Observer)(void * ctx, GSHCPU_Rect region, const double * root, const uint8_t * touched);

/** ::gshcpu_render_sink_create_tiered with an executor and counters, for tests of the threads. */
GSHCPU_Result gshcpu_render_sink_create_with_executor(const GSHCPU_Allocator * alloc, const GSHSCENE_Limits * scene_limits,
    const GSHCPU_Limits * limits, unsigned tiers, GSHCPU_Render_Counters * counters, const GSHCPU_Executor * executor,
    GSHSCENE_Sink ** out);

/** ::gshcpu_sink_create with an observer of every render (for tests). */
GSHCPU_Result gshcpu_render_sink_create_observed(const GSHCPU_Allocator * alloc, const GSHSCENE_Limits * scene_limits,
    const GSHCPU_Limits * limits, GSHCPU_Render_Observer observer, void * observer_ctx, GSHSCENE_Sink ** out);

/**
 * ::gshcpu_sink_create with the tiers named by @p tiers on (`GSHCPU_RENDER_TIER_*`; the rest are forced off, which makes
 * the general tier the oracle of the others), an observer if not NULL, and the sink's counters written to
 * @p counters if not NULL (it must outlive the sink).
 */
GSHCPU_Result gshcpu_render_sink_create_tiered(const GSHCPU_Allocator * alloc, const GSHSCENE_Limits * scene_limits,
    const GSHCPU_Limits * limits, unsigned tiers, GSHCPU_Render_Counters * counters, GSHCPU_Render_Observer observer,
    void * observer_ctx, GSHSCENE_Sink ** out);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* --- the direct 8-bit compositor and its batch (direct.c) ------------------------------------------------------------- */

/** A solid premultiplied source composed straight into an 8-bit premultiplied target's bytes, runs of coverage at a time. */
typedef struct GSHCPU_Direct8 {
  unsigned char * pixels;    /* the target's, and its stride */
  size_t stride;
  int64_t dx, dy;            /* the whole-pixel shift: the paths' frame to the destination's */
  uint64_t lanes;            /* the source, 8 bits a channel in 16-bit lanes (red, green, blue, alpha) */
  uint8_t bytes[4];          /* ... and as a pixel */
  int opaque;                /* its alpha is 255 */
} GSHCPU_Direct8;

/** Set the source of @p d to the premultiplied bytes @p c (no channel past the alpha). */
void gshcpu_direct8_color(GSHCPU_Direct8 * d, const uint8_t c[4]);

/** A ::GSHCPU_Span_Fn: the runs composed into the target of the ::GSHCPU_Direct8 @p ctx. */
void gshcpu_direct8_span(void * ctx, int64_t y, int64_t x, size_t n, const uint8_t * m8);

/**
 * @p n pixels of @p row (premultiplied bytes) composed source-over with the premultiplied pixels @p src (each four bytes, red
 * first) under the coverages @p m8 (or the one coverage @p m_const where @p m8 is NULL): the arithmetic of ::gshcpu_direct8_span.
 */
void gshcpu_direct8_span_pixels(unsigned char * row, const uint32_t * src, const uint8_t * m8, uint32_t m_const, size_t n);

/**
 * ::gshcpu_direct8_span_pixels with the sources the entries of @p table (four bytes each) at @p index; a pixel whose index is
 * ::GSHCPU_RENDER_GRADIENT_NONE, or whose coverage in @p m8 is 0, is left alone.
 */
void gshcpu_direct8_span_table(unsigned char * row, const uint8_t * table, const uint32_t * index, const uint8_t * m8, size_t n);

/** D8: each of the @p n coverages @p m weighed by the clip coverage @p c, `(m c + 127) / 255`. */
void gshcpu_direct8_weigh(uint8_t * m, const uint8_t * c, size_t n);

/** The straight RGBA bytes @p src made premultiplied into @p dst, @p n pixels: each channel `(c a + 127) / 255`, the alpha as it is. */
void gshcpu_direct8_premultiply_row(unsigned char * dst, const unsigned char * src, size_t n);

/**
 * The premultiplied bytes @p premultiplied stored as straight RGBA into @p target, which holds the straight pixels they were made
 * from: a pixel that is what its premultiplication gives is left as it is, so that what the drawing did not touch comes back
 * unchanged.
 */
void gshcpu_direct8_store_straight_row(unsigned char * target, const unsigned char * premultiplied, size_t n);

/** Nonzero for a separable blend mode ::gshcpu_direct8_blend_row composes. */
int gshcpu_direct8_blends(uint32_t op);

/**
 * @p n pixels of the group layer @p src (premultiplied bytes, scaled by @p opacity first) composed onto @p dst with the blend
 * mode @p op (a ::gshcpu_direct8_blends one) at full weight, in single-precision floats from the premultiplied channels
 * (`As Ad B(Cb, Cs)` without the divisions), the result rounded to bytes.  A pixel of no source alpha is left alone.
 */
void gshcpu_direct8_blend_row(uint32_t op, unsigned char * dst, const unsigned char * src, size_t n, float opacity);

/** Turn the vector kernels of the 8-bit compositor off (0) or on (1, the default): a test's way to compare them with their scalar twins. */
void gshcpu_direct8_vector(int enable);

/** The strokes of a render held to be drawn together by several threads. */
typedef struct GSHCPU_Batch GSHCPU_Batch;

/** A batch drawn by @p executor (its `threads` at least 2, its `start` and `wait` set) over windows up to @p width wide; NULL when it cannot be made. */
GSHCPU_Batch * gshcpu_batch_create(const GSHGEOM_Allocator * alloc, const GSHCPU_Executor * executor, size_t width,
    unsigned char * pixels, size_t stride);

/** Draw what is queued, in order, and empty the batch. */
GSHCPU_Result gshcpu_batch_flush(GSHCPU_Batch * batch);

/** Draw what is queued and free the batch and its threads. */
void gshcpu_batch_destroy(GSHCPU_Batch * batch);

/**
 * Queue the outline @p path, copied, to be composed in @p color under the lean cover of the window @p rect.  @return 1 when it
 * is queued, 0 when it cannot be (too large for the batch: the caller flushes and draws it), or -1 with @p *result the error of
 * a flush that was needed.
 */
int gshcpu_batch_add(GSHCPU_Batch * batch, const GSHGEOM_Flat_Path * path, int64_t shift_x, int64_t shift_y, GSHCPU_Rect rect,
    const uint8_t color[4], GSHCPU_Result * result);

/* --- the memo of the layout's count of mask pictures (memo.c) -------------------------------------------------------------- */

/** The most bytes of value a memo holds for a key. */
#define GSHCPU_MEMO_VALUE_MAX 112u

/** The slots of a memo before it takes room of its own (a power of two). */
#define GSHCPU_MEMO_INLINE 32u

typedef struct GSHCPU_Memo_Slot {
  uint64_t key;
  uint64_t full;
  unsigned char value[GSHCPU_MEMO_VALUE_MAX];
} GSHCPU_Memo_Slot;

/** The entries of a chunk of a ::GSHCPU_Bits. */
#define GSHCPU_BITS_CHUNK 128u

typedef struct GSHCPU_Bits_Chunk {
  struct GSHCPU_Bits_Chunk * prev, * next;
  uint64_t v[GSHCPU_BITS_CHUNK];
} GSHCPU_Bits_Chunk;

/**
 * A stack of 64-bit entries whose room comes from the memo it is opened on: its allocator, or the scratch the memo was opened with.
 * Unlike the memo's table it never forgets: a push that finds no room fails, and so does whatever counted on it.  It takes no room
 * until the first push.
 */
typedef struct GSHCPU_Bits {
  struct GSHCPU_Memo * memo;
  GSHCPU_Bits_Chunk * first;      /* the chunks, linked, kept until the stack is closed */
  GSHCPU_Bits_Chunk * top;        /* the chunk holding the entry on top */
  size_t len;
  int failed;                     /* a push found no room */
} GSHCPU_Bits;

typedef struct GSHCPU_Memo {
  GSHCPU_Memo_Slot * slots;       /* the table: `first`, or a block of the allocator or of the scratch */
  size_t cap;                     /* its slots, a power of two */
  size_t used;                    /* the slots full: at most half of them, or all but one when it cannot grow */
  size_t value_bytes;
  const GSHGEOM_Allocator * alloc; /* where a larger table comes from, or NULL */
  unsigned char * scratch;        /* ... or from here (aligned), when there is no allocator */
  size_t scratch_left;
  int heap;                       /* `slots` is the allocator's block */
  GSHCPU_Memo_Slot first[GSHCPU_MEMO_INLINE];
} GSHCPU_Memo;

/** An empty memo of values of @p value_bytes; larger tables come from @p alloc, or from @p scratch when @p alloc is NULL. */
void gshcpu_memo_open(GSHCPU_Memo * memo, size_t value_bytes, const GSHGEOM_Allocator * alloc, void * scratch, size_t scratch_bytes);

/** Copy the value of @p key to @p value and return 1, or return 0 when the memo does not hold it. */
int gshcpu_memo_find(const GSHCPU_Memo * memo, uint64_t key, void * value);

/** Remember @p value for @p key (not already held); silently nothing when there is no room. */
void gshcpu_memo_add(GSHCPU_Memo * memo, uint64_t key, const void * value);

/** Give back what the memo took from the allocator. */
void gshcpu_memo_close(GSHCPU_Memo * memo);

/** An empty stack on @p memo (which must outlive it). */
void gshcpu_bits_open(GSHCPU_Bits * bits, GSHCPU_Memo * memo);

/** Push @p v.  @return 1; or 0, with the stack unchanged and `failed` set, where there is no room. */
int gshcpu_bits_push(GSHCPU_Bits * bits, uint64_t v);

/** The top entry (the stack is not empty). */
uint64_t gshcpu_bits_top(const GSHCPU_Bits * bits);

/** Pop and return the top entry (the stack is not empty). */
uint64_t gshcpu_bits_pop(GSHCPU_Bits * bits);

/** Give back the chunks taken from the allocator. */
void gshcpu_bits_close(GSHCPU_Bits * bits);

/* --- the planar projective item's pixel (projective.c; shape-scene's projective.h, PJ5 and PJ6) ------------------------------ */

/** A grid of premultiplied texels (PJ4) read in place: texel `(i, j)` is the four doubles at `base + j * row + 4 i`.  `(x0, y0)` is the window's corner. */
typedef struct GSHCPU_Texture {
  const double * base;
  size_t row;       /* doubles from one row to the next */
  int64_t w, h;     /* the window's size in texels, at least 1 */
  double x0, y0;    /* the window's corner in the picture's space */
} GSHCPU_Texture;

/** A composed homography `P` (device point `P(p)`, with the divide) and its adjugate, so that `G P = det I`. */
typedef struct GSHCPU_Projective {
  double p[9], g[9], det;
} GSHCPU_Projective;

/** Make @p pj from the nine entries @p p (row major).  @return 0 where the adjugate or the determinant is not finite or the determinant is 0. */
int gshcpu_render_projective_open(GSHCPU_Projective * pj, const double p[9]);

/** The image of the polygon @p poly (@p n points, x then y) under `P` with the divide, into @p out; @return @p n, or 0 where a `W` is not positive or a coordinate not finite. */
size_t gshcpu_render_projective_image(const GSHCPU_Projective * pj, const double * poly, size_t n, double * out);

/**
 * PJ5 and PJ6: the source of the device pixel (@p x, @p y).  @p poly is the image of the polygon (`gshcpu_render_projective_image`, @p n points).
 * @p out receives four premultiplied components, or is NULL to count only: @p cells gets the cells an `AREA` pixel visits (0 for the point filters).
 * @return 1 for a source, 0 where the pixel draws nothing (the horizon, the domain, a square that misses the image), -1 where an `AREA` pixel visits
 * more than @p limit cells.
 */
int gshcpu_render_projective_pixel(const GSHCPU_Projective * pj, const GSHCPU_Texture * t, uint32_t magnify, uint32_t minify, int64_t x,
    int64_t y, const double * poly, size_t n, uint64_t limit, uint64_t * cells, double out[4]);

/** IP7's point filters on the texels at the texel coordinates (@p u, @p v), the edge repeated; @p filter is not `AREA`. */
void gshcpu_render_texture_point(const GSHCPU_Texture * t, uint32_t filter, double u, double v, double out[4]);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GSHCPU_RENDER_INTERNAL_H */

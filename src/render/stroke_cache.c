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
 * The sink's cache of stroke expansions (render.h, SC7; strokes story S4, F2) and of a pattern's period rasters (PC10).
 *
 * An entry is an immutable outline with the key it was made for (the centerline's resource id, the style's, the bit
 * patterns of the canonical map's linear part and fraction, and the construction's revision) and what is known of
 * it without a pass over it.  A hit is the miss bit for bit, because the expansion is a function of exactly that
 * key (SC3) and nothing else; this file never decides anything about the outline, it only holds it.
 *
 * One `cutil` mutex guards the table, the recency list, the counters and every entry's pin count.  It is held for
 * a lookup, an insert and an eviction, and never across an expansion or a free of an outline that is not already
 * unlinked, so renders on different surfaces, `prepare` and `evict` from other threads (S14) may overlap.  An
 * entry a render pinned is never freed under it: an eviction unlinks it and the last release frees it.
 *
 * The bound is on the bytes the table accounts for (the sum of `bytes` of the listed entries, each the points and
 * subpaths of its parts and a fixed overhead): least recently used first, an entry larger than the bound is not
 * kept, and an entry that cannot be made room for is not kept either.  So the memory held never passes the bound by
 * more than the entries a render has pinned and the cache dropped.
 *
 * Room is made only from entries that no render has pinned and that the current render has not used (an epoch, moved
 * on as each render begins, stamped on an entry when it is found or kept), and only when it can be made in full: an
 * entry that cannot be kept evicts nothing.  Without the second rule a frame that uses more than the bound holds, in
 * the same order each time, misses every time: each entry kept pushes out the oldest, which is the next one the frame
 * asks for (a 1080p frame of twelve dashed hatches over 16 MiB redid every expansion, 4 times the time of a frame
 * that hits).  With it the entries the frame used first stay and the rest are used for their item and not kept, so
 * such a frame hits for what fits.  A pattern's period raster may still push out the strokes its render used (it is drawn
 * from its tile's strokes, and serves every copy without them).  Which entries are kept is all it changes: a hit is the
 * miss bit for bit.
 *
 * The list is in order of epoch: an entry that is stamped goes to the head at the same time, and the epoch only moves on.
 * So a walk from the tail that wants nothing of the current render's can stop at the first such entry, and a render that
 * has filled the cache is told so at once, however many entries it holds.
 */

#include <ghoti.io/shape-cpu/macros.h>

#include "render_internal.h"

#include <ghoti.io/cutil/mutex.h>

#include <string.h>

/** Buckets of the table. */
#define BUCKET_BITS 8
#define BUCKETS (1u << BUCKET_BITS)

typedef struct Entry {
  struct Entry * chain;         /* the bucket's next */
  struct Entry * newer;         /* the recency list: toward the head */
  struct Entry * older;
  int kind;                     /* 0: a stroke's outline (key, outline); 1: a pattern's period raster (pkey, raster) */
  GSHCPU_Stroke_Key key;
  GSHCPU_Period_Key pkey;
  double * raster;
  uint64_t weight;              /* a period raster: the weight of the tile's strokes (PC8) the pass that made it charged for each copy */
  GSHGEOM_Stroke_Outline * outline;
  GSHCPU_Stroke_Meta meta;
  GSHCPU_Run_Note * notes;      /* a run's glyph notes (ST8), the entry's own copy, which meta.notes names */
  size_t refs;                  /* renders that pinned it */
  uint64_t epoch;               /* the render that last found or kept it (the cache's epoch then) */
  int listed;                   /* in the table and the list: false once dropped */
} Entry;

struct GSHCPU_Stroke_Cache {
  GSHGEOM_Allocator alloc;
  GCU_MUTEX_T lock;
  uint64_t bound;               /* effective: never 0 */
  uint64_t held;                /* bytes of the listed entries */
  Entry * head;                 /* most recently used */
  Entry * tail;                 /* least recently used */
  uint64_t epoch;               /* moved on as each render begins */
  uint64_t used_rasters;        /* bytes of the listed period rasters of the current epoch: what no raster can push out */
  Entry * buckets[BUCKETS];
  GSHCPU_Render_Counters * counters;
};

/**
 * The bucket of a key's hash.  A key's words are often doubles, whose low bits are zero for the translations a page
 * repeats, and a multiplication carries a difference only upward: so the high half is folded down before the last one
 * and the bucket is taken from the top.  Keys that differ only in a fraction otherwise share a few buckets, and every
 * look up walks their chain.
 */
static size_t bucket_from(uint64_t h) {
  h ^= h >> 32;
  h *= UINT64_C(0x9E3779B97F4A7C15);
  return (size_t)(h >> (64 - BUCKET_BITS));
}

static size_t bucket_of(const GSHCPU_Stroke_Key * k) {
  uint64_t h = k->path_id * UINT64_C(0x9E3779B97F4A7C15);
  h ^= (k->style_id + UINT64_C(0x632BE59BD9B4E019)) * UINT64_C(0xC2B2AE3D27D4EB4F);
  for (size_t i = 0; i < 4; i++) {
    h = (h ^ k->linear[i]) * UINT64_C(0x100000001B3);
  }
  h = (h ^ k->fraction[0]) * UINT64_C(0x100000001B3);
  h = (h ^ k->fraction[1]) * UINT64_C(0x100000001B3);
  h = (h ^ k->hatch_id) * UINT64_C(0x100000001B3);
  h = (h ^ k->rule) * UINT64_C(0x100000001B3);
  return bucket_from(h);
}

static size_t bucket_of_period(const GSHCPU_Period_Key * k) {
  uint64_t h = (k->pattern_id + UINT64_C(0x51ED270B5C5A9B3D)) * UINT64_C(0x9E3779B97F4A7C15);
  h ^= (k->tile_id + UINT64_C(0x2545F4914F6CDD1D)) * UINT64_C(0xC2B2AE3D27D4EB4F);
  for (size_t i = 0; i < 4; i++) {
    h = (h ^ k->linear[i]) * UINT64_C(0x100000001B3);
  }
  h = (h ^ k->fraction[0]) * UINT64_C(0x100000001B3);
  h = (h ^ k->fraction[1]) * UINT64_C(0x100000001B3);
  return bucket_from(h);
}

static size_t bucket_of_entry(const Entry * e) {
  return e->kind ? bucket_of_period(&e->pkey) : bucket_of(&e->key);
}

static int key_equal(const GSHCPU_Stroke_Key * a, const GSHCPU_Stroke_Key * b) {
  return a->path_id == b->path_id && a->style_id == b->style_id && memcmp(a->linear, b->linear, sizeof a->linear) == 0 &&
      memcmp(a->fraction, b->fraction, sizeof a->fraction) == 0 && a->revision == b->revision &&
      a->hatch_revision == b->hatch_revision && a->hatch_id == b->hatch_id && a->rule == b->rule;
}

static int period_key_equal(const GSHCPU_Period_Key * a, const GSHCPU_Period_Key * b) {
  return memcmp(a, b, sizeof *a) == 0; /* the key is built with every byte written (padding included): see period_key_zeroed */
}

GSHCPU_Result gshcpu_stroke_cache_create(const GSHGEOM_Allocator * alloc, uint64_t bound, GSHCPU_Render_Counters * counters,
    GSHCPU_Stroke_Cache ** out) {
  GSHCPU_Stroke_Cache * c = alloc->calloc_fn(alloc->ctx, 1, sizeof *c);
  if (!c) {
    return GSHCPU_ERR_OOM;
  }
  c->alloc = *alloc;
  c->bound = bound ? bound : GSHCPU_LIMITS_DEFAULT_MAX_CACHE_BYTES;
  c->counters = counters;
  if (GCU_MUTEX_CREATE(c->lock) != 0) {
    alloc->free_fn(alloc->ctx, c);
    return GSHCPU_ERR_INTERNAL;
  }
  *out = c;
  return GSHCPU_OK;
}

/** Take @p e out of the table and the list (the lock held). */
static void unlink_entry(GSHCPU_Stroke_Cache * c, Entry * e) {
  Entry ** at = &c->buckets[bucket_of_entry(e)];
  while (*at != e) {
    at = &(*at)->chain;
  }
  *at = e->chain;
  if (e->newer) {
    e->newer->older = e->older;
  } else {
    c->head = e->older;
  }
  if (e->older) {
    e->older->newer = e->newer;
  } else {
    c->tail = e->newer;
  }
  e->chain = e->newer = e->older = NULL;
  e->listed = 0;
  c->held -= e->meta.bytes;
  if (e->kind && e->epoch == c->epoch) {
    c->used_rasters -= e->meta.bytes;
  }
}

static void free_entry(GSHCPU_Stroke_Cache * c, Entry * e) {
  if (e->kind) {
    c->alloc.free_fn(c->alloc.ctx, e->raster);
  } else {
    gshgeom_stroke_outline_destroy(e->outline);
  }
  if (e->notes) {
    c->alloc.free_fn(c->alloc.ctx, e->notes);
  }
  c->alloc.free_fn(c->alloc.ctx, e);
}

/**
 * Whether @p e may be evicted to make room: no render has pinned it, and the current render has not used it, unless it is a
 * stroke's outline and the room is for a period raster (@p for_raster).  A raster serves every copy of its pattern from one
 * hit and is drawn from its tile's strokes, which a hit on it does not need again: keeping the strokes the render used
 * before it in its place would have it drawn again every frame.
 */
static int evictable(const GSHCPU_Stroke_Cache * c, const Entry * e, int for_raster) {
  return e->refs == 0 && (e->epoch != c->epoch || (for_raster && !e->kind));
}

/**
 * Make room for @p need bytes (at most the bound) by evicting, least recently used first, entries that are evictable, onto
 * @p doomed, and say whether it was made (the lock held).  When it cannot be made in full nothing is evicted: an entry
 * that is not kept has no reason to cost another its place.
 */
static int make_room(GSHCPU_Stroke_Cache * c, uint64_t need, int for_raster, Entry ** doomed) {
  const uint64_t room = c->bound - need;
  /* The current render's rasters stay whatever the walk finds: where they alone are too much, there is nothing to look for. */
  if (for_raster && c->used_rasters > room) {
    return 0;
  }
  uint64_t held = c->held;
  Entry * e = c->tail;
  while (held > room && e) {
    if (c->counters) {
      c->counters->cache_scanned++;
    }
    if (evictable(c, e, for_raster)) {
      held -= e->meta.bytes;
    } else if (!for_raster && e->epoch == c->epoch) {
      break; /* every entry nearer the head is the current render's too */
    }
    e = e->newer;
  }
  if (held > room) {
    return 0;
  }
  e = c->tail;
  while (c->held > room && e) {
    Entry * newer = e->newer;
    if (c->counters) {
      c->counters->cache_scanned++;
    }
    if (evictable(c, e, for_raster)) {
      unlink_entry(c, e);
      if (c->counters) {
        c->counters->cache_evictions++;
      }
      e->chain = *doomed;
      *doomed = e;
    }
    e = newer;
  }
  return 1;
}

void gshcpu_stroke_cache_begin_render(GSHCPU_Stroke_Cache * c) {
  GCU_MUTEX_LOCK(c->lock);
  c->epoch++;
  c->used_rasters = 0;
  GCU_MUTEX_UNLOCK(c->lock);
}

void gshcpu_stroke_cache_destroy(GSHCPU_Stroke_Cache * c) {
  if (!c) {
    return;
  }
  GCU_MUTEX_LOCK(c->lock);
  while (c->head) {
    Entry * e = c->head;
    unlink_entry(c, e);
    if (c->counters) {
      c->counters->cache_evictions++;
    }
    free_entry(c, e); /* no render is in flight (the contract destroys a sink with no job): nothing is pinned */
  }
  GCU_MUTEX_UNLOCK(c->lock);
  GCU_MUTEX_DESTROY(c->lock);
  GSHGEOM_Allocator alloc = c->alloc;
  alloc.free_fn(alloc.ctx, c);
}

uint64_t gshcpu_stroke_cache_bytes(GSHCPU_Stroke_Cache * c) {
  GCU_MUTEX_LOCK(c->lock);
  uint64_t held = c->held;
  GCU_MUTEX_UNLOCK(c->lock);
  return held;
}

void gshcpu_stroke_cache_evict(GSHCPU_Stroke_Cache * c, uint64_t id) {
  Entry * doomed = NULL;
  GCU_MUTEX_LOCK(c->lock);
  for (size_t b = 0; b < BUCKETS; b++) {
    Entry * e = c->buckets[b];
    while (e) {
      Entry * next = e->chain;
      if (e->kind ? (e->pkey.pattern_id == id || e->pkey.tile_id == id) : (e->key.path_id == id || e->key.style_id == id || (e->key.hatch_id != 0 && e->key.hatch_id == id))) {
        unlink_entry(c, e);
        if (c->counters) {
          c->counters->cache_evictions++;
        }
        if (e->refs == 0) {
          e->chain = doomed; /* freed outside the lock */
          doomed = e;
        }
      }
      e = next;
    }
  }
  GCU_MUTEX_UNLOCK(c->lock);
  while (doomed) {
    Entry * next = doomed->chain;
    free_entry(c, doomed);
    doomed = next;
  }
}

/** To the head of the recency list (the lock held). */
static void touch(GSHCPU_Stroke_Cache * c, Entry * e) {
  if (c->head == e) {
    return;
  }
  if (e->newer) {
    e->newer->older = e->older;
  }
  if (e->older) {
    e->older->newer = e->newer;
  }
  if (c->tail == e) {
    c->tail = e->newer;
  }
  e->newer = NULL;
  e->older = c->head;
  c->head->newer = e;
  c->head = e;
}

/** Stamp @p e as the current render's and move it to the head, which keeps the list in order of epoch (the lock held). */
static void use_entry(GSHCPU_Stroke_Cache * c, Entry * e) {
  if (e->kind && e->epoch != c->epoch) {
    c->used_rasters += e->meta.bytes;
  }
  e->epoch = c->epoch;
  touch(c, e);
}

int gshcpu_stroke_cache_acquire(GSHCPU_Stroke_Cache * c, const GSHCPU_Stroke_Key * key, void ** entry,
    GSHGEOM_Stroke_Outline ** outline, GSHCPU_Stroke_Meta * meta) {
  int found = 0;
  GCU_MUTEX_LOCK(c->lock);
  for (Entry * e = c->buckets[bucket_of(key)]; e; e = e->chain) {
    if (c->counters) {
      c->counters->cache_probed++;
    }
    if (!e->kind && key_equal(&e->key, key)) {
      e->refs++;
      /* To the head of the recency list. */
      use_entry(c, e);
      *entry = e;
      *outline = e->outline;
      *meta = e->meta;
      if (c->counters) {
        c->counters->cache_hits++;
      }
      found = 1;
      break;
    }
  }
  GCU_MUTEX_UNLOCK(c->lock);
  return found;
}

int gshcpu_stroke_cache_store(GSHCPU_Stroke_Cache * c, const GSHCPU_Stroke_Key * key, GSHGEOM_Stroke_Outline * outline,
    const GSHCPU_Stroke_Meta * meta, void ** entry, GSHGEOM_Stroke_Outline ** held) {
  uint64_t need = (uint64_t)meta->bytes + sizeof(Entry);
  /* An entry that cannot be kept is not allocated; one that can be and fails to be allocated is out of memory like any
   * other allocation of a render (never swallowed: the caller still owns the outline). */
  Entry * fresh = need <= c->bound ? c->alloc.malloc_fn(c->alloc.ctx, sizeof *fresh) : NULL;
  if (need <= c->bound && !fresh) {
    return -1;
  }
  /* ST8: the glyphs' notes of a run are the entry's own, copied (the caller's are its stroke's). */
  GSHCPU_Run_Note * notes = NULL;
  if (fresh && meta->note_count > 0) {
    notes = c->alloc.malloc_fn(c->alloc.ctx, meta->note_count * sizeof *notes);
    if (!notes) {
      c->alloc.free_fn(c->alloc.ctx, fresh);
      return -1;
    }
    memcpy(notes, meta->notes, meta->note_count * sizeof *notes);
  }
  Entry * doomed = NULL;
  int result = 0;
  GCU_MUTEX_LOCK(c->lock);
  if (c->counters) {
    c->counters->cache_misses++;
  }
  for (Entry * e = c->buckets[bucket_of(key)]; e; e = e->chain) {
    if (c->counters) {
      c->counters->cache_probed++;
    }
    if (!e->kind && key_equal(&e->key, key)) {
      e->refs++;
      use_entry(c, e);
      *entry = e;
      *held = e->outline;
      result = 2;
      break;
    }
  }
  if (result == 0 && fresh) {
    if (make_room(c, need, 0, &doomed)) {
      memset(fresh, 0, sizeof *fresh);
      fresh->key = *key;
      fresh->outline = outline;
      fresh->meta = *meta;
      fresh->meta.bytes = (size_t)need; /* what is held and given back is the same number */
      fresh->notes = notes;
      fresh->meta.notes = notes;
      notes = NULL;
      fresh->refs = 1;
      fresh->epoch = c->epoch;
      fresh->listed = 1;
      size_t b = bucket_of(key);
      fresh->chain = c->buckets[b];
      c->buckets[b] = fresh;
      fresh->older = c->head;
      if (c->head) {
        c->head->newer = fresh;
      } else {
        c->tail = fresh;
      }
      c->head = fresh;
      c->held += need;
      if (c->counters) {
        c->counters->cache_kept++;
      }
      *entry = fresh;
      *held = outline;
      fresh = NULL;
      result = 1;
    }
  }
  GCU_MUTEX_UNLOCK(c->lock);
  if (fresh) {
    c->alloc.free_fn(c->alloc.ctx, fresh);
  }
  if (notes) {
    c->alloc.free_fn(c->alloc.ctx, notes);
  }
  while (doomed) {
    Entry * next = doomed->chain;
    free_entry(c, doomed);
    doomed = next;
  }
  return result;
}

int gshcpu_period_cache_acquire(GSHCPU_Stroke_Cache * c, const GSHCPU_Period_Key * key, void ** entry, const double ** raster) {
  uint64_t weight;
  return gshcpu_period_cache_acquire_weighted(c, key, entry, raster, &weight);
}

int gshcpu_period_cache_acquire_weighted(GSHCPU_Stroke_Cache * c, const GSHCPU_Period_Key * key, void ** entry, const double ** raster,
    uint64_t * weight) {
  int found = 0;
  GCU_MUTEX_LOCK(c->lock);
  for (Entry * e = c->buckets[bucket_of_period(key)]; e; e = e->chain) {
    if (e->kind && period_key_equal(&e->pkey, key)) {
      e->refs++;
      use_entry(c, e);
      *entry = e;
      *raster = e->raster;
      *weight = e->weight;
      if (c->counters) {
        c->counters->period_hits++;
      }
      found = 1;
      break;
    }
  }
  GCU_MUTEX_UNLOCK(c->lock);
  return found;
}

/** What the cache accounts for a raster of @p pixels pixels: its doubles and the entry. */
static uint64_t period_need(size_t pixels) {
  return (uint64_t)pixels * 4u * sizeof(double) + sizeof(Entry);
}

int gshcpu_period_cache_fits(GSHCPU_Stroke_Cache * c, size_t pixels) {
  return period_need(pixels) <= c->bound;
}

double * gshcpu_period_cache_make(GSHCPU_Stroke_Cache * c, size_t pixels) {
  return c->alloc.malloc_fn(c->alloc.ctx, pixels * 4u * sizeof(double));
}

void gshcpu_period_cache_free(GSHCPU_Stroke_Cache * c, double * raster) {
  c->alloc.free_fn(c->alloc.ctx, raster);
}

int gshcpu_period_cache_store(GSHCPU_Stroke_Cache * c, const GSHCPU_Period_Key * key, double * raster, size_t pixels, void ** entry) {
  return gshcpu_period_cache_store_weighted(c, key, raster, pixels, entry, 0);
}

int gshcpu_period_cache_store_weighted(GSHCPU_Stroke_Cache * c, const GSHCPU_Period_Key * key, double * raster, size_t pixels, void ** entry,
    uint64_t weight) {
  const uint64_t need = period_need(pixels);
  Entry * fresh = need <= c->bound ? c->alloc.malloc_fn(c->alloc.ctx, sizeof *fresh) : NULL;
  if (need <= c->bound && !fresh) {
    return -1;
  }
  Entry * doomed = NULL;
  int result = 0;
  GCU_MUTEX_LOCK(c->lock);
  if (c->counters) {
    c->counters->period_misses++;
  }
  for (Entry * e = c->buckets[bucket_of_period(key)]; e; e = e->chain) {
    if (e->kind && period_key_equal(&e->pkey, key)) {
      e->refs++;
      use_entry(c, e);
      *entry = e;
      result = 2;
      break;
    }
  }
  if (result == 0 && fresh) {
    if (make_room(c, need, 1, &doomed)) {
      memset(fresh, 0, sizeof *fresh);
      fresh->kind = 1;
      fresh->pkey = *key;
      fresh->raster = raster;
      fresh->weight = weight;
      fresh->meta.bytes = (size_t)need;
      fresh->refs = 1;
      fresh->epoch = c->epoch;
      fresh->listed = 1;
      const size_t b = bucket_of_period(key);
      fresh->chain = c->buckets[b];
      c->buckets[b] = fresh;
      fresh->older = c->head;
      if (c->head) {
        c->head->newer = fresh;
      } else {
        c->tail = fresh;
      }
      c->head = fresh;
      c->used_rasters += need;
      c->held += need;
      if (c->counters) {
        c->counters->period_kept++;
      }
      *entry = fresh;
      fresh = NULL;
      result = 1;
    }
  }
  GCU_MUTEX_UNLOCK(c->lock);
  if (fresh) {
    c->alloc.free_fn(c->alloc.ctx, fresh);
  }
  while (doomed) {
    Entry * next = doomed->chain;
    free_entry(c, doomed);
    doomed = next;
  }
  return result;
}

void gshcpu_stroke_cache_release(GSHCPU_Stroke_Cache * c, void * entry) {
  Entry * e = entry;
  int free_it = 0;
  GCU_MUTEX_LOCK(c->lock);
  e->refs--;
  free_it = e->refs == 0 && !e->listed;
  GCU_MUTEX_UNLOCK(c->lock);
  if (free_it) {
    free_entry(c, e);
  }
}

void gshcpu_stroke_cache_count(GSHCPU_Stroke_Cache * c, size_t offset) {
  gshcpu_stroke_cache_add(c, offset, 1u);
}

void gshcpu_stroke_cache_raise(GSHCPU_Stroke_Cache * c, size_t offset, uint64_t value) {
  if (!c->counters || value == 0) {
    return;
  }
  GCU_MUTEX_LOCK(c->lock);
  uint64_t * at = (uint64_t *)(void *)((unsigned char *)c->counters + offset);
  if (value > *at) {
    *at = value;
  }
  GCU_MUTEX_UNLOCK(c->lock);
}

void gshcpu_stroke_cache_add(GSHCPU_Stroke_Cache * c, size_t offset, uint64_t amount) {
  if (!c->counters || amount == 0) {
    return;
  }
  GCU_MUTEX_LOCK(c->lock);
  (*(uint64_t *)(void *)((unsigned char *)c->counters + offset)) += amount;
  GCU_MUTEX_UNLOCK(c->lock);
}

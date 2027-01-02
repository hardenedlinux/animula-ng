/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2026-2027
 *     "Mu Lei" known as "NalaGinrut" <roy@hardenedlinux.org>
 *
 * Animula-NG is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published
 * by the Free Software Foundation, either version 2 of the License,
 * or (at your option) any later version.
 *
 * Animula-NG is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
/*
 * Experimental OBG-NG GC backend (opt-in via -DAN_GC_OBG / make GC=obg).
 * Included by core/heap.c when AN_GC_OBG is defined.
 *
 * One fixed uint32_t arena partitioned into:
 *   [1 .. long_end)         : Object-Based Generational (OBG) long-lived heap
 *                             with intrusive per-class cache free-lists,
 *                             two-level safe generations (GEN1 / GEN2 / PERM),
 *                             and incremental bounded-step tri-color GC.
 *   [long_end .. heap_words): optional per-invocation scratch region (bump
 *                             pointer, O(1) reset, fail-closed on full,
 *                             iterative escape promotion to long heap).
 *
 * 32-bit block header layout (configurable AN_HDR_SIZE_BITS in 16..20):
 *   bits 0..(S-1)    : size     (payload words, default 16b = 65535 = ~256 KB)
 *   bits S..(S+2)    : cls      (cache class 0..7)
 *   bits (S+3)..(S+5): kind     (AN_HK_*, 0..7)
 *   bits (S+6)..(S+7): gen      (0=FREE, 1=GEN1, 2=GEN2, 3=PERM)
 *   bits (S+8)..(S+9): color    (0=WHITE, 1=GRAY, 2=BLACK)
 *   bit  (S+10)      : rem      (1 if recorded in old->young remembered set)
 *   bit  (S+11)      : region   (0=LONG, 1=SCRATCH)
 *   bits (S+12)..31  : reserved (20 - S bits, always 0)
 *
 * Zero runtime os_malloc/os_free, zero recursion, zero C generics.
 */

#define HDR_SIZE_MASK AN_MAX_OBJ_WORDS
#define HDR_CLS_SHIFT AN_HDR_SIZE_BITS
#define HDR_KIND_SHIFT (AN_HDR_SIZE_BITS + 3u)
#define HDR_GEN_SHIFT (AN_HDR_SIZE_BITS + 6u)
#define HDR_COL_SHIFT (AN_HDR_SIZE_BITS + 8u)
#define HDR_REM (1u << (AN_HDR_SIZE_BITS + 10u))
#define HDR_SCRATCH (1u << (AN_HDR_SIZE_BITS + 11u))
#define HDR_GEN_MASK (0x3u << HDR_GEN_SHIFT)
#define HDR_GEN_OLD_BIT (2u << HDR_GEN_SHIFT)
#define HDR_COL_MASK (0x3u << HDR_COL_SHIFT)
#define HDR_GRAY_BIT (AN_COL_GRAY << HDR_COL_SHIFT)
#define HDR_GRAY_TO_BLACK ((AN_COL_GRAY ^ AN_COL_BLACK) << HDR_COL_SHIFT)

#if defined(__ZEPHYR__) && defined(AN_GC_OBG_RAMFUNC)
#define AN_OBG_HOT __attribute__ ((section (".ramfunc"), noinline))
#else
#define AN_OBG_HOT
#endif

#define HDR_SIZE(h) ((h) & HDR_SIZE_MASK)
#define HDR_CLS(h) (((h) >> HDR_CLS_SHIFT) & 0x7u)
#define HDR_KIND(h) (((h) >> HDR_KIND_SHIFT) & 0x7u)
#define HDR_GEN(h) (((h) >> HDR_GEN_SHIFT) & 0x3u)
#define HDR_COLOR(h) (((h) >> HDR_COL_SHIFT) & 0x3u)

#define AN_GEN_FREE 0u
#define AN_GEN1 1u
#define AN_GEN2 2u
#define AN_GEN_PERM 3u

#define AN_COL_WHITE 0u
#define AN_COL_GRAY 1u
#define AN_COL_BLACK 2u

#define AN_GC_IDLE 0u
#define AN_GC_MARK 1u
#define AN_GC_SWEEP 2u

/* Incremental root scan sub-phases inside AN_GC_MARK (Step C). */
#define AN_RS_IDLE 0u
#define AN_RS_GLOBALS 1u
#define AN_RS_STACK 2u
#define AN_RS_ACTORS 3u
#define AN_RS_MBOX 4u
#define AN_RS_PERM 5u
#define AN_RS_DONE 6u

/* Hard real-time mode (f_max = 33%, S_max = 4 words): Major-only cycles,
 * trigger just above f_max, fixed 8-word mark and 8-block sweep budgets. */
#define AN_GC_RT_MARK_WORDS 8u
#define AN_GC_RT_SWEEP_BLOCKS 8u
#define AN_GC_RT_TRIGGER_PCT 35u

#define MK_HDR(size, cls, kind, gen, col, rem, scr)                       \
  (((uint32_t)(size) & HDR_SIZE_MASK)                                     \
   | (((uint32_t)(cls) & 0x7u) << HDR_CLS_SHIFT)                          \
   | (((uint32_t)(kind) & 0x7u) << HDR_KIND_SHIFT)                        \
   | (((uint32_t)(gen) & 0x3u) << HDR_GEN_SHIFT)                          \
   | (((uint32_t)(col) & 0x3u) << HDR_COL_SHIFT) | ((rem) ? HDR_REM : 0u) \
   | ((scr) ? HDR_SCRATCH : 0u))

#define SET_COLOR(h, col) \
  (((h) & ~HDR_COL_MASK) | (((uint32_t)(col) & 0x3u) << HDR_COL_SHIFT))
#define SET_GEN(h, gen) \
  (((h) & ~HDR_GEN_MASK) | (((uint32_t)(gen) & 0x3u) << HDR_GEN_SHIFT))

/* Fixed classes 0..6 hold 4 << cls payload words (4, 8, 16, 32, 64, 128, 256);
 * cls 7 is the variable-size large overflow class. */
#define CLS_WORDS(cls) (4u << (cls))

static const uint32_t cls_batch_tab[AN_OBG_CLASSES]
  = {16u, 8u, 8u, 4u, 2u, 2u, 1u, 1u};

static uint32_t class_for_words (uint32_t payload_words)
{
  uint32_t x, c;
  if (payload_words <= 4u)
    return 0u;
  if (payload_words > 256u)
    return 7u;
  x = (payload_words - 1u) >> 2; /* 1..63 */
  c = 1u;
  if (x >= 16u)
  {
    x >>= 4;
    c += 4u;
  }
  if (x >= 4u)
  {
    x >>= 2;
    c += 2u;
  }
  if (x >= 2u)
    c += 1u;
  return c;
}

static bool is_ref_obj (an_obj o)
{
  return o.v != 0u && o.t < 64u
         && ((AN_REF_TYPE_MASK64 >> o.t) & (uint64_t)1u) != 0u;
}

static bool valid_ref (const an_vm *vm, uint32_t ref)
{
  uint32_t h;
  if (vm->heap == NULL || ref == 0u || ref >= vm->heap_words)
    return false;
  h = vm->heap[ref];
  return HDR_SIZE (h) < vm->heap_words - ref;
}

/* Forward declarations for write barrier and promotion. */
static void shade_ref (an_vm *vm, uint32_t ref);
static void scan_children (an_vm *vm, uint32_t ref);
static void rem_record (an_vm *vm, uint32_t parent);
static void obg_barrier_edge (an_vm *vm, uint32_t parent, uint32_t child);
static uint32_t alloc_long (an_vm *vm, uint32_t kind, uint32_t payload_words);
static void shade_scratch_long_refs (an_vm *vm, uint32_t root_ref,
                                     uint32_t q[AN_SCRATCH_PROMOTE_CAP]);
static uint32_t promote_ref (an_vm *vm, uint32_t root_ref, an_status *st);
static an_obj promote_obj (an_vm *vm, an_obj o, an_status *st);

/* ---------------------------------------------------------------- */
/* Initialization & Accessors                                        */
/* ---------------------------------------------------------------- */

static void refill_cache (an_vm *vm, uint32_t cls)
{
  uint32_t sw, stride, batch, k;
  if (cls >= 7u)
    return;
  sw = CLS_WORDS (cls);
  stride = sw + 1u;
  batch = vm->gc_hard_rt ? 1u : cls_batch_tab[cls];
  /*@ loop variant batch - k; */
  for (k = 0u; k < batch; k++)
  {
    uint32_t r = vm->bump_cur;
    if (r >= vm->long_end || vm->long_end - r < stride)
      break;
    vm->bump_cur = r + stride;
    vm->heap[r]
      = MK_HDR (sw, cls, AN_HK_FREE, AN_GEN_FREE, AN_COL_WHITE, 0u, 0u);
    if (r + 1u < vm->heap_words)
      vm->heap[r + 1u] = vm->cache_free[cls];
    vm->cache_free[cls] = r;
  }
}

an_status an_heap_init_ex (an_vm *vm, uint32_t long_bytes,
                           uint32_t scratch_bytes)
{
  uint32_t long_words = long_bytes >> 2;
  uint32_t scratch_words = scratch_bytes >> 2;
  uint32_t total_words;
  uint32_t i;

  if (long_words < 16u)
    return AN_E_NOMEM;
  if (long_words > (1u << 26))
    long_words = (1u << 26);
  if (scratch_words > (1u << 24))
    scratch_words = (1u << 24);
  total_words = long_words + scratch_words;

  vm->heap = (uint32_t *)os_malloc (((size_t)total_words) << 2);
  if (vm->heap == NULL)
    return AN_E_NOMEM;
  an_memset (vm->heap, 0, ((size_t)total_words) << 2);

  vm->heap_words = total_words;
  vm->long_end = long_words;
  vm->bump_cur = 1u;
  /* Pure bitwise pacing thresholds (no division on hot path):
   * trigger incremental GC at 1/4 free (75% full), boost at 1/8 free. */
  vm->gc_trigger_live = (long_words - 1u) - (long_words >> 2);
  vm->gc_urgent_live = (long_words - 1u) - (long_words >> 3);
  /*@ loop variant AN_OBG_CLASSES - i; */
  for (i = 0u; i < AN_OBG_CLASSES; i++)
    vm->cache_free[i] = 0u;

  vm->mark_sp = 0u;
  vm->mark_overflow = false;
  vm->rem_count = 0u;
  vm->rem_overflow = false;
  vm->gc_phase = AN_GC_IDLE;
  vm->root_phase = AN_RS_IDLE;
  vm->root_actor = 0u;
  vm->root_slot = 0u;
  vm->gc_major = false;
  vm->gc_hard_rt = false;
  vm->sweep_cur = 1u;
  vm->sweep_end = 1u;
  vm->gen1_min = long_words;
  vm->gen1_max = 1u;
  vm->alloc_since_gc = 0u;
  vm->minor_since_major = 0u;
  vm->live_objs = 0u;
  vm->live_words = 0u;
  vm->gc_count = 0u;
  vm->gc_minor_count = 0u;
  vm->gc_major_count = 0u;
  vm->gc_finish_count = 0u;
  vm->gc_rebalance_count = 0u;
  vm->gc_mark_ovf_count = 0u;
  vm->peak_live_words = 0u;
  vm->rt_mark_words = AN_GC_RT_MARK_WORDS;
  vm->rt_sweep_blocks = AN_GC_RT_SWEEP_BLOCKS;
  vm->alloc_cache_hits = 0u;
  vm->alloc_heap_carves = 0u;
  vm->alloc_scratch_hits = 0u;

  vm->scratch_top = long_words;
  vm->scratch_peak_words = 0u;
  vm->scratch_oom_count = 0u;
  vm->promote_root = 0u;
  vm->rescan_cur = 0u;
  vm->perm_count = 0u;
  vm->rem_scan_cur = 0u;
  vm->rem_scan_end = 0u;
  vm->scan_obj = 0u;
  vm->scan_cur = 0u;
  vm->scan_is_rem = false;
  vm->scratch_active = false;
  vm->nroots = 0u;

  /* Pre-warm cls 0 (Pair cache) with one small batch if arena has room. */
  if (long_words >= 64u)
    refill_cache (vm, 0u);
  return AN_OK;
}

an_status an_heap_init (an_vm *vm, uint32_t bytes)
{
  return an_heap_init_ex (vm, bytes, 0u);
}

uint32_t an_heap_size (const an_vm *vm, uint32_t ref)
{
  if (!valid_ref (vm, ref))
    return 0u;
  return HDR_SIZE (vm->heap[ref]);
}

uint32_t an_heap_live_objs (const an_vm *vm)
{
  return vm->live_objs;
}

void an_heap_mark_perm (an_vm *vm, uint32_t ref)
{
  uint32_t h, old_gen;
  if (!valid_ref (vm, ref) || ref >= vm->long_end)
    return;
  h = vm->heap[ref];
  old_gen = HDR_GEN (h);
  if (old_gen == AN_GEN_FREE)
    return;
  vm->heap[ref] = SET_GEN (h, AN_GEN_PERM);
  if (old_gen != AN_GEN_PERM)
    vm->perm_count++;
  if (old_gen == AN_GEN1)
  {
    /* Preserve any existing GEN1 children across future Minor/active GC. */
    rem_record (vm, ref);
  }
  if (vm->gc_phase == AN_GC_MARK)
    scan_children (vm, ref);
}

an_obj an_heap_get (const an_vm *vm, uint32_t ref, uint32_t w)
{
  uint32_t sz, idx;
  if (!valid_ref (vm, ref))
    return an_unspec ();
  sz = HDR_SIZE (vm->heap[ref]);
  if (w > sz || sz - w < 2u || ref >= vm->heap_words - 1u)
    return an_unspec ();
  idx = ref + 1u + w;
  if (idx >= vm->heap_words || vm->heap_words - idx < 2u)
    return an_unspec ();
  return load_obj (&vm->heap[idx]);
}

void an_heap_set (an_vm *vm, uint32_t ref, uint32_t w, an_obj o)
{
  uint32_t h, sz, idx;
  if (vm->heap == NULL || ref == 0u || ref >= vm->heap_words)
    return;
  h = vm->heap[ref];
  sz = HDR_SIZE (h);
  if (sz >= vm->heap_words - ref || w > sz || sz - w < 2u
      || ref >= vm->heap_words - 1u)
    return;
  idx = ref + 1u + w;
  if (idx >= vm->heap_words || vm->heap_words - idx < 2u)
    return;

  /* Bitwise fast-path write barrier: skips immediately for non-ref values and
   * for LONG refs stored into GEN1 parents outside active GC phases. */
  if ((h & HDR_SCRATCH) == 0u && ref < vm->long_end && is_ref_obj (o)
      && ((h & HDR_GEN_OLD_BIT) != 0u || vm->gc_phase != AN_GC_IDLE
          || o.v >= vm->long_end)
      && valid_ref (vm, o.v))
  {
    /* Escape promotion: LONG parent storing a SCRATCH child. */
    if (o.v >= vm->long_end)
    {
      an_status pst = AN_OK;
      o = promote_obj (vm, o, &pst);
      if (pst != AN_OK)
      {
        vm->status = pst;
        return;
      }
      /* Re-read parent header after potential GC during promotion. */
      h = vm->heap[ref];
    }
    if (o.v != 0u && o.v < vm->long_end)
      obg_barrier_edge (vm, ref, o.v);
    (void)h;
  }
  store_obj (&vm->heap[idx], o);
}

uint32_t an_heap_word (const an_vm *vm, uint32_t ref, uint32_t w)
{
  uint32_t sz, idx;
  if (!valid_ref (vm, ref))
    return 0u;
  sz = HDR_SIZE (vm->heap[ref]);
  if (w >= sz || ref >= vm->heap_words - 1u)
    return 0u;
  idx = ref + 1u + w;
  if (idx >= vm->heap_words)
    return 0u;
  return vm->heap[idx];
}

void an_heap_set_word (an_vm *vm, uint32_t ref, uint32_t w, uint32_t val)
{
  uint32_t h, sz, idx;
  if (!valid_ref (vm, ref))
    return;
  h = vm->heap[ref];
  sz = HDR_SIZE (h);
  if (w >= sz || ref >= vm->heap_words - 1u)
    return;
  idx = ref + 1u + w;
  if (idx >= vm->heap_words)
    return;
  if (w == AN_CLO_W_SCLO && val != 0u && ref < vm->long_end
      && (h & HDR_SCRATCH) == 0u && HDR_KIND (h) == AN_HK_CLOSURE)
  {
    if (val >= vm->long_end && val < vm->heap_words)
    {
      an_status pst = AN_OK;
      val = promote_ref (vm, val, &pst);
      if (pst != AN_OK)
      {
        vm->status = pst;
        return;
      }
    }
    obg_barrier_edge (vm, ref, val);
  }
  vm->heap[idx] = val;
}

uint8_t an_heap_byte (const an_vm *vm, uint32_t ref, uint32_t i)
{
  uint32_t w = 1u + (i >> 2);
  uint32_t word = an_heap_word (vm, ref, w);
  return (uint8_t)((word >> ((i & 3u) << 3)) & 0xFFu);
}

void an_heap_set_byte (an_vm *vm, uint32_t ref, uint32_t i, uint8_t b)
{
  uint32_t w = 1u + (i >> 2);
  uint32_t shift = (i & 3u) << 3;
  uint32_t word = an_heap_word (vm, ref, w);
  word = (word & ~(0xFFu << shift)) | ((uint32_t)b << shift);
  an_heap_set_word (vm, ref, w, word);
}

bool an_push_root (an_vm *vm, an_obj o)
{
  if (vm->nroots >= AN_TMP_ROOTS)
    return false;
  an_gc_root_barrier (vm, o);
  vm->roots[vm->nroots++] = o;
  return true;
}

void an_pop_roots (an_vm *vm, uint32_t n)
{
  vm->nroots = (n > vm->nroots) ? 0u : vm->nroots - n;
}

/* ---------------------------------------------------------------- */
/* Incremental Generational Tri-Color Mark & OBG Cache Sweep         */
/* ---------------------------------------------------------------- */

static void rem_record (an_vm *vm, uint32_t parent)
{
  uint32_t h;
  if (parent == 0u || parent >= vm->long_end)
    return;
  h = vm->heap[parent];
  if ((h & HDR_REM) != 0u)
    return;
  if (vm->rem_count < AN_GC_REM_CAP)
  {
    vm->heap[parent] = h | HDR_REM;
    vm->rem_set[vm->rem_count++] = parent;
  }
  else
  {
    vm->rem_overflow = true;
  }
}

static void shade_ref (an_vm *vm, uint32_t ref)
{
  uint32_t h, gen;
  if (ref == 0u || ref >= vm->long_end || !valid_ref (vm, ref))
    return;
  h = vm->heap[ref];
  gen = HDR_GEN (h);
  if (gen == AN_GEN_FREE)
    return;
  if (!vm->gc_major && gen != AN_GEN1)
    return;
  if (HDR_COLOR (h) != AN_COL_WHITE)
    return;
  vm->heap[ref] = SET_COLOR (h, AN_COL_GRAY);
  if (vm->mark_sp < AN_MARK_STACK)
    vm->mark_stack[vm->mark_sp++] = ref;
  else
  {
    if (!vm->mark_overflow)
      vm->gc_mark_ovf_count++;
    vm->mark_overflow = true;
  }
}

static void obg_barrier_edge (an_vm *vm, uint32_t parent, uint32_t child)
{
  uint32_t h, ch, cgen;
  if (parent == 0u || parent >= vm->long_end || child == 0u
      || child >= vm->long_end || !valid_ref (vm, parent)
      || !valid_ref (vm, child))
    return;
  h = vm->heap[parent];
  if ((h & HDR_SCRATCH) != 0u || HDR_GEN (h) == AN_GEN_FREE)
    return;
  ch = vm->heap[child];
  cgen = HDR_GEN (ch);
  if (cgen == AN_GEN_FREE)
    return;
  /* Generational barrier: GEN2/PERM parent (or GEN1 ahead of sweep) -> GEN1
   * child. Skipped in hard real-time mode (Major-only never uses rem_set). */
  if (!vm->gc_hard_rt
      && ((h & HDR_GEN_OLD_BIT) != 0u
          || (vm->gc_phase == AN_GC_SWEEP && parent >= vm->sweep_cur))
      && cgen == AN_GEN1)
    rem_record (vm, parent);
  /* Incremental tri-color barrier during MARK phase. */
  if (vm->gc_phase == AN_GC_MARK)
  {
    if (vm->gc_major)
    {
      if (HDR_COLOR (h) == AN_COL_BLACK && HDR_COLOR (ch) == AN_COL_WHITE)
        shade_ref (vm, child);
    }
    else
    {
      /* In Minor GC, GEN2/PERM parents act as BLACK. */
      if (((h & HDR_GEN_OLD_BIT) != 0u || HDR_COLOR (h) == AN_COL_BLACK)
          && cgen == AN_GEN1 && HDR_COLOR (ch) == AN_COL_WHITE)
        shade_ref (vm, child);
    }
  }
}

static inline void shade_words_major (uint32_t *heap, uint32_t lim,
                                      uint32_t *mstk, uint32_t *msp_io,
                                      bool *ovf_io, uint32_t t, uint32_t v)
{
  uint32_t h, gc;
  t &= 0xFFu;
  if (t < 32u ? (((AN_HEAP_TYPE_MASK >> t) & 1u) == 0u) : (t != AN_T_FRAME2))
    return;
  if (v == 0u || v >= lim)
    return;
  h = heap[v];
  gc = (h >> HDR_GEN_SHIFT) & 0xFu;
  if (gc == 0u || gc >= 4u)
    return;
  heap[v] = h | HDR_GRAY_BIT;
  if (*msp_io < AN_MARK_STACK)
    mstk[(*msp_io)++] = v;
  else
    *ovf_io = true;
}

static inline void shade_words_minor (uint32_t *heap, uint32_t lim,
                                      uint32_t *mstk, uint32_t *msp_io,
                                      bool *ovf_io, uint32_t t, uint32_t v)
{
  uint32_t h;
  t &= 0xFFu;
  if (t < 32u ? (((AN_HEAP_TYPE_MASK >> t) & 1u) == 0u) : (t != AN_T_FRAME2))
    return;
  if (v == 0u || v >= lim)
    return;
  h = heap[v];
  if (((h >> HDR_GEN_SHIFT) & 0xFu) != AN_GEN1)
    return;
  heap[v] = h | HDR_GRAY_BIT;
  if (*msp_io < AN_MARK_STACK)
    mstk[(*msp_io)++] = v;
  else
    *ovf_io = true;
}

static AN_OBG_HOT void shade_range (an_vm *vm, const uint32_t *p, uint32_t n)
{
  uint32_t *heap = vm->heap;
  uint32_t *mstk = vm->mark_stack;
  uint32_t lim = vm->long_end;
  uint32_t msp = vm->mark_sp;
  bool ovf = vm->mark_overflow;
  uint32_t i;

  if (vm->gc_major)
  {
    /*@ loop variant n - i; */
    for (i = 0u; i < n; i++)
      shade_words_major (heap, lim, mstk, &msp, &ovf, p[i << 1],
                         p[(i << 1) + 1u]);
  }
  else
  {
    /*@ loop variant n - i; */
    for (i = 0u; i < n; i++)
      shade_words_minor (heap, lim, mstk, &msp, &ovf, p[i << 1],
                         p[(i << 1) + 1u]);
  }
  if (!vm->mark_overflow && ovf)
    vm->gc_mark_ovf_count++;
  vm->mark_sp = msp;
  vm->mark_overflow = ovf;
}

static AN_OBG_HOT void shade_objs (an_vm *vm, const an_obj *objs, uint32_t n)
{
  uint32_t *heap = vm->heap;
  uint32_t *mstk = vm->mark_stack;
  uint32_t lim = vm->long_end;
  uint32_t msp = vm->mark_sp;
  bool ovf = vm->mark_overflow;
  uint32_t i;

  if (vm->gc_major)
  {
    /*@ loop variant n - i; */
    for (i = 0u; i < n; i++)
      shade_words_major (heap, lim, mstk, &msp, &ovf, objs[i].t, objs[i].v);
  }
  else
  {
    /*@ loop variant n - i; */
    for (i = 0u; i < n; i++)
      shade_words_minor (heap, lim, mstk, &msp, &ovf, objs[i].t, objs[i].v);
  }
  if (!vm->mark_overflow && ovf)
    vm->gc_mark_ovf_count++;
  vm->mark_sp = msp;
  vm->mark_overflow = ovf;
}

void an_obg_root_barrier_slow (an_vm *vm, an_obj o)
{
  if (vm->gc_phase != AN_GC_MARK || vm->heap == NULL)
    return;
  shade_objs (vm, &o, 1u);
}

void an_obg_ref_barrier_slow (an_vm *vm, uint32_t ref)
{
  if (vm->gc_phase != AN_GC_MARK || vm->heap == NULL || ref == 0u)
    return;
  shade_ref (vm, ref);
}

static AN_OBG_HOT uint32_t scan_children_step (an_vm *vm, uint32_t ref,
                                               uint32_t *cur_w,
                                               uint32_t word_budget,
                                               bool *done_out)
{
  uint32_t h, size, kind, avail, w, used = 0u;
  *done_out = true;
  if (ref == 0u || ref >= vm->heap_words)
    return 1u;
  if (word_budget == 0u)
  {
    *done_out = false;
    return 0u;
  }
  h = vm->heap[ref];
  size = HDR_SIZE (h);
  kind = HDR_KIND (h);
  avail = vm->heap_words - ref - 1u;
  if (size > avail)
    size = avail;

  switch (kind)
  {
  case AN_HK_PAIR:
  case AN_HK_VECTOR:
  {
    uint32_t n, bn;
    w = *cur_w;
    n = (w < size) ? ((size - w) >> 1) : 0u;
    bn = (word_budget + 1u) >> 1;
    if (n > bn)
      n = bn;
    if (n > 0u)
    {
      shade_range (vm, &vm->heap[ref + 1u + w], n);
      w += n << 1;
      used = n << 1;
    }
    *cur_w = w;
    *done_out = (w + 2u > size);
    return (used > 0u) ? used : 1u;
  }
  case AN_HK_CLOSURE:
  {
    uint32_t info = (size > AN_CLO_W_INFO && ref + 1u < vm->heap_words)
                      ? vm->heap[ref + 1u]
                      : 0u;
    uint32_t env = info & 0xFFu;
    uint32_t end_w = AN_CLO_W_ENV + (env << 1);
    uint32_t n, bn;
    if (end_w > size)
      end_w = size;
    w = *cur_w;
    if (w == 0u)
    {
      if (size > AN_CLO_W_SCLO && ref + 1u + AN_CLO_W_SCLO < vm->heap_words)
        shade_ref (vm, vm->heap[ref + 1u + AN_CLO_W_SCLO]);
      used += 1u;
      w = AN_CLO_W_ENV;
    }
    n = (w < end_w) ? ((end_w - w) >> 1) : 0u;
    bn = (used < word_budget) ? ((word_budget - used + 1u) >> 1) : 0u;
    if (n > bn)
      n = bn;
    if (n > 0u)
    {
      shade_range (vm, &vm->heap[ref + 1u + w], n);
      w += n << 1;
      used += n << 1;
    }
    *cur_w = w;
    *done_out = (w + 2u > end_w);
    return (used > 0u) ? used : 1u;
  }
  default:
    *cur_w = size;
    *done_out = true;
    return 1u;
  }
}

static void scan_children (an_vm *vm, uint32_t ref)
{
  uint32_t cur = 0u;
  bool done = false;
  (void)scan_children_step (vm, ref, &cur, AN_MAX_OBJ_WORDS + 1u, &done);
}

static AN_OBG_HOT void shade_roots (an_vm *vm)
{
  if (vm->stack != NULL)
  {
    uint32_t lim = (vm->sp < vm->stack_cap) ? vm->sp : vm->stack_cap;
    if (lim > 0u)
      shade_objs (vm, vm->stack, lim);
  }
  if (vm->globals != NULL && vm->prog != NULL && vm->prog->nglobals > 0u)
    shade_objs (vm, vm->globals, vm->prog->nglobals);
  if (vm->nroots > 0u)
  {
    uint32_t nr = (vm->nroots < AN_TMP_ROOTS) ? vm->nroots : AN_TMP_ROOTS;
    shade_objs (vm, vm->roots, nr);
  }
  if (vm->clo != 0u)
    shade_ref (vm, vm->clo);
  if (vm->promote_root != 0u && vm->gc_phase == AN_GC_MARK)
  {
    uint32_t pq[AN_SCRATCH_PROMOTE_CAP];
    an_memset (pq, 0, sizeof (pq));
    shade_scratch_long_refs (vm, vm->promote_root, pq);
  }
  if (vm->gc_major && vm->perm_count > 0u)
  {
    /* Unrooted PERM objects survive sweep unconditionally, so Major GC must
     * scan their children (rem_set is cleared at Major GC start). */
    uint32_t r = 1u;
    uint32_t lim = (vm->bump_cur <= vm->long_end) ? vm->bump_cur : vm->long_end;
    /*@ loop variant lim - r; */
    while (r < lim)
    {
      uint32_t h = vm->heap[r];
      uint32_t sz = HDR_SIZE (h);
      if (HDR_GEN (h) == AN_GEN_PERM)
        scan_children (vm, r);
      if (sz >= lim - r)
        break;
      r += sz + 1u;
    }
  }
#if AN_FEAT_PORTS
  shade_objs (vm, &vm->cur_in, 1u);
  shade_objs (vm, &vm->cur_out, 1u);
  shade_objs (vm, &vm->cur_err, 1u);
#endif
  shade_objs (vm, &vm->dyn_syms, 1u);
#if !defined(AN_KERNEL)
  if (vm->main_done)
    shade_objs (vm, &vm->main_result, 1u);
  {
    uint32_t a;
    for (a = 0u; a < AN_MAX_ACTORS; a++)
    {
      const an_actor *ac = &vm->actors[a];
      if (ac->state == AN_ACTOR_DEAD)
        continue;
      if (a != (uint32_t)vm->cur_actor)
      {
        if (ac->stack != NULL)
        {
          uint32_t lim = (ac->sp < ac->stack_cap) ? ac->sp : ac->stack_cap;
          if (lim > 0u)
            shade_objs (vm, ac->stack, lim);
        }
        if (ac->clo != 0u)
          shade_ref (vm, ac->clo);
      }
      if (ac->mbox_count > 0u)
      {
        uint32_t mc
          = (ac->mbox_count < AN_MAILBOX_CAP) ? ac->mbox_count : AN_MAILBOX_CAP;
        uint32_t head = (uint32_t)ac->mbox_head % AN_MAILBOX_CAP;
        uint32_t first = AN_MAILBOX_CAP - head;
        if (first >= mc)
        {
          shade_objs (vm, &ac->mbox[head], mc);
        }
        else
        {
          shade_objs (vm, &ac->mbox[head], first);
          shade_objs (vm, &ac->mbox[0], mc - first);
        }
      }
    }
  }
#endif
}

void an_obg_shade_roots_bench (an_vm *vm, bool major)
{
  if (vm->heap == NULL)
    return;
  vm->gc_major = major;
  vm->mark_sp = 0u;
  vm->mark_overflow = false;
  shade_roots (vm);
}

void an_obg_reset_colors_bench (an_vm *vm)
{
  uint32_t r = 1u;
  uint32_t lim;
  if (vm->heap == NULL)
    return;
  lim = (vm->bump_cur <= vm->long_end) ? vm->bump_cur : vm->long_end;
  /*@ loop variant lim - r; */
  while (r < lim)
  {
    uint32_t h = vm->heap[r];
    uint32_t sz = HDR_SIZE (h);
    if (HDR_GEN (h) != AN_GEN_FREE && HDR_COLOR (h) != AN_COL_WHITE)
      vm->heap[r] = SET_COLOR (h, AN_COL_WHITE);
    if (sz >= lim - r)
      break;
    r += sz + 1u;
  }
  vm->mark_sp = 0u;
  vm->mark_overflow = false;
}

bool an_obg_is_live_ref_bench (const an_vm *vm, uint32_t ref)
{
  if (vm->heap == NULL || ref == 0u || ref >= vm->long_end
      || !valid_ref (vm, ref))
    return false;
  return HDR_GEN (vm->heap[ref]) != AN_GEN_FREE;
}

static void rem_compact_if_done (an_vm *vm)
{
  if (vm->scan_obj == 0u && vm->rem_scan_end > 0u
      && vm->rem_scan_cur >= vm->rem_scan_end)
  {
    uint32_t end = vm->rem_scan_end;
    uint32_t cnt
      = (vm->rem_count <= AN_GC_REM_CAP) ? vm->rem_count : AN_GC_REM_CAP;
    uint32_t dst = 0u;
    uint32_t i;
    /*@ loop variant cnt - i; */
    for (i = end; i < cnt; i++)
      vm->rem_set[dst++] = vm->rem_set[i];
    vm->rem_count = dst;
    vm->rem_scan_cur = 0u;
    vm->rem_scan_end = 0u;
  }
}

static uint32_t resume_scan_obj (an_vm *vm, uint32_t word_budget)
{
  uint32_t used;
  bool done = false;
  if (vm->scan_obj == 0u)
    return 0u;
  used
    = scan_children_step (vm, vm->scan_obj, &vm->scan_cur, word_budget, &done);
  if (done)
  {
    uint32_t finished = vm->scan_obj;
    bool was_rem = vm->scan_is_rem;
    vm->scan_obj = 0u;
    vm->scan_cur = 0u;
    vm->scan_is_rem = false;
    if (was_rem)
    {
      if (finished < vm->long_end)
        vm->heap[finished] &= ~HDR_REM;
      if (vm->rem_scan_cur < vm->rem_scan_end)
        vm->rem_scan_cur++;
      rem_compact_if_done (vm);
    }
  }
  return used;
}

static uint32_t shade_rem_set_step (an_vm *vm, uint32_t word_budget)
{
  uint32_t used = 0u;
  if (vm->scan_obj != 0u)
  {
    if (!vm->scan_is_rem)
      return 0u;
    used += resume_scan_obj (vm, word_budget);
    if (vm->scan_obj != 0u || used >= word_budget)
      return used;
  }
  /*@ loop variant word_budget - used; */
  while (used < word_budget && vm->scan_obj == 0u
         && vm->rem_scan_cur < vm->rem_scan_end)
  {
    uint32_t idx = vm->rem_scan_cur;
    uint32_t p;
    if (idx >= AN_GC_REM_CAP)
    {
      vm->rem_scan_cur = vm->rem_scan_end;
      break;
    }
    p = vm->rem_set[idx];
    if (p != 0u && p < vm->long_end && valid_ref (vm, p))
    {
      uint32_t h = vm->heap[p];
      if (HDR_GEN (h) == AN_GEN2 || HDR_GEN (h) == AN_GEN_PERM)
      {
        uint32_t cur = 0u;
        bool done = false;
        used += scan_children_step (vm, p, &cur, word_budget - used, &done);
        if (!done)
        {
          /* Keep HDR_REM set and rem_scan_cur pinned until last slot finishes.
           */
          vm->scan_obj = p;
          vm->scan_cur = cur;
          vm->scan_is_rem = true;
          return used;
        }
      }
      else
      {
        used += 1u;
      }
      vm->heap[p] &= ~HDR_REM;
    }
    else
    {
      used += 1u;
    }
    vm->rem_scan_cur++;
  }
  rem_compact_if_done (vm);
  return used;
}

static void shade_rem_set (an_vm *vm)
{
  uint32_t guard = AN_GC_REM_CAP + 2u;
  if (vm->rem_scan_end == 0u)
  {
    vm->rem_scan_cur = 0u;
    vm->rem_scan_end
      = (vm->rem_count <= AN_GC_REM_CAP) ? vm->rem_count : AN_GC_REM_CAP;
  }
  /*@ loop variant guard; */
  while ((vm->scan_obj != 0u || vm->rem_scan_cur < vm->rem_scan_end)
         && guard > 0u)
  {
    guard--;
    (void)shade_rem_set_step (vm, AN_MAX_OBJ_WORDS + 1u);
  }
}

static void shade_fixed_roots (an_vm *vm)
{
  uint32_t *heap = vm->heap;
  uint32_t *mstk = vm->mark_stack;
  uint32_t lim = vm->long_end;
  uint32_t msp = vm->mark_sp;
  bool ovf = vm->mark_overflow;
  bool major = vm->gc_major;
  uint32_t i;

  if (vm->nroots > 0u)
  {
    uint32_t nr = (vm->nroots < AN_TMP_ROOTS) ? vm->nroots : AN_TMP_ROOTS;
    if (major)
    {
      for (i = 0u; i < nr; i++)
        shade_words_major (heap, lim, mstk, &msp, &ovf, vm->roots[i].t,
                           vm->roots[i].v);
    }
    else
    {
      for (i = 0u; i < nr; i++)
        shade_words_minor (heap, lim, mstk, &msp, &ovf, vm->roots[i].t,
                           vm->roots[i].v);
    }
  }
  if (vm->clo != 0u)
  {
    if (major)
      shade_words_major (heap, lim, mstk, &msp, &ovf, AN_T_CLOSURE, vm->clo);
    else
      shade_words_minor (heap, lim, mstk, &msp, &ovf, AN_T_CLOSURE, vm->clo);
  }
#if AN_FEAT_PORTS
  if (major)
  {
    shade_words_major (heap, lim, mstk, &msp, &ovf, vm->cur_in.t, vm->cur_in.v);
    shade_words_major (heap, lim, mstk, &msp, &ovf, vm->cur_out.t,
                       vm->cur_out.v);
    shade_words_major (heap, lim, mstk, &msp, &ovf, vm->cur_err.t,
                       vm->cur_err.v);
  }
  else
  {
    shade_words_minor (heap, lim, mstk, &msp, &ovf, vm->cur_in.t, vm->cur_in.v);
    shade_words_minor (heap, lim, mstk, &msp, &ovf, vm->cur_out.t,
                       vm->cur_out.v);
    shade_words_minor (heap, lim, mstk, &msp, &ovf, vm->cur_err.t,
                       vm->cur_err.v);
  }
#endif
  if (major)
    shade_words_major (heap, lim, mstk, &msp, &ovf, vm->dyn_syms.t,
                       vm->dyn_syms.v);
  else
    shade_words_minor (heap, lim, mstk, &msp, &ovf, vm->dyn_syms.t,
                       vm->dyn_syms.v);
#if !defined(AN_KERNEL)
  if (vm->main_done)
  {
    if (major)
      shade_words_major (heap, lim, mstk, &msp, &ovf, vm->main_result.t,
                         vm->main_result.v);
    else
      shade_words_minor (heap, lim, mstk, &msp, &ovf, vm->main_result.t,
                         vm->main_result.v);
  }
  {
    uint32_t cur = (uint32_t)vm->cur_actor;
    uint32_t a;
    if (major)
    {
      for (a = 0u; a < AN_MAX_ACTORS; a++)
      {
        const an_actor *ac = &vm->actors[a];
        if (ac->state != AN_ACTOR_DEAD && a != cur && ac->clo != 0u)
          shade_words_major (heap, lim, mstk, &msp, &ovf, AN_T_CLOSURE,
                             ac->clo);
      }
    }
    else
    {
      for (a = 0u; a < AN_MAX_ACTORS; a++)
      {
        const an_actor *ac = &vm->actors[a];
        if (ac->state != AN_ACTOR_DEAD && a != cur && ac->clo != 0u)
          shade_words_minor (heap, lim, mstk, &msp, &ovf, AN_T_CLOSURE,
                             ac->clo);
      }
    }
  }
#endif
  if (!vm->mark_overflow && ovf)
    vm->gc_mark_ovf_count++;
  vm->mark_sp = msp;
  vm->mark_overflow = ovf;

  if (!vm->gc_hard_rt && vm->promote_root != 0u && vm->gc_phase == AN_GC_MARK)
  {
    uint32_t pq[AN_SCRATCH_PROMOTE_CAP];
    an_memset (pq, 0, sizeof (pq));
    shade_scratch_long_refs (vm, vm->promote_root, pq);
  }
}

static AN_OBG_HOT void gc_root_scan_step (an_vm *vm, uint32_t slot_budget)
{
  uint32_t used = 0u;
  if (slot_budget == 0u)
    return;

  while (used < slot_budget && vm->root_phase < AN_RS_DONE)
  {
    switch (vm->root_phase)
    {
    case AN_RS_GLOBALS:
    {
      uint32_t lim
        = (vm->globals != NULL && vm->prog != NULL) ? vm->prog->nglobals : 0u;
      if (vm->root_slot < lim)
      {
        uint32_t take = lim - vm->root_slot;
        if (take > slot_budget - used)
          take = slot_budget - used;
        shade_objs (vm, &vm->globals[vm->root_slot], take);
        vm->root_slot += take;
        used += take;
      }
      if (vm->root_slot >= lim)
      {
        vm->root_slot = 0u;
        vm->root_actor = 0u;
#if !defined(AN_KERNEL)
        vm->root_phase = (vm->actor_count > 0u) ? AN_RS_ACTORS : AN_RS_STACK;
#else
        vm->root_phase = AN_RS_STACK;
#endif
      }
      break;
    }
    case AN_RS_STACK:
    {
      uint32_t lim = (vm->stack != NULL)
                       ? ((vm->sp < vm->stack_cap) ? vm->sp : vm->stack_cap)
                       : 0u;
      if (vm->root_slot < lim)
      {
        uint32_t take = lim - vm->root_slot;
        if (take > slot_budget - used)
          take = slot_budget - used;
        shade_objs (vm, &vm->stack[vm->root_slot], take);
        vm->root_slot += take;
        used += take;
      }
      if (vm->root_slot >= lim)
      {
        vm->root_slot = (vm->gc_major && vm->perm_count > 0u) ? 1u : 0u;
        vm->root_phase
          = (vm->gc_major && vm->perm_count > 0u) ? AN_RS_PERM : AN_RS_DONE;
      }
      break;
    }
#if !defined(AN_KERNEL)
    case AN_RS_ACTORS:
    {
      if (vm->root_actor >= AN_MAX_ACTORS)
      {
        vm->root_actor = 0u;
        vm->root_slot = 0u;
        vm->root_phase = AN_RS_MBOX;
        break;
      }
      {
        uint32_t a = vm->root_actor;
        const an_actor *ac = &vm->actors[a];
        const an_obj *stk;
        uint32_t lim;
        if (ac->state == AN_ACTOR_DEAD)
        {
          vm->root_actor++;
          vm->root_slot = 0u;
          break;
        }
        if (a == (uint32_t)vm->cur_actor)
        {
          stk = vm->stack;
          lim = (stk != NULL)
                  ? ((vm->sp < vm->stack_cap) ? vm->sp : vm->stack_cap)
                  : 0u;
        }
        else
        {
          stk = ac->stack;
          lim = (stk != NULL)
                  ? ((ac->sp < ac->stack_cap) ? ac->sp : ac->stack_cap)
                  : 0u;
        }
        if (vm->root_slot < lim)
        {
          uint32_t take = lim - vm->root_slot;
          if (take > slot_budget - used)
            take = slot_budget - used;
          shade_objs (vm, &stk[vm->root_slot], take);
          vm->root_slot += take;
          used += take;
        }
        if (vm->root_slot >= lim)
        {
          vm->root_actor++;
          vm->root_slot = 0u;
          if (vm->root_actor >= AN_MAX_ACTORS)
          {
            vm->root_actor = 0u;
            vm->root_phase = AN_RS_MBOX;
          }
        }
      }
      break;
    }
    case AN_RS_MBOX:
    {
      if (vm->root_actor >= AN_MAX_ACTORS)
      {
        vm->root_slot = (vm->gc_major && vm->perm_count > 0u) ? 1u : 0u;
        vm->root_phase
          = (vm->gc_major && vm->perm_count > 0u) ? AN_RS_PERM : AN_RS_DONE;
        break;
      }
      {
        const an_actor *ac = &vm->actors[vm->root_actor];
        if (ac->state == AN_ACTOR_DEAD || ac->mbox_count == 0u)
        {
          vm->root_actor++;
          break;
        }
        {
          uint32_t mc = (ac->mbox_count < AN_MAILBOX_CAP) ? ac->mbox_count
                                                          : AN_MAILBOX_CAP;
          if (used > 0u && used + mc > slot_budget)
            return;
          {
            uint32_t head = (uint32_t)ac->mbox_head % AN_MAILBOX_CAP;
            uint32_t first = AN_MAILBOX_CAP - head;
            if (first >= mc)
            {
              shade_objs (vm, &ac->mbox[head], mc);
            }
            else
            {
              shade_objs (vm, &ac->mbox[head], first);
              shade_objs (vm, &ac->mbox[0], mc - first);
            }
          }
          used += mc;
          vm->root_actor++;
          if (vm->root_actor >= AN_MAX_ACTORS)
          {
            vm->root_slot = (vm->gc_major && vm->perm_count > 0u) ? 1u : 0u;
            vm->root_phase
              = (vm->gc_major && vm->perm_count > 0u) ? AN_RS_PERM : AN_RS_DONE;
          }
        }
      }
      break;
    }
#endif
    case AN_RS_PERM:
    {
      uint32_t lim
        = (vm->bump_cur <= vm->long_end) ? vm->bump_cur : vm->long_end;
      uint32_t r = (vm->root_slot >= 1u) ? vm->root_slot : 1u;
      if (!vm->gc_major || vm->perm_count == 0u || r >= lim)
      {
        vm->root_phase = AN_RS_DONE;
        vm->root_slot = 0u;
        break;
      }
      while (r < lim && used < slot_budget)
      {
        uint32_t h = vm->heap[r];
        uint32_t sz = HDR_SIZE (h);
        uint32_t next = (sz < lim - r) ? (r + sz + 1u) : lim;
        if (HDR_GEN (h) == AN_GEN_PERM)
        {
          uint32_t cur = 0u;
          bool done = false;
          used += scan_children_step (vm, r, &cur, slot_budget - used, &done);
          if (!done)
          {
            vm->scan_obj = r;
            vm->scan_cur = cur;
            vm->scan_is_rem = false;
            vm->root_slot = next;
            return;
          }
        }
        else
        {
          used += 1u;
        }
        r = next;
      }
      vm->root_slot = r;
      if (r >= lim)
      {
        vm->root_phase = AN_RS_DONE;
        vm->root_slot = 0u;
      }
      break;
    }
    default:
      vm->root_phase = AN_RS_DONE;
      vm->root_slot = 0u;
      break;
    }
  }
}

static void gc_start (an_vm *vm, bool major)
{
  if (vm->gc_hard_rt || vm->rem_overflow
      || vm->minor_since_major >= AN_GC_MAJOR_EVERY)
    major = true;
  vm->gc_major = major;
  vm->gc_phase = AN_GC_MARK;
  vm->root_phase = AN_RS_GLOBALS;
  vm->root_actor = 0u;
  vm->root_slot = 0u;
  vm->mark_sp = 0u;
  vm->mark_overflow = false;
  vm->rescan_cur = 0u;
  vm->rem_scan_cur = 0u;
  vm->rem_scan_end = 0u;
  vm->scan_obj = 0u;
  vm->scan_cur = 0u;
  vm->scan_is_rem = false;
  vm->sweep_cur = 1u;
  vm->alloc_since_gc = 0u;

  if (!major)
  {
    vm->rem_scan_end
      = (vm->rem_count <= AN_GC_REM_CAP) ? vm->rem_count : AN_GC_REM_CAP;
  }
  else
  {
    /* Major GC scans everything from roots, so clear remembered set. */
    uint32_t n
      = (vm->rem_count <= AN_GC_REM_CAP) ? vm->rem_count : AN_GC_REM_CAP;
    uint32_t i;
    /*@ loop variant n - i; */
    for (i = 0u; i < n; i++)
    {
      uint32_t p = vm->rem_set[i];
      if (p != 0u && p < vm->long_end)
        vm->heap[p] &= ~HDR_REM;
    }
    vm->rem_count = 0u;
    vm->rem_scan_cur = 0u;
    vm->rem_scan_end = 0u;
    vm->rem_overflow = false;
  }
}

static void rescan_gray (an_vm *vm)
{
  uint32_t r = 1u;
  uint32_t lim = (vm->bump_cur <= vm->long_end) ? vm->bump_cur : vm->long_end;
  /*@ loop variant lim - r; */
  while (r < lim)
  {
    uint32_t h = vm->heap[r];
    uint32_t sz = HDR_SIZE (h);
    if (HDR_GEN (h) != AN_GEN_FREE && HDR_COLOR (h) == AN_COL_GRAY)
    {
      vm->heap[r] = SET_COLOR (h, AN_COL_BLACK);
      scan_children (vm, r);
    }
    if (sz >= lim - r)
      break;
    r += sz + 1u;
  }
}

static void rescan_gray_step (an_vm *vm, uint32_t word_budget)
{
  uint32_t r = (vm->rescan_cur >= 1u) ? vm->rescan_cur : 1u;
  uint32_t lim = (vm->bump_cur <= vm->long_end) ? vm->bump_cur : vm->long_end;
  uint32_t max_blocks = word_budget;
  uint32_t seen = 0u;
  uint32_t used = 0u;
  if (max_blocks > 32u)
    max_blocks = 32u;
  if (vm->scan_obj != 0u)
    return;
  /*@ loop variant lim - r; */
  while (r < lim && used < word_budget && seen < max_blocks
         && vm->mark_sp < (AN_MARK_STACK >> 1))
  {
    uint32_t h = vm->heap[r];
    uint32_t sz = HDR_SIZE (h);
    uint32_t next_r = (sz < lim - r) ? (r + sz + 1u) : lim;
    seen++;
    if (HDR_GEN (h) != AN_GEN_FREE && HDR_COLOR (h) == AN_COL_GRAY)
    {
      uint32_t cur = 0u;
      bool done = false;
      vm->heap[r] = SET_COLOR (h, AN_COL_BLACK);
      used += scan_children_step (vm, r, &cur, word_budget - used, &done);
      if (!done)
      {
        vm->scan_obj = r;
        vm->scan_cur = cur;
        vm->scan_is_rem = false;
        vm->rescan_cur = (next_r < lim) ? next_r : 0u;
        return;
      }
    }
    r = next_r;
  }
  vm->rescan_cur = (r < lim) ? r : 0u;
}

static void drain_mark_all (an_vm *vm)
{
  uint32_t passes = 0u;
  if (vm->rescan_cur != 0u)
  {
    /* An incremental rescan_gray_step was still in progress; force a full
     * rescan_gray pass so no GRAY objects beyond rescan_cur are missed. */
    vm->mark_overflow = true;
    vm->rescan_cur = 0u;
  }
  if (vm->scan_obj != 0u)
    (void)resume_scan_obj (vm, AN_MAX_OBJ_WORDS + 1u);
  /*@ loop variant vm->long_end - passes; */
  while (passes < vm->long_end)
  {
    uint32_t guard = vm->long_end;
    /*@ loop variant guard; */
    while (vm->mark_sp > 0u && guard > 0u)
    {
      uint32_t top = vm->mark_sp - 1u;
      uint32_t r;
      guard--;
      if (top >= AN_MARK_STACK)
      {
        vm->mark_sp = 0u;
        break;
      }
      vm->mark_sp = top;
      r = vm->mark_stack[top];
      if (r != 0u && r < vm->long_end)
      {
        uint32_t h = vm->heap[r];
        if (HDR_GEN (h) != AN_GEN_FREE && HDR_COLOR (h) == AN_COL_GRAY)
        {
          vm->heap[r] = SET_COLOR (h, AN_COL_BLACK);
          scan_children (vm, r);
        }
      }
    }
    if (!vm->mark_overflow)
      break;
    vm->mark_overflow = false;
    passes++;
    rescan_gray (vm);
  }
}

#if !defined(NDEBUG) && !defined(AN_KERNEL) && !defined(__ZEPHYR__)
#include <stdio.h>
#include <stdlib.h>
static void check_root_not_white (const an_vm *vm, an_obj o, const char *where,
                                  uint32_t idx)
{
  uint32_t h, gen, col;
  if (!is_ref_obj (o) || o.v >= vm->long_end || !valid_ref (vm, o.v))
    return;
  h = vm->heap[o.v];
  gen = HDR_GEN (h);
  col = HDR_COLOR (h);
  if (gen == AN_GEN_FREE)
    return;
  if (col == AN_COL_WHITE && (vm->gc_major || gen == AN_GEN1))
  {
    fprintf (stderr,
             "OBG INVARIANT VIOLATION at begin_sweep: %s[%u] -> ref=%u "
             "(gen=%u col=%u major=%u)\n",
             where, (unsigned int)idx, (unsigned int)o.v, (unsigned int)gen,
             (unsigned int)col, (unsigned int)vm->gc_major);
    abort ();
  }
}
static void check_ref_not_white (const an_vm *vm, uint32_t ref,
                                 const char *where, uint32_t idx)
{
  if (ref == 0u || ref >= vm->long_end || !valid_ref (vm, ref))
    return;
  check_root_not_white (vm, an_mk (AN_T_PAIR, 0u, ref), where, idx);
}
static void assert_no_white_roots (const an_vm *vm)
{
  uint32_t i;
  if (vm->globals != NULL && vm->prog != NULL)
    for (i = 0u; i < vm->prog->nglobals; i++)
      check_root_not_white (vm, vm->globals[i], "globals", i);
  for (i = 0u; i < vm->nroots && i < AN_TMP_ROOTS; i++)
    check_root_not_white (vm, vm->roots[i], "roots", i);
  check_ref_not_white (vm, vm->clo, "clo", 0u);
#if AN_FEAT_PORTS
  check_root_not_white (vm, vm->cur_in, "cur_in", 0u);
  check_root_not_white (vm, vm->cur_out, "cur_out", 0u);
  check_root_not_white (vm, vm->cur_err, "cur_err", 0u);
#endif
  check_root_not_white (vm, vm->dyn_syms, "dyn_syms", 0u);
  if (vm->main_done)
    check_root_not_white (vm, vm->main_result, "main_result", 0u);
  if (vm->actor_count == 0u)
  {
    if (vm->stack != NULL)
    {
      uint32_t lim = (vm->sp < vm->stack_cap) ? vm->sp : vm->stack_cap;
      for (i = 0u; i < lim; i++)
        check_root_not_white (vm, vm->stack[i], "stack", i);
    }
  }
  else
  {
    uint32_t a, m;
    for (a = 0u; a < AN_MAX_ACTORS; a++)
    {
      const an_actor *ac = &vm->actors[a];
      const an_obj *stk;
      uint32_t lim;
      if (ac->state == AN_ACTOR_DEAD)
        continue;
      if (a == (uint32_t)vm->cur_actor)
      {
        stk = vm->stack;
        lim = (stk != NULL)
                ? ((vm->sp < vm->stack_cap) ? vm->sp : vm->stack_cap)
                : 0u;
      }
      else
      {
        stk = ac->stack;
        lim = (stk != NULL)
                ? ((ac->sp < ac->stack_cap) ? ac->sp : ac->stack_cap)
                : 0u;
        check_ref_not_white (vm, ac->clo, "actor.clo", a);
      }
      for (i = 0u; i < lim; i++)
        check_root_not_white (vm, stk[i], "actor.stack", (a << 16) | i);
      for (m = 0u; m < ac->mbox_count && m < AN_MAILBOX_CAP; m++)
      {
        uint32_t idx = ((uint32_t)ac->mbox_head + m) % AN_MAILBOX_CAP;
        check_root_not_white (vm, ac->mbox[idx], "actor.mbox", (a << 16) | m);
      }
    }
  }
}
#else
#define assert_no_white_roots(vm) ((void)(vm))
#endif

static void begin_sweep (an_vm *vm)
{
  uint32_t lim = (vm->bump_cur <= vm->long_end) ? vm->bump_cur : vm->long_end;
  assert_no_white_roots (vm);
  vm->root_phase = AN_RS_IDLE;
  vm->gc_phase = AN_GC_SWEEP;
  if (vm->gc_major)
  {
    vm->sweep_cur = 1u;
    vm->sweep_end = lim;
    vm->gen1_min = vm->long_end;
    vm->gen1_max = 1u;
  }
  else
  {
    uint32_t lo = (vm->gen1_min < lim) ? vm->gen1_min : lim;
    uint32_t hi = (vm->gen1_max <= lim) ? vm->gen1_max : lim;
    if (lo < 1u)
      lo = 1u;
    if (hi < lo)
      hi = lo;
    vm->sweep_cur = lo;
    vm->sweep_end = hi;
    vm->gen1_min = vm->long_end;
    vm->gen1_max = 1u;
  }
}

static AN_OBG_HOT void gc_mark_step (an_vm *vm, uint32_t budget)
{
  uint32_t word_budget = budget << 2;
  uint32_t used = 0u;
  if (word_budget < 4u)
    word_budget = 4u;

  if (vm->scan_obj != 0u)
  {
    used += resume_scan_obj (vm, word_budget);
    if (vm->scan_obj != 0u || used >= word_budget)
      return;
  }

  /* Incremental root scan (Step C): drain heap mark stack when >= half full
   * so root scanning never overflows the 128-entry mark stack. */
  if (vm->root_phase < AN_RS_DONE)
  {
    if (vm->mark_sp < (AN_MARK_STACK >> 1))
    {
      gc_root_scan_step (vm, word_budget - used);
      if (vm->gc_hard_rt || vm->root_phase < AN_RS_DONE)
        return;
    }
    /* else: fall through to drain mark stack for word_budget words. */
  }

  if (!vm->gc_major && vm->rem_scan_cur < vm->rem_scan_end)
  {
    used += shade_rem_set_step (vm, word_budget - used);
    if (vm->scan_obj != 0u || used >= word_budget)
      return;
  }

  {
    uint32_t *heap = vm->heap;
    uint32_t *mstk = vm->mark_stack;
    uint32_t lim = vm->long_end;
    uint32_t msp = vm->mark_sp;
    bool ovf = vm->mark_overflow;
    bool major = vm->gc_major;

    /*@ loop variant word_budget - used; */
    while (used < word_budget && msp > 0u)
    {
      uint32_t top = msp - 1u;
      uint32_t r;
      if (top >= AN_MARK_STACK)
      {
        msp = 0u;
        break;
      }
      msp = top;
      r = mstk[top];
      if (r != 0u && r < lim)
      {
        uint32_t h = heap[r];
        if (HDR_GEN (h) != AN_GEN_FREE && HDR_COLOR (h) == AN_COL_GRAY)
        {
          heap[r] = h ^ HDR_GRAY_TO_BLACK;
          if (HDR_KIND (h) == AN_HK_PAIR && HDR_SIZE (h) == 4u && r + 4u < lim
              && word_budget - used >= 4u)
          {
            /* Inline fast path for 4-word pairs (no scan_children_step call).
             */
            if (major)
            {
              shade_words_major (heap, lim, mstk, &msp, &ovf, heap[r + 1u],
                                 heap[r + 2u]);
              shade_words_major (heap, lim, mstk, &msp, &ovf, heap[r + 3u],
                                 heap[r + 4u]);
            }
            else
            {
              shade_words_minor (heap, lim, mstk, &msp, &ovf, heap[r + 1u],
                                 heap[r + 2u]);
              shade_words_minor (heap, lim, mstk, &msp, &ovf, heap[r + 3u],
                                 heap[r + 4u]);
            }
            used += 4u;
          }
          else
          {
            uint32_t cur = 0u;
            bool done = false;
            vm->mark_sp = msp;
            vm->mark_overflow = ovf;
            used += scan_children_step (vm, r, &cur, word_budget - used, &done);
            msp = vm->mark_sp;
            ovf = vm->mark_overflow;
            if (!done)
            {
              vm->scan_obj = r;
              vm->scan_cur = cur;
              vm->scan_is_rem = false;
              return;
            }
          }
        }
        else
        {
          used += 1u;
        }
      }
      else
      {
        used += 1u;
      }
    }
    if (!vm->mark_overflow && ovf)
      vm->gc_mark_ovf_count++;
    vm->mark_sp = msp;
    vm->mark_overflow = ovf;
  }

  /* In hard RT mode, keep ROOT_FINAL + begin_sweep on its own dedicated tick.
   */
  if (vm->gc_hard_rt && used > 0u)
    return;

  if (vm->root_phase == AN_RS_DONE && vm->scan_obj == 0u && vm->mark_sp == 0u)
  {
    if (!vm->gc_major && vm->rem_scan_cur < vm->rem_scan_end)
    {
      if (used < word_budget)
        (void)shade_rem_set_step (vm, word_budget - used);
      return;
    }
    if (vm->rescan_cur != 0u || vm->mark_overflow)
    {
      if (vm->rescan_cur == 0u)
      {
        vm->mark_overflow = false;
        vm->rescan_cur = 1u;
      }
      if (used < word_budget)
        rescan_gray_step (vm, word_budget - used);
      if (vm->scan_obj != 0u || vm->mark_sp > 0u || vm->rescan_cur != 0u
          || vm->mark_overflow)
        return;
    }
    /* Atomic final close over fixed register/temp roots (<= 17 slots). */
    shade_fixed_roots (vm);
    if (vm->scan_obj != 0u || vm->mark_sp > 0u || vm->mark_overflow)
      return;
    begin_sweep (vm);
  }
}

static void gc_sweep_step (an_vm *vm, uint32_t budget)
{
  uint32_t *heap = vm->heap;
  uint32_t *cfree = vm->cache_free;
  uint32_t hwords = vm->heap_words;
  uint32_t r = vm->sweep_cur;
  uint32_t lim = (vm->sweep_end <= vm->long_end) ? vm->sweep_end : vm->long_end;
  uint32_t live_objs = vm->live_objs;
  uint32_t live_words = vm->live_words;
  bool major = vm->gc_major;
  uint32_t done = 0u;

  /*@ loop variant lim - r; */
  while (r < lim && done < budget)
  {
    uint32_t h = heap[r];
    uint32_t sz = HDR_SIZE (h);
    uint32_t cls = HDR_CLS (h);
    uint32_t gen = HDR_GEN (h);
    uint32_t col = HDR_COLOR (h);
    uint32_t next = (sz < lim - r) ? (r + sz + 1u) : lim;

    done++;
    if (gen == AN_GEN_FREE)
    {
      /* Already on cache_free[cls]; skip. */
    }
    else if (gen == AN_GEN_PERM)
    {
      if (col != AN_COL_WHITE)
        heap[r] = SET_COLOR (h, AN_COL_WHITE);
    }
    else if (!major && gen == AN_GEN2)
    {
      if (col != AN_COL_WHITE)
        heap[r] = SET_COLOR (h, AN_COL_WHITE);
    }
    else if (col == AN_COL_BLACK)
    {
      /* Survived: promote GEN1 -> GEN2 and reset color to WHITE. */
      uint32_t nh = SET_GEN (h, AN_GEN2);
      heap[r] = SET_COLOR (nh, AN_COL_WHITE);
    }
    else
    {
      /* Dead: return directly to OBG class cache in O(1). */
      if (cls < AN_OBG_CLASSES)
      {
        heap[r]
          = MK_HDR (sz, cls, AN_HK_FREE, AN_GEN_FREE, AN_COL_WHITE, 0u, 0u);
        if (r + 1u < hwords)
          heap[r + 1u] = cfree[cls];
        cfree[cls] = r;
      }
      if (live_objs > 0u)
        live_objs--;
      if (live_words >= sz + 1u)
        live_words -= sz + 1u;
      else
        live_words = 0u;
    }
    r = next;
  }

  vm->live_objs = live_objs;
  vm->live_words = live_words;
  vm->sweep_cur = r;
  if (r >= lim)
  {
    vm->gc_phase = AN_GC_IDLE;
    vm->gc_count++;
    if (major)
    {
      vm->gc_major_count++;
      vm->minor_since_major = 0u;
    }
    else
    {
      vm->gc_minor_count++;
      vm->minor_since_major++;
    }
  }
}

void an_gc_step (an_vm *vm, uint32_t work_budget)
{
  if (vm->heap == NULL || work_budget == 0u)
    return;
  if (vm->gc_phase == AN_GC_MARK)
    gc_mark_step (vm, work_budget);
  else if (vm->gc_phase == AN_GC_SWEEP)
    gc_sweep_step (vm, work_budget);
}

static void gc_finish (an_vm *vm)
{
  uint32_t guard = vm->long_end + 8u;
  /*@ loop variant guard; */
  while (vm->gc_phase != AN_GC_IDLE && guard > 0u)
  {
    guard--;
    if (vm->gc_phase == AN_GC_MARK)
    {
      if (vm->scan_obj != 0u)
        (void)resume_scan_obj (vm, AN_MAX_OBJ_WORDS + 1u);
      shade_roots (vm);
      vm->root_phase = AN_RS_DONE;
      if (!vm->gc_major && vm->rem_count > 0u)
        shade_rem_set (vm);
      drain_mark_all (vm);
      begin_sweep (vm);
    }
    else if (vm->gc_phase == AN_GC_SWEEP)
    {
      gc_sweep_step (vm, vm->long_end);
    }
    else
    {
      vm->gc_phase = AN_GC_IDLE;
    }
  }
}

void an_gc_minor (an_vm *vm)
{
  if (vm->heap == NULL)
    return;
  if (vm->gc_phase != AN_GC_IDLE)
    gc_finish (vm);
  gc_start (vm, false);
  gc_finish (vm);
}

void an_gc_major (an_vm *vm)
{
  if (vm->heap == NULL)
    return;
  if (vm->gc_phase != AN_GC_IDLE)
    gc_finish (vm);
  gc_start (vm, true);
  gc_finish (vm);
}

void an_gc (an_vm *vm)
{
  an_gc_major (vm);
}

void an_gc_set_hard_rt (an_vm *vm, bool enable, uint32_t trigger_pct)
{
  if (vm == NULL || vm->heap == NULL)
    return;
  if (enable)
  {
    uint32_t pct = (trigger_pct > 0u && trigger_pct <= 90u)
                     ? trigger_pct
                     : AN_GC_RT_TRIGGER_PCT;
    uint32_t trig;
    if (vm->scratch_active)
      return;
    if (vm->gc_phase != AN_GC_IDLE && !vm->gc_major)
      gc_finish (vm);
    vm->gc_hard_rt = true;
    if (pct > 40u)
    {
      /* f_max = 50% contract: 16 words mark, 8 blocks sweep per alloc. */
      vm->rt_mark_words = 16u;
      vm->rt_sweep_blocks = AN_GC_RT_SWEEP_BLOCKS;
    }
    else
    {
      /* f_max = 33% contract: 8 words mark, 8 blocks sweep per alloc. */
      vm->rt_mark_words = AN_GC_RT_MARK_WORDS;
      vm->rt_sweep_blocks = AN_GC_RT_SWEEP_BLOCKS;
    }
    trig = (vm->long_end / 100u) * pct + ((vm->long_end % 100u) * pct) / 100u;
    if (trig < 1u)
      trig = 1u;
    vm->gc_trigger_live = trig;
  }
  else
  {
    vm->gc_hard_rt = false;
    vm->gc_trigger_live = (vm->long_end - 1u) - (vm->long_end >> 2);
    /* Force the next cycle to be Major to re-establish generational state. */
    vm->rem_overflow = true;
  }
}

uint32_t an_gc_fallback_finish_count (const an_vm *vm)
{
  return (vm != NULL) ? vm->gc_finish_count : 0u;
}

uint32_t an_gc_fallback_rebalance_count (const an_vm *vm)
{
  return (vm != NULL) ? vm->gc_rebalance_count : 0u;
}

/* Emergency cross-class free-run coalescing (only invoked when bump_cur hits
 * long_end AND Major GC still cannot satisfy a different size class).
 * Non-moving: merges contiguous FREE slots into bump_cur if they reach the
 * frontier, carves up to 1/4 of the heap for the starving class, and preserves
 * remaining FREE blocks in their original class caches to avoid class
 * ping-pong. */
static void rebalance_free_runs (an_vm *vm, uint32_t need_words)
{
  uint32_t i, r = 1u;
  uint32_t lim = (vm->bump_cur <= vm->long_end) ? vm->bump_cur : vm->long_end;
  uint32_t last_live_end = 1u;
  uint32_t need_cls = (need_words > 0u) ? class_for_words (need_words) : 8u;
  uint32_t need_sw = (need_cls < 7u) ? CLS_WORDS (need_cls) : need_words;
  uint32_t need_budget
    = (need_words == 0u)
        ? 0u
        : ((need_cls < 7u)
             ? ((vm->long_end >> 2) > (need_sw + 1u) ? (vm->long_end >> 2)
                                                     : (need_sw + 1u))
             : (need_sw + 1u));

  vm->gc_rebalance_count++;

  /* Rebuild all cache_free lists cleanly while selectively coalescing FREE
   * runs for need_cls and preserving untouched FREE slots in other classes. */
  /*@ loop variant AN_OBG_CLASSES - i; */
  for (i = 0u; i < AN_OBG_CLASSES; i++)
    vm->cache_free[i] = 0u;

  /*@ loop variant lim - r; */
  while (r < lim)
  {
    uint32_t h = vm->heap[r];
    uint32_t sz = HDR_SIZE (h);
    uint32_t next = (sz < lim - r) ? (r + sz + 1u) : lim;

    if (HDR_GEN (h) != AN_GEN_FREE)
    {
      last_live_end = next;
      r = next;
      continue;
    }

    /* Absorb consecutive FREE blocks into [r .. run_end). */
    {
      uint32_t run_end = next;
      /*@ loop variant lim - run_end; */
      while (run_end < lim)
      {
        uint32_t nh = vm->heap[run_end];
        uint32_t nsz = HDR_SIZE (nh);
        if (HDR_GEN (nh) != AN_GEN_FREE)
          break;
        run_end = (nsz < lim - run_end) ? (run_end + nsz + 1u) : lim;
      }
      if (run_end >= lim)
      {
        /* Free run reaches the bump frontier: reclaim into bump reservoir. */
        vm->bump_cur = r;
        break;
      }
      if (need_budget == 0u)
      {
        /* Budget satisfied: relink each existing FREE block in [r .. run_end)
         * to its own size class without destroying other caches. */
        uint32_t pos = r;
        /*@ loop variant run_end - pos; */
        while (pos < run_end && pos < vm->heap_words)
        {
          uint32_t ph = vm->heap[pos];
          uint32_t psz = HDR_SIZE (ph);
          uint32_t pcls = HDR_CLS (ph);
          uint32_t pnext = (psz < run_end - pos) ? (pos + psz + 1u) : run_end;
          if (psz > 0u && pcls < AN_OBG_CLASSES)
          {
            if (pos + 1u < vm->heap_words)
              vm->heap[pos + 1u] = vm->cache_free[pcls];
            vm->cache_free[pcls] = pos;
          }
          pos = pnext;
        }
        r = run_end;
        continue;
      }
      /* Carve run [r .. run_end) starting with need_cls slots up to
       * need_budget words, then bin any remainder by largest fitting class. */
      {
        uint32_t pos = r;
        /*@ loop variant run_end - pos; */
        while (need_budget > 0u && need_sw > 0u && need_sw <= AN_MAX_OBJ_WORDS
               && need_cls < AN_OBG_CLASSES && pos < run_end
               && pos < vm->heap_words && run_end - pos >= need_sw + 1u)
        {
          uint32_t stride = need_sw + 1u;
          vm->heap[pos] = MK_HDR (need_sw, need_cls, AN_HK_FREE, AN_GEN_FREE,
                                  AN_COL_WHITE, 0u, 0u);
          if (pos + 1u < vm->heap_words)
            vm->heap[pos + 1u] = vm->cache_free[need_cls];
          vm->cache_free[need_cls] = pos;
          pos += stride;
          need_budget = (need_budget > stride) ? (need_budget - stride) : 0u;
        }
        /*@ loop variant run_end - pos; */
        while (pos < run_end)
        {
          uint32_t rem = run_end - pos;
          uint32_t sw, cls;
          if (rem == 1u)
          {
            /* 1-word spacer: mark 0-payload FREE (unlinked, skipped by walk).
             */
            vm->heap[pos]
              = MK_HDR (0u, 7u, AN_HK_FREE, AN_GEN_FREE, AN_COL_WHITE, 0u, 0u);
            pos++;
            break;
          }
          sw = rem - 1u;
          if (sw > AN_MAX_OBJ_WORDS)
            sw = AN_MAX_OBJ_WORDS;
          cls = class_for_words (sw);
          if (cls < 7u && CLS_WORDS (cls) > sw)
          {
            /* Pick the largest fixed class that fits <= sw, or cls 7 if < 4. */
            if (cls > 0u)
            {
              cls--;
              sw = CLS_WORDS (cls);
            }
            else
            {
              cls = 7u;
            }
          }
          else if (cls < 7u)
          {
            sw = CLS_WORDS (cls);
          }
          vm->heap[pos]
            = MK_HDR (sw, cls, AN_HK_FREE, AN_GEN_FREE, AN_COL_WHITE, 0u, 0u);
          if (pos + 1u < vm->heap_words)
            vm->heap[pos + 1u] = vm->cache_free[cls];
          vm->cache_free[cls] = pos;
          pos += sw + 1u;
        }
      }
      r = run_end;
    }
  }
  if (last_live_end < vm->bump_cur && r >= lim)
    vm->bump_cur = last_live_end;
}

/* ---------------------------------------------------------------- */
/* Allocation (OBG Fast Path + Large Overflow + Scratch Region)      */
/* ---------------------------------------------------------------- */

static void zero_payload (an_vm *vm, uint32_t ref, uint32_t n)
{
  uint32_t p, end;
  if (ref >= vm->heap_words || vm->heap_words - ref <= 1u)
    return;
  p = ref + 1u;
  end = (n <= vm->heap_words - p) ? (p + n) : vm->heap_words;
  /*@ loop variant end - p; */
  for (; p < end && p < vm->heap_words; p++)
    vm->heap[p] = 0u;
}

static uint32_t init_long_slot (an_vm *vm, uint32_t r, uint32_t sz,
                                uint32_t cls, uint32_t kind)
{
  uint32_t col = AN_COL_WHITE;
  uint32_t end = r + sz + 1u;
  if (vm->gc_phase == AN_GC_IDLE)
  {
    if (r < vm->gen1_min)
      vm->gen1_min = r;
    if (end > vm->gen1_max && end <= vm->long_end)
      vm->gen1_max = end;
  }
  else if (vm->gc_phase == AN_GC_MARK)
  {
    col = AN_COL_BLACK;
    if (r < vm->gen1_min)
      vm->gen1_min = r;
    if (end > vm->gen1_max && end <= vm->long_end)
      vm->gen1_max = end;
  }
  else if (r >= vm->sweep_cur && r < vm->sweep_end)
  {
    col = AN_COL_BLACK;
  }
  else
  {
    if (r < vm->gen1_min)
      vm->gen1_min = r;
    if (end > vm->gen1_max && end <= vm->long_end)
      vm->gen1_max = end;
  }
  vm->heap[r] = MK_HDR (sz, cls, kind, AN_GEN1, col, 0u, 0u);
  if (sz == 4u && r + 4u < vm->heap_words)
  {
    vm->heap[r + 1u] = 0u;
    vm->heap[r + 2u] = 0u;
    vm->heap[r + 3u] = 0u;
    vm->heap[r + 4u] = 0u;
  }
  else
  {
    zero_payload (vm, r, sz);
  }
  vm->live_objs++;
  vm->live_words += sz + 1u;
  if (vm->live_words > vm->peak_live_words)
    vm->peak_live_words = vm->live_words;
  return r;
}

static uint32_t try_alloc_long (an_vm *vm, uint32_t kind, uint32_t req_words)
{
  uint32_t cls = class_for_words (req_words);

  /* O(1) OBG cache fast path for classes 0..6. */
  if (cls < 7u)
  {
    uint32_t r = vm->cache_free[cls];
    bool from_heap = false;
    if (r == 0u)
    {
      refill_cache (vm, cls);
      r = vm->cache_free[cls];
      from_heap = true;
    }
    if (r == 0u || r >= vm->long_end)
      return 0u;
    vm->cache_free[cls] = (r + 1u < vm->heap_words) ? vm->heap[r + 1u] : 0u;
    if (from_heap)
      vm->alloc_heap_carves++;
    else
      vm->alloc_cache_hits++;
    return init_long_slot (vm, r, CLS_WORDS (cls), cls, kind);
  }

  /* Large overflow class (cls 7): search free list, else carve from bump. */
  {
    uint32_t prev = 0u, cur = vm->cache_free[7];
    uint32_t guard = vm->long_end;
    /*@ loop variant guard; */
    while (cur != 0u && guard > 0u)
    {
      uint32_t h, sz, next;
      guard--;
      if (cur >= vm->long_end)
        break;
      h = vm->heap[cur];
      sz = HDR_SIZE (h);
      next = (cur + 1u < vm->heap_words) ? vm->heap[cur + 1u] : 0u;
      if (sz >= req_words)
      {
        uint32_t taken = req_words;
        uint32_t repl = next;
        if (sz >= req_words + 2u && cur + 1u + req_words < vm->long_end - 1u)
        {
          uint32_t rem = cur + 1u + req_words;
          uint32_t rem_sz = sz - req_words - 1u;
          vm->heap[rem] = MK_HDR (rem_sz, 7u, AN_HK_FREE, AN_GEN_FREE,
                                  AN_COL_WHITE, 0u, 0u);
          vm->heap[rem + 1u] = next;
          repl = rem;
        }
        else
        {
          taken = sz;
        }
        if (prev == 0u)
          vm->cache_free[7] = repl;
        else if (prev + 1u < vm->heap_words)
          vm->heap[prev + 1u] = repl;
        vm->alloc_cache_hits++;
        return init_long_slot (vm, cur, taken, 7u, kind);
      }
      prev = cur;
      cur = next;
    }
    if (vm->bump_cur < vm->long_end
        && vm->long_end - vm->bump_cur >= req_words + 1u)
    {
      uint32_t r = vm->bump_cur;
      vm->bump_cur = r + req_words + 1u;
      vm->alloc_heap_carves++;
      return init_long_slot (vm, r, req_words, 7u, kind);
    }
  }
  return 0u;
}

static uint32_t alloc_long (an_vm *vm, uint32_t kind, uint32_t payload_words)
{
  uint32_t r;
  if (payload_words == 0u)
    payload_words = 1u;

  /* Straight-line O(1) OBG cache fast path: IDLE, below bitwise live
   * threshold, fixed class 0..6, and cache slot ready. Zero division, zero
   * GC-phase branches, single-line header + payload init. */
  if (vm->gc_phase == AN_GC_IDLE && vm->live_words < vm->gc_trigger_live
      && payload_words <= 256u)
  {
    uint32_t cls = class_for_words (payload_words);
    r = vm->cache_free[cls];
    if (r != 0u && r < vm->long_end)
    {
      uint32_t sz = CLS_WORDS (cls);
      uint32_t end = r + sz + 1u;
      vm->cache_free[cls] = (r + 1u < vm->heap_words) ? vm->heap[r + 1u] : 0u;
      vm->heap[r] = MK_HDR (sz, cls, kind, AN_GEN1, AN_COL_WHITE, 0u, 0u);
      if (sz == 4u && r + 4u < vm->heap_words)
      {
        vm->heap[r + 1u] = 0u;
        vm->heap[r + 2u] = 0u;
        vm->heap[r + 3u] = 0u;
        vm->heap[r + 4u] = 0u;
      }
      else
      {
        zero_payload (vm, r, sz);
      }
      if (r < vm->gen1_min)
        vm->gen1_min = r;
      if (end > vm->gen1_max && end <= vm->long_end)
        vm->gen1_max = end;
      vm->live_objs++;
      vm->live_words += sz + 1u;
      if (vm->live_words > vm->peak_live_words)
        vm->peak_live_words = vm->live_words;
      vm->alloc_cache_hits++;
      return r;
    }
  }

  if (payload_words > AN_MAX_OBJ_WORDS || payload_words >= vm->long_end)
    return 0u;

  /* Incremental GC pacing using precomputed bitwise thresholds. */
  if (vm->gc_phase != AN_GC_IDLE)
  {
    if (vm->gc_hard_rt)
    {
      if (vm->gc_phase == AN_GC_MARK)
        gc_mark_step (vm, ((uint32_t)vm->rt_mark_words) >> 2);
      else if (vm->gc_phase == AN_GC_SWEEP)
        gc_sweep_step (vm, (uint32_t)vm->rt_sweep_blocks);
    }
    else
    {
      uint32_t work = AN_GC_STEP_WORK;
      if (vm->gc_major || vm->live_words >= vm->gc_urgent_live)
      {
        uint32_t free_w = (vm->long_end > vm->live_words)
                            ? (vm->long_end - vm->live_words)
                            : 1u;
        work = 16u + (vm->live_objs >> 7);
        if (free_w < (vm->long_end >> 4))
          work = 48u;
        if (work > 48u)
          work = 48u;
      }
      an_gc_step (vm, work);
    }
  }
  else if (vm->live_words >= vm->gc_trigger_live
           || (!vm->gc_hard_rt && vm->bump_cur >= vm->gc_trigger_live
               && payload_words >= 64u
               && vm->cache_free[class_for_words (payload_words)] == 0u))
  {
    gc_start (vm, vm->gc_hard_rt);
    if (!vm->gc_hard_rt)
      an_gc_step (vm, AN_GC_STEP_WORK);
  }

  r = try_alloc_long (vm, kind, payload_words);
  if (r != 0u)
    return r;

  /* Allocation missed the bounded incremental path: record fallback. */
  vm->gc_finish_count++;

  /* Slow path 1: during SWEEP, advance in small slices and stop as soon as a
   * slot of the requested class is reclaimed; otherwise finish the cycle. */
  while (vm->gc_phase == AN_GC_SWEEP)
  {
    gc_sweep_step (vm, 16u);
    r = try_alloc_long (vm, kind, payload_words);
    if (r != 0u)
      return r;
  }
  if (vm->gc_phase != AN_GC_IDLE)
  {
    bool was_major = vm->gc_major;
    gc_finish (vm);
    r = try_alloc_long (vm, kind, payload_words);
    if (r != 0u)
      return r;
    if (was_major)
    {
      rebalance_free_runs (vm, payload_words);
      return try_alloc_long (vm, kind, payload_words);
    }
  }

  /* Slow path 2: if bump_cur is near long_end while >50% of the heap is idle
   * (stranded in other size-class caches), rebalance before paying for an
   * emergency Major GC. */
  if (vm->bump_cur >= vm->gc_trigger_live
      && vm->live_words < (vm->long_end >> 1))
  {
    rebalance_free_runs (vm, payload_words);
    r = try_alloc_long (vm, kind, payload_words);
    if (r != 0u)
      return r;
  }

  /* Slow path 3: try a Minor GC before paying for a full Major GC when
   * GEN1 objects exist and remembered-set overflow is not pending. */
  if (!vm->gc_hard_rt && vm->gen1_min < vm->gen1_max && !vm->rem_overflow
      && vm->minor_since_major < AN_GC_MAJOR_EVERY)
  {
    an_gc_minor (vm);
    r = try_alloc_long (vm, kind, payload_words);
    if (r != 0u)
      return r;
  }

  /* Slow path 4: run a full Major GC to guarantee dead GEN2 reclamation, then
   * coalesce free runs if the heap still cannot satisfy the request. */
  {
    uint32_t live_before = vm->live_words;
    an_gc_major (vm);
    if (vm->bump_cur >= vm->gc_trigger_live
        && vm->live_words < (vm->long_end >> 1)
        && (live_before <= vm->live_words
            || live_before - vm->live_words < (vm->long_end >> 2)))
      rebalance_free_runs (vm, payload_words);
  }
  r = try_alloc_long (vm, kind, payload_words);
  if (r != 0u)
    return r;

  /* Slow path 4: coalesce cross-class idle free runs (non-moving). */
  rebalance_free_runs (vm, payload_words);
  return try_alloc_long (vm, kind, payload_words);
}

static uint32_t alloc_scratch (an_vm *vm, uint32_t kind, uint32_t payload_words)
{
  uint32_t stride, r, used;
  if (payload_words == 0u)
    payload_words = 1u;
  if (payload_words > AN_MAX_OBJ_WORDS)
  {
    vm->scratch_oom_count++;
    return 0u;
  }
  stride = payload_words + 1u;
  if (vm->scratch_top < vm->long_end || vm->scratch_top >= vm->heap_words
      || vm->heap_words - vm->scratch_top < stride)
  {
    vm->scratch_oom_count++;
    return 0u;
  }
  r = vm->scratch_top;
  vm->scratch_top = r + stride;
  used = vm->scratch_top - vm->long_end;
  if (used > vm->scratch_peak_words)
    vm->scratch_peak_words = used;
  vm->heap[r] = MK_HDR (payload_words, 7u, kind, AN_GEN1, AN_COL_WHITE, 0u, 1u);
  zero_payload (vm, r, payload_words);
  vm->alloc_scratch_hits++;
  return r;
}

uint32_t an_alloc (an_vm *vm, uint32_t kind, uint32_t payload_words)
{
  if (vm->heap == NULL)
    return 0u;
  if (vm->scratch_active)
    return alloc_scratch (vm, kind, payload_words);
  return alloc_long (vm, kind, payload_words);
}

/* ---------------------------------------------------------------- */
/* Invocation Scratch Region & Iterative Escape Promotion (Route B)  */
/* ---------------------------------------------------------------- */

static uint32_t copy_scratch_node (an_vm *vm, uint32_t src,
                                   uint32_t map_src[AN_SCRATCH_PROMOTE_CAP],
                                   uint32_t map_dst[AN_SCRATCH_PROMOTE_CAP],
                                   uint32_t *nmap,
                                   uint32_t q[AN_SCRATCH_PROMOTE_CAP],
                                   uint32_t *qtail, an_status *st)
{
  uint32_t mi, n = *nmap;
  uint32_t ch, csz, ckind, ndst, lim, k;

  if (src == 0u || src < vm->long_end || src >= vm->heap_words)
    return src;
  if (n > AN_SCRATCH_PROMOTE_CAP)
    n = AN_SCRATCH_PROMOTE_CAP;
  /*@ loop variant n - mi; */
  for (mi = 0u; mi < n; mi++)
  {
    if (map_src[mi] == src)
      return map_dst[mi];
  }
  if (*nmap >= AN_SCRATCH_PROMOTE_CAP || *qtail >= AN_SCRATCH_PROMOTE_CAP)
  {
    *st = AN_E_HEAP;
    return 0u;
  }
  ch = vm->heap[src];
  csz = HDR_SIZE (ch);
  ckind = HDR_KIND (ch);
  ndst = alloc_long (vm, ckind, csz);
  if (ndst == 0u || ndst >= vm->long_end)
  {
    *st = AN_E_HEAP;
    return 0u;
  }
  lim = csz;
  if (lim > vm->heap_words - src - 1u)
    lim = vm->heap_words - src - 1u;
  if (lim > vm->long_end - ndst - 1u)
    lim = vm->long_end - ndst - 1u;
  /*@ loop variant lim - k; */
  for (k = 0u; k < lim; k++)
  {
    uint32_t sidx = src + 1u + k;
    uint32_t didx = ndst + 1u + k;
    if (sidx >= vm->heap_words || didx >= vm->long_end)
      break;
    vm->heap[didx] = vm->heap[sidx];
  }

  map_src[*nmap] = src;
  map_dst[*nmap] = ndst;
  (*nmap)++;
  q[(*qtail)++] = ndst;
  return ndst;
}

/* Pre-shade every long-heap object reachable from a scratch root BEFORE
 * promote_ref calls alloc_long (which may step MARK into SWEEP and reclaim
 * WHITE long-heap targets not yet copied out of scratch). Reuses caller's q. */
static void shade_scratch_long_refs (an_vm *vm, uint32_t root_ref,
                                     uint32_t q[AN_SCRATCH_PROMOTE_CAP])
{
  uint32_t qhead = 0u, qtail = 0u, step = 0u;
  if (vm->gc_phase != AN_GC_MARK || root_ref < vm->long_end
      || root_ref >= vm->heap_words || !valid_ref (vm, root_ref))
    return;
  q[qtail++] = root_ref;
  /*@ loop variant AN_SCRATCH_PROMOTE_CAP - step; */
  while (qhead < qtail && qhead < AN_SCRATCH_PROMOTE_CAP
         && step < AN_SCRATCH_PROMOTE_CAP)
  {
    uint32_t cur = q[qhead++];
    uint32_t h, sz, kind, i;
    step++;
    if (cur < vm->long_end || cur >= vm->heap_words || !valid_ref (vm, cur))
      continue;
    h = vm->heap[cur];
    sz = HDR_SIZE (h);
    kind = HDR_KIND (h);
    if (kind == AN_HK_PAIR || kind == AN_HK_VECTOR)
    {
      uint32_t w;
      /*@ loop variant sz - w; */
      for (w = 0u; w + 2u <= sz; w += 2u)
      {
        uint32_t idx = cur + 1u + w;
        an_obj child;
        if (idx >= vm->heap_words || vm->heap_words - idx < 2u)
          break;
        child = load_obj (&vm->heap[idx]);
        if (!is_ref_obj (child))
          continue;
        if (child.v < vm->long_end)
        {
          shade_ref (vm, child.v);
        }
        else if (child.v < vm->heap_words && qtail < AN_SCRATCH_PROMOTE_CAP)
        {
          bool seen = false;
          for (i = 0u; i < qtail; i++)
          {
            if (q[i] == child.v)
            {
              seen = true;
              break;
            }
          }
          if (!seen)
            q[qtail++] = child.v;
        }
      }
    }
    else if (kind == AN_HK_CLOSURE)
    {
      uint32_t info = (sz > AN_CLO_W_INFO && cur + 1u < vm->heap_words)
                        ? vm->heap[cur + 1u]
                        : 0u;
      uint32_t env = info & 0xFFu;
      if (sz > AN_CLO_W_SCLO && cur + 1u + AN_CLO_W_SCLO < vm->heap_words)
      {
        uint32_t sref = vm->heap[cur + 1u + AN_CLO_W_SCLO];
        if (sref != 0u && sref < vm->long_end)
        {
          shade_ref (vm, sref);
        }
        else if (sref >= vm->long_end && sref < vm->heap_words
                 && qtail < AN_SCRATCH_PROMOTE_CAP)
        {
          bool seen = false;
          for (i = 0u; i < qtail; i++)
          {
            if (q[i] == sref)
            {
              seen = true;
              break;
            }
          }
          if (!seen)
            q[qtail++] = sref;
        }
      }
      /*@ loop variant env - i; */
      for (i = 0u; i < env; i++)
      {
        uint32_t at = AN_CLO_W_ENV + (i << 1);
        uint32_t idx, j;
        an_obj child;
        if (at + 2u > sz)
          break;
        idx = cur + 1u + at;
        if (idx >= vm->heap_words || vm->heap_words - idx < 2u)
          break;
        child = load_obj (&vm->heap[idx]);
        if (!is_ref_obj (child))
          continue;
        if (child.v < vm->long_end)
        {
          shade_ref (vm, child.v);
        }
        else if (child.v < vm->heap_words && qtail < AN_SCRATCH_PROMOTE_CAP)
        {
          bool seen = false;
          for (j = 0u; j < qtail; j++)
          {
            if (q[j] == child.v)
            {
              seen = true;
              break;
            }
          }
          if (!seen)
            q[qtail++] = child.v;
        }
      }
    }
  }
}

static uint32_t promote_ref (an_vm *vm, uint32_t root_ref, an_status *st)
{
  uint32_t map_src[AN_SCRATCH_PROMOTE_CAP];
  uint32_t map_dst[AN_SCRATCH_PROMOTE_CAP];
  uint32_t q[AN_SCRATCH_PROMOTE_CAP];
  uint32_t nmap = 0u, qhead = 0u, qtail = 0u;
  bool saved_active = vm->scratch_active;
  uint32_t root_dst = 0u;
  uint32_t step = 0u;

  *st = AN_OK;
  if (root_ref == 0u || root_ref < vm->long_end || root_ref >= vm->heap_words
      || !valid_ref (vm, root_ref))
    return root_ref;

  an_memset (map_src, 0, sizeof (map_src));
  an_memset (map_dst, 0, sizeof (map_dst));
  an_memset (q, 0, sizeof (q));
  if (vm->gc_phase == AN_GC_SWEEP)
  {
    /* Protect any WHITE long-heap objects ahead of sweep_cur that are still
     * reachable only via not-yet-copied scratch nodes. */
    vm->gc_phase = AN_GC_MARK;
    shade_scratch_long_refs (vm, root_ref, q);
    drain_mark_all (vm);
    vm->gc_phase = AN_GC_SWEEP;
  }
  else
  {
    shade_scratch_long_refs (vm, root_ref, q);
  }
  an_memset (q, 0, sizeof (q));
  vm->promote_root = root_ref;
  vm->scratch_active = false;

  root_dst
    = copy_scratch_node (vm, root_ref, map_src, map_dst, &nmap, q, &qtail, st);
  if (*st != AN_OK || root_dst == 0u)
  {
    vm->promote_root = 0u;
    vm->scratch_active = saved_active;
    return 0u;
  }

  /* Protect promoted root across any GC triggered while promoting children. */
  if (!an_push_root (vm, an_mk (AN_T_VECTOR, 0u, root_dst)))
  {
    vm->promote_root = 0u;
    vm->scratch_active = saved_active;
    *st = AN_E_HEAP;
    return 0u;
  }

  /* Iteratively promote reachable SCRATCH children, preserving sharing/cycles.
   */
  /*@ loop variant AN_SCRATCH_PROMOTE_CAP - step; */
  while (qhead < qtail && qhead < AN_SCRATCH_PROMOTE_CAP
         && step < AN_SCRATCH_PROMOTE_CAP)
  {
    uint32_t cur = q[qhead++];
    uint32_t h, sz, kind;
    step++;
    if (cur == 0u || cur >= vm->long_end || !valid_ref (vm, cur))
      continue;
    h = vm->heap[cur];
    sz = HDR_SIZE (h);
    kind = HDR_KIND (h);

    if (kind == AN_HK_PAIR || kind == AN_HK_VECTOR)
    {
      uint32_t w;
      /*@ loop variant sz - w; */
      for (w = 0u; w + 2u <= sz; w += 2u)
      {
        uint32_t idx = cur + 1u + w;
        an_obj child;
        uint32_t ndst;
        if (idx >= vm->long_end || vm->long_end - idx < 2u)
          break;
        child = load_obj (&vm->heap[idx]);
        if (!(an_is_heap_type (child.t)
              || (child.t == AN_T_FRAME2 && child.v != 0u)))
          continue;
        if (child.v < vm->long_end)
        {
          obg_barrier_edge (vm, cur, child.v);
          continue;
        }
        if (child.v >= vm->heap_words)
          continue;
        ndst = copy_scratch_node (vm, child.v, map_src, map_dst, &nmap, q,
                                  &qtail, st);
        if (*st != AN_OK)
        {
          an_pop_roots (vm, 1u);
          vm->promote_root = 0u;
          vm->scratch_active = saved_active;
          return 0u;
        }
        child.v = ndst;
        store_obj (&vm->heap[idx], child);
        obg_barrier_edge (vm, cur, ndst);
      }
    }
    else if (kind == AN_HK_CLOSURE)
    {
      uint32_t info = (sz > AN_CLO_W_INFO && cur + 1u < vm->long_end)
                        ? vm->heap[cur + 1u]
                        : 0u;
      uint32_t env = info & 0xFFu;
      uint32_t i;
      if (sz > AN_CLO_W_SCLO && cur + 1u + AN_CLO_W_SCLO < vm->long_end)
      {
        uint32_t sref = vm->heap[cur + 1u + AN_CLO_W_SCLO];
        if (sref != 0u && sref < vm->long_end)
        {
          obg_barrier_edge (vm, cur, sref);
        }
        else if (sref >= vm->long_end && sref < vm->heap_words)
        {
          uint32_t ndst = copy_scratch_node (vm, sref, map_src, map_dst, &nmap,
                                             q, &qtail, st);
          if (*st != AN_OK)
          {
            an_pop_roots (vm, 1u);
            vm->promote_root = 0u;
            vm->scratch_active = saved_active;
            return 0u;
          }
          vm->heap[cur + 1u + AN_CLO_W_SCLO] = ndst;
          obg_barrier_edge (vm, cur, ndst);
        }
      }
      /*@ loop variant env - i; */
      for (i = 0u; i < env; i++)
      {
        uint32_t at = AN_CLO_W_ENV + (i << 1);
        uint32_t idx;
        an_obj child;
        uint32_t ndst;
        if (at + 2u > sz)
          break;
        idx = cur + 1u + at;
        if (idx >= vm->long_end || vm->long_end - idx < 2u)
          break;
        child = load_obj (&vm->heap[idx]);
        if (!(an_is_heap_type (child.t)
              || (child.t == AN_T_FRAME2 && child.v != 0u)))
          continue;
        if (child.v < vm->long_end)
        {
          obg_barrier_edge (vm, cur, child.v);
          continue;
        }
        if (child.v >= vm->heap_words)
          continue;
        ndst = copy_scratch_node (vm, child.v, map_src, map_dst, &nmap, q,
                                  &qtail, st);
        if (*st != AN_OK)
        {
          an_pop_roots (vm, 1u);
          vm->promote_root = 0u;
          vm->scratch_active = saved_active;
          return 0u;
        }
        child.v = ndst;
        store_obj (&vm->heap[idx], child);
        obg_barrier_edge (vm, cur, ndst);
      }
    }
  }

  an_pop_roots (vm, 1u);
  vm->promote_root = 0u;
  vm->scratch_active = saved_active;
  return root_dst;
}

static an_obj promote_obj (an_vm *vm, an_obj o, an_status *st)
{
  *st = AN_OK;
  if (!(an_is_heap_type (o.t) || (o.t == AN_T_FRAME2 && o.v != 0u)))
    return o;
  if (o.v < vm->long_end || o.v >= vm->heap_words)
    return o;
  o.v = promote_ref (vm, o.v, st);
  return o;
}

void an_scratch_begin (an_vm *vm)
{
  if (vm->heap == NULL || vm->long_end >= vm->heap_words || vm->scratch_active
      || vm->gc_hard_rt)
    return;
  vm->scratch_top = vm->long_end;
  vm->scratch_active = true;
}

an_status an_scratch_end (an_vm *vm, an_obj *ret)
{
  an_status st = AN_OK;
  if (!vm->scratch_active)
    return AN_OK;
  if (ret != NULL)
    *ret = promote_obj (vm, *ret, &st);
  vm->scratch_top = vm->long_end;
  vm->scratch_active = false;
  return st;
}

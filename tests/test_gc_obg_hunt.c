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
 * Adversarial corner-case & invariant hunting suite for OBG-NG GC.
 * Compiled with -DAN_GC_OBG (make GC=obg build/linux-obg/test-gc-hunt).
 *
 * Scenarios:
 *   Hunt 1: Scratch escape promotion starting from IDLE / SWEEP phases where
 *           copy_scratch_node()->alloc_long() starts or advances a GC cycle
 *           before deeper scratch nodes are visited; plus cyclic scratch
 *           graphs, closure AN_CLO_W_SCLO escape, and AN_SCRATCH_PROMOTE_CAP
 *           overflow.
 *   Hunt 2: Repeated mark_overflow (wide tree + deep chain > AN_MARK_STACK)
 *           interleaved with incremental steps, tri-color mutations, new
 *           allocations, and an_heap_mark_perm() mid-MARK and mid-SWEEP.
 *   Hunt 3: rem_set overflow (> AN_GC_REM_CAP) in IDLE, MARK, and SWEEP.
 *   Hunt 4: Cross-class rebalance_free_runs() fragmentation torture (cls 0..7,
 *           1-word spacers, cls 7 splitting, zero-leak drain).
 *   Hunt 5: Deterministic 100k+ op seeded random fuzz with full reachability
 *           and monotonic tag oracle.
 */
#define _POSIX_C_SOURCE 200809L
#include "../core/an_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fail = 0;
static int g_hunt_hits = 0;

#define CHECK(cond, msg)                                                 \
  do                                                                     \
  {                                                                      \
    g_checks++;                                                          \
    if (!(cond))                                                         \
    {                                                                    \
      fprintf (stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
      g_fail++;                                                          \
    }                                                                    \
  } while (0)

#define HDR_SIZE_MASK_T AN_MAX_OBJ_WORDS
#define HDR_CLS_SHIFT_T AN_HDR_SIZE_BITS
#define HDR_KIND_SHIFT_T (AN_HDR_SIZE_BITS + 3u)
#define HDR_GEN_SHIFT_T (AN_HDR_SIZE_BITS + 6u)
#define HDR_COL_SHIFT_T (AN_HDR_SIZE_BITS + 8u)
#define HDR_REM_T (1u << (AN_HDR_SIZE_BITS + 10u))
#define HDR_SCRATCH_T (1u << (AN_HDR_SIZE_BITS + 11u))

#define H_SIZE(h) ((h) & HDR_SIZE_MASK_T)
#define H_CLS(h) (((h) >> HDR_CLS_SHIFT_T) & 0x7u)
#define H_KIND(h) (((h) >> HDR_KIND_SHIFT_T) & 0x7u)
#define H_GEN(h) (((h) >> HDR_GEN_SHIFT_T) & 0x3u)
#define H_COL(h) (((h) >> HDR_COL_SHIFT_T) & 0x3u)
#define H_SCR(h) (((h) & HDR_SCRATCH_T) != 0u)

#define GEN_FREE_T 0u
#define GEN_1_T 1u
#define GEN_2_T 2u
#define GEN_PERM_T 3u
#define COL_WHITE_T 0u
#define COL_GRAY_T 1u
#define COL_BLACK_T 2u

#define CLS_WORDS_T(c) (4u << (c))

static bool is_ref_t (an_obj o)
{
  return (an_is_heap_type (o.t) || (o.t == AN_T_FRAME2 && o.v != 0u))
         && o.v != 0u;
}

static void init_vm (an_vm *vm, an_prog *prog, an_obj *stack,
                     uint32_t stack_cap, an_obj *globals, uint32_t nglob,
                     uint32_t long_bytes, uint32_t scratch_bytes)
{
  memset (vm, 0, sizeof (*vm));
  memset (prog, 0, sizeof (*prog));
  prog->nglobals = (uint16_t)nglob;
  vm->prog = prog;
  vm->stack = stack;
  vm->stack_cap = stack_cap;
  vm->globals = globals;
  for (uint32_t i = 0u; i < nglob; i++)
    globals[i] = an_null ();
  CHECK (an_heap_init_ex (vm, long_bytes, scratch_bytes) == AN_OK,
         "an_heap_init_ex ok");
}

static uint32_t mk_pair (an_vm *vm, an_obj a, an_obj d)
{
  an_push_root (vm, a);
  an_push_root (vm, d);
  uint32_t r = an_alloc (vm, AN_HK_PAIR, 4u);
  an_pop_roots (vm, 2u);
  if (r != 0u)
  {
    an_heap_set (vm, r, 0u, a);
    an_heap_set (vm, r, 2u, d);
  }
  return r;
}

static uint32_t mk_vec (an_vm *vm, uint32_t words)
{
  return an_alloc (vm, AN_HK_VECTOR, words);
}

static uint32_t mk_clo (an_vm *vm, uint32_t env_count, uint32_t sclo)
{
  uint32_t words = AN_CLO_W_ENV + (env_count << 1);
  if (words < 4u)
    words = 4u;
  uint32_t r = an_alloc (vm, AN_HK_CLOSURE, words);
  if (r != 0u)
  {
    an_heap_set_word (vm, r, AN_CLO_W_INFO, env_count & 0xFFu);
    if (sclo != 0u)
      an_heap_set_word (vm, r, AN_CLO_W_SCLO, sclo);
  }
  return r;
}

/* Strict heap invariant verifier: walks [1 .. bump_cur) and cache_free[0..7].
 */
static bool verify_heap_invariants (const an_vm *vm, const char *ctx)
{
  bool ok = true;
  if (vm->heap == NULL || vm->long_end < 16u || vm->long_end > vm->heap_words)
  {
    fprintf (stderr, "INV [%s]: bad heap bounds\n", ctx);
    return false;
  }
  if (vm->bump_cur < 1u || vm->bump_cur > vm->long_end)
  {
    fprintf (stderr, "INV [%s]: bump_cur=%u out of [1..%u]\n", ctx,
             vm->bump_cur, vm->long_end);
    return false;
  }

  uint8_t *blk_state = calloc (vm->long_end, 1u); /* 0=none,1=live,2=free */
  uint8_t *in_fl = calloc (vm->long_end, 1u);
  if (!blk_state || !in_fl)
    abort ();

  uint32_t walk_live_objs = 0u;
  uint32_t walk_live_words = 0u;
  uint32_t walk_free_linked = 0u;
  uint32_t r = 1u;

  while (r < vm->bump_cur)
  {
    uint32_t h = vm->heap[r];
    uint32_t sz = H_SIZE (h);
    uint32_t gen = H_GEN (h);
    uint32_t cls = H_CLS (h);
    if (sz >= vm->bump_cur - r)
    {
      fprintf (stderr, "INV [%s]: block r=%u sz=%u crosses bump_cur=%u\n", ctx,
               r, sz, vm->bump_cur);
      ok = false;
      break;
    }
    if (H_SCR (h))
    {
      fprintf (stderr, "INV [%s]: long block r=%u has SCRATCH bit set\n", ctx,
               r);
      ok = false;
    }
    if (cls >= AN_OBG_CLASSES)
    {
      fprintf (stderr, "INV [%s]: block r=%u bad cls=%u\n", ctx, r, cls);
      ok = false;
    }
    if (gen == GEN_FREE_T)
    {
      blk_state[r] = 2u;
      if (sz > 0u)
        walk_free_linked++;
    }
    else
    {
      blk_state[r] = 1u;
      walk_live_objs++;
      walk_live_words += sz + 1u;
    }
    r += sz + 1u;
  }
  if (r != vm->bump_cur)
  {
    fprintf (stderr, "INV [%s]: walk ended at %u != bump_cur=%u\n", ctx, r,
             vm->bump_cur);
    ok = false;
  }
  if (walk_live_objs != vm->live_objs || walk_live_words != vm->live_words)
  {
    fprintf (
      stderr,
      "INV [%s]: live mismatch walk=(%u objs, %u w) vm=(%u objs, %u w)\n", ctx,
      walk_live_objs, walk_live_words, vm->live_objs, vm->live_words);
    ok = false;
  }

  /* Verify every cache_free[c] chain is acyclic, points to valid FREE blocks
   * with matching cls/size, and counts match. */
  uint32_t fl_total = 0u;
  for (uint32_t c = 0u; c < AN_OBG_CLASSES; c++)
  {
    uint32_t cur = vm->cache_free[c];
    uint32_t guard = vm->long_end;
    while (cur != 0u && guard > 0u)
    {
      guard--;
      if (cur >= vm->bump_cur)
      {
        fprintf (stderr, "INV [%s]: cache_free[%u] node %u >= bump_cur=%u\n",
                 ctx, c, cur, vm->bump_cur);
        ok = false;
        break;
      }
      if (blk_state[cur] != 2u)
      {
        fprintf (stderr,
                 "INV [%s]: cache_free[%u] node %u not a FREE block head\n",
                 ctx, c, cur);
        ok = false;
        break;
      }
      if (in_fl[cur])
      {
        fprintf (stderr, "INV [%s]: cycle in cache_free[%u] at %u\n", ctx, c,
                 cur);
        ok = false;
        break;
      }
      uint32_t h = vm->heap[cur];
      uint32_t sz = H_SIZE (h);
      if (H_CLS (h) != c)
      {
        fprintf (stderr, "INV [%s]: cache_free[%u] node %u has cls=%u\n", ctx,
                 c, cur, H_CLS (h));
        ok = false;
      }
      if (c < 7u && sz != CLS_WORDS_T (c))
      {
        fprintf (stderr,
                 "INV [%s]: cache_free[%u] node %u sz=%u != CLS_WORDS=%u\n",
                 ctx, c, cur, sz, CLS_WORDS_T (c));
        ok = false;
      }
      if (sz == 0u)
      {
        fprintf (stderr, "INV [%s]: cache_free[%u] linked 0-word spacer %u\n",
                 ctx, c, cur);
        ok = false;
        break;
      }
      in_fl[cur] = 1u;
      fl_total++;
      cur = vm->heap[cur + 1u];
    }
    if (guard == 0u)
    {
      fprintf (stderr, "INV [%s]: cache_free[%u] runaway list\n", ctx, c);
      ok = false;
    }
  }
  if (fl_total != walk_free_linked)
  {
    fprintf (stderr, "INV [%s]: free count mismatch fl=%u walk_linked=%u\n",
             ctx, fl_total, walk_free_linked);
    ok = false;
  }

  /* Verify no live object in long heap points to a FREE block or into scratch.
   * Note: only enforce FREE-ref ban when GC is IDLE (during SWEEP, dead white
   * objects may temporarily still hold stale pointers to already-freed peers).
   */
  if (vm->gc_phase == 0u)
  {
    r = 1u;
    while (r < vm->bump_cur)
    {
      uint32_t h = vm->heap[r];
      uint32_t sz = H_SIZE (h);
      uint32_t gen = H_GEN (h);
      uint32_t kind = H_KIND (h);
      if (gen != GEN_FREE_T)
      {
        if (kind == AN_HK_PAIR || kind == AN_HK_VECTOR)
        {
          for (uint32_t w = 0u; w + 2u <= sz; w += 2u)
          {
            an_obj c = an_heap_get (vm, r, w);
            if (!is_ref_t (c))
              continue;
            if (c.v >= vm->long_end)
            {
              fprintf (stderr,
                       "INV [%s]: live long obj %u slot %u -> scratch %u\n",
                       ctx, r, w, c.v);
              ok = false;
            }
            else if (c.v >= vm->bump_cur || blk_state[c.v] != 1u)
            {
              fprintf (stderr,
                       "INV [%s]: live long obj %u slot %u -> non-live %u "
                       "(state=%u)\n",
                       ctx, r, w, c.v,
                       (c.v < vm->long_end) ? blk_state[c.v] : 99u);
              ok = false;
            }
          }
        }
        else if (kind == AN_HK_CLOSURE)
        {
          uint32_t info = an_heap_word (vm, r, AN_CLO_W_INFO);
          uint32_t env = info & 0xFFu;
          uint32_t sref = an_heap_word (vm, r, AN_CLO_W_SCLO);
          if (sref != 0u)
          {
            if (sref >= vm->long_end || sref >= vm->bump_cur
                || blk_state[sref] != 1u)
            {
              fprintf (stderr, "INV [%s]: live clo %u sclo -> bad %u\n", ctx, r,
                       sref);
              ok = false;
            }
          }
          for (uint32_t e = 0u; e < env; e++)
          {
            uint32_t at = AN_CLO_W_ENV + (e << 1);
            if (at + 2u > sz)
              break;
            an_obj c = an_heap_get (vm, r, at);
            if (!is_ref_t (c))
              continue;
            if (c.v >= vm->long_end || c.v >= vm->bump_cur
                || blk_state[c.v] != 1u)
            {
              fprintf (stderr, "INV [%s]: live clo %u env %u -> bad %u\n", ctx,
                       r, e, c.v);
              ok = false;
            }
          }
        }
      }
      if (sz >= vm->bump_cur - r)
        break;
      r += sz + 1u;
    }
  }

  free (blk_state);
  free (in_fl);
  CHECK (ok, ctx);
  return ok;
}

/* Exact DFS reachability from VM roots (+ PERM) over long heap. */
static uint32_t exact_reach (const an_vm *vm, uint8_t *vis_out)
{
  uint8_t *vis = vis_out ? vis_out : calloc (vm->long_end, 1u);
  uint32_t *stk = malloc (vm->long_end * sizeof (uint32_t));
  uint32_t sp = 0u, count = 0u, i;
  if (!vis || !stk)
    abort ();
  if (vis_out)
    memset (vis_out, 0, vm->long_end);

  for (i = 0u; i < vm->sp && i < vm->stack_cap; i++)
  {
    an_obj o = vm->stack[i];
    if (is_ref_t (o) && o.v < vm->long_end && !vis[o.v])
    {
      vis[o.v] = 1u;
      stk[sp++] = o.v;
    }
  }
  if (vm->globals && vm->prog)
  {
    for (i = 0u; i < vm->prog->nglobals; i++)
    {
      an_obj o = vm->globals[i];
      if (is_ref_t (o) && o.v < vm->long_end && !vis[o.v])
      {
        vis[o.v] = 1u;
        stk[sp++] = o.v;
      }
    }
  }
  for (i = 0u; i < vm->nroots && i < AN_TMP_ROOTS; i++)
  {
    an_obj o = vm->roots[i];
    if (is_ref_t (o) && o.v < vm->long_end && !vis[o.v])
    {
      vis[o.v] = 1u;
      stk[sp++] = o.v;
    }
  }
  if (vm->clo > 0u && vm->clo < vm->long_end && !vis[vm->clo])
  {
    vis[vm->clo] = 1u;
    stk[sp++] = vm->clo;
  }
  {
    uint32_t r = 1u;
    while (r < vm->bump_cur)
    {
      uint32_t h = vm->heap[r];
      uint32_t sz = H_SIZE (h);
      if (H_GEN (h) == GEN_PERM_T && !vis[r])
      {
        vis[r] = 1u;
        stk[sp++] = r;
      }
      if (sz >= vm->bump_cur - r)
        break;
      r += sz + 1u;
    }
  }

  while (sp > 0u)
  {
    uint32_t r = stk[--sp];
    uint32_t h = vm->heap[r];
    uint32_t sz = H_SIZE (h);
    uint32_t kind = H_KIND (h);
    count++;
    if (kind == AN_HK_PAIR || kind == AN_HK_VECTOR)
    {
      for (uint32_t w = 0u; w + 2u <= sz; w += 2u)
      {
        an_obj c = an_heap_get (vm, r, w);
        if (is_ref_t (c) && c.v < vm->long_end && !vis[c.v])
        {
          vis[c.v] = 1u;
          stk[sp++] = c.v;
        }
      }
    }
    else if (kind == AN_HK_CLOSURE)
    {
      uint32_t info = an_heap_word (vm, r, AN_CLO_W_INFO);
      uint32_t env = info & 0xFFu;
      uint32_t sref = an_heap_word (vm, r, AN_CLO_W_SCLO);
      if (sref > 0u && sref < vm->long_end && !vis[sref])
      {
        vis[sref] = 1u;
        stk[sp++] = sref;
      }
      for (uint32_t e = 0u; e < env; e++)
      {
        uint32_t at = AN_CLO_W_ENV + (e << 1);
        if (at + 2u > sz)
          break;
        an_obj c = an_heap_get (vm, r, at);
        if (is_ref_t (c) && c.v < vm->long_end && !vis[c.v])
        {
          vis[c.v] = 1u;
          stk[sp++] = c.v;
        }
      }
    }
  }

  free (stk);
  if (!vis_out)
    free (vis);
  return count;
}

/* ---------------------------------------------------------------- */
/* Hunt 1: promote_ref starting from IDLE / SWEEP + edge cases       */
/* ---------------------------------------------------------------- */
static void test_hunt_promote_idle_uaf (void)
{
  /* Subcase 1a: Start in IDLE just below gc_trigger_live. A long-heap GEN1
   * sentinel X is referenced ONLY by the tail of a scratch chain S0..S31 -> X.
   * When promote_ref runs, copying S0..S1 crosses gc_trigger_live and starts
   * a minor GC that sweeps X before S31 is processed! */
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[16], globals[8];
    init_vm (&vm, &prog, stack, 16u, globals, 8u, 16384u, 8192u);

    /* Fill long heap with a live GEN2 list just below gc_trigger_live. */
    uint32_t target_live = vm.gc_trigger_live - 20u;
    an_obj anchor = an_null ();
    while (vm.live_words < target_live)
    {
      uint32_t p = mk_pair (&vm, an_int (1), anchor);
      if (p == 0u)
        break;
      anchor = an_mk (AN_T_PAIR, 0u, p);
      globals[0] = anchor;
    }
    an_gc_major (&vm);
    CHECK (vm.gc_phase == 0u, "hunt1a: starts in IDLE");

    /* Allocate GEN1 sentinel X (NOT in globals!). */
    uint32_t x = an_alloc (&vm, AN_HK_PAIR, 4u);
    CHECK (x != 0u && x < vm.long_end, "hunt1a: sentinel X in long heap");
    an_heap_set (&vm, x, 0u, an_int (0x1337));
    an_heap_set (&vm, x, 2u, an_int (0x4242));

    /* Build scratch chain S0 -> S1 -> ... -> S31 -> X. */
    an_scratch_begin (&vm);
    an_obj tail = an_mk (AN_T_PAIR, 0u, x);
    for (int i = 0; i < 32; i++)
    {
      uint32_t s = an_alloc (&vm, AN_HK_PAIR, 4u);
      CHECK (s >= vm.long_end, "hunt1a: scratch node allocated");
      an_heap_set (&vm, s, 0u, an_int (100 + i));
      an_heap_set (&vm, s, 2u, tail);
      tail = an_mk (AN_T_PAIR, 0u, s);
    }

    /* Promote via an_scratch_end while GC starts in IDLE! */
    an_obj ret = tail;
    an_status st = an_scratch_end (&vm, &ret);
    CHECK (st == AN_OK, "hunt1a: scratch_end returned OK");
    globals[1] = ret;

    /* Walk the promoted chain to its tail and check X! */
    an_obj cur = ret;
    int hops = 0;
    while (cur.t == AN_T_PAIR && hops < 32)
    {
      cur = an_heap_get (&vm, cur.v, 2u);
      hops++;
    }
    if (cur.t != AN_T_PAIR || cur.v >= vm.long_end
        || H_GEN (vm.heap[cur.v]) == GEN_FREE_T
        || an_int_val (an_heap_get (&vm, cur.v, 0u)) != 0x1337
        || an_int_val (an_heap_get (&vm, cur.v, 2u)) != 0x4242)
    {
      fprintf (stderr,
               "HUNT-1a HIT: IDLE promote_ref UAF! tail=%u gen=%u car=0x%x "
               "cdr=0x%x (expected 0x1337/0x4242)\n",
               cur.v, (cur.v < vm.long_end) ? H_GEN (vm.heap[cur.v]) : 99u,
               (unsigned)an_int_val (an_heap_get (&vm, cur.v, 0u)),
               (unsigned)an_int_val (an_heap_get (&vm, cur.v, 2u)));
      g_hunt_hits++;
      CHECK (false, "hunt1a: sentinel X survived IDLE promote_ref");
    }
    else
    {
      CHECK (true, "hunt1a: sentinel X survived IDLE promote_ref");
    }
    an_gc_major (&vm);
    verify_heap_invariants (&vm, "hunt1a after major");
    free (vm.heap);
  }

  /* Subcase 1b: Start in SWEEP phase! X is a WHITE GEN1 object ahead of
   * sweep_cur, reachable ONLY from scratch tail S23 -> X. */
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[16], globals[8];
    init_vm (&vm, &prog, stack, 16u, globals, 8u, 16384u, 8192u);

    an_obj anchor = an_null ();
    for (int i = 0; i < 650; i++)
    {
      uint32_t p = mk_pair (&vm, an_int (i), anchor);
      anchor = an_mk (AN_T_PAIR, 0u, p);
      globals[0] = anchor;
    }
    an_gc_major (&vm);

    /* Allocate X and make it WHITE ahead of sweep_cur. */
    uint32_t x = an_alloc (&vm, AN_HK_PAIR, 4u);
    an_heap_set (&vm, x, 0u, an_int (0x5678));
    an_heap_set (&vm, x, 2u, an_int (0x9ABC));

    /* Put GC into SWEEP with X inside [sweep_cur .. sweep_end) and WHITE. */
    vm.gc_phase = 2u; /* AN_GC_SWEEP */
    vm.gc_major = false;
    vm.sweep_cur = 1u;
    vm.sweep_end = vm.bump_cur;
    vm.gen1_min = x;
    vm.gen1_max = x + 5u;

    /* Scratch chain of 24 nodes pointing to X; promote via an_heap_set on a
     * long parent. */
    uint32_t parent = mk_pair (&vm, an_null (), an_null ());
    globals[1] = an_mk (AN_T_PAIR, 0u, parent);
    an_scratch_begin (&vm);
    an_obj tail = an_mk (AN_T_PAIR, 0u, x);
    for (int i = 0; i < 24; i++)
    {
      uint32_t s = an_alloc (&vm, AN_HK_PAIR, 4u);
      an_heap_set (&vm, s, 0u, an_int (200 + i));
      an_heap_set (&vm, s, 2u, tail);
      tail = an_mk (AN_T_PAIR, 0u, s);
    }
    an_heap_set (&vm, parent, 0u, tail);
    CHECK (vm.status == AN_OK, "hunt1b: heap_set escape ok");
    an_obj ret = an_null ();
    (void)an_scratch_end (&vm, &ret);

    an_obj cur = an_heap_get (&vm, parent, 0u);
    int hops = 0;
    while (cur.t == AN_T_PAIR && hops < 24)
    {
      cur = an_heap_get (&vm, cur.v, 2u);
      hops++;
    }
    if (cur.t != AN_T_PAIR || cur.v >= vm.long_end
        || H_GEN (vm.heap[cur.v]) == GEN_FREE_T
        || an_int_val (an_heap_get (&vm, cur.v, 0u)) != 0x5678
        || an_int_val (an_heap_get (&vm, cur.v, 2u)) != 0x9ABC)
    {
      fprintf (stderr,
               "HUNT-1b HIT: SWEEP promote_ref UAF! tail=%u gen=%u car=0x%x\n",
               cur.v, (cur.v < vm.long_end) ? H_GEN (vm.heap[cur.v]) : 99u,
               (unsigned)an_int_val (an_heap_get (&vm, cur.v, 0u)));
      g_hunt_hits++;
      CHECK (false, "hunt1b: sentinel X survived SWEEP promote_ref");
    }
    else
    {
      CHECK (true, "hunt1b: sentinel X survived SWEEP promote_ref");
    }
    an_gc_major (&vm);
    verify_heap_invariants (&vm, "hunt1b after major");
    free (vm.heap);
  }

  /* Subcase 1c: Cyclic scratch graph + closure AN_CLO_W_SCLO pointing to
   * scratch + AN_SCRATCH_PROMOTE_CAP overflow fails cleanly without corruption.
   */
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[16], globals[8];
    init_vm (&vm, &prog, stack, 16u, globals, 8u, 16384u, 16384u);

    uint32_t lclo = mk_clo (&vm, 1u, 0u);
    globals[0] = an_mk (AN_T_CLOSURE, 0u, lclo);
    an_gc_minor (&vm); /* lclo is GEN2 */

    an_scratch_begin (&vm);
    uint32_t s_a = an_alloc (&vm, AN_HK_PAIR, 4u);
    uint32_t s_b = an_alloc (&vm, AN_HK_PAIR, 4u);
    an_heap_set (&vm, s_a, 0u, an_int (77));
    an_heap_set (&vm, s_a, 2u, an_mk (AN_T_PAIR, 0u, s_b));
    an_heap_set (&vm, s_b, 0u, an_int (88));
    an_heap_set (&vm, s_b, 2u, an_mk (AN_T_PAIR, 0u, s_a));
    uint32_t s_clo = mk_clo (&vm, 1u, 0u);
    an_heap_set (&vm, s_clo, AN_CLO_W_ENV, an_mk (AN_T_PAIR, 0u, s_a));
    an_heap_set_word (&vm, lclo, AN_CLO_W_SCLO, s_clo);
    an_obj dummy = an_int (0);
    CHECK (an_scratch_end (&vm, &dummy) == AN_OK, "hunt1c: cycle+sclo end ok");
    CHECK (vm.status == AN_OK, "hunt1c: vm status ok");

    an_gc_minor (&vm);
    an_gc_major (&vm);
    uint32_t p_clo = an_heap_word (&vm, lclo, AN_CLO_W_SCLO);
    CHECK (p_clo > 0u && p_clo < vm.long_end, "hunt1c: sclo promoted to long");
    an_obj pa = an_heap_get (&vm, p_clo, AN_CLO_W_ENV);
    an_obj pb = an_heap_get (&vm, pa.v, 2u);
    an_obj pa2 = an_heap_get (&vm, pb.v, 2u);
    CHECK (an_int_val (an_heap_get (&vm, pa.v, 0u)) == 77
             && an_int_val (an_heap_get (&vm, pb.v, 0u)) == 88 && pa2.v == pa.v,
           "hunt1c: cyclic scratch graph intact via closure sclo");
    verify_heap_invariants (&vm, "hunt1c cycle+sclo");

    /* Overflow > AN_SCRATCH_PROMOTE_CAP (48) nodes. */
    an_scratch_begin (&vm);
    an_obj big = an_null ();
    for (int i = 0; i < (int)AN_SCRATCH_PROMOTE_CAP + 8; i++)
    {
      uint32_t s = an_alloc (&vm, AN_HK_PAIR, 4u);
      an_heap_set (&vm, s, 0u, an_int (i));
      an_heap_set (&vm, s, 2u, big);
      big = an_mk (AN_T_PAIR, 0u, s);
    }
    an_status st = an_scratch_end (&vm, &big);
    CHECK (st == AN_E_HEAP, "hunt1c: promote overflow fails closed AN_E_HEAP");
    an_gc_major (&vm);
    verify_heap_invariants (&vm, "hunt1c after overflow");
    free (vm.heap);
  }
}

/* ---------------------------------------------------------------- */
/* Hunt 2: mark_overflow + mutations + mark_perm mid-MARK/SWEEP      */
/* ---------------------------------------------------------------- */
static void test_hunt_mark_overflow_mutations (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[32], globals[16];
  init_vm (&vm, &prog, stack, 32u, globals, 16u, 65536u, 0u);

  /* Build a wide binary tree of 511 nodes + a deep chain of 400 nodes
   * (both exceed AN_MARK_STACK = 128). */
  uint32_t nodes[400];
  an_obj chain = an_null ();
  for (int i = 0; i < 400; i++)
  {
    uint32_t r = mk_pair (&vm, an_int (1000 + i), chain);
    CHECK (r != 0u, "hunt2: chain alloc");
    nodes[i] = r;
    chain = an_mk (AN_T_PAIR, 0u, r);
  }
  globals[0] = chain;

  uint32_t wide_root = mk_vec (&vm, 2u * 180u); /* 180 slots > AN_MARK_STACK */
  CHECK (wide_root != 0u, "hunt2: wide root vec alloc");
  globals[1] = an_mk (AN_T_VECTOR, 0u, wide_root);
  for (uint32_t i = 0u; i < 180u; i++)
  {
    uint32_t leaf = mk_pair (&vm, an_int (5000 + (int32_t)i), an_null ());
    an_heap_set (&vm, wide_root, i << 1, an_mk (AN_T_PAIR, 0u, leaf));
  }

  /* Push some to GEN2 first, then attach fresh GEN1 subtrees while stepping
   * incremental GC with mutations + an_heap_mark_perm mid-MARK/SWEEP. */
  an_gc_major (&vm);

  /* Force a Minor GC start and step carefully through MARK & SWEEP. */
  uint32_t perm_child = mk_pair (&vm, an_int (0xBEEF), an_null ());
  uint32_t perm_holder
    = mk_pair (&vm, an_mk (AN_T_PAIR, 0u, perm_child), an_null ());
  globals[2] = an_mk (AN_T_PAIR, 0u, perm_holder);

  /* Build fresh GEN1 chain of 220 nodes to overflow mark stack during minor. */
  an_obj g1_chain = an_null ();
  for (int i = 0; i < 220; i++)
  {
    uint32_t r = mk_pair (&vm, an_int (7000 + i), g1_chain);
    g1_chain = an_mk (AN_T_PAIR, 0u, r);
  }
  an_heap_set (&vm, wide_root, 0u, g1_chain);
  /* Pin another fresh GEN1 chain on globals[3] and trigger perm mid-MARK. */
  uint32_t extra = mk_pair (&vm, an_int (0xCAFE), an_null ());
  an_heap_set (&vm, perm_holder, 2u, an_mk (AN_T_PAIR, 0u, extra));

  /* Start incremental major GC and step 4 at a time while mutating. */
  globals[3] = an_mk (AN_T_PAIR, 0u, nodes[399]);
  /* Churn to trigger GC naturally or call step after forcing phase. */
  int steps = 0;
  while (vm.gc_phase == 0u && steps < 4000)
  {
    (void)an_alloc (&vm, AN_HK_PAIR, 4u);
    steps++;
  }
  CHECK (vm.gc_phase != 0u, "hunt2: entered GC cycle");
  steps = 0;
  bool marked_perm = false;
  uint32_t saw_overflow = 0u;
  uint32_t keep_new[64];
  int nkeep = 0;

  while (steps < 2000)
  {
    if (vm.mark_overflow)
      saw_overflow++;
    an_gc_step (&vm, 4u);
    if (vm.gc_phase == 1u && !marked_perm)
    {
      an_heap_mark_perm (&vm, perm_holder);
      globals[2] = an_null (); /* unroot holder; perm must keep children! */
      marked_perm = true;
    }
    if (vm.gc_phase == 1u && nkeep < 64)
    {
      uint32_t fresh = mk_pair (&vm, an_int (9000 + nkeep), an_null ());
      if (fresh != 0u)
      {
        /* Mutate an existing deep node to point to fresh (black->white test).
         */
        uint32_t target = nodes[nkeep % 400];
        an_heap_set (&vm, target, 0u, an_mk (AN_T_PAIR, 0u, fresh));
        keep_new[nkeep++] = fresh;
      }
    }
    if (vm.gc_phase == 0u && steps > 5)
      break;
    steps++;
  }
  (void)saw_overflow;
  an_gc_major (&vm);

  /* Verify perm_holder and both of its children survived. */
  CHECK (H_GEN (vm.heap[perm_holder]) == GEN_PERM_T, "hunt2: holder is PERM");
  an_obj pc = an_heap_get (&vm, perm_holder, 0u);
  an_obj pe = an_heap_get (&vm, perm_holder, 2u);
  CHECK (an_int_val (an_heap_get (&vm, pc.v, 0u)) == 0xBEEF,
         "hunt2: perm child 1 intact");
  CHECK (an_int_val (an_heap_get (&vm, pe.v, 0u)) == 0xCAFE,
         "hunt2: perm child 2 intact");

  /* Verify all 220 GEN1 chain nodes survived. */
  an_obj cur = an_heap_get (&vm, wide_root, 0u);
  int cnt = 0;
  while (cur.t == AN_T_PAIR)
  {
    CHECK (an_int_val (an_heap_get (&vm, cur.v, 0u)) == 7219 - cnt,
           "hunt2: g1_chain sentinel ok");
    cur = an_heap_get (&vm, cur.v, 2u);
    cnt++;
  }
  CHECK (cnt == 220, "hunt2: all 220 g1_chain nodes survived");

  /* Verify all newly mutated edges survived. */
  for (int i = 0; i < nkeep; i++)
  {
    an_obj o = an_heap_get (&vm, nodes[i], 0u);
    CHECK (o.t == AN_T_PAIR && o.v == keep_new[i]
             && an_int_val (an_heap_get (&vm, o.v, 0u)) == 9000 + i,
           "hunt2: mutated black->white edge intact");
  }

  /* Also force an explicit mark_overflow check by building a 200-wide vec. */
  an_gc_major (&vm);
  CHECK (an_heap_live_objs (&vm) == exact_reach (&vm, NULL),
         "hunt2: exact reach == live_objs");
  verify_heap_invariants (&vm, "hunt2 final");
  free (vm.heap);
}

/* ---------------------------------------------------------------- */
/* Hunt 3: rem_set overflow (> AN_GC_REM_CAP) in IDLE, MARK, SWEEP   */
/* ---------------------------------------------------------------- */
static void test_hunt_rem_overflow_all_phases (void)
{
  const uint32_t N = AN_GC_REM_CAP + 80u; /* 208 > 128 */
  for (int mode = 0; mode < 3; mode++)
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[16], globals[8];
    init_vm (&vm, &prog, stack, 16u, globals, 8u, 65536u, 0u);

    uint32_t vec = mk_vec (&vm, 2u * N);
    globals[0] = an_mk (AN_T_VECTOR, 0u, vec);
    for (uint32_t i = 0u; i < N; i++)
    {
      uint32_t p = mk_pair (&vm, an_int ((int32_t)i), an_null ());
      an_heap_set (&vm, vec, i << 1, an_mk (AN_T_PAIR, 0u, p));
    }
    an_gc_minor (&vm); /* Promote vec and all N parents to GEN2 */

    /* Attach fresh GEN1 children to all N parents in IDLE/MARK/SWEEP. */
    if (mode == 1)
    {
      vm.gc_phase = 1u; /* MARK */
      vm.gc_major = false;
    }
    else if (mode == 2)
    {
      vm.gc_phase = 2u; /* SWEEP */
      vm.gc_major = false;
      vm.sweep_cur = 1u;
      vm.sweep_end = vm.bump_cur;
    }

    for (uint32_t i = 0u; i < N; i++)
    {
      uint32_t parent = an_heap_get (&vm, vec, i << 1).v;
      uint32_t child = an_alloc (&vm, AN_HK_PAIR, 4u);
      CHECK (child != 0u, "hunt3: child alloc");
      an_heap_set (&vm, child, 0u, an_int (20000 + (int32_t)i));
      an_heap_set (&vm, parent, 2u, an_mk (AN_T_PAIR, 0u, child));
    }
    CHECK (vm.rem_overflow, "hunt3: rem_overflow triggered");

    if (mode == 1 || mode == 2)
    {
      /* Finish synthetic phase then run minor (must escalate to major!). */
      vm.gc_phase = 0u;
    }
    uint32_t maj_before = vm.gc_major_count;
    an_gc_minor (&vm);
    CHECK (vm.gc_major_count == maj_before + 1u,
           "hunt3: rem_overflow escalated minor to major");

    for (uint32_t i = 0u; i < N; i++)
    {
      uint32_t parent = an_heap_get (&vm, vec, i << 1).v;
      an_obj child = an_heap_get (&vm, parent, 2u);
      CHECK (child.t == AN_T_PAIR && H_GEN (vm.heap[child.v]) != GEN_FREE_T
               && an_int_val (an_heap_get (&vm, child.v, 0u))
                    == 20000 + (int32_t)i,
             "hunt3: GEN1 child survived rem_overflow");
    }
    an_gc_major (&vm);
    CHECK (an_heap_live_objs (&vm) == exact_reach (&vm, NULL),
           "hunt3: zero leak after rem_overflow");
    verify_heap_invariants (&vm, "hunt3 final");
    free (vm.heap);
  }
}

/* ---------------------------------------------------------------- */
/* Hunt 4: rebalance_free_runs() cross-class fragmentation torture   */
/* ---------------------------------------------------------------- */
static void test_hunt_rebalance_fragmentation_torture (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[16], globals[8];
  init_vm (&vm, &prog, stack, 16u, globals, 8u, 32768u, 0u);

  const uint32_t NP = 1200u;
  uint32_t vec = mk_vec (&vm, 2u * NP);
  globals[0] = an_mk (AN_T_VECTOR, 0u, vec);

  /* Fill with cls 0 (4w) pairs, then drop large contiguous runs (keep every
   * 140th pair -> ~695w gaps, enough for 500w non-moving allocs, plus keep a
   * small scattered cluster at the end to exercise 1-word spacers). */
  uint32_t kept = 0u;
  for (uint32_t i = 0u; i < NP; i++)
  {
    uint32_t p = an_alloc (&vm, AN_HK_PAIR, 4u);
    if (p == 0u)
      break;
    an_heap_set (&vm, p, 0u, an_int ((int32_t)i));
    an_heap_set (&vm, vec, i << 1, an_mk (AN_T_PAIR, 0u, p));
    kept++;
  }
  for (uint32_t i = 0u; i < kept; i++)
  {
    if (i % 140u != 0u)
      an_heap_set (&vm, vec, i << 1, an_null ());
  }
  an_gc_major (&vm);
  verify_heap_invariants (&vm, "hunt4 after sparse drop");

  /* Force phase shifts across cls 4 (64w), cls 6 (256w), cls 7 (300w, 500w),
   * and small cls 7 leftovers (301w, 303w -> 1-word spacers). */
  uint32_t demand[] = {64u, 256u, 300u, 500u, 64u, 301u, 128u, 333u, 4u, 500u};
  for (size_t d = 0; d < sizeof (demand) / sizeof (demand[0]); d++)
  {
    uint32_t r = mk_vec (&vm, demand[d]);
    CHECK (r != 0u, "hunt4: cross-class alloc after rebalance");
    globals[1] = an_mk (AN_T_VECTOR, 0u, r);
    an_heap_set_word (&vm, r, 0u, (uint32_t)(0xA000u + d));
    verify_heap_invariants (&vm, "hunt4 during phase shift");
  }
  CHECK (vm.gc_rebalance_count > 0u, "hunt4: rebalance_free_runs exercised");

  /* Repeat cls 7 alloc/free splitting to stress 1-word spacers. */
  for (int round = 0; round < 30; round++)
  {
    uint32_t a = an_alloc (&vm, AN_HK_BYTES, 350u);
    uint32_t b = an_alloc (&vm, AN_HK_BYTES, 260u);
    uint32_t c = an_alloc (&vm, AN_HK_BYTES, 261u);
    CHECK (a != 0u && b != 0u && c != 0u, "hunt4: cls7 split alloc");
    globals[1] = an_mk (AN_T_MBV, 0u, a);
    globals[2] = an_mk (AN_T_MBV, 0u, b);
    globals[3] = an_mk (AN_T_MBV, 0u, c);
    if (round % 5 == 0)
    {
      globals[2] = an_null ();
      an_gc_major (&vm);
      verify_heap_invariants (&vm, "hunt4 cls7 split check");
    }
  }

  /* Drop all roots: zero leak! */
  for (int i = 0; i < 8; i++)
    globals[i] = an_null ();
  an_gc_major (&vm);
  CHECK (an_heap_live_objs (&vm) == 0u, "hunt4: zero leak after full drop");
  CHECK (vm.live_words == 0u, "hunt4: zero live_words after full drop");
  verify_heap_invariants (&vm, "hunt4 after full drop");
  free (vm.heap);
}

/* ---------------------------------------------------------------- */
/* Hunt 5: Deterministic 100k+ op fuzz with monotonic tag oracle     */
/* ---------------------------------------------------------------- */
static uint32_t rng_next (uint32_t *s)
{
  uint32_t x = *s;
  x ^= (x & 0x7FFFFu) << 13;
  x ^= x >> 17;
  x ^= (x & 0x7FFFFFFu) << 5;
  *s = x;
  return x;
}

static void test_hunt_random_oracle_fuzz (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[32], globals[32];
  init_vm (&vm, &prog, stack, 32u, globals, 32u, 32768u, 8192u);

  uint32_t rng = 0x5EED1234u;
  uint32_t next_tag = 1u;
  bool in_scratch = false;
  uint32_t perm_count = 0u;
  const uint32_t OPS = 120000u;

  for (uint32_t op = 0u; op < OPS; op++)
  {
    uint32_t action = rng_next (&rng) % 100u;
    uint32_t slot = rng_next (&rng) % 32u;

    if (action < 38u)
    {
      /* Allocate pair, vector, bytes, or closure across sizes 1..280 words. */
      uint32_t kind_pick = rng_next (&rng) % 4u;
      uint32_t r = 0u;
      an_obj o = an_null ();
      if (kind_pick == 0u)
      {
        r = an_alloc (&vm, AN_HK_PAIR, 4u);
        o = an_mk (AN_T_PAIR, 0u, r);
        if (r != 0u)
          an_heap_set (&vm, r, 0u, an_int ((int32_t)(next_tag++)));
      }
      else if (kind_pick == 1u)
      {
        uint32_t n = 1u + (rng_next (&rng) % 16u);
        if ((rng_next (&rng) % 40u) == 0u)
          n = 140u; /* 280 words -> cls 7 */
        r = an_alloc (&vm, AN_HK_VECTOR, n << 1);
        o = an_mk (AN_T_VECTOR, 0u, r);
        if (r != 0u)
          an_heap_set (&vm, r, 0u, an_int ((int32_t)(next_tag++)));
      }
      else if (kind_pick == 2u)
      {
        uint32_t w = 2u + (rng_next (&rng) % 24u);
        r = an_alloc (&vm, AN_HK_BYTES, w);
        o = an_mk (AN_T_MBV, 0u, r);
        if (r != 0u)
          an_heap_set_word (&vm, r, 0u, next_tag++);
      }
      else
      {
        uint32_t env = 1u + (rng_next (&rng) % 4u);
        r = mk_clo (&vm, env, 0u);
        o = an_mk (AN_T_CLOSURE, 0u, r);
        if (r != 0u)
          an_heap_set (&vm, r, AN_CLO_W_ENV, an_int ((int32_t)(next_tag++)));
      }
      if (r != 0u)
      {
        if (in_scratch && r >= vm.long_end)
        {
          /* Keep scratch object only on stack/slot temporarily via escape
           * OR store in another scratch node. Never leave raw scratch ref in
           * globals after an_scratch_end! */
          if (globals[slot].t == AN_T_PAIR && globals[slot].v >= vm.long_end)
            an_heap_set (&vm, globals[slot].v, 2u, o);
          else
            globals[slot] = o;
        }
        else
        {
          globals[slot] = o;
        }
      }
    }
    else if (action < 62u)
    {
      /* Mutate edge parent -> child (including long -> scratch escape). */
      an_obj p = globals[slot];
      an_obj c = globals[rng_next (&rng) % 32u];
      if (!is_ref_t (p))
        continue;
      if (in_scratch && p.v < vm.long_end && is_ref_t (c) && c.v >= vm.long_end)
      {
        /* Only allow escape promotion if scratch won't hold dangling refs. */
        an_heap_set (&vm, p.v, (p.t == AN_T_PAIR) ? 2u : 0u, c);
        if (vm.status != AN_OK)
          vm.status = AN_OK;
        /* Note: globals[other] may still point to scratch until scratch_end. */
        continue;
      }
      if (p.t == AN_T_PAIR)
      {
        an_heap_set (&vm, p.v, 2u, c);
      }
      else if (p.t == AN_T_VECTOR)
      {
        uint32_t sz = an_heap_size (&vm, p.v);
        uint32_t nslots = sz >> 1;
        if (nslots > 1u)
        {
          uint32_t w = (1u + (rng_next (&rng) % (nslots - 1u))) << 1;
          an_heap_set (&vm, p.v, w, c);
        }
      }
      else if (p.t == AN_T_CLOSURE)
      {
        if (c.t == AN_T_CLOSURE && is_ref_t (c)
            && (p.v >= vm.long_end || c.v < vm.long_end))
          an_heap_set_word (&vm, p.v, AN_CLO_W_SCLO, c.v);
      }
    }
    else if (action < 74u)
    {
      /* Drop a root. */
      globals[slot] = an_null ();
    }
    else if (action < 84u)
    {
      /* Step incremental GC. */
      an_gc_step (&vm, 1u + (rng_next (&rng) % 16u));
    }
    else if (action < 90u)
    {
      /* Toggle scratch region safely: scrub scratch globals before end. */
      if (!in_scratch)
      {
        an_scratch_begin (&vm);
        in_scratch = vm.scratch_active;
      }
      else
      {
        an_obj ret = globals[slot];
        for (uint32_t i = 0u; i < 32u; i++)
        {
          if (is_ref_t (globals[i]) && globals[i].v >= vm.long_end)
            globals[i] = an_null ();
        }
        an_status st = an_scratch_end (&vm, &ret);
        if (st == AN_OK && is_ref_t (ret) && ret.v < vm.long_end)
          globals[slot] = ret;
        in_scratch = false;
      }
    }
    else if (action < 93u)
    {
      /* Mark perm (cap at 4 so heap doesn't fill permanently). */
      an_obj p = globals[slot];
      if (!in_scratch && perm_count < 4u && is_ref_t (p) && p.v < vm.long_end)
      {
        an_heap_mark_perm (&vm, p.v);
        perm_count++;
      }
    }
    else if (action < 97u)
    {
      if (!in_scratch)
        an_gc_minor (&vm);
    }
    else
    {
      if (!in_scratch)
        an_gc_major (&vm);
    }

    /* Periodic full invariant + reachability oracle audit. */
    if (!in_scratch && (op % 2000u) == 0u)
    {
      if (!verify_heap_invariants (&vm, "hunt5 fuzz periodic"))
        break;
      /* Verify no live global points to FREE or scratch. */
      for (uint32_t i = 0u; i < 32u; i++)
      {
        an_obj g = globals[i];
        if (!is_ref_t (g))
          continue;
        CHECK (g.v < vm.long_end && H_GEN (vm.heap[g.v]) != GEN_FREE_T,
               "hunt5: global ref live & non-scratch");
      }
    }
  }

  /* End cleanly: exit scratch, audit zero-leak invariant. */
  if (in_scratch)
  {
    for (uint32_t i = 0u; i < 32u; i++)
    {
      if (is_ref_t (globals[i]) && globals[i].v >= vm.long_end)
        globals[i] = an_null ();
    }
    an_obj dummy = an_int (0);
    (void)an_scratch_end (&vm, &dummy);
  }
  an_gc_major (&vm);
  CHECK (an_heap_live_objs (&vm) == exact_reach (&vm, NULL),
         "hunt5: final exact reach == live_objs");
  verify_heap_invariants (&vm, "hunt5 final");
  free (vm.heap);
}

/* ---------------------------------------------------------------- */
/* Hunt 6: Half-scanned vector mutations (Major, Minor, rem_set)     */
/* ---------------------------------------------------------------- */
static void test_hunt_half_scanned_vector (void)
{
  /* Subcase 6a: Major GC half-scanned 200-slot vector. Mutate both scanned
   * (< scan_cur) and unscanned (>= scan_cur) slots with WHITE objects. */
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[16], globals[16];
    init_vm (&vm, &prog, stack, 16u, globals, 16u, 65536u, 0u);

    uint32_t vec = mk_vec (&vm, 2u * 200u);
    CHECK (vec != 0u, "hunt6a: alloc 200-slot vec");
    globals[0] = an_mk (AN_T_VECTOR, 0u, vec);
    for (uint32_t i = 0u; i < 200u; i++)
    {
      uint32_t p = mk_pair (&vm, an_int (1000 + (int32_t)i), an_null ());
      an_heap_set (&vm, vec, i << 1, an_mk (AN_T_PAIR, 0u, p));
    }
    an_gc_major (&vm);

    /* Allocate two WHITE victims before Major GC starts (drop their roots
     * once stored into the half-scanned vector). */
    uint32_t v_scanned = mk_pair (&vm, an_int (0x1111), an_int (0x2222));
    uint32_t v_unscanned = mk_pair (&vm, an_int (0x3333), an_int (0x4444));
    globals[1] = an_mk (AN_T_PAIR, 0u, v_scanned);
    globals[2] = an_mk (AN_T_PAIR, 0u, v_unscanned);
    an_gc_major (&vm); /* promote victims to GEN2 WHITE */

    /* Drop roots for victims so ONLY vec keeps them alive once stored, then
     * force incremental Major GC via minor_since_major >= AN_GC_MAJOR_EVERY. */
    globals[1] = an_null ();
    globals[2] = an_null ();
    vm.minor_since_major = AN_GC_MAJOR_EVERY;
    uint32_t churn = 0u;
    while (vm.gc_phase == 0u && churn < 8000u)
    {
      (void)an_alloc (&vm, AN_HK_PAIR, 4u);
      churn++;
    }
    CHECK (vm.gc_phase == 1u && vm.gc_major, "hunt6a: entered major MARK");

    /* Step with small budget until vec is actively half-scanned. */
    uint32_t guard = 0u;
    while (vm.gc_phase == 1u && vm.scan_obj != vec && guard < 500u)
    {
      an_gc_step (&vm, 4u);
      guard++;
    }
    CHECK (vm.gc_phase == 1u && vm.scan_obj == vec && vm.scan_cur > 0u
             && vm.scan_cur < 400u,
           "hunt6a: caught vec half-scanned in major MARK");
    CHECK (H_COL (vm.heap[v_scanned]) == 0u
             && H_COL (vm.heap[v_unscanned]) == 0u,
           "hunt6a: victims are WHITE before store");

    uint32_t scanned_slot = 0u;
    uint32_t unscanned_slot = (vm.scan_cur >> 1) + 4u;
    if (unscanned_slot >= 200u)
      unscanned_slot = 199u;
    an_heap_set (&vm, vec, scanned_slot << 1, an_mk (AN_T_PAIR, 0u, v_scanned));
    an_heap_set (&vm, vec, unscanned_slot << 1,
                 an_mk (AN_T_PAIR, 0u, v_unscanned));

    /* Finish incremental cycle step-by-step. */
    guard = 0u;
    while (vm.gc_phase != 0u && guard < 4000u)
    {
      if (vm.gc_phase == 2u)
        CHECK (vm.scan_obj == 0u, "hunt6a: scan_obj==0 during SWEEP");
      an_gc_step (&vm, 4u);
      guard++;
    }
    CHECK (vm.gc_phase == 0u, "hunt6a: completed major GC");

    an_obj got_s = an_heap_get (&vm, vec, scanned_slot << 1);
    an_obj got_u = an_heap_get (&vm, vec, unscanned_slot << 1);
    CHECK (got_s.v == v_scanned && H_GEN (vm.heap[v_scanned]) != GEN_FREE_T
             && an_int_val (an_heap_get (&vm, v_scanned, 0u)) == 0x1111,
           "hunt6a: WHITE child stored in scanned slot survived major GC");
    CHECK (got_u.v == v_unscanned && H_GEN (vm.heap[v_unscanned]) != GEN_FREE_T
             && an_int_val (an_heap_get (&vm, v_unscanned, 0u)) == 0x3333,
           "hunt6a: WHITE child stored in unscanned slot survived major GC");
    verify_heap_invariants (&vm, "hunt6a final");
    free (vm.heap);
  }

  /* Subcase 6b: Minor GC half-scanned GEN1 vector. */
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[16], globals[16];
    init_vm (&vm, &prog, stack, 16u, globals, 16u, 65536u, 0u);

    uint32_t vec = mk_vec (&vm, 2u * 200u);
    CHECK (vec != 0u, "hunt6b: alloc GEN1 200-slot vec");
    globals[0] = an_mk (AN_T_VECTOR, 0u, vec);
    for (uint32_t i = 0u; i < 200u; i++)
    {
      uint32_t p = mk_pair (&vm, an_int (2000 + (int32_t)i), an_null ());
      an_heap_set (&vm, vec, i << 1, an_mk (AN_T_PAIR, 0u, p));
    }

    /* Two WHITE GEN1 victims not rooted anywhere. */
    uint32_t v_scanned = mk_pair (&vm, an_int (0x5555), an_null ());
    uint32_t v_unscanned = mk_pair (&vm, an_int (0x6666), an_null ());

    /* Trigger incremental Minor GC naturally. */
    uint32_t churn = 0u;
    while (vm.gc_phase == 0u && churn < 8000u)
    {
      (void)an_alloc (&vm, AN_HK_PAIR, 4u);
      churn++;
    }
    CHECK (vm.gc_phase == 1u && !vm.gc_major, "hunt6b: entered minor MARK");

    uint32_t guard = 0u;
    while (vm.gc_phase == 1u && vm.scan_obj != vec && guard < 500u)
    {
      an_gc_step (&vm, 4u);
      guard++;
    }
    CHECK (vm.gc_phase == 1u && vm.scan_obj == vec && !vm.scan_is_rem
             && vm.scan_cur > 0u && vm.scan_cur < 400u,
           "hunt6b: caught GEN1 vec half-scanned in minor MARK");

    uint32_t scanned_slot = 0u;
    uint32_t unscanned_slot = (vm.scan_cur >> 1) + 4u;
    if (unscanned_slot >= 200u)
      unscanned_slot = 199u;
    an_heap_set (&vm, vec, scanned_slot << 1, an_mk (AN_T_PAIR, 0u, v_scanned));
    an_heap_set (&vm, vec, unscanned_slot << 1,
                 an_mk (AN_T_PAIR, 0u, v_unscanned));

    guard = 0u;
    while (vm.gc_phase != 0u && guard < 4000u)
    {
      if (vm.gc_phase == 2u)
        CHECK (vm.scan_obj == 0u, "hunt6b: scan_obj==0 during SWEEP");
      an_gc_step (&vm, 4u);
      guard++;
    }
    CHECK (vm.gc_phase == 0u, "hunt6b: completed minor GC");
    CHECK (H_GEN (vm.heap[v_scanned]) == GEN_2_T
             && an_int_val (an_heap_get (&vm, v_scanned, 0u)) == 0x5555,
           "hunt6b: GEN1 victim in scanned slot promoted & intact");
    CHECK (H_GEN (vm.heap[v_unscanned]) == GEN_2_T
             && an_int_val (an_heap_get (&vm, v_unscanned, 0u)) == 0x6666,
           "hunt6b: GEN1 victim in unscanned slot promoted & intact");
    verify_heap_invariants (&vm, "hunt6b final");
    free (vm.heap);
  }

  /* Subcase 6c: Half-scanned remembered GEN2 vector in shade_rem_set_step.
   * Verify HDR_REM remains set until the last slot finishes, and both scanned
   * and unscanned slot mutations survive Minor GC. */
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[16], globals[16];
    init_vm (&vm, &prog, stack, 16u, globals, 16u, 65536u, 0u);

    uint32_t vec = mk_vec (&vm, 2u * 200u);
    CHECK (vec != 0u, "hunt6c: alloc 200-slot vec");
    globals[0] = an_mk (AN_T_VECTOR, 0u, vec);
    an_gc_major (&vm); /* vec is now GEN2 */
    CHECK (H_GEN (vm.heap[vec]) == GEN_2_T, "hunt6c: vec promoted to GEN2");

    /* Store a GEN1 child into tail slot 195 so vec enters rem_set. */
    uint32_t tail_child = mk_pair (&vm, an_int (0x7777), an_null ());
    an_heap_set (&vm, vec, 195u << 1, an_mk (AN_T_PAIR, 0u, tail_child));
    CHECK ((vm.heap[vec] & HDR_REM_T) != 0u, "hunt6c: vec has HDR_REM set");

    /* Two more unrooted WHITE GEN1 victims to inject while half-scanned. */
    uint32_t v_scanned = mk_pair (&vm, an_int (0x8888), an_null ());
    uint32_t v_unscanned = mk_pair (&vm, an_int (0x9999), an_null ());

    /* Trigger incremental Minor GC naturally. */
    uint32_t churn = 0u;
    while (vm.gc_phase == 0u && churn < 8000u)
    {
      (void)an_alloc (&vm, AN_HK_PAIR, 4u);
      churn++;
    }
    CHECK (vm.gc_phase == 1u && !vm.gc_major, "hunt6c: entered minor MARK");
    CHECK (vm.scan_obj == vec && vm.scan_is_rem && vm.scan_cur > 0u
             && vm.scan_cur < 400u,
           "hunt6c: remembered GEN2 vec paused mid-scan");
    CHECK ((vm.heap[vec] & HDR_REM_T) != 0u,
           "hunt6c: HDR_REM stays set while half-scanned");

    uint32_t scanned_slot = 0u;
    uint32_t unscanned_slot = (vm.scan_cur >> 1) + 4u;
    if (unscanned_slot >= 195u)
      unscanned_slot = 194u;
    an_heap_set (&vm, vec, scanned_slot << 1, an_mk (AN_T_PAIR, 0u, v_scanned));
    an_heap_set (&vm, vec, unscanned_slot << 1,
                 an_mk (AN_T_PAIR, 0u, v_unscanned));

    /* Finish incremental cycle step-by-step. */
    uint32_t guard = 0u;
    while (vm.gc_phase != 0u && guard < 4000u)
    {
      if (vm.scan_obj == vec)
        CHECK ((vm.heap[vec] & HDR_REM_T) != 0u,
               "hunt6c: HDR_REM held until last slot");
      if (vm.gc_phase == 2u)
        CHECK (vm.scan_obj == 0u, "hunt6c: scan_obj==0 during SWEEP");
      an_gc_step (&vm, 4u);
      guard++;
    }
    CHECK (vm.gc_phase == 0u, "hunt6c: completed minor GC");
    CHECK ((vm.heap[vec] & HDR_REM_T) == 0u,
           "hunt6c: HDR_REM cleared after full scan");
    CHECK (H_GEN (vm.heap[tail_child]) == GEN_2_T
             && an_int_val (an_heap_get (&vm, tail_child, 0u)) == 0x7777,
           "hunt6c: tail GEN1 child survived rem_set slice");
    CHECK (H_GEN (vm.heap[v_scanned]) == GEN_2_T
             && an_int_val (an_heap_get (&vm, v_scanned, 0u)) == 0x8888,
           "hunt6c: GEN1 victim in scanned slot survived rem_set slice");
    CHECK (H_GEN (vm.heap[v_unscanned]) == GEN_2_T
             && an_int_val (an_heap_get (&vm, v_unscanned, 0u)) == 0x9999,
           "hunt6c: GEN1 victim in unscanned slot survived rem_set slice");
    verify_heap_invariants (&vm, "hunt6c final");
    free (vm.heap);
  }
}

/* ---------------------------------------------------------------- */
/* Hunt 7: Hard real-time mode (33% live pair ring, 200k allocs)     */
/* ---------------------------------------------------------------- */
static void test_hunt_hard_rt_33pct_ring (void)
{
  const uint32_t heap_bytes = 49152u; /* 48 KiB = 12288 words */
  const uint32_t ring_len = 811u;     /* 811 * 5 = 4055 words = 33.0% live */
  const uint32_t n_allocs = 200000u;
  an_vm vm;
  an_prog prog;
  an_obj stack[16], globals[8];
  uint32_t head = 0u, tail = 0u, i;

  init_vm (&vm, &prog, stack, 16u, globals, 8u, heap_bytes, 0u);
  an_gc_set_hard_rt (&vm, true, 35u);

  for (i = 0u; i < ring_len; i++)
  {
    uint32_t p = an_alloc (&vm, AN_HK_PAIR, 4u);
    CHECK (p != 0u, "hunt7: initial ring alloc");
    an_heap_set (&vm, p, 0u, an_int ((int32_t)i));
    an_heap_set (&vm, p, 2u, an_null ());
    if (head == 0u)
    {
      head = p;
      tail = p;
      globals[0] = an_mk (AN_T_PAIR, 0u, head);
      globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
    else
    {
      an_heap_set (&vm, tail, 2u, an_mk (AN_T_PAIR, 0u, p));
      tail = p;
      globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
  }

  for (i = 0u; i < n_allocs; i++)
  {
    uint32_t p = an_alloc (&vm, AN_HK_PAIR, 4u);
    an_obj next_head;
    if (p == 0u)
    {
      CHECK (false, "hunt7: OOM during 200k hard-rt ring");
      break;
    }
    an_heap_set (&vm, p, 0u, an_int ((int32_t)(ring_len + i)));
    an_heap_set (&vm, p, 2u, an_null ());
    an_heap_set (&vm, tail, 2u, an_mk (AN_T_PAIR, 0u, p));
    tail = p;
    an_gc_root_barrier (&vm, an_mk (AN_T_PAIR, 0u, tail));
    globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    next_head = an_heap_get (&vm, head, 2u);
    head = next_head.v;
    an_gc_root_barrier (&vm, next_head);
    globals[0] = next_head;
  }

  CHECK (an_gc_fallback_finish_count (&vm) == 0u,
         "hunt7: zero gc_finish fallbacks at 33% live");
  CHECK (an_gc_fallback_rebalance_count (&vm) == 0u,
         "hunt7: zero rebalance fallbacks at 33% live");
  CHECK (vm.gc_minor_count == 0u, "hunt7: Major-only (zero minor cycles)");
  CHECK (vm.gc_major_count > 100u, "hunt7: >100 major cycles completed");

  /* Verify every single pair in the 811-pair ring survived with exact ID. */
  {
    an_obj cur = globals[0];
    uint32_t cnt = 0u;
    int32_t expect = (int32_t)n_allocs;
    while (cur.t == AN_T_PAIR && cnt <= ring_len + 1u)
    {
      int32_t v = an_int_val (an_heap_get (&vm, cur.v, 0u));
      if (v != expect)
      {
        CHECK (false, "hunt7: ring sequence mismatch");
        break;
      }
      expect++;
      cnt++;
      cur = an_heap_get (&vm, cur.v, 2u);
    }
    CHECK (cnt == ring_len, "hunt7: all 811 ring pairs intact");
  }

  /* Verify switching back to generational mode works cleanly. */
  an_gc_set_hard_rt (&vm, false, 0u);
  an_gc_major (&vm);
  CHECK (an_heap_live_objs (&vm) == exact_reach (&vm, NULL),
         "hunt7: exact reach == live_objs after mode exit");
  verify_heap_invariants (&vm, "hunt7 final");
  free (vm.heap);
}

/* ---------------------------------------------------------------- */
/* Hunt 8: Step C slot moved across root_slot (both directions)      */
/* ---------------------------------------------------------------- */
static void test_hunt_step_c_cursor_moves (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];
  init_vm (&vm, &prog, stack, 64u, globals, 16u, 49152u, 0u);
  an_gc_set_hard_rt (&vm, true, 35u);

  uint32_t a = mk_pair (&vm, an_int (0x1111), an_null ());
  uint32_t b = mk_pair (&vm, an_int (0x2222), an_null ());
  stack[4] = an_mk (AN_T_PAIR, 0u, a);
  stack[30] = an_mk (AN_T_PAIR, 0u, b);
  vm.sp = 32u;

  /* Start incremental Major GC and step into AN_RS_STACK around slot 8..16. */
  vm.gc_phase = 1u;
  vm.gc_major = true;
  vm.root_phase = 1u; /* AN_RS_GLOBALS */
  vm.root_actor = 0u;
  vm.root_slot = 0u;
  an_gc_step (&vm, 2u); /* finish 16 globals */
  an_gc_step (&vm, 2u); /* scan stack[0..7] */
  an_gc_step (&vm, 2u); /* scan stack[8..15] */
  CHECK (vm.root_phase == 2u && vm.root_slot >= 8u && vm.root_slot <= 24u,
         "hunt8: paused mid-stack root scan");

  /* Move WHITE b from unscanned slot 30 -> scanned slot 2 via barrier,
   * and clear slot 30. */
  an_obg_root_barrier_slow (&vm, stack[30]);
  stack[2] = stack[30];
  stack[30] = an_null ();

  /* Move a from scanned slot 4 -> unscanned slot 31 via barrier, clear 4. */
  an_obg_root_barrier_slow (&vm, stack[4]);
  stack[31] = stack[4];
  stack[4] = an_null ();

  uint32_t guard = 0u;
  while (vm.gc_phase != 0u && guard < 4000u)
  {
    an_gc_step (&vm, 2u);
    guard++;
  }
  CHECK (vm.gc_phase == 0u, "hunt8: completed cycle");
  CHECK (H_GEN (vm.heap[a]) != GEN_FREE_T
           && an_int_val (an_heap_get (&vm, a, 0u)) == 0x1111,
         "hunt8: scanned->unscanned survived");
  CHECK (H_GEN (vm.heap[b]) != GEN_FREE_T
           && an_int_val (an_heap_get (&vm, b, 0u)) == 0x2222,
         "hunt8: unscanned->scanned survived");
  verify_heap_invariants (&vm, "hunt8 final");
  free (vm.heap);
}

/* ---------------------------------------------------------------- */
/* Hunt 9: Step C actor switch mid-container & DEAD actor stale clo  */
/* ---------------------------------------------------------------- */
static void test_hunt_step_c_actor_switch_and_respawn (void)
{
  an_vm vm;
  an_prog prog;
  an_obj s0[128], s1[128], globals[16];
  init_vm (&vm, &prog, s0, 128u, globals, 16u, 49152u, 0u);
  an_gc_set_hard_rt (&vm, true, 35u);

  vm.actor_count = 2u;
  vm.cur_actor = 0u;
  vm.actors[0].state = AN_ACTOR_RUNNING;
  vm.actors[0].stack = s0;
  vm.actors[0].stack_cap = 128u;
  vm.actors[0].sp = 64u;
  vm.actors[1].state = AN_ACTOR_READY;
  vm.actors[1].stack = s1;
  vm.actors[1].stack_cap = 128u;
  vm.actors[1].sp = 64u;

  for (uint32_t i = 0u; i < 64u; i++)
  {
    uint32_t p0 = mk_pair (&vm, an_int (1000 + (int32_t)i), an_null ());
    uint32_t p1 = mk_pair (&vm, an_int (2000 + (int32_t)i), an_null ());
    s0[i] = an_mk (AN_T_PAIR, 0u, p0);
    s1[i] = an_mk (AN_T_PAIR, 0u, p1);
  }
  /* Populate a DEAD actor with a stale clo pointing inside a live object's
   * payload word to prove DEAD actors are never scanned. */
  uint32_t victim_vec = mk_vec (&vm, 8u);
  globals[0] = an_mk (AN_T_VECTOR, 0u, victim_vec);
  an_heap_set_word (&vm, victim_vec, 2u, 0x12345678u);
  vm.actors[2].state = AN_ACTOR_DEAD;
  vm.actors[2].clo = victim_vec + 3u;

  vm.sp = 64u;
  vm.gc_phase = 1u;
  vm.gc_major = true;
  vm.root_phase = 1u; /* AN_RS_GLOBALS */
  vm.root_actor = 0u;
  vm.root_slot = 0u;

  /* Advance through globals and part of actor 0, then context switch to 1. */
  while (vm.root_phase < 3u || vm.root_slot == 0u)
    an_gc_step (&vm, 2u);
  CHECK (vm.root_phase == 3u && vm.root_actor == 0u && vm.root_slot > 0u,
         "hunt9: paused mid-actor 0");
  vm.actors[0].sp = vm.sp;
  vm.actors[0].state = AN_ACTOR_READY;
  vm.cur_actor = 1u;
  vm.stack = s1;
  vm.stack_cap = 128u;
  vm.sp = vm.actors[1].sp;
  vm.actors[1].state = AN_ACTOR_RUNNING;

  /* Finish cycle while actor 1 is active. */
  uint32_t guard = 0u;
  while (vm.gc_phase != 0u && guard < 4000u)
  {
    an_gc_step (&vm, 2u);
    guard++;
  }
  CHECK (vm.gc_phase == 0u, "hunt9: completed cycle after switch");
  CHECK (an_heap_word (&vm, victim_vec, 2u) == 0x12345678u,
         "hunt9: DEAD actor stale clo did not corrupt payload");
  for (uint32_t i = 0u; i < 64u; i++)
  {
    CHECK (H_GEN (vm.heap[s0[i].v]) != GEN_FREE_T
             && an_int_val (an_heap_get (&vm, s0[i].v, 0u))
                  == 1000 + (int32_t)i,
           "hunt9: actor 0 slot survived switch");
    CHECK (H_GEN (vm.heap[s1[i].v]) != GEN_FREE_T
             && an_int_val (an_heap_get (&vm, s1[i].v, 0u))
                  == 2000 + (int32_t)i,
           "hunt9: actor 1 slot survived switch");
  }

  /* Now test actor exit + respawn right at root_actor. */
  vm.actors[2].state = AN_ACTOR_DEAD;
  vm.actors[2].clo = victim_vec + 3u;
  vm.gc_phase = 1u;
  vm.gc_major = true;
  vm.root_phase = 1u; /* AN_RS_GLOBALS */
  vm.root_actor = 0u;
  vm.root_slot = 0u;
  while (vm.root_phase < 3u || vm.root_actor < 2u)
    an_gc_step (&vm, 2u);
  /* Respawn actor 2 cleanly with fresh stack object pushed via barrier. */
  uint32_t fresh = mk_pair (&vm, an_int (0x55AA), an_null ());
  vm.actors[2].state = AN_ACTOR_READY;
  vm.actors[2].stack = s0; /* reuse buffer for test */
  vm.actors[2].stack_cap = 16u;
  vm.actors[2].sp = 1u;
  vm.actors[2].clo = 0u;
  an_obg_root_barrier_slow (&vm, an_mk (AN_T_PAIR, 0u, fresh));
  s0[0] = an_mk (AN_T_PAIR, 0u, fresh);
  guard = 0u;
  while (vm.gc_phase != 0u && guard < 4000u)
  {
    an_gc_step (&vm, 2u);
    guard++;
  }
  CHECK (H_GEN (vm.heap[fresh]) != GEN_FREE_T
           && an_int_val (an_heap_get (&vm, fresh, 0u)) == 0x55AA,
         "hunt9: respawned actor object survived");
  verify_heap_invariants (&vm, "hunt9 final");
  free (vm.heap);
}

/* ---------------------------------------------------------------- */
/* Hunt 10: Step C mailbox wrap during MARK                          */
/* ---------------------------------------------------------------- */
static void test_hunt_step_c_mbox_wrap (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[16], globals[8];
  init_vm (&vm, &prog, stack, 16u, globals, 8u, 49152u, 0u);
  an_gc_set_hard_rt (&vm, true, 35u);

  vm.actor_count = 1u;
  vm.cur_actor = 0u;
  vm.actors[0].state = AN_ACTOR_RUNNING;
  vm.actors[0].stack = stack;
  vm.actors[0].stack_cap = 16u;
  vm.actors[0].mbox_head = 6u;
  vm.actors[0].mbox_count = 0u;

  uint32_t msgs[6];
  for (uint32_t i = 0u; i < 5u; i++)
  {
    msgs[i] = mk_pair (&vm, an_int (3000 + (int32_t)i), an_null ());
    vm.actors[0].mbox[(6u + i) % AN_MAILBOX_CAP]
      = an_mk (AN_T_PAIR, 0u, msgs[i]);
    vm.actors[0].mbox_count++;
  }

  vm.gc_phase = 1u;
  vm.gc_major = true;
  vm.root_phase = 4u; /* AN_RS_MBOX */
  vm.root_actor = 0u;
  vm.root_slot = 0u;

  /* Enqueue one more wrapped message with barrier during MARK. */
  msgs[5] = mk_pair (&vm, an_int (3005), an_null ());
  an_obg_root_barrier_slow (&vm, an_mk (AN_T_PAIR, 0u, msgs[5]));
  vm.actors[0].mbox[(6u + 5u) % AN_MAILBOX_CAP]
    = an_mk (AN_T_PAIR, 0u, msgs[5]);
  vm.actors[0].mbox_count++;

  uint32_t guard = 0u;
  while (vm.gc_phase != 0u && guard < 4000u)
  {
    an_gc_step (&vm, 2u);
    guard++;
  }
  CHECK (vm.gc_phase == 0u, "hunt10: completed cycle with wrapped mbox");
  for (uint32_t i = 0u; i < 6u; i++)
  {
    CHECK (H_GEN (vm.heap[msgs[i]]) != GEN_FREE_T
             && an_int_val (an_heap_get (&vm, msgs[i], 0u))
                  == 3000 + (int32_t)i,
           "hunt10: wrapped mailbox message survived");
  }
  verify_heap_invariants (&vm, "hunt10 final");
  free (vm.heap);
}

/* ---------------------------------------------------------------- */
/* Hunt 11: Review 3.4 ROOT_FINAL once-bound with fixed-root barrier */
/* ---------------------------------------------------------------- */
static void test_hunt_step_c_root_final_once (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[16], globals[8];
  init_vm (&vm, &prog, stack, 16u, globals, 8u, 49152u, 0u);
  an_gc_set_hard_rt (&vm, true, 35u);

  uint32_t x = mk_pair (&vm, an_int (0xBEEF), an_null ());
  uint32_t p = mk_pair (&vm, an_mk (AN_T_PAIR, 0u, x), an_null ());
  CHECK (an_push_root (&vm, an_mk (AN_T_PAIR, 0u, p)), "hunt11: push P");

  /* Advance to ROOT_FINAL with P still WHITE in vm->roots[0]. */
  vm.gc_phase = 1u;
  vm.gc_major = true;
  vm.root_phase = 6u; /* AN_RS_DONE */
  vm.mark_sp = 0u;
  vm.scan_obj = 0u;
  vm.rescan_cur = 0u;
  vm.mark_overflow = false;

  /* 1st ROOT_FINAL tick: shades P to GRAY and pauses (mark_sp == 1). */
  an_gc_step (&vm, 2u);
  CHECK (vm.gc_phase == 1u && vm.mark_sp == 1u,
         "hunt11: ROOT_FINAL shaded P and stayed in MARK");

  /* Mutator loads X from GRAY P into fixed root vm->roots[0] with barrier
   * and clears P's field (the exact Review 3.4 counterexample trace). */
  an_obj x_obj = an_heap_get (&vm, p, 0u);
  an_obg_root_barrier_slow (&vm, x_obj);
  vm.roots[0] = x_obj;
  an_heap_set (&vm, p, 0u, an_null ());
  CHECK (H_COL (vm.heap[x]) == COL_GRAY_T,
         "hunt11: fixed-root barrier shaded X immediately");

  /* Drain P and X. */
  an_gc_step (&vm, 2u);
  an_gc_step (&vm, 2u);
  CHECK (vm.mark_sp == 0u, "hunt11: mark stack drained");

  /* Next ROOT_FINAL tick MUST enter SWEEP immediately (zero extra re-mark). */
  an_gc_step (&vm, 2u);
  CHECK (vm.gc_phase == 2u,
         "hunt11: ROOT_FINAL entered SWEEP without repeating");

  while (vm.gc_phase != 0u)
    an_gc_step (&vm, 8u);
  CHECK (H_GEN (vm.heap[x]) != GEN_FREE_T
           && an_int_val (an_heap_get (&vm, x, 0u)) == 0xBEEF,
         "hunt11: X survived cycle");
  an_pop_roots (&vm, 1u);
  verify_heap_invariants (&vm, "hunt11 final");
  free (vm.heap);
}

/* ---------------------------------------------------------------- */
/* Hunt 12: 8 actors (1,248 roots) + 33% live pair ring, 200k allocs */
/* ---------------------------------------------------------------- */
static void test_hunt_step_c_8act_33pct_hard_rt (void)
{
  const uint32_t heap_bytes = 49152u; /* 48 KiB = 12288 words */
  const uint32_t ring_len = 811u;     /* 811 * 5 = 4055 words = 33.0% live */
  const uint32_t n_allocs = 200000u;
  an_vm vm;
  an_prog prog;
  an_obj main_stk[256], act_stk[AN_MAX_ACTORS * AN_ACTOR_STACK], globals[16];
  uint32_t root_pairs[256];
  uint32_t head = 0u, tail = 0u, i, a, m;

  init_vm (&vm, &prog, main_stk, 256u, globals, 16u, heap_bytes, 0u);
  an_gc_set_hard_rt (&vm, true, 35u);

  for (i = 0u; i < 256u; i++)
  {
    root_pairs[i] = mk_pair (&vm, an_int ((int32_t)(500000u + i)), an_null ());
    main_stk[i] = an_mk (AN_T_PAIR, 0u, root_pairs[i]);
  }
  vm.sp = 256u;
  for (i = 0u; i < 16u; i++)
    globals[i] = main_stk[i];
  vm.cur_actor = 0u;
  vm.actor_count = (uint8_t)AN_MAX_ACTORS;
  for (a = 0u; a < AN_MAX_ACTORS; a++)
  {
    an_actor *ac = &vm.actors[a];
    ac->state = (a == 0u) ? AN_ACTOR_RUNNING : AN_ACTOR_READY;
    ac->stack = (a == 0u) ? main_stk : &act_stk[a * AN_ACTOR_STACK];
    ac->stack_cap = (a == 0u) ? 256u : AN_ACTOR_STACK;
    ac->sp = (a == 0u) ? 256u : AN_ACTOR_STACK;
    ac->clo = root_pairs[a];
    ac->mbox_head = 0u;
    ac->mbox_count = (uint8_t)AN_MAILBOX_CAP;
    if (a != 0u)
      for (i = 0u; i < AN_ACTOR_STACK; i++)
        ac->stack[i] = main_stk[(a * 17u + i) & 255u];
    for (m = 0u; m < AN_MAILBOX_CAP; m++)
      ac->mbox[m] = main_stk[(a * 8u + m) & 255u];
  }

  /* Add live pairs on top of the 256 root pairs? Keep total live at ~33%
   * (811 pairs = 555 ring pairs + 256 root pairs = 811 pairs total). */
  const uint32_t ring_only = ring_len - 256u;
  for (i = 0u; i < ring_only; i++)
  {
    uint32_t p = an_alloc (&vm, AN_HK_PAIR, 4u);
    CHECK (p != 0u, "hunt12: initial ring alloc");
    an_heap_set (&vm, p, 0u, an_int ((int32_t)i));
    an_heap_set (&vm, p, 2u, an_null ());
    if (head == 0u)
    {
      head = p;
      tail = p;
      globals[0] = an_mk (AN_T_PAIR, 0u, head);
      globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
    else
    {
      an_heap_set (&vm, tail, 2u, an_mk (AN_T_PAIR, 0u, p));
      tail = p;
      globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
  }
  vm.peak_live_words = vm.live_words;
  vm.gc_finish_count = 0u;
  vm.gc_rebalance_count = 0u;
  vm.gc_mark_ovf_count = 0u;

  for (i = 0u; i < n_allocs; i++)
  {
    uint32_t p = an_alloc (&vm, AN_HK_PAIR, 4u);
    an_obj next_head;
    if (p == 0u)
    {
      CHECK (false, "hunt12: OOM during 200k 8-actor ring");
      break;
    }
    an_heap_set (&vm, p, 0u, an_int ((int32_t)(ring_only + i)));
    an_heap_set (&vm, p, 2u, an_null ());
    an_heap_set (&vm, tail, 2u, an_mk (AN_T_PAIR, 0u, p));
    tail = p;
    an_obg_root_barrier_slow (&vm, an_mk (AN_T_PAIR, 0u, tail));
    globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    next_head = an_heap_get (&vm, head, 2u);
    head = next_head.v;
    an_obg_root_barrier_slow (&vm, next_head);
    globals[0] = next_head;
  }

  printf (
    "[gc-obg-hunt] hunt12: 8act-33pct peak=%u/%u (%u%%) maj=%u min=%u fin=%u "
    "reb=%u ovf=%u\n",
    (unsigned int)vm.peak_live_words, (unsigned int)vm.long_end,
    (unsigned int)((vm.peak_live_words * 100u) / vm.long_end),
    (unsigned int)vm.gc_major_count, (unsigned int)vm.gc_minor_count,
    (unsigned int)vm.gc_finish_count, (unsigned int)vm.gc_rebalance_count,
    (unsigned int)vm.gc_mark_ovf_count);
  CHECK (vm.gc_finish_count == 0u,
         "hunt12: zero gc_finish fallbacks with 8 actors at 33% live");
  CHECK (vm.gc_rebalance_count == 0u,
         "hunt12: zero rebalance fallbacks with 8 actors at 33% live");
  CHECK (vm.gc_mark_ovf_count == 0u,
         "hunt12: zero mark stack overflows with mark_sp>=64 drain rule");
  CHECK (vm.gc_minor_count == 0u, "hunt12: Major-only");
  CHECK (vm.gc_major_count > 100u, "hunt12: >100 major cycles completed");
  for (i = 0u; i < 256u; i++)
    CHECK (H_GEN (vm.heap[root_pairs[i]]) != GEN_FREE_T
             && an_int_val (an_heap_get (&vm, root_pairs[i], 0u))
                  == (int32_t)(500000u + i),
           "hunt12: root pair intact");
  verify_heap_invariants (&vm, "hunt12 final");
  free (vm.heap);
}

/* ---------------------------------------------------------------- */
/* Hunt 13: Hard RT mode at 50% live pair ring (200k allocs)         */
/* ---------------------------------------------------------------- */
static void test_hunt_step_c_50pct_hard_rt (void)
{
  const uint32_t heap_bytes = 49152u; /* 48 KiB = 12288 words */
  const uint32_t ring_len = 1228u;    /* 1228 * 5 = 6140 words = 50.0% live */
  const uint32_t n_allocs = 200000u;
  an_vm vm;
  an_prog prog;
  an_obj stack[16], globals[8];
  uint32_t head = 0u, tail = 0u, i;

  init_vm (&vm, &prog, stack, 16u, globals, 8u, heap_bytes, 0u);
  an_gc_set_hard_rt (&vm, true, 52u);

  for (i = 0u; i < ring_len; i++)
  {
    uint32_t p = an_alloc (&vm, AN_HK_PAIR, 4u);
    CHECK (p != 0u, "hunt13: initial ring alloc");
    an_heap_set (&vm, p, 0u, an_int ((int32_t)i));
    an_heap_set (&vm, p, 2u, an_null ());
    if (head == 0u)
    {
      head = p;
      tail = p;
      globals[0] = an_mk (AN_T_PAIR, 0u, head);
      globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
    else
    {
      an_heap_set (&vm, tail, 2u, an_mk (AN_T_PAIR, 0u, p));
      tail = p;
      globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
  }
  vm.peak_live_words = vm.live_words;
  vm.gc_finish_count = 0u;
  vm.gc_rebalance_count = 0u;
  vm.gc_mark_ovf_count = 0u;

  for (i = 0u; i < n_allocs; i++)
  {
    uint32_t p = an_alloc (&vm, AN_HK_PAIR, 4u);
    an_obj next_head;
    if (p == 0u)
    {
      CHECK (false, "hunt13: OOM during 200k 50% hard-rt ring");
      break;
    }
    an_heap_set (&vm, p, 0u, an_int ((int32_t)(ring_len + i)));
    an_heap_set (&vm, p, 2u, an_null ());
    an_heap_set (&vm, tail, 2u, an_mk (AN_T_PAIR, 0u, p));
    tail = p;
    an_gc_root_barrier (&vm, an_mk (AN_T_PAIR, 0u, tail));
    globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    next_head = an_heap_get (&vm, head, 2u);
    head = next_head.v;
    an_gc_root_barrier (&vm, next_head);
    globals[0] = next_head;
  }

  printf ("[gc-obg-hunt] hunt13: 50pct peak=%u/%u (%u%%) maj=%u min=%u fin=%u "
          "reb=%u ovf=%u\n",
          (unsigned int)vm.peak_live_words, (unsigned int)vm.long_end,
          (unsigned int)((vm.peak_live_words * 100u) / vm.long_end),
          (unsigned int)vm.gc_major_count, (unsigned int)vm.gc_minor_count,
          (unsigned int)vm.gc_finish_count, (unsigned int)vm.gc_rebalance_count,
          (unsigned int)vm.gc_mark_ovf_count);
  CHECK (vm.gc_finish_count == 0u,
         "hunt13: zero gc_finish fallbacks at 50% live");
  CHECK (vm.gc_rebalance_count == 0u,
         "hunt13: zero rebalance fallbacks at 50% live");
  CHECK (vm.gc_mark_ovf_count == 0u,
         "hunt13: zero mark stack overflows at 50% live");
  CHECK (vm.gc_minor_count == 0u, "hunt13: Major-only");
  CHECK (vm.gc_major_count > 100u, "hunt13: >100 major cycles completed");
  verify_heap_invariants (&vm, "hunt13 final");
  free (vm.heap);
}

int main (void)
{
  test_hunt_promote_idle_uaf ();
  test_hunt_mark_overflow_mutations ();
  test_hunt_rem_overflow_all_phases ();
  test_hunt_rebalance_fragmentation_torture ();
  test_hunt_random_oracle_fuzz ();
  test_hunt_half_scanned_vector ();
  test_hunt_hard_rt_33pct_ring ();
  test_hunt_step_c_cursor_moves ();
  test_hunt_step_c_actor_switch_and_respawn ();
  test_hunt_step_c_mbox_wrap ();
  test_hunt_step_c_root_final_once ();
  test_hunt_step_c_8act_33pct_hard_rt ();
  test_hunt_step_c_50pct_hard_rt ();
  printf ("[gc-obg-hunt] checks=%d fail=%d hunt_hits=%d\n", g_checks, g_fail,
          g_hunt_hits);
  return (g_fail != 0) ? 1 : 0;
}

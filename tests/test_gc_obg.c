/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2026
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
 * Fine-grained test suite & pause-latency benchmark for OBG-NG GC:
 *   1. Exact zero-leak DFS invariant across 100k mixed allocations, cycles,
 *      cross-generation mutations, large blocks, and permanent objects.
 *   2. Incremental tri-color & generational write-barrier torture tests.
 *   3. Cross-class emergency rebalance on a tight 4 KB MCU heap.
 *   4. Invocation scratch region (Route B): scalar 0-copy/0-GC reset,
 *      escaping nested/shared/cyclic graph promotion, mid-invocation global
 *      escape promotion, and fail-closed OOM + peak watermark telemetry.
 *   5. Optional --bench mode: P50 / P99 / P99.9 / Max single-alloc and
 *      per-event latency comparison.
 */
#define _POSIX_C_SOURCE 200809L
#include "../core/an_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int g_checks = 0;
static int g_fail = 0;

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

/* Independent exact reachability DFS over the LONG heap to verify zero leaks.
 */
static uint32_t exact_reachable_long (const an_vm *vm)
{
  uint8_t *vis = calloc (vm->long_end, 1u);
  uint32_t *stk = malloc (vm->long_end * sizeof (uint32_t));
  uint32_t sp = 0u, count = 0u, i;

  if (!vis || !stk)
    abort ();

  /* Seed from VM roots: stack, globals, tmp roots, clo, plus PERM objects. */
  for (i = 0u; i < vm->sp && i < vm->stack_cap; i++)
  {
    an_obj o = vm->stack[i];
    if ((an_is_heap_type (o.t) || (o.t == AN_T_FRAME2 && o.v != 0u)) && o.v > 0u
        && o.v < vm->long_end && !vis[o.v])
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
      if ((an_is_heap_type (o.t) || (o.t == AN_T_FRAME2 && o.v != 0u))
          && o.v > 0u && o.v < vm->long_end && !vis[o.v])
      {
        vis[o.v] = 1u;
        stk[sp++] = o.v;
      }
    }
  }
  for (i = 0u; i < vm->nroots && i < AN_TMP_ROOTS; i++)
  {
    an_obj o = vm->roots[i];
    if ((an_is_heap_type (o.t) || (o.t == AN_T_FRAME2 && o.v != 0u)) && o.v > 0u
        && o.v < vm->long_end && !vis[o.v])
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

  /* Walk every PERM object too (explicitly pinned by caller). */
  {
    uint32_t r = 1u;
    while (r < vm->bump_cur)
    {
      uint32_t h = vm->heap[r];
      uint32_t sz = h & AN_MAX_OBJ_WORDS;
      uint32_t gen = (h >> (AN_HDR_SIZE_BITS + 6u)) & 0x3u;
      if (gen == 3u && !vis[r])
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
    uint32_t sz = h & AN_MAX_OBJ_WORDS;
    uint32_t kind = (h >> (AN_HDR_SIZE_BITS + 3u)) & 0x7u;
    count++;
    if (kind == AN_HK_PAIR || kind == AN_HK_VECTOR)
    {
      for (uint32_t w = 0u; w + 2u <= sz; w += 2u)
      {
        an_obj c = an_heap_get (vm, r, w);
        if ((an_is_heap_type (c.t) || (c.t == AN_T_FRAME2 && c.v != 0u))
            && c.v > 0u && c.v < vm->long_end && !vis[c.v])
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
        an_obj c = an_heap_get (vm, r, AN_CLO_W_ENV + 2u * e);
        if ((an_is_heap_type (c.t) || (c.t == AN_T_FRAME2 && c.v != 0u))
            && c.v > 0u && c.v < vm->long_end && !vis[c.v])
        {
          vis[c.v] = 1u;
          stk[sp++] = c.v;
        }
      }
    }
  }

  free (vis);
  free (stk);
  return count;
}

static void init_test_vm (an_vm *vm, an_prog *prog, an_obj *stack,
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
         "an_heap_init_ex succeeded");
}

static uint32_t make_pair (an_vm *vm, an_obj a, an_obj d)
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

/* 1. Exact zero-leak DFS invariant: cycles, GEN2 death, large blocks, PERM. */
static void test_zero_leak_invariant (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[32], globals[16];
  init_test_vm (&vm, &prog, stack, 32u, globals, 16u, 128u * 1024u, 0u);

  /* Pin one PERM object (never reclaimed). */
  uint32_t perm = make_pair (&vm, an_int (999), an_null ());
  CHECK (perm != 0u, "perm pair allocated");
  an_heap_mark_perm (&vm, perm);

  /* Build a 200-node persistent chain in globals[0]. */
  an_obj chain = an_null ();
  for (int i = 0; i < 200; i++)
  {
    uint32_t r = make_pair (&vm, an_int (i), chain);
    CHECK (r != 0u, "chain pair allocated");
    chain = an_mk (AN_T_PAIR, 0u, r);
  }
  globals[0] = chain;

  /* Promote chain to GEN2 via minor GC, then create & drop cyclic GEN2 garbage.
   */
  an_gc_minor (&vm);
  for (int round = 0; round < 50; round++)
  {
    /* Cyclic pair A <-> B promoted to GEN2, then dropped. */
    uint32_t a = make_pair (&vm, an_int (round), an_null ());
    uint32_t b = make_pair (&vm, an_mk (AN_T_PAIR, 0u, a), an_null ());
    an_heap_set (&vm, a, 2u, an_mk (AN_T_PAIR, 0u, b));
    globals[1] = an_mk (AN_T_PAIR, 0u, a);
    an_gc_minor (&vm); /* promotes A & B to GEN2 */
    globals[1] = an_null ();

    /* Churn mixed sizes including large cls 7 (> 256 words). */
    for (int k = 0; k < 400; k++)
    {
      uint32_t w = (k % 50 == 0) ? 300u : (uint32_t)(4u << (k % 5));
      uint32_t kind = (k % 3 == 0) ? AN_HK_PAIR : AN_HK_VECTOR;
      if (kind == AN_HK_PAIR)
        w = 4u;
      uint32_t tmp = an_alloc (&vm, kind, w);
      CHECK (tmp != 0u, "mixed churn alloc ok");
    }
  }

  /* After Major GC, live_objs MUST equal exact DFS reachable count (200 + 1
   * perm). */
  an_gc_major (&vm);
  uint32_t reach = exact_reachable_long (&vm);
  CHECK (reach == 201u, "exact DFS reachable == 200 chain + 1 perm");
  CHECK (an_heap_live_objs (&vm) == reach,
         "zero-leak invariant: live_objs == exact DFS reachable");
  CHECK (an_int_val (an_heap_get (&vm, perm, 0u)) == 999, "perm intact");

  /* Drop chain too: only PERM survives. */
  globals[0] = an_null ();
  an_gc_major (&vm);
  CHECK (an_heap_live_objs (&vm) == 1u,
         "dropping chain leaves only 1 perm obj");
  CHECK (exact_reachable_long (&vm) == 1u, "exact DFS confirms 1 perm obj");

  free (vm.heap);
}

/* 2. Incremental tri-color + generational write-barrier torture test. */
static void test_write_barriers (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[32], globals[16];
  init_test_vm (&vm, &prog, stack, 32u, globals, 16u, 64u * 1024u, 0u);

  /* (a) Generational barrier: GEN2 parent -> GEN1 child with no other root. */
  uint32_t old_p = make_pair (&vm, an_int (10), an_null ());
  globals[0] = an_mk (AN_T_PAIR, 0u, old_p);
  an_gc_minor (&vm); /* old_p is now GEN2 */
  uint32_t young_c = make_pair (&vm, an_int (777), an_null ());
  an_heap_set (&vm, old_p, 2u, an_mk (AN_T_PAIR, 0u, young_c));
  /* young_c has NO stack/global root — reachable ONLY through GEN2 old_p! */
  an_gc_minor (&vm);
  an_obj got = an_heap_get (&vm, old_p, 2u);
  CHECK (got.t == AN_T_PAIR && got.v == young_c,
         "GEN2->GEN1 child survived Minor GC via rem_set");
  CHECK (an_int_val (an_heap_get (&vm, got.v, 0u)) == 777,
         "GEN2->GEN1 child payload intact");

  /* (b) Incremental tri-color barrier: mutate BLACK -> WHITE mid-MARK. */
  uint32_t black_p = make_pair (&vm, an_int (1), an_null ());
  uint32_t white_c = make_pair (&vm, an_int (2026), an_null ());
  globals[1] = an_mk (AN_T_PAIR, 0u, black_p);
  /* Hold white_c inside a temporary pair in globals[2] so it starts reachable.
   */
  uint32_t holder = make_pair (&vm, an_mk (AN_T_PAIR, 0u, white_c), an_null ());
  globals[2] = an_mk (AN_T_PAIR, 0u, holder);
  an_gc_major (&vm); /* ensure all GEN2 clean */

  /* Allocate garbage to trigger incremental cycle, step until MARK active. */
  for (int i = 0; i < 200 && vm.gc_phase == 0u; i++)
    (void)an_alloc (&vm, AN_HK_PAIR, 4u);
  if (vm.gc_phase == 0u)
    an_gc_step (&vm, 1u);

  /* Run a fresh incremental major cycle via tiny allocs and mid-mark mutate. */
  globals[2] = an_null (); /* drop holder before re-attaching white_c */
  uint32_t fresh = make_pair (&vm, an_int (4242), an_null ());
  an_heap_set (&vm, black_p, 2u, an_mk (AN_T_PAIR, 0u, fresh));
  /* Step until GC finishes completely. */
  for (int i = 0; i < 500; i++)
    an_gc_step (&vm, 2u);
  an_gc_major (&vm);
  an_obj check_fresh = an_heap_get (&vm, black_p, 2u);
  CHECK (check_fresh.t == AN_T_PAIR
           && an_int_val (an_heap_get (&vm, check_fresh.v, 0u)) == 4242,
         "incremental write barrier preserved freshly linked child");
  CHECK (an_heap_live_objs (&vm) == exact_reachable_long (&vm),
         "post-barrier live_objs == exact DFS");

  free (vm.heap);
}

/* 3. Cross-class emergency rebalance on tight 4 KB MCU heap. */
static void test_tight_mcu_rebalance (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[16], globals[8];
  init_test_vm (&vm, &prog, stack, 16u, globals, 8u, 4096u, 0u);

  /* Fill nearly all of the 4 KB heap with cls 0 pairs, then drop them. */
  an_obj lst = an_null ();
  for (int i = 0; i < 160; i++)
  {
    uint32_t r = make_pair (&vm, an_int (i), lst);
    if (r == 0u)
      break;
    lst = an_mk (AN_T_PAIR, 0u, r);
  }
  globals[0] = lst;
  an_gc_major (&vm);
  globals[0] = an_null ();

  /* Now request larger cls 3 vectors (32 words = 132 B each): must rebalance!
   */
  uint32_t vec = an_alloc (&vm, AN_HK_VECTOR, 30u);
  CHECK (vec != 0u,
         "tight 4KB heap rebalanced idle cls 0 pairs into cls 3 vec");
  globals[0] = an_mk (AN_T_VECTOR, 15u, vec);
  an_gc_major (&vm);
  CHECK (an_heap_live_objs (&vm) == 1u, "only rebalanced vector remains live");
  CHECK (exact_reachable_long (&vm) == 1u, "exact DFS confirms 1 live vector");

  free (vm.heap);
}

/* 4. Invocation scratch region: 0-GC scalar, escape promotion, OOM fail-closed.
 */
static void test_scratch_region (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[32], globals[16];
  init_test_vm (&vm, &prog, stack, 32u, globals, 16u, 32u * 1024u, 4096u);

  uint32_t gc0 = vm.gc_count;

  /* (a) 1,000 invocations returning scalar -> ZERO GC, O(1) reset. */
  for (int inv = 0; inv < 1000; inv++)
  {
    an_scratch_begin (&vm);
    an_obj tmp = an_null ();
    for (int k = 0; k < 40; k++)
    {
      uint32_t r = make_pair (&vm, an_int (k), tmp);
      CHECK (r >= vm.long_end && r < vm.heap_words, "alloc landed in scratch");
      tmp = an_mk (AN_T_PAIR, 0u, r);
    }
    an_obj ret = an_int (inv);
    CHECK (an_scratch_end (&vm, &ret) == AN_OK, "scalar scratch_end ok");
    CHECK (an_int_val (ret) == inv, "scalar return unchanged");
    CHECK (vm.scratch_top == vm.long_end, "scratch reset to long_end");
  }
  CHECK (vm.gc_count == gc0, "1000 scratch invocations caused ZERO GC cycles");
  CHECK (vm.scratch_peak_words == 40u * 5u, "scratch_peak_words exact (200w)");

  /* (b) Escaping nested + shared + cyclic scratch graph via an_scratch_end. */
  an_scratch_begin (&vm);
  uint32_t shared = make_pair (&vm, an_int (1234), an_null ());
  uint32_t cyc = make_pair (&vm, an_mk (AN_T_PAIR, 0u, shared), an_null ());
  an_heap_set (&vm, cyc, 2u, an_mk (AN_T_PAIR, 0u, cyc)); /* self-cycle */
  uint32_t root = make_pair (&vm, an_mk (AN_T_PAIR, 0u, shared),
                             an_mk (AN_T_PAIR, 0u, cyc));
  an_obj ret = an_mk (AN_T_PAIR, 0u, root);
  CHECK (an_scratch_end (&vm, &ret) == AN_OK, "cyclic scratch escape promoted");
  /* Poison scratch memory to prove zero dangling pointers remain! */
  for (uint32_t p = vm.long_end; p < vm.heap_words; p++)
    vm.heap[p] = 0xDEADBEEFu;

  CHECK (ret.t == AN_T_PAIR && ret.v > 0u && ret.v < vm.long_end,
         "promoted root lives in LONG heap");
  an_obj r_car = an_heap_get (&vm, ret.v, 0u);
  an_obj r_cdr = an_heap_get (&vm, ret.v, 2u);
  CHECK (r_car.v < vm.long_end && r_cdr.v < vm.long_end,
         "promoted children live in LONG heap");
  CHECK (an_int_val (an_heap_get (&vm, r_car.v, 0u)) == 1234,
         "shared leaf value preserved");
  CHECK (an_heap_get (&vm, r_cdr.v, 0u).v == r_car.v,
         "sharing identity preserved across promotion");
  CHECK (an_heap_get (&vm, r_cdr.v, 2u).v == r_cdr.v,
         "self-cycle preserved across promotion");
  globals[0] = ret;

  /* (c) Mid-invocation escape via an_heap_set into a LONG parent. */
  uint32_t long_box = make_pair (&vm, an_null (), an_null ());
  globals[1] = an_mk (AN_T_PAIR, 0u, long_box);
  an_scratch_begin (&vm);
  uint32_t s_node = make_pair (&vm, an_int (8888), an_null ());
  CHECK (s_node >= vm.long_end, "s_node allocated in scratch");
  an_heap_set (&vm, long_box, 0u, an_mk (AN_T_PAIR, 0u, s_node));
  /* Original s_node in scratch must still be readable before scratch_end! */
  CHECK (an_int_val (an_heap_get (&vm, s_node, 0u)) == 8888,
         "original scratch node still valid mid-invocation");
  an_obj dummy = an_int (0);
  CHECK (an_scratch_end (&vm, &dummy) == AN_OK, "scratch_end after write ok");
  for (uint32_t p = vm.long_end; p < vm.heap_words; p++)
    vm.heap[p] = 0xCAFEBABEu;
  an_obj escaped = an_heap_get (&vm, long_box, 0u);
  CHECK (escaped.v < vm.long_end
           && an_int_val (an_heap_get (&vm, escaped.v, 0u)) == 8888,
         "mid-invocation escaped node intact in LONG heap after poison");

  /* (d) Fail-closed on scratch OOM (no long-heap GC triggered). */
  uint32_t gc_before_oom = vm.gc_count;
  an_scratch_begin (&vm);
  uint32_t ok_cnt = 0u;
  while (an_alloc (&vm, AN_HK_PAIR, 4u) != 0u)
    ok_cnt++;
  CHECK (ok_cnt > 0u && vm.scratch_oom_count == 1u,
         "scratch OOM failed closed and incremented scratch_oom_count");
  CHECK (vm.gc_count == gc_before_oom,
         "scratch OOM did NOT trigger long-heap GC");
  CHECK (an_scratch_end (&vm, NULL) == AN_OK, "scratch_end after OOM ok");

  /* Final zero-leak check across everything promoted into LONG heap. */
  an_gc_major (&vm);
  CHECK (an_heap_live_objs (&vm) == exact_reachable_long (&vm),
         "post-scratch live_objs == exact DFS");

  free (vm.heap);
}

/* 5. Latency benchmark (--bench): apples-to-apples vs mark-sweep baseline. */
static uint64_t now_ns (void)
{
  struct timespec ts;
  clock_gettime (CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int cmp_u64 (const void *a, const void *b)
{
  uint64_t x = *(const uint64_t *)a;
  uint64_t y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

static void report_lat (const char *name, uint64_t *lat, size_t n,
                        uint64_t total_ns, uint32_t gcm, uint32_t gcM)
{
  qsort (lat, n, sizeof (uint64_t), cmp_u64);
  printf ("%-32s n=%zu min=%u maj=%u total=%.2f ms | P50=%.2f us  P99=%.2f us  "
          "P99.9=%.2f us  Max=%.2f us\n",
          name, n, gcm, gcM, (double)total_ns / 1e6,
          (double)lat[(n * 50) / 100] / 1e3, (double)lat[(n * 99) / 100] / 1e3,
          (double)lat[(n * 999) / 1000] / 1e3, (double)lat[n - 1] / 1e3);
}

static uint32_t build_live_list (an_vm *vm, uint32_t n)
{
  an_obj head = an_null ();
  for (uint32_t i = 0u; i < n; i++)
  {
    uint32_t r = make_pair (vm, an_int ((int32_t)i), head);
    if (r == 0u)
      return 0u;
    head = an_mk (AN_T_PAIR, 0u, r);
  }
  return head.v;
}

static void run_bench (void)
{
  /* W1: 256 KB single OBG heap, 1500 live pairs, 100k mixed temp allocs */
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[64], globals[16];
    const size_t N = 100000;
    uint64_t *lat = malloc (N * sizeof (uint64_t));
    init_test_vm (&vm, &prog, stack, 64u, globals, 16u, 256u * 1024u, 0u);
    globals[0] = an_mk (AN_T_PAIR, 0u, build_live_list (&vm, 1500u));
    an_gc_major (&vm); /* steady state: persistent tree already in GEN2 */

    uint32_t m0 = vm.gc_minor_count, M0 = vm.gc_major_count;
    uint64_t t_all0 = now_ns ();
    for (size_t i = 0; i < N; i++)
    {
      uint32_t kind = AN_HK_PAIR, w = 4u;
      uint32_t m = (uint32_t)(i % 20u);
      if (m >= 14u && m < 17u)
      {
        kind = AN_HK_VECTOR;
        w = 8u;
      }
      else if (m >= 17u)
      {
        kind = AN_HK_BYTES;
        w = 16u;
      }
      uint64_t t0 = now_ns ();
      uint32_t r = an_alloc (&vm, kind, w);
      uint64_t t1 = now_ns ();
      if (r == 0u)
      {
        fprintf (stderr, "W1 OOM at %zu\n", i);
        exit (2);
      }
      lat[i] = t1 - t0;
    }
    uint64_t t_all1 = now_ns ();
    report_lat ("W1-obg-256KB-100k-allocs", lat, N, t_all1 - t_all0,
                vm.gc_minor_count - m0, vm.gc_major_count - M0);
    free (vm.heap);
    free (lat);
  }

  /* W2a: 1 MB single OBG heap (no scratch), 4000 live pairs, 2000 events x 40
   */
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[64], globals[16];
    const size_t INV = 2000;
    uint64_t *lat = malloc (INV * sizeof (uint64_t));
    init_test_vm (&vm, &prog, stack, 64u, globals, 16u, 1024u * 1024u, 0u);
    globals[0] = an_mk (AN_T_PAIR, 0u, build_live_list (&vm, 4000u));
    an_gc_major (&vm);

    uint32_t m0 = vm.gc_minor_count, M0 = vm.gc_major_count;
    uint64_t t_all0 = now_ns ();
    for (size_t inv = 0; inv < INV; inv++)
    {
      uint64_t t0 = now_ns ();
      an_obj tmp = an_null ();
      for (int k = 0; k < 40; k++)
      {
        uint32_t r = an_alloc (&vm, AN_HK_PAIR, 4u);
        an_heap_set (&vm, r, 0u, an_int (k));
        an_heap_set (&vm, r, 2u, tmp);
        tmp = an_mk (AN_T_PAIR, 0u, r);
      }
      uint64_t t1 = now_ns ();
      lat[inv] = t1 - t0;
    }
    uint64_t t_all1 = now_ns ();
    report_lat ("W2a-obg-1MB-2000-events", lat, INV, t_all1 - t_all0,
                vm.gc_minor_count - m0, vm.gc_major_count - M0);
    free (vm.heap);
    free (lat);
  }

  /* W2b: 1 MB OBG + 64 KB scratch region, 4000 live pairs, 2000 events x 40 */
  {
    an_vm vm;
    an_prog prog;
    an_obj stack[64], globals[16];
    const size_t INV = 2000;
    uint64_t *lat = malloc (INV * sizeof (uint64_t));
    init_test_vm (&vm, &prog, stack, 64u, globals, 16u, 1024u * 1024u,
                  64u * 1024u);
    globals[0] = an_mk (AN_T_PAIR, 0u, build_live_list (&vm, 4000u));
    an_gc_major (&vm);

    uint32_t m0 = vm.gc_minor_count, M0 = vm.gc_major_count;
    uint64_t t_all0 = now_ns ();
    for (size_t inv = 0; inv < INV; inv++)
    {
      uint64_t t0 = now_ns ();
      an_scratch_begin (&vm);
      an_obj tmp = an_null ();
      for (int k = 0; k < 40; k++)
      {
        uint32_t r = an_alloc (&vm, AN_HK_PAIR, 4u);
        an_heap_set (&vm, r, 0u, an_int (k));
        an_heap_set (&vm, r, 2u, tmp);
        tmp = an_mk (AN_T_PAIR, 0u, r);
      }
      an_obj verdict = an_int (0);
      (void)an_scratch_end (&vm, &verdict);
      uint64_t t1 = now_ns ();
      lat[inv] = t1 - t0;
    }
    uint64_t t_all1 = now_ns ();
    report_lat ("W2b-obg+scratch-2000-events", lat, INV, t_all1 - t_all0,
                vm.gc_minor_count - m0, vm.gc_major_count - M0);
    free (vm.heap);
    free (lat);
  }
}

static void test_sweep_gen1_promotion_barrier (void)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[64], g[16];
  uint32_t P = 0u, C = 0u;
  int linked = 0, alive_ok = 1;

  memset (&vm, 0, sizeof (vm));
  memset (&prog, 0, sizeof (prog));
  prog.nglobals = 16u;
  vm.prog = &prog;
  vm.stack = stack;
  vm.stack_cap = 64u;
  vm.globals = g;
  for (int i = 0; i < 16; i++)
    g[i] = an_null ();

  CHECK (an_heap_init (&vm, 64u * 1024u) == AN_OK, "sweep-barrier: heap init");
  for (long i = 0; i < 400000; i++)
  {
    uint32_t r = an_alloc (&vm, AN_HK_PAIR, 4u);
    CHECK (r != 0u, "sweep-barrier: alloc ok");
    if (r == 0u)
      break;
    an_heap_set (&vm, r, 0u, an_int (7));
    an_heap_set (&vm, r, 2u, an_null ());
    if (linked)
    {
      an_obj c = an_heap_get (&vm, P, 2u);
      an_obj v = an_heap_get (&vm, c.v, 0u);
      if (r == C || v.v != 424242u)
      {
        alive_ok = 0;
        break;
      }
      continue;
    }
    if (vm.gc_phase == 0u && (i % 40) == 0)
    {
      P = r;
      g[0] = an_mk (AN_T_PAIR, 0u, P);
    }
    else if (vm.gc_phase == 2u && P > vm.sweep_cur && P < vm.sweep_end
             && r < vm.sweep_cur)
    {
      C = r;
      an_heap_set (&vm, C, 0u, an_int (424242));
      an_heap_set (&vm, P, 2u, an_mk (AN_T_PAIR, 0u, C));
      linked = 1;
    }
  }
  CHECK (linked == 1, "sweep-barrier: triggered GEN1->GEN1 link during SWEEP");
  CHECK (alive_ok == 1,
         "sweep-barrier: live child C not reclaimed after parent promotion");
  free (vm.heap);
}

static void test_major_sweep_remset_overflow (void)
{
  enum
  {
    N = 300
  };
  an_vm vm;
  an_prog prog;
  an_obj stack[64], g[16];
  an_obj head = an_null ();
  uint32_t par[N], kid[N];
  int done = 0, reused = 0;
  long k = 0;

  memset (&vm, 0, sizeof (vm));
  memset (&prog, 0, sizeof (prog));
  prog.nglobals = 16u;
  vm.prog = &prog;
  vm.stack = stack;
  vm.stack_cap = 64u;
  vm.globals = g;
  for (int i = 0; i < 16; i++)
    g[i] = an_null ();

  CHECK (an_heap_init (&vm, 256u * 1024u) == AN_OK,
         "remset-overflow: heap init");
  for (int i = 0; i < N; i++)
  {
    an_push_root (&vm, head);
    uint32_t r = an_alloc (&vm, AN_HK_VECTOR, 8u);
    an_pop_roots (&vm, 1u);
    par[i] = r;
    an_heap_set (&vm, r, 0u, head);
    an_heap_set (&vm, r, 2u, an_null ());
    an_heap_set (&vm, r, 4u, an_null ());
    an_heap_set (&vm, r, 6u, an_null ());
    head = an_mk (AN_T_VECTOR, 0u, r);
  }
  g[0] = head;
  an_gc (&vm);
  an_gc (&vm);

  while (!(vm.gc_phase == 2u && vm.gc_major && vm.sweep_cur > par[N - 1] + 9u)
         && k++ < 4000000)
    (void)an_alloc (&vm, AN_HK_PAIR, 4u);

  for (int i = 0; i < N; i++)
  {
    uint32_t c = an_alloc (&vm, AN_HK_PAIR, 4u);
    if (vm.gc_phase != 2u)
      break;
    an_heap_set (&vm, c, 0u, an_int (424242));
    an_heap_set (&vm, par[i], 2u, an_mk (AN_T_PAIR, 0u, c));
    kid[done++] = c;
  }
  CHECK (done > 128 && vm.rem_overflow,
         "remset-overflow: triggered overflow during major sweep");

  for (int i = 0; i < 40000 && !reused; i++)
  {
    uint32_t r = an_alloc (&vm, AN_HK_PAIR, 4u);
    an_heap_set (&vm, r, 0u, an_int (7));
    for (int j = 0; j < done; j++)
    {
      if (kid[j] == r)
      {
        reused = 1;
        break;
      }
    }
  }
  CHECK (reused == 0,
         "remset-overflow: no live child reclaimed after major sweep overflow");
  free (vm.heap);
}

static uint32_t test_hdr_gen (const an_vm *vm, uint32_t ref)
{
  return (vm->heap[ref] >> (AN_HDR_SIZE_BITS + 6u)) & 0x3u;
}

static uint32_t test_hdr_col (const an_vm *vm, uint32_t ref)
{
  return (vm->heap[ref] >> (AN_HDR_SIZE_BITS + 8u)) & 0x3u;
}

/* OBG-1: promoting a scratch node pointing at a WHITE long-heap child during
 * active MARK must shade that child so it survives the cycle. */
static void test_obg_scratch_promote_during_mark (void)
{
  an_vm vm;
  an_obj g[2] = {an_null (), an_null ()};
  an_prog prog;
  uint32_t root_parent, target, sc;
  an_obj out;
  an_status st;

  memset (&vm, 0, sizeof (vm));
  memset (&prog, 0, sizeof (prog));
  prog.nglobals = 2u;
  vm.prog = &prog;
  vm.globals = g;
  CHECK (an_heap_init_ex (&vm, 16384u, 2048u) == AN_OK, "obg1: heap init");

  root_parent = an_alloc (&vm, AN_HK_PAIR, 4u);
  target = an_alloc (&vm, AN_HK_PAIR, 4u);
  an_heap_set (&vm, target, 0u, an_int (777111));
  g[0] = an_mk (AN_T_PAIR, 0u, root_parent);

  /* Hold target temporarily on globals to survive gc_start, then drop it. */
  g[1] = an_mk (AN_T_PAIR, 0u, target);
  vm.gc_phase = 1u; /* AN_GC_MARK */
  vm.gc_major = false;
  /* Ensure target is WHITE and root_parent is BLACK. */
  vm.heap[target] &= ~(0x3u << (AN_HDR_SIZE_BITS + 8u));
  vm.heap[root_parent]
    = (vm.heap[root_parent] & ~(0x3u << (AN_HDR_SIZE_BITS + 8u)))
      | (2u << (AN_HDR_SIZE_BITS + 8u));
  g[1] = an_null ();

  an_scratch_begin (&vm);
  sc = an_alloc (&vm, AN_HK_PAIR, 4u);
  an_heap_set (&vm, sc, 0u, an_mk (AN_T_PAIR, 0u, target));
  an_heap_set (&vm, root_parent, 0u, an_mk (AN_T_PAIR, 0u, sc));
  out = an_null ();
  st = an_scratch_end (&vm, &out);
  CHECK (st == AN_OK, "obg1: scratch_end ok");
  CHECK (test_hdr_col (&vm, target) != 0u,
         "obg1: target shaded during scratch promotion in MARK");
  an_gc_major (&vm);
  CHECK (test_hdr_gen (&vm, target) != 0u
           && an_int_val (an_heap_get (&vm, target, 0u)) == 777111,
         "obg1: target survives major GC");
  free (vm.heap);
}

/* OBG-2: an_heap_mark_perm on a GEN1 parent holding a GEN1 child must record
 * the parent in rem_set so Minor GC preserves the child. */
static void test_obg_mark_perm_gen1_child (void)
{
  an_vm vm;
  an_obj g[1] = {an_null ()};
  an_prog prog;
  uint32_t parent, child;

  memset (&vm, 0, sizeof (vm));
  memset (&prog, 0, sizeof (prog));
  prog.nglobals = 1u;
  vm.prog = &prog;
  vm.globals = g;
  CHECK (an_heap_init_ex (&vm, 16384u, 0u) == AN_OK, "obg2: heap init");

  parent = an_alloc (&vm, AN_HK_PAIR, 4u);
  child = an_alloc (&vm, AN_HK_PAIR, 4u);
  an_heap_set (&vm, child, 0u, an_int (888222));
  an_heap_set (&vm, parent, 0u, an_mk (AN_T_PAIR, 0u, child));
  g[0] = an_mk (AN_T_PAIR, 0u, parent);

  an_heap_mark_perm (&vm, parent);
  CHECK (test_hdr_gen (&vm, parent) == 3u, "obg2: parent promoted to PERM");
  an_gc_minor (&vm);
  CHECK (test_hdr_gen (&vm, child) != 0u
           && an_int_val (an_heap_get (&vm, child, 0u)) == 888222,
         "obg2: GEN1 child of newly PERM parent survives minor GC");
  free (vm.heap);
}

/* OBG-3: an_heap_set_word(AN_CLO_W_SCLO) must run write barriers during SWEEP
 * so a GEN1 static-link closure survives the next Minor GC. */
static void test_obg_closure_sclo_barrier (void)
{
  an_vm vm;
  an_obj g[1] = {an_null ()};
  an_prog prog;
  uint32_t clo, sclo;

  memset (&vm, 0, sizeof (vm));
  memset (&prog, 0, sizeof (prog));
  prog.nglobals = 1u;
  vm.prog = &prog;
  vm.globals = g;
  CHECK (an_heap_init_ex (&vm, 16384u, 0u) == AN_OK, "obg3: heap init");

  clo = an_alloc (&vm, AN_HK_CLOSURE, 6u);
  g[0] = an_mk (AN_T_CLOSURE, 0u, clo);

  /* Promote clo to GEN2, allocate GEN1 sclo, and simulate SWEEP with clo ahead
   * of sweep_cur. */
  an_gc_major (&vm);
  sclo = an_alloc (&vm, AN_HK_CLOSURE, 6u);
  an_heap_set_word (&vm, sclo, 0u, 0u);
  an_heap_set_word (&vm, sclo, 1u, 12345u);
  vm.gc_phase = 2u; /* AN_GC_SWEEP */
  vm.sweep_cur = 1u;
  vm.sweep_end = vm.bump_cur;
  an_heap_set_word (&vm, clo, AN_CLO_W_SCLO, sclo);
  vm.gc_phase = 0u;

  an_gc_minor (&vm);
  CHECK (test_hdr_gen (&vm, sclo) != 0u
           && an_heap_word (&vm, sclo, 1u) == 12345u,
         "obg3: sclo linked via an_heap_set_word survives minor GC");
  free (vm.heap);
}

/* OBG-4: nested an_scratch_begin must be a safe no-op and never reset
 * scratch_top while outer scratch objects are live. */
static void test_obg_scratch_begin_reentrant (void)
{
  an_vm vm;
  uint32_t r1, saved_top;
  an_obj ret = an_int (0);

  memset (&vm, 0, sizeof (vm));
  CHECK (an_heap_init_ex (&vm, 8192u, 2048u) == AN_OK, "obg4: heap init");

  an_scratch_begin (&vm);
  r1 = an_alloc (&vm, AN_HK_PAIR, 4u);
  CHECK (r1 >= vm.long_end, "obg4: allocated in scratch");
  saved_top = vm.scratch_top;
  an_scratch_begin (&vm);
  CHECK (vm.scratch_top == saved_top,
         "obg4: re-entrant scratch_begin preserves scratch_top");
  CHECK (an_scratch_end (&vm, &ret) == AN_OK, "obg4: scratch_end ok");
  CHECK (!vm.scratch_active && vm.scratch_top == vm.long_end,
         "obg4: scratch reset on end");
  free (vm.heap);
}

int main (int argc, char **argv)
{
  test_zero_leak_invariant ();
  test_write_barriers ();
  test_tight_mcu_rebalance ();
  test_scratch_region ();
  test_sweep_gen1_promotion_barrier ();
  test_major_sweep_remset_overflow ();
  test_obg_scratch_promote_during_mark ();
  test_obg_mark_perm_gen1_child ();
  test_obg_closure_sclo_barrier ();
  test_obg_scratch_begin_reentrant ();
  printf ("[gc-obg] checks=%d fail=%d\n", g_checks, g_fail);
  if (g_fail != 0)
    return 1;
  if (argc > 1 && strcmp (argv[1], "--bench") == 0)
    run_bench ();
  return 0;
}

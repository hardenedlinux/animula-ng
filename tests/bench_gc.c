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
 * Apples-to-apples GC pause-latency and throughput benchmark.
 * Compiled identically for both default mark-sweep (GC=mas) and experimental
 * OBG-NG (GC=obg / -DAN_GC_OBG).
 *
 * Workloads:
 *   W1 (MCU 64 KB)   :   500 live pairs, 100k mixed temp allocs
 *   W2 (256 KB)      :  2000 live pairs, 100k mixed temp allocs
 *   W3 (1 MB large)  : 20000 live pairs, 100k mixed temp allocs
 *   W4 (1 MB events) : 10000 live pairs, 2000 hook events x 64 allocs
 *                      (+ W4-scratch when AN_GC_OBG is enabled)
 */
#define _POSIX_C_SOURCE 200809L
#include "../core/an_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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

static void report (const char *tag, const char *wl, uint64_t *lat, size_t n,
                    uint64_t total_ns, uint32_t gc_cnt, const char *extra)
{
  qsort (lat, n, sizeof (uint64_t), cmp_u64);
  printf ("%-14s | %-18s | gc=%-4u | total=%6.2f ms | "
          "P50=%5.2f | P99=%5.2f | P99.9=%6.2f | Max=%7.2f us%s\n",
          tag, wl, gc_cnt, (double)total_ns / 1e6,
          (double)lat[(n * 50) / 100] / 1e3, (double)lat[(n * 99) / 100] / 1e3,
          (double)lat[(n * 999) / 1000] / 1e3, (double)lat[n - 1] / 1e3,
          extra ? extra : "");
}

static uint32_t build_live_list (an_vm *vm, uint32_t n)
{
  an_obj head = an_null ();
  for (uint32_t i = 0u; i < n; i++)
  {
    an_push_root (vm, head);
    uint32_t r = an_alloc (vm, AN_HK_PAIR, 4u);
    an_pop_roots (vm, 1u);
    if (r == 0u)
      return 0u;
    an_heap_set (vm, r, 0u, an_int ((int32_t)i));
    an_heap_set (vm, r, 2u, head);
    head = an_mk (AN_T_PAIR, 0u, r);
  }
  return head.v;
}

static uint64_t run_alloc_pass (uint32_t heap_bytes, uint32_t live_pairs,
                                size_t n_allocs, uint64_t *lat,
                                uint32_t *gc_out, char *extra, size_t extra_cap)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];

  memset (&vm, 0, sizeof (vm));
  memset (&prog, 0, sizeof (prog));
  prog.nglobals = 16u;
  vm.prog = &prog;
  vm.stack = stack;
  vm.stack_cap = 64u;
  vm.globals = globals;
  for (int i = 0; i < 16; i++)
    globals[i] = an_null ();

  if (an_heap_init (&vm, heap_bytes) != AN_OK)
    exit (1);
  {
    uint32_t live = build_live_list (&vm, live_pairs);
    if (live == 0u)
      exit (1);
    globals[0] = an_mk (AN_T_PAIR, 0u, live);
  }
  /* Reach steady state (persistent live set already settled). */
  an_gc (&vm);

  uint32_t gc0 = vm.gc_count;
#if defined(AN_GC_OBG)
  uint32_t min0 = vm.gc_minor_count, maj0 = vm.gc_major_count;
  uint32_t reb0 = vm.gc_rebalance_count;
  uint32_t hit0 = vm.alloc_cache_hits, crv0 = vm.alloc_heap_carves;
#endif
  uint64_t t_all0 = now_ns ();
  if (lat == NULL)
  {
    /* Pure throughput pass: zero per-alloc timer overhead. */
    for (size_t i = 0; i < n_allocs; i++)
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
      if (an_alloc (&vm, kind, w) == 0u)
        exit (2);
    }
  }
  else
  {
    for (size_t i = 0; i < n_allocs; i++)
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
        exit (2);
      lat[i] = t1 - t0;
    }
  }
  uint64_t elapsed = now_ns () - t_all0;
  if (gc_out)
    *gc_out = vm.gc_count - gc0;
  if (extra && extra_cap > 0u)
  {
    extra[0] = '\0';
#if defined(AN_GC_OBG)
    {
      uint32_t hits = vm.alloc_cache_hits - hit0;
      uint32_t carves = vm.alloc_heap_carves - crv0;
      uint32_t tot = hits + carves;
      double pct = tot ? (100.0 * (double)hits / (double)tot) : 0.0;
      snprintf (extra, extra_cap,
                "  [cache=%u(%.1f%%) heap=%u rec=%u/%u rebal=%u]", hits, pct,
                carves, vm.gc_minor_count - min0, vm.gc_major_count - maj0,
                vm.gc_rebalance_count - reb0);
    }
#endif
  }
  free (vm.heap);
  return elapsed;
}

static void run_alloc_workload (const char *tag, const char *wl,
                                uint32_t heap_bytes, uint32_t live_pairs,
                                size_t n_allocs)
{
  uint64_t *lat = malloc (n_allocs * sizeof (uint64_t));
  uint32_t gc_cnt = 0u;
  char extra[96] = "";
  if (!lat)
    abort ();
  uint64_t pure_ns = run_alloc_pass (heap_bytes, live_pairs, n_allocs, NULL,
                                     &gc_cnt, extra, sizeof (extra));
  (void)run_alloc_pass (heap_bytes, live_pairs, n_allocs, lat, NULL, NULL, 0u);
  report (tag, wl, lat, n_allocs, pure_ns, gc_cnt, extra);
  free (lat);
}

static void run_event_workload (const char *tag, const char *wl,
                                uint32_t heap_bytes, uint32_t scratch_bytes,
                                uint32_t live_pairs, size_t n_events,
                                int allocs_per_event)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];
  uint64_t *lat = malloc (n_events * sizeof (uint64_t));
  if (!lat)
    abort ();

  memset (&vm, 0, sizeof (vm));
  memset (&prog, 0, sizeof (prog));
  prog.nglobals = 16u;
  vm.prog = &prog;
  vm.stack = stack;
  vm.stack_cap = 64u;
  vm.globals = globals;
  for (int i = 0; i < 16; i++)
    globals[i] = an_null ();

  if (an_heap_init_ex (&vm, heap_bytes, scratch_bytes) != AN_OK)
  {
    fprintf (stderr, "heap init failed for %s\n", wl);
    exit (1);
  }
  {
    uint32_t live = build_live_list (&vm, live_pairs);
    if (live == 0u)
    {
      fprintf (stderr, "live list OOM for %s\n", wl);
      exit (1);
    }
    globals[0] = an_mk (AN_T_PAIR, 0u, live);
  }
  an_gc (&vm);

  uint32_t gc0 = vm.gc_count;
#if defined(AN_GC_OBG)
  uint32_t min0 = vm.gc_minor_count, maj0 = vm.gc_major_count;
  uint32_t reb0 = vm.gc_rebalance_count;
  uint32_t hit0 = vm.alloc_cache_hits, crv0 = vm.alloc_heap_carves;
  uint32_t scr0 = vm.alloc_scratch_hits;
#endif
  uint64_t t_all0 = now_ns ();
  for (size_t ev = 0; ev < n_events; ev++)
  {
    uint64_t t0 = now_ns ();
#if defined(AN_GC_OBG)
    if (scratch_bytes > 0u)
      an_scratch_begin (&vm);
#endif
    an_obj tmp = an_null ();
    for (int k = 0; k < allocs_per_event; k++)
    {
      uint32_t r = an_alloc (&vm, AN_HK_PAIR, 4u);
      if (r == 0u)
      {
        fprintf (stderr, "OOM in %s ev=%zu k=%d\n", wl, ev, k);
        exit (2);
      }
      an_heap_set (&vm, r, 0u, an_int (k));
      an_heap_set (&vm, r, 2u, tmp);
      tmp = an_mk (AN_T_PAIR, 0u, r);
    }
#if defined(AN_GC_OBG)
    if (scratch_bytes > 0u)
    {
      an_obj verdict = an_int ((int32_t)(ev & 3u));
      if (an_scratch_end (&vm, &verdict) != AN_OK)
      {
        fprintf (stderr, "scratch_end failed\n");
        exit (2);
      }
    }
#endif
    uint64_t t1 = now_ns ();
    lat[ev] = t1 - t0;
  }
  uint64_t t_all1 = now_ns ();
  char extra[96] = "";
#if defined(AN_GC_OBG)
  if (scratch_bytes > 0u)
    snprintf (extra, sizeof (extra), "  [scratch=%u heap=0 rebal=%u]",
              vm.alloc_scratch_hits - scr0, vm.gc_rebalance_count - reb0);
  else
  {
    uint32_t hits = vm.alloc_cache_hits - hit0;
    uint32_t carves = vm.alloc_heap_carves - crv0;
    uint32_t tot = hits + carves;
    double pct = tot ? (100.0 * (double)hits / (double)tot) : 0.0;
    snprintf (extra, sizeof (extra),
              "  [cache=%u(%.1f%%) heap=%u rec=%u/%u rebal=%u]", hits, pct,
              carves, vm.gc_minor_count - min0, vm.gc_major_count - maj0,
              vm.gc_rebalance_count - reb0);
  }
#endif
  report (tag, wl, lat, n_events, t_all1 - t_all0, vm.gc_count - gc0, extra);
  free (vm.heap);
  free (lat);
}

static uint64_t run_frag_pass (uint32_t heap_bytes, size_t n_allocs,
                               uint64_t *lat, uint32_t *gc_out, char *extra,
                               size_t extra_cap)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];

  memset (&vm, 0, sizeof (vm));
  memset (&prog, 0, sizeof (prog));
  prog.nglobals = 16u;
  vm.prog = &prog;
  vm.stack = stack;
  vm.stack_cap = 64u;
  vm.globals = globals;
  for (int i = 0; i < 16; i++)
    globals[i] = an_null ();

  if (an_heap_init (&vm, heap_bytes) != AN_OK)
    exit (1);

  /* Interleave live pairs with dead pairs/vectors to create realistic
   * free-list fragmentation (thousands of small holes). */
  {
    an_obj head = an_null ();
    for (uint32_t i = 0u; i < 1200u; i++)
    {
      an_push_root (&vm, head);
      uint32_t live = an_alloc (&vm, AN_HK_PAIR, 4u);
      (void)an_alloc (&vm, AN_HK_PAIR, 4u); /* dead hole between live pairs */
      an_pop_roots (&vm, 1u);
      if (live == 0u)
        exit (1);
      an_heap_set (&vm, live, 0u, an_int ((int32_t)i));
      an_heap_set (&vm, live, 2u, head);
      head = an_mk (AN_T_PAIR, 0u, live);
    }
    globals[0] = head;
  }
  an_gc (&vm);

  uint32_t gc0 = vm.gc_count;
#if defined(AN_GC_OBG)
  uint32_t min0 = vm.gc_minor_count, maj0 = vm.gc_major_count;
  uint32_t reb0 = vm.gc_rebalance_count;
  uint32_t hit0 = vm.alloc_cache_hits, crv0 = vm.alloc_heap_carves;
#endif
  uint64_t t_all0 = now_ns ();
  if (lat == NULL)
  {
    for (size_t i = 0; i < n_allocs; i++)
    {
      uint32_t kind = (i & 3u) == 0u ? AN_HK_BYTES : AN_HK_PAIR;
      uint32_t w = (kind == AN_HK_BYTES) ? 16u : 4u;
      if (an_alloc (&vm, kind, w) == 0u)
        exit (2);
    }
  }
  else
  {
    for (size_t i = 0; i < n_allocs; i++)
    {
      uint32_t kind = (i & 3u) == 0u ? AN_HK_BYTES : AN_HK_PAIR;
      uint32_t w = (kind == AN_HK_BYTES) ? 16u : 4u;
      uint64_t t0 = now_ns ();
      uint32_t r = an_alloc (&vm, kind, w);
      uint64_t t1 = now_ns ();
      if (r == 0u)
        exit (2);
      lat[i] = t1 - t0;
    }
  }
  uint64_t elapsed = now_ns () - t_all0;
  if (gc_out)
    *gc_out = vm.gc_count - gc0;
  if (extra && extra_cap > 0u)
  {
    extra[0] = '\0';
#if defined(AN_GC_OBG)
    {
      uint32_t hits = vm.alloc_cache_hits - hit0;
      uint32_t carves = vm.alloc_heap_carves - crv0;
      uint32_t tot = hits + carves;
      double pct = tot ? (100.0 * (double)hits / (double)tot) : 0.0;
      snprintf (extra, extra_cap,
                "  [cache=%u(%.1f%%) heap=%u rec=%u/%u rebal=%u]", hits, pct,
                carves, vm.gc_minor_count - min0, vm.gc_major_count - maj0,
                vm.gc_rebalance_count - reb0);
    }
#endif
  }
  free (vm.heap);
  return elapsed;
}

static void run_frag_workload (const char *tag, const char *wl,
                               uint32_t heap_bytes, size_t n_allocs)
{
  uint64_t *lat = malloc (n_allocs * sizeof (uint64_t));
  uint32_t gc_cnt = 0u;
  char extra[96] = "";
  if (!lat)
    abort ();
  uint64_t pure_ns = run_frag_pass (heap_bytes, n_allocs, NULL, &gc_cnt, extra,
                                    sizeof (extra));
  (void)run_frag_pass (heap_bytes, n_allocs, lat, NULL, NULL, 0u);
  report (tag, wl, lat, n_allocs, pure_ns, gc_cnt, extra);
  free (lat);
}

static uint64_t run_shift_pass (uint32_t heap_bytes, size_t n_ops,
                                uint64_t *lat, uint32_t *gc_out, char *extra,
                                size_t extra_cap)
{
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];

  memset (&vm, 0, sizeof (vm));
  memset (&prog, 0, sizeof (prog));
  prog.nglobals = 16u;
  vm.prog = &prog;
  vm.stack = stack;
  vm.stack_cap = 64u;
  vm.globals = globals;
  for (int i = 0; i < 16; i++)
    globals[i] = an_null ();
  if (an_heap_init (&vm, heap_bytes) != AN_OK)
    exit (1);

  /* Phase 1: saturate entire heap with Pairs (cls 0), then drop them. */
  {
    uint32_t live = build_live_list (&vm, 2800u);
    if (live == 0u)
      exit (1);
    globals[0] = an_mk (AN_T_PAIR, 0u, live);
    an_gc (&vm);
    globals[0] = an_null ();
    an_gc (&vm);
  }

  uint32_t gc0 = vm.gc_count;
#if defined(AN_GC_OBG)
  uint32_t min0 = vm.gc_minor_count, maj0 = vm.gc_major_count;
  uint32_t reb0 = vm.gc_rebalance_count;
  uint32_t hit0 = vm.alloc_cache_hits, crv0 = vm.alloc_heap_carves;
#endif
  uint64_t t_all0 = now_ns ();
  if (lat == NULL)
  {
    for (size_t i = 0; i < n_ops; i++)
    {
      if (an_alloc (&vm, AN_HK_BYTES, 16u) == 0u)
        exit (2);
    }
  }
  else
  {
    for (size_t i = 0; i < n_ops; i++)
    {
      uint64_t t0 = now_ns ();
      uint32_t r = an_alloc (&vm, AN_HK_BYTES, 16u);
      uint64_t t1 = now_ns ();
      if (r == 0u)
        exit (2);
      lat[i] = t1 - t0;
    }
  }
  uint64_t elapsed = now_ns () - t_all0;
  if (gc_out)
    *gc_out = vm.gc_count - gc0;
  if (extra && extra_cap > 0u)
  {
    extra[0] = '\0';
#if defined(AN_GC_OBG)
    {
      uint32_t hits = vm.alloc_cache_hits - hit0;
      uint32_t carves = vm.alloc_heap_carves - crv0;
      uint32_t tot = hits + carves;
      double pct = tot ? (100.0 * (double)hits / (double)tot) : 0.0;
      snprintf (extra, extra_cap,
                "  [cache=%u(%.1f%%) heap=%u rec=%u/%u rebal=%u]", hits, pct,
                carves, vm.gc_minor_count - min0, vm.gc_major_count - maj0,
                vm.gc_rebalance_count - reb0);
    }
#endif
  }
  free (vm.heap);
  return elapsed;
}

static void run_shift_workload (const char *tag, const char *wl,
                                uint32_t heap_bytes)
{
  /* Phase-shift stress: fill heap entirely with cls-0 Pairs, drop them,
   * then switch to cls-2 (16-word Bytes) to exercise cross-class rebalance. */
  const size_t n_ops = 5000u;
  uint64_t *lat = malloc (n_ops * sizeof (uint64_t));
  uint32_t gc_cnt = 0u;
  char extra[96] = "";
  if (!lat)
    abort ();
  uint64_t pure_ns
    = run_shift_pass (heap_bytes, n_ops, NULL, &gc_cnt, extra, sizeof (extra));
  (void)run_shift_pass (heap_bytes, n_ops, lat, NULL, NULL, 0u);
  report (tag, wl, lat, n_ops, pure_ns, gc_cnt, extra);
  free (lat);
}

int main (void)
{
#if defined(AN_GC_OBG)
  const char *tag = "obg-ng";
#else
  const char *tag = "mark-sweep";
#endif
  run_alloc_workload (tag, "W1-64KB-500live", 64u * 1024u, 500u, 100000u);
  run_alloc_workload (tag, "W2-256KB-2klive", 256u * 1024u, 2000u, 100000u);
  run_alloc_workload (tag, "W3-1MB-20klive", 1024u * 1024u, 20000u, 100000u);
  run_event_workload (tag, "W4-1MB-10k-evt", 1024u * 1024u, 0u, 10000u, 2000u,
                      64);
#if defined(AN_GC_OBG)
  run_event_workload ("obg+scratch", "W4-1MB-10k-evt", 1024u * 1024u,
                      64u * 1024u, 10000u, 2000u, 64);
#endif
  run_frag_workload (tag, "W5-256KB-frag", 256u * 1024u, 50000u);
  run_shift_workload (tag, "W6-64KB-shift", 64u * 1024u);
  return 0;
}

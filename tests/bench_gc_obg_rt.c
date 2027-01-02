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
 * Real-time pause-window latency & worst-case spike attribution benchmark.
 * Compiled identically for both default mark-sweep (GC=mas) and OBG-NG
 * (GC=obg).
 *
 * Scenarios:
 *   RT1-mcu-32k-steady   : 32 KB heap, 300 live GEN2 pairs, 50k mixed allocs
 *   RT2-burst-64k-long   : 64 KB heap, 1000 live pairs, 1000x40 burst allocs
 *   RT2-burst-64k-scratch: 64 KB + 16 KB scratch, 1000 live pairs, 1000x40
 * bursts RT3-phase-shift-rebal: 64 KB heap, cls 0 fill -> sparse drop -> cls 4
 * / cls 7 RT4-mark-overflow    : 128 KB heap, 2000-node tree/chain (>>
 * AN_MARK_STACK) RT5-rem-overflow     : 64 KB heap, 300 GEN2 parents (>
 * AN_GC_REM_CAP) mutated RT6-occ-75/85/92     : 64 KB heap at 75%, 85%, and 92%
 * live occupancy
 */
#define _POSIX_C_SOURCE 200809L
#include "../core/an_internal.h"

#include <stdint.h>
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

typedef struct spike_info
{
  uint64_t max_ns;
  size_t idx;
  char cause[96];
} spike_info;

static void record_spike (spike_info *sp, uint64_t dt, size_t idx,
                          const an_vm *vm, uint32_t min0, uint32_t maj0,
                          uint32_t reb0, uint8_t ph0, bool movf0, bool rovf0,
                          uint32_t gc0)
{
  if (dt <= sp->max_ns)
    return;
  sp->max_ns = dt;
  sp->idx = idx;
#if defined(AN_GC_OBG)
  snprintf (sp->cause, sizeof (sp->cause),
            "ph=%u->%u min+%u maj+%u reb+%u movf=%d->%d rovf=%d->%d",
            (unsigned)ph0, (unsigned)vm->gc_phase, vm->gc_minor_count - min0,
            vm->gc_major_count - maj0, vm->gc_rebalance_count - reb0,
            (int)movf0, (int)vm->mark_overflow, (int)rovf0,
            (int)vm->rem_overflow);
  (void)gc0;
#else
  (void)min0;
  (void)maj0;
  (void)reb0;
  (void)ph0;
  (void)movf0;
  (void)rovf0;
  snprintf (sp->cause, sizeof (sp->cause), "gc+%u", vm->gc_count - gc0);
#endif
}

static void report_rt (const char *tag, const char *name, uint64_t *lat,
                       size_t n, uint32_t gc_cnt, const spike_info *sp,
                       const char *extra)
{
  size_t gt5 = 0, gt20 = 0, gt50 = 0, gt100 = 0, gt500 = 0;
  for (size_t i = 0; i < n; i++)
  {
    uint64_t ns = lat[i];
    if (ns > 5000ull)
      gt5++;
    if (ns > 20000ull)
      gt20++;
    if (ns > 50000ull)
      gt50++;
    if (ns > 100000ull)
      gt100++;
    if (ns > 500000ull)
      gt500++;
  }
  qsort (lat, n, sizeof (uint64_t), cmp_u64);
  double p50 = (double)lat[(n * 50) / 100] / 1e3;
  double p95 = (double)lat[(n * 95) / 100] / 1e3;
  double p99 = (double)lat[(n * 99) / 100] / 1e3;
  double p999 = (double)lat[(n * 999) / 1000] / 1e3;
  double p9999 = (double)lat[(n * 9999) / 10000] / 1e3;
  double mx = (double)lat[n - 1] / 1e3;
  printf ("%-7s | %-22s | gc=%-4u | P50=%5.2f P95=%5.2f P99=%6.2f "
          "P99.9=%6.2f P99.99=%7.2f Max=%7.2f us | "
          ">5:%zu >20:%zu >50:%zu >100:%zu >500:%zu | max@%zu [%s]%s\n",
          tag, name, gc_cnt, p50, p95, p99, p999, p9999, mx, gt5, gt20, gt50,
          gt100, gt500, sp->idx, sp->cause, extra ? extra : "");
}

static uint32_t build_list (an_vm *vm, uint32_t n)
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

static void init_rt_vm (an_vm *vm, an_prog *prog, an_obj *stack,
                        an_obj *globals, uint32_t heap_bytes,
                        uint32_t scratch_bytes)
{
  memset (vm, 0, sizeof (*vm));
  memset (prog, 0, sizeof (*prog));
  prog->nglobals = 16u;
  vm->prog = prog;
  vm->stack = stack;
  vm->stack_cap = 64u;
  vm->globals = globals;
  for (int i = 0; i < 16; i++)
    globals[i] = an_null ();
  if (an_heap_init_ex (vm, heap_bytes, scratch_bytes) != AN_OK)
  {
    fprintf (stderr, "an_heap_init_ex failed (%u/%u)\n", heap_bytes,
             scratch_bytes);
    exit (1);
  }
}

static uint32_t timed_alloc (an_vm *vm, uint32_t kind, uint32_t words,
                             size_t idx, uint64_t *lat, spike_info *sp)
{
  uint32_t gc0 = vm->gc_count;
#if defined(AN_GC_OBG)
  uint32_t min0 = vm->gc_minor_count, maj0 = vm->gc_major_count;
  uint32_t reb0 = vm->gc_rebalance_count;
  uint8_t ph0 = vm->gc_phase;
  bool movf0 = vm->mark_overflow, rovf0 = vm->rem_overflow;
#else
  uint32_t min0 = 0u, maj0 = 0u, reb0 = 0u;
  uint8_t ph0 = 0u;
  bool movf0 = false, rovf0 = false;
#endif
  uint64_t t0 = now_ns ();
  uint32_t r = an_alloc (vm, kind, words);
  uint64_t dt = now_ns () - t0;
  lat[idx] = dt;
  record_spike (sp, dt, idx, vm, min0, maj0, reb0, ph0, movf0, rovf0, gc0);
  return r;
}

static void run_rt1 (const char *tag)
{
  const size_t N = 50000u;
  uint64_t *lat = malloc (N * sizeof (uint64_t));
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];
  spike_info sp = {0};

  init_rt_vm (&vm, &prog, stack, globals, 32768u, 0u);
  globals[0] = an_mk (AN_T_PAIR, 0u, build_list (&vm, 300u));
  an_gc (&vm);
  uint32_t gc0 = vm.gc_count;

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
    if (timed_alloc (&vm, kind, w, i, lat, &sp) == 0u)
    {
      fprintf (stderr, "RT1 OOM at %zu\n", i);
      exit (2);
    }
  }
  report_rt (tag, "RT1-mcu-32k-steady", lat, N, vm.gc_count - gc0, &sp, NULL);
  free (vm.heap);
  free (lat);
}

static void run_rt2 (const char *tag, const char *name, uint32_t scratch_bytes)
{
  const size_t BURSTS = 1000u;
  const size_t PER = 40u;
  const size_t N = BURSTS * PER;
  uint64_t *lat = malloc (N * sizeof (uint64_t));
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];
  spike_info sp = {0};

  init_rt_vm (&vm, &prog, stack, globals, 65536u, scratch_bytes);
  globals[0] = an_mk (AN_T_PAIR, 0u, build_list (&vm, 1000u));
  an_gc (&vm);
  uint32_t gc0 = vm.gc_count;

  size_t idx = 0;
  for (size_t b = 0; b < BURSTS; b++)
  {
#if defined(AN_GC_OBG)
    if (scratch_bytes > 0u)
      an_scratch_begin (&vm);
#endif
    an_obj tmp = an_null ();
    for (size_t k = 0; k < PER; k++)
    {
      uint32_t r = timed_alloc (&vm, AN_HK_PAIR, 4u, idx++, lat, &sp);
      if (r == 0u)
      {
        fprintf (stderr, "%s OOM b=%zu k=%zu\n", name, b, k);
        exit (2);
      }
      an_heap_set (&vm, r, 0u, an_int ((int32_t)k));
      an_heap_set (&vm, r, 2u, tmp);
      tmp = an_mk (AN_T_PAIR, 0u, r);
    }
#if defined(AN_GC_OBG)
    if (scratch_bytes > 0u)
    {
      an_obj ret = an_int (0);
      (void)an_scratch_end (&vm, &ret);
    }
#endif
  }
  report_rt (tag, name, lat, N, vm.gc_count - gc0, &sp, NULL);
  free (vm.heap);
  free (lat);
}

static void run_rt3 (const char *tag)
{
  const size_t N = 200u;
  uint64_t *lat = malloc (N * sizeof (uint64_t));
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];
  spike_info sp = {0};
  char extra[64] = "";

  init_rt_vm (&vm, &prog, stack, globals, 65536u, 0u);
  uint32_t vec = an_alloc (&vm, AN_HK_VECTOR, 2u * 2000u);
  globals[0] = an_mk (AN_T_VECTOR, 0u, vec);
  uint32_t kept = 0u;
  for (uint32_t i = 0u; i < 2000u; i++)
  {
    uint32_t p = an_alloc (&vm, AN_HK_PAIR, 4u);
    if (p == 0u)
      break;
    an_heap_set (&vm, p, 0u, an_int ((int32_t)i));
    an_heap_set (&vm, vec, i << 1, an_mk (AN_T_PAIR, 0u, p));
    kept++;
  }
  /* Keep 1 in every 200 pairs -> large contiguous free runs (>990w) but
   * bump_cur sits at long_end with all free memory stranded in cls 0. */
  for (uint32_t i = 0u; i < kept; i++)
  {
    if (i % 200u != 0u)
      an_heap_set (&vm, vec, i << 1, an_null ());
  }
  an_gc (&vm);
  uint32_t gc0 = vm.gc_count;
#if defined(AN_GC_OBG)
  uint32_t reb0 = vm.gc_rebalance_count;
#endif
  for (size_t i = 0; i < N; i++)
  {
    uint32_t w = (i % 5 == 0) ? 300u : 64u;
    uint32_t r = timed_alloc (&vm, AN_HK_VECTOR, w, i, lat, &sp);
    if (r == 0u)
    {
      fprintf (stderr, "RT3 OOM i=%zu w=%u\n", i, w);
      exit (2);
    }
    globals[1] = an_mk (AN_T_VECTOR, 0u, r);
  }
#if defined(AN_GC_OBG)
  snprintf (extra, sizeof (extra), " rebal=%u", vm.gc_rebalance_count - reb0);
#endif
  report_rt (tag, "RT3-phase-shift-rebal", lat, N, vm.gc_count - gc0, &sp,
             extra);
  free (vm.heap);
  free (lat);
}

static void run_rt4 (const char *tag)
{
  const size_t N = 30000u;
  uint64_t *lat = malloc (N * sizeof (uint64_t));
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];
  spike_info sp = {0};

  /* 128 KB heap, live 2000-node chain (>> AN_MARK_STACK = 128). */
  init_rt_vm (&vm, &prog, stack, globals, 131072u, 0u);
  globals[0] = an_mk (AN_T_PAIR, 0u, build_list (&vm, 2000u));
  an_gc (&vm);
  uint32_t gc0 = vm.gc_count;

  for (size_t i = 0; i < N; i++)
  {
    uint32_t r = timed_alloc (&vm, AN_HK_PAIR, 4u, i, lat, &sp);
    if (r == 0u)
    {
      fprintf (stderr, "RT4 OOM i=%zu\n", i);
      exit (2);
    }
  }
  report_rt (tag, "RT4-mark-overflow", lat, N, vm.gc_count - gc0, &sp, NULL);
  free (vm.heap);
  free (lat);
}

static void run_rt5 (const char *tag)
{
  const size_t N = 30000u;
  const uint32_t P = 300u;
  uint64_t *lat = malloc (N * sizeof (uint64_t));
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];
  spike_info sp = {0};

  init_rt_vm (&vm, &prog, stack, globals, 65536u, 0u);
  uint32_t vec = an_alloc (&vm, AN_HK_VECTOR, 2u * P);
  globals[0] = an_mk (AN_T_VECTOR, 0u, vec);
  for (uint32_t i = 0u; i < P; i++)
  {
    uint32_t p = an_alloc (&vm, AN_HK_PAIR, 4u);
    an_heap_set (&vm, p, 0u, an_int ((int32_t)i));
    an_heap_set (&vm, vec, i << 1, an_mk (AN_T_PAIR, 0u, p));
  }
  an_gc (&vm);
  uint32_t gc0 = vm.gc_count;

  for (size_t i = 0; i < N; i++)
  {
    uint32_t r = timed_alloc (&vm, AN_HK_PAIR, 4u, i, lat, &sp);
    if (r == 0u)
    {
      fprintf (stderr, "RT5 OOM i=%zu\n", i);
      exit (2);
    }
    if ((i % 4u) == 0u)
    {
      uint32_t parent = an_heap_get (&vm, vec, ((uint32_t)(i / 4u) % P) << 1).v;
      an_heap_set (&vm, parent, 2u, an_mk (AN_T_PAIR, 0u, r));
    }
  }
  report_rt (tag, "RT5-rem-overflow", lat, N, vm.gc_count - gc0, &sp, NULL);
  free (vm.heap);
  free (lat);
}

static void run_rt6 (const char *tag, uint32_t occ_pct)
{
  const size_t N = 25000u;
  const uint32_t heap_bytes = 65536u;
  const uint32_t heap_words = heap_bytes >> 2;
  /* Each pair occupies 5 words (1 header + 4 payload) in OBG-NG. */
  uint32_t live_pairs
    = (uint32_t)(((uint64_t)(heap_words - 16u) * occ_pct) / (100u * 5u));
  uint64_t *lat = malloc (N * sizeof (uint64_t));
  an_vm vm;
  an_prog prog;
  an_obj stack[64], globals[16];
  spike_info sp = {0};
  char name[32];

  snprintf (name, sizeof (name), "RT6-occ-%upct", occ_pct);
  init_rt_vm (&vm, &prog, stack, globals, heap_bytes, 0u);
  globals[0] = an_mk (AN_T_PAIR, 0u, build_list (&vm, live_pairs));
  if (globals[0].v == 0u)
  {
    fprintf (stderr, "%s build_list OOM (%u pairs)\n", name, live_pairs);
    free (vm.heap);
    free (lat);
    return;
  }
  an_gc (&vm);
  uint32_t gc0 = vm.gc_count;

  for (size_t i = 0; i < N; i++)
  {
    uint32_t r = timed_alloc (&vm, AN_HK_PAIR, 4u, i, lat, &sp);
    if (r == 0u)
    {
      fprintf (stderr, "%s OOM i=%zu\n", name, i);
      free (vm.heap);
      free (lat);
      return;
    }
  }
  report_rt (tag, name, lat, N, vm.gc_count - gc0, &sp, NULL);
  free (vm.heap);
  free (lat);
}

int main (void)
{
#if defined(AN_GC_OBG)
  const char *tag = "obg-ng";
#else
  const char *tag = "mas";
#endif
  run_rt1 (tag);
  run_rt2 (tag, "RT2-burst-64k-long", 0u);
#if defined(AN_GC_OBG)
  run_rt2 (tag, "RT2-burst-64k-scratch", 16384u);
#endif
  run_rt3 (tag);
  run_rt4 (tag);
  run_rt5 (tag);
  run_rt6 (tag, 75u);
  run_rt6 (tag, 85u);
  run_rt6 (tag, 92u);
  return 0;
}

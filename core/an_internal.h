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
/* Declarations shared between core files only. */
#ifndef ANIMULA_AN_INTERNAL_H
#define ANIMULA_AN_INTERNAL_H

#include "an.h"

/* prim.c */
bool an_prim_implemented (uint16_t pn);
an_status an_prim_call (an_vm *vm, uint16_t pn, const an_obj *args,
                        an_obj *out);
bool an_is_number (an_obj o);
uint32_t an_seq_len (const an_vm *vm, an_obj o);
uint8_t an_seq_byte (const an_vm *vm, an_obj o, uint32_t i);
an_status an_cons (an_vm *vm, an_obj car, an_obj cdr, an_obj *out);
an_obj an_car (const an_vm *vm, an_obj p);
an_obj an_cdr (const an_vm *vm, an_obj p);
bool an_eqv (an_obj a, an_obj b);
bool an_equal (an_vm *vm, an_obj a, an_obj b, an_status *st);
#if !defined(AN_NO_FLOAT)
an_obj an_real (double d);
double an_real_val (an_obj o);
#endif

an_status an_charge (an_vm *vm, uint32_t n);
an_status an_new_bytes (an_vm *vm, uint8_t t, uint32_t len, an_obj *out);

/* learn.c: helper functions (primitives >= AN_HELPER_BASE) */
bool an_helper_implemented (uint16_t pn);
an_status an_helper_call (an_vm *vm, uint16_t pn, const an_obj *args,
                          an_obj *out);
an_status an_learn_init (an_vm *vm);
void an_learn_fini (an_vm *vm);

/* event.c: event input helpers (primitives 150..151) */
bool an_event_implemented (uint16_t pn);
an_status an_event_call (an_vm *vm, uint16_t pn, const an_obj *args,
                         an_obj *out);

/* model.c: inference helpers (primitives 145..149, compiled under AN_MODEL) */
#if defined(AN_MODEL)
bool an_model_implemented (uint16_t pn);
an_status an_model_call (an_vm *vm, uint16_t pn, const an_obj *args,
                         an_obj *out);
#endif

/* print.c (not in kernel builds) */
an_status an_display (an_vm *vm, an_obj o);

#if AN_FEAT_PORTS
/* port.c: unified R7RS ports (AN_T_PORT, AN_T_EOF) */
an_status an_port_init_defaults (an_vm *vm);
an_status an_port_open_string_in (an_vm *vm, an_obj str, an_obj *out);
an_status an_port_open_string_out (an_vm *vm, an_obj *out);
an_status an_port_get_output_string (an_vm *vm, an_obj port, an_obj *out);
an_status an_port_open_bv_in (an_vm *vm, an_obj bv, an_obj *out);
an_status an_port_open_bv_out (an_vm *vm, an_obj *out);
an_status an_port_get_output_bv (an_vm *vm, an_obj port, an_obj *out);
an_status an_port_open_file (an_vm *vm, const char *path, uint32_t mode,
                             bool binary, an_obj *out);
an_status an_port_close (an_vm *vm, an_obj port);
bool an_port_is_open (const an_vm *vm, an_obj port);
an_status an_port_read_u8 (an_vm *vm, an_obj port, an_obj *out);
an_status an_port_peek_u8 (an_vm *vm, an_obj port, an_obj *out);
an_status an_port_write_u8 (an_vm *vm, an_obj port, uint8_t b);
an_status an_port_read_char (an_vm *vm, an_obj port, an_obj *out);
an_status an_port_peek_char (an_vm *vm, an_obj port, an_obj *out);
an_status an_port_write_char (an_vm *vm, an_obj port, uint32_t cp);
an_status an_port_write_bytes (an_vm *vm, an_obj port, const uint8_t *data,
                               uint32_t len);
#endif

#define AN_HEAP_TYPE_MASK                                               \
  ((1u << AN_T_PAIR) | (1u << AN_T_VECTOR) | (1u << AN_T_CLOSURE)       \
   | (1u << AN_T_CPX_INEXACT) | (1u << AN_T_MSTRING) | (1u << AN_T_MBV) \
   | (1u << AN_T_ERROR) | (1u << AN_T_VALUES) | (1u << AN_T_BIGNUM)     \
   | (1u << AN_T_PORT) | (1u << AN_T_DSYM))

#define AN_REF_TYPE_MASK64 \
  ((uint64_t)AN_HEAP_TYPE_MASK | ((uint64_t)1u << AN_T_FRAME2))

#if defined(AN_GC_OBG)
/* Benchmark helpers: invoke shade_roots directly (probes off). */
void an_obg_shade_roots_bench (an_vm *vm, bool major);
void an_obg_reset_colors_bench (an_vm *vm);
bool an_obg_is_live_ref_bench (const an_vm *vm, uint32_t ref);
/* Root write barriers for incremental root scanning (Step C). */
void an_obg_root_barrier_slow (an_vm *vm, an_obj o);
void an_obg_ref_barrier_slow (an_vm *vm, uint32_t ref);
#if !defined(AN_GC_OBG_NO_ROOT_BARRIER)
static inline void an_gc_root_barrier (an_vm *vm, an_obj o)
{
  if (__builtin_expect (vm->gc_phase == 1u, 0) && o.v != 0u
      && (o.t < 32u ? (((AN_HEAP_TYPE_MASK >> o.t) & 1u) != 0u)
                    : (o.t == AN_T_FRAME2)))
    an_obg_root_barrier_slow (vm, o);
}
static inline void an_gc_ref_barrier (an_vm *vm, uint32_t ref)
{
  if (__builtin_expect (vm->gc_phase == 1u, 0) && ref != 0u)
    an_obg_ref_barrier_slow (vm, ref);
}
#else
static inline void an_gc_root_barrier (an_vm *vm, an_obj o)
{
  (void)vm;
  (void)o;
}
static inline void an_gc_ref_barrier (an_vm *vm, uint32_t ref)
{
  (void)vm;
  (void)ref;
}
#endif
#else
static inline void an_gc_root_barrier (an_vm *vm, an_obj o)
{
  (void)vm;
  (void)o;
}
static inline void an_gc_ref_barrier (an_vm *vm, uint32_t ref)
{
  (void)vm;
  (void)ref;
}
#endif

#endif

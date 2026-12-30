/* SPDX-License-Identifier: GPL-2.0-or-later */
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

#if defined(AN_GC_OBG)
/* Benchmark helpers: invoke shade_roots directly (probes off). */
void an_obg_shade_roots_bench (an_vm *vm, bool major);
void an_obg_reset_colors_bench (an_vm *vm);
bool an_obg_is_live_ref_bench (const an_vm *vm, uint32_t ref);
#endif

#endif

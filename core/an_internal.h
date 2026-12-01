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

/* csexp.c: canonical s-expressions */
/* overridable so that bounded model checking can use smaller tables */
#ifndef AN_CSEXP_NODES
#define AN_CSEXP_NODES 512u
#endif
#ifndef AN_CSEXP_DEPTH
#define AN_CSEXP_DEPTH 8u
#endif
#define AN_CSEXP_MAX_ATOM 4096u
#define AN_CSEXP_MAX_LEN 65536u
#define AN_CSEXP_NONE 0xFFFFu

typedef struct an_csnode
{
  uint8_t atom;
  uint32_t off;   /* atom: offset of its bytes in the input */
  uint32_t len;   /* atom: length */
  uint16_t first; /* list: first child */
  uint16_t next;  /* next sibling */
  uint16_t count; /* list: number of children */
} an_csnode;

typedef struct an_csexp
{
  an_csnode node[AN_CSEXP_NODES];
  uint16_t n;      /* node 0 is the root */
  uint32_t buflen; /* input buffer length passed to an_csexp_parse */
} an_csexp;

an_status an_csexp_parse (const uint8_t *buf, uint32_t len, an_csexp *out);
an_status an_csexp_parse_slice (const uint8_t *buf, uint32_t start,
                                uint32_t end, an_csexp *out);
bool an_csexp_atom_is (const an_csexp *s, const uint8_t *buf, uint16_t id,
                       const char *lit);
bool an_csexp_atom_u32 (const an_csexp *s, const uint8_t *buf, uint16_t id,
                        uint32_t max, uint32_t *out);
bool an_csexp_atom_i32 (const an_csexp *s, const uint8_t *buf, uint16_t id,
                        int32_t min, int32_t max, int32_t *out);

/* print.c (not in kernel builds) */
an_status an_display (an_vm *vm, an_obj o);

#endif

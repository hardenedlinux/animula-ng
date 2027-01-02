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
 * Interpreter over the verified IR.
 *
 * Activation layout on the VM stack (slots):
 *
 *     fp   -> [FRAME : f = kind, x = saved fp,   v = return pc ]
 *             [FRAME2:           x = saved base, v = saved closure]
 *     base -> arg0 (continuation), arg1, ...   locals, temporaries ... <- sp
 *
 * A normal PRELUDE pushes the header for the call it precedes, so the
 * header always sits directly below the arguments.  Calls never depend on
 * hidden VM state: whether a call is a tail call was decided by the
 * verifier and is part of the IR opcode.
 *
 * Calling any callable value is uniform:
 *   procedure / closure  enter it
 *   primitive 0 or 14    a continuation: deliver arg0
 *   other primitive      arg0 is the continuation, args 1.. are the inputs
 * A normal call leaves exactly one value on the caller's stack; a tail call
 * replaces the current activation (or, for primitives and continuations,
 * returns from it).
 *
 * Higher-order primitives (map, for-each, with-exception-handler) run as
 * builtin frames on the VM stack and are resumed when their callee returns
 * (pc == AN_PC_RESUME).  No C recursion anywhere.
 */
#include "an_internal.h"
#include "prim_table.h"

static an_status vm_fail (an_vm *vm, an_status st, const char *msg,
                          uint32_t num)
{
  an_set_err (vm->errmsg, AN_ERRMSG, msg, num);
  vm->status = st;
  return st;
}

/* ---------------------------------------------------------------- */
/* Stack                                                              */
/* ---------------------------------------------------------------- */

static an_status push (an_vm *vm, an_obj o)
{
  if (vm->sp >= vm->stack_cap)
    return vm_fail (vm, AN_E_STACK, "stack overflow", vm->sp);
  an_gc_root_barrier (vm, o);
  vm->stack[vm->sp++] = o;
  return AN_OK;
}

static an_status pop (an_vm *vm, an_obj *o)
{
  if (vm->sp == 0u)
    return vm_fail (vm, AN_E_INTERNAL, "stack underflow", 0);
  *o = vm->stack[--vm->sp];
  return AN_OK;
}

static an_status push_fh (an_vm *vm, uint8_t kind, uint32_t ret)
{
  an_obj a = an_mk (AN_T_FRAME, (uint16_t)vm->fp, ret);
  an_obj b = an_mk (AN_T_FRAME2, (uint16_t)vm->base, vm->clo);
  an_status st;
  a.f = kind;
  st = push (vm, a);
  if (st == AN_OK)
    st = push (vm, b);
  return st;
}

static bool is_frame (const an_vm *vm, uint32_t f)
{
  return f + 1u < vm->sp && vm->stack[f].t == AN_T_FRAME
         && vm->stack[f + 1u].t == AN_T_FRAME2;
}

/* ---------------------------------------------------------------- */
/* Variable access                                                    */
/* ---------------------------------------------------------------- */

static uint32_t clo_info (const an_vm *vm, uint32_t clo)
{
  return an_heap_word (vm, clo, AN_CLO_W_INFO);
}

static uint32_t clo_env (const an_vm *vm, uint32_t clo)
{
  return (clo == 0u) ? 0u : (clo_info (vm, clo) & 0xFFu);
}

/* Resolve variable `off' relative to activation (base, clo).
 * Returns a stack index in *idx, or an env index in *env_i (with *in_env). */
static an_status resolve (an_vm *vm, uint32_t base, uint32_t clo, uint32_t off,
                          bool *in_env, uint32_t *idx)
{
  uint32_t env = clo_env (vm, clo);
  if (off < env)
  {
    *in_env = true;
    *idx = off;
    return AN_OK;
  }
  *in_env = false;
  *idx = base + (off - env);
  if (*idx >= vm->sp)
    return vm_fail (vm, AN_E_RANGE, "variable outside the stack", off);
  return AN_OK;
}

/* Walk `up' levels: closures follow their static link, plain procedures
 * follow the frame chain (the caller is the lexical parent for procedures
 * laco lifts out of their parent). */
static an_status walk_up (an_vm *vm, uint32_t up, uint32_t *base, uint32_t *clo)
{
  uint32_t b = vm->base, c = vm->clo, f = vm->fp, k;
  /*@ loop variant up - k; */
  for (k = 0; k < up; k++)
  {
    if (c != 0u)
    {
      b = an_heap_word (vm, c, AN_CLO_W_SBASE);
      c = an_heap_word (vm, c, AN_CLO_W_SCLO);
      if (c == 0u)
        break;
    }
    else
    {
      if (f == AN_NOFP || !is_frame (vm, f))
        return vm_fail (vm, AN_E_RANGE, "free variable: no outer frame", up);
      b = vm->stack[f + 1u].x;
      c = vm->stack[f + 1u].v;
      f = vm->stack[f].x;
    }
  }
  *base = b;
  *clo = c;
  return AN_OK;
}

static an_status var_get (an_vm *vm, uint32_t up, uint32_t off, an_obj *o)
{
  uint32_t b = vm->base, c = vm->clo, idx;
  bool in_env;
  an_status st = AN_OK;
  if (up > 0u)
    st = walk_up (vm, up, &b, &c);
  if (st == AN_OK)
    st = resolve (vm, b, c, off, &in_env, &idx);
  if (st != AN_OK)
    return st;
  if (in_env)
    *o = an_heap_get (vm, c, AN_CLO_W_ENV + 2u * idx);
  else
    *o = vm->stack[idx];
  if (o->t == AN_T_FRAME || o->t == AN_T_FRAME2)
    return vm_fail (vm, AN_E_INTERNAL, "frame slot read as variable", off);
  return AN_OK;
}

static an_status var_set (an_vm *vm, uint32_t up, uint32_t off, an_obj o)
{
  uint32_t b = vm->base, c = vm->clo, idx;
  bool in_env;
  an_status st = AN_OK;
  if (up > 0u)
    st = walk_up (vm, up, &b, &c);
  if (st == AN_OK)
    st = resolve (vm, b, c, off, &in_env, &idx);
  if (st != AN_OK)
    return st;
  if (in_env)
    an_heap_set (vm, c, AN_CLO_W_ENV + 2u * idx, o);
  else
  {
    if (vm->stack[idx].t == AN_T_FRAME || vm->stack[idx].t == AN_T_FRAME2)
      return vm_fail (vm, AN_E_INTERNAL, "frame slot written", off);
    an_gc_root_barrier (vm, o);
    vm->stack[idx] = o;
  }
  return AN_OK;
}

/* ---------------------------------------------------------------- */
/* Calls                                                              */
/* ---------------------------------------------------------------- */

static bool is_continuation (an_obj c)
{
  return c.t == AN_T_PRIM && (c.v == 0u || c.v == 14u);
}

/* Pop the activation at fp and deliver r to it. */
static an_status do_return (an_vm *vm, an_obj r)
{
  uint32_t f = vm->fp;
  if (f == AN_NOFP)
  {
    vm->pc = AN_PC_HALT;
    return AN_OK;
  }
  if (!is_frame (vm, f))
    return vm_fail (vm, AN_E_INTERNAL, "return without frame", f);
  vm->pc = vm->stack[f].v;
  vm->fp = vm->stack[f].x;
  vm->base = vm->stack[f + 1u].x;
  vm->clo = vm->stack[f + 1u].v;
  an_gc_ref_barrier (vm, vm->clo);
  vm->sp = f;
  if (vm->depth > 0u)
    vm->depth--;
  return push (vm, r);
}

/* Value of calling primitive/continuation `c' with argc args at args. */
static an_status prim_value (an_vm *vm, an_obj c, const an_obj *args,
                             uint32_t argc, an_obj *r)
{
  uint16_t pn = (uint16_t)c.v;
  if (is_continuation (c))
  {
    if (argc != 1u)
      return vm_fail (vm, AN_E_ARITY, "continuation takes one value", argc);
    *r = args[0];
    return AN_OK;
  }
  /* primitives with control effects cannot be called as values (0.0.1) */
  switch (pn)
  {
  case 1:
  case 7:
  case 18:
  case 19:
  case 45:
  case 46:
  case 47:
  case 48:
  case 54:
  case 200:
  case 201:
    return vm_fail (vm, AN_E_UNSUPPORTED, "control primitive called as a value",
                    pn);
  default:
    break;
  }
  if (pn >= AN_PRIM_COUNT || argc != 1u + an_prim_arity[pn])
    return vm_fail (vm, AN_E_ARITY, "primitive arity", pn);
  {
    an_status st = an_prim_call (vm, pn, &args[1], r);
    if (st != AN_OK)
      return vm_fail (vm, st, "primitive failed", pn);
  }
  return AN_OK;
}

/* Fold arguments [base+opt, base+argc) into a rest list. */
static an_status fold_rest (an_vm *vm, uint32_t base, uint32_t opt,
                            uint32_t argc)
{
  an_obj lst = an_null ();
  uint32_t k;
  an_status st;
  if (!an_push_root (vm, lst))
    return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
  /*@ loop variant k; */
  for (k = argc; k > opt; k--)
  {
    st = an_cons (vm, vm->stack[base + k - 1u], lst, &lst);
    if (st != AN_OK)
    {
      an_pop_roots (vm, 1);
      return vm_fail (vm, st, "rest list", k);
    }
    an_gc_root_barrier (vm, lst);
    vm->roots[vm->nroots - 1u] = lst;
  }
  an_pop_roots (vm, 1);
  an_gc_root_barrier (vm, lst);
  vm->stack[base + opt] = lst;
  vm->sp = base + opt + 1u;
  return AN_OK;
}

/* Enter procedure/closure c whose argc arguments start at `base'.
 * Frame registers (fp) must already describe the activation's header. */
static an_status enter (an_vm *vm, an_obj c, uint32_t base, uint32_t argc)
{
  const an_prog *p = vm->prog;
  const an_fn *fn;
  uint32_t clo = 0;

  if (c.t == AN_T_PROC)
  {
    if (c.v >= p->nfns)
      return vm_fail (vm, AN_E_INTERNAL, "bad procedure", c.v);
    fn = &p->fns[c.v];
    if (fn->opt == fn->arity)
    {
      if (argc != fn->arity)
        return vm_fail (vm, AN_E_ARITY, "wrong number of arguments", argc);
    }
    else
    {
      an_status st;
      if (argc < fn->opt)
        return vm_fail (vm, AN_E_ARITY, "too few arguments", argc);
      st = fold_rest (vm, base, fn->opt, argc);
      if (st != AN_OK)
        return st;
    }
  }
  else if (c.t == AN_T_CLOSURE)
  {
    uint32_t info = clo_info (vm, c.v);
    uint32_t fi = info >> 16;
    if (fi >= p->nfns)
      return vm_fail (vm, AN_E_INTERNAL, "bad closure", fi);
    fn = &p->fns[fi];
    if (fn->opt == fn->arity)
    {
      if (argc != ((info >> 8) & 0xFFu))
        return vm_fail (vm, AN_E_ARITY, "wrong number of arguments", argc);
    }
    else
    {
      an_status st;
      if (argc < fn->opt)
        return vm_fail (vm, AN_E_ARITY, "too few arguments", argc);
      if (!an_push_root (vm, c))
        return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
      st = fold_rest (vm, base, fn->opt, argc);
      an_pop_roots (vm, 1);
      if (st != AN_OK)
        return st;
    }
    clo = c.v;
  }
  else
    return vm_fail (vm, AN_E_TYPE, "not callable", c.t);

  if ((uint32_t)base + fn->max_stack > vm->stack_cap)
    return vm_fail (vm, AN_E_STACK, "stack capacity", base);
  vm->base = base;
  vm->clo = clo;
  an_gc_ref_barrier (vm, clo);
  vm->pc = fn->entry;
  return AN_OK;
}

/* Normal call: header at f, argc arguments at f+FH. */
static an_status call_at (an_vm *vm, an_obj c, uint32_t f, uint32_t argc)
{
  if (!is_frame (vm, f) || f + AN_FH + argc != vm->sp)
    return vm_fail (vm, AN_E_INTERNAL, "call frame mismatch", f);

  if (c.t == AN_T_PRIM)
  {
    an_obj r;
    an_status st = prim_value (vm, c, &vm->stack[f + AN_FH], argc, &r);
    if (st != AN_OK)
      return st;
    vm->depth++; /* balanced by do_return */
    vm->fp = f;
    return do_return (vm, r);
  }
  if (vm->depth >= vm->cfg.depth_limit)
    return vm_fail (vm, AN_E_DEPTH, "call depth limit", vm->depth);
  vm->depth++;
  vm->fp = f;
  return enter (vm, c, f + AN_FH, argc);
}

static bool ret_is_trivial (const uint32_t *ir, uint32_t ir_len, uint32_t pc)
{
  uint32_t steps;
  /*@ loop variant 8 - steps; */
  for (steps = 0u; steps < 8u && pc < ir_len; steps++)
  {
    uint32_t w = ir[pc];
    uint8_t op = AN_IR_OP (w);
    if (op == OP_RET)
      return true;
    if (op == OP_JMP)
      pc = AN_IR_B (w);
    else if (op == OP_NOP)
      pc++;
    else
      return false;
  }
  return false;
}

static uint32_t clo_max_sbase (const an_vm *vm, an_obj o)
{
  uint32_t max_keep = 0u;
  uint32_t clo, steps;
  if (o.t != AN_T_CLOSURE)
    return 0u;
  clo = o.v;
  /*@ loop variant 64 - steps; */
  for (steps = 0u; clo != 0u && steps < 64u; steps++)
  {
    uint32_t fidx = an_heap_word (vm, clo, AN_CLO_W_INFO) >> 16;
    if (fidx < vm->prog->nfns && !(vm->prog->fns[fidx].kind & AN_FN_FLAG_FREE))
      break;
    {
      uint32_t sb = an_heap_word (vm, clo, AN_CLO_W_SBASE);
      if (sb + 1u > max_keep)
        max_keep = sb + 1u;
    }
    clo = an_heap_word (vm, clo, AN_CLO_W_SCLO);
  }
  return max_keep;
}

static an_status tail_call (an_vm *vm, an_obj c, uint32_t argc)
{
  uint32_t src, i;

  if (vm->sp < argc)
    return vm_fail (vm, AN_E_INTERNAL, "tail call underflow", argc);
  src = vm->sp - argc;

  if (c.t == AN_T_PRIM)
  {
    an_obj r;
    an_status st = prim_value (vm, c, &vm->stack[src], argc, &r);
    if (st != AN_OK)
      return st;
    return do_return (vm, r);
  }

  if (vm->fp == AN_NOFP)
  {
    /* top level: insert a header below the arguments so the callee has
     * somewhere to return to; returning there halts the program */
    an_status st;
    if (vm->sp + AN_FH > vm->stack_cap)
      return vm_fail (vm, AN_E_STACK, "stack overflow", vm->sp);
    /*@ loop variant i; */
    for (i = argc; i > 0u; i--)
    {
      an_obj moved = vm->stack[src + i - 1u];
      an_gc_root_barrier (vm, moved);
      vm->stack[src + AN_FH + i - 1u] = moved;
    }
    vm->sp = src;
    st = push_fh (vm, AN_FK_TOP, AN_PC_HALT);
    if (st != AN_OK)
      return st;
    vm->sp += argc;
    return call_at (vm, c, src, argc);
  }

  if (vm->base > src)
    return vm_fail (vm, AN_E_INTERNAL, "tail call below base", vm->base);

  /* A closure whose static link points into the current activation still
   * needs that region (laco lets non-escaping closures read their parent's
   * locals through the static link instead of capturing them).  Keep the
   * region: the callee runs on top of it and returns straight to our
   * caller.  When a subsequent tail call does not reference this frame or
   * its dead OP_RET trampoline parents, unwind them so CPS loops that call
   * helper functions stay strictly O(1) stack. */
  {
    uint32_t min_keep = clo_max_sbase (vm, c);
    bool can_unwind = true;
    uint32_t dst;

    if (c.t == AN_T_PROC && c.v < vm->prog->nfns
        && (vm->prog->fns[c.v].kind & AN_FN_FLAG_FREE))
      can_unwind = false;
    /*@ loop variant argc - i; */
    for (i = 0u; i < argc; i++)
    {
      uint32_t k = clo_max_sbase (vm, vm->stack[src + i]);
      if (k > min_keep)
        min_keep = k;
    }

    while (can_unwind && vm->fp != AN_NOFP && is_frame (vm, vm->fp))
    {
      uint32_t f = vm->fp;
      uint32_t ret_pc, pfp;
      if (vm->stack[f].f != AN_FK_NORMAL)
        break;
      ret_pc = vm->stack[f].v;
      if (!ret_is_trivial (vm->prog->ir, vm->prog->ir_len, ret_pc))
        break;
      pfp = vm->stack[f].x;
      if (pfp == AN_NOFP || !is_frame (vm, pfp))
        break;
      if (min_keep > pfp + AN_FH)
        break;
      vm->fp = pfp;
      if (vm->depth > 0u)
        vm->depth--;
    }

    dst = (vm->fp == AN_NOFP) ? 0u : (vm->fp + AN_FH);
    if (min_keep > dst && min_keep <= src + argc)
      return enter (vm, c, src, argc);

    /* replace the current activation: move args down to dst */
    if (!an_push_root (vm, c))
      return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
    /*@ loop variant argc - i; */
    for (i = 0; i < argc; i++)
    {
      an_obj moved = vm->stack[src + i];
      an_gc_root_barrier (vm, moved);
      vm->stack[dst + i] = moved;
    }
    vm->sp = dst + argc;
    {
      an_status st = enter (vm, c, dst, argc);
      an_pop_roots (vm, 1);
      return st;
    }
  }
}

#if !defined(AN_KERNEL)

/* ---------------------------------------------------------------- */
/* Builtin frames                                                     */
/* ---------------------------------------------------------------- */

/* state slots after the header */
#define BF_PROC 2u /* map/for-each: procedure */
#define BF_REST 3u /* map/for-each: remaining list */
#define BF_HEAD 4u /* map: result head */
#define BF_TAIL 5u /* map: result tail */
#define BF_MAP_SLOTS 6u
#define BF_HANDLER 2u /* handler frame: handler procedure */
#define BF_RAISED 3u  /* handler frame: raised object */
#define BF_H_SLOTS 4u
#define BF_CONT_H 2u /* cont-raise frame: saved handler frame index */
#define BF_DW_THUNK 2u
#define BF_DW_AFTER 3u
#define BF_DW_VAL 4u
#define BF_DW_SLOTS 5u

/* Call `proc' with (k, a0[, a1]) from a builtin frame; returns into
 * AN_PC_RESUME. */
static an_status call_from_builtin (an_vm *vm, an_obj proc, uint32_t nargs,
                                    an_obj a0, an_obj a1)
{
  uint32_t f = vm->sp;
  an_status st;
  if (vm->sp + AN_FH + 1u + nargs > vm->stack_cap)
    return vm_fail (vm, AN_E_STACK, "stack overflow", vm->sp);
  st = push_fh (vm, AN_FK_NORMAL, AN_PC_RESUME);
  if (st == AN_OK)
    st = push (vm, an_mk (AN_T_PRIM, 0, 14));
  if (st == AN_OK && nargs > 0u)
    st = push (vm, a0);
  if (st == AN_OK && nargs > 1u)
    st = push (vm, a1);
  if (st != AN_OK)
    return st;
  return call_at (vm, proc, f, 1u + nargs);
}

static an_status iter_step (an_vm *vm)
{
  uint32_t f = vm->fp;
  an_obj rest = vm->stack[f + BF_REST];
  if (rest.t == AN_T_NULL)
  {
    an_obj r
      = (vm->stack[f].f == AN_FK_MAP) ? vm->stack[f + BF_HEAD] : an_unspec ();
    return do_return (vm, r);
  }
  if (rest.t != AN_T_PAIR)
    return vm_fail (vm, AN_E_TYPE, "map/for-each over an improper list", 0);
  {
    an_obj next = an_cdr (vm, rest);
    an_gc_root_barrier (vm, next);
    vm->stack[f + BF_REST] = next;
  }
  return call_from_builtin (vm, vm->stack[f + BF_PROC], 1, an_car (vm, rest),
                            an_unspec ());
}

/* map / for-each: (proc lst) on the stack */
static an_status start_iter (an_vm *vm, uint8_t kind, uint32_t ret)
{
  uint32_t f;
  an_obj proc, lst;
  an_status st;
  if (vm->sp < 2u)
    return vm_fail (vm, AN_E_INTERNAL, "map underflow", 0);
  f = vm->sp - 2u;
  proc = vm->stack[f];
  lst = vm->stack[f + 1u];
  if (f + BF_MAP_SLOTS > vm->stack_cap)
    return vm_fail (vm, AN_E_STACK, "stack overflow", f);
  if (vm->depth >= vm->cfg.depth_limit)
    return vm_fail (vm, AN_E_DEPTH, "call depth limit", vm->depth);
  vm->sp = f;
  st = push_fh (vm, kind, ret);
  if (st == AN_OK)
    st = push (vm, proc);
  if (st == AN_OK)
    st = push (vm, lst);
  if (st == AN_OK)
    st = push (vm, an_null ());
  if (st == AN_OK)
    st = push (vm, an_null ());
  if (st != AN_OK)
    return st;
  vm->depth++;
  vm->fp = f;
  return iter_step (vm);
}

/* (apply proc args): becomes a normal call */
static an_status start_apply (an_vm *vm, uint32_t ret)
{
  uint32_t f, n = 0;
  an_obj proc, lst, l;
  an_status st;
  uint32_t guard = AN_MAX_ARGC;
  if (vm->sp < 2u)
    return vm_fail (vm, AN_E_INTERNAL, "apply underflow", 0);
  f = vm->sp - 2u;
  proc = vm->stack[f];
  lst = vm->stack[f + 1u];
  l = lst;
  /*@ loop variant guard; */
  while (l.t == AN_T_PAIR && guard > 0u)
  {
    n++;
    guard--;
    l = an_cdr (vm, l);
  }
  if (l.t != AN_T_NULL)
    return vm_fail (vm, AN_E_RANGE, "apply: list too long or improper", n);
  if (f + AN_FH + 1u + n > vm->stack_cap)
    return vm_fail (vm, AN_E_STACK, "stack overflow", f);
  /* proc and lst are kept alive by the roots while slots are rewritten */
  if (!an_push_root (vm, proc) || !an_push_root (vm, lst))
    return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
  vm->sp = f;
  st = push_fh (vm, AN_FK_NORMAL, ret);
  if (st == AN_OK)
    st = push (vm, an_mk (AN_T_PRIM, 0, 14));
  l = lst;
  /*@ loop variant n; */
  while (st == AN_OK && l.t == AN_T_PAIR)
  {
    st = push (vm, an_car (vm, l));
    l = an_cdr (vm, l);
  }
  an_pop_roots (vm, 2);
  if (st != AN_OK)
    return st;
  return call_at (vm, proc, f, 1u + n);
}

/* (with-exception-handler handler thunk) */
static an_status start_handler (an_vm *vm, uint32_t ret)
{
  uint32_t f;
  an_obj handler, thunk;
  an_status st;
  if (vm->sp < 2u)
    return vm_fail (vm, AN_E_INTERNAL, "handler underflow", 0);
  f = vm->sp - 2u;
  handler = vm->stack[f];
  thunk = vm->stack[f + 1u];
  if (vm->depth >= vm->cfg.depth_limit)
    return vm_fail (vm, AN_E_DEPTH, "call depth limit", vm->depth);
  if (!an_push_root (vm, thunk))
    return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
  vm->sp = f;
  st = push_fh (vm, AN_FK_HANDLER, ret);
  if (st == AN_OK)
    st = push (vm, handler);
  if (st == AN_OK)
    st = push (vm, an_unspec ());
  an_pop_roots (vm, 1);
  if (st != AN_OK)
    return st;
  vm->depth++;
  vm->fp = f;
  return call_from_builtin (vm, thunk, 0, an_unspec (), an_unspec ());
}

/* (call-with-values producer consumer) and (%guard thunk handler): a
 * builtin frame [header, proc, slot] around a call of the first procedure */
static an_status start_wrapped (an_vm *vm, uint8_t kind, uint32_t ret)
{
  uint32_t f;
  an_obj first, second;
  an_status st;
  if (vm->sp < 2u)
    return vm_fail (vm, AN_E_INTERNAL, "builtin underflow", 0);
  f = vm->sp - 2u;
  first = vm->stack[f];
  second = vm->stack[f + 1u];
  if (vm->depth >= vm->cfg.depth_limit)
    return vm_fail (vm, AN_E_DEPTH, "call depth limit", vm->depth);
  if (!an_push_root (vm, first))
    return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
  vm->sp = f;
  st = push_fh (vm, kind, ret);
  if (st == AN_OK)
    st = push (vm, second);
  if (st == AN_OK)
    st = push (vm, an_unspec ());
  an_pop_roots (vm, 1);
  if (st != AN_OK)
    return st;
  vm->depth++;
  vm->fp = f;
  return call_from_builtin (vm, first, 0, an_unspec (), an_unspec ());
}

/* The call-with-values frame at f receives the values: the elements of
 * `vals' (a list) when `many', else the single value `one'.  The frame
 * becomes an ordinary call of the consumer that returns to the caller of
 * call-with-values. */
static an_status cwv_deliver (an_vm *vm, uint32_t f, bool many, an_obj vals,
                              an_obj one)
{
  an_obj consumer = vm->stack[f + BF_PROC];
  uint32_t n = 0;
  an_status st;
  an_obj l = vals;
  uint32_t guard = AN_MAX_ARGC;
  if (many)
  {
    /*@ loop variant guard; */
    while (l.t == AN_T_PAIR && guard > 0u)
    {
      n++;
      guard--;
      l = an_cdr (vm, l);
    }
    if (l.t != AN_T_NULL)
      return vm_fail (vm, AN_E_RANGE, "values: too many values", n);
  }
  else
    n = 1;
  if (f + AN_FH + 1u + n > vm->stack_cap)
    return vm_fail (vm, AN_E_STACK, "stack overflow", f);
  if (!an_push_root (vm, consumer) || !an_push_root (vm, vals)
      || !an_push_root (vm, one))
    return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
  vm->stack[f].f = AN_FK_NORMAL;
  vm->sp = f + AN_FH;
  st = push (vm, an_mk (AN_T_PRIM, 0, 14));
  if (many)
  {
    l = vals;
    /*@ loop variant n; */
    while (st == AN_OK && l.t == AN_T_PAIR)
    {
      st = push (vm, an_car (vm, l));
      l = an_cdr (vm, l);
    }
  }
  else if (st == AN_OK)
    st = push (vm, one);
  an_pop_roots (vm, 3);
  if (st != AN_OK)
    return st;
  if (vm->depth > 0u)
    vm->depth--; /* call_at counts the consumer's activation */
  return call_at (vm, consumer, f, 1u + n);
}

static bool handler_active (an_vm *vm)
{
  uint32_t h = vm->fp;
  uint32_t guard = vm->stack_cap;
  /*@ loop variant guard; */
  while (h != AN_NOFP && guard > 0u && is_frame (vm, h))
  {
    guard--;
    if (vm->stack[h].f == AN_FK_HANDLER || vm->stack[h].f == AN_FK_GUARD)
      return true;
    h = vm->stack[h].x;
  }
  return false;
}

/* (dynamic-wind before thunk after): escape-safe without call/cc */
static an_status start_dwind (an_vm *vm, uint32_t ret)
{
  uint32_t f;
  an_obj before, thunk, after;
  an_status st;
  if (vm->sp < 3u)
    return vm_fail (vm, AN_E_INTERNAL, "dynamic-wind underflow", 0);
  f = vm->sp - 3u;
  before = vm->stack[f];
  thunk = vm->stack[f + 1u];
  after = vm->stack[f + 2u];
  if (f + BF_DW_SLOTS > vm->stack_cap)
    return vm_fail (vm, AN_E_STACK, "stack overflow", f);
  if (vm->depth >= vm->cfg.depth_limit)
    return vm_fail (vm, AN_E_DEPTH, "call depth limit", vm->depth);
  if (!an_push_root (vm, before) || !an_push_root (vm, thunk)
      || !an_push_root (vm, after))
    return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
  vm->sp = f;
  st = push_fh (vm, AN_FK_DWIND_BEFORE, ret);
  if (st == AN_OK)
    st = push (vm, thunk);
  if (st == AN_OK)
    st = push (vm, after);
  if (st == AN_OK)
    st = push (vm, an_unspec ());
  an_pop_roots (vm, 3);
  if (st != AN_OK)
    return st;
  vm->depth++;
  vm->fp = f;
  return call_from_builtin (vm, before, 0, an_unspec (), an_unspec ());
}

static an_status do_raise (an_vm *vm, an_obj obj);

/* (raise-continuable obj): call nearest active handler and resume on return */
static an_status do_raise_continuable (an_vm *vm, an_obj obj, uint32_t ret)
{
  uint32_t h = vm->fp;
  uint32_t guard = vm->stack_cap;
  uint32_t f;
  an_obj handler;
  an_status st;
  /*@ loop variant guard; */
  while (h != AN_NOFP && guard > 0u)
  {
    guard--;
    if (!is_frame (vm, h))
      return vm_fail (vm, AN_E_INTERNAL, "corrupt frame chain", h);
    if (vm->stack[h].f == AN_FK_HANDLER || vm->stack[h].f == AN_FK_GUARD)
      break;
    h = vm->stack[h].x;
  }
  if (h == AN_NOFP || guard == 0u)
  {
    os_write ("Uncaught exception: ", 20);
    (void)an_display (vm, obj);
    os_write ("\n", 1);
    return vm_fail (vm, AN_E_RAISE, "uncaught raise-continuable", 0);
  }
  if (vm->stack[h].f == AN_FK_GUARD)
    return do_raise (vm, obj);
  handler = vm->stack[h + BF_HANDLER];
  if (vm->depth >= vm->cfg.depth_limit)
    return vm_fail (vm, AN_E_DEPTH, "call depth limit", vm->depth);
  f = vm->sp;
  if (f + AN_FH + 1u > vm->stack_cap)
    return vm_fail (vm, AN_E_STACK, "stack overflow", f);
  if (!an_push_root (vm, handler) || !an_push_root (vm, obj))
    return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
  vm->stack[h].f = AN_FK_HANDLER_BUSY;
  st = push_fh (vm, AN_FK_CONT_RAISE, ret);
  if (st == AN_OK)
    st = push (vm, an_int ((int32_t)h));
  an_pop_roots (vm, 2);
  if (st != AN_OK)
    return st;
  vm->depth++;
  vm->fp = f;
  return call_from_builtin (vm, handler, 1, obj, an_unspec ());
}

/* (raise obj): escape to the nearest active handler or guard frame,
 * running any enclosing dynamic-wind after thunks along the way. */
static an_status do_raise (an_vm *vm, an_obj obj)
{
  uint32_t h = vm->fp, popped = 0;
  uint32_t guard = vm->stack_cap;
  /*@ loop variant guard; */
  while (h != AN_NOFP && guard > 0u)
  {
    guard--;
    if (!is_frame (vm, h))
      return vm_fail (vm, AN_E_INTERNAL, "corrupt frame chain", h);
    if (vm->stack[h].f == AN_FK_CONT_RAISE)
    {
      uint32_t bh = (uint32_t)an_int_val (vm->stack[h + BF_CONT_H]);
      if (is_frame (vm, bh) && vm->stack[bh].f == AN_FK_HANDLER_BUSY)
        vm->stack[bh].f = AN_FK_HANDLER;
    }
    if (vm->stack[h].f == AN_FK_DWIND_THUNK || vm->stack[h].f == AN_FK_HANDLER
        || vm->stack[h].f == AN_FK_GUARD)
      break;
    h = vm->stack[h].x;
    popped++;
  }
  if (h == AN_NOFP || guard == 0u)
  {
    os_write ("Uncaught exception: ", 20);
    (void)an_display (vm, obj);
    os_write ("\n", 1);
    return vm_fail (vm, AN_E_RAISE, "uncaught raise", 0);
  }
  vm->depth = (vm->depth > popped) ? vm->depth - popped : 0u;
  if (vm->stack[h].f == AN_FK_DWIND_THUNK)
  {
    vm->stack[h].f = AN_FK_DWIND_UNWIND;
    an_gc_root_barrier (vm, obj);
    vm->stack[h + BF_DW_VAL] = obj;
    vm->sp = h + BF_DW_SLOTS;
    vm->fp = h;
    vm->base = vm->stack[h + 1u].x;
    vm->clo = vm->stack[h + 1u].v;
    an_gc_ref_barrier (vm, vm->clo);
    return call_from_builtin (vm, vm->stack[h + BF_DW_AFTER], 0, an_unspec (),
                              an_unspec ());
  }
  /* a guard returns its handler's value; a with-exception-handler handler
   * must not return (raise is not continuable) */
  vm->stack[h].f
    = (vm->stack[h].f == AN_FK_GUARD) ? AN_FK_GUARDED : AN_FK_RAISED;
  an_gc_root_barrier (vm, obj);
  vm->stack[h + BF_RAISED] = obj;
  vm->sp = h + BF_H_SLOTS;
  vm->fp = h;
  vm->base = vm->stack[h + 1u].x;
  vm->clo = vm->stack[h + 1u].v;
  an_gc_ref_barrier (vm, vm->clo);
  return call_from_builtin (vm, vm->stack[h + BF_HANDLER], 1, obj,
                            an_unspec ());
}

/* A callee returned into a builtin frame (pc == AN_PC_RESUME). */
static an_status resume (an_vm *vm)
{
  uint32_t f = vm->fp;
  an_obj v;
  an_status st;
  if (f == AN_NOFP || !is_frame (vm, f))
    return vm_fail (vm, AN_E_INTERNAL, "resume without builtin frame", 0);
  st = pop (vm, &v);
  if (st != AN_OK)
    return st;
  switch (vm->stack[f].f)
  {
  case AN_FK_MAP:
  {
    an_obj cell;
    st = an_cons (vm, v, an_null (), &cell);
    if (st != AN_OK)
      return vm_fail (vm, st, "map", 0);
    an_gc_root_barrier (vm, cell);
    if (vm->stack[f + BF_HEAD].t == AN_T_NULL)
      vm->stack[f + BF_HEAD] = cell;
    else
      an_heap_set (vm, vm->stack[f + BF_TAIL].v, 2, cell);
    vm->stack[f + BF_TAIL] = cell;
    return iter_step (vm);
  }
  case AN_FK_FOREACH:
    return iter_step (vm);
  case AN_FK_HANDLER:
  case AN_FK_GUARD:
  case AN_FK_GUARDED:
    return do_return (vm, v);
  case AN_FK_CWV:
    if (v.t == AN_T_VALUES)
      return cwv_deliver (vm, f, true, an_mk (AN_T_PAIR, 0, v.v), v);
    if (v.t == AN_T_VALUES0)
      return cwv_deliver (vm, f, true, an_null (), v);
    return cwv_deliver (vm, f, false, an_null (), v);
  case AN_FK_RAISED:
    os_write ("Exception occurred with non-continuable object: ", 48);
    (void)an_display (vm, vm->stack[f + BF_RAISED]);
    os_write ("\n", 1);
    return vm_fail (vm, AN_E_RAISE, "non-continuable raise", 0);
  case AN_FK_CONT_RAISE:
  {
    uint32_t bh = (uint32_t)an_int_val (vm->stack[f + BF_CONT_H]);
    if (is_frame (vm, bh) && vm->stack[bh].f == AN_FK_HANDLER_BUSY)
      vm->stack[bh].f = AN_FK_HANDLER;
    return do_return (vm, v);
  }
  case AN_FK_DWIND_BEFORE:
    vm->stack[f].f = AN_FK_DWIND_THUNK;
    return call_from_builtin (vm, vm->stack[f + BF_DW_THUNK], 0, an_unspec (),
                              an_unspec ());
  case AN_FK_DWIND_THUNK:
    an_gc_root_barrier (vm, v);
    vm->stack[f + BF_DW_VAL] = v;
    vm->stack[f].f = AN_FK_DWIND_AFTER;
    return call_from_builtin (vm, vm->stack[f + BF_DW_AFTER], 0, an_unspec (),
                              an_unspec ());
  case AN_FK_DWIND_AFTER:
    return do_return (vm, vm->stack[f + BF_DW_VAL]);
  case AN_FK_DWIND_UNWIND:
  {
    an_obj raised = vm->stack[f + BF_DW_VAL];
    vm->fp = vm->stack[f].x;
    vm->base = vm->stack[f + 1u].x;
    vm->clo = vm->stack[f + 1u].v;
    an_gc_ref_barrier (vm, vm->clo);
    vm->sp = f;
    if (vm->depth > 0u)
      vm->depth--;
    return do_raise (vm, raised);
  }
  default:
    return vm_fail (vm, AN_E_INTERNAL, "unknown builtin frame", f);
  }
}

#else /* AN_KERNEL */

/* Kernel tier: no builtin frames.  raise aborts the invocation; the caller
 * applies the fail-closed policy. */
static an_status do_raise (an_vm *vm, an_obj obj)
{
  (void)obj;
  return vm_fail (vm, AN_E_RAISE, "raise", 0);
}

static an_status resume (an_vm *vm)
{
  return vm_fail (vm, AN_E_INTERNAL, "resume in kernel tier", 0);
}

#endif /* AN_KERNEL */

/* ---------------------------------------------------------------- */
/* Literals                                                           */
/* ---------------------------------------------------------------- */

static an_status build_list (an_vm *vm, uint32_t n)
{
  an_obj lst = an_null ();
  uint32_t k, start;
  an_status st;
  if (vm->sp < n)
    return vm_fail (vm, AN_E_INTERNAL, "list underflow", n);
  start = vm->sp - n;
  if (!an_push_root (vm, lst))
    return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);
  /*@ loop variant k; */
  for (k = n; k > 0u; k--)
  {
    st = an_cons (vm, vm->stack[start + k - 1u], lst, &lst);
    if (st != AN_OK)
    {
      an_pop_roots (vm, 1);
      return vm_fail (vm, st, "list literal", n);
    }
    an_gc_root_barrier (vm, lst);
    vm->roots[vm->nroots - 1u] = lst;
  }
  an_pop_roots (vm, 1);
  vm->sp = start;
  return push (vm, lst);
}

static an_status build_vector (an_vm *vm, uint32_t n)
{
  uint32_t ref, i, start;
  if (vm->sp < n)
    return vm_fail (vm, AN_E_INTERNAL, "vector underflow", n);
  start = vm->sp - n;
  ref = an_alloc (vm, AN_HK_VECTOR, 2u * n);
  if (ref == 0u)
    return vm_fail (vm, AN_E_HEAP, "heap exhausted", n);
  /* Element 0 is TOS, as in the original Animula VM (laco pushes the
     elements last to first). */
  /*@ loop variant n - i; */
  for (i = 0; i < n; i++)
    an_heap_set (vm, ref, 2u * i, vm->stack[start + n - 1u - i]);
  vm->sp = start;
  return push (vm, an_mk (AN_T_VECTOR, (uint16_t)n, ref));
}

static an_status build_closure (an_vm *vm, uint32_t arity, uint32_t env,
                                uint32_t fi)
{
  uint32_t ref, i, start;
  if (vm->sp < env)
    return vm_fail (vm, AN_E_INTERNAL, "closure underflow", env);
  start = vm->sp - env;
  ref = an_alloc (vm, AN_HK_CLOSURE, AN_CLO_W_ENV + 2u * env);
  if (ref == 0u)
    return vm_fail (vm, AN_E_HEAP, "heap exhausted", env);
  an_heap_set_word (vm, ref, AN_CLO_W_INFO, env | (arity << 8) | (fi << 16));
  an_heap_set_word (vm, ref, AN_CLO_W_SBASE, vm->base);
  an_heap_set_word (vm, ref, AN_CLO_W_SCLO, vm->clo);
  /*@ loop variant env - i; */
  for (i = 0; i < env; i++)
    an_heap_set (vm, ref, AN_CLO_W_ENV + 2u * i, vm->stack[start + i]);
  vm->sp = start;
  return push (vm, an_mk (AN_T_CLOSURE, (uint16_t)arity, ref));
}

static an_status build_bytes (an_vm *vm, uint8_t t, uint32_t off, uint32_t len)
{
  uint32_t ref, i;
  ref = an_alloc (vm, AN_HK_BYTES, 1u + (len + 4u) / 4u);
  if (ref == 0u)
    return vm_fail (vm, AN_E_HEAP, "heap exhausted", len);
  an_heap_set_word (vm, ref, AN_BYTES_W_LEN, len);
  /*@ loop variant len - i; */
  for (i = 0; i < len; i++)
    an_heap_set_byte (vm, ref, i, vm->prog->body[off + i]);
  return push (vm, an_mk (t, 0, ref));
}

/* ---------------------------------------------------------------- */
/* Main loop                                                          */
/* ---------------------------------------------------------------- */

#if defined(AN_DISPATCH_SWITCH)
#define DISPATCH_BEGIN \
  switch (op)          \
  {
#define DISPATCH_END                                         \
  default:                                                   \
    return vm_fail (vm, AN_E_INTERNAL, "bad IR opcode", op); \
    }
#define CASE(x) case x:
#define NEXT goto fetch
#else
#define DISPATCH_BEGIN                                       \
  if (op >= (uint8_t)OP__COUNT)                              \
    return vm_fail (vm, AN_E_INTERNAL, "bad IR opcode", op); \
  goto *jump_table[op];
#define DISPATCH_END
#define CASE(x) L_##x:
#if defined(AN_TRACE)
#define NEXT goto fetch
#else
/* Token-threaded dispatch: each opcode tail has its own indirect jump site
 * for BTB prediction on x86-64/ARM64 while keeping vm->pc/vm->sp/vm->budget
 * strictly in an_vm for auditability and debugging. */
#define NEXT                                                       \
  do                                                               \
  {                                                                \
    if (__builtin_expect (!vm->unlimited, 0))                      \
    {                                                              \
      if (vm->budget == 0u)                                        \
        return vm_fail (vm, AN_E_BUDGET, "instruction budget", 0); \
      vm->budget--;                                                \
    }                                                              \
    if (__builtin_expect (vm->pc >= ir_len, 0))                    \
      goto fetch_slow;                                             \
    w = ir[vm->pc];                                                \
    op = AN_IR_OP (w);                                             \
    a = AN_IR_A (w);                                               \
    b = AN_IR_B (w);                                               \
    if (__builtin_expect (op >= (uint8_t)OP__COUNT, 0))            \
      return vm_fail (vm, AN_E_INTERNAL, "bad IR opcode", op);     \
    goto *jump_table[op];                                          \
  } while (0)
#endif
#endif
#define CHECK(expr)  \
  do                 \
  {                  \
    st = (expr);     \
    if (st != AN_OK) \
      return st;     \
  } while (0)

#if defined(AN_TRACE)
#include <stdio.h>
static void an_trace (an_vm *vm, uint8_t op, uint8_t a, uint16_t b)
{
  uint32_t i;
  fprintf (stderr, "pc=%u op=%u a=%u b=%u sp=%u fp=%u base=%u clo=%u |", vm->pc,
           op, a, b, vm->sp, vm->fp, vm->base, vm->clo);
  for (i = vm->sp > 8u ? vm->sp - 8u : 0u; i < vm->sp; i++)
    fprintf (stderr, " %u:%u/%u", i, vm->stack[i].t, vm->stack[i].v);
  fprintf (stderr, "\n");
}
#endif

#if !defined(AN_KERNEL)
static void actor_detach_irqs (an_vm *vm, uint8_t pid);
static void actor_reset_all (an_vm *vm);
static bool actor_deliver (an_vm *vm, uint32_t pid, an_obj msg);
static void actor_drain_events (an_vm *vm, uint32_t wait_ms);
static an_status actor_schedule (an_vm *vm);
static an_status actor_finish_current (an_vm *vm, an_obj res);
static an_status actor_spawn_impl (an_vm *vm, an_obj thunk, uint32_t next_pc);
#endif

static an_status run (an_vm *vm)
{
  const uint32_t *ir = vm->prog->ir;
  const uint32_t *pool = vm->prog->pool;
  const uint32_t ir_len = vm->prog->ir_len;
  const uint32_t pool_len = vm->prog->pool_len;
  const an_fn *fns = vm->prog->fns;
  const uint32_t nfns = vm->prog->nfns;
  an_status st;
  uint32_t w;
  uint8_t op;
  uint8_t a;
  uint16_t b;
  an_obj o, c;

#if !defined(AN_DISPATCH_SWITCH)
  static const void *const jump_table[OP__COUNT] = {
    [OP_NOP] = &&L_OP_NOP,
    [OP_LOCAL] = &&L_OP_LOCAL,
    [OP_LOCAL_SET] = &&L_OP_LOCAL_SET,
    [OP_FREE] = &&L_OP_FREE,
    [OP_FREE_SET] = &&L_OP_FREE_SET,
    [OP_GLOBAL] = &&L_OP_GLOBAL,
    [OP_GLOBAL_SET] = &&L_OP_GLOBAL_SET,
    [OP_FRAME] = &&L_OP_FRAME,
    [OP_CALL_LOCAL] = &&L_OP_CALL_LOCAL,
    [OP_CALL_FREE] = &&L_OP_CALL_FREE,
    [OP_CALL_GLOBAL] = &&L_OP_CALL_GLOBAL,
    [OP_CALL_FN] = &&L_OP_CALL_FN,
    [OP_TCALL_LOCAL] = &&L_OP_TCALL_LOCAL,
    [OP_TCALL_FREE] = &&L_OP_TCALL_FREE,
    [OP_TCALL_GLOBAL] = &&L_OP_TCALL_GLOBAL,
    [OP_TCALL_FN] = &&L_OP_TCALL_FN,
    [OP_JMP] = &&L_OP_JMP,
    [OP_FJMP] = &&L_OP_FJMP,
    [OP_PRIM] = &&L_OP_PRIM,
    [OP_RET] = &&L_OP_RET,
    [OP_POP] = &&L_OP_POP,
    [OP_CLOSURE] = &&L_OP_CLOSURE,
    [OP_FALSE] = &&L_OP_FALSE,
    [OP_TRUE] = &&L_OP_TRUE,
    [OP_NULL] = &&L_OP_NULL,
    [OP_UNSPEC] = &&L_OP_UNSPEC,
    [OP_CHAR] = &&L_OP_CHAR,
    [OP_SYMBOL] = &&L_OP_SYMBOL,
    [OP_INT] = &&L_OP_INT,
    [OP_STRING] = &&L_OP_STRING,
    [OP_KEYWORD] = &&L_OP_KEYWORD,
    [OP_PROC] = &&L_OP_PROC,
    [OP_PRIMOBJ] = &&L_OP_PRIMOBJ,
    [OP_PAIR] = &&L_OP_PAIR,
    [OP_LIST] = &&L_OP_LIST,
    [OP_VECTOR] = &&L_OP_VECTOR,
    [OP_REAL] = &&L_OP_REAL,
    [OP_RAT] = &&L_OP_RAT,
    [OP_CPX] = &&L_OP_CPX,
    [OP_CPXI] = &&L_OP_CPXI,
    [OP_BV] = &&L_OP_BV,
    [OP_MBV] = &&L_OP_MBV,
    [OP_HALT] = &&L_OP_HALT,
  };
#endif

#if defined(AN_DISPATCH_SWITCH) || defined(AN_TRACE)
fetch:
#endif
  if (!vm->unlimited)
  {
    if (vm->budget == 0u)
      return vm_fail (vm, AN_E_BUDGET, "instruction budget exhausted", 0);
    vm->budget--;
  }
  if (vm->pc >= ir_len)
  {
#if !defined(AN_DISPATCH_SWITCH) && !defined(AN_TRACE)
  fetch_slow:
#endif
    if (vm->pc == AN_PC_RESUME)
    {
      CHECK (resume (vm));
      NEXT;
    }
    if (vm->pc == AN_PC_HALT)
    {
#if !defined(AN_KERNEL)
      an_obj res = (vm->sp > 0u) ? vm->stack[vm->sp - 1u] : an_unspec ();
      if (vm->booted && vm->actor_stacks != NULL)
      {
        st = actor_finish_current (vm, res);
        if (st == AN_OK)
          NEXT;
        return st;
      }
#endif
      return AN_HALT;
    }
    return vm_fail (vm, AN_E_INTERNAL, "pc out of range", vm->pc);
  }
  w = ir[vm->pc];
  op = AN_IR_OP (w);
  a = AN_IR_A (w);
  b = AN_IR_B (w);
#if defined(AN_TRACE)
  /* debugging builds only: one line per instruction on stderr */
  an_trace (vm, op, a, b);
#endif

  DISPATCH_BEGIN

  CASE (OP_NOP)
  vm->pc++;
  NEXT;

  CASE (OP_LOCAL)
  if (__builtin_expect (vm->clo == 0u && vm->base + (uint32_t)b < vm->sp
                          && vm->sp < vm->stack_cap,
                        1))
  {
    o = vm->stack[vm->base + (uint32_t)b];
    if (__builtin_expect (o.t != AN_T_FRAME && o.t != AN_T_FRAME2, 1))
    {
      an_gc_root_barrier (vm, o);
      vm->stack[vm->sp++] = o;
      vm->pc++;
      NEXT;
    }
  }
  CHECK (var_get (vm, 0, b, &o));
  CHECK (push (vm, o));
  vm->pc++;
  NEXT;

  CASE (OP_LOCAL_SET)
  CHECK (pop (vm, &o));
  CHECK (var_set (vm, 0, b, o));
  vm->pc++;
  NEXT;

  CASE (OP_FREE)
  CHECK (var_get (vm, a, b, &o));
  CHECK (push (vm, o));
  vm->pc++;
  NEXT;

  CASE (OP_FREE_SET)
  CHECK (pop (vm, &o));
  CHECK (var_set (vm, a, b, o));
  vm->pc++;
  NEXT;

  CASE (OP_GLOBAL)
  if (b >= vm->prog->nglobals)
    return vm_fail (vm, AN_E_INTERNAL, "global index", b);
  CHECK (push (vm, vm->globals[b]));
  vm->pc++;
  NEXT;

  CASE (OP_GLOBAL_SET)
  if (b >= vm->prog->nglobals)
    return vm_fail (vm, AN_E_INTERNAL, "global index", b);
  CHECK (pop (vm, &o));
  an_gc_root_barrier (vm, o);
  vm->globals[b] = o;
  CHECK (push (vm, an_unspec ()));
  vm->pc++;
  NEXT;

  CASE (OP_FRAME)
  CHECK (push_fh (vm, AN_FK_NORMAL, 0));
  vm->pc++;
  NEXT;

  CASE (OP_CALL_LOCAL)
  CHECK (var_get (vm, 0, b, &c));
  goto do_call;

  CASE (OP_CALL_FREE)
  CHECK (var_get (vm, (uint32_t)b >> 8, (uint32_t)b & 0xFFu, &c));
  goto do_call;

  CASE (OP_CALL_GLOBAL)
  if (b >= vm->prog->nglobals)
    return vm_fail (vm, AN_E_INTERNAL, "global index", b);
  c = vm->globals[b];
  goto do_call;

  CASE (OP_CALL_FN)
  if (__builtin_expect (b < nfns, 1))
  {
    const an_fn *fn = &fns[b];
    if (__builtin_expect (fn->opt == fn->arity && a == fn->arity
                            && vm->depth < vm->cfg.depth_limit
                            && vm->sp >= (uint32_t)a + AN_FH,
                          1))
    {
      uint32_t f = vm->sp - (uint32_t)a - AN_FH;
      if (__builtin_expect (is_frame (vm, f)
                              && f + AN_FH + (uint32_t)fn->max_stack
                                   <= vm->stack_cap,
                            1))
      {
        vm->stack[f].v = vm->pc + 1u;
        vm->depth++;
        vm->fp = f;
        vm->base = f + AN_FH;
        vm->clo = 0u;
        vm->pc = fn->entry;
        NEXT;
      }
    }
  }
  c = an_mk (AN_T_PROC, 0, b);
  goto do_call;

do_call:
{
  uint32_t f;
  if (vm->sp < (uint32_t)a + AN_FH)
    return vm_fail (vm, AN_E_INTERNAL, "call underflow", a);
  f = vm->sp - a - AN_FH;
  if (!is_frame (vm, f))
    return vm_fail (vm, AN_E_INTERNAL, "call without header", f);
  vm->stack[f].v = vm->pc + 1u;
  CHECK (call_at (vm, c, f, a));
  NEXT;
}

  CASE (OP_TCALL_LOCAL)
  CHECK (var_get (vm, 0, b, &c));
  goto do_tcall;

  CASE (OP_TCALL_FREE)
  CHECK (var_get (vm, (uint32_t)b >> 8, (uint32_t)b & 0xFFu, &c));
  goto do_tcall;

  CASE (OP_TCALL_GLOBAL)
  if (b >= vm->prog->nglobals)
    return vm_fail (vm, AN_E_INTERNAL, "global index", b);
  c = vm->globals[b];
  goto do_tcall;

  CASE (OP_TCALL_FN)
  if (__builtin_expect (b < nfns && vm->fp != AN_NOFP, 1))
  {
    const an_fn *fn = &fns[b];
    if (__builtin_expect (
          fn->opt == fn->arity && a == fn->arity && vm->sp >= (uint32_t)a
            && vm->base == vm->fp + AN_FH
            && !(vm->stack[vm->fp].f == AN_FK_NORMAL
                 && ret_is_trivial (ir, ir_len, vm->stack[vm->fp].v)),
          1))
    {
      uint32_t src = vm->sp - (uint32_t)a;
      if (__builtin_expect (vm->base <= src
                              && vm->base + (uint32_t)fn->max_stack
                                   <= vm->stack_cap,
                            1))
      {
        if (src != vm->base)
        {
          uint32_t i;
          for (i = 0u; i < (uint32_t)a; i++)
          {
            an_obj moved = vm->stack[src + i];
            an_gc_root_barrier (vm, moved);
            vm->stack[vm->base + i] = moved;
          }
        }
        vm->sp = vm->base + (uint32_t)a;
        vm->clo = 0u;
        vm->pc = fn->entry;
        NEXT;
      }
    }
  }
  c = an_mk (AN_T_PROC, 0, b);
  goto do_tcall;

do_tcall:
  CHECK (tail_call (vm, c, a));
  NEXT;

  CASE (OP_JMP)
  vm->pc = b;
#if !defined(AN_KERNEL)
  if (vm->booted && vm->actor_count > 1u && --vm->actor_quantum == 0u)
  {
    vm->actors[vm->cur_actor].state = AN_ACTOR_READY;
    CHECK (actor_schedule (vm));
  }
#endif
  NEXT;

  CASE (OP_FJMP)
  CHECK (pop (vm, &o));
  vm->pc = an_is_false (o) ? (uint32_t)b : vm->pc + 1u;
#if !defined(AN_KERNEL)
  if (vm->booted && vm->actor_count > 1u && --vm->actor_quantum == 0u)
  {
    vm->actors[vm->cur_actor].state = AN_ACTOR_READY;
    CHECK (actor_schedule (vm));
  }
#endif
  NEXT;

  CASE (OP_PRIM)
  {
    uint32_t ar;
    if (b >= AN_PRIM_COUNT)
      return vm_fail (vm, AN_E_INTERNAL, "primitive number", b);
    switch (b)
    {
#if !defined(AN_KERNEL)
    case 7:
      CHECK (start_apply (vm, vm->pc + 1u));
      NEXT;
    case 18:
      CHECK (start_iter (vm, AN_FK_FOREACH, vm->pc + 1u));
      NEXT;
    case 19:
      CHECK (start_iter (vm, AN_FK_MAP, vm->pc + 1u));
      NEXT;
    case 45:
      CHECK (start_handler (vm, vm->pc + 1u));
      NEXT;
    case 47:
      CHECK (pop (vm, &o));
      CHECK (do_raise_continuable (vm, o, vm->pc + 1u));
      NEXT;
    case 54:
      CHECK (start_dwind (vm, vm->pc + 1u));
      NEXT;
    case 200:
      CHECK (start_wrapped (vm, AN_FK_CWV, vm->pc + 1u));
      NEXT;
    case 201:
      CHECK (start_wrapped (vm, AN_FK_GUARD, vm->pc + 1u));
      NEXT;
    case 26: /* usleep: suspend current actor when >1 actors exist */
      if (vm->booted && vm->actor_count > 1u)
      {
        int32_t us;
        CHECK (pop (vm, &o));
        if (o.t != AN_T_INT)
          return vm_fail (vm, AN_E_TYPE, "usleep expects integer", o.t);
        us = an_int_val (o);
        if (us < 0)
          return vm_fail (vm, AN_E_RANGE, "usleep negative", (uint32_t)us);
        vm->actors[vm->cur_actor].wake_ns
          = os_time_ns () + (uint64_t)us * 1000u;
        vm->actors[vm->cur_actor].state = AN_ACTOR_BLOCKED_TIMER;
        vm->pc++;
        CHECK (actor_schedule (vm));
        NEXT;
      }
      break;
    case 206: /* actor-spawn (thunk) */
      CHECK (pop (vm, &o));
      CHECK (actor_spawn_impl (vm, o, vm->pc + 1u));
      NEXT;
    case 207: /* actor-self () */
      CHECK (push (vm, an_int ((int32_t)vm->cur_actor)));
      vm->pc++;
      NEXT;
    case 208: /* actor-send! (pid msg) */
    {
      an_obj pid_obj;
      CHECK (pop (vm, &o));
      CHECK (pop (vm, &pid_obj));
      if (pid_obj.t != AN_T_INT)
        return vm_fail (vm, AN_E_TYPE, "actor-send! expects integer pid",
                        pid_obj.t);
      if (an_int_val (pid_obj) < 0)
        CHECK (push (vm, an_false ()));
      else
        CHECK (push (
          vm, an_bool (actor_deliver (vm, (uint32_t)an_int_val (pid_obj), o))));
      vm->pc++;
      NEXT;
    }
    case 209: /* actor-recv! (timeout-ms) */
    {
      int32_t to_ms;
      an_actor *ac = &vm->actors[vm->cur_actor];
      CHECK (pop (vm, &o));
      if (o.t != AN_T_INT)
        return vm_fail (vm, AN_E_TYPE, "actor-recv! expects integer timeout",
                        o.t);
      to_ms = an_int_val (o);
      actor_drain_events (vm, 0u);
      if (ac->mbox_count > 0u)
      {
        an_obj msg = ac->mbox[ac->mbox_head];
        ac->mbox_head = (uint8_t)((ac->mbox_head + 1u) % AN_MAILBOX_CAP);
        ac->mbox_count--;
        CHECK (push (vm, msg));
        vm->pc++;
        NEXT;
      }
      if (to_ms == 0)
      {
        CHECK (push (vm, an_false ()));
        vm->pc++;
        NEXT;
      }
      ac->wake_ns
        = (to_ms > 0) ? (os_time_ns () + (uint64_t)to_ms * 1000000u) : 0u;
      ac->state = AN_ACTOR_BLOCKED_RECV;
      vm->pc++;
      CHECK (actor_schedule (vm));
      NEXT;
    }
    case 210: /* actor-yield! () */
      CHECK (push (vm, an_unspec ()));
      vm->pc++;
      if (vm->booted && vm->actor_count > 1u)
      {
        vm->actors[vm->cur_actor].state = AN_ACTOR_READY;
        CHECK (actor_schedule (vm));
      }
      NEXT;
    case 211: /* actor-watch-irq! (pin flags) */
    {
      an_obj flags_obj, pin_obj;
      int32_t pin, flags, rc;
      CHECK (pop (vm, &flags_obj));
      CHECK (pop (vm, &pin_obj));
      if (pin_obj.t != AN_T_INT || flags_obj.t != AN_T_INT)
        return vm_fail (vm, AN_E_TYPE, "actor-watch-irq! expects integers",
                        pin_obj.t);
      pin = an_int_val (pin_obj);
      flags = an_int_val (flags_obj);
      if (pin < 0 || pin >= 32 || flags < 0)
        return vm_fail (vm, AN_E_RANGE, "actor-watch-irq! range",
                        (uint32_t)pin);
      rc = os_irq_watch ((uint32_t)pin, (uint32_t)flags, vm->cur_actor);
      if (rc == AN_VOS_ENOTSUP)
        return vm_fail (vm, AN_E_UNSUPPORTED, "actor-watch-irq!", b);
      if (rc == AN_VOS_OK)
      {
        if (flags == 0)
          vm->actors[vm->cur_actor].irq_watch_mask &= ~(1u << (uint32_t)pin);
        else
          vm->actors[vm->cur_actor].irq_watch_mask |= (1u << (uint32_t)pin);
      }
      CHECK (push (vm, an_bool (rc == AN_VOS_OK)));
      vm->pc++;
      NEXT;
    }
#endif
    case 2: /* + (safe int32 fast path) */
      if (vm->sp >= 2u && vm->stack[vm->sp - 2u].t == AN_T_INT
          && vm->stack[vm->sp - 1u].t == AN_T_INT)
      {
        int32_t res;
        if (!__builtin_add_overflow (an_int_val (vm->stack[vm->sp - 2u]),
                                     an_int_val (vm->stack[vm->sp - 1u]), &res))
        {
          vm->stack[vm->sp - 2u] = an_int (res);
          vm->sp--;
          vm->pc++;
          NEXT;
        }
      }
      break;
    case 3: /* - (safe int32 fast path) */
      if (vm->sp >= 2u && vm->stack[vm->sp - 2u].t == AN_T_INT
          && vm->stack[vm->sp - 1u].t == AN_T_INT)
      {
        int32_t res;
        if (!__builtin_sub_overflow (an_int_val (vm->stack[vm->sp - 2u]),
                                     an_int_val (vm->stack[vm->sp - 1u]), &res))
        {
          vm->stack[vm->sp - 2u] = an_int (res);
          vm->sp--;
          vm->pc++;
          NEXT;
        }
      }
      break;
    case 4: /* * (safe int32 fast path) */
      if (vm->sp >= 2u && vm->stack[vm->sp - 2u].t == AN_T_INT
          && vm->stack[vm->sp - 1u].t == AN_T_INT)
      {
        int32_t res;
        if (!__builtin_mul_overflow (an_int_val (vm->stack[vm->sp - 2u]),
                                     an_int_val (vm->stack[vm->sp - 1u]), &res))
        {
          vm->stack[vm->sp - 2u] = an_int (res);
          vm->sp--;
          vm->pc++;
          NEXT;
        }
      }
      break;
    case 8: /* not */
      if (vm->sp >= 1u)
      {
        vm->stack[vm->sp - 1u] = an_bool (an_is_false (vm->stack[vm->sp - 1u]));
        vm->pc++;
        NEXT;
      }
      break;
    case 9: /* = (int32 fast path) */
      if (vm->sp >= 2u && vm->stack[vm->sp - 2u].t == AN_T_INT
          && vm->stack[vm->sp - 1u].t == AN_T_INT)
      {
        vm->stack[vm->sp - 2u]
          = an_bool (an_int_val (vm->stack[vm->sp - 2u])
                     == an_int_val (vm->stack[vm->sp - 1u]));
        vm->sp--;
        vm->pc++;
        NEXT;
      }
      break;
    case 10: /* < (int32 fast path) */
      if (vm->sp >= 2u && vm->stack[vm->sp - 2u].t == AN_T_INT
          && vm->stack[vm->sp - 1u].t == AN_T_INT)
      {
        vm->stack[vm->sp - 2u]
          = an_bool (an_int_val (vm->stack[vm->sp - 2u])
                     < an_int_val (vm->stack[vm->sp - 1u]));
        vm->sp--;
        vm->pc++;
        NEXT;
      }
      break;
    case 11: /* > (int32 fast path) */
      if (vm->sp >= 2u && vm->stack[vm->sp - 2u].t == AN_T_INT
          && vm->stack[vm->sp - 1u].t == AN_T_INT)
      {
        vm->stack[vm->sp - 2u]
          = an_bool (an_int_val (vm->stack[vm->sp - 2u])
                     > an_int_val (vm->stack[vm->sp - 1u]));
        vm->sp--;
        vm->pc++;
        NEXT;
      }
      break;
    case 12: /* <= (int32 fast path) */
      if (vm->sp >= 2u && vm->stack[vm->sp - 2u].t == AN_T_INT
          && vm->stack[vm->sp - 1u].t == AN_T_INT)
      {
        vm->stack[vm->sp - 2u]
          = an_bool (an_int_val (vm->stack[vm->sp - 2u])
                     <= an_int_val (vm->stack[vm->sp - 1u]));
        vm->sp--;
        vm->pc++;
        NEXT;
      }
      break;
    case 13: /* >= (int32 fast path) */
      if (vm->sp >= 2u && vm->stack[vm->sp - 2u].t == AN_T_INT
          && vm->stack[vm->sp - 1u].t == AN_T_INT)
      {
        vm->stack[vm->sp - 2u]
          = an_bool (an_int_val (vm->stack[vm->sp - 2u])
                     >= an_int_val (vm->stack[vm->sp - 1u]));
        vm->sp--;
        vm->pc++;
        NEXT;
      }
      break;
    case 32: /* car (pair fast path) */
      if (vm->sp >= 1u && vm->stack[vm->sp - 1u].t == AN_T_PAIR)
      {
        an_obj res = an_car (vm, vm->stack[vm->sp - 1u]);
        an_gc_root_barrier (vm, res);
        vm->stack[vm->sp - 1u] = res;
        vm->pc++;
        NEXT;
      }
      break;
    case 33: /* cdr (pair fast path) */
      if (vm->sp >= 1u && vm->stack[vm->sp - 1u].t == AN_T_PAIR)
      {
        an_obj res = an_cdr (vm, vm->stack[vm->sp - 1u]);
        an_gc_root_barrier (vm, res);
        vm->stack[vm->sp - 1u] = res;
        vm->pc++;
        NEXT;
      }
      break;
    case 40: /* null? */
      if (vm->sp >= 1u)
      {
        vm->stack[vm->sp - 1u]
          = an_bool (vm->stack[vm->sp - 1u].t == AN_T_NULL);
        vm->pc++;
        NEXT;
      }
      break;
    case 41: /* pair? */
      if (vm->sp >= 1u)
      {
        vm->stack[vm->sp - 1u]
          = an_bool (vm->stack[vm->sp - 1u].t == AN_T_PAIR);
        vm->pc++;
        NEXT;
      }
      break;
    case 46:
      CHECK (pop (vm, &o));
      CHECK (do_raise (vm, o));
      NEXT;
    case 48:
      if (vm->sp < 2u)
        return vm_fail (vm, AN_E_INTERNAL, "primitive underflow", b);
      st = an_prim_call (vm, 48, &vm->stack[vm->sp - 2u], &o);
      if (st != AN_OK)
        return vm_fail (vm, st, "error", b);
      vm->sp -= 2u;
      CHECK (do_raise (vm, o));
      NEXT;
    case 195: /* vector-ref (safe fast path) */
      if (vm->sp >= 2u && vm->stack[vm->sp - 2u].t == AN_T_VECTOR
          && vm->stack[vm->sp - 1u].t == AN_T_INT)
      {
        an_obj vec = vm->stack[vm->sp - 2u];
        int32_t idx = an_int_val (vm->stack[vm->sp - 1u]);
        if (idx >= 0 && (uint32_t)idx < (uint32_t)vec.x)
        {
          an_obj res = an_heap_get (vm, vec.v, 2u * (uint32_t)idx);
          an_gc_root_barrier (vm, res);
          vm->stack[vm->sp - 2u] = res;
          vm->sp--;
          vm->pc++;
          NEXT;
        }
      }
      break;
    case 196: /* vector-set! (safe fast path) */
      if (vm->sp >= 3u && vm->stack[vm->sp - 3u].t == AN_T_VECTOR
          && vm->stack[vm->sp - 2u].t == AN_T_INT)
      {
        an_obj vec = vm->stack[vm->sp - 3u];
        int32_t idx = an_int_val (vm->stack[vm->sp - 2u]);
        if (idx >= 0 && (uint32_t)idx < (uint32_t)vec.x)
        {
          an_heap_set (vm, vec.v, 2u * (uint32_t)idx, vm->stack[vm->sp - 1u]);
          vm->stack[vm->sp - 3u] = an_unspec ();
          vm->sp -= 2u;
          vm->pc++;
          NEXT;
        }
      }
      break;
    default:
      break;
    }
    ar = an_prim_arity[b];
    if (vm->sp < ar)
      return vm_fail (vm, AN_E_INTERNAL, "primitive underflow", b);
    st = an_prim_call (vm, b, &vm->stack[vm->sp - ar], &o);
    if (st != AN_OK)
      return vm_fail (vm, st, an_prim_name[b], b);
    vm->sp -= ar;
    CHECK (push (vm, o));
    vm->pc++;
    NEXT;
  }

  CASE (OP_RET)
  if (__builtin_expect (
        vm->sp > 0u && vm->fp != AN_NOFP && is_frame (vm, vm->fp), 1))
  {
    uint32_t f = vm->fp;
    o = vm->stack[--vm->sp];
    vm->pc = vm->stack[f].v;
    vm->fp = vm->stack[f].x;
    vm->base = vm->stack[f + 1u].x;
    vm->clo = vm->stack[f + 1u].v;
    if (__builtin_expect (vm->clo != 0u, 0))
      an_gc_ref_barrier (vm, vm->clo);
    vm->sp = f;
    if (vm->depth > 0u)
      vm->depth--;
    an_gc_root_barrier (vm, o);
    vm->stack[vm->sp++] = o;
    NEXT;
  }
  CHECK (pop (vm, &o));
  CHECK (do_return (vm, o));
  NEXT;

  CASE (OP_POP)
  CHECK (pop (vm, &o));
  vm->pc++;
  NEXT;

  CASE (OP_CLOSURE)
  if (b >= vm->prog->nfns)
    return vm_fail (vm, AN_E_INTERNAL, "closure function", b);
  CHECK (build_closure (vm, (uint32_t)a >> 4, (uint32_t)a & 0xFu, b));
  vm->pc++;
  NEXT;

  CASE (OP_FALSE)
  CHECK (push (vm, an_false ()));
  vm->pc++;
  NEXT;

  CASE (OP_TRUE)
  CHECK (push (vm, an_true ()));
  vm->pc++;
  NEXT;

  CASE (OP_NULL)
  CHECK (push (vm, an_null ()));
  vm->pc++;
  NEXT;

  CASE (OP_UNSPEC)
  CHECK (push (vm, an_unspec ()));
  vm->pc++;
  NEXT;

  CASE (OP_CHAR)
  CHECK (push (vm, an_mk (AN_T_CHAR, 0, b)));
  vm->pc++;
  NEXT;

  CASE (OP_SYMBOL)
  CASE (OP_INT)
  CASE (OP_STRING)
  CASE (OP_KEYWORD)
  CASE (OP_REAL)
  {
    static const uint8_t tags[5]
      = {AN_T_SYMBOL, AN_T_INT, AN_T_STRING, AN_T_KEYWORD, AN_T_REAL};
    uint32_t k = (op == OP_SYMBOL)    ? 0u
                 : (op == OP_INT)     ? 1u
                 : (op == OP_STRING)  ? 2u
                 : (op == OP_KEYWORD) ? 3u
                                      : 4u;
    if (b >= pool_len)
      return vm_fail (vm, AN_E_INTERNAL, "pool index", b);
    CHECK (push (vm, an_mk (tags[k], 0, pool[b])));
    vm->pc++;
    NEXT;
  }

  CASE (OP_PROC)
  if (b >= vm->prog->nfns)
    return vm_fail (vm, AN_E_INTERNAL, "procedure index", b);
  CHECK (push (
    vm, an_mk (AN_T_PROC,
               (uint16_t)(vm->prog->fns[b].arity | (vm->prog->fns[b].opt << 8)),
               b)));
  vm->pc++;
  NEXT;

  CASE (OP_PRIMOBJ)
  CHECK (push (vm, an_mk (AN_T_PRIM, 0, b)));
  vm->pc++;
  NEXT;

  CASE (OP_PAIR)
  {
    an_obj p;
    if (vm->sp < 2u)
      return vm_fail (vm, AN_E_INTERNAL, "pair underflow", 0);
    st = an_cons (vm, vm->stack[vm->sp - 2u], vm->stack[vm->sp - 1u], &p);
    if (st != AN_OK)
      return vm_fail (vm, st, "pair literal", 0);
    vm->sp -= 2u;
    CHECK (push (vm, p));
    vm->pc++;
    NEXT;
  }

  CASE (OP_LIST)
  CHECK (build_list (vm, b));
  vm->pc++;
  NEXT;

  CASE (OP_VECTOR)
  CHECK (build_vector (vm, b));
  vm->pc++;
  NEXT;

  CASE (OP_RAT)
  if (b >= pool_len)
    return vm_fail (vm, AN_E_INTERNAL, "pool index", b);
  CHECK (push (vm, an_mk (a != 0u ? AN_T_RAT_NEG : AN_T_RAT_POS, 0, pool[b])));
  vm->pc++;
  NEXT;

  CASE (OP_CPX)
  if (b >= pool_len)
    return vm_fail (vm, AN_E_INTERNAL, "pool index", b);
  CHECK (push (vm, an_mk (AN_T_CPX, 0, pool[b])));
  vm->pc++;
  NEXT;

  CASE (OP_CPXI)
  {
    uint32_t ref;
    if ((uint32_t)b + 1u >= pool_len)
      return vm_fail (vm, AN_E_INTERNAL, "pool index", b);
    ref = an_alloc (vm, AN_HK_FLOAT2, 2);
    if (ref == 0u)
      return vm_fail (vm, AN_E_HEAP, "heap exhausted", 0);
    an_heap_set_word (vm, ref, 0, pool[b]);
    an_heap_set_word (vm, ref, 1, pool[b + 1u]);
    CHECK (push (vm, an_mk (AN_T_CPX_INEXACT, 0, ref)));
    vm->pc++;
    NEXT;
  }

  CASE (OP_BV)
  if ((uint32_t)b + 1u >= pool_len)
    return vm_fail (vm, AN_E_INTERNAL, "pool index", b);
  CHECK (push (vm, an_mk (AN_T_BV, (uint16_t)pool[b + 1u], pool[b])));
  vm->pc++;
  NEXT;

  CASE (OP_MBV)
  if ((uint32_t)b + 1u >= pool_len)
    return vm_fail (vm, AN_E_INTERNAL, "pool index", b);
  CHECK (build_bytes (vm, AN_T_MBV, pool[b], pool[b + 1u]));
  vm->pc++;
  NEXT;

  CASE (OP_HALT)
#if !defined(AN_KERNEL)
  if (vm->booted && vm->actor_stacks != NULL)
  {
    an_obj res = (vm->sp > 0u) ? vm->stack[vm->sp - 1u] : an_unspec ();
    st = actor_finish_current (vm, res);
    if (st == AN_OK)
      NEXT;
    return st;
  }
#endif
  return AN_HALT;

  DISPATCH_END
}

/* ---------------------------------------------------------------- */
/* VM lifecycle                                                       */
/* ---------------------------------------------------------------- */

an_status an_vm_init (an_vm *vm, an_prog *p, const an_config *cfg)
{
  uint32_t n, i;
  an_status st;
  an_memset (vm, 0, sizeof (*vm));
  vm->prog = p;
  vm->cfg = *cfg;
  vm->stack_cap = cfg->stack_slots;
  if (vm->stack_cap > AN_MAX_STACK)
    vm->stack_cap = AN_MAX_STACK;
  if (vm->stack_cap < 16u || cfg->depth_limit == 0u)
    return AN_E_NOMEM;
  vm->stack = (an_obj *)os_malloc ((size_t)vm->stack_cap * sizeof (an_obj));
  n = (p->nglobals == 0u) ? 1u : p->nglobals;
  vm->globals = (an_obj *)os_malloc ((size_t)n * sizeof (an_obj));
  if (vm->stack == NULL || vm->globals == NULL)
  {
    an_vm_fini (vm);
    return AN_E_NOMEM;
  }
#if !defined(AN_KERNEL)
  vm->main_stack = vm->stack;
  vm->main_stack_cap = vm->stack_cap;
  if (cfg->tier == AN_TIER_FULL && AN_MAX_ACTORS > 1u)
  {
    vm->actor_stacks = (an_obj *)os_malloc ((size_t)(AN_MAX_ACTORS - 1u)
                                            * AN_ACTOR_STACK * sizeof (an_obj));
    if (vm->actor_stacks == NULL)
    {
      an_vm_fini (vm);
      return AN_E_NOMEM;
    }
  }
  actor_reset_all (vm);
#endif
  /*@ loop variant n - i; */
  for (i = 0; i < n; i++)
    vm->globals[i] = an_unspec ();
  st = an_heap_init_ex (vm, cfg->heap_bytes, cfg->scratch_bytes);
  vm->dyn_syms = an_null ();
#if AN_FEAT_PORTS
  if (st == AN_OK)
    st = an_port_init_defaults (vm);
#endif
  if (st == AN_OK)
    st = an_learn_init (vm);
  if (st != AN_OK)
  {
    an_vm_fini (vm);
    return st;
  }
  return AN_OK;
}

void an_vm_fini (an_vm *vm)
{
#if !defined(AN_KERNEL)
  {
    uint32_t i;
    for (i = 0u; i < AN_MAX_ACTORS; i++)
      actor_detach_irqs (vm, (uint8_t)i);
  }
  if (vm->actor_stacks)
    os_free (vm->actor_stacks);
  if (vm->main_stack)
    os_free (vm->main_stack);
  vm->actor_stacks = NULL;
  vm->main_stack = NULL;
#else
  if (vm->stack)
    os_free (vm->stack);
#endif
  if (vm->globals)
    os_free (vm->globals);
  if (vm->heap)
    os_free (vm->heap);
  an_learn_fini (vm);
  vm->stack = NULL;
  vm->globals = NULL;
  vm->heap = NULL;
  vm->model = NULL;
  vm->tensor_arena = NULL;
  vm->tensor_arena_bytes = 0u;
}

an_status an_vm_attach_model (an_vm *vm, const an_model_info *model,
                              uint8_t *arena, uint32_t arena_bytes)
{
  if (model == NULL)
  {
    vm->model = NULL;
    vm->tensor_arena = NULL;
    vm->tensor_arena_bytes = 0u;
    return AN_OK;
  }
  if (model->model == NULL || arena == NULL
      || arena_bytes < model->scratch_bytes)
    return AN_E_RANGE;
  vm->model = model;
  vm->tensor_arena = arena;
  vm->tensor_arena_bytes = arena_bytes;
  return AN_OK;
}

static void reset_regs (an_vm *vm, uint32_t entry)
{
  vm->pc = entry;
  vm->sp = 0;
  vm->fp = AN_NOFP;
  vm->base = 0;
  vm->clo = 0;
  vm->depth = 0;
  vm->nroots = 0;
}

/* Run, and in the full tier turn a run-time error inside a guard or
 * with-exception-handler into a raised error object (message: the error
 * text, irritants: '()), so Scheme code can catch errors such as
 * (car '()).  Errors of the VM's own limits (budget, stack, depth, heap)
 * and internal errors are never caught. */
#if !defined(AN_KERNEL)
/* ---------------------------------------------------------------- */
/* Lightweight actors (one-shot fixed stacklets + bounded mailboxes) */
/* ---------------------------------------------------------------- */

static void actor_save (an_vm *vm)
{
  an_actor *ac = &vm->actors[vm->cur_actor];
  ac->stack = vm->stack;
  ac->stack_cap = vm->stack_cap;
  ac->pc = vm->pc;
  ac->sp = vm->sp;
  ac->fp = vm->fp;
  ac->base = vm->base;
  ac->clo = vm->clo;
  an_gc_ref_barrier (vm, ac->clo);
  ac->depth = vm->depth;
}

static void actor_load (an_vm *vm, uint8_t pid)
{
  an_actor *ac = &vm->actors[pid];
  vm->cur_actor = pid;
  vm->stack = ac->stack;
  vm->stack_cap = ac->stack_cap;
  vm->pc = ac->pc;
  vm->sp = ac->sp;
  vm->fp = ac->fp;
  vm->base = ac->base;
  vm->clo = ac->clo;
  an_gc_ref_barrier (vm, vm->clo);
  vm->depth = ac->depth;
  ac->state = AN_ACTOR_RUNNING;
  vm->actor_quantum = AN_ACTOR_QUANTUM;
}

static void actor_detach_irqs (an_vm *vm, uint8_t pid)
{
  uint32_t mask = vm->actors[pid].irq_watch_mask;
  uint32_t pin;
  for (pin = 0u; pin < 32u && mask != 0u; pin++)
  {
    if (mask & (1u << pin))
    {
      (void)os_irq_watch (pin, AN_IRQ_NONE, 0u);
      mask &= ~(1u << pin);
    }
  }
  vm->actors[pid].irq_watch_mask = 0u;
}

static void actor_reset_all (an_vm *vm)
{
  uint32_t i;
  for (i = 0u; i < AN_MAX_ACTORS; i++)
  {
    actor_detach_irqs (vm, (uint8_t)i);
    vm->actors[i].state = AN_ACTOR_DEAD;
    vm->actors[i].mbox_head = 0u;
    vm->actors[i].mbox_count = 0u;
    vm->actors[i].wake_ns = 0u;
    vm->actors[i].pc = 0u;
    vm->actors[i].sp = 0u;
    vm->actors[i].fp = AN_NOFP;
    vm->actors[i].base = 0u;
    vm->actors[i].clo = 0u;
    vm->actors[i].depth = 0u;
    if (i == 0u)
    {
      vm->actors[0].stack = vm->main_stack;
      vm->actors[0].stack_cap = vm->main_stack_cap;
    }
    else if (vm->actor_stacks != NULL)
    {
      vm->actors[i].stack = vm->actor_stacks + (i - 1u) * AN_ACTOR_STACK;
      vm->actors[i].stack_cap = AN_ACTOR_STACK;
    }
  }
  vm->stack = vm->main_stack;
  vm->stack_cap = vm->main_stack_cap;
  vm->cur_actor = 0u;
  vm->actors[0].state = AN_ACTOR_RUNNING;
  vm->actor_count = 1u;
  vm->actor_quantum = AN_ACTOR_QUANTUM;
  vm->main_done = false;
  vm->main_result = an_unspec ();
}

static bool actor_deliver (an_vm *vm, uint32_t pid, an_obj msg)
{
  an_actor *ac;
  if (pid >= AN_MAX_ACTORS)
    return false;
  ac = &vm->actors[pid];
  if (ac->state == AN_ACTOR_DEAD)
    return false;
  if (ac->state == AN_ACTOR_BLOCKED_RECV)
  {
    if (ac->sp >= ac->stack_cap)
      return false;
    an_gc_root_barrier (vm, msg);
    ac->stack[ac->sp++] = msg;
    ac->wake_ns = 0u;
    ac->state = AN_ACTOR_READY;
    return true;
  }
  if (ac->mbox_count >= AN_MAILBOX_CAP)
    return false;
  an_gc_root_barrier (vm, msg);
  ac->mbox[((uint32_t)ac->mbox_head + ac->mbox_count) % AN_MAILBOX_CAP] = msg;
  ac->mbox_count++;
  return true;
}

static void actor_drain_events (an_vm *vm, uint32_t wait_ms)
{
  uint32_t pid = 0u, pin = 0u, edge = 0u;
  uint64_t now;
  uint32_t i;

  if (os_event_pop (&pid, &pin, &edge, wait_ms) == 1)
  {
    int32_t packed = (int32_t)((pin << 8) | (edge & 0xFFu));
    (void)actor_deliver (vm, pid, an_int (packed));
    while (os_event_pop (&pid, &pin, &edge, 0u) == 1)
    {
      packed = (int32_t)((pin << 8) | (edge & 0xFFu));
      (void)actor_deliver (vm, pid, an_int (packed));
    }
  }

  now = os_time_ns ();
  for (i = 0u; i < AN_MAX_ACTORS; i++)
  {
    an_actor *ac = &vm->actors[i];
    if ((ac->state == AN_ACTOR_BLOCKED_TIMER
         || ac->state == AN_ACTOR_BLOCKED_RECV)
        && ac->wake_ns != 0u && now >= ac->wake_ns)
    {
      an_obj val
        = (ac->state == AN_ACTOR_BLOCKED_RECV) ? an_false () : an_unspec ();
      if (ac->sp < ac->stack_cap)
      {
        ac->stack[ac->sp++] = val;
        ac->wake_ns = 0u;
        ac->state = AN_ACTOR_READY;
      }
    }
  }
}

/* Switch to the next READY actor.  Returns AN_OK when switched, AN_HALT when
 * all actors have exited, or an error on deadlock. */
static an_status actor_schedule (an_vm *vm)
{
  uint32_t start = vm->cur_actor;
  uint32_t k, i;

  actor_save (vm);

  for (;;)
  {
    bool has_live = false;
    bool has_timer = false;
    bool has_irq = false;
    uint64_t now, min_wait_ns = 0u;
    uint32_t wait_ms;

    actor_drain_events (vm, 0u);

    for (k = 1u; k <= AN_MAX_ACTORS; k++)
    {
      uint8_t pid = (uint8_t)((start + k) % AN_MAX_ACTORS);
      if (vm->actors[pid].state == AN_ACTOR_READY)
      {
        actor_load (vm, pid);
        return AN_OK;
      }
    }

    now = os_time_ns ();
    for (i = 0u; i < AN_MAX_ACTORS; i++)
    {
      an_actor *ac = &vm->actors[i];
      if (ac->state == AN_ACTOR_DEAD)
        continue;
      has_live = true;
      if (ac->irq_watch_mask != 0u)
        has_irq = true;
      if (ac->wake_ns != 0u)
      {
        uint64_t rem = (ac->wake_ns > now) ? (ac->wake_ns - now) : 0u;
        if (!has_timer || rem < min_wait_ns)
        {
          min_wait_ns = rem;
          has_timer = true;
        }
      }
    }

    if (!has_live)
    {
      vm->result = vm->main_result;
      return AN_HALT;
    }
    if (!has_timer && !has_irq)
      return vm_fail (vm, AN_E_INTERNAL, "actor deadlock", 0);

    if (has_timer)
    {
      uint64_t ms = (min_wait_ns + 999999u) / 1000000u;
      if (ms == 0u)
        ms = 1u;
      if (ms > 20u)
        ms = 20u;
      wait_ms = (uint32_t)ms;
    }
    else
    {
      wait_ms = 20u;
    }
    actor_drain_events (vm, wait_ms);
  }
}

static an_status actor_finish_current (an_vm *vm, an_obj res)
{
  uint8_t pid = vm->cur_actor;
  actor_detach_irqs (vm, pid);
  vm->actors[pid].state = AN_ACTOR_DEAD;
  vm->actors[pid].mbox_count = 0u;
  vm->actors[pid].mbox_head = 0u;
  vm->actors[pid].wake_ns = 0u;
  if (vm->actor_count > 0u)
    vm->actor_count--;
  if (pid == 0u)
  {
    vm->main_done = true;
    an_gc_root_barrier (vm, res);
    vm->main_result = res;
  }
  if (vm->actor_count == 0u)
  {
    vm->result = vm->main_result;
    return AN_HALT;
  }
  return actor_schedule (vm);
}

static an_status actor_spawn_impl (an_vm *vm, an_obj thunk, uint32_t next_pc)
{
  uint8_t caller = vm->cur_actor;
  uint8_t pid = 0u;
  uint32_t i;
  an_status st;

  if (vm->actor_stacks == NULL)
    return vm_fail (vm, AN_E_UNSUPPORTED, "actors disabled", 0);
  if (thunk.t != AN_T_PROC && thunk.t != AN_T_CLOSURE)
    return vm_fail (vm, AN_E_TYPE, "actor-spawn expects procedure", thunk.t);

  for (i = 1u; i < AN_MAX_ACTORS; i++)
  {
    if (vm->actors[i].state == AN_ACTOR_DEAD)
    {
      pid = (uint8_t)i;
      break;
    }
  }
  if (pid == 0u)
    return push (vm, an_false ());

  if (!an_push_root (vm, thunk))
    return vm_fail (vm, AN_E_INTERNAL, "root stack full", 0);

  /* Advance caller past OP_PRIM and leave its stack ready for the pid return.
   */
  vm->pc = next_pc;
  actor_save (vm);
  vm->actors[caller].state = AN_ACTOR_READY;

  /* Bootstrap spawned actor on its fixed stacklet with AN_FK_TOP -> AN_PC_HALT.
   */
  vm->actors[pid].mbox_head = 0u;
  vm->actors[pid].mbox_count = 0u;
  vm->actors[pid].irq_watch_mask = 0u;
  vm->actors[pid].wake_ns = 0u;
  vm->actors[pid].sp = 0u;
  vm->actors[pid].fp = AN_NOFP;
  vm->actors[pid].base = 0u;
  vm->actors[pid].clo = 0u;
  vm->actors[pid].depth = 0u;
  vm->actors[pid].pc = 0u;
  actor_load (vm, pid);

  st = push_fh (vm, AN_FK_TOP, AN_PC_HALT);
  if (st == AN_OK)
    st = push (vm, an_mk (AN_T_PRIM, 0, 14));
  if (st == AN_OK)
    st = call_at (vm, thunk, 0u, 1u);

  if (st != AN_OK)
  {
    vm->actors[pid].state = AN_ACTOR_DEAD;
    actor_load (vm, caller);
    an_pop_roots (vm, 1);
    return st;
  }

  actor_save (vm);
  vm->actors[pid].state = AN_ACTOR_READY;
  vm->actor_count++;

  actor_load (vm, caller);
  an_pop_roots (vm, 1);
  return push (vm, an_int ((int32_t)pid));
}
#endif

static an_status run_catching (an_vm *vm)
{
#if defined(AN_KERNEL)
  return run (vm);
#else
  an_status st;
  uint32_t guard = 1u << 20;
  /*@ loop variant guard; */
  for (;;)
  {
    st = run (vm);
    if (guard > 0u && vm->prog->tier == AN_TIER_FULL
        && (st == AN_E_TYPE || st == AN_E_RANGE || st == AN_E_ARITY
            || st == AN_E_DIVZERO || st == AN_E_OVERFLOW)
        && handler_active (vm))
    {
      an_obj msg, args[3], err;
      char text[AN_ERRMSG + 32];
      uint32_t len = 0, i, k;
      const char *what = st == AN_E_TYPE      ? "wrong type"
                         : st == AN_E_RANGE   ? "out of range"
                         : st == AN_E_ARITY   ? "wrong number of arguments"
                         : st == AN_E_DIVZERO ? "division by zero"
                                              : "integer overflow";
      guard--;
      /* "<what failed>: <kind>"; vm_fail wrote "<what failed>: <number>" */
      /*@ loop variant AN_ERRMSG - len; */
      while (len < AN_ERRMSG && vm->errmsg[len] != '\0'
             && vm->errmsg[len] != ':')
      {
        text[len] = vm->errmsg[len];
        len++;
      }
      text[len++] = ':';
      text[len++] = ' ';
      /*@ loop variant 32 - k; */
      for (k = 0; what[k] != '\0' && k < 31u; k++)
        text[len++] = what[k];
      if (an_new_bytes (vm, AN_T_MSTRING, len, &msg) != AN_OK)
        return st;
      /*@ loop variant len - i; */
      for (i = 0; i < len; i++)
        an_heap_set_byte (vm, msg.v, i, (uint8_t)text[i]);
      args[0] = msg;
      args[1] = an_null ();
      args[2] = an_unspec ();
      if (!an_push_root (vm, msg))
        return st;
      i = (an_prim_call (vm, 48, args, &err) == AN_OK);
      an_pop_roots (vm, 1);
      if (!i)
        return st;
      vm->status = AN_OK;
      vm->errmsg[0] = '\0';
      st = do_raise (vm, err);
      if (st != AN_OK)
        return st;
      continue;
    }
    return st;
  }
#endif
}

an_status an_vm_boot (an_vm *vm)
{
  an_prog *p;
  an_status st;
  uint32_t i;

  if (vm == NULL || vm->prog == NULL || vm->stack == NULL
      || vm->globals == NULL)
    return AN_E_INTERNAL;
  p = vm->prog;
  vm->status = AN_OK;
  vm->errmsg[0] = '\0';
  vm->unlimited = (vm->cfg.budget == 0u);
  vm->budget = vm->cfg.budget;
  vm->event_in = NULL;
  vm->event_in_len = 0u;
  vm->event_sexp = NULL;
  vm->booted = false;

  /* global init: the values left on the stack become the globals */
  reset_regs (vm, p->fns[p->fn_init].entry);
  st = run_catching (vm);
  if (st != AN_HALT)
  {
    vm->status = st;
    return st;
  }
  if (vm->sp != p->nglobals)
    return vm_fail (vm, AN_E_INTERNAL, "global init left wrong depth", vm->sp);
  /*@ loop variant p->nglobals - i; */
  for (i = 0; i < p->nglobals; i++)
  {
    an_obj gval = vm->stack[i];
    an_gc_root_barrier (vm, gval);
    vm->globals[i] = gval;
  }
  vm->booted = true;
  vm->status = AN_OK;
  return AN_OK;
}

an_status an_vm_event (an_vm *vm, const uint8_t *in, uint32_t len,
                       const an_csexp *parsed)
{
  an_prog *p;
  an_status st;

  if (vm == NULL || vm->prog == NULL || !vm->booted)
    return AN_E_INTERNAL;
  p = vm->prog;
  vm->status = AN_OK;
  vm->errmsg[0] = '\0';
  vm->unlimited = (vm->cfg.budget == 0u);
  vm->budget = vm->cfg.budget;
  vm->event_in = in;
  vm->event_in_len = len;
  vm->event_sexp = parsed;

  reset_regs (vm, p->fns[p->fn_main].entry);
#if !defined(AN_KERNEL)
  actor_reset_all (vm);
#endif
  st = run_catching (vm);
  vm->event_in = NULL;
  vm->event_in_len = 0u;
  vm->event_sexp = NULL;
  if (st == AN_HALT)
  {
    st = AN_OK;
#if !defined(AN_KERNEL)
    if (vm->main_done)
      vm->result = vm->main_result;
    else
      vm->result = (vm->sp > 0u) ? vm->stack[vm->sp - 1u] : an_unspec ();
#else
    vm->result = (vm->sp > 0u) ? vm->stack[vm->sp - 1u] : an_unspec ();
#endif
  }
  else
  {
    vm->result = an_unspec ();
  }
  vm->status = st;
  return st;
}

an_status an_vm_run (an_vm *vm)
{
  an_status st = an_vm_boot (vm);
  if (st != AN_OK)
    return st;
  return an_vm_event (vm, NULL, 0u, NULL);
}

const char *an_status_name (an_status s)
{
  switch (s)
  {
  case AN_OK:
    return "ok";
  case AN_HALT:
    return "halt";
  case AN_E_FORMAT:
    return "format";
  case AN_E_SIG:
    return "signature";
  case AN_E_VERIFY:
    return "verify";
  case AN_E_NOMEM:
    return "nomem";
  case AN_E_HEAP:
    return "heap";
  case AN_E_STACK:
    return "stack";
  case AN_E_DEPTH:
    return "depth";
  case AN_E_BUDGET:
    return "budget";
  case AN_E_TYPE:
    return "type";
  case AN_E_RANGE:
    return "range";
  case AN_E_ARITY:
    return "arity";
  case AN_E_DIVZERO:
    return "divzero";
  case AN_E_OVERFLOW:
    return "overflow";
  case AN_E_RAISE:
    return "raise";
  case AN_E_UNSUPPORTED:
    return "unsupported";
  case AN_E_INTERNAL:
    return "internal";
  default:
    return "?";
  }
}

const char *an_op_name (uint8_t op)
{
  static const char *const names[OP__COUNT]
    = {"nop",         "local",      "local-set",   "free",       "free-set",
       "global",      "global-set", "frame",       "call-local", "call-free",
       "call-global", "call-fn",    "tcall-local", "tcall-free", "tcall-global",
       "tcall-fn",    "jmp",        "fjmp",        "prim",       "ret",
       "pop",         "closure",    "false",       "true",       "null",
       "unspec",      "char",       "symbol",      "int",        "string",
       "keyword",     "proc",       "primobj",     "pair",       "list",
       "vector",      "real",       "rat",         "cpx",        "cpxi",
       "bv",          "mbv",        "halt"};
  return (op < (uint8_t)OP__COUNT) ? names[op] : "?";
}

static uint32_t ir_to_dbg_pc (const an_prog *p, uint32_t ir_pc)
{
#if !defined(AN_KERNEL)
  if (p && p->ir_off && ir_pc < p->ir_len && p->ir_off[ir_pc] != 0xFFFFu)
    return (uint32_t)p->ir_off[ir_pc];
#else
  (void)p;
#endif
  return ir_pc;
}

uint32_t an_vm_backtrace (const an_vm *vm, uint32_t *pcs_out, uint32_t cap)
{
  uint32_t n = 0u, f;
  if (!vm || !pcs_out || cap == 0u)
    return 0u;
  pcs_out[n++] = ir_to_dbg_pc (vm->prog, vm->pc);
  f = vm->fp;
  while (n < cap && f != AN_NOFP && is_frame (vm, f))
  {
    an_obj a = vm->stack[f];
    if (a.v != AN_PC_RESUME && a.v != 0u)
    {
      uint32_t call_ir = (a.v > 0u) ? (a.v - 1u) : a.v;
      pcs_out[n++] = ir_to_dbg_pc (vm->prog, call_ir);
    }
    if (a.x >= f)
      break;
    f = a.x;
  }
  return n;
}

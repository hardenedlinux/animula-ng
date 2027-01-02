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
 * lef loader + bytecode verifier + IR translation.
 *
 * Pipeline (all bounded, single pass per stage):
 *   1. parse the lef header, copy the body, check segment sizes
 *   2. parse the symbol table in the memory segment
 *   3. decode the global-init and program segments linearly; every byte
 *      must belong to exactly one instruction
 *   4. discover functions (main, global init, procedure literals, closures)
 *   5. abstract interpretation per function over the control-flow graph:
 *      state = (depth above base, pending-prelude chain); states must be
 *      equal at every join; every pop is checked against the current
 *      pending frame; local references may not touch frame headers
 *   6. emit IR (one IR word per bytecode instruction) + constant pool
 *
 * Nothing is executed and nothing in the input is trusted.  A lef that
 * passes is memory-safe to run in the interpreter; the remaining checks
 * (types, arity of indirect calls, stack capacity, budget) are done at run
 * time on the paths the verifier cannot decide.
 */
#include "an_internal.h"
#include "prim_table.h"

/* decoded instruction kinds */
enum
{
  K_LOCAL = 1,
  K_LOCAL_SET,
  K_FREE,
  K_FREE_SET,
  K_GLOBAL,
  K_GLOBAL_SET,
  K_PRELUDE,
  K_CALL_LOCAL,
  K_CALL_FREE,
  K_CALL_GLOBAL,
  K_CALL_PROC,
  K_JMP,
  K_FJMP,
  K_PRIM,
  K_CLOSURE,
  K_OBJ,
  K_HALT
};

typedef struct dins
{
  uint8_t kind;
  uint8_t sub;  /* object type / prelude mode */
  uint16_t a;   /* offset, argc, arity, up */
  uint32_t b;   /* index, target, pn, value, body offset */
  uint32_t c;   /* second operand: den, length, opt, env */
  uint32_t len; /* encoded length in bytes */
} dins;

#define UNVISITED 0xFFFFu

typedef struct vctx
{
  an_prog *p;
  char *err;
  uint32_t errlen;
  uint32_t n;      /* total instructions */
  uint32_t gn;     /* instructions in the global segment */
  uint32_t *off;   /* body offset of each instruction */
  uint16_t *depth; /* abstract state: depth (UNVISITED if not yet) */
  uint16_t *pend;  /* abstract state: pending chain (0 = none) */
  uint16_t *owner; /* function index + 1 */
  uint32_t *work;
  uint32_t nwork;
} vctx;

static an_status fail (vctx *v, const char *msg, uint32_t num)
{
  an_set_err (v->err, v->errlen, msg, num);
  return AN_E_VERIFY;
}

/* Under Frama-C Eva with bounded input length EVA_LEN, dynamic allocations
 * with non-constant sizes produce variable-size bases whose guaranteed
 * validity is only min(size).  Allocating the proved upper bound while
 * asserting count <= eva_cap lets Eva prove every memory access without
 * changing production allocation sizes. */
static inline size_t ver_alloc_bytes (uint32_t count, uint32_t elem,
                                      uint32_t eva_cap)
{
#if defined(__FRAMAC__) && defined(EVA_LEN)
  /*@ assert count <= eva_cap; */
  (void)count;
  return (size_t)eva_cap * elem;
#else
  (void)eva_cap;
  return (size_t)count * elem;
#endif
}

/* ---------------------------------------------------------------- */
/* Decoding                                                           */
/* ---------------------------------------------------------------- */

/* Decode one instruction at body offset `at' within [seg, seg_end). */
static bool decode (const an_prog *p, uint32_t seg, uint32_t seg_end,
                    uint32_t at, dins *d)
{
  const uint8_t *b = p->body;
  uint32_t avail;
  uint8_t op, hi, lo;

  an_memset (d, 0, sizeof (*d));
  if (seg_end > p->body_len || at >= seg_end || at < seg)
    return false;
  avail = seg_end - at;
  op = b[at];
  hi = (uint8_t)(op >> 4);
  lo = (uint8_t)(op & 0xFu);

  switch (hi)
  {
  case 0x0:
  case 0x1:
    d->kind = K_LOCAL;
    d->a = (uint16_t)(lo + (hi == 1u ? 16u : 0u));
    d->len = 1;
    return true;
  case 0x4:
  case 0x5:
    d->kind = K_CALL_LOCAL;
    d->a = (uint16_t)(lo + (hi == 5u ? 16u : 0u));
    d->len = 1;
    return true;
  case 0x2:
  case 0x3:
  case 0x6:
  {
    uint8_t fr;
    if (avail < 2u || at + 1u >= p->body_len)
      return false;
    fr = b[at + 1u];
    d->kind = (hi == 2u) ? K_FREE : (hi == 3u) ? K_CALL_FREE : K_FREE_SET;
    d->b = (uint32_t)((lo << 2) | (fr >> 6)); /* offset */
    d->a = (uint16_t)(fr & 63u);              /* up */
    d->len = 2;
    return true;
  }
  case 0x7:
    if (avail < 2u || at + 1u >= p->body_len)
      return false;
    d->kind = K_LOCAL_SET;
    d->a = (uint16_t)(((uint32_t)lo << 8) | b[at + 1u]);
    d->len = 2;
    return true;
  case 0xA:
  {
    uint8_t x;
    if (avail < 2u || at + 1u >= p->body_len)
      return false;
    x = b[at + 1u];
    d->len = 2;
    switch (lo)
    {
    case 0:
      d->kind = K_PRELUDE;
      d->a = (uint16_t)(x >> 2);
      d->sub = (uint8_t)(x & 3u);
      return true;
    case 1:
      d->kind = K_LOCAL;
      d->a = (uint16_t)(x + 32u);
      return true;
    case 2:
      d->kind = K_CALL_LOCAL;
      d->a = (uint16_t)(x + 32u);
      return true;
    case 3:
      d->kind = K_GLOBAL_SET;
      d->b = x;
      return true;
    case 4:
      d->kind = K_GLOBAL;
      d->b = x;
      return true;
    case 5:
      d->kind = K_CALL_GLOBAL;
      d->b = x;
      return true;
    default:
      return false;
    }
  }
  case 0xB:
  {
    uint32_t v16;
    if (avail < 3u || at + 2u >= p->body_len)
      return false;
    v16 = an_be16 (&b[at + 1u]);
    d->len = 3;
    switch (lo)
    {
    case 0:
      d->kind = K_CALL_PROC;
      d->b = v16;
      return true;
    case 1:
      d->kind = K_FJMP;
      d->b = v16;
      return true;
    case 2:
      d->kind = K_JMP;
      d->b = v16;
      return true;
    case 4:
      d->kind = K_GLOBAL_SET;
      d->b = v16 + 256u;
      return true;
    case 5:
      d->kind = K_GLOBAL;
      d->b = v16 + 256u;
      return true;
    case 6:
      d->kind = K_CALL_GLOBAL;
      d->b = v16 + 256u;
      return true;
    default:
      return false; /* VEC_REF and reserved */
    }
  }
  case 0x8:
    if (avail < 4u || lo != 1u || at + 3u >= p->body_len)
      return false; /* only CLOSURE_ON_HEAP */
    d->kind = K_CLOSURE;
    d->a = (uint16_t)(b[at + 1u] >> 4);   /* arity */
    d->c = (uint32_t)(b[at + 1u] & 0xFu); /* env size */
    d->b = an_be16 (&b[at + 2u]);         /* entry */
    d->len = 4;
    return true;
  case 0xC:
    d->kind = K_PRIM;
    d->b = lo;
    d->len = 1;
    return true;
  case 0xD:
    if (avail < 2u || at + 1u >= p->body_len)
      return false;
    d->kind = K_PRIM;
    d->b = (((uint32_t)lo << 8) | b[at + 1u]) + 16u;
    d->len = 2;
    return true;
  case 0xE:
    d->kind = K_OBJ;
    switch (lo)
    {
    case 0:
      d->sub = AN_T_BOOL;
      d->b = 0;
      d->len = 1;
      return true;
    case 1:
      d->sub = AN_T_BOOL;
      d->b = 1;
      d->len = 1;
      return true;
    case 3:
      if (avail < 2u || at + 1u >= p->body_len)
        return false;
      d->sub = AN_T_CHAR;
      d->b = b[at + 1u];
      d->len = 2;
      return true;
    case 4:
      d->sub = AN_T_NULL;
      d->len = 1;
      return true;
    case 5:
      d->sub = AN_T_NONE;
      d->len = 1;
      return true;
    case 6:
      if (avail < 3u || at + 2u >= p->body_len)
        return false;
      d->sub = AN_T_SYMBOL;
      d->b = an_be16 (&b[at + 1u]);
      d->len = 3;
      return true;
    case 2:
      break;
    default:
      return false;
    }
    /* general object */
    if (avail < 2u || at + 1u >= p->body_len)
      return false;
    d->sub = b[at + 1u];
    {
      uint32_t pl = at + 2u; /* payload start */
      uint32_t room = seg_end - pl;
      switch (d->sub)
      {
      case AN_T_INT:
      case AN_T_PRIM:
      case AN_T_REAL:
        if (room < 4u || pl + 3u >= p->body_len)
          return false;
        d->b = an_be32 (&b[pl]);
        d->len = 6;
        return true;
      case AN_T_STRING:
      case AN_T_KEYWORD:
      {
        uint32_t i = 0;
        /*@ loop variant room - i; */
        while (i < room && i <= AN_MAX_STR)
        {
          uint32_t pos = pl + i;
          if (pos >= p->body_len)
            return false;
          if (b[pos] == 0u)
            break;
          i++;
        }
        if (i >= room || i > AN_MAX_STR)
          return false;
        d->b = pl; /* body offset of the string */
        d->c = i;  /* length */
        d->len = 2u + i + 1u;
        return true;
      }
      case AN_T_PROC:
        if (room < 4u || pl + 3u >= p->body_len)
          return false;
        d->b = an_be16 (&b[pl]);
        d->a = b[pl + 2u]; /* arity */
        d->c = b[pl + 3u]; /* opt */
        d->len = 6;
        return true;
      case AN_T_PAIR:
        d->len = 2;
        return true;
      case AN_T_LIST:
      case AN_T_VECTOR:
        if (room < 2u || pl + 1u >= p->body_len)
          return false;
        d->b = an_be16 (&b[pl]);
        d->len = 4;
        return true;
      case AN_T_RAT_POS:
      case AN_T_RAT_NEG:
      case AN_T_CPX:
        if (room < 4u || pl + 3u >= p->body_len)
          return false;
        d->b = an_be16 (&b[pl]);
        d->c = an_be16 (&b[pl + 2u]);
        d->len = 6;
        return true;
      case AN_T_CPX_INEXACT:
        if (room < 8u || pl + 7u >= p->body_len)
          return false;
        d->b = an_be32 (&b[pl]);
        d->c = an_be32 (&b[pl + 4u]);
        d->len = 10;
        return true;
      case AN_T_BV:
      case AN_T_MBV:
      {
        uint32_t size;
        if (room < 2u || pl + 1u >= p->body_len)
          return false;
        size = an_be16 (&b[pl]);
        if (room - 2u < size)
          return false;
        d->b = pl + 2u; /* body offset of the bytes */
        d->c = size;
        d->len = 4u + size;
        return true;
      }
      default:
        return false;
      }
    }
  case 0xF:
    if (lo != 0xFu)
      return false;
    d->kind = K_HALT;
    d->len = 1;
    return true;
  default:
    return false; /* 1001 reserved */
  }
}

/* ---------------------------------------------------------------- */
/* Helpers                                                            */
/* ---------------------------------------------------------------- */

static bool seg_of (const vctx *v, uint32_t i, uint32_t *seg, uint32_t *seg_end,
                    uint32_t *first, uint32_t *last)
{
  const an_prog *p = v->p;
  if (i < v->gn)
  {
    *seg = p->glob_off;
    *seg_end = p->glob_off + p->glob_len;
    *first = 0;
    *last = v->gn;
    return true;
  }
  if (i < v->n)
  {
    *seg = p->prog_off;
    *seg_end = p->prog_off + p->prog_len;
    *first = v->gn;
    *last = v->n;
    return true;
  }
  return false;
}

static bool decode_at (const vctx *v, uint32_t i, dins *d)
{
  uint32_t seg, seg_end, first, last;
  an_memset (d, 0, sizeof (*d));
  if (!seg_of (v, i, &seg, &seg_end, &first, &last))
    return false;
  return decode (v->p, seg, seg_end, v->off[i], d);
}

/* instruction index for segment-relative offset `rel', or UINT32_MAX */
static uint32_t find_insn (const vctx *v, bool program, uint32_t rel)
{
  uint32_t lo = program ? v->gn : 0u;
  uint32_t hi = program ? v->n : v->gn;
  uint32_t base = program ? v->p->prog_off : v->p->glob_off;
  uint32_t target = base + rel;
  if (hi > v->n)
    hi = v->n;
  /*@ loop variant hi - lo; */
  while (lo < hi)
  {
    uint32_t mid = lo + (hi - lo) / 2u;
    if (mid >= v->n)
      break;
    if (v->off[mid] == target)
      return mid;
    if (v->off[mid] < target)
      lo = mid + 1u;
    else
      hi = mid;
  }
  return UINT32_MAX;
}

static bool is_symbol_start (const an_prog *p, uint32_t rel)
{
  if (rel >= p->sym_len)
    return false;
  if (rel == 0u)
    return true;
  return p->body[p->sym_off + rel - 1u] == 0u;
}

/* Register a function; merge duplicates; reject conflicts. */
static an_status add_fn (vctx *v, uint32_t insn, uint8_t kind, uint8_t arity,
                         uint8_t opt, uint8_t env, uint16_t *out)
{
  an_prog *p = v->p;
  uint16_t i;
  if (insn >= v->n)
    return fail (v, "bad function entry", insn);
  /*@ loop variant p->nfns - i; */
  for (i = 0; i < p->nfns && i < AN_MAX_FUNCS; i++)
  {
    an_fn *f = &p->fns[i];
    if (f->entry == insn)
    {
      if (f->kind != kind || f->arity != arity || f->opt != opt
          || f->env != env)
        return fail (v, "function entry used with conflicting shapes",
                     v->off[insn]);
      *out = i;
      return AN_OK;
    }
  }
  if (p->nfns >= AN_MAX_FUNCS)
    return fail (v, "too many functions", p->nfns);
  p->fns[p->nfns].entry = insn;
  p->fns[p->nfns].kind = kind;
  p->fns[p->nfns].arity = arity;
  p->fns[p->nfns].opt = opt;
  p->fns[p->nfns].env = env;
  p->fns[p->nfns].max_stack = 0;
  *out = p->nfns;
  p->nfns++;
  return AN_OK;
}

static uint16_t find_fn (const an_prog *p, uint32_t insn)
{
  uint16_t i;
  /*@ loop variant p->nfns - i; */
  for (i = 0; i < p->nfns && i < AN_MAX_FUNCS; i++)
    if (p->fns[i].entry == insn)
      return i;
  return 0xFFFFu;
}

/* Pending chain node = prelude instruction index + 1. */
typedef struct pnode
{
  uint32_t insn;
  uint8_t mode; /* 2 normal, 0/1 tail */
  uint8_t argc;
  uint16_t depth; /* depth before the prelude */
  uint16_t parent;
} pnode;

static bool get_pnode (const vctx *v, uint16_t id, pnode *pn)
{
  dins d;
  uint32_t i;
  an_memset (pn, 0, sizeof (*pn));
  if (id == 0u || (uint32_t)id > v->n)
    return false;
  i = (uint32_t)id - 1u;
  if (!decode_at (v, i, &d) || d.kind != K_PRELUDE)
    return false;
  pn->insn = i;
  pn->mode = d.sub;
  pn->argc = (uint8_t)d.a;
  pn->depth = v->depth[i];
  pn->parent = v->pend[i];
  return true;
}

/* Lowest depth an instruction may pop down to under pending chain `pid'. */
static uint32_t pop_floor (const vctx *v, uint16_t pid)
{
  pnode pn;
  if (pid == 0u || !get_pnode (v, pid, &pn))
    return 0;
  return (uint32_t)pn.depth + (pn.mode == 2u ? AN_FH : 0u);
}

/* A stack slot (depth index) is a frame-header slot of some pending normal
 * prelude in the chain. */
static bool slot_is_fh (const vctx *v, uint16_t pid, uint32_t slot)
{
  uint32_t guard = AN_MAX_PENDING + 1u;
  /*@ loop variant guard; */
  while (pid != 0u && guard > 0u)
  {
    pnode pn;
    guard--;
    if (!get_pnode (v, pid, &pn))
      return true;
    if (pn.mode == 2u && slot >= pn.depth && slot < (uint32_t)pn.depth + AN_FH)
      return true;
    pid = pn.parent;
  }
  return false;
}

static uint32_t chain_len (const vctx *v, uint16_t pid)
{
  uint32_t n = 0;
  /*@ loop variant AN_MAX_PENDING + 2 - n; */
  while (pid != 0u && n <= AN_MAX_PENDING)
  {
    pnode pn;
    if (!get_pnode (v, pid, &pn))
      return AN_MAX_PENDING + 1u;
    pid = pn.parent;
    n++;
  }
  return n;
}

/* Local reference `off' readable at depth d with env size env. */
static bool local_ok (const vctx *v, uint32_t off, uint32_t env, uint32_t d,
                      uint16_t pid)
{
  uint32_t s;
  if (off < env)
    return true;
  s = off - env;
  if (s >= d)
    return false;
  return !slot_is_fh (v, pid, s);
}

static an_status set_state (vctx *v, uint32_t i, uint32_t d, uint16_t pid,
                            uint16_t fn, uint32_t first, uint32_t last)
{
  if (i < first || i >= last || i >= v->n)
    return fail (v, "control flow leaves its segment", i);
  if (d >= 0xFFF0u)
    return fail (v, "stack depth too large", d);
  if (v->depth[i] == UNVISITED)
  {
    v->depth[i] = (uint16_t)d;
    v->pend[i] = pid;
    v->owner[i] = (uint16_t)(fn + 1u);
    if (v->nwork >= v->n)
      return fail (v, "internal: worklist overflow", i);
    v->work[v->nwork++] = i;
    return AN_OK;
  }
  if (v->owner[i] != (uint16_t)(fn + 1u))
    return fail (v, "instruction reachable from two functions", v->off[i]);
  if (v->depth[i] != (uint16_t)d || v->pend[i] != pid)
    return fail (v, "stack shape differs at a join point", v->off[i]);
  return AN_OK;
}

static bool str_eq_slice (const char *s, uint32_t len, const char *lit)
{
  uint32_t i;
  /*@ loop variant len - i; */
  for (i = 0; i < len; i++)
    if (lit[i] == '\0' || s[i] != lit[i])
      return false;
  return lit[i] == '\0';
}

uint32_t an_helper_cat_count (void)
{
  return AN_HCAT_COUNT;
}

const char *an_helper_cat_name (uint32_t idx)
{
  if (idx >= AN_HCAT_COUNT)
    return NULL;
  return an_hcat_name[idx];
}

bool an_helper_cat_enabled (uint32_t mask, const char *name)
{
  uint32_t ci;
  if (name == NULL)
    return false;
  /*@ loop variant AN_HCAT_COUNT - ci; */
  for (ci = 0u; ci < AN_HCAT_COUNT; ci++)
  {
    const char *cat = an_hcat_name[ci];
    uint32_t i = 0u;
    /*@ loop variant 64 - i; */
    while (i < 64u && name[i] != '\0' && cat[i] != '\0' && name[i] == cat[i])
      i++;
    if (name[i] == '\0' && cat[i] == '\0')
      return (mask & (1u << ci)) != 0u;
  }
  return false;
}

/* Parse a comma-separated list of helper category names ("learn", "all",
 * "none", or "") into a bitmask. */
bool an_parse_helpers (const char *spec, uint32_t *out)
{
  uint32_t mask = 0, pos = 0, guard = 256u;
  if (out == NULL)
    return false;
  if (spec == NULL || spec[0] == '\0')
  {
    *out = 0u;
    return true;
  }
  /*@ loop variant guard; */
  while (guard > 0u)
  {
    uint32_t start = pos, len = 0, ci;
    bool matched = false;
    guard--;
    /*@ loop variant 65 - len; */
    while (spec[pos] != '\0' && spec[pos] != ',' && len < 64u)
    {
      pos++;
      len++;
    }
    if (len == 0u || (spec[pos] != '\0' && spec[pos] != ','))
      return false;
    if (str_eq_slice (&spec[start], len, "none"))
    {
      if (start != 0u || spec[pos] != '\0')
        return false;
      *out = 0u;
      return true;
    }
    if (str_eq_slice (&spec[start], len, "all"))
    {
      if (start != 0u || spec[pos] != '\0')
        return false;
      *out = AN_HCAT_ALL;
      return true;
    }
    /*@ loop variant AN_HCAT_COUNT - ci; */
    for (ci = 0; ci < AN_HCAT_COUNT; ci++)
      if (str_eq_slice (&spec[start], len, an_hcat_name[ci]))
      {
        mask |= (1u << ci);
        matched = true;
        break;
      }
    if (!matched)
      return false;
    if (spec[pos] == '\0')
    {
      *out = mask;
      return true;
    }
    pos++; /* skip ',' */
  }
  return false;
}

static bool helper_disabled (const an_prog *p, uint32_t pn)
{
  uint8_t cat;
  if (pn >= AN_PRIM_COUNT)
    return false;
  cat = an_prim_hcat[pn];
  if (cat == 0u)
    return false;
  return (p->helpers & (1u << (cat - 1u))) == 0u;
}

static bool needs_learn_decl (const an_prog *p, uint32_t pn)
{
  return pn < AN_PRIM_COUNT && an_prim_hcat[pn] == AN_HCAT_ID_LEARN
         && p->nlearn == 0u;
}

static bool prim_allowed (const an_prog *p, uint32_t pn)
{
  uint8_t bit = (p->tier == AN_TIER_KERNEL) ? 2u : 1u;
  if (pn >= AN_PRIM_COUNT)
    return false;
  if ((an_prim_tier[pn] & bit) == 0u)
    return false;
  if (helper_disabled (p, pn) || needs_learn_decl (p, pn))
    return false;
  return an_prim_implemented ((uint16_t)pn);
}

/* ---------------------------------------------------------------- */
/* Metadata trailer                                                   */
/* ---------------------------------------------------------------- */

/* After the body: optional "LEFM" u32-be-len <canonical s-expr>:
 *   (lef-meta (version 1) [(learn OBJ ...)] [(rest OFF IDX ...)])
 * learn: statically declared learning objects:
 *   (ewma SHIFT)
 *   (cms WIDTH_LOG2 DEPTH)
 *   (hist (EDGE0 EDGE1 ...))
 *   (lin N LR_Q16 MAX_STEP W_MIN W_MAX)
 * rest: closures with a rest parameter, as pairs of the entry's program
 * offset and the index of the rest argument (the closure instruction has no
 * field for it).  Offsets must increase; each must be a closure entry with
 * IDX < arity (checked when the functions are registered).
 * Unknown keys, repeated keys and trailing bytes are rejected. */
static an_status parse_learn_meta (an_prog *p, const an_csexp *sp,
                                   const uint8_t *buf, const an_csnode *e,
                                   uint32_t learn_max, char *err,
                                   uint32_t errlen)
{
  uint32_t nobj, total_edges = 0, edge_pos = 0, i;
  uint64_t used = 8u; /* LR_HDR */
  uint16_t cur;

  if (e->count < 2u || e->count > sp->n
      || (uint32_t)e->count - 1u > AN_MAX_LEARN_OBJS)
  {
    an_set_err (err, errlen, "learn: bad object count", e->count);
    return AN_E_FORMAT;
  }
  if ((p->helpers & AN_HCAT_LEARN) == 0u)
  {
    an_set_err (err, errlen, "helper category disabled", AN_HCAT_ID_LEARN);
    return AN_E_VERIFY;
  }
  nobj = (uint32_t)e->count - 1u;

  /* Pass 1: count histogram edges so we can allocate once. */
  if (e->first >= sp->n || e->first >= AN_CSEXP_NODES)
  {
    an_set_err (err, errlen, "learn: malformed entry", 0);
    return AN_E_FORMAT;
  }
  cur = sp->node[e->first].next;
  /*@ loop variant nobj - i; */
  for (i = 0; i < nobj; i++)
  {
    const an_csnode *obj;
    uint16_t head;
    if (cur >= sp->n || cur >= AN_CSEXP_NODES)
    {
      an_set_err (err, errlen, "learn: truncated object list", i);
      return AN_E_FORMAT;
    }
    obj = &sp->node[cur];
    if (obj->atom || obj->count < 2u || obj->first >= sp->n
        || obj->first >= AN_CSEXP_NODES)
    {
      an_set_err (err, errlen, "learn: malformed object", i);
      return AN_E_FORMAT;
    }
    head = obj->first;
    if (an_csexp_atom_is (sp, buf, head, "hist"))
    {
      uint16_t el_id = sp->node[head].next;
      const an_csnode *el;
      if (obj->count != 2u || el_id >= sp->n || el_id >= AN_CSEXP_NODES)
      {
        an_set_err (err, errlen, "learn: hist expects (hist (edges...))", i);
        return AN_E_FORMAT;
      }
      el = &sp->node[el_id];
      if (el->atom || el->count < 1u || el->count > 4096u || el->count > sp->n
          || total_edges > (uint32_t)(sp->n - el->count))
      {
        an_set_err (err, errlen, "learn: hist edge count out of range", i);
        return AN_E_FORMAT;
      }
      total_edges += el->count;
      if (total_edges > sp->n)
      {
        an_set_err (err, errlen, "learn: hist edge count out of range", i);
        return AN_E_FORMAT;
      }
    }
    cur = obj->next;
  }
  if (total_edges > sp->n)
    return AN_E_FORMAT;

  {
    size_t sz = ver_alloc_bytes (nobj, (uint32_t)sizeof (an_learn_desc),
#ifdef EVA_LEN
                                 EVA_LEN
#else
                                 0u
#endif
    );
    p->learn_objs = (an_learn_desc *)os_malloc (sz);
    if (p->learn_objs == NULL)
      return AN_E_NOMEM;
    an_memset (p->learn_objs, 0, sz);
  }
  if (total_edges > 0u)
  {
    size_t sz = ver_alloc_bytes (total_edges, (uint32_t)sizeof (int32_t),
#ifdef EVA_LEN
                                 EVA_LEN
#else
                                 0u
#endif
    );
    p->learn_edges = (int32_t *)os_malloc (sz);
    if (p->learn_edges == NULL)
      return AN_E_NOMEM;
    an_memset (p->learn_edges, 0, sz);
  }

  /* Pass 2: validate each object, record descriptors, compute exact layout. */
  cur = sp->node[e->first].next;
  /*@ loop variant nobj - i; */
  for (i = 0; i < nobj; i++)
  {
    const an_csnode *obj;
    uint16_t head, a1;
    an_learn_desc *d = &p->learn_objs[i];
    uint64_t data = 0, obj_size;

    if (cur >= sp->n || cur >= AN_CSEXP_NODES)
    {
      an_set_err (err, errlen, "learn: truncated object list", i);
      return AN_E_FORMAT;
    }
    obj = &sp->node[cur];
    head = obj->first;
    if (head >= sp->n || head >= AN_CSEXP_NODES)
    {
      an_set_err (err, errlen, "learn: malformed object", i);
      return AN_E_FORMAT;
    }
    a1 = sp->node[head].next;
    an_memset (d, 0, sizeof (*d));
    if (an_csexp_atom_is (sp, buf, head, "ewma"))
    {
      uint32_t shift = 0;
      if (obj->count != 2u || !an_csexp_atom_u32 (sp, buf, a1, 16u, &shift)
          || shift < 1u)
      {
        an_set_err (err, errlen, "learn: bad ewma declaration", i);
        return AN_E_FORMAT;
      }
      d->kind = AN_LK_EWMA;
      d->p0 = shift;
      data = 24u;
    }
    else if (an_csexp_atom_is (sp, buf, head, "cms"))
    {
      uint16_t a2 = (a1 < sp->n && a1 < AN_CSEXP_NODES) ? sp->node[a1].next
                                                        : AN_CSEXP_NONE;
      uint32_t w = 0, dep = 0;
      uint64_t words;
      if (obj->count != 3u || !an_csexp_atom_u32 (sp, buf, a1, 24u, &w)
          || w < 1u || !an_csexp_atom_u32 (sp, buf, a2, 4u, &dep) || dep < 1u)
      {
        an_set_err (err, errlen, "learn: bad cms declaration", i);
        return AN_E_FORMAT;
      }
      words = (uint64_t)dep << w;
      d->kind = AN_LK_CMS;
      d->p0 = w;
      d->p1 = dep;
      data = 16u + 4u * words;
    }
    else if (an_csexp_atom_is (sp, buf, head, "hist"))
    {
      const an_csnode *el;
      uint32_t ne, k, base = edge_pos;
      uint16_t ec;
      int32_t prev = 0;
      if (a1 >= sp->n || a1 >= AN_CSEXP_NODES || p->learn_edges == NULL)
      {
        an_set_err (err, errlen, "learn: bad hist declaration", i);
        return AN_E_FORMAT;
      }
      el = &sp->node[a1];
      ne = el->count;
      ec = el->first;
      if (ne < 1u || ne > 4096u || ne > total_edges - edge_pos)
      {
        an_set_err (err, errlen, "learn: bad hist edge count", i);
        return AN_E_FORMAT;
      }
      /*@ loop variant ne - k; */
      for (k = 0; k < ne; k++)
      {
        int32_t ev = 0;
        if (ec >= sp->n || ec >= AN_CSEXP_NODES || edge_pos >= total_edges
            || !an_csexp_atom_i32 (sp, buf, ec, INT32_MIN, INT32_MAX, &ev)
            || (k > 0u && ev <= prev))
        {
          an_set_err (err, errlen, "learn: hist edges must strictly ascend", i);
          return AN_E_FORMAT;
        }
        p->learn_edges[edge_pos++] = ev;
        prev = ev;
        ec = sp->node[ec].next;
      }
      d->kind = AN_LK_HIST;
      d->p0 = ne;
      d->p1 = base;
      data = 16u + 4u * (uint64_t)ne + 4u * ((uint64_t)ne + 1u);
    }
    else if (an_csexp_atom_is (sp, buf, head, "lin"))
    {
      uint16_t a2 = (a1 < sp->n && a1 < AN_CSEXP_NODES) ? sp->node[a1].next
                                                        : AN_CSEXP_NONE;
      uint16_t a3 = (a2 < sp->n && a2 < AN_CSEXP_NODES) ? sp->node[a2].next
                                                        : AN_CSEXP_NONE;
      uint16_t a4 = (a3 < sp->n && a3 < AN_CSEXP_NODES) ? sp->node[a3].next
                                                        : AN_CSEXP_NONE;
      uint16_t a5 = (a4 < sp->n && a4 < AN_CSEXP_NODES) ? sp->node[a4].next
                                                        : AN_CSEXP_NONE;
      uint32_t n = 0;
      int32_t lr = 0, step = 0, wmin = 0, wmax = 0;
      if (obj->count != 6u || !an_csexp_atom_u32 (sp, buf, a1, 65536u, &n)
          || n < 1u || !an_csexp_atom_i32 (sp, buf, a2, 0, INT32_MAX, &lr)
          || !an_csexp_atom_i32 (sp, buf, a3, 0, INT32_MAX, &step)
          || !an_csexp_atom_i32 (sp, buf, a4, INT32_MIN, INT32_MAX, &wmin)
          || !an_csexp_atom_i32 (sp, buf, a5, INT32_MIN, INT32_MAX, &wmax)
          || wmin > wmax)
      {
        an_set_err (err, errlen, "learn: bad lin declaration", i);
        return AN_E_FORMAT;
      }
      d->kind = AN_LK_LIN;
      d->p0 = n;
      d->lr_q16 = lr;
      d->max_step = step;
      d->w_min = wmin;
      d->w_max = wmax;
      data = 24u + 4u * (uint64_t)n;
    }
    else
    {
      an_set_err (err, errlen, "learn: unknown object kind", i);
      return AN_E_FORMAT;
    }

    obj_size = (8u + data + 7u) & ~(uint64_t)7u;
    if (obj_size > (uint64_t)learn_max || used > (uint64_t)learn_max - obj_size)
    {
      an_set_err (err, errlen, "learn: region exceeds learn_max", learn_max);
      return AN_E_VERIFY;
    }
    d->off = (uint32_t)used;
    d->size = (uint32_t)obj_size;
    used += obj_size;
    cur = obj->next;
  }

  p->nlearn = (uint16_t)nobj;
  p->nlearn_edges = edge_pos;
  p->learn_bytes = (uint32_t)used;
  return AN_OK;
}

static an_status parse_rest_meta (an_prog *p, const an_csexp *sp,
                                  const uint8_t *buf, const an_csnode *e,
                                  char *err, uint32_t errlen)
{
  uint16_t key = e->first;
  uint16_t a = (key < sp->n && key < AN_CSEXP_NODES) ? sp->node[key].next
                                                     : AN_CSEXP_NONE;
  uint32_t n, i, off = 0, idx = 0, prev = 0;
  size_t sz;
  if (e->atom || e->count < 1u || e->count > sp->n)
  {
    an_set_err (err, errlen, "rest: malformed entry", 0);
    return AN_E_FORMAT;
  }
  n = (uint32_t)e->count - 1u;
  if (n == 0u || (n & 1u) != 0u || n / 2u > AN_MAX_FUNCS)
  {
    an_set_err (err, errlen, "rest: expects offset/index pairs", n);
    return AN_E_FORMAT;
  }
  sz = ver_alloc_bytes (n / 2u, (uint32_t)sizeof (uint32_t),
#ifdef EVA_LEN
                        EVA_LEN
#else
                        0u
#endif
  );
  p->rest = (uint32_t *)os_malloc (sz);
  if (p->rest == NULL)
    return AN_E_NOMEM;
  an_memset (p->rest, 0, sz);
  /*@ loop variant n - i; */
  for (i = 0; i < n; i += 2u)
  {
    uint16_t b
      = (a < sp->n && a < AN_CSEXP_NODES) ? sp->node[a].next : AN_CSEXP_NONE;
    if (!an_csexp_atom_u32 (sp, buf, a, 0xFFFFFFu, &off)
        || !an_csexp_atom_u32 (sp, buf, b, AN_MAX_ARGC, &idx) || idx < 1u
        || (i > 0u && off <= prev) || b >= AN_CSEXP_NODES)
    {
      an_set_err (err, errlen, "rest: bad entry", i / 2u);
      return AN_E_FORMAT;
    }
    p->rest[i / 2u] = off << 8 | idx;
    prev = off;
    a = sp->node[b].next;
  }
  p->nrest = (uint16_t)(n / 2u);
  return AN_OK;
}

static an_status parse_meta_in (an_prog *p, const uint8_t *buf, uint32_t start,
                                uint32_t end, uint32_t learn_max, char *err,
                                uint32_t errlen, an_csexp *sp);

static an_status parse_meta (an_prog *p, const uint8_t *buf, uint32_t start,
                             uint32_t end, uint32_t learn_max, char *err,
                             uint32_t errlen)
{
  an_csexp *sp;
  an_status st;
  if (start >= end)
    return AN_OK;
  /* the node array is too big for a kernel stack frame: allocate it */
  sp = (an_csexp *)os_malloc (sizeof (an_csexp));
  if (sp == NULL)
    return AN_E_NOMEM;
  an_memset (sp, 0, sizeof (an_csexp));
  st = parse_meta_in (p, buf, start, end, learn_max, err, errlen, sp);
  os_free (sp);
  return st;
}

static an_status parse_meta_in (an_prog *p, const uint8_t *buf, uint32_t start,
                                uint32_t end, uint32_t learn_max, char *err,
                                uint32_t errlen, an_csexp *sp)
{
  uint32_t tlen, mlen, v, p0, p1, p2, p3, p4, p5, p6, p7;
  uint16_t c;
  uint16_t learn_node = AN_CSEXP_NONE, rest_node = AN_CSEXP_NONE;
  bool have_version = false;

  if (learn_max > AN_MAX_LEARN)
    learn_max = AN_MAX_LEARN;
  if (start >= end)
    return AN_OK;
  tlen = end - start;
  if (tlen < 8u || start > end - 8u)
  {
    an_set_err (err, errlen, "unknown data after the lef body", tlen);
    return AN_E_FORMAT;
  }
  p0 = start;
  p1 = start + 1u;
  p2 = start + 2u;
  p3 = start + 3u;
  p4 = start + 4u;
  p5 = start + 5u;
  p6 = start + 6u;
  p7 = start + 7u;
  if (p7 >= end || buf[p0] != 'L' || buf[p1] != 'E' || buf[p2] != 'F'
      || buf[p3] != 'M')
  {
    an_set_err (err, errlen, "unknown data after the lef body", tlen);
    return AN_E_FORMAT;
  }
  mlen = ((uint32_t)buf[p4] << 24) | ((uint32_t)buf[p5] << 16)
         | ((uint32_t)buf[p6] << 8) | (uint32_t)buf[p7];
  if (mlen != tlen - 8u)
  {
    an_set_err (err, errlen, "metadata length mismatch", mlen);
    return AN_E_FORMAT;
  }
  if (an_csexp_parse_slice (buf, start + 8u, end, sp) != AN_OK || sp->n == 0u
      || sp->n > mlen || sp->node[0].atom || sp->node[0].first >= sp->n
      || sp->node[0].first >= AN_CSEXP_NODES
      || !an_csexp_atom_is (sp, buf, sp->node[0].first, "lef-meta"))
  {
    an_set_err (err, errlen, "malformed metadata", 0);
    return AN_E_FORMAT;
  }
  c = sp->node[sp->node[0].first].next;
  /*@ loop variant AN_CSEXP_NODES; */
  while (c != AN_CSEXP_NONE && c < sp->n && c < AN_CSEXP_NODES)
  {
    const an_csnode *e = &sp->node[c];
    uint16_t key = e->first;
    uint16_t val = (key < sp->n && key < AN_CSEXP_NODES) ? sp->node[key].next
                                                         : AN_CSEXP_NONE;
    if (!e->atom && e->count >= 1u && an_csexp_atom_is (sp, buf, key, "learn")
        && learn_node == AN_CSEXP_NONE)
    {
      learn_node = c;
      c = e->next;
      continue;
    }
    if (!e->atom && e->count >= 1u && e->count <= sp->n
        && an_csexp_atom_is (sp, buf, key, "rest")
        && rest_node == AN_CSEXP_NONE)
    {
      rest_node = c;
      c = e->next;
      continue;
    }
    if (e->atom || e->count != 2u)
    {
      an_set_err (err, errlen, "metadata entry must be (key value)", c);
      return AN_E_FORMAT;
    }
    if (an_csexp_atom_is (sp, buf, key, "version") && !have_version)
    {
      if (!an_csexp_atom_u32 (sp, buf, val, 1u, &v) || v != 1u)
      {
        an_set_err (err, errlen, "unsupported metadata version", 0);
        return AN_E_FORMAT;
      }
      have_version = true;
    }
    else
    {
      an_set_err (err, errlen, "unknown or repeated metadata key", c);
      return AN_E_FORMAT;
    }
    c = e->next;
  }
  if (!have_version)
  {
    an_set_err (err, errlen, "metadata without version", 0);
    return AN_E_FORMAT;
  }
  if (learn_node != AN_CSEXP_NONE && learn_node < sp->n
      && learn_node < AN_CSEXP_NODES)
  {
    an_status st = parse_learn_meta (p, sp, buf, &sp->node[learn_node],
                                     learn_max, err, errlen);
    if (st != AN_OK)
      return st;
  }
  if (rest_node != AN_CSEXP_NONE && rest_node < sp->n
      && rest_node < AN_CSEXP_NODES)
    return parse_rest_meta (p, sp, buf, &sp->node[rest_node], err, errlen);
  return AN_OK;
}

/* ---------------------------------------------------------------- */
/* Per-function abstract interpretation                               */
/* ---------------------------------------------------------------- */

static an_status verify_fn (vctx *v, uint16_t fi)
{
  an_prog *p = v->p;
  an_fn *f;
  uint32_t seg, seg_end, first, last;
  uint32_t entry_depth, maxd;
  uint32_t env;
  bool is_init;
  bool have_halt_depth = false;
  uint32_t halt_depth = 0;
  an_status st;

  if (fi >= p->nfns || fi >= AN_MAX_FUNCS)
    return fail (v, "bad function index", fi);
  f = &p->fns[fi];
  env = f->env;
  is_init = (f->kind == AN_FN_GLOBAL_INIT);

  if (!seg_of (v, f->entry, &seg, &seg_end, &first, &last))
    return fail (v, "bad function entry", f->entry);

  if (f->kind == AN_FN_PROC)
    entry_depth = (f->opt < f->arity) ? (uint32_t)f->opt + 1u : f->arity;
  else if (f->kind == AN_FN_CLOSURE)
    entry_depth = f->arity;
  else
    entry_depth = 0;
  maxd = entry_depth;

  v->nwork = 0;
  st = set_state (v, f->entry, entry_depth, 0, fi, first, last);
  if (st != AN_OK)
    return st;

  /*@ loop variant v->nwork; */
  while (v->nwork > 0u)
  {
    uint32_t top = --v->nwork;
    uint32_t i;
    uint32_t d;
    uint16_t pid;
    uint32_t floor;
    uint32_t next;
    dins di;
    uint32_t pops = 0, pushes = 0;
    bool falls = true;
    bool custom = false; /* successor state handled explicitly */

    if (top >= v->n)
      return fail (v, "internal: worklist index", top);
    i = v->work[top];
    if (i >= v->n)
      return fail (v, "internal: instruction index", i);
    d = v->depth[i];
    pid = v->pend[i];
    floor = pop_floor (v, pid);
    next = i + 1u;

    if (!decode_at (v, i, &di))
      return fail (v, "undecodable instruction", v->off[i]);

    switch (di.kind)
    {
    case K_LOCAL:
      if (!local_ok (v, di.a, env, d, pid))
        return fail (v, "local reference out of range", v->off[i]);
      pushes = 1;
      break;
    case K_LOCAL_SET:
      if (d < 1u || !local_ok (v, di.a, env, d - 1u, pid))
        return fail (v, "local assignment out of range", v->off[i]);
      pops = 1;
      break;
    case K_FREE:
      if (di.a == 0u && !local_ok (v, di.b, env, d, pid))
        return fail (v, "free reference out of range", v->off[i]);
      pushes = 1;
      break;
    case K_FREE_SET:
      if (di.a == 0u && (d < 1u || !local_ok (v, di.b, env, d - 1u, pid)))
        return fail (v, "free assignment out of range", v->off[i]);
      pops = 1;
      break;
    case K_GLOBAL:
      if (is_init || di.b >= p->nglobals)
        return fail (v, "global reference out of range", v->off[i]);
      pushes = 1;
      break;
    case K_GLOBAL_SET:
      if (is_init || di.b >= p->nglobals)
        return fail (v, "global assignment out of range", v->off[i]);
      pops = 1;
      pushes = 1;
      break;
    case K_PRELUDE:
      if (di.sub == 3u)
        return fail (v, "reserved prelude mode", v->off[i]);
      if (di.a < 1u || di.a > AN_MAX_ARGC)
        return fail (v, "bad prelude argument count", v->off[i]);
      if (chain_len (v, pid) >= AN_MAX_PENDING)
        return fail (v, "preludes nested too deeply", v->off[i]);
      if (di.sub != 2u && pid != 0u)
      {
        pnode outer;
        if (get_pnode (v, pid, &outer) && outer.mode == 2u)
          return fail (v, "tail call inside argument position", v->off[i]);
      }
      custom = true;
      if (d + (di.sub == 2u ? AN_FH : 0u) > maxd)
        maxd = d + (di.sub == 2u ? AN_FH : 0u);
      st = set_state (v, next, d + (di.sub == 2u ? AN_FH : 0u),
                      (uint16_t)(i + 1u), fi, first, last);
      if (st != AN_OK)
        return st;
      break;
    case K_CALL_LOCAL:
    case K_CALL_FREE:
    case K_CALL_GLOBAL:
    case K_CALL_PROC:
    {
      pnode pn;
      uint32_t need;
      if (!get_pnode (v, pid, &pn))
        return fail (v, "call without prelude", v->off[i]);
      need = (uint32_t)pn.depth + (pn.mode == 2u ? AN_FH : 0u) + pn.argc;
      if (d != need)
        return fail (v, "argument count does not match prelude", v->off[i]);
      if (di.kind == K_CALL_LOCAL && !local_ok (v, di.a, env, d, pid))
        return fail (v, "callee local out of range", v->off[i]);
      if (di.kind == K_CALL_FREE && di.a == 0u
          && !local_ok (v, di.b, env, d, pid))
        return fail (v, "callee free out of range", v->off[i]);
      if (di.kind == K_CALL_GLOBAL && (is_init || di.b >= p->nglobals))
        return fail (v, "callee global out of range", v->off[i]);
      if (di.kind == K_CALL_PROC)
      {
        uint32_t t = find_insn (v, true, di.b);
        uint16_t cf = (t == UINT32_MAX) ? 0xFFFFu : find_fn (p, t);
        if (cf >= p->nfns || cf >= AN_MAX_FUNCS
            || p->fns[cf].kind != AN_FN_PROC)
          return fail (v, "call-proc target is not a procedure", v->off[i]);
        if (p->fns[cf].opt == p->fns[cf].arity ? pn.argc != p->fns[cf].arity
                                               : pn.argc < p->fns[cf].opt)
          return fail (v, "call-proc arity mismatch", v->off[i]);
      }
      custom = true;
      if (pn.mode == 2u)
      {
        st = set_state (v, next, (uint32_t)pn.depth + 1u, pn.parent, fi, first,
                        last);
        if (st != AN_OK)
          return st;
      }
      else if (pn.parent != 0u)
        return fail (v, "tail call with pending frames", v->off[i]);
      break;
    }
    case K_JMP:
    case K_FJMP:
    {
      uint32_t t = find_insn (v, i >= v->gn, di.b);
      if (t == UINT32_MAX)
        return fail (v, "jump target is not an instruction", v->off[i]);
      if (di.kind == K_FJMP)
      {
        if (d < floor + 1u)
          return fail (v, "fjump pops below frame", v->off[i]);
        st = set_state (v, t, d - 1u, pid, fi, first, last);
        if (st != AN_OK)
          return st;
        st = set_state (v, next, d - 1u, pid, fi, first, last);
      }
      else
        st = set_state (v, t, d, pid, fi, first, last);
      if (st != AN_OK)
        return st;
      custom = true;
      break;
    }
    case K_PRIM:
      if (helper_disabled (p, di.b))
        return fail (v, "helper category disabled", di.b);
      if (needs_learn_decl (p, di.b))
        return fail (v, "learning helper without declared objects", di.b);
      if (di.b >= AN_PRIM_COUNT || !prim_allowed (p, di.b))
        return fail (v, "primitive not allowed", di.b);
      if (di.b == 14u) /* restore: return */
      {
        if (d < floor + 1u || d < 1u)
          return fail (v, "return with empty stack", v->off[i]);
        falls = false;
      }
      else if (di.b == 0u)
        ;
      else if (di.b == 1u)
        pops = 1;
      else
      {
        pops = an_prim_arity[di.b];
        pushes = 1;
      }
      break;
    case K_CLOSURE:
    {
      uint32_t t = find_insn (v, true, di.b);
      if (i < v->gn || t == UINT32_MAX)
        return fail (v, "bad closure entry", v->off[i]);
      pops = di.c;
      pushes = 1;
      break;
    }
    case K_OBJ:
      pushes = 1;
      switch (di.sub)
      {
      case AN_T_PAIR:
        pops = 2;
        break;
      case AN_T_LIST:
      case AN_T_VECTOR:
        pops = di.b;
        break;
      case AN_T_SYMBOL:
        if (!is_symbol_start (p, di.b))
          return fail (v, "bad symbol offset", v->off[i]);
        break;
      case AN_T_PRIM:
        if (helper_disabled (p, di.b))
          return fail (v, "helper category disabled", di.b);
        if (needs_learn_decl (p, di.b))
          return fail (v, "learning helper without declared objects", di.b);
        if (!prim_allowed (p, di.b))
          return fail (v, "primitive object not allowed", di.b);
        break;
      case AN_T_PROC:
        if (find_insn (v, true, di.b) == UINT32_MAX)
          return fail (v, "bad procedure entry", v->off[i]);
        break;
      case AN_T_RAT_POS:
      case AN_T_RAT_NEG:
        if (di.c == 0u)
          return fail (v, "zero denominator", v->off[i]);
        break;
      case AN_T_REAL:
      case AN_T_CPX_INEXACT:
        if (p->tier == AN_TIER_KERNEL)
          return fail (v, "inexact number in kernel tier", v->off[i]);
#if defined(AN_NO_FLOAT)
        return fail (v, "inexact number in a no-float build", v->off[i]);
#else
        break;
#endif
      default:
        break;
      }
      break;
    case K_HALT:
      falls = false;
      if (is_init)
      {
        if (pid != 0u)
          return fail (v, "halt with pending frames", v->off[i]);
        if (have_halt_depth && halt_depth != d)
          return fail (v, "global init ends with two depths", d);
        have_halt_depth = true;
        halt_depth = d;
      }
      break;
    default:
      return fail (v, "unknown instruction", v->off[i]);
    }

    if (custom || !falls)
      continue;
    if (d < pops || d - pops < floor)
      return fail (v, "instruction pops below its frame", v->off[i]);
    {
      uint32_t nd = d - pops + pushes;
      if (nd > maxd)
        maxd = nd;
      st = set_state (v, next, nd, pid, fi, first, last);
      if (st != AN_OK)
        return st;
    }
  }

  /* +1 for the transient push of a result, +FH for a top-level tail call */
  maxd += 1u + AN_FH;
  if (maxd > AN_MAX_STACK)
    return fail (v, "function needs too much stack", maxd);
  f->max_stack = (uint16_t)maxd;

  if (is_init)
  {
    if (!have_halt_depth)
      return fail (v, "global init does not halt", 0);
    p->nglobals = (uint16_t)halt_depth;
  }
  return AN_OK;
}

/* ---------------------------------------------------------------- */
/* IR emission                                                        */
/* ---------------------------------------------------------------- */

static uint32_t count_pool_words (const vctx *v)
{
  uint32_t i, pool = 0u;
  /*@ loop variant v->n - i; */
  for (i = 0u; i < v->n; i++)
  {
    dins d;
    if (v->depth[i] == UNVISITED || !decode_at (v, i, &d) || d.kind != K_OBJ)
      continue;
    switch (d.sub)
    {
    case AN_T_SYMBOL:
    case AN_T_INT:
    case AN_T_STRING:
    case AN_T_KEYWORD:
    case AN_T_REAL:
    case AN_T_RAT_POS:
    case AN_T_RAT_NEG:
    case AN_T_CPX:
      pool += 1u;
      break;
    case AN_T_CPX_INEXACT:
    case AN_T_BV:
    case AN_T_MBV:
      pool += 2u;
      break;
    default:
      break;
    }
  }
  return pool;
}

static an_status emit (vctx *v)
{
  an_prog *p = v->p;
  uint32_t i;
  uint32_t pool = 0;

  /*@ loop variant v->n - i; */
  for (i = 0; i < v->n; i++)
  {
    dins d;
    uint32_t w = AN_IR (OP_HALT, 0, 0);
    if (!decode_at (v, i, &d))
      return fail (v, "internal: re-decode failed", i);
    if (v->depth[i] == UNVISITED)
    {
      p->ir[i] = w; /* unreachable: never executed */
      continue;
    }
    switch (d.kind)
    {
    case K_LOCAL:
      w = AN_IR (OP_LOCAL, 0, d.a);
      break;
    case K_LOCAL_SET:
      w = AN_IR (OP_LOCAL_SET, 0, d.a);
      break;
    case K_FREE:
      if (v->owner[i] > 0u)
        p->fns[v->owner[i] - 1u].kind |= (uint8_t)AN_FN_FLAG_FREE;
      w = AN_IR (OP_FREE, d.a, d.b);
      break;
    case K_FREE_SET:
      if (v->owner[i] > 0u)
        p->fns[v->owner[i] - 1u].kind |= (uint8_t)AN_FN_FLAG_FREE;
      w = AN_IR (OP_FREE_SET, d.a, d.b);
      break;
    case K_GLOBAL:
      w = AN_IR (OP_GLOBAL, 0, d.b);
      break;
    case K_GLOBAL_SET:
      w = AN_IR (OP_GLOBAL_SET, 0, d.b);
      break;
    case K_PRELUDE:
      w = (d.sub == 2u) ? AN_IR (OP_FRAME, d.a, 0) : AN_IR (OP_NOP, 0, 0);
      break;
    case K_CALL_LOCAL:
    case K_CALL_FREE:
    case K_CALL_GLOBAL:
    case K_CALL_PROC:
    {
      pnode pn;
      bool tail;
      uint32_t b = 0;
      uint8_t op;
      if (!get_pnode (v, v->pend[i], &pn))
        return fail (v, "internal: lost prelude", i);
      tail = pn.mode != 2u;
      if (d.kind == K_CALL_LOCAL)
      {
        op = tail ? OP_TCALL_LOCAL : OP_CALL_LOCAL;
        b = d.a;
      }
      else if (d.kind == K_CALL_FREE)
      {
        if (v->owner[i] > 0u)
          p->fns[v->owner[i] - 1u].kind |= (uint8_t)AN_FN_FLAG_FREE;
        op = tail ? OP_TCALL_FREE : OP_CALL_FREE;
        b = d.b | ((uint32_t)d.a << 8);
      }
      else if (d.kind == K_CALL_GLOBAL)
      {
        op = tail ? OP_TCALL_GLOBAL : OP_CALL_GLOBAL;
        b = d.b;
      }
      else
      {
        op = tail ? OP_TCALL_FN : OP_CALL_FN;
        b = find_fn (p, find_insn (v, true, d.b));
      }
      w = AN_IR (op, pn.argc, b);
      break;
    }
    case K_JMP:
    case K_FJMP:
      w = AN_IR (d.kind == K_JMP ? OP_JMP : OP_FJMP, 0,
                 find_insn (v, i >= v->gn, d.b));
      break;
    case K_PRIM:
      if (d.b == 14u)
        w = AN_IR (OP_RET, 0, 0);
      else if (d.b == 0u)
        w = AN_IR (OP_NOP, 0, 0);
      else if (d.b == 1u)
        w = AN_IR (OP_POP, 0, 0);
      else
        w = AN_IR (OP_PRIM, 0, d.b);
      break;
    case K_CLOSURE:
    {
      uint16_t fi = find_fn (p, find_insn (v, true, d.b));
      w = AN_IR (OP_CLOSURE, (d.a << 4) | d.c, fi);
      break;
    }
    case K_HALT:
      w = AN_IR (OP_HALT, 0, 0);
      break;
    case K_OBJ:
      switch (d.sub)
      {
      case AN_T_BOOL:
        w = AN_IR (d.b != 0u ? OP_TRUE : OP_FALSE, 0, 0);
        break;
      case AN_T_CHAR:
        w = AN_IR (OP_CHAR, 0, d.b);
        break;
      case AN_T_NULL:
        w = AN_IR (OP_NULL, 0, 0);
        break;
      case AN_T_NONE:
        w = AN_IR (OP_UNSPEC, 0, 0);
        break;
      case AN_T_SYMBOL:
        if (pool >= p->pool_len || pool > 0xFFFFu)
          return fail (v, "constant pool too large", pool);
        p->pool[pool] = p->sym_off + d.b;
        w = AN_IR (OP_SYMBOL, 0, pool);
        pool++;
        break;
      case AN_T_INT:
        if (pool >= p->pool_len || pool > 0xFFFFu)
          return fail (v, "constant pool too large", pool);
        p->pool[pool] = d.b;
        w = AN_IR (OP_INT, 0, pool);
        pool++;
        break;
      case AN_T_STRING:
      case AN_T_KEYWORD:
        if (pool >= p->pool_len || pool > 0xFFFFu)
          return fail (v, "constant pool too large", pool);
        p->pool[pool] = d.b;
        w = AN_IR (d.sub == AN_T_STRING ? OP_STRING : OP_KEYWORD, 0, pool);
        pool++;
        break;
      case AN_T_PROC:
        w = AN_IR (OP_PROC, 0, find_fn (p, find_insn (v, true, d.b)));
        break;
      case AN_T_PRIM:
        w = AN_IR (OP_PRIMOBJ, 0, d.b);
        break;
      case AN_T_PAIR:
        w = AN_IR (OP_PAIR, 0, 0);
        break;
      case AN_T_LIST:
        w = AN_IR (OP_LIST, 0, d.b);
        break;
      case AN_T_VECTOR:
        w = AN_IR (OP_VECTOR, 0, d.b);
        break;
      case AN_T_REAL:
        if (pool >= p->pool_len || pool > 0xFFFFu)
          return fail (v, "constant pool too large", pool);
        p->pool[pool] = d.b;
        w = AN_IR (OP_REAL, 0, pool);
        pool++;
        break;
      case AN_T_RAT_POS:
      case AN_T_RAT_NEG:
        if (pool >= p->pool_len || pool > 0xFFFFu)
          return fail (v, "constant pool too large", pool);
        p->pool[pool] = (d.b << 16) | d.c;
        w = AN_IR (OP_RAT, d.sub == AN_T_RAT_NEG ? 1u : 0u, pool);
        pool++;
        break;
      case AN_T_CPX:
        if (pool >= p->pool_len || pool > 0xFFFFu)
          return fail (v, "constant pool too large", pool);
        p->pool[pool] = (d.b << 16) | d.c;
        w = AN_IR (OP_CPX, 0, pool);
        pool++;
        break;
      case AN_T_CPX_INEXACT:
      case AN_T_BV:
      case AN_T_MBV:
        if (pool >= p->pool_len || p->pool_len - pool < 2u || pool > 0xFFFFu)
          return fail (v, "constant pool too large", pool);
        p->pool[pool] = d.b;
        p->pool[pool + 1u] = d.c;
        w = AN_IR (d.sub == AN_T_CPX_INEXACT ? OP_CPXI
                   : d.sub == AN_T_BV        ? OP_BV
                                             : OP_MBV,
                   0, pool);
        pool += 2u;
        break;
      default:
        return fail (v, "internal: object kind", i);
      }
      break;
    default:
      return fail (v, "internal: kind", i);
    }
    if (pool > p->pool_len || pool > 0xFFFFu)
      return fail (v, "constant pool too large", pool);
    p->ir[i] = w;
  }
  p->pool_len = pool;
  return AN_OK;
}

/* ---------------------------------------------------------------- */
/* Entry point                                                        */
/* ---------------------------------------------------------------- */

#define LEF_HDR 22u /* "LEF" + ver[3] + 4 x u32 */

static void free_ctx (vctx *v)
{
  if (v->off)
    os_free (v->off);
  if (v->depth)
    os_free (v->depth);
  if (v->pend)
    os_free (v->pend);
  if (v->owner)
    os_free (v->owner);
  if (v->work)
    os_free (v->work);
}

void an_unload (an_prog *p)
{
#if !defined(AN_KERNEL)
  if (p->body && !os_xip_owns (p->body))
    os_free (p->body);
  if (p->ir && !os_xip_owns (p->ir))
    os_free (p->ir);
  if (p->ir_off && !os_xip_owns (p->ir_off))
    os_free (p->ir_off);
  if (p->pool && !os_xip_owns (p->pool))
    os_free (p->pool);
  if (p->fns && !os_xip_owns (p->fns))
    os_free (p->fns);
#else
  if (p->body)
    os_free (p->body);
  if (p->ir)
    os_free (p->ir);
  if (p->pool)
    os_free (p->pool);
  if (p->fns)
    os_free (p->fns);
#endif
  if (p->learn_objs)
    os_free (p->learn_objs);
  if (p->learn_edges)
    os_free (p->learn_edges);
  if (p->rest)
    os_free (p->rest);
  an_memset (p, 0, sizeof (*p));
}

static an_status count_and_record (vctx *v, uint32_t seg, uint32_t len,
                                   bool record, uint32_t *count)
{
  uint32_t at = seg, end = seg + len, n = 0;
  /*@ loop variant end - at; */
  while (at < end)
  {
    dins d;
    if (!decode (v->p, seg, end, at, &d) || d.len == 0u)
      return fail (v, "invalid bytecode at", at - seg);
    if (record)
    {
      uint32_t dst = *count + n;
      if (dst >= v->n)
        return fail (v, "internal: instruction count mismatch", dst);
      v->off[dst] = at;
    }
    n++;
    at += d.len;
  }
  if (!record)
    *count += n;
  return AN_OK;
}

/* Header: "LEF" ver[3] msize gsize psize csize (u32 big-endian).
 * On success seg[] holds the four sizes and the body fits in buf. */
static an_status lef_header (const uint8_t *buf, uint32_t len, uint32_t seg[4],
                             char *err, uint32_t errlen)
{
  uint32_t body, max_body;
  if (buf == NULL || len < LEF_HDR || buf[0] != 'L' || buf[1] != 'E'
      || buf[2] != 'F')
  {
    an_set_err (err, errlen, "not a lef file", 0);
    return AN_E_FORMAT;
  }
  max_body = len - LEF_HDR;
  seg[0] = an_be32 (&buf[6]);
  seg[1] = an_be32 (&buf[10]);
  seg[2] = an_be32 (&buf[14]);
  seg[3] = an_be32 (&buf[18]);
  if (seg[0] > AN_MAX_CODE || seg[1] > AN_MAX_CODE || seg[2] > AN_MAX_CODE
      || seg[3] > AN_MAX_CODE || seg[0] > max_body || seg[1] > max_body
      || seg[2] > max_body || seg[3] > max_body)
  {
    an_set_err (err, errlen, "segment too large", 0);
    return AN_E_FORMAT;
  }
  body = seg[0] + seg[1] + seg[2] + seg[3];
  if (body > max_body)
  {
    an_set_err (err, errlen, "truncated lef body", body);
    return AN_E_FORMAT;
  }
  return AN_OK;
}

/* Symbol table in the memory segment: cnt u16, size u16, strings, entry u32.
 * Sets sym_off, sym_len and entry. */
static an_status lef_symtab (an_prog *p, char *err, uint32_t errlen)
{
  uint32_t cnt, ssize, seen = 0, i;
  if (p->mem_len < 8u || p->mem_len > p->body_len)
  {
    an_set_err (err, errlen, "memory segment too small", p->mem_len);
    return AN_E_FORMAT;
  }
  cnt = an_be16 (&p->body[0]);
  ssize = an_be16 (&p->body[2]);
  if (4u + ssize + 4u > p->mem_len)
  {
    an_set_err (err, errlen, "symbol table overruns segment", ssize);
    return AN_E_FORMAT;
  }
  p->sym_off = 4;
  p->sym_len = ssize;
  /*@ loop variant ssize - i; */
  for (i = 0; i < ssize; i++)
    if (p->body[4u + i] == 0u)
      seen++;
  if (seen != cnt || (ssize > 0u && p->body[4u + ssize - 1u] != 0u))
  {
    an_set_err (err, errlen, "symbol table count mismatch", cnt);
    return AN_E_FORMAT;
  }
  p->entry = an_be32 (&p->body[4u + ssize]);
  return AN_OK;
}

/* Locate any LEFS signature trailer after optional LEFM metadata and verify
 * it BEFORE allocating or parsing bytecode or metadata. */
static an_status verify_lef_sig (const uint8_t *buf, uint32_t body_end,
                                 uint32_t len, const an_load_opts *opts,
                                 uint32_t *meta_end, bool *sig_verified,
                                 char *err, uint32_t errlen)
{
  uint32_t mend = body_end, sig_off;
  bool enforce = opts != NULL && opts->sig_enforce;
#if defined(AN_SIG)
  const an_pubkey *keys = opts != NULL ? opts->pubkeys : NULL;
  uint32_t nkeys = opts != NULL ? opts->npubkeys : 0u;
#endif

  *sig_verified = false;
  if (body_end > len)
    return AN_E_FORMAT;
#if !defined(AN_SIG)
  if (enforce)
  {
    an_set_err (err, errlen, "signatures not enabled in this build", 0);
    return AN_E_UNSUPPORTED;
  }
#endif
  if (body_end < len && len - body_end >= 8u && body_end <= len - 8u
      && buf[body_end] == 'L' && buf[body_end + 1u] == 'E'
      && buf[body_end + 2u] == 'F' && buf[body_end + 3u] == 'M')
  {
    uint32_t mlen = ((uint32_t)buf[body_end + 4u] << 24)
                    | ((uint32_t)buf[body_end + 5u] << 16)
                    | ((uint32_t)buf[body_end + 6u] << 8)
                    | (uint32_t)buf[body_end + 7u];
    uint32_t rem = len - body_end - 8u;
    if (mlen > rem)
    {
      an_set_err (err, errlen, "metadata length mismatch", mlen);
      return AN_E_FORMAT;
    }
    mend = body_end + 8u + mlen;
  }
  *meta_end = mend;
  sig_off = mend;

  if (sig_off == len)
  {
    if (enforce)
    {
      an_set_err (err, errlen, "unsigned lef rejected", 0);
      return AN_E_SIG;
    }
    return AN_OK;
  }

  if (len - sig_off < AN_SIG_TRAILER_BYTES || sig_off > len - 4u
      || buf[sig_off] != 'L' || buf[sig_off + 1u] != 'E'
      || buf[sig_off + 2u] != 'F' || buf[sig_off + 3u] != 'S')
  {
    if (enforce
        || (len - sig_off >= 4u && sig_off <= len - 4u && buf[sig_off] == 'L'
            && buf[sig_off + 1u] == 'E' && buf[sig_off + 2u] == 'F'
            && buf[sig_off + 3u] == 'S'))
    {
      an_set_err (err, errlen, "malformed signature trailer", len - sig_off);
      return AN_E_SIG;
    }
    *meta_end = len;
    return AN_OK;
  }

  if (len - sig_off != AN_SIG_TRAILER_BYTES)
  {
    an_set_err (err, errlen, "unexpected bytes after signature", len - sig_off);
    return AN_E_SIG;
  }
  {
    uint32_t slen = ((uint32_t)buf[sig_off + 4u] << 24)
                    | ((uint32_t)buf[sig_off + 5u] << 16)
                    | ((uint32_t)buf[sig_off + 6u] << 8)
                    | (uint32_t)buf[sig_off + 7u];
    uint8_t ver = buf[sig_off + 8u];
    uint8_t alg = buf[sig_off + 9u];
    uint8_t rsv0 = buf[sig_off + 10u];
    uint8_t rsv1 = buf[sig_off + 11u];

    if (slen != AN_SIG_TRAILER_BYTES - 8u || ver != 1u
        || alg != AN_SIG_ALG_SPX_B2S_128S || rsv0 != 0u || rsv1 != 0u)
    {
      an_set_err (err, errlen, "unsupported signature header", alg);
      return AN_E_SIG;
    }
#if defined(AN_SIG)
    {
      uint32_t k, found = UINT32_MAX;
      if (keys == NULL || nkeys == 0u)
      {
        if (enforce)
        {
          an_set_err (err, errlen, "no trusted keys configured", 0);
          return AN_E_SIG;
        }
        return AN_OK;
      }
      /*@ loop variant nkeys - k; */
      for (k = 0u; k < nkeys; k++)
      {
        uint32_t j;
        uint8_t diff = 0u;
        /*@ loop variant AN_SIG_KEYID_BYTES - j; */
        for (j = 0u; j < AN_SIG_KEYID_BYTES; j++)
          diff |= (uint8_t)(buf[sig_off + 12u + j] ^ keys[k].key_id[j]);
        if (diff == 0u)
        {
          found = k;
          break;
        }
      }
      if (found == UINT32_MAX)
      {
        an_set_err (err, errlen, "untrusted signature key", 0);
        return AN_E_SIG;
      }
      if (!an_sig_verify (buf, sig_off, buf + sig_off + AN_SIG_TRAILER_HDR,
                          keys[found].pk))
      {
        an_set_err (err, errlen, "invalid lef signature", 0);
        return AN_E_SIG;
      }
      *sig_verified = true;
    }
#endif
  }
  return AN_OK;
}

an_status an_load_with (const uint8_t *buf, uint32_t len,
                        const an_load_opts *opts, an_prog *p, char *err,
                        uint32_t errlen)
{
  vctx v;
  uint32_t msize, gsize, psize, csize, body, meta_end;
  uint32_t seg[4];
  an_status st;
  uint32_t n = 0, i;
  uint16_t idx;
  uint8_t *rest_used = NULL;
  uint32_t learn_max = opts ? opts->learn_max : AN_MAX_LEARN;
  bool sig_verified = false;

  an_memset (p, 0, sizeof (*p));
  an_memset (&v, 0, sizeof (v));
  v.p = p;
  v.err = err;
  v.errlen = errlen;
  p->tier = opts ? opts->tier : AN_TIER_FULL;
  p->helpers = opts ? opts->helpers : AN_HCAT_ALL;

#if defined(AN_KERNEL)
  if (p->tier != AN_TIER_KERNEL)
  {
    an_set_err (err, errlen, "kernel build accepts only kernel tier", 0);
    return AN_E_VERIFY;
  }
#endif

  /* 1. header */
  st = lef_header (buf, len, seg, err, errlen);
  if (st != AN_OK)
    return st;
  msize = seg[0];
  gsize = seg[1];
  psize = seg[2];
  csize = seg[3];
  body = msize + gsize + psize + csize;
  if (len < LEF_HDR || body > len - LEF_HDR)
    return AN_E_FORMAT;

  /* 1a. verify LEFS signature BEFORE allocating or parsing bytecode/metadata */
  st = verify_lef_sig (buf, LEF_HDR + body, len, opts, &meta_end, &sig_verified,
                       err, errlen);
  if (st != AN_OK)
    return st;
  if (meta_end > len)
    return AN_E_FORMAT;
  p->sig_verified = sig_verified;

  {
    uint32_t bsz = body == 0u ? 1u : body;
    size_t sz = ver_alloc_bytes (bsz, 1u,
#ifdef EVA_LEN
                                 EVA_LEN
#else
                                 0u
#endif
    );
    p->body = (uint8_t *)os_malloc (sz);
    if (p->body == NULL)
      return AN_E_NOMEM;
    an_memset (p->body, 0, sz);
    /*@ loop variant body - i; */
    for (i = 0; i < body; i++)
    {
      uint32_t src = LEF_HDR + i;
      if (src >= len)
      {
        an_unload (p);
        return AN_E_FORMAT;
      }
      p->body[i] = buf[src];
    }
  }
  p->body_len = body;
  p->mem_off = 0;
  p->mem_len = msize;
  p->glob_off = msize;
  p->glob_len = gsize;
  p->prog_off = msize + gsize;
  p->prog_len = psize;

  /* 1b. metadata trailer (the old VM ignores bytes after the body) */
  st = parse_meta (p, buf, LEF_HDR + body, meta_end, learn_max, err, errlen);
  if (st != AN_OK)
  {
    an_unload (p);
    return st;
  }

  /* 2. symbol table */
  st = lef_symtab (p, err, errlen);
  if (st != AN_OK)
  {
    an_unload (p);
    return st;
  }

  /* 3. decode */
  st = count_and_record (&v, p->glob_off, gsize, false, &n);
  if (st == AN_OK)
  {
    v.gn = n;
    st = count_and_record (&v, p->prog_off, psize, false, &n);
  }
  if (st != AN_OK)
  {
    an_unload (p);
    return AN_E_VERIFY;
  }
  if (n == 0u || n > AN_MAX_INSNS || n > gsize + psize)
  {
    an_set_err (err, errlen, "instruction count out of range", n);
    an_unload (p);
    return AN_E_VERIFY;
  }
  v.n = n;
  {
    uint32_t cap =
#ifdef EVA_LEN
      EVA_LEN
#else
      0u
#endif
      ;
    size_t sz4 = ver_alloc_bytes (n, 4u, cap);
    size_t sz2 = ver_alloc_bytes (n, 2u, cap);
    v.off = (uint32_t *)os_malloc (sz4);
    v.depth = (uint16_t *)os_malloc (sz2);
    v.pend = (uint16_t *)os_malloc (sz2);
    v.owner = (uint16_t *)os_malloc (sz2);
    v.work = (uint32_t *)os_malloc (sz4);
    p->fns = (an_fn *)os_malloc (sizeof (an_fn) * AN_MAX_FUNCS);
    if (!v.off || !v.depth || !v.pend || !v.owner || !v.work || !p->fns)
    {
      free_ctx (&v);
      an_unload (p);
      return AN_E_NOMEM;
    }
    p->ir_len = n;
    p->pool_len = 0u;
    an_memset (v.off, 0, sz4);
    an_memset (v.depth, 0xFF, sz2);
    an_memset (v.pend, 0, sz2);
    an_memset (v.owner, 0, sz2);
    an_memset (v.work, 0, sz4);
    an_memset (p->fns, 0, sizeof (an_fn) * AN_MAX_FUNCS);
  }
  {
    uint32_t c = 0;
    st = count_and_record (&v, p->glob_off, gsize, true, &c);
    if (st == AN_OK)
    {
      c = v.gn;
      st = count_and_record (&v, p->prog_off, psize, true, &c);
    }
  }

  /* 4. functions: init first, then main, then literals/closures */
  if (st == AN_OK)
  {
    if (v.gn == 0u)
      st = fail (&v, "empty global segment", 0);
    else
      st = add_fn (&v, 0, AN_FN_GLOBAL_INIT, 0, 0, 0, &p->fn_init);
  }
  if (st == AN_OK)
  {
    uint32_t m = find_insn (&v, true, p->entry);
    if (m == UINT32_MAX)
      st = fail (&v, "main entry is not an instruction", p->entry);
    else
      st = add_fn (&v, m, AN_FN_MAIN, 0, 0, 0, &p->fn_main);
  }
  if (st == AN_OK && p->nrest > 0u && p->rest != NULL)
  {
    size_t rsz = ver_alloc_bytes ((p->nrest + 7u) / 8u, 1u,
#ifdef EVA_LEN
                                  (EVA_LEN + 7u) / 8u
#else
                                  0u
#endif
    );
    rest_used = (uint8_t *)os_malloc (rsz);
    if (rest_used == NULL)
      st = AN_E_NOMEM;
    else
      an_memset (rest_used, 0, rsz);
  }
  /*@ loop variant n - i; */
  for (i = 0; st == AN_OK && i < n; i++)
  {
    dins d;
    if (!decode_at (&v, i, &d))
    {
      st = fail (&v, "internal: decode", i);
      break;
    }
    if (d.kind == K_OBJ && d.sub == AN_T_PROC)
    {
      uint32_t t = find_insn (&v, true, d.b);
      if (t == UINT32_MAX)
        st = fail (&v, "procedure entry is not an instruction", d.b);
      else if (d.a < 1u || d.a > AN_MAX_ARGC || d.c > d.a)
        st = fail (&v, "bad procedure arity", d.a);
      else
        st = add_fn (&v, t, AN_FN_PROC, (uint8_t)d.a, (uint8_t)d.c, 0, &idx);
    }
    else if (d.kind == K_CLOSURE)
    {
      uint32_t t = find_insn (&v, true, d.b);
      if (t == UINT32_MAX || d.a < 1u)
        st = fail (&v, "closure entry is not an instruction", d.b);
      else
      {
        uint8_t opt = (uint8_t)d.a;
        bool has_rest = false;
        uint16_t r;
        if (p->rest != NULL && rest_used != NULL)
        {
          /*@ loop variant p->nrest - r; */
          for (r = 0; r < p->nrest; r++)
            if ((p->rest[r] >> 8) == d.b)
            {
              opt = (uint8_t)(p->rest[r] & 0xFFu);
              has_rest = true;
              rest_used[r / 8u] |= (uint8_t)(1u << (r % 8u));
            }
        }
        if (has_rest && opt >= d.a)
          st = fail (&v, "rest index out of range", d.b);
        else
          st = add_fn (&v, t, AN_FN_CLOSURE, (uint8_t)d.a, opt, (uint8_t)d.c,
                       &idx);
      }
    }
  }

  if (rest_used != NULL)
  {
    uint16_t r;
    if (p->rest != NULL)
    {
      /*@ loop variant p->nrest - r; */
      for (r = 0; st == AN_OK && r < p->nrest; r++)
        if ((rest_used[r / 8u] & (1u << (r % 8u))) == 0u)
          st = fail (&v, "rest entry is not a closure", p->rest[r] >> 8);
    }
    os_free (rest_used);
  }

  /* 5. verify: global init first (defines nglobals), then the rest */
  if (st == AN_OK)
    st = verify_fn (&v, p->fn_init);
  /*@ loop variant p->nfns - idx; */
  for (idx = 0; st == AN_OK && idx < p->nfns; idx++)
    if (idx != p->fn_init)
      st = verify_fn (&v, idx);

  /* 6. emit: release verification worklist first and size pool exactly */
  if (v.work)
  {
    os_free (v.work);
    v.work = NULL;
  }
  if (st == AN_OK)
  {
    uint32_t cap = 0u
#ifdef EVA_LEN
                   + (uint32_t)EVA_LEN
#endif
      ;
    uint32_t pwords = count_pool_words (&v);
    size_t ir_sz = ver_alloc_bytes (n, 4u, cap);
    size_t pool_sz
      = (pwords > 0u) ? ver_alloc_bytes (pwords, 4u, cap * 2u) : 0u;
    p->ir = (uint32_t *)os_malloc (ir_sz);
    p->pool = (pool_sz > 0u) ? (uint32_t *)os_malloc (pool_sz) : NULL;
    if (!p->ir || (pool_sz > 0u && !p->pool))
      st = AN_E_NOMEM;
    else
    {
      p->pool_len = pwords;
      an_memset (p->ir, 0, ir_sz);
      if (p->pool)
        an_memset (p->pool, 0, pool_sz);
      st = emit (&v);
    }
  }

#if !defined(AN_KERNEL)
  if (st == AN_OK && p->ir_len > 0u)
  {
    p->ir_off = (uint16_t *)os_malloc ((size_t)p->ir_len * sizeof (uint16_t));
    if (p->ir_off)
    {
      uint32_t k;
      for (k = 0u; k < p->ir_len; k++)
      {
        uint32_t rel
          = (v.off[k] >= p->prog_off) ? (v.off[k] - p->prog_off) : 0xFFFFu;
        p->ir_off[k] = (rel < 0xFFFFu) ? (uint16_t)rel : 0xFFFFu;
      }
    }
  }
#endif

  free_ctx (&v);
  if (st != AN_OK)
  {
    an_unload (p);
    return st;
  }

#if !defined(AN_KERNEL)
  /* Relocate verified read-only tables into VOS XIP Flash (if enabled and
   * non-trivial) so the full VM SRAM pool stays free for the GC heap. */
  {
    size_t body_sz = (size_t)p->body_len;
    size_t ir_sz = (size_t)p->ir_len * sizeof (uint32_t);
    size_t pool_sz = (size_t)p->pool_len * sizeof (uint32_t);
    size_t fns_sz = (size_t)p->nfns * sizeof (an_fn);
    size_t iroff_sz = p->ir_off ? (size_t)p->ir_len * sizeof (uint16_t) : 0u;
    size_t total = ((body_sz + 3u) & ~3u) + ((ir_sz + 3u) & ~3u)
                   + ((pool_sz + 3u) & ~3u) + ((fns_sz + 3u) & ~3u)
                   + ((iroff_sz + 3u) & ~3u);
    if (total >= 4096u && os_xip_reserve (total))
    {
      const void *q;
      if (p->body && body_sz > 0u)
      {
        q = os_xip_store (p->body, body_sz);
        if (q)
        {
          os_free (p->body);
          p->body = (uint8_t *)(uintptr_t)q;
        }
      }
      if (p->ir && ir_sz > 0u)
      {
        q = os_xip_store (p->ir, ir_sz);
        if (q)
        {
          os_free (p->ir);
          p->ir = (uint32_t *)(uintptr_t)q;
        }
      }
      if (p->pool && pool_sz > 0u)
      {
        q = os_xip_store (p->pool, pool_sz);
        if (q)
        {
          os_free (p->pool);
          p->pool = (uint32_t *)(uintptr_t)q;
        }
      }
      if (p->fns && fns_sz > 0u)
      {
        q = os_xip_store (p->fns, fns_sz);
        if (q)
        {
          os_free (p->fns);
          p->fns = (an_fn *)(uintptr_t)q;
        }
      }
      if (p->ir_off && iroff_sz > 0u)
      {
        q = os_xip_store (p->ir_off, iroff_sz);
        if (q)
        {
          os_free (p->ir_off);
          p->ir_off = (uint16_t *)(uintptr_t)q;
        }
      }
    }
  }
#endif
  return AN_OK;
}

an_status an_load (const uint8_t *buf, uint32_t len, an_tier tier, an_prog *p,
                   char *err, uint32_t errlen)
{
  an_load_opts opts;
  an_memset (&opts, 0, sizeof (opts));
  opts.tier = tier;
  opts.learn_max = AN_MAX_LEARN;
  opts.helpers = AN_HCAT_ALL;
  return an_load_with (buf, len, &opts, p, err, errlen);
}

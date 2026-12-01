/* SPDX-License-Identifier: GPL-2.0-or-later */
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
  if (at >= seg_end || at < seg)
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
    if (avail < 2u)
      return false;
    fr = b[at + 1u];
    d->kind = (hi == 2u) ? K_FREE : (hi == 3u) ? K_CALL_FREE : K_FREE_SET;
    d->b = (uint32_t)((lo << 2) | (fr >> 6)); /* offset */
    d->a = (uint16_t)(fr & 63u);              /* up */
    d->len = 2;
    return true;
  }
  case 0x7:
    if (avail < 2u)
      return false;
    d->kind = K_LOCAL_SET;
    d->a = (uint16_t)(((uint32_t)lo << 8) | b[at + 1u]);
    d->len = 2;
    return true;
  case 0xA:
  {
    uint8_t x;
    if (avail < 2u)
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
    if (avail < 3u)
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
    if (avail < 4u || lo != 1u)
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
    if (avail < 2u)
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
      if (avail < 2u)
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
      if (avail < 3u)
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
    if (avail < 2u)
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
        if (room < 4u)
          return false;
        d->b = an_be32 (&b[pl]);
        d->len = 6;
        return true;
      case AN_T_STRING:
      case AN_T_KEYWORD:
      {
        uint32_t i = 0;
        /*@ loop variant room - i; */
        while (i < room && i <= AN_MAX_STR && b[pl + i] != 0u)
          i++;
        if (i >= room || i > AN_MAX_STR)
          return false;
        d->b = pl; /* body offset of the string */
        d->c = i;  /* length */
        d->len = 2u + i + 1u;
        return true;
      }
      case AN_T_PROC:
        if (room < 4u)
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
        if (room < 2u)
          return false;
        d->b = an_be16 (&b[pl]);
        d->len = 4;
        return true;
      case AN_T_RAT_POS:
      case AN_T_RAT_NEG:
      case AN_T_CPX:
        if (room < 4u)
          return false;
        d->b = an_be16 (&b[pl]);
        d->c = an_be16 (&b[pl + 2u]);
        d->len = 6;
        return true;
      case AN_T_CPX_INEXACT:
        if (room < 8u)
          return false;
        d->b = an_be32 (&b[pl]);
        d->c = an_be32 (&b[pl + 4u]);
        d->len = 10;
        return true;
      case AN_T_BV:
      case AN_T_MBV:
      {
        uint32_t size;
        if (room < 2u)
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
  /*@ loop variant hi - lo; */
  while (lo < hi)
  {
    uint32_t mid = lo + (hi - lo) / 2u;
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
  /*@ loop variant p->nfns - i; */
  for (i = 0; i < p->nfns; i++)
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
  for (i = 0; i < p->nfns; i++)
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
  if (i < first || i >= last)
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

  if (e->count < 2u || (uint32_t)e->count - 1u > AN_MAX_LEARN_OBJS)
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
  cur = (e->first < sp->n) ? sp->node[e->first].next : AN_CSEXP_NONE;
  /*@ loop variant nobj - i; */
  for (i = 0; i < nobj; i++)
  {
    const an_csnode *obj;
    uint16_t head;
    if (cur >= sp->n)
    {
      an_set_err (err, errlen, "learn: truncated object list", i);
      return AN_E_FORMAT;
    }
    obj = &sp->node[cur];
    if (obj->atom || obj->count < 2u || obj->first >= sp->n)
    {
      an_set_err (err, errlen, "learn: malformed object", i);
      return AN_E_FORMAT;
    }
    head = obj->first;
    if (an_csexp_atom_is (sp, buf, head, "hist"))
    {
      uint16_t el_id = sp->node[head].next;
      const an_csnode *el;
      if (obj->count != 2u || el_id >= sp->n)
      {
        an_set_err (err, errlen, "learn: hist expects (hist (edges...))", i);
        return AN_E_FORMAT;
      }
      el = &sp->node[el_id];
      if (el->atom || el->count < 1u || el->count > 4096u
          || total_edges > 65536u - el->count)
      {
        an_set_err (err, errlen, "learn: hist edge count out of range", i);
        return AN_E_FORMAT;
      }
      total_edges += el->count;
    }
    cur = obj->next;
  }

  p->learn_objs = (an_learn_desc *)os_malloc (nobj * sizeof (an_learn_desc));
  if (p->learn_objs == NULL)
    return AN_E_NOMEM;
  if (total_edges > 0u)
  {
    p->learn_edges = (int32_t *)os_malloc (total_edges * sizeof (int32_t));
    if (p->learn_edges == NULL)
      return AN_E_NOMEM;
  }

  /* Pass 2: validate each object, record descriptors, compute exact layout. */
  cur = sp->node[e->first].next;
  /*@ loop variant nobj - i; */
  for (i = 0; i < nobj; i++)
  {
    const an_csnode *obj = &sp->node[cur];
    uint16_t head = obj->first;
    uint16_t a1 = sp->node[head].next;
    an_learn_desc *d = &p->learn_objs[i];
    uint64_t data = 0, obj_size;

    an_memset (d, 0, sizeof (*d));
    if (an_csexp_atom_is (sp, buf, head, "ewma"))
    {
      uint32_t shift;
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
      uint16_t a2 = (a1 < sp->n) ? sp->node[a1].next : AN_CSEXP_NONE;
      uint32_t w, dep;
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
      const an_csnode *el = &sp->node[a1];
      uint32_t ne = el->count, k, base = edge_pos;
      uint16_t ec = el->first;
      int32_t prev = 0;
      /*@ loop variant ne - k; */
      for (k = 0; k < ne; k++)
      {
        int32_t ev;
        if (ec >= sp->n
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
      uint16_t a2 = (a1 < sp->n) ? sp->node[a1].next : AN_CSEXP_NONE;
      uint16_t a3 = (a2 < sp->n) ? sp->node[a2].next : AN_CSEXP_NONE;
      uint16_t a4 = (a3 < sp->n) ? sp->node[a3].next : AN_CSEXP_NONE;
      uint16_t a5 = (a4 < sp->n) ? sp->node[a4].next : AN_CSEXP_NONE;
      uint32_t n;
      int32_t lr, step, wmin, wmax;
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

static an_status parse_meta_in (an_prog *p, const uint8_t *t, uint32_t len,
                                uint32_t learn_max, char *err, uint32_t errlen,
                                an_csexp *sp);

static an_status parse_meta (an_prog *p, const uint8_t *t, uint32_t len,
                             uint32_t learn_max, char *err, uint32_t errlen)
{
  /* the node array is too big for a kernel stack frame: allocate it */
  an_csexp *sp = (an_csexp *)os_malloc (sizeof (an_csexp));
  an_status st;
  if (sp == NULL)
    return AN_E_NOMEM;
  st = parse_meta_in (p, t, len, learn_max, err, errlen, sp);
  os_free (sp);
  return st;
}

static an_status parse_meta_in (an_prog *p, const uint8_t *t, uint32_t len,
                                uint32_t learn_max, char *err, uint32_t errlen,
                                an_csexp *sp)
{
  uint32_t mlen, v;
  uint16_t c;
  bool have_version = false, have_learn = false, have_rest = false;

  if (learn_max > AN_MAX_LEARN)
    learn_max = AN_MAX_LEARN;
  if (len == 0u)
    return AN_OK;
  if (len < 8u || t[0] != 'L' || t[1] != 'E' || t[2] != 'F' || t[3] != 'M')
  {
    an_set_err (err, errlen, "unknown data after the lef body", len);
    return AN_E_FORMAT;
  }
  mlen = an_be32 (&t[4]);
  if (mlen != len - 8u)
  {
    an_set_err (err, errlen, "metadata length mismatch", mlen);
    return AN_E_FORMAT;
  }
  if (an_csexp_parse (&t[8], mlen, sp) != AN_OK || sp->node[0].atom
      || !an_csexp_atom_is (sp, &t[8], sp->node[0].first, "lef-meta"))
  {
    an_set_err (err, errlen, "malformed metadata", 0);
    return AN_E_FORMAT;
  }
  c = sp->node[sp->node[0].first].next;
  /*@ loop variant AN_CSEXP_NODES; */
  while (c != AN_CSEXP_NONE && c < sp->n)
  {
    const an_csnode *e = &sp->node[c];
    uint16_t key = e->first;
    uint16_t val = (key < sp->n) ? sp->node[key].next : AN_CSEXP_NONE;
    if (!e->atom && e->count >= 1u && an_csexp_atom_is (sp, &t[8], key, "learn")
        && !have_learn)
    {
      an_status st = parse_learn_meta (p, sp, &t[8], e, learn_max, err, errlen);
      if (st != AN_OK)
        return st;
      have_learn = true;
      c = e->next;
      continue;
    }
    if (!e->atom && e->count >= 1u && an_csexp_atom_is (sp, &t[8], key, "rest")
        && !have_rest)
    {
      uint32_t n = (uint32_t)e->count - 1u, i, off, idx, prev = 0;
      uint16_t a = val;
      if (n == 0u || (n & 1u) != 0u || n / 2u > AN_MAX_FUNCS)
      {
        an_set_err (err, errlen, "rest: expects offset/index pairs", n);
        return AN_E_FORMAT;
      }
      p->rest = (uint32_t *)os_malloc ((n / 2u) * sizeof (uint32_t));
      if (p->rest == NULL)
        return AN_E_NOMEM;
      /*@ loop variant n - i; */
      for (i = 0; i < n; i += 2u)
      {
        uint16_t b = (a < sp->n) ? sp->node[a].next : AN_CSEXP_NONE;
        if (!an_csexp_atom_u32 (sp, &t[8], a, 0xFFFFFFu, &off)
            || !an_csexp_atom_u32 (sp, &t[8], b, AN_MAX_ARGC, &idx) || idx < 1u
            || (i > 0u && off <= prev))
        {
          an_set_err (err, errlen, "rest: bad entry", i / 2u);
          return AN_E_FORMAT;
        }
        p->rest[i / 2u] = off << 8 | idx;
        prev = off;
        a = sp->node[b].next;
      }
      p->nrest = (uint16_t)(n / 2u);
      have_rest = true;
      c = e->next;
      continue;
    }
    if (e->atom || e->count != 2u)
    {
      an_set_err (err, errlen, "metadata entry must be (key value)", c);
      return AN_E_FORMAT;
    }
    if (an_csexp_atom_is (sp, &t[8], key, "version") && !have_version)
    {
      if (!an_csexp_atom_u32 (sp, &t[8], val, 1u, &v) || v != 1u)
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
  return AN_OK;
}

/* ---------------------------------------------------------------- */
/* Per-function abstract interpretation                               */
/* ---------------------------------------------------------------- */

static an_status verify_fn (vctx *v, uint16_t fi)
{
  an_prog *p = v->p;
  an_fn *f = &p->fns[fi];
  uint32_t seg, seg_end, first, last;
  uint32_t entry_depth, maxd;
  uint32_t env = f->env;
  bool is_init = (f->kind == AN_FN_GLOBAL_INIT);
  bool have_halt_depth = false;
  uint32_t halt_depth = 0;
  an_status st;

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
    uint32_t i = v->work[--v->nwork];
    uint32_t d = v->depth[i];
    uint16_t pid = v->pend[i];
    uint32_t floor = pop_floor (v, pid);
    uint32_t next = i + 1u;
    dins di;
    uint32_t pops = 0, pushes = 0;
    bool falls = true;
    bool custom = false; /* successor state handled explicitly */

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
        if (cf == 0xFFFFu || p->fns[cf].kind != AN_FN_PROC)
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
      if (!prim_allowed (p, di.b))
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
      w = AN_IR (OP_FREE, d.a, d.b);
      break;
    case K_FREE_SET:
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
        p->pool[pool] = p->sym_off + d.b;
        w = AN_IR (OP_SYMBOL, 0, pool);
        pool++;
        break;
      case AN_T_INT:
        p->pool[pool] = d.b;
        w = AN_IR (OP_INT, 0, pool);
        pool++;
        break;
      case AN_T_STRING:
      case AN_T_KEYWORD:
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
        p->pool[pool] = d.b;
        w = AN_IR (OP_REAL, 0, pool);
        pool++;
        break;
      case AN_T_RAT_POS:
      case AN_T_RAT_NEG:
        p->pool[pool] = (d.b << 16) | d.c;
        w = AN_IR (OP_RAT, d.sub == AN_T_RAT_NEG ? 1u : 0u, pool);
        pool++;
        break;
      case AN_T_CPX:
        p->pool[pool] = (d.b << 16) | d.c;
        w = AN_IR (OP_CPX, 0, pool);
        pool++;
        break;
      case AN_T_CPX_INEXACT:
      case AN_T_BV:
      case AN_T_MBV:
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
  if (p->body)
    os_free (p->body);
  if (p->ir)
    os_free (p->ir);
  if (p->pool)
    os_free (p->pool);
  if (p->fns)
    os_free (p->fns);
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
      v->off[*count + n] = at;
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
  uint32_t body;
  if (buf == NULL || len < LEF_HDR || buf[0] != 'L' || buf[1] != 'E'
      || buf[2] != 'F')
  {
    an_set_err (err, errlen, "not a lef file", 0);
    return AN_E_FORMAT;
  }
  seg[0] = an_be32 (&buf[6]);
  seg[1] = an_be32 (&buf[10]);
  seg[2] = an_be32 (&buf[14]);
  seg[3] = an_be32 (&buf[18]);
  if (seg[0] > AN_MAX_CODE || seg[1] > AN_MAX_CODE || seg[2] > AN_MAX_CODE
      || seg[3] > AN_MAX_CODE)
  {
    an_set_err (err, errlen, "segment too large", 0);
    return AN_E_FORMAT;
  }
  body = seg[0] + seg[1] + seg[2] + seg[3];
  if (body > len - LEF_HDR)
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

an_status an_load_with (const uint8_t *buf, uint32_t len,
                        const an_load_opts *opts, an_prog *p, char *err,
                        uint32_t errlen)
{
  vctx v;
  uint32_t msize, gsize, psize, csize, body;
  uint32_t seg[4];
  an_status st;
  uint32_t n = 0, i;
  uint16_t idx;
  uint8_t *rest_used = NULL;
  uint32_t learn_max = opts ? opts->learn_max : AN_MAX_LEARN;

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
  p->body = (uint8_t *)os_malloc (body == 0u ? 1u : body);
  if (p->body == NULL)
    return AN_E_NOMEM;
  an_memcpy (p->body, &buf[LEF_HDR], body);
  p->body_len = body;
  p->mem_off = 0;
  p->mem_len = msize;
  p->glob_off = msize;
  p->glob_len = gsize;
  p->prog_off = msize + gsize;
  p->prog_len = psize;

  /* 1b. metadata trailer (the old VM ignores bytes after the body) */
  st = parse_meta (p, &buf[LEF_HDR + body], len - LEF_HDR - body, learn_max,
                   err, errlen);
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
  if (n == 0u || n > AN_MAX_INSNS)
  {
    an_set_err (err, errlen, "instruction count out of range", n);
    an_unload (p);
    return AN_E_VERIFY;
  }
  v.n = n;
  v.off = (uint32_t *)os_malloc ((size_t)n * 4u);
  v.depth = (uint16_t *)os_malloc ((size_t)n * 2u);
  v.pend = (uint16_t *)os_malloc ((size_t)n * 2u);
  v.owner = (uint16_t *)os_malloc ((size_t)n * 2u);
  v.work = (uint32_t *)os_malloc ((size_t)n * 4u);
  p->ir = (uint32_t *)os_malloc ((size_t)n * 4u);
  p->pool = (uint32_t *)os_malloc ((size_t)n * 8u);
  p->fns = (an_fn *)os_malloc (sizeof (an_fn) * AN_MAX_FUNCS);
  if (!v.off || !v.depth || !v.pend || !v.owner || !v.work || !p->ir || !p->pool
      || !p->fns)
  {
    free_ctx (&v);
    an_unload (p);
    return AN_E_NOMEM;
  }
  p->ir_len = n;
  p->pool_len = n * 2u;
  /*@ loop variant n - i; */
  for (i = 0; i < n; i++)
  {
    v.depth[i] = UNVISITED;
    v.pend[i] = 0;
    v.owner[i] = 0;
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
  if (st == AN_OK && p->nrest > 0u)
  {
    rest_used = (uint8_t *)os_malloc ((p->nrest + 7u) / 8u);
    if (rest_used == NULL)
      st = AN_E_NOMEM;
    else
      an_memset (rest_used, 0, (p->nrest + 7u) / 8u);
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
        /*@ loop variant p->nrest - r; */
        for (r = 0; r < p->nrest; r++)
          if ((p->rest[r] >> 8) == d.b)
          {
            opt = (uint8_t)(p->rest[r] & 0xFFu);
            has_rest = true;
            rest_used[r / 8u] |= (uint8_t)(1u << (r % 8u));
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
    /*@ loop variant p->nrest - r; */
    for (r = 0; st == AN_OK && r < p->nrest; r++)
      if ((rest_used[r / 8u] & (1u << (r % 8u))) == 0u)
        st = fail (&v, "rest entry is not a closure", p->rest[r] >> 8);
    os_free (rest_used);
  }

  /* 5. verify: global init first (defines nglobals), then the rest */
  if (st == AN_OK)
    st = verify_fn (&v, p->fn_init);
  /*@ loop variant p->nfns - idx; */
  for (idx = 0; st == AN_OK && idx < p->nfns; idx++)
    if (idx != p->fn_init)
      st = verify_fn (&v, idx);

  /* 6. emit */
  if (st == AN_OK)
    st = emit (&v);

  free_ctx (&v);
  if (st != AN_OK)
  {
    an_unload (p);
    return st;
  }
  return AN_OK;
}

an_status an_load (const uint8_t *buf, uint32_t len, an_tier tier, an_prog *p,
                   char *err, uint32_t errlen)
{
  an_load_opts opts;
  opts.tier = tier;
  opts.learn_max = AN_MAX_LEARN;
  opts.helpers = AN_HCAT_ALL;
  return an_load_with (buf, len, &opts, p, err, errlen);
}

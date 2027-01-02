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
 * Event input helpers (primitives 150..151) and bounded react codec.
 *
 * Host-supplied verdict/event S-expressions are read-only and materialized
 * into the VM heap on demand via an iterative, depth-bounded tree builder
 * rooted in one temporary root slot.  React outputs are validated into a
 * flat, control-flow-free action array (an_react) before leaving the VM.
 */
#include "an_internal.h"

#define H_EVENT_INPUT 150u
#define H_EVENT_INPUT_TEXT 151u

#define EV_WORK_LIMIT (AN_CSEXP_NODES * 2u)
#define EV_REACT_CLAUSES_MAX 32u

typedef struct ev_frame
{
  uint16_t cur_child;
  uint32_t parent_ref;
  uint32_t tail_ref;
} ev_frame;

static bool bytes_eq (const uint8_t *a, uint32_t alen, const char *lit)
{
  uint32_t i;
  /*@ loop variant alen - i; */
  for (i = 0u; i < alen; i++)
  {
    if (lit[i] == '\0' || a[i] != (uint8_t)lit[i])
      return false;
  }
  return lit[i] == '\0';
}

static bool try_parse_i32 (const uint8_t *s, uint32_t len, int32_t *out)
{
  uint32_t i = 0u;
  bool neg = false;
  uint64_t acc = 0u;
  uint64_t lim;

  if (len == 0u || len > 11u)
    return false;
  if (s[0] == '-')
  {
    if (len < 2u)
      return false;
    neg = true;
    i = 1u;
  }
  lim = neg ? (uint64_t)2147483648u : (uint64_t)2147483647u;
  /*@ loop variant len - i; */
  for (; i < len; i++)
  {
    uint8_t c = s[i];
    if (c < '0' || c > '9')
      return false;
    acc = acc * (uint64_t)10u + (uint64_t)(uint8_t)(c - '0');
    if (acc > lim)
      return false;
  }
  if (neg)
  {
    if (acc == (uint64_t)2147483648u)
      *out = (-2147483647 - 1);
    else
      *out = -(int32_t)acc;
  }
  else
  {
    *out = (int32_t)acc;
  }
  return true;
}

static bool find_prog_sym (const an_prog *p, const uint8_t *s, uint32_t slen,
                           uint32_t *out_v)
{
  uint32_t rel = 0u;

  if (p == NULL || p->body == NULL || p->sym_len == 0u
      || p->sym_off > p->body_len || p->sym_len > p->body_len - p->sym_off)
    return false;
  /*@ loop variant p->sym_len - rel; */
  while (rel < p->sym_len)
  {
    uint32_t end = rel;
    /*@ loop variant p->sym_len - end; */
    while (end < p->sym_len && p->body[p->sym_off + end] != 0u)
      end++;
    if (end >= p->sym_len)
      break;
    if (end - rel == slen)
    {
      uint32_t k = 0u;
      bool eq = true;
      /*@ loop variant slen - k; */
      for (k = 0u; k < slen; k++)
      {
        if (p->body[p->sym_off + rel + k] != s[k])
        {
          eq = false;
          break;
        }
      }
      if (eq)
      {
        *out_v = p->sym_off + rel;
        return true;
      }
    }
    rel = end + 1u;
  }
  return false;
}

static an_status materialize_atom (an_vm *vm, const an_csexp *sp,
                                   const uint8_t *buf, const an_csnode *nd,
                                   an_obj *out)
{
  uint32_t off = nd->off;
  uint32_t nlen = nd->len;
  uint32_t blen = sp->buflen;
  uint32_t i, sym_v = 0u;
  int32_t iv = 0;
  an_status st;

  if (off > blen || nlen > blen - off)
    return AN_E_FORMAT;
  if (nd->atom == AN_CS_ATOM)
  {
    const uint8_t *p = buf + off;
    if (bytes_eq (p, nlen, "#t"))
    {
      *out = an_true ();
      return AN_OK;
    }
    if (bytes_eq (p, nlen, "#f"))
    {
      *out = an_false ();
      return AN_OK;
    }
    if (try_parse_i32 (p, nlen, &iv))
    {
      *out = an_int (iv);
      return AN_OK;
    }
    if (find_prog_sym (vm->prog, p, nlen, &sym_v))
    {
      *out = an_mk (AN_T_SYMBOL, 0u, sym_v);
      return AN_OK;
    }
  }
  if (nlen > AN_MAX_STR)
    return AN_E_RANGE;
  st = an_new_bytes (vm, AN_T_MSTRING, nlen, out);
  if (st != AN_OK)
    return st;
  /*@ loop variant nlen - i; */
  for (i = 0u; i < nlen; i++)
    an_heap_set_byte (vm, out->v, i, buf[off + i]);
  return AN_OK;
}

static an_status materialize_event_sexp (an_vm *vm, an_obj *out)
{
  const an_csexp *sp = (const an_csexp *)vm->event_sexp;
  const uint8_t *buf = vm->event_in;
  ev_frame frames[AN_CSEXP_DEPTH];
  an_obj sentinel;
  uint32_t d = 0u;
  uint32_t steps = 0u;
  an_status st;

  if (buf == NULL || vm->event_in_len == 0u || sp == NULL)
  {
    *out = an_false ();
    return AN_OK;
  }
  if (sp->n == 0u || sp->n > AN_CSEXP_NODES || sp->buflen > vm->event_in_len)
    return AN_E_FORMAT;
  if (sp->node[0].atom != AN_CS_LIST)
    return materialize_atom (vm, sp, buf, &sp->node[0], out);
  if (sp->node[0].first == AN_CSEXP_NONE)
  {
    *out = an_null ();
    return AN_OK;
  }

  st = an_cons (vm, an_null (), an_null (), &sentinel);
  if (st != AN_OK)
    return st;
  if (!an_push_root (vm, sentinel))
    return AN_E_INTERNAL;

  frames[0].cur_child = sp->node[0].first;
  frames[0].parent_ref = sentinel.v;
  frames[0].tail_ref = 0u;

  /*@ loop variant EV_WORK_LIMIT - steps; */
  while (steps < EV_WORK_LIMIT)
  {
    uint16_t cid;
    const an_csnode *nd;
    an_obj cell;

    steps++;
    /*@ loop variant d; */
    while (frames[d].cur_child == AN_CSEXP_NONE)
    {
      if (d == 0u)
      {
        *out = an_car (vm, vm->roots[vm->nroots - 1u]);
        an_pop_roots (vm, 1u);
        return AN_OK;
      }
      d--;
    }

    cid = frames[d].cur_child;
    if (cid >= sp->n || cid >= AN_CSEXP_NODES)
    {
      st = AN_E_FORMAT;
      goto fail;
    }
    nd = &sp->node[cid];
    frames[d].cur_child = nd->next;

    st = an_charge (vm, 1u);
    if (st != AN_OK)
      goto fail;
    st = an_cons (vm, an_null (), an_null (), &cell);
    if (st != AN_OK)
      goto fail;

    if (frames[d].tail_ref == 0u)
      an_heap_set (vm, frames[d].parent_ref, 0u, cell);
    else
      an_heap_set (vm, frames[d].tail_ref, 2u, cell);
    frames[d].tail_ref = cell.v;

    if (nd->atom == AN_CS_LIST)
    {
      if (nd->first != AN_CSEXP_NONE)
      {
        if (d + 1u >= AN_CSEXP_DEPTH)
        {
          st = AN_E_FORMAT;
          goto fail;
        }
        d++;
        frames[d].cur_child = nd->first;
        frames[d].parent_ref = cell.v;
        frames[d].tail_ref = 0u;
      }
    }
    else
    {
      an_obj val;
      st = materialize_atom (vm, sp, buf, nd, &val);
      if (st != AN_OK)
        goto fail;
      an_heap_set (vm, cell.v, 0u, val);
    }
  }
  st = AN_E_FORMAT;

fail:
  an_pop_roots (vm, 1u);
  return st;
}

bool an_event_implemented (uint16_t pn)
{
  return pn == H_EVENT_INPUT || pn == H_EVENT_INPUT_TEXT;
}

an_status an_event_call (an_vm *vm, uint16_t pn, const an_obj *args,
                         an_obj *out)
{
  an_status st;
  uint32_t i;

  (void)args;
  *out = an_unspec ();

  switch (pn)
  {
  case H_EVENT_INPUT:
    st = an_charge (vm, 16u);
    if (st != AN_OK)
      return st;
    return materialize_event_sexp (vm, out);

  case H_EVENT_INPUT_TEXT:
    st = an_charge (vm, 8u);
    if (st != AN_OK)
      return st;
    if (vm->event_in == NULL || vm->event_in_len == 0u)
    {
      *out = an_false ();
      return AN_OK;
    }
    if (vm->event_in_len > AN_MAX_STR)
      return AN_E_RANGE;
    st = an_new_bytes (vm, AN_T_MBV, vm->event_in_len, out);
    if (st != AN_OK)
      return st;
    /*@ loop variant vm->event_in_len - i; */
    for (i = 0u; i < vm->event_in_len; i++)
      an_heap_set_byte (vm, out->v, i, vm->event_in[i]);
    return AN_OK;

  default:
    return AN_E_UNSUPPORTED;
  }
}

/* ---------------------------------------------------------------- */
/* Bounded react codec                                                */
/* ---------------------------------------------------------------- */

static bool is_name_obj (an_obj o)
{
  return o.t == AN_T_SYMBOL || o.t == AN_T_STRING || o.t == AN_T_MSTRING;
}

static bool obj_name_is (const an_vm *vm, an_obj o, const char *lit)
{
  uint32_t len, i;

  if (!is_name_obj (o))
    return false;
  len = an_seq_len (vm, o);
  /*@ loop variant len - i; */
  for (i = 0u; i < len; i++)
  {
    if (lit[i] == '\0' || an_seq_byte (vm, o, i) != (uint8_t)lit[i])
      return false;
  }
  return lit[i] == '\0';
}

static const char *react_op_name (uint16_t op)
{
  switch (op)
  {
  case AN_REACT_ALLOW:
    return "allow";
  case AN_REACT_LOG:
    return "log";
  case AN_REACT_ALERT:
    return "alert";
  case AN_REACT_RATE_LIMIT:
    return "rate-limit";
  case AN_REACT_KILL:
    return "kill";
  case AN_REACT_BLOCK:
    return "block";
  case AN_REACT_ISOLATE:
    return "isolate";
  case AN_REACT_QUARANTINE:
    return "quarantine";
  default:
    return NULL;
  }
}

static uint16_t match_react_op (const an_vm *vm, an_obj o)
{
  uint16_t op;
  for (op = AN_REACT_ALLOW; op <= AN_REACT_QUARANTINE; op++)
  {
    const char *name = react_op_name (op);
    if (name != NULL && obj_name_is (vm, o, name))
      return op;
  }
  return 0u;
}

static an_status check_proper_short (const an_vm *vm, an_obj cur,
                                     uint32_t limit)
{
  uint32_t steps = 0u;
  /*@ loop variant limit - steps; */
  while (steps < limit)
  {
    if (cur.t == AN_T_NULL)
      return AN_OK;
    if (cur.t != AN_T_PAIR)
      return AN_E_TYPE;
    cur = an_cdr (vm, cur);
    steps++;
  }
  return AN_E_RANGE;
}

static an_status parse_act_head_args (const an_vm *vm, an_obj op_obj,
                                      an_obj rest, an_react *out)
{
  uint16_t op = match_react_op (vm, op_obj);
  an_react_act *act;
  uint32_t k;

  if (op == 0u)
    return AN_E_TYPE;
  if (out->n_acts >= AN_REACT_MAX_ACTS)
    return AN_E_RANGE;
  act = &out->act[out->n_acts];
  an_memset (act, 0, sizeof (*act));
  act->op = op;

  for (k = 0u; k < 2u; k++)
  {
    an_obj av;
    if (rest.t == AN_T_NULL)
      break;
    if (rest.t != AN_T_PAIR)
      return AN_E_TYPE;
    av = an_car (vm, rest);
    rest = an_cdr (vm, rest);
    if (av.t == AN_T_INT)
    {
      act->flags |= (uint16_t)(AN_REACT_ARG_INT << (2u * k));
      act->arg[k] = av.v;
    }
    else if (is_name_obj (av))
    {
      uint32_t slen = an_seq_len (vm, av);
      uint32_t off = out->str_used;
      uint32_t i;
      if (slen >= AN_REACT_STR_CAP || slen > (uint32_t)AN_REACT_STR_CAP - off)
        return AN_E_RANGE;
      /*@ loop variant slen - i; */
      for (i = 0u; i < slen; i++)
      {
        uint8_t ch = an_seq_byte (vm, av, i);
        if (ch < 0x20u || ch > 0x7Eu || ch == '"' || ch == '\\')
          return AN_E_TYPE;
        out->strbuf[off + i] = (char)ch;
      }
      out->str_used = (uint16_t)(off + slen);
      act->flags |= (uint16_t)(AN_REACT_ARG_STR << (2u * k));
      act->arg[k] = (off << 16) | slen;
    }
    else
    {
      return AN_E_TYPE;
    }
  }
  if (rest.t != AN_T_NULL)
    return AN_E_RANGE;
  out->n_acts++;
  return AN_OK;
}

static an_status parse_act_item (const an_vm *vm, an_obj item, an_react *out)
{
  if (item.t == AN_T_PAIR)
    return parse_act_head_args (vm, an_car (vm, item), an_cdr (vm, item), out);
  if (is_name_obj (item))
    return parse_act_head_args (vm, item, an_null (), out);
  return AN_E_TYPE;
}

an_status an_react_from_obj (const an_vm *vm, an_obj obj, an_react *out)
{
  an_obj head;
  an_status st;

  if (vm == NULL || out == NULL)
    return AN_E_INTERNAL;
  an_memset (out, 0, sizeof (*out));
  out->version = AN_REACT_ABI;

  if (obj.t != AN_T_PAIR)
    return AN_E_TYPE;
  head = an_car (vm, obj);

  if (obj_name_is (vm, head, "react"))
  {
    an_obj cur = an_cdr (vm, obj);
    uint32_t steps = 0u;

    /*@ loop variant EV_REACT_CLAUSES_MAX - steps; */
    while (cur.t == AN_T_PAIR && steps < EV_REACT_CLAUSES_MAX)
    {
      an_obj cl = an_car (vm, cur);
      an_obj key, val;
      cur = an_cdr (vm, cur);
      steps++;

      if (cl.t != AN_T_PAIR)
        return AN_E_TYPE;
      key = an_car (vm, cl);
      val = an_cdr (vm, cl);
      if (obj_name_is (vm, key, "v") || obj_name_is (vm, key, "version"))
      {
        an_obj vv;
        if (val.t != AN_T_PAIR || an_cdr (vm, val).t != AN_T_NULL)
          return AN_E_TYPE;
        vv = an_car (vm, val);
        if (vv.t != AN_T_INT || an_int_val (vv) != (int32_t)AN_REACT_ABI)
          return AN_E_RANGE;
      }
      else if (obj_name_is (vm, key, "act"))
      {
        an_obj first;
        if (val.t != AN_T_PAIR)
          return AN_E_TYPE;
        first = an_car (vm, val);
        if (first.t == AN_T_PAIR)
        {
          if (an_cdr (vm, val).t != AN_T_NULL)
            return AN_E_TYPE;
          st = parse_act_item (vm, first, out);
        }
        else
        {
          st = parse_act_head_args (vm, first, an_cdr (vm, val), out);
        }
        if (st != AN_OK)
          return st;
      }
      else if (obj_name_is (vm, key, "acts") || obj_name_is (vm, key, "batch"))
      {
        an_obj sub = val;
        uint32_t ssteps = 0u;
        /*@ loop variant AN_REACT_MAX_ACTS - ssteps; */
        while (sub.t == AN_T_PAIR && ssteps < AN_REACT_MAX_ACTS)
        {
          st = parse_act_item (vm, an_car (vm, sub), out);
          if (st != AN_OK)
            return st;
          sub = an_cdr (vm, sub);
          ssteps++;
        }
        if (sub.t != AN_T_NULL)
          return AN_E_RANGE;
      }
      else if (obj_name_is (vm, key, "scope") || obj_name_is (vm, key, "ttl")
               || obj_name_is (vm, key, "why"))
      {
        st = check_proper_short (vm, val, 32u);
        if (st != AN_OK)
          return st;
      }
      else
      {
        return AN_E_TYPE;
      }
    }
    if (cur.t != AN_T_NULL)
      return AN_E_RANGE;
  }
  else if (match_react_op (vm, head) != 0u)
  {
    st = parse_act_head_args (vm, head, an_cdr (vm, obj), out);
    if (st != AN_OK)
      return st;
  }
  else if (head.t == AN_T_PAIR)
  {
    an_obj cur = obj;
    uint32_t steps = 0u;
    /*@ loop variant AN_REACT_MAX_ACTS - steps; */
    while (cur.t == AN_T_PAIR && steps < AN_REACT_MAX_ACTS)
    {
      st = parse_act_item (vm, an_car (vm, cur), out);
      if (st != AN_OK)
        return st;
      cur = an_cdr (vm, cur);
      steps++;
    }
    if (cur.t != AN_T_NULL)
      return AN_E_RANGE;
  }
  else
  {
    return AN_E_TYPE;
  }

  if (out->n_acts == 0u || out->n_acts > AN_REACT_MAX_ACTS)
    return AN_E_RANGE;
  return AN_OK;
}

typedef struct r_writer
{
  char *buf;
  uint32_t cap;
  uint32_t pos;
} r_writer;

static void rw_ch (r_writer *w, char c)
{
  if (w->buf != NULL && w->cap > 0u && w->pos < w->cap - 1u)
    w->buf[w->pos] = c;
  w->pos++;
}

static void rw_str (r_writer *w, const char *s)
{
  uint32_t i = 0u;
  /*@ loop variant 64 - i; */
  while (i < 64u && s[i] != '\0')
  {
    rw_ch (w, s[i]);
    i++;
  }
}

static void rw_i32 (r_writer *w, int32_t v)
{
  char tmp[12];
  uint32_t u;
  uint32_t n = 0u;

  if (v < 0)
  {
    rw_ch (w, '-');
    u = (v == (-2147483647 - 1)) ? 2147483648u : (uint32_t)(-v);
  }
  else
  {
    u = (uint32_t)v;
  }
  if (u == 0u)
  {
    rw_ch (w, '0');
    return;
  }
  /*@ loop variant 11 - n; */
  while (u > 0u && n < sizeof (tmp))
  {
    tmp[n++] = (char)('0' + (u % 10u));
    u /= 10u;
  }
  /*@ loop variant n; */
  while (n > 0u)
  {
    n--;
    rw_ch (w, tmp[n]);
  }
}

uint32_t an_react_render (const an_react *r, char *buf, uint32_t cap)
{
  r_writer w;
  uint16_t i;

  w.buf = buf;
  w.cap = cap;
  w.pos = 0u;

  if (r == NULL || r->version != AN_REACT_ABI || r->n_acts == 0u
      || r->n_acts > AN_REACT_MAX_ACTS || r->str_used > AN_REACT_STR_CAP)
  {
    rw_str (&w, "(error bad-react)\n");
    if (buf != NULL && cap > 0u)
      buf[w.pos < cap ? w.pos : cap - 1u] = '\0';
    return w.pos;
  }

  for (i = 0u; i < r->n_acts; i++)
  {
    if (react_op_name (r->act[i].op) == NULL)
    {
      rw_str (&w, "(error bad-react)\n");
      if (buf != NULL && cap > 0u)
        buf[w.pos < cap ? w.pos : cap - 1u] = '\0';
      return w.pos;
    }
  }

  rw_str (&w, "(react (v 1) (acts");
  /*@ loop variant r->n_acts - i; */
  for (i = 0u; i < r->n_acts; i++)
  {
    const an_react_act *act = &r->act[i];
    uint32_t k;
    rw_str (&w, " (");
    rw_str (&w, react_op_name (act->op));
    for (k = 0u; k < 2u; k++)
    {
      uint16_t kind = (uint16_t)((act->flags >> (2u * k)) & 0x3u);
      if (kind == AN_REACT_ARG_INT)
      {
        rw_ch (&w, ' ');
        rw_i32 (&w, (int32_t)act->arg[k]);
      }
      else if (kind == AN_REACT_ARG_STR)
      {
        uint32_t off = act->arg[k] >> 16;
        uint32_t slen = act->arg[k] & 0xFFFFu;
        uint32_t j;
        if (off <= r->str_used && slen <= r->str_used - off)
        {
          rw_str (&w, " \"");
          /*@ loop variant slen - j; */
          for (j = 0u; j < slen; j++)
          {
            char ch = r->strbuf[off + j];
            if ((uint8_t)ch >= 0x20u && (uint8_t)ch <= 0x7Eu && ch != '"'
                && ch != '\\')
              rw_ch (&w, ch);
          }
          rw_ch (&w, '"');
        }
      }
    }
    rw_ch (&w, ')');
  }
  rw_str (&w, "))\n");

  if (buf != NULL && cap > 0u)
    buf[w.pos < cap ? w.pos : cap - 1u] = '\0';
  return w.pos;
}

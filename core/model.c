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
 * Read-only model slot and inference helpers (primitives 145..149) over
 * sonicboom-lite (sbl.h).
 *
 * Model packages are owned and verified by the host/VOS layer (shared across
 * VM instances); each VM receives its own caller-provided tensor_arena outside
 * the Scheme GC heap.  No allocation, no file I/O, no mutable globals.
 */
#include "an_internal.h"
#include "blake2s.h"
#include "pkg.h"
#include "plan.h"
#include "prim_table.h"
#include "sbl.h"

#define H_MODEL_LOADED 145u
#define H_MODEL_COST 146u
#define H_MODEL_HASH 147u
#define H_MODEL_CHOOSE 148u
#define H_MODEL_CHOOSE_IDS 149u

#define MODEL_INT32_MAX 2147483647u

static an_status map_sbl_err (int rc)
{
  switch (rc)
  {
  case SBL_OK:
    return AN_OK;
  case SBL_E_MEM:
    return AN_E_NOMEM;
  case SBL_E_SIG:
    return AN_E_SIG;
  case SBL_E_FORMAT:
  case SBL_E_VERSION:
    return AN_E_FORMAT;
  case SBL_E_PLAN:
    return AN_E_VERIFY;
  case SBL_E_INPUT:
  case SBL_E_ARG:
    return AN_E_RANGE;
  case SBL_E_CPU:
    return AN_E_UNSUPPORTED;
  default:
    return AN_E_INTERNAL;
  }
}

static uint32_t dtype_bytes (uint8_t dt)
{
  switch (dt)
  {
  case SBL_I8:
  case SBL_U8:
    return 1u;
  case SBL_U16:
  case SBL_I16:
    return 2u;
  case SBL_I32:
  case SBL_U32:
    return 4u;
  default:
    return 0u;
  }
}

an_status an_model_query_mem (const uint8_t *pkg, size_t len, size_t *model_mem,
                              size_t *scratch_mem)
{
  if (pkg == NULL || model_mem == NULL || scratch_mem == NULL)
    return AN_E_FORMAT;
  return map_sbl_err (sbl_query_mem (pkg, len, model_mem, scratch_mem));
}

an_status an_model_load (const uint8_t *pkg, size_t len,
                         const uint8_t pubkey[AN_MODEL_PK_BYTES],
                         uint8_t *model_mem, size_t model_mem_bytes,
                         an_model_info *out)
{
  sbl_model *m = NULL;
  sbl_arena arena;
  struct sbl_pkg_hdr h;
  struct sbl_plan_hdr ph;
  struct sbl_buf_desc in0;
  struct sbl_buf_desc ob;
  size_t body;
  size_t in0_off;
  size_t ob_off;
  uint64_t elems = 1u;
  uint32_t esz;
  uint32_t i;
  int rc;

  if (pkg == NULL || pubkey == NULL || model_mem == NULL || out == NULL)
    return AN_E_FORMAT;
  an_memset (out, 0, sizeof (*out));

  arena.base = model_mem;
  arena.size = model_mem_bytes;
  rc = sbl_load (&m, pkg, len, pubkey, SBL_CPU_SCALAR, arena);
  if (rc != SBL_OK)
    return map_sbl_err (rc);

  /* Extract input/output tensor metadata from the verified SBLK/SBLP header. */
  if (len < sizeof (h) + SBL_SIG_BYTES)
    return AN_E_FORMAT;
  body = len - SBL_SIG_BYTES;
  an_memcpy (&h, pkg, sizeof (h));
  if ((uint64_t)h.plan_off + sizeof (ph) > body)
    return AN_E_FORMAT;
  an_memcpy (&ph, pkg + h.plan_off, sizeof (ph));
  if (ph.input1 != SBL_NO_BUF)
    return AN_E_UNSUPPORTED; /* dual/classifier single-input models only */
  if (ph.input0 >= ph.n_buf || ph.output >= ph.n_buf)
    return AN_E_VERIFY;

  in0_off = (size_t)h.plan_off + sizeof (ph) + (size_t)ph.input0 * sizeof (in0);
  ob_off = (size_t)h.plan_off + sizeof (ph) + (size_t)ph.output * sizeof (ob);
  if (in0_off + sizeof (in0) > body || ob_off + sizeof (ob) > body)
    return AN_E_FORMAT;
  an_memcpy (&in0, pkg + in0_off, sizeof (in0));
  an_memcpy (&ob, pkg + ob_off, sizeof (ob));

  esz = dtype_bytes (in0.dtype);
  if (esz == 0u || in0.rank < 1u || in0.rank > 4u)
    return AN_E_VERIFY;
  for (i = 0u; i < 4u; i++)
  {
    uint32_t d = i < in0.rank ? in0.shape[i] : 1u;
    if (d == 0u)
      return AN_E_VERIFY;
    elems *= (uint64_t)d;
    if (elems > 0x10000000ull)
      return AN_E_RANGE;
  }
  if (elems * (uint64_t)esz > 0x7fffffffu)
    return AN_E_RANGE;

  if (sbl_blake2s (out->pkg_hash, AN_MODEL_HASH_BYTES, NULL, 0u, pkg, body)
      != 0)
    return AN_E_INTERNAL;

  out->model = m;
  out->input_dtype = in0.dtype;
  out->input_rank = in0.rank;
  for (i = 0u; i < 4u; i++)
    out->input_shape[i] = in0.shape[i];
  out->input_bytes = (uint32_t)(elems * (uint64_t)esz);
  out->n_outputs = ob.shape[0];
  out->scratch_bytes = ph.arena_bytes + 8u;
  out->cost = sbl_cost (m);
  return AN_OK;
}

static const uint8_t *bv_ptr (const an_vm *vm, an_obj o, uint32_t *len)
{
  *len = an_seq_len (vm, o);
  switch (o.t)
  {
  case AN_T_BV:
    if (o.v > vm->prog->body_len || vm->prog->body_len - o.v < *len)
      return NULL;
    return &vm->prog->body[o.v];
  case AN_T_MBV:
    if (an_heap_size (vm, o.v) < 1u + (*len + 3u) / 4u)
      return NULL;
    return (const uint8_t *)(const void *)&vm->heap[o.v + 2u];
  default:
    return NULL;
  }
}

static an_status extract_option_ids (const an_vm *vm, an_obj obj,
                                     uint32_t n_outputs,
                                     uint32_t ids[AN_MODEL_MAX_OPTS],
                                     uint32_t *out_n)
{
  uint32_t n = 0u;

  if (obj.t == AN_T_VECTOR)
  {
    uint32_t i;
    uint32_t len = obj.x;
    if (len == 0u || len > AN_MODEL_MAX_OPTS)
      return AN_E_RANGE;
    for (i = 0u; i < len; i++)
    {
      an_obj el = an_heap_get (vm, obj.v, 2u * i);
      int32_t iv;
      if (el.t != AN_T_INT)
        return AN_E_TYPE;
      iv = an_int_val (el);
      if (iv < 0 || (uint32_t)iv >= n_outputs)
        return AN_E_RANGE;
      ids[i] = (uint32_t)iv;
    }
    *out_n = len;
    return AN_OK;
  }

  if (obj.t == AN_T_PAIR)
  {
    an_obj cur = obj;
    while (cur.t == AN_T_PAIR)
    {
      an_obj el;
      int32_t iv;
      if (n >= AN_MODEL_MAX_OPTS)
        return AN_E_RANGE;
      el = an_car (vm, cur);
      if (el.t != AN_T_INT)
        return AN_E_TYPE;
      iv = an_int_val (el);
      if (iv < 0 || (uint32_t)iv >= n_outputs)
        return AN_E_RANGE;
      ids[n++] = (uint32_t)iv;
      cur = an_cdr (vm, cur);
    }
    if (cur.t != AN_T_NULL || n == 0u)
      return AN_E_TYPE;
    *out_n = n;
    return AN_OK;
  }

  return AN_E_TYPE;
}

an_status an_model_choose_raw (const an_model_info *mi,
                               const uint8_t *ctx_bytes, uint32_t ctx_len,
                               const uint32_t *option_ids, uint32_t n_opts,
                               uint8_t *arena, uint32_t arena_bytes,
                               uint32_t *out_choice, int32_t *out_scores)
{
  sbl_tensor ctx;
  sbl_options opts;
  sbl_arena sarena;
  sbl_result res;
  int32_t local_scores[AN_MODEL_MAX_OPTS];
  uint32_t i;
  int rc;

  if (mi == NULL || mi->model == NULL || arena == NULL
      || arena_bytes < mi->scratch_bytes)
    return AN_E_UNSUPPORTED;
  if (ctx_bytes == NULL)
    return AN_E_TYPE;
  if (ctx_len != mi->input_bytes)
    return AN_E_RANGE;
  if (n_opts == 0u || n_opts > AN_MODEL_MAX_OPTS)
    return AN_E_RANGE;

  ctx.dtype = mi->input_dtype;
  ctx.rank = mi->input_rank;
  for (i = 0u; i < 4u; i++)
    ctx.shape[i] = mi->input_shape[i];
  ctx.data = ctx_bytes;

  opts.n_options = n_opts;
  opts.option_ids = option_ids;
  opts.option_inputs = NULL;

  sarena.base = arena;
  sarena.size = arena_bytes;

  an_memset (&res, 0, sizeof (res));
  res.scores = out_scores ? out_scores : local_scores;

  rc = sbl_choose ((const sbl_model *)mi->model, &ctx, &opts, sarena, &res);
  if (rc != SBL_OK)
    return map_sbl_err (rc);

  if (out_choice != NULL)
    *out_choice = res.choice;
  return AN_OK;
}

static an_status run_choose (an_vm *vm, an_obj ctx_obj,
                             const uint32_t *option_ids, uint32_t n_opts,
                             an_obj *out)
{
  const an_model_info *mi = vm->model;
  const uint8_t *ctx_bytes;
  uint32_t ctx_len = 0u;
  uint32_t choice = 0u;
  an_status st;

  if (mi == NULL || mi->model == NULL || vm->tensor_arena == NULL
      || vm->tensor_arena_bytes < mi->scratch_bytes)
    return AN_E_UNSUPPORTED;

  ctx_bytes = bv_ptr (vm, ctx_obj, &ctx_len);
  if (ctx_bytes == NULL)
    return AN_E_TYPE;
  if (ctx_len != mi->input_bytes)
    return AN_E_RANGE;
  if (n_opts == 0u || n_opts > AN_MODEL_MAX_OPTS)
    return AN_E_RANGE;

  st = an_charge (vm, 100u);
  if (st != AN_OK)
    return st;

  st = an_model_choose_raw (mi, ctx_bytes, ctx_len, option_ids, n_opts,
                            vm->tensor_arena, vm->tensor_arena_bytes, &choice,
                            NULL);
  if (st != AN_OK)
    return st;

  *out = an_int ((int32_t)choice);
  return AN_OK;
}

bool an_model_implemented (uint16_t pn)
{
  return pn >= H_MODEL_LOADED && pn <= H_MODEL_CHOOSE_IDS;
}

an_status an_model_call (an_vm *vm, uint16_t pn, const an_obj *args,
                         an_obj *out)
{
  an_status st;

  switch (pn)
  {
  case H_MODEL_LOADED:
    st = an_charge (vm, 1u);
    if (st != AN_OK)
      return st;
    *out = an_bool (vm->model != NULL && vm->model->model != NULL);
    return AN_OK;

  case H_MODEL_COST:
  {
    uint64_t cost;
    st = an_charge (vm, 1u);
    if (st != AN_OK)
      return st;
    if (vm->model == NULL || vm->model->model == NULL)
    {
      *out = an_int (0);
      return AN_OK;
    }
    cost = vm->model->cost;
    if (cost > MODEL_INT32_MAX)
      cost = MODEL_INT32_MAX;
    *out = an_int ((int32_t)cost);
    return AN_OK;
  }

  case H_MODEL_HASH:
  {
    uint32_t i;
    st = an_charge (vm, 4u);
    if (st != AN_OK)
      return st;
    if (vm->model == NULL || vm->model->model == NULL)
    {
      *out = an_bool (false);
      return AN_OK;
    }
    st = an_new_bytes (vm, AN_T_MBV, AN_MODEL_HASH_BYTES, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < AN_MODEL_HASH_BYTES; i++)
      an_heap_set_byte (vm, out->v, i, vm->model->pkg_hash[i]);
    return AN_OK;
  }

  case H_MODEL_CHOOSE:
    if (vm->model == NULL || vm->model->model == NULL)
      return AN_E_UNSUPPORTED;
    return run_choose (vm, args[0], NULL, vm->model->n_outputs, out);

  case H_MODEL_CHOOSE_IDS:
  {
    uint32_t ids[AN_MODEL_MAX_OPTS];
    uint32_t n_opts = 0u;
    if (vm->model == NULL || vm->model->model == NULL)
      return AN_E_UNSUPPORTED;
    st = extract_option_ids (vm, args[1], vm->model->n_outputs, ids, &n_opts);
    if (st != AN_OK)
      return st;
    return run_choose (vm, args[0], ids, n_opts, out);
  }

  default:
    return AN_E_UNSUPPORTED;
  }
}

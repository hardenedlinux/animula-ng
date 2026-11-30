/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Helper functions over sonicboom-lite's online-learning mechanisms
 * (sbl_learn.h), and the learning-state region they live in.
 *
 * Region (vm->learn, vm->learn_bytes; declared by the lef):
 *     +0  u32 used bytes (header included)    +4  u32 magic "LRN1"
 *     +8  objects, each 8-byte aligned:
 *         +0 u32 kind   +4 u32 size (bytes, header included)   +8 data
 * The region holds data only.  The sbl_* structures, which carry
 * pointers, are rebuilt on the C stack for each call and their scalar
 * fields written back, so the region's bytes depend on the sequence of
 * updates alone: the state hash and snapshots are meaningful across
 * loads and machines, and no kernel address reaches an audit record.
 *
 * Data layouts (offsets after the object header):
 *   EWMA  i64 mean_q16, i64 var_q16, u32 shift, u32 n              (24)
 *   CMS   u32 width_log2, u32 depth, u64 total, u32 cnt[depth<<w]
 *   HIST  u32 n_edges, u32 0, u64 total, i32 edges[n], u32 cnt[n+1]
 *   LIN   u32 n, i32 bias, i32 lr_q16, i32 max_step, i32 w_min,
 *         i32 w_max, i32 w[n]
 * Integers are stored in host byte order; animula-ng targets are
 * little-endian (checked below).
 *
 * Scheme sees only opaque handles: t = AN_T_HANDLE, f = kind,
 * v = object offset.  Every use re-validates the handle against the
 * region.
 */
#include "an_internal.h"
#include "prim_table.h"
#include "sbl_learn.h"

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "learning-state region layout assumes a little-endian target"
#endif

#define LR_HDR 8u
#define LR_MAGIC 0x314E524Cu /* "LRN1" */
#define OBJ_HDR 8u

enum
{
  LK_EWMA = 1,
  LK_CMS = 2,
  LK_HIST = 3,
  LK_LIN = 4
};

#define H_EWMA_MAKE 128u
#define H_EWMA_UPDATE 129u
#define H_EWMA_ZSCORE 130u
#define H_EWMA_MEAN 131u
#define H_CMS_MAKE 132u
#define H_CMS_ADD 133u
#define H_CMS_QUERY 134u
#define H_CMS_FREQ 135u
#define H_CMS_DECAY 136u
#define H_HIST_MAKE 137u
#define H_HIST_ADD 138u
#define H_HIST_QUANTILE 139u
#define H_HIST_DECAY 140u
#define H_LIN_MAKE 141u
#define H_LIN_SCORE 142u
#define H_LIN_UPDATE 143u
#define H_STATE_HASH 144u
#define H_SNAPSHOT 145u
#define H_RESTORE 146u
#define H_REF_HASH 147u

#define MAX_KEY_BYTES 256u

/* ---------------------------------------------------------------- */
/* Region access (memcpy only: no alignment or aliasing assumptions)  */
/* ---------------------------------------------------------------- */

static uint32_t rd32 (const an_vm *vm, uint32_t off)
{
  uint32_t v = 0;
  if (off <= vm->learn_bytes && vm->learn_bytes - off >= 4u)
    an_memcpy (&v, &vm->learn[off], 4);
  return v;
}

static void wr32 (an_vm *vm, uint32_t off, uint32_t v)
{
  if (off <= vm->learn_bytes && vm->learn_bytes - off >= 4u)
    an_memcpy (&vm->learn[off], &v, 4);
}

static uint64_t rd64 (const an_vm *vm, uint32_t off)
{
  uint64_t v = 0;
  if (off <= vm->learn_bytes && vm->learn_bytes - off >= 8u)
    an_memcpy (&v, &vm->learn[off], 8);
  return v;
}

static void wr64 (an_vm *vm, uint32_t off, uint64_t v)
{
  if (off <= vm->learn_bytes && vm->learn_bytes - off >= 8u)
    an_memcpy (&vm->learn[off], &v, 8);
}

an_status an_learn_init (an_vm *vm)
{
  uint32_t n = vm->prog->learn_bytes;
  vm->learn = NULL;
  vm->learn_ref = NULL;
  vm->learn_bytes = 0;
  vm->learn_open = false;
  if (n == 0u)
    return AN_OK;
  n = (n + 7u) & ~7u;
  if (n < LR_HDR || n > AN_MAX_LEARN)
    return AN_E_NOMEM;
  vm->learn = (uint8_t *)os_malloc (n);
  vm->learn_ref = (uint8_t *)os_malloc (n);
  if (vm->learn == NULL || vm->learn_ref == NULL)
  {
    an_learn_fini (vm);
    return AN_E_NOMEM;
  }
  an_memset (vm->learn, 0, n);
  an_memset (vm->learn_ref, 0, n);
  vm->learn_bytes = n;
  wr32 (vm, 0, LR_HDR);
  wr32 (vm, 4, LR_MAGIC);
  an_memcpy (vm->learn_ref, vm->learn, n);
  return AN_OK;
}

void an_learn_fini (an_vm *vm)
{
  if (vm->learn)
    os_free (vm->learn);
  if (vm->learn_ref)
    os_free (vm->learn_ref);
  vm->learn = NULL;
  vm->learn_ref = NULL;
  vm->learn_bytes = 0;
}

/* Bump-allocate an object of `data' bytes; returns its offset or 0. */
static an_status obj_alloc (an_vm *vm, uint32_t kind, uint64_t data,
                            uint32_t *off)
{
  uint64_t size = ((uint64_t)OBJ_HDR + data + 7u) & ~(uint64_t)7u;
  uint32_t used;
  if (!vm->learn_open)
    return AN_E_UNSUPPORTED; /* load phase only */
  if (vm->learn == NULL)
    return AN_E_RANGE; /* no region declared */
  used = rd32 (vm, 0);
  if (used < LR_HDR || used > vm->learn_bytes
      || size > (uint64_t)(vm->learn_bytes - used))
    return AN_E_HEAP;
  *off = used;
  wr32 (vm, used, kind);
  wr32 (vm, used + 4u, (uint32_t)size);
  wr32 (vm, 0, used + (uint32_t)size);
  return AN_OK;
}

/* Validate a handle: returns the object's data offset. */
static an_status obj_get (const an_vm *vm, an_obj h, uint32_t kind,
                          uint32_t *data, uint32_t *size)
{
  uint32_t used, off = h.v, sz;
  if (h.t != AN_T_HANDLE || h.f != kind || vm->learn == NULL)
    return AN_E_TYPE;
  used = rd32 (vm, 0);
  if (used > vm->learn_bytes || off < LR_HDR || off > used
      || used - off < OBJ_HDR || (off & 7u) != 0u)
    return AN_E_RANGE;
  sz = rd32 (vm, off + 4u);
  if (rd32 (vm, off) != kind || sz < OBJ_HDR || sz > used - off)
    return AN_E_RANGE;
  *data = off + OBJ_HDR;
  *size = sz - OBJ_HDR;
  return AN_OK;
}

static an_obj mk_handle (uint32_t kind, uint32_t off)
{
  an_obj o = an_mk (AN_T_HANDLE, 0, off);
  o.f = (uint8_t)kind;
  return o;
}

static int32_t sat32 (int64_t x)
{
  if (x > INT32_MAX)
    return INT32_MAX;
  if (x < INT32_MIN)
    return INT32_MIN;
  return (int32_t)x;
}

static bool int_in (an_obj o, int64_t lo, int64_t hi, int32_t *out)
{
  if (o.t != AN_T_INT || an_int_val (o) < lo || an_int_val (o) > hi)
    return false;
  *out = an_int_val (o);
  return true;
}

/* ---------------------------------------------------------------- */
/* Keys and byte views                                                */
/* ---------------------------------------------------------------- */

/* Contiguous bytes of a string / symbol / keyword / bytevector. */
static const uint8_t *seq_ptr (const an_vm *vm, an_obj o, uint32_t *len)
{
  *len = an_seq_len (vm, o);
  switch (o.t)
  {
  case AN_T_STRING:
  case AN_T_SYMBOL:
  case AN_T_KEYWORD:
  case AN_T_BV:
    if (o.v > vm->prog->body_len || vm->prog->body_len - o.v < *len)
      return NULL;
    return &vm->prog->body[o.v];
  case AN_T_MSTRING:
  case AN_T_MBV:
    /* heap bytes are packed little-endian from word 1 */
    if (an_heap_size (vm, o.v) < 1u + (*len + 3u) / 4u)
      return NULL;
    return (const uint8_t *)(const void *)&vm->heap[o.v + 2u];
  default:
    return NULL;
  }
}

/* 64-bit sketch key: ints map directly; byte sequences through BLAKE2s. */
static an_status key_of (an_vm *vm, an_obj k, uint64_t *key)
{
  uint32_t len;
  const uint8_t *p;
  uint8_t h[32];
  an_status st;
  if (k.t == AN_T_INT)
  {
    *key = (uint64_t)k.v;
    return AN_OK;
  }
  p = seq_ptr (vm, k, &len);
  if (p == NULL)
    return AN_E_TYPE;
  if (len > MAX_KEY_BYTES)
    return AN_E_RANGE;
  st = an_charge (vm, len);
  if (st != AN_OK)
    return st;
  if (sbl_state_hash (h, p, len) != 0)
    return AN_E_INTERNAL;
  an_memcpy (key, h, 8);
  return AN_OK;
}

/* ---------------------------------------------------------------- */
/* Rebuilding sbl structures on the stack                             */
/* ---------------------------------------------------------------- */

static an_status cms_view (an_vm *vm, an_obj h, sbl_cms *c, uint32_t *data)
{
  uint32_t size, w, d;
  uint64_t words;
  an_status st = obj_get (vm, h, LK_CMS, data, &size);
  if (st != AN_OK)
    return st;
  w = rd32 (vm, *data);
  d = rd32 (vm, *data + 4u);
  if (w < 1u || w > 24u || d < 1u || d > 4u)
    return AN_E_RANGE;
  words = (uint64_t)d << w;
  if (size < 16u || (uint64_t)(size - 16u) < words * 4u)
    return AN_E_RANGE;
  c->cnt = (uint32_t *)(void *)&vm->learn[*data + 16u];
  c->width_log2 = w;
  c->depth = d;
  c->total = rd64 (vm, *data + 8u);
  return AN_OK;
}

static an_status hist_view (an_vm *vm, an_obj h, sbl_hist *s, uint32_t *data)
{
  uint32_t size, n;
  an_status st = obj_get (vm, h, LK_HIST, data, &size);
  if (st != AN_OK)
    return st;
  n = rd32 (vm, *data);
  if (n < 1u || n > 4096u
      || (uint64_t)size < 16u + 4u * (uint64_t)n + 4u * ((uint64_t)n + 1u))
    return AN_E_RANGE;
  s->edges = (const int32_t *)(const void *)&vm->learn[*data + 16u];
  s->cnt = (uint32_t *)(void *)&vm->learn[*data + 16u + 4u * n];
  s->n_edges = n;
  s->total = rd64 (vm, *data + 8u);
  return AN_OK;
}

static an_status lin_view (an_vm *vm, an_obj h, sbl_lin *l, uint32_t *data)
{
  uint32_t size, n;
  an_status st = obj_get (vm, h, LK_LIN, data, &size);
  if (st != AN_OK)
    return st;
  n = rd32 (vm, *data);
  if (n < 1u || n > 65536u || (uint64_t)size < 24u + 4u * (uint64_t)n)
    return AN_E_RANGE;
  l->n = n;
  l->bias = (int32_t)rd32 (vm, *data + 4u);
  l->lr_q16 = (int32_t)rd32 (vm, *data + 8u);
  l->max_step = (int32_t)rd32 (vm, *data + 12u);
  l->w_min = (int32_t)rd32 (vm, *data + 16u);
  l->w_max = (int32_t)rd32 (vm, *data + 20u);
  l->w = (int32_t *)(void *)&vm->learn[*data + 24u];
  return AN_OK;
}

static an_status i8_vector (const an_vm *vm, an_obj x, uint32_t n,
                            const int8_t **p)
{
  uint32_t len;
  const uint8_t *b;
  if (x.t != AN_T_BV && x.t != AN_T_MBV)
    return AN_E_TYPE;
  b = seq_ptr (vm, x, &len);
  if (b == NULL)
    return AN_E_TYPE;
  if (len != n)
    return AN_E_RANGE;
  *p = (const int8_t *)(const void *)b;
  return AN_OK;
}

static uint32_t region_cost (const an_vm *vm)
{
  return vm->learn_bytes / 64u + 1u;
}

static an_status hash_bytes (an_vm *vm, const uint8_t *p, an_obj *out)
{
  uint8_t h[32];
  uint32_t i;
  an_status st = an_charge (vm, region_cost (vm));
  if (st != AN_OK)
    return st;
  if (sbl_state_hash (h, p, p == NULL ? 0u : vm->learn_bytes) != 0)
    return AN_E_INTERNAL;
  st = an_new_bytes (vm, AN_T_MBV, 32, out);
  if (st != AN_OK)
    return st;
  /*@ loop variant 32 - i; */
  for (i = 0; i < 32u; i++)
    an_heap_set_byte (vm, out->v, i, h[i]);
  return AN_OK;
}

/* ---------------------------------------------------------------- */
/* Dispatch                                                           */
/* ---------------------------------------------------------------- */

bool an_helper_implemented (uint16_t pn)
{
  return pn >= H_EWMA_MAKE && pn <= H_REF_HASH;
}

an_status an_helper_call (an_vm *vm, uint16_t pn, const an_obj *args,
                          an_obj *out)
{
  an_obj a = args[0], b = args[1], c = args[2];
  uint32_t data = 0, size = 0, off = 0;
  an_status st = AN_OK;
  int32_t i1 = 0, i2 = 0;

  *out = an_unspec ();
  switch (pn)
  {
  case H_EWMA_MAKE:
  {
    sbl_ewma e;
    if (!int_in (a, 1, 16, &i1))
      return AN_E_RANGE;
    st = obj_alloc (vm, LK_EWMA, 24, &off);
    if (st != AN_OK)
      return st;
    if (sbl_ewma_init (&e, (uint32_t)i1) != 0)
      return AN_E_RANGE;
    an_memcpy (&vm->learn[off + OBJ_HDR], &e, 24);
    *out = mk_handle (LK_EWMA, off);
    return AN_OK;
  }
  case H_EWMA_UPDATE:
  case H_EWMA_ZSCORE:
  case H_EWMA_MEAN:
  {
    sbl_ewma e;
    st = obj_get (vm, a, LK_EWMA, &data, &size);
    if (st != AN_OK)
      return st;
    if (size < 24u)
      return AN_E_RANGE;
    an_memcpy (&e, &vm->learn[data], 24);
    if (e.shift < 1u || e.shift > 16u)
      return AN_E_RANGE;
    if (pn == H_EWMA_MEAN)
    {
      /* floor(mean_q16 / 2^16) without shifting a negative value */
      int64_t m = e.mean_q16;
      int64_t q = m / 65536;
      if (m % 65536 != 0 && m < 0)
        q--;
      *out = an_int (sat32 (q));
      return AN_OK;
    }
    if (b.t != AN_T_INT)
      return AN_E_TYPE;
    if (pn == H_EWMA_ZSCORE)
    {
      *out = an_int (sbl_ewma_zscore_q8 (&e, an_int_val (b)));
      return AN_OK;
    }
    sbl_ewma_update (&e, an_int_val (b));
    an_memcpy (&vm->learn[data], &e, 24);
    return AN_OK;
  }

  case H_CMS_MAKE:
  {
    sbl_cms cm;
    uint64_t words;
    if (!int_in (a, 1, 24, &i1) || !int_in (b, 1, 4, &i2))
      return AN_E_RANGE;
    words = (uint64_t)i2 << i1;
    if (words > (uint64_t)AN_MAX_LEARN)
      return AN_E_HEAP;
    st = an_charge (vm, (uint32_t)words);
    if (st == AN_OK)
      st = obj_alloc (vm, LK_CMS, 16u + 4u * words, &off);
    if (st != AN_OK)
      return st;
    if (sbl_cms_init (&cm, (uint32_t *)(void *)&vm->learn[off + OBJ_HDR + 16u],
                      (size_t)words, (uint32_t)i1, (uint32_t)i2)
        != 0)
      return AN_E_RANGE;
    wr32 (vm, off + OBJ_HDR, (uint32_t)i1);
    wr32 (vm, off + OBJ_HDR + 4u, (uint32_t)i2);
    wr64 (vm, off + OBJ_HDR + 8u, cm.total);
    *out = mk_handle (LK_CMS, off);
    return AN_OK;
  }
  case H_CMS_ADD:
  case H_CMS_QUERY:
  case H_CMS_FREQ:
  {
    sbl_cms cm;
    uint64_t key;
    st = cms_view (vm, a, &cm, &data);
    if (st == AN_OK)
      st = an_charge (vm, cm.depth);
    if (st == AN_OK)
      st = key_of (vm, b, &key);
    if (st != AN_OK)
      return st;
    if (pn == H_CMS_ADD)
    {
      if (!int_in (c, 0, INT32_MAX, &i1))
        return AN_E_RANGE;
      sbl_cms_add (&cm, key, (uint32_t)i1);
      wr64 (vm, data + 8u, cm.total);
      return AN_OK;
    }
    if (pn == H_CMS_QUERY)
      *out = an_int (sat32 ((int64_t)sbl_cms_query (&cm, key)));
    else
      *out = an_int (sat32 ((int64_t)sbl_cms_freq_q16 (&cm, key)));
    return AN_OK;
  }
  case H_CMS_DECAY:
  {
    sbl_cms cm;
    st = cms_view (vm, a, &cm, &data);
    if (st == AN_OK)
      st = an_charge (vm, cm.depth << cm.width_log2);
    if (st != AN_OK)
      return st;
    sbl_cms_decay (&cm);
    wr64 (vm, data + 8u, cm.total);
    return AN_OK;
  }

  case H_HIST_MAKE:
  {
    sbl_hist hs;
    uint32_t n = 0, i;
    an_obj l = a;
    /*@ loop variant 4097 - n; */
    while (l.t == AN_T_PAIR && n <= 4096u)
    {
      if (an_car (vm, l).t != AN_T_INT)
        return AN_E_TYPE;
      n++;
      l = an_cdr (vm, l);
    }
    if (l.t != AN_T_NULL || n < 1u || n > 4096u)
      return AN_E_RANGE;
    st = an_charge (vm, n);
    if (st == AN_OK)
      st = obj_alloc (vm, LK_HIST,
                      16u + 4u * (uint64_t)n + 4u * ((uint64_t)n + 1u), &off);
    if (st != AN_OK)
      return st;
    data = off + OBJ_HDR;
    l = a;
    /*@ loop variant n - i; */
    for (i = 0; i < n; i++)
    {
      wr32 (vm, data + 16u + 4u * i, an_car (vm, l).v);
      l = an_cdr (vm, l);
    }
    if (sbl_hist_init (&hs,
                       (const int32_t *)(const void *)&vm->learn[data + 16u], n,
                       (uint32_t *)(void *)&vm->learn[data + 16u + 4u * n])
        != 0)
      return AN_E_RANGE; /* edges not strictly ascending */
    wr32 (vm, data, n);
    wr64 (vm, data + 8u, hs.total);
    *out = mk_handle (LK_HIST, off);
    return AN_OK;
  }
  case H_HIST_ADD:
  case H_HIST_QUANTILE:
  case H_HIST_DECAY:
  {
    sbl_hist hs;
    st = hist_view (vm, a, &hs, &data);
    if (st != AN_OK)
      return st;
    if (pn == H_HIST_ADD)
    {
      if (b.t != AN_T_INT)
        return AN_E_TYPE;
      st = an_charge (vm, 13); /* log2(4096) + 1 */
      if (st != AN_OK)
        return st;
      sbl_hist_add (&hs, an_int_val (b));
      wr64 (vm, data + 8u, hs.total);
      return AN_OK;
    }
    st = an_charge (vm, hs.n_edges + 1u);
    if (st != AN_OK)
      return st;
    if (pn == H_HIST_QUANTILE)
    {
      if (!int_in (b, 0, 65536, &i1))
        return AN_E_RANGE;
      *out = an_int ((int32_t)sbl_hist_quantile (&hs, (uint32_t)i1));
      return AN_OK;
    }
    sbl_hist_decay (&hs);
    wr64 (vm, data + 8u, hs.total);
    return AN_OK;
  }

  case H_LIN_MAKE:
  {
    sbl_lin ln;
    int32_t lr, step, wmin, wmax;
    if (!int_in (a, 1, 65536, &i1) || !int_in (b, 0, INT32_MAX, &lr)
        || !int_in (c, 0, INT32_MAX, &step)
        || !int_in (args[3], INT32_MIN, INT32_MAX, &wmin)
        || !int_in (args[4], INT32_MIN, INT32_MAX, &wmax))
      return AN_E_RANGE;
    st = an_charge (vm, (uint32_t)i1);
    if (st == AN_OK)
      st = obj_alloc (vm, LK_LIN, 24u + 4u * (uint64_t)i1, &off);
    if (st != AN_OK)
      return st;
    data = off + OBJ_HDR;
    if (sbl_lin_init (&ln, (int32_t *)(void *)&vm->learn[data + 24u],
                      (uint32_t)i1, lr, step, wmin, wmax)
        != 0)
      return AN_E_RANGE;
    wr32 (vm, data, (uint32_t)i1);
    wr32 (vm, data + 4u, (uint32_t)ln.bias);
    wr32 (vm, data + 8u, (uint32_t)lr);
    wr32 (vm, data + 12u, (uint32_t)step);
    wr32 (vm, data + 16u, (uint32_t)wmin);
    wr32 (vm, data + 20u, (uint32_t)wmax);
    *out = mk_handle (LK_LIN, off);
    return AN_OK;
  }
  case H_LIN_SCORE:
  case H_LIN_UPDATE:
  {
    sbl_lin ln;
    const int8_t *x;
    st = lin_view (vm, a, &ln, &data);
    if (st == AN_OK)
      st = i8_vector (vm, b, ln.n, &x);
    if (st == AN_OK)
      st = an_charge (vm, ln.n);
    if (st != AN_OK)
      return st;
    if (pn == H_LIN_SCORE)
    {
      *out = an_int (sat32 (sbl_lin_score (&ln, x)));
      return AN_OK;
    }
    if (c.t != AN_T_INT)
      return AN_E_TYPE;
    sbl_lin_update (&ln, x, an_int_val (c));
    wr32 (vm, data + 4u, (uint32_t)ln.bias);
    return AN_OK;
  }

  case H_STATE_HASH:
    return hash_bytes (vm, vm->learn, out);
  case H_REF_HASH:
    return hash_bytes (vm, vm->learn_ref, out);
  case H_SNAPSHOT:
  case H_RESTORE:
    st = an_charge (vm, region_cost (vm));
    if (st != AN_OK)
      return st;
    if (vm->learn != NULL)
    {
      if (pn == H_SNAPSHOT)
        an_memcpy (vm->learn_ref, vm->learn, vm->learn_bytes);
      else
        an_memcpy (vm->learn, vm->learn_ref, vm->learn_bytes);
    }
    return AN_OK;
  default:
    return AN_E_UNSUPPORTED;
  }
}

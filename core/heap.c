/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * GC heap: one fixed arena obtained at load time, precise non-moving
 * mark-sweep.
 *
 * Layout: an array of 32-bit words.  Word 0 is unused so that reference 0
 * means "no object".  A block is a header word followed by `size' payload
 * words:
 *     header = size (bits 0..23) | kind (bits 24..27) | mark (bit 30)
 * Free blocks have kind AN_HK_FREE and keep the next free block in payload
 * word 0.  Objects inside the heap are stored as two words:
 *     w0 = t | f << 8 | x << 16,  w1 = v
 *
 * Marking uses a fixed mark stack; on overflow the heap is rescanned until
 * no marked block has an unmarked child.  No recursion anywhere.
 */
#include "an_internal.h"

#define HDR_SIZE(h) ((h) & 0x00FFFFFFu)
#define HDR_KIND(h) (((h) >> 24) & 0xFu)
#define HDR_MARK 0x40000000u
#define MK_HDR(kind, size) (((uint32_t)(kind) << 24) | ((size) & 0x00FFFFFFu))
#define MAX_PAYLOAD 0x00FFFFFFu

void an_memcpy (void *dst, const void *src, size_t n)
{
#if defined(__CPROVER__)
  /* CBMC models the builtin directly; the byte loop would need an unwind
   * bound as large as the biggest struct and hide everything behind it. */
  __builtin_memcpy (dst, src, n);
#else
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  /*@ loop assigns i, d[0 .. n-1];
      loop variant n - i; */
  for (i = 0; i < n; i++)
    d[i] = s[i];
#endif
}

void an_memset (void *dst, uint8_t c, size_t n)
{
#if defined(__CPROVER__)
  __builtin_memset (dst, c, n);
#else
  uint8_t *d = (uint8_t *)dst;
  size_t i;
  /*@ loop assigns i, d[0 .. n-1];
      loop variant n - i; */
  for (i = 0; i < n; i++)
    d[i] = c;
#endif
}

void an_strlcpy (char *dst, const char *src, uint32_t cap)
{
  uint32_t i = 0;
  if (cap == 0u)
    return;
  /*@ loop variant cap - i; */
  while (i + 1u < cap && src[i] != '\0')
  {
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
}

/* "msg: num" into err, no libc. */
void an_set_err (char *err, uint32_t errlen, const char *msg, uint32_t num)
{
  char digits[11];
  uint32_t n = 0, i = 0, len;
  if (err == NULL || errlen == 0u)
    return;
  an_memset (digits, 0, sizeof (digits));
  an_strlcpy (err, msg, errlen);
  len = 0;
  /*@ loop variant errlen - len; */
  while (len < errlen && err[len] != '\0')
    len++;
  if (len + 3u >= errlen)
    return;
  err[len++] = ':';
  err[len++] = ' ';
  /*@ loop variant 10 - n; */
  do
  {
    digits[n++] = (char)('0' + (char)(num % 10u));
    num /= 10u;
  } while (num != 0u && n < 10u);
  /*@ loop variant n - i; */
  for (i = 0; i < n && len + 1u < errlen; i++)
    err[len++] = digits[n - 1u - i];
  err[len] = '\0';
}

bool an_is_heap_type (uint8_t t)
{
  return t == AN_T_PAIR || t == AN_T_VECTOR || t == AN_T_CLOSURE
         || t == AN_T_ERROR || t == AN_T_VALUES || t == AN_T_MSTRING
         || t == AN_T_MBV || t == AN_T_CPX_INEXACT;
}

static an_obj load_obj (const uint32_t *w)
{
  an_obj o;
  o.t = (uint8_t)(w[0] & 0xFFu);
  o.f = (uint8_t)((w[0] >> 8) & 0xFFu);
  o.x = (uint16_t)((w[0] >> 16) & 0xFFFFu);
  o.v = w[1];
  return o;
}

static void store_obj (uint32_t *w, an_obj o)
{
  w[0] = (uint32_t)o.t | ((uint32_t)o.f << 8) | ((uint32_t)o.x << 16);
  w[1] = o.v;
}

an_status an_heap_init (an_vm *vm, uint32_t bytes)
{
  uint32_t words = bytes / 4u;
  if (words < 16u)
    return AN_E_NOMEM;
  if (words - 2u > MAX_PAYLOAD)
    words = MAX_PAYLOAD + 2u;
  vm->heap = (uint32_t *)os_malloc ((size_t)words * 4u);
  if (vm->heap == NULL)
    return AN_E_NOMEM;
  an_memset (vm->heap, 0, (size_t)words * 4u);
  vm->heap_words = words;
  vm->heap[1] = MK_HDR (AN_HK_FREE, words - 2u);
  vm->heap[2] = 0;
  vm->free_head = 1;
  vm->mark_sp = 0;
  vm->mark_overflow = false;
  vm->nroots = 0;
  vm->gc_count = 0;
  return AN_OK;
}

static bool valid_ref (const an_vm *vm, uint32_t ref)
{
  uint32_t h;
  if (ref == 0u || ref >= vm->heap_words)
    return false;
  h = vm->heap[ref];
  return HDR_SIZE (h) < vm->heap_words - ref;
}

uint32_t an_heap_size (const an_vm *vm, uint32_t ref)
{
  if (!valid_ref (vm, ref))
    return 0;
  return HDR_SIZE (vm->heap[ref]);
}

an_obj an_heap_get (const an_vm *vm, uint32_t ref, uint32_t w)
{
  uint32_t sz, idx;
  if (!valid_ref (vm, ref))
    return an_unspec ();
  sz = HDR_SIZE (vm->heap[ref]);
  if (w > sz || sz - w < 2u || ref >= vm->heap_words - 1u)
    return an_unspec ();
  idx = ref + 1u + w;
  if (idx >= vm->heap_words || vm->heap_words - idx < 2u)
    return an_unspec ();
  return load_obj (&vm->heap[idx]);
}

void an_heap_set (an_vm *vm, uint32_t ref, uint32_t w, an_obj o)
{
  uint32_t sz, idx;
  if (!valid_ref (vm, ref))
    return;
  sz = HDR_SIZE (vm->heap[ref]);
  if (w > sz || sz - w < 2u || ref >= vm->heap_words - 1u)
    return;
  idx = ref + 1u + w;
  if (idx >= vm->heap_words || vm->heap_words - idx < 2u)
    return;
  store_obj (&vm->heap[idx], o);
}

uint32_t an_heap_word (const an_vm *vm, uint32_t ref, uint32_t w)
{
  uint32_t sz, idx;
  if (!valid_ref (vm, ref))
    return 0;
  sz = HDR_SIZE (vm->heap[ref]);
  if (w >= sz || ref >= vm->heap_words - 1u)
    return 0;
  idx = ref + 1u + w;
  if (idx >= vm->heap_words)
    return 0;
  return vm->heap[idx];
}

void an_heap_set_word (an_vm *vm, uint32_t ref, uint32_t w, uint32_t val)
{
  uint32_t sz, idx;
  if (!valid_ref (vm, ref))
    return;
  sz = HDR_SIZE (vm->heap[ref]);
  if (w >= sz || ref >= vm->heap_words - 1u)
    return;
  idx = ref + 1u + w;
  if (idx >= vm->heap_words)
    return;
  vm->heap[idx] = val;
}

/* Bytes objects: word 0 is the length, bytes start at word 1, packed
 * little-endian within each word. */
uint8_t an_heap_byte (const an_vm *vm, uint32_t ref, uint32_t i)
{
  uint32_t w = 1u + i / 4u;
  uint32_t word = an_heap_word (vm, ref, w);
  return (uint8_t)((word >> ((i % 4u) * 8u)) & 0xFFu);
}

void an_heap_set_byte (an_vm *vm, uint32_t ref, uint32_t i, uint8_t b)
{
  uint32_t w = 1u + i / 4u;
  uint32_t shift = (i % 4u) * 8u;
  uint32_t word = an_heap_word (vm, ref, w);
  word = (word & ~(0xFFu << shift)) | ((uint32_t)b << shift);
  an_heap_set_word (vm, ref, w, word);
}

bool an_push_root (an_vm *vm, an_obj o)
{
  if (vm->nroots >= AN_TMP_ROOTS)
    return false;
  vm->roots[vm->nroots++] = o;
  return true;
}

void an_pop_roots (an_vm *vm, uint32_t n)
{
  vm->nroots = (n > vm->nroots) ? 0u : vm->nroots - n;
}

/* ---------------------------------------------------------------- */
/* Allocation                                                         */
/* ---------------------------------------------------------------- */

static uint32_t try_alloc (an_vm *vm, uint32_t kind, uint32_t n)
{
  uint32_t prev = 0, cur = vm->free_head;
  uint32_t guard = vm->heap_words;

  /*@ loop variant guard; */
  while (cur != 0u && guard > 0u)
  {
    uint32_t size, next, avail;
    guard--;
    if (cur >= vm->heap_words)
      return 0; /* corrupt free list: refuse */
    size = HDR_SIZE (vm->heap[cur]);
    avail = vm->heap_words - cur - 1u;
    if (size > avail)
      return 0;
    next = (size > 0u && cur + 1u < vm->heap_words) ? vm->heap[cur + 1u] : 0u;
    if (size >= n)
    {
      uint32_t taken = n;
      uint32_t repl = next;
      if (size >= n + 2u && cur + 1u + n < vm->heap_words - 1u)
      {
        /* split: remainder becomes a free block */
        uint32_t rem = cur + 1u + n;
        vm->heap[rem] = MK_HDR (AN_HK_FREE, size - n - 1u);
        vm->heap[rem + 1u] = next;
        repl = rem;
      }
      else
        taken = size;
      if (prev == 0u)
        vm->free_head = repl;
      else if (prev < vm->heap_words - 1u)
        vm->heap[prev + 1u] = repl;
      vm->heap[cur] = MK_HDR (kind, taken);
      {
        uint32_t zi;
        /*@ loop variant taken - zi; */
        for (zi = 0; zi < taken; zi++)
        {
          uint32_t idx = cur + 1u + zi;
          if (idx >= vm->heap_words)
            break;
          vm->heap[idx] = 0;
        }
      }
      return cur;
    }
    prev = cur;
    cur = next;
  }
  return 0;
}

uint32_t an_alloc (an_vm *vm, uint32_t kind, uint32_t payload_words)
{
  uint32_t r;
  if (payload_words == 0u)
    payload_words = 1u;
  if (payload_words > MAX_PAYLOAD || payload_words >= vm->heap_words)
    return 0;
  r = try_alloc (vm, kind, payload_words);
  if (r != 0u)
    return r;
  an_gc (vm);
  return try_alloc (vm, kind, payload_words);
}

/* ---------------------------------------------------------------- */
/* Mark & sweep                                                       */
/* ---------------------------------------------------------------- */

static void mark_ref (an_vm *vm, uint32_t ref)
{
  if (!valid_ref (vm, ref))
    return;
  if ((vm->heap[ref] & HDR_MARK) != 0u)
    return;
  if (HDR_KIND (vm->heap[ref]) == AN_HK_FREE)
    return;
  vm->heap[ref] |= HDR_MARK;
  if (vm->mark_sp < AN_MARK_STACK)
    vm->mark_stack[vm->mark_sp++] = ref;
  else
    vm->mark_overflow = true;
}

static void mark_obj (an_vm *vm, an_obj o)
{
  if (an_is_heap_type (o.t))
    mark_ref (vm, o.v);
  else if (o.t == AN_T_FRAME2 && o.v != 0u)
    mark_ref (vm, o.v);
}

static void scan_block (an_vm *vm, uint32_t ref)
{
  uint32_t h, size, kind, avail, w;

  if (ref == 0u || ref >= vm->heap_words)
    return;
  h = vm->heap[ref];
  size = HDR_SIZE (h);
  kind = HDR_KIND (h);
  avail = vm->heap_words - ref - 1u;
  if (size > avail)
    size = avail;

  switch (kind)
  {
  case AN_HK_PAIR:
  case AN_HK_VECTOR:
    /*@ loop variant size - w; */
    for (w = 0; w + 2u <= size; w += 2u)
    {
      uint32_t idx = ref + 1u + w;
      if (idx >= vm->heap_words || vm->heap_words - idx < 2u)
        break;
      mark_obj (vm, load_obj (&vm->heap[idx]));
    }
    break;
  case AN_HK_CLOSURE:
  {
    uint32_t info = (size > AN_CLO_W_INFO && ref + 1u < vm->heap_words)
                      ? vm->heap[ref + 1u]
                      : 0u;
    uint32_t env = info & 0xFFu;
    uint32_t i;
    if (size > AN_CLO_W_SCLO && ref + 1u + AN_CLO_W_SCLO < vm->heap_words)
      mark_ref (vm, vm->heap[ref + 1u + AN_CLO_W_SCLO]);
    /*@ loop variant env - i; */
    for (i = 0; i < env; i++)
    {
      uint32_t at = AN_CLO_W_ENV + 2u * i;
      uint32_t idx;
      if (at + 2u > size)
        break;
      idx = ref + 1u + at;
      if (idx >= vm->heap_words || vm->heap_words - idx < 2u)
        break;
      mark_obj (vm, load_obj (&vm->heap[idx]));
    }
    break;
  }
  default:
    break;
  }
}

static void drain (an_vm *vm)
{
  uint32_t guard = vm->heap_words; /* each block is pushed at most once */
  /*@ loop variant guard; */
  while (vm->mark_sp > 0u && guard > 0u)
  {
    uint32_t top = vm->mark_sp - 1u;
    guard--;
    if (top >= AN_MARK_STACK)
    {
      vm->mark_sp = 0;
      break;
    }
    vm->mark_sp = top;
    scan_block (vm, vm->mark_stack[top]);
  }
}

static void rescan (an_vm *vm)
{
  uint32_t r = 1;
  /*@ loop variant vm->heap_words - r; */
  while (r < vm->heap_words)
  {
    uint32_t h = vm->heap[r];
    uint32_t size = HDR_SIZE (h);
    if ((h & HDR_MARK) != 0u)
    {
      scan_block (vm, r);
      drain (vm);
    }
    if (size >= vm->heap_words - r)
      break;
    r += size + 1u;
  }
}

static void sweep (an_vm *vm)
{
  uint32_t r = 1;
  uint32_t run = 0;  /* start of the current free run, 0 = none */
  uint32_t tail = 0; /* last free block linked */

  vm->free_head = 0;
  /*@ loop variant vm->heap_words - r; */
  while (r < vm->heap_words)
  {
    uint32_t h = vm->heap[r];
    uint32_t size = HDR_SIZE (h);
    uint32_t next = r + size + 1u;
    bool live = (h & HDR_MARK) != 0u && HDR_KIND (h) != AN_HK_FREE;

    if (size >= vm->heap_words - r)
      next = vm->heap_words;
    if (live)
    {
      vm->heap[r] = h & ~HDR_MARK;
      run = 0;
    }
    else if (run != 0u)
    {
      /* coalesce into the current run */
      vm->heap[run] = MK_HDR (AN_HK_FREE, next - run - 1u);
    }
    else
    {
      uint32_t fsz = next - r - 1u;
      vm->heap[r] = MK_HDR (AN_HK_FREE, fsz);
      if (fsz > 0u && r + 1u < vm->heap_words)
      {
        run = r;
        vm->heap[r + 1u] = 0;
        if (tail == 0u)
          vm->free_head = r;
        else if (tail + 1u < vm->heap_words)
          vm->heap[tail + 1u] = r;
        tail = r;
      }
    }
    r = next;
  }
}

void an_gc (an_vm *vm)
{
  uint32_t i;
  uint32_t passes = 0;

  vm->gc_count++;
  vm->mark_sp = 0;
  vm->mark_overflow = false;

  /*@ loop variant vm->sp - i; */
  for (i = 0; i < vm->sp && i < vm->stack_cap; i++)
  {
    mark_obj (vm, vm->stack[i]);
    drain (vm);
  }
  if (vm->globals != NULL && vm->prog != NULL)
  {
    /*@ loop variant vm->prog->nglobals - i; */
    for (i = 0; i < vm->prog->nglobals; i++)
    {
      mark_obj (vm, vm->globals[i]);
      drain (vm);
    }
  }
  /*@ loop variant vm->nroots - i; */
  for (i = 0; i < vm->nroots; i++)
  {
    mark_obj (vm, vm->roots[i]);
    drain (vm);
  }
  if (vm->clo != 0u)
  {
    mark_ref (vm, vm->clo);
    drain (vm);
  }
  /*@ loop variant vm->heap_words - passes; */
  while (vm->mark_overflow && passes < vm->heap_words)
  {
    passes++;
    vm->mark_overflow = false;
    rescan (vm);
  }
  sweep (vm);
}

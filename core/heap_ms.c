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
 * Default GC backend: one fixed arena obtained at load time, precise
 * non-moving mark-sweep.  Included by core/heap.c when AN_GC_OBG is unset.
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

#define HDR_SIZE(h) ((h) & 0x00FFFFFFu)
#define HDR_KIND(h) (((h) >> 24) & 0xFu)
#define HDR_MARK 0x40000000u
#define MK_HDR(kind, size) (((uint32_t)(kind) << 24) | ((size) & 0x00FFFFFFu))
#define MAX_PAYLOAD 0x00FFFFFFu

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

an_status an_heap_init_ex (an_vm *vm, uint32_t long_bytes,
                           uint32_t scratch_bytes)
{
  (void)scratch_bytes;
  return an_heap_init (vm, long_bytes);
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
#if AN_FEAT_PORTS
  mark_obj (vm, vm->cur_in);
  mark_obj (vm, vm->cur_out);
  mark_obj (vm, vm->cur_err);
  mark_obj (vm, vm->dyn_syms);
  drain (vm);
#endif
#if !defined(AN_KERNEL)
  if (vm->main_done)
  {
    mark_obj (vm, vm->main_result);
    drain (vm);
  }
  {
    uint32_t a, m;
    for (a = 0u; a < AN_MAX_ACTORS; a++)
    {
      const an_actor *ac = &vm->actors[a];
      if (ac->state == AN_ACTOR_DEAD)
        continue;
      if (a != (uint32_t)vm->cur_actor)
      {
        if (ac->stack != NULL)
        {
          uint32_t lim = (ac->sp < ac->stack_cap) ? ac->sp : ac->stack_cap;
          for (i = 0u; i < lim; i++)
          {
            mark_obj (vm, ac->stack[i]);
            drain (vm);
          }
        }
        if (ac->clo != 0u)
        {
          mark_ref (vm, ac->clo);
          drain (vm);
        }
      }
      for (m = 0u; m < ac->mbox_count && m < AN_MAILBOX_CAP; m++)
      {
        uint32_t idx = ((uint32_t)ac->mbox_head + m) % AN_MAILBOX_CAP;
        mark_obj (vm, ac->mbox[idx]);
        drain (vm);
      }
    }
  }
#endif
  /*@ loop variant vm->heap_words - passes; */
  while (vm->mark_overflow && passes < vm->heap_words)
  {
    passes++;
    vm->mark_overflow = false;
    rescan (vm);
  }
  sweep (vm);
}

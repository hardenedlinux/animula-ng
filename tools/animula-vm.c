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
 * animula-vm: run or verify a lef on a userland VOS (linux or boom-um).
 *
 *   animula-vm [options] [--policy=]file.lef
 *     --tier=full|kernel      verification tier (default: full; boom-um:
 * kernel)
 *     --verify                verify only, do not run
 *     --dump                  print the IR after verification
 *     --budget=N              instruction budget (0 = unlimited, default)
 *     --heap=BYTES            GC heap size (default 1 MiB)
 *     --stack=SLOTS           VM stack slots (default 8192)
 *     --depth=N               call depth limit (default 1024)
 *     --learn-max=BYTES       max learning-state region bytes (default 16 MiB)
 *     --helpers=LIST          enabled helper categories (learn, model, all,
 * none; default all)
 *     --policy=FILE.lef       policy bytecode file (alternative to positional
 * arg)
 *     --model=FILE.sbm        verified sonicboom-lite model package (read-only)
 *     --model-pubkey=FILE.pub 32-byte public key for --model
 *     --print-result          print the value left by the program (int, bool,
 *                          rational, char, null, unspecified)
 *
 * Exit status: 0 ok, 1 runtime error, 2 rejected or malformed lef,
 * 3 usage / IO error.
 */
#include "../core/an.h"
#include "../core/an_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(AN_VOS_BOOM_UM)
int boom_um_pool_check (void);
size_t boom_um_pool_used (void);
#endif

static void print_result (const an_vm *vm, an_obj o)
{
  switch (o.t)
  {
  case AN_T_INT:
    printf ("%d\n", an_int_val (o));
    break;
  case AN_T_BIGNUM:
#if !defined(AN_KERNEL)
    (void)an_display ((an_vm *)vm, o);
    printf ("\n");
#else
    printf ("<bignum>\n");
#endif
    break;
  case AN_T_BOOL:
    printf ("%s\n", o.v ? "#true" : "#false");
    break;
  case AN_T_RAT_POS:
  case AN_T_RAT_NEG:
    printf ("%s%u/%u\n", o.t == AN_T_RAT_NEG ? "-" : "", o.v >> 16,
            o.v & 0xFFFFu);
    break;
  case AN_T_CHAR:
    printf ("#\\%c\n", (char)o.v);
    break;
  case AN_T_NULL:
    printf ("()\n");
    break;
  case AN_T_NONE:
    printf ("<unspecified>\n");
    break;
  case AN_T_HANDLE:
    printf ("<learn-state %u %u>\n", o.f, o.v);
    break;
  case AN_T_MBV:
  {
    /* hex, so state hashes can be compared in tests */
    uint32_t i, n = an_heap_word (vm, o.v, 0);
    printf ("#x");
    for (i = 0; i < n; i++)
      printf ("%02x", an_heap_byte (vm, o.v, i));
    printf ("\n");
    break;
  }
  default:
    printf ("<object type %u>\n", o.t);
    break;
  }
}

static void print_info_row (const char *k, const char *v)
{
  printf ("| %-23s | %-36s |\n", k, v);
}

static void print_build_info (void)
{
  char buf[64];
  printf (
    "+----------------------------------------------------------------+\n");
  snprintf (buf, sizeof (buf), "animula-ng %s  (%s)", AN_VERSION,
            os_platform ());
  printf ("| %-62s |\n", buf);
  printf (
    "+-------------------------+--------------------------------------+\n");
#if defined(AN_KERNEL)
  print_info_row ("Default tier", "kernel (no-float)");
#elif defined(AN_PROFILE_RT)
  print_info_row ("Default tier", "rt (hard real-time, no bignum)");
#elif defined(AN_PROFILE_MCU)
  print_info_row ("Default tier", "mcu");
#else
  print_info_row ("Default tier", "full");
#endif
  snprintf (buf, sizeof (buf), "bn=%d flt=%d cpx=%d u8=%d prt=%d lm=%d",
            AN_FEAT_BIGNUM, AN_FEAT_FLOAT, AN_FEAT_COMPLEX, AN_FEAT_UTF8,
            AN_FEAT_PORTS, AN_FEAT_LIBM);
  print_info_row ("Features", buf);
#if defined(AN_SIG)
  print_info_row ("Signatures (SPHINCS+)", "enabled (SPHINCS+-BLAKE2s-128s)");
#else
  print_info_row ("Signatures (SPHINCS+)", "disabled (rebuild ENABLE_SIG=1)");
#endif
#if defined(AN_MODEL)
  print_info_row ("Model inference (.sbm)", "enabled (SBLP v2 fixed-point)");
#else
  print_info_row ("Model inference (.sbm)",
                  "disabled (rebuild ENABLE_MODEL=1)");
#endif
#if defined(AN_GC_OBG)
  print_info_row ("GC allocator", "obg-ng (experimental, -DAN_GC_OBG)");
  snprintf (buf, sizeof (buf), "%u words (%u KB, %ub + %ub rsv)",
            AN_MAX_OBJ_WORDS, (AN_MAX_OBJ_BYTES + 1023u) / 1024u,
            AN_HDR_SIZE_BITS, AN_HDR_RSV_BITS);
  print_info_row ("Max single object", buf);
  print_info_row ("OBG cache classes (0-6)",
                  "4, 8, 16, 32, 64, 128, 256w + large");
  snprintf (buf, sizeof (buf), "%u objs/alloc, 1 major / %u minors",
            AN_GC_STEP_WORK, AN_GC_MAJOR_EVERY);
  print_info_row ("GC step / Major cadence", buf);
#else
  print_info_row ("GC allocator", "mark-sweep (default; opt-in GC=obg)");
  snprintf (buf, sizeof (buf), "%u words (%u MiB, 24b size)", AN_MAX_OBJ_WORDS,
            (AN_MAX_OBJ_BYTES + (1u << 20) - 1u) >> 20);
  print_info_row ("Max single object", buf);
#endif
  snprintf (buf, sizeof (buf), "%u slots / %u roots", AN_MAX_STACK,
            AN_TMP_ROOTS);
  print_info_row ("Max stack / tmp roots", buf);
  snprintf (buf, sizeof (buf), "%u B / %u insns", AN_MAX_CODE, AN_MAX_INSNS);
  print_info_row ("Max code / IR insns", buf);
  snprintf (buf, sizeof (buf), "%u B / %u MiB", AN_MAX_STR, AN_MAX_LEARN >> 20);
  print_info_row ("Max string / learn reg", buf);
  snprintf (buf, sizeof (buf), "%u nodes / %u depth", AN_CSEXP_NODES,
            AN_CSEXP_DEPTH);
  print_info_row ("CSExp nodes / depth", buf);
  printf (
    "+-------------------------+--------------------------------------+\n");
}

static unsigned long num_opt (const char *arg, const char *name, int *matched)
{
  size_t n = strlen (name);
  if (strncmp (arg, name, n) == 0 && arg[n] == '=')
  {
    *matched = 1;
    return strtoul (arg + n + 1, NULL, 0);
  }
  return 0;
}

static int read_file_max (const char *path, uint8_t **buf, size_t *len,
                          size_t max_bytes)
{
  FILE *f = fopen (path, "rb");
  long sz;
  if (!f)
    return -1;
  if (fseek (f, 0, SEEK_END) != 0 || (sz = ftell (f)) < 0
      || (size_t)sz > max_bytes || fseek (f, 0, SEEK_SET) != 0)
  {
    fclose (f);
    return -1;
  }
  *buf = malloc ((size_t)sz + 1u);
  if (!*buf || fread (*buf, 1, (size_t)sz, f) != (size_t)sz)
  {
    free (*buf);
    *buf = NULL;
    fclose (f);
    return -1;
  }
  fclose (f);
  *len = (size_t)sz;
  return 0;
}

static int read_file (const char *path, uint8_t **buf, uint32_t *len)
{
  size_t n = 0;
  if (read_file_max (path, buf, &n, 0x1000000u) != 0)
    return -1;
  *len = (uint32_t)n;
  return 0;
}

static void dump (const an_prog *p)
{
  uint32_t i;
  uint16_t k;
  printf ("; %u instructions, %u functions, %u globals, pool %u\n", p->ir_len,
          p->nfns, p->nglobals, p->pool_len);
  if (p->nlearn > 0u)
    printf ("; learn: %u objects, %u bytes\n", p->nlearn, p->learn_bytes);
  for (k = 0; k < p->nfns; k++)
    printf ("; fn %u: entry %u kind %u arity %u opt %u env %u max_stack %u\n",
            k, p->fns[k].entry, p->fns[k].kind, p->fns[k].arity, p->fns[k].opt,
            p->fns[k].env, p->fns[k].max_stack);
  for (i = 0; i < p->ir_len; i++)
  {
    uint32_t w = p->ir[i];
    printf ("%5u  %-12s a=%-3u b=%u\n", i, an_op_name (AN_IR_OP (w)),
            AN_IR_A (w), AN_IR_B (w));
  }
}

int main (int argc, char **argv)
{
  an_config cfg;
  an_load_opts lopts;
#if defined(AN_SIG)
  an_pubkey pk;
#endif
  an_prog prog;
  an_vm vm;
  const char *path = NULL;
  const char *model_path = NULL;
  const char *model_pk_path = NULL;
  an_model_info model_info;
  uint8_t *model_mem = NULL;
  uint8_t *tensor_arena = NULL;
  int has_model = 0;
  int verify_only = 0, do_dump = 0, print_res = 0, i;
  uint8_t *buf = NULL;
  uint32_t len = 0;
  char err[128];
  an_status st;

  cfg.stack_slots = 8192;
  cfg.heap_bytes = 1u << 20;
  cfg.scratch_bytes = 0u;
  cfg.depth_limit = 1024;
  cfg.budget = 0;
#if defined(AN_KERNEL)
  cfg.tier = AN_TIER_KERNEL;
#else
  cfg.tier = AN_TIER_FULL;
#endif
  memset (&lopts, 0, sizeof (lopts));
  lopts.tier = cfg.tier;
  lopts.learn_max = AN_MAX_LEARN;
  (void)an_parse_helpers ("all", &lopts.helpers);

  for (i = 1; i < argc; i++)
  {
    const char *a = argv[i];
    int m = 0;
    unsigned long v;
    if (strcmp (a, "--verify") == 0)
      verify_only = 1;
    else if (strcmp (a, "--dump") == 0)
      do_dump = 1;
    else if (strcmp (a, "--print-result") == 0)
      print_res = 1;
    else if (strcmp (a, "--tier=kernel") == 0)
      cfg.tier = AN_TIER_KERNEL;
    else if (strcmp (a, "--tier=full") == 0)
      cfg.tier = AN_TIER_FULL;
    else if (strcmp (a, "--version") == 0)
    {
      printf ("animula-ng %s (%s)\n", AN_VERSION, os_platform ());
      return 0;
    }
    else if (strcmp (a, "--info") == 0)
    {
      print_build_info ();
      return 0;
    }
    else if (v = num_opt (a, "--budget", &m), m)
      cfg.budget = v;
    else if (v = num_opt (a, "--heap", &m), m)
      cfg.heap_bytes = (uint32_t)v;
    else if (v = num_opt (a, "--scratch", &m), m)
      cfg.scratch_bytes = (uint32_t)v;
    else if (v = num_opt (a, "--stack", &m), m)
      cfg.stack_slots = (uint32_t)v;
    else if (v = num_opt (a, "--depth", &m), m)
      cfg.depth_limit = (uint32_t)v;
    else if (v = num_opt (a, "--learn-max", &m), m)
      lopts.learn_max = (uint32_t)v;
    else if (strncmp (a, "--helpers=", 10) == 0)
    {
      if (!an_parse_helpers (a + 10, &lopts.helpers))
      {
        fprintf (stderr, "unknown helper category in %s\n", a);
        return 3;
      }
    }
    else if (strcmp (a, "--require-sig") == 0)
    {
#if defined(AN_SIG)
      lopts.sig_enforce = true;
#else
      fprintf (stderr, "signature verification not enabled in this build "
                       "(rebuild with ENABLE_SIG=1)\n");
      return 3;
#endif
    }
    else if (strncmp (a, "--pubkey=", 9) == 0)
    {
#if defined(AN_SIG)
      uint8_t *kbuf = NULL;
      uint32_t klen = 0;
      if (read_file (a + 9, &kbuf, &klen) != 0 || klen != AN_SIG_PK_BYTES)
      {
        free (kbuf);
        fprintf (stderr, "bad pubkey file %s (need %u bytes)\n", a + 9,
                 AN_SIG_PK_BYTES);
        return 3;
      }
      memcpy (pk.pk, kbuf, AN_SIG_PK_BYTES);
      free (kbuf);
      an_sig_key_id (pk.pk, pk.key_id);
      lopts.pubkeys = &pk;
      lopts.npubkeys = 1u;
      lopts.sig_enforce = true;
#else
      fprintf (stderr, "signature verification not enabled in this build "
                       "(rebuild with ENABLE_SIG=1)\n");
      return 3;
#endif
    }
    else if (strncmp (a, "--policy=", 9) == 0)
      path = a + 9;
    else if (strncmp (a, "--model=", 8) == 0)
      model_path = a + 8;
    else if (strncmp (a, "--model-pubkey=", 15) == 0)
      model_pk_path = a + 15;
    else if (a[0] == '-')
    {
      fprintf (stderr, "unknown option %s\n", a);
      return 3;
    }
    else
      path = a;
  }
  lopts.tier = cfg.tier;
  if (!path)
  {
    fprintf (stderr, "usage: animula-vm [options] [--policy=]file.lef\n");
    return 3;
  }
  if (read_file (path, &buf, &len) != 0)
  {
    fprintf (stderr, "cannot read %s\n", path);
    return 3;
  }

  err[0] = '\0';
  st = an_load_with (buf, len, &lopts, &prog, err, sizeof (err));
  free (buf);
  if (st != AN_OK)
  {
    fprintf (stderr, "animula: %s: rejected (%s): %s\n", path,
             an_status_name (st), err);
    return 2;
  }
  if (do_dump)
    dump (&prog);
  if (verify_only)
  {
    an_unload (&prog);
    return 0;
  }

  if (model_path != NULL)
  {
#if defined(AN_MODEL)
    uint8_t *mpkg = NULL;
    size_t mpkg_len = 0;
    uint8_t *mpk_buf = NULL;
    uint32_t mpk_len = 0;
    size_t m_bytes = 0, sc_bytes = 0;
    if (model_pk_path == NULL)
    {
      fprintf (stderr, "animula: --model requires --model-pubkey=FILE\n");
      an_unload (&prog);
      return 3;
    }
    if (read_file (model_pk_path, &mpk_buf, &mpk_len) != 0
        || mpk_len != AN_MODEL_PK_BYTES)
    {
      free (mpk_buf);
      fprintf (stderr, "animula: bad model pubkey %s (need %u bytes)\n",
               model_pk_path, AN_MODEL_PK_BYTES);
      an_unload (&prog);
      return 3;
    }
    if (read_file_max (model_path, &mpkg, &mpkg_len, 512u * 1024u * 1024u) != 0)
    {
      free (mpk_buf);
      fprintf (stderr, "animula: cannot read model %s\n", model_path);
      an_unload (&prog);
      return 3;
    }
    st = an_model_query_mem (mpkg, mpkg_len, &m_bytes, &sc_bytes);
    if (st == AN_OK)
    {
      model_mem = malloc (m_bytes);
      tensor_arena = malloc (sc_bytes);
      if (model_mem == NULL || tensor_arena == NULL)
        st = AN_E_NOMEM;
      else
        st = an_model_load (mpkg, mpkg_len, mpk_buf, model_mem, m_bytes,
                            &model_info);
    }
    free (mpkg);
    free (mpk_buf);
    if (st != AN_OK)
    {
      fprintf (stderr, "animula: model %s rejected (%s)\n", model_path,
               an_status_name (st));
      free (model_mem);
      free (tensor_arena);
      an_unload (&prog);
      return 2;
    }
    has_model = 1;
#else
    fprintf (stderr, "model inference not enabled in this build "
                     "(rebuild with ENABLE_MODEL=1)\n");
    an_unload (&prog);
    return 3;
#endif
  }

  st = an_vm_init (&vm, &prog, &cfg);
  if (st != AN_OK)
  {
    fprintf (stderr, "animula: cannot initialise VM (%s)\n",
             an_status_name (st));
    free (model_mem);
    free (tensor_arena);
    an_unload (&prog);
    return 3;
  }
  if (has_model)
  {
    st = an_vm_attach_model (&vm, &model_info, tensor_arena,
                             model_info.scratch_bytes);
    if (st != AN_OK)
    {
      fprintf (stderr, "animula: cannot attach model (%s)\n",
               an_status_name (st));
      an_vm_fini (&vm);
      free (model_mem);
      free (tensor_arena);
      an_unload (&prog);
      return 3;
    }
  }
  st = an_vm_run (&vm);
  if (st == AN_OK && print_res)
    print_result (&vm, vm.result);
  fflush (stdout);
  if (st != AN_OK)
  {
    uint32_t bt[16];
    uint32_t nbt = an_vm_backtrace (&vm, bt, 16u);
    uint32_t bi;
    fprintf (stderr, "animula: %s: runtime error (%s): %s\n", path,
             an_status_name (st), vm.errmsg);
    if (nbt > 0u)
    {
      fprintf (stderr, "backtrace:");
      for (bi = 0u; bi < nbt; bi++)
        fprintf (stderr, " %u", (unsigned int)bt[bi]);
      fputc ('\n', stderr);
    }
  }
  an_vm_fini (&vm);
  free (model_mem);
  free (tensor_arena);
  an_unload (&prog);
#if defined(AN_VOS_BOOM_UM)
  if (boom_um_pool_check () != 0 || boom_um_pool_used () != 0u)
  {
    fprintf (stderr,
             "boom-um: pool inconsistent or leaking (check %d, used %zu)\n",
             boom_um_pool_check (), boom_um_pool_used ());
    return 4;
  }
#endif
  return st == AN_OK ? 0 : 1;
}

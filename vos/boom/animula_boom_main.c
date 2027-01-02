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
// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * animula-boom 0.0.1: the animula-ng kernel-tier VM as a Linux module.
 *
 *   /dev/animula-boom-ctl   write a lef (one write() = one program).
 *                           CAP_SYS_ADMIN.  The program is verified for the
 *                           kernel tier in fresh pool memory, initialized and
 *                           run once in process context, then published via
 *                           RCU hot swap; a rejected lef leaves the active
 *                           program untouched.
 *   /dev/animula-boom-model stream a signed sonicboom-lite model package via
 *                           open/write/close (no ioctl).  CAP_SYS_ADMIN.
 *                           close() triggers flush(), verification, and RCU
 *                           hot swap of the read-only model slot.
 *   /dev/animula-boom       query session: write one s-expression command,
 *                           read the answer.  Parsed by an_sexp_parse:
 *                           (status), (version), (params), (helpers),
 *                           (learn-info), (model-info), (ping [atom|string]),
 *                           (evaluate <sexpr>).
 *   /sys/kernel/animula-boom/  status attributes.
 *
 * Exported kernel event API (process context, may sleep):
 *   boom_react_assess() / boom_react_render() (see boom_react.h).
 */
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/irqflags.h>
#include <linux/kobject.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/preempt.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#include "boom.h"
#include "boom_keys.h"

_Static_assert (sizeof (struct boom_react) == sizeof (an_react),
                "boom_react size mismatch");
_Static_assert (sizeof (struct boom_react_act) == sizeof (an_react_act),
                "boom_react_act size mismatch");
_Static_assert (offsetof (struct boom_react, act) == offsetof (an_react, act),
                "boom_react act offset mismatch");
_Static_assert (offsetof (struct boom_react, strbuf)
                  == offsetof (an_react, strbuf),
                "boom_react strbuf offset mismatch");

static unsigned int pool_kb = 4096;
module_param (pool_kb, uint, 0444);
MODULE_PARM_DESC (pool_kb,
                  "memory reserved at init for programs, heap and stack (KiB)");

static unsigned int heap_kb = 1024;
module_param (heap_kb, uint, 0444);
MODULE_PARM_DESC (heap_kb, "GC heap per program (KiB)");

static unsigned int stack_slots = 4096;
module_param (stack_slots, uint, 0444);
MODULE_PARM_DESC (stack_slots, "VM stack slots");

static unsigned int depth_limit = 256;
module_param (depth_limit, uint, 0444);
MODULE_PARM_DESC (depth_limit, "call depth limit");

static unsigned long budget = 1000000;
module_param (budget, ulong, 0444);
MODULE_PARM_DESC (budget, "instruction budget per run (must be > 0)");

static unsigned int learn_max = 1024u * 1024u;
module_param (learn_max, uint, 0644);
MODULE_PARM_DESC (learn_max,
                  "max learning-state region per lef in bytes (writable at "
                  "run time; applies to subsequent loads)");

static char *helpers = "learn,event";
module_param (helpers, charp, 0444);
MODULE_PARM_DESC (helpers,
                  "comma-separated helper categories enabled in kernel tier "
                  "(e.g. learn,event, all, none)");

static unsigned int model_max_mb = 512;
module_param (model_max_mb, uint, 0444);
MODULE_PARM_DESC (
  model_max_mb, "max resident/staged sonicboom-lite model package size (MiB)");

static unsigned int arena_max_kb = 4096;
module_param (arena_max_kb, uint, 0444);
MODULE_PARM_DESC (arena_max_kb, "max per-VM tensor scratch arena size (KiB)");

static char *model_pk_hex = "";
module_param (model_pk_hex, charp, 0444);
MODULE_PARM_DESC (model_pk_hex,
                  "dev-only 64-hex SPHINCS+-BLAKE2s pubkey for "
                  "/dev/animula-boom-model "
                  "(ignored when built-in BOOM_MODEL_KEYS are embedded)");

static bool sig_enforce = (BOOM_TRUSTED_KEY_COUNT > 0u);
module_param (sig_enforce, bool, 0444);
MODULE_PARM_DESC (sig_enforce,
                  "require valid SPHINCS+-BLAKE2s signature on every lef "
                  "(read-only; defaults on when trusted keys are built in)");

#define MAX_LEF (512u * 1024u)

struct boom_state boom_state;

/* ------------------------------------------------------------ load / swap */

static void boom_model_slot_free_locked (struct boom_model_slot *mslot)
{
  if (!mslot)
    return;
  vfree (mslot->scratch);
  vfree (mslot->model_mem);
  kfree (mslot);
}

static void boom_model_unload_locked (void)
{
  struct boom_model_slot *old = rcu_dereference_protected (
    boom_state.model, lockdep_is_held (&boom_state.lock));

  if (!old)
    return;
  RCU_INIT_POINTER (boom_state.model, NULL);
  synchronize_rcu ();
  boom_model_slot_free_locked (old);
}

static int hex_nibble (char c)
{
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

static int parse_hex_pubkey (const char *hex, u8 out[AN_MODEL_PK_BYTES])
{
  size_t i;

  if (!hex || strlen (hex) != AN_MODEL_PK_BYTES * 2u)
    return -EINVAL;
  for (i = 0; i < AN_MODEL_PK_BYTES; i++)
  {
    int hi = hex_nibble (hex[2u * i]);
    int lo = hex_nibble (hex[2u * i + 1u]);
    if (hi < 0 || lo < 0)
      return -EINVAL;
    out[i] = (u8)((hi << 4) | lo);
  }
  return 0;
}

static int boom_model_load_locked (const u8 *pkg, size_t len)
{
  struct boom_model_slot *mslot, *old;
  size_t model_mem_bytes = 0, scratch_bytes = 0;
  size_t max_model_bytes = (size_t)model_max_mb * 1024u * 1024u;
  size_t max_arena_bytes = (size_t)arena_max_kb * 1024u;
  an_status st = AN_E_SIG;
  u32 i;

  if (len == 0 || len > max_model_bytes)
  {
    boom_state.model_rejects++;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "model size %zu out of range (max %u MiB)", len, model_max_mb);
    return -EFBIG;
  }
  if (BOOM_MODEL_TRUSTED_KEY_COUNT == 0u && !boom_state.has_dev_model_pk)
  {
    boom_state.model_rejects++;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "model rejected: no trusted SPHINCS+-BLAKE2s pubkey configured");
    return -EKEYREJECTED;
  }

  st = an_model_query_mem (pkg, len, &model_mem_bytes, &scratch_bytes);
  if (st != AN_OK)
  {
    boom_state.model_rejects++;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "model header rejected (%s)", an_status_name (st));
    return -EINVAL;
  }
  if (scratch_bytes > max_arena_bytes)
  {
    boom_state.model_rejects++;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "model scratch %zu exceeds arena_max_kb (%u KiB)", scratch_bytes,
              arena_max_kb);
    return -ENOMEM;
  }
  if (model_mem_bytes > max_model_bytes + (64u * 1024u))
  {
    boom_state.model_rejects++;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "model memory %zu exceeds model_max_mb (%u MiB)", model_mem_bytes,
              model_max_mb);
    return -ENOMEM;
  }

  mslot = kzalloc (sizeof (*mslot), GFP_KERNEL);
  if (!mslot)
    return -ENOMEM;
  mslot->model_mem = vmalloc (model_mem_bytes);
  if (!mslot->model_mem)
  {
    kfree (mslot);
    return -ENOMEM;
  }

  st = AN_E_SIG;
  if (BOOM_MODEL_TRUSTED_KEY_COUNT > 0u)
  {
    for (i = 0; i < BOOM_MODEL_TRUSTED_KEY_COUNT; i++)
    {
      st = an_model_load (pkg, len, boom_model_trusted_keys[i],
                          mslot->model_mem, model_mem_bytes, &mslot->info);
      if (st == AN_OK)
        break;
    }
  }
  else if (boom_state.has_dev_model_pk)
  {
    st = an_model_load (pkg, len, boom_state.dev_model_pk, mslot->model_mem,
                        model_mem_bytes, &mslot->info);
  }

  if (st != AN_OK)
  {
    boom_model_slot_free_locked (mslot);
    boom_state.model_rejects++;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "model rejected (%s)", an_status_name (st));
    pr_warn ("animula-boom: %s\n", boom_state.last_error);
    return st == AN_E_SIG ? -EACCES : -EINVAL;
  }

  {
    size_t ssz = mslot->info.scratch_bytes ? mslot->info.scratch_bytes : 8u;
    mslot->scratch = vzalloc (ssz);
    if (!mslot->scratch)
    {
      boom_model_slot_free_locked (mslot);
      return -ENOMEM;
    }
  }

  mslot->generation = ++boom_state.model_generation;
  mslot->pkg_bytes = (u32)len;
  old = rcu_dereference_protected (boom_state.model,
                                   lockdep_is_held (&boom_state.lock));
  rcu_assign_pointer (boom_state.model, mslot);
  boom_state.model_loads++;
  if (old)
    boom_state.model_swaps++;
  boom_state.last_error[0] = '\0';

  if (old)
  {
    synchronize_rcu ();
    boom_model_slot_free_locked (old);
  }
  pr_info (
    "animula-boom: model loaded gen=%llu bytes=%u scratch=%u cost=%llu\n",
    mslot->generation, mslot->pkg_bytes, mslot->info.scratch_bytes,
    (unsigned long long)mslot->info.cost);
  return 0;
}

static void boom_slot_free_locked (struct boom_slot *slot)
{
  if (!slot)
    return;
  an_vm_fini (&slot->vm);
  an_unload (&slot->prog);
  kfree (slot);
}

static void boom_unload_locked (void)
{
  struct boom_slot *old = rcu_dereference_protected (
    boom_state.active, lockdep_is_held (&boom_state.lock));

  if (!old)
    return;
  RCU_INIT_POINTER (boom_state.active, NULL);
  synchronize_rcu ();
  boom_slot_free_locked (old);
}

/* RCU hot-swap prototype: load, verify, and initialize the replacement lef
 * into a fresh boom_slot while the current slot stays live.  If loading fails,
 * the active slot is untouched.  On success, publish atomically, wait for one
 * RCU grace period, and reclaim the old slot in process context under
 * boom_state.lock (so boom_pool_free never runs in atomic context).
 *
 * Open design question: the replacement starts with freshly initialized
 * learning state and the old slot's learning/cross-event state is discarded.
 */
static int boom_load_locked (const u8 *buf, u32 len)
{
  struct boom_slot *slot, *old;
  an_load_opts opts;
  an_config cfg;
  an_status st;
  char err[96];

  slot = kzalloc (sizeof (*slot), GFP_KERNEL);
  if (!slot)
    return -ENOMEM;

  err[0] = '\0';
  memset (&opts, 0, sizeof (opts));
  opts.tier = AN_TIER_KERNEL;
  opts.learn_max = READ_ONCE (learn_max);
  opts.helpers = boom_state.helpers_mask;
  opts.pubkeys = BOOM_TRUSTED_KEY_COUNT > 0u ? boom_trusted_keys : NULL;
  opts.npubkeys = BOOM_TRUSTED_KEY_COUNT;
  opts.sig_enforce = sig_enforce;
  st = an_load_with (buf, len, &opts, &slot->prog, err, sizeof (err));
  if (st != AN_OK)
  {
    kfree (slot);
    boom_state.rejects++;
    boom_state.last_status = st;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "rejected (%s): %s", an_status_name (st), err);
    pr_warn ("animula-boom: lef %s\n", boom_state.last_error);
    return -EINVAL;
  }
  cfg.stack_slots = stack_slots;
  cfg.heap_bytes = heap_kb * 1024u;
  cfg.depth_limit = depth_limit;
  cfg.budget = budget ? budget : 1; /* never unlimited in the kernel */
  cfg.tier = AN_TIER_KERNEL;
  st = an_vm_init (&slot->vm, &slot->prog, &cfg);
  if (st != AN_OK)
  {
    an_unload (&slot->prog);
    kfree (slot);
    boom_state.last_status = st;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "vm init: %s", an_status_name (st));
    return -ENOMEM;
  }
  st = an_vm_boot (&slot->vm);
  if (st == AN_OK)
  {
    struct boom_model_slot *mslot = rcu_dereference_protected (
      boom_state.model, lockdep_is_held (&boom_state.lock));
    bool attach = (mslot != NULL)
                  && an_helper_cat_enabled (boom_state.helpers_mask, "model");

    if (attach)
      an_vm_attach_model (&slot->vm, &mslot->info, mslot->scratch,
                          mslot->info.scratch_bytes);
    st = an_vm_event (&slot->vm, NULL, 0u, NULL);
    /* Detach immediately after init so model RCU swaps stay decoupled. */
    if (attach)
      an_vm_attach_model (&slot->vm, NULL, NULL, 0u);
  }
  slot->init_status = st;
  slot->init_result = slot->vm.result;
  if (st != AN_OK)
  {
    boom_state.rejects++;
    boom_state.last_status = st;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "init (%s): %s", an_status_name (st), slot->vm.errmsg);
    pr_warn ("animula-boom: lef %s\n", boom_state.last_error);
    boom_slot_free_locked (slot);
    return -EINVAL;
  }
  slot->init_error[0] = '\0';

  slot->generation = ++boom_state.generation;
  old = rcu_dereference_protected (boom_state.active,
                                   lockdep_is_held (&boom_state.lock));
  rcu_assign_pointer (boom_state.active, slot);
  boom_state.loads++;
  if (old)
    boom_state.swaps++;
  boom_state.last_status = slot->init_status;
  boom_state.last_result = slot->init_result;
  strscpy (boom_state.last_error, slot->init_error,
           sizeof (boom_state.last_error));

  if (old)
  {
    synchronize_rcu ();
    boom_slot_free_locked (old);
  }
  return 0;
}

static ssize_t ctl_write (struct file *f, const char __user *ubuf, size_t len,
                          loff_t *off)
{
  u8 *buf;
  int ret;

  if (!capable (CAP_SYS_ADMIN))
    return -EPERM;
  if (len == 0 || len > MAX_LEF)
    return -EINVAL;
  buf = kvmalloc (len, GFP_KERNEL);
  if (!buf)
    return -ENOMEM;
  if (copy_from_user (buf, ubuf, len))
  {
    kvfree (buf);
    return -EFAULT;
  }
  mutex_lock (&boom_state.lock);
  ret = boom_load_locked (buf, (u32)len);
  mutex_unlock (&boom_state.lock);
  kvfree (buf);
  return ret ? ret : (ssize_t)len;
}

static const struct file_operations ctl_fops = {
  .owner = THIS_MODULE,
  .write = ctl_write,
  .llseek = noop_llseek,
};

static struct miscdevice ctl_dev = {
  .minor = MISC_DYNAMIC_MINOR,
  .name = "animula-boom-ctl",
  .fops = &ctl_fops,
  .mode = 0600,
};

/* ------------------------------------------------------------ model dev */

struct model_upload
{
  u8 *buf;
  size_t len;
  size_t cap;
  bool dirty;
  bool failed;
};

static int model_open (struct inode *ino, struct file *f)
{
  struct model_upload *u;

  if (!capable (CAP_SYS_ADMIN))
    return -EPERM;
  u = kzalloc (sizeof (*u), GFP_KERNEL);
  if (!u)
    return -ENOMEM;
  f->private_data = u;
  return 0;
}

static ssize_t model_write (struct file *f, const char __user *ubuf, size_t len,
                            loff_t *off)
{
  struct model_upload *u = f->private_data;
  size_t max_bytes = (size_t)model_max_mb * 1024u * 1024u;
  size_t need;

  if (!u)
    return -EINVAL;
  if (u->failed)
    return -EIO;
  if (len == 0)
    return 0;
  if (len > max_bytes || u->len > max_bytes - len)
  {
    u->failed = true;
    return -EFBIG;
  }
  need = u->len + len;
  if (need > u->cap)
  {
    size_t ncap = u->cap ? u->cap : (64u * 1024u);
    u8 *nbuf;

    while (ncap < need)
    {
      if (ncap >= max_bytes / 2u)
      {
        ncap = max_bytes;
        break;
      }
      ncap *= 2u;
    }
    if (ncap > max_bytes)
      ncap = max_bytes;
    nbuf = vmalloc (ncap);
    if (!nbuf)
    {
      u->failed = true;
      return -ENOMEM;
    }
    if (u->buf)
    {
      memcpy (nbuf, u->buf, u->len);
      vfree (u->buf);
    }
    u->buf = nbuf;
    u->cap = ncap;
  }
  if (copy_from_user (u->buf + u->len, ubuf, len))
  {
    u->failed = true;
    return -EFAULT;
  }
  u->len += len;
  u->dirty = true;
  return (ssize_t)len;
}

static int model_flush (struct file *f, fl_owner_t id)
{
  struct model_upload *u = f->private_data;
  int ret;

  if (!u || !u->dirty || u->failed)
    return 0;
  u->dirty = false;
  mutex_lock (&boom_state.lock);
  ret = boom_model_load_locked (u->buf, u->len);
  mutex_unlock (&boom_state.lock);
  return ret;
}

static int model_release (struct inode *ino, struct file *f)
{
  struct model_upload *u = f->private_data;

  if (u)
  {
    vfree (u->buf);
    kfree (u);
  }
  return 0;
}

static const struct file_operations model_fops = {
  .owner = THIS_MODULE,
  .open = model_open,
  .write = model_write,
  .flush = model_flush,
  .release = model_release,
  .llseek = noop_llseek,
};

static struct miscdevice model_dev = {
  .minor = MISC_DYNAMIC_MINOR,
  .name = "animula-boom-model",
  .fops = &model_fops,
  .mode = 0600,
};

/* ------------------------------------------------------------ event path */

int boom_react_assess (const u8 *prompt, u32 len, struct boom_react *out)
{
  struct boom_slot *slot;
  struct boom_model_slot *mslot;
  an_csexp *sp;
  u16 head;
  an_status st;
  int ret = 0;

  if (in_atomic () || irqs_disabled ())
  {
    WARN_ON_ONCE (1);
    return -EWOULDBLOCK;
  }
  if (!prompt || len == 0u || len > AN_CSEXP_MAX_LEN || !out)
    return -EINVAL;

  mutex_lock (&boom_state.lock);
  slot = rcu_dereference_protected (boom_state.active,
                                    lockdep_is_held (&boom_state.lock));
  mslot = rcu_dereference_protected (boom_state.model,
                                     lockdep_is_held (&boom_state.lock));
  sp = boom_state.event_sexp;
  if (!slot)
  {
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "event rejected: no active policy");
    ret = -ENOENT;
    goto out_unlock;
  }
  if (!sp)
  {
    ret = -ENOMEM;
    goto out_unlock;
  }
  if (an_sexp_parse (prompt, len, sp) != AN_OK || sp->n == 0u
      || sp->node[0].atom != AN_CS_LIST || sp->node[0].count == 0u)
  {
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "event rejected: malformed prompt s-expr");
    ret = -EINVAL;
    goto out_unlock;
  }

  head = sp->node[0].first;
  if (an_csexp_atom_is (sp, prompt, head, "verdict"))
  {
    st = an_vm_event (&slot->vm, prompt, len, sp);
  }
  else
  {
    if (!mslot)
    {
      snprintf (boom_state.last_error, sizeof (boom_state.last_error),
                "event rejected: no loaded SBM model");
      ret = -ENODEV;
      goto out_unlock;
    }
#ifdef SBL_HAS_EVAL_TEXT
    st = AN_E_UNSUPPORTED;
#else
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "SBM text inference pending (sbl_eval_text not yet in sbl.h)");
    ret = -EOPNOTSUPP;
    goto out_unlock;
#endif
  }

  if (st != AN_OK)
  {
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "policy run failed (%s): %s", an_status_name (st),
              slot->vm.errmsg);
    ret = -EPROTO;
    goto out_unlock;
  }

  st = an_react_from_obj (&slot->vm, slot->vm.result, &boom_state.event_react);
  if (st != AN_OK)
  {
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "invalid policy react (%s)", an_status_name (st));
    ret = -EPROTO;
    goto out_unlock;
  }

  memcpy (out, &boom_state.event_react, sizeof (*out));
  boom_state.last_error[0] = '\0';
  atomic64_inc (&boom_state.events);

out_unlock:
  mutex_unlock (&boom_state.lock);
  return ret;
}
EXPORT_SYMBOL_GPL (boom_react_assess);

int boom_react_render (const struct boom_react *r, char *buf, u32 cap)
{
  u32 n;

  if (!r || !buf || cap == 0u)
    return -EINVAL;
  n = an_react_render ((const an_react *)(const void *)r, buf, cap);
  if (n >= cap)
    return -ENOSPC;
  return (int)n;
}
EXPORT_SYMBOL_GPL (boom_react_render);

/* ------------------------------------------------------------ query */

#define QUERY_MAX AN_CSEXP_MAX_LEN
#define ANSWER_MAX 8192u

struct session
{
  an_csexp sexp;
  struct boom_react react;
  u8 req[QUERY_MAX];
  char answer[ANSWER_MAX];
  size_t len;
};

static int format_result (char *buf, size_t cap, an_obj o)
{
  switch (o.t)
  {
  case AN_T_INT:
    return scnprintf (buf, cap, "%d", (int)(s32)o.v);
  case AN_T_BOOL:
    return scnprintf (buf, cap, "%s", o.v ? "#t" : "#f");
  case AN_T_NULL:
    return scnprintf (buf, cap, "()");
  default:
    return scnprintf (buf, cap, "#<object %u>", o.t);
  }
}

static size_t answer_status (char *buf, size_t cap)
{
  size_t n;
  char res[32];
  const struct boom_slot *slot;
  bool loaded, is_signed;
  u64 gen;
  an_status st;
  an_obj result;
  u32 gc;

  rcu_read_lock ();
  slot = rcu_dereference (boom_state.active);
  loaded = slot != NULL;
  is_signed = slot != NULL && slot->prog.sig_verified;
  gen = slot ? slot->generation : 0;
  st = slot ? slot->init_status : READ_ONCE (boom_state.last_status);
  result = slot ? slot->init_result : boom_state.last_result;
  gc = slot ? slot->vm.gc_count : 0;
  rcu_read_unlock ();

  format_result (res, sizeof (res), result);
  n = scnprintf (
    buf, cap,
    "(status (loaded %s) (signed %s) (gen %llu) (loads %llu) (swaps %llu)"
    " (rejects %llu) (queries %lld) (events %lld) (last %s) (result %s)"
    " (pool-used %zu) (pool-peak %zu) (pool-size %zu) (gc %u))\n",
    loaded ? "#t" : "#f", is_signed ? "#t" : "#f", gen,
    READ_ONCE (boom_state.loads), READ_ONCE (boom_state.swaps),
    READ_ONCE (boom_state.rejects),
    (long long)atomic64_read (&boom_state.queries),
    (long long)atomic64_read (&boom_state.events), an_status_name (st), res,
    READ_ONCE (boom_state.pool.used), READ_ONCE (boom_state.pool.peak),
    READ_ONCE (boom_state.pool.size), gc);
  return n;
}

static size_t answer_params (char *buf, size_t cap)
{
  return scnprintf (buf, cap,
                    "(params (pool-kb %u) (heap-kb %u) (stack-slots %u)"
                    " (depth-limit %u) (budget %lu) (learn-max %u)"
                    " (model-max-mb %u) (arena-max-kb %u)"
                    " (sig-enforce %s) (trusted-keys %u))\n",
                    pool_kb, heap_kb, stack_slots, depth_limit, budget,
                    READ_ONCE (learn_max), model_max_mb, arena_max_kb,
                    sig_enforce ? "#t" : "#f",
                    (unsigned int)BOOM_TRUSTED_KEY_COUNT);
}

static size_t answer_helpers (char *buf, size_t cap)
{
  size_t pos = 0;
  u32 i, cnt = an_helper_cat_count ();
  bool first = true;

  pos += scnprintf (buf + pos, cap - pos, "(helpers (");
  for (i = 0; i < cnt && pos < cap; i++)
  {
    const char *name = an_helper_cat_name (i);
    if (name && (boom_state.helpers_mask & (1u << i)))
    {
      pos += scnprintf (buf + pos, cap - pos, "%s%s", first ? "" : " ", name);
      first = false;
    }
  }
  pos += scnprintf (buf + pos, cap - pos, "))\n");
  return pos;
}

static const char *learn_kind_name (u8 kind)
{
  switch (kind)
  {
  case AN_LK_EWMA:
    return "ewma";
  case AN_LK_CMS:
    return "cms";
  case AN_LK_HIST:
    return "hist";
  case AN_LK_LIN:
    return "lin";
  default:
    return "unknown";
  }
}

static size_t answer_learn_info (char *buf, size_t cap)
{
  const struct boom_slot *slot;
  size_t pos = 0;
  u16 i;

  rcu_read_lock ();
  slot = rcu_dereference (boom_state.active);
  if (!slot)
  {
    rcu_read_unlock ();
    return scnprintf (buf, cap, "(learn-info (loaded #f))\n");
  }
  pos += scnprintf (buf + pos, cap - pos,
                    "(learn-info (loaded #t) (gen %llu) (bytes %u) (objects (",
                    slot->generation, slot->prog.learn_bytes);
  for (i = 0; i < slot->prog.nlearn && pos < cap; i++)
  {
    const an_learn_desc *d = &slot->prog.learn_objs[i];
    pos += scnprintf (buf + pos, cap - pos, "%s(%u %s %u)", i ? " " : "", i,
                      learn_kind_name (d->kind), d->size);
  }
  pos += scnprintf (buf + pos, cap - pos, ")))\n");
  rcu_read_unlock ();
  return pos;
}

static size_t answer_model_info (char *buf, size_t cap)
{
  const struct boom_model_slot *mslot;
  bool loaded;
  u64 gen, cost;
  u32 pkg_bytes, in_bytes, n_out, scratch;
  u8 hash[AN_MODEL_HASH_BYTES];
  char hex[AN_MODEL_HASH_BYTES * 2u + 1u];
  u32 i;

  rcu_read_lock ();
  mslot = rcu_dereference (boom_state.model);
  loaded = mslot != NULL;
  gen = mslot ? mslot->generation : 0;
  pkg_bytes = mslot ? mslot->pkg_bytes : 0;
  in_bytes = mslot ? mslot->info.input_bytes : 0;
  n_out = mslot ? mslot->info.n_outputs : 0;
  scratch = mslot ? mslot->info.scratch_bytes : 0;
  cost = mslot ? mslot->info.cost : 0;
  if (mslot)
    memcpy (hash, mslot->info.pkg_hash, AN_MODEL_HASH_BYTES);
  rcu_read_unlock ();

  if (!loaded)
    return scnprintf (
      buf, cap,
      "(model-info (loaded #f) (loads %llu) (swaps %llu) (rejects %llu)"
      " (tokenizer #f))\n",
      READ_ONCE (boom_state.model_loads), READ_ONCE (boom_state.model_swaps),
      READ_ONCE (boom_state.model_rejects));

  for (i = 0; i < AN_MODEL_HASH_BYTES; i++)
    scnprintf (hex + 2u * i, 3u, "%02x", hash[i]);
  hex[AN_MODEL_HASH_BYTES * 2u] = '\0';

  return scnprintf (
    buf, cap,
    "(model-info (loaded #t) (gen %llu) (loads %llu) (swaps %llu)"
    " (rejects %llu) (pkg-bytes %u) (input-bytes %u) (outputs %u)"
    " (scratch-bytes %u) (cost %llu) (tokenizer %s) (hash \"%s\"))\n",
    gen, READ_ONCE (boom_state.model_loads), READ_ONCE (boom_state.model_swaps),
    READ_ONCE (boom_state.model_rejects), pkg_bytes, in_bytes, n_out, scratch,
    (unsigned long long)cost,
#ifdef SBL_HAS_EVAL_TEXT
    "#t",
#else
    "#f",
#endif
    hex);
}

static size_t answer_ping (char *buf, size_t cap, const an_csexp *sp,
                           const u8 *req, u16 argc, u16 arg)
{
  if (argc == 0u)
    return scnprintf (buf, cap, "(pong)\n");
  if (argc == 1u && arg < sp->n && arg < AN_CSEXP_NODES)
  {
    const an_csnode *nd = &sp->node[arg];
    if (nd->atom == AN_CS_ATOM && nd->off <= sp->buflen
        && nd->len <= sp->buflen - nd->off)
      return scnprintf (buf, cap, "(pong %.*s)\n", (int)nd->len,
                        (const char *)(req + nd->off));
    if (nd->atom == AN_CS_STRING && nd->off <= sp->buflen
        && nd->len <= sp->buflen - nd->off)
      return scnprintf (buf, cap, "(pong \"%.*s\")\n", (int)nd->len,
                        (const char *)(req + nd->off));
  }
  return scnprintf (buf, cap, "(error bad-argument)\n");
}

static int q_open (struct inode *ino, struct file *f)
{
  struct session *s = kvzalloc (sizeof (*s), GFP_KERNEL);

  if (!s)
    return -ENOMEM;
  f->private_data = s;
  return 0;
}

static int q_release (struct inode *ino, struct file *f)
{
  kvfree (f->private_data);
  return 0;
}

static ssize_t q_write (struct file *f, const char __user *ubuf, size_t len,
                        loff_t *off)
{
  struct session *s = f->private_data;
  u16 head, argc, arg1;

  if (len == 0)
    return 0;
  if (len > QUERY_MAX)
    return -EINVAL;
  if (copy_from_user (s->req, ubuf, len))
    return -EFAULT;
  atomic64_inc (&boom_state.queries);
  if (an_sexp_parse (s->req, (u32)len, &s->sexp) != AN_OK || s->sexp.n == 0u
      || s->sexp.node[0].atom != AN_CS_LIST || s->sexp.node[0].count == 0u)
  {
    s->len = scnprintf (s->answer, sizeof (s->answer), "(error bad-syntax)\n");
    return (ssize_t)len;
  }
  head = s->sexp.node[0].first;
  argc = (u16)(s->sexp.node[0].count - 1u);
  arg1 = (head < s->sexp.n && head < AN_CSEXP_NODES) ? s->sexp.node[head].next
                                                     : AN_CSEXP_NONE;
  if (an_csexp_atom_is (&s->sexp, s->req, head, "status"))
    s->len = argc == 0u ? answer_status (s->answer, sizeof (s->answer))
                        : scnprintf (s->answer, sizeof (s->answer),
                                     "(error bad-arity)\n");
  else if (an_csexp_atom_is (&s->sexp, s->req, head, "version"))
    s->len
      = argc == 0u
          ? scnprintf (s->answer, sizeof (s->answer),
                       "(version \"animula-ng %s\" (platform boom) "
                       "(tier kernel))\n",
                       AN_VERSION)
          : scnprintf (s->answer, sizeof (s->answer), "(error bad-arity)\n");
  else if (an_csexp_atom_is (&s->sexp, s->req, head, "params"))
    s->len = argc == 0u ? answer_params (s->answer, sizeof (s->answer))
                        : scnprintf (s->answer, sizeof (s->answer),
                                     "(error bad-arity)\n");
  else if (an_csexp_atom_is (&s->sexp, s->req, head, "helpers"))
    s->len = argc == 0u ? answer_helpers (s->answer, sizeof (s->answer))
                        : scnprintf (s->answer, sizeof (s->answer),
                                     "(error bad-arity)\n");
  else if (an_csexp_atom_is (&s->sexp, s->req, head, "learn-info"))
    s->len = argc == 0u ? answer_learn_info (s->answer, sizeof (s->answer))
                        : scnprintf (s->answer, sizeof (s->answer),
                                     "(error bad-arity)\n");
  else if (an_csexp_atom_is (&s->sexp, s->req, head, "model-info"))
    s->len = argc == 0u ? answer_model_info (s->answer, sizeof (s->answer))
                        : scnprintf (s->answer, sizeof (s->answer),
                                     "(error bad-arity)\n");
  else if (an_csexp_atom_is (&s->sexp, s->req, head, "ping"))
    s->len = argc <= 1u ? answer_ping (s->answer, sizeof (s->answer), &s->sexp,
                                       s->req, argc, arg1)
                        : scnprintf (s->answer, sizeof (s->answer),
                                     "(error bad-arity)\n");
  else if (an_csexp_atom_is (&s->sexp, s->req, head, "evaluate"))
  {
    if (argc != 1u || arg1 >= s->sexp.n || arg1 >= AN_CSEXP_NODES)
    {
      s->len = scnprintf (s->answer, sizeof (s->answer), "(error bad-arity)\n");
    }
    else
    {
      const an_csnode *nd = &s->sexp.node[arg1];
      if (nd->atom != AN_CS_LIST || nd->off > s->sexp.buflen || nd->len == 0u
          || nd->len > s->sexp.buflen - nd->off)
      {
        s->len
          = scnprintf (s->answer, sizeof (s->answer), "(error bad-argument)\n");
      }
      else
      {
        int rc = boom_react_assess (s->req + nd->off, nd->len, &s->react);
        if (rc < 0)
        {
          s->len = scnprintf (s->answer, sizeof (s->answer),
                              "(error assess %d)\n", rc);
        }
        else
        {
          int rn
            = boom_react_render (&s->react, s->answer, (u32)sizeof (s->answer));
          if (rn < 0)
            s->len = scnprintf (s->answer, sizeof (s->answer),
                                "(error render %d)\n", rn);
          else
            s->len = (size_t)rn;
        }
      }
    }
  }
  else
    s->len
      = scnprintf (s->answer, sizeof (s->answer), "(error unknown-command)\n");
  return (ssize_t)len;
}

static ssize_t q_read (struct file *f, char __user *ubuf, size_t len,
                       loff_t *off)
{
  struct session *s = f->private_data;
  size_t n = min_t (size_t, len, s->len);

  if (n == 0)
    return 0;
  if (copy_to_user (ubuf, s->answer, n))
    return -EFAULT;
  s->len = 0; /* one answer per command */
  return (ssize_t)n;
}

static const struct file_operations q_fops = {
  .owner = THIS_MODULE,
  .open = q_open,
  .release = q_release,
  .read = q_read,
  .write = q_write,
  .llseek = noop_llseek,
};

static struct miscdevice q_dev = {
  .minor = MISC_DYNAMIC_MINOR,
  .name = "animula-boom",
  .fops = &q_fops,
  .mode = 0600,
};

/* ------------------------------------------------------------ sysfs */

static ssize_t status_show (struct kobject *k, struct kobj_attribute *a,
                            char *buf)
{
  return (ssize_t)answer_status (buf, PAGE_SIZE);
}

static ssize_t version_show (struct kobject *k, struct kobj_attribute *a,
                             char *buf)
{
  return sysfs_emit (buf, "%s\n", AN_VERSION);
}

static ssize_t last_error_show (struct kobject *k, struct kobj_attribute *a,
                                char *buf)
{
  ssize_t n;

  mutex_lock (&boom_state.lock);
  n = sysfs_emit (buf, "%s\n", boom_state.last_error);
  mutex_unlock (&boom_state.lock);
  return n;
}

static struct kobj_attribute status_attr = __ATTR_RO (status);
static struct kobj_attribute version_attr = __ATTR_RO (version);
static struct kobj_attribute last_error_attr = __ATTR_RO (last_error);

static struct attribute *boom_attrs[] = {
  &status_attr.attr,
  &version_attr.attr,
  &last_error_attr.attr,
  NULL,
};

static const struct attribute_group boom_group = {
  .attrs = boom_attrs,
};

static struct kobject *boom_kobj;

/* ------------------------------------------------------------ module */

static int __init animula_boom_init (void)
{
  int ret;
  size_t size = (size_t)pool_kb * 1024u;

  mutex_init (&boom_state.lock);
  RCU_INIT_POINTER (boom_state.active, NULL);
  RCU_INIT_POINTER (boom_state.model, NULL);
  atomic64_set (&boom_state.queries, 0);
  atomic64_set (&boom_state.events, 0);
  if (BOOM_MODEL_TRUSTED_KEY_COUNT == 0u && model_pk_hex
      && model_pk_hex[0] != '\0')
  {
    if (parse_hex_pubkey (model_pk_hex, boom_state.dev_model_pk) != 0)
    {
      pr_err ("animula-boom: invalid model_pk_hex (need 64 hex chars)\n");
      return -EINVAL;
    }
    boom_state.has_dev_model_pk = true;
  }
  if (!an_parse_helpers (helpers, &boom_state.helpers_mask))
  {
    pr_err ("animula-boom: unknown helper category in helpers='%s'\n",
            helpers ? helpers : "");
    return -EINVAL;
  }
  boom_state.event_sexp = vzalloc (sizeof (*boom_state.event_sexp));
  if (!boom_state.event_sexp)
    return -ENOMEM;
  boom_state.region = vzalloc (size);
  if (!boom_state.region)
  {
    vfree (boom_state.event_sexp);
    boom_state.event_sexp = NULL;
    return -ENOMEM;
  }
  boom_pool_init (&boom_state.pool, boom_state.region, size);

  boom_kobj = kobject_create_and_add ("animula-boom", kernel_kobj);
  if (!boom_kobj)
  {
    ret = -ENOMEM;
    goto err_pool;
  }
  ret = sysfs_create_group (boom_kobj, &boom_group);
  if (ret)
    goto err_kobj;
  ret = misc_register (&ctl_dev);
  if (ret)
    goto err_kobj;
  ret = misc_register (&model_dev);
  if (ret)
    goto err_ctl;
  ret = misc_register (&q_dev);
  if (ret)
    goto err_model;
  pr_info ("animula-boom %s: pool %u KiB, heap %u KiB, stack %u slots, "
           "model_max %u MiB, arena_max %u KiB\n",
           AN_VERSION, pool_kb, heap_kb, stack_slots, model_max_mb,
           arena_max_kb);
  return 0;

err_model:
  misc_deregister (&model_dev);
err_ctl:
  misc_deregister (&ctl_dev);
err_kobj:
  kobject_put (boom_kobj);
err_pool:
  vfree (boom_state.region);
  vfree (boom_state.event_sexp);
  boom_state.event_sexp = NULL;
  return ret;
}

static void __exit animula_boom_exit (void)
{
  misc_deregister (&q_dev);
  misc_deregister (&model_dev);
  misc_deregister (&ctl_dev);
  kobject_put (boom_kobj);
  mutex_lock (&boom_state.lock);
  boom_unload_locked ();
  boom_model_unload_locked ();
  mutex_unlock (&boom_state.lock);
  vfree (boom_state.region);
  vfree (boom_state.event_sexp);
  boom_state.event_sexp = NULL;
}

module_init (animula_boom_init);
module_exit (animula_boom_exit);

MODULE_LICENSE ("GPL");
MODULE_DESCRIPTION ("animula-ng kernel-tier Scheme VM (animula-boom)");
MODULE_VERSION (AN_VERSION);

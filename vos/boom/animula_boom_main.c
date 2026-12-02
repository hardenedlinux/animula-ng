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
 *   /dev/animula-boom       query session: write one s-expression command,
 *                           read the answer.  Parsed by an_sexp_parse:
 *                           (status), (version), (params), (helpers),
 *                           (learn-info), (ping [atom|string]).
 *   /sys/kernel/animula-boom/  status attributes.
 *
 * Not yet: signatures (scheme undecided), the event entry point for VED/LSM,
 * audit log, and cross-swap migration of learning/cross-event state.
 */
#include <linux/capability.h>
#include <linux/fs.h>
#include <linux/kobject.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#include "boom.h"
#include "boom_keys.h"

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

static char *helpers = "learn";
module_param (helpers, charp, 0444);
MODULE_PARM_DESC (helpers,
                  "comma-separated helper categories enabled in kernel tier "
                  "(e.g. learn, all, none)");

static bool sig_enforce = (BOOM_TRUSTED_KEY_COUNT > 0u);
module_param (sig_enforce, bool, 0444);
MODULE_PARM_DESC (sig_enforce,
                  "require valid SPHINCS+-BLAKE2s signature on every lef "
                  "(read-only; defaults on when trusted keys are built in)");

#define MAX_LEF (256u * 1024u)

struct boom_state boom_state;

/* ------------------------------------------------------------ load / swap */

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
  st = an_vm_run (&slot->vm);
  slot->init_status = st;
  slot->init_result = slot->vm.result;
  if (st == AN_OK)
    slot->init_error[0] = '\0';
  else
    snprintf (slot->init_error, sizeof (slot->init_error), "run (%s): %s",
              an_status_name (st), slot->vm.errmsg);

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

/* ------------------------------------------------------------ query */

#define QUERY_MAX 512u
#define ANSWER_MAX 1024u

struct session
{
  an_csexp sexp;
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
    " (rejects %llu) (queries %lld) (last %s) (result %s) (pool-used %zu)"
    " (pool-peak %zu) (pool-size %zu) (gc %u))\n",
    loaded ? "#t" : "#f", is_signed ? "#t" : "#f", gen,
    READ_ONCE (boom_state.loads), READ_ONCE (boom_state.swaps),
    READ_ONCE (boom_state.rejects),
    (long long)atomic64_read (&boom_state.queries), an_status_name (st), res,
    READ_ONCE (boom_state.pool.used), READ_ONCE (boom_state.pool.peak),
    READ_ONCE (boom_state.pool.size), gc);
  return n;
}

static size_t answer_params (char *buf, size_t cap)
{
  return scnprintf (buf, cap,
                    "(params (pool-kb %u) (heap-kb %u) (stack-slots %u)"
                    " (depth-limit %u) (budget %lu) (learn-max %u)"
                    " (sig-enforce %s) (trusted-keys %u))\n",
                    pool_kb, heap_kb, stack_slots, depth_limit, budget,
                    READ_ONCE (learn_max), sig_enforce ? "#t" : "#f",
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
  else if (an_csexp_atom_is (&s->sexp, s->req, head, "ping"))
    s->len = argc <= 1u ? answer_ping (s->answer, sizeof (s->answer), &s->sexp,
                                       s->req, argc, arg1)
                        : scnprintf (s->answer, sizeof (s->answer),
                                     "(error bad-arity)\n");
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
  atomic64_set (&boom_state.queries, 0);
  if (!an_parse_helpers (helpers, &boom_state.helpers_mask))
  {
    pr_err ("animula-boom: unknown helper category in helpers='%s'\n",
            helpers ? helpers : "");
    return -EINVAL;
  }
  boom_state.region = vzalloc (size);
  if (!boom_state.region)
    return -ENOMEM;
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
  ret = misc_register (&q_dev);
  if (ret)
    goto err_ctl;
  pr_info ("animula-boom %s: pool %u KiB, heap %u KiB, stack %u slots\n",
           AN_VERSION, pool_kb, heap_kb, stack_slots);
  return 0;

err_ctl:
  misc_deregister (&ctl_dev);
err_kobj:
  kobject_put (boom_kobj);
err_pool:
  vfree (boom_state.region);
  return ret;
}

static void __exit animula_boom_exit (void)
{
  misc_deregister (&q_dev);
  misc_deregister (&ctl_dev);
  kobject_put (boom_kobj);
  mutex_lock (&boom_state.lock);
  boom_unload_locked ();
  mutex_unlock (&boom_state.lock);
  vfree (boom_state.region);
}

module_init (animula_boom_init);
module_exit (animula_boom_exit);

MODULE_LICENSE ("GPL");
MODULE_DESCRIPTION ("animula-ng kernel-tier Scheme VM (animula-boom)");
MODULE_VERSION (AN_VERSION);

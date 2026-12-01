// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * animula-boom 0.0.1: the animula-ng kernel-tier VM as a Linux module.
 *
 *   /dev/animula-boom-ctl   write a lef (one write() = one program).
 *                           CAP_SYS_ADMIN.  The program is verified for the
 *                           kernel tier, then its global init and main run
 *                           once in process context.
 *   /dev/animula-boom       query session: write a command, read the answer.
 *                           0.0.1 understands exactly "(status)" and
 *                           "(version)"; the verified s-expr reader comes
 *                           later, so nothing is parsed here.
 *   /sys/kernel/animula-boom/  status attributes.
 *
 * Not yet: signatures (hash algorithm undecided), RCU hot swap, the event
 * entry point for VED/LSM, helper functions, sonicboom-lite, audit log.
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

#define MAX_LEF (256u * 1024u)

struct boom_state boom_state;

/* ------------------------------------------------------------ load */

static void boom_unload_locked (void)
{
  if (!boom_state.loaded)
    return;
  an_vm_fini (&boom_state.vm);
  an_unload (&boom_state.prog);
  boom_state.loaded = false;
}

static int boom_load_locked (const u8 *buf, u32 len)
{
  an_load_opts opts;
  an_config cfg;
  an_status st;
  char err[96];

  boom_unload_locked ();
  err[0] = '\0';
  opts.tier = AN_TIER_KERNEL;
  opts.learn_max = READ_ONCE (learn_max);
  opts.helpers = boom_state.helpers_mask;
  st = an_load_with (buf, len, &opts, &boom_state.prog, err, sizeof (err));
  if (st != AN_OK)
  {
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
  st = an_vm_init (&boom_state.vm, &boom_state.prog, &cfg);
  if (st != AN_OK)
  {
    an_unload (&boom_state.prog);
    boom_state.last_status = st;
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "vm init: %s", an_status_name (st));
    return -ENOMEM;
  }
  boom_state.loaded = true;
  boom_state.loads++;
  st = an_vm_run (&boom_state.vm);
  boom_state.last_status = st;
  boom_state.last_result = boom_state.vm.result;
  if (st == AN_OK)
    boom_state.last_error[0] = '\0';
  else
    snprintf (boom_state.last_error, sizeof (boom_state.last_error),
              "run (%s): %s", an_status_name (st), boom_state.vm.errmsg);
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

#define ANSWER_MAX 512

struct session
{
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

  mutex_lock (&boom_state.lock);
  format_result (res, sizeof (res), boom_state.last_result);
  n = scnprintf (
    buf, cap,
    "(status (loaded %s) (loads %llu) (rejects %llu) (queries %llu)"
    " (last %s) (result %s) (pool-used %zu) (pool-peak %zu)"
    " (pool-size %zu) (gc %u))\n",
    boom_state.loaded ? "#t" : "#f", boom_state.loads, boom_state.rejects,
    boom_state.queries, an_status_name (boom_state.last_status), res,
    boom_state.pool.used, boom_state.pool.peak, boom_state.pool.size,
    boom_state.loaded ? boom_state.vm.gc_count : 0);
  mutex_unlock (&boom_state.lock);
  return n;
}

static int q_open (struct inode *ino, struct file *f)
{
  struct session *s = kzalloc (sizeof (*s), GFP_KERNEL);

  if (!s)
    return -ENOMEM;
  f->private_data = s;
  return 0;
}

static int q_release (struct inode *ino, struct file *f)
{
  kfree (f->private_data);
  return 0;
}

static ssize_t q_write (struct file *f, const char __user *ubuf, size_t len,
                        loff_t *off)
{
  struct session *s = f->private_data;
  char cmd[32];
  size_t n = min_t (size_t, len, sizeof (cmd) - 1);
  char *c;

  if (copy_from_user (cmd, ubuf, n))
    return -EFAULT;
  cmd[n] = '\0';
  c = strim (cmd);
  boom_state.queries++;
  if (strcmp (c, "(status)") == 0)
    s->len = answer_status (s->answer, sizeof (s->answer));
  else if (strcmp (c, "(version)") == 0)
    s->len = scnprintf (
      s->answer, sizeof (s->answer),
      "(version \"animula-ng %s\" (platform boom) (tier kernel))\n",
      AN_VERSION);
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

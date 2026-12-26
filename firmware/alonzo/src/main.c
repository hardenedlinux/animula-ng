/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Zephyr 4.5.1 firmware for the Animula Alonzo board.
 *
 * Mounts /SD: (TF card) and runs /SD:/program.lef if present; otherwise falls
 * back to the flash-resident demo bytecode (demo_lef.h) compiled from
 * demo/hello.scm.
 */
#include "core/an.h"
#include "demo_lef.h"
#include "vos/vos.h"

#include <ff.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#define ALONZO_TF_MOUNT_POINT "/SD:"
#define ALONZO_PROGRAM_PATH "/SD:/program.lef"
#define ALONZO_MAX_LEF_BYTES 16384u
#define ALONZO_VM_STACK_SLOTS 256u
#define ALONZO_VM_HEAP_BYTES 32768u
#define ALONZO_VM_DEPTH_LIMIT 64u

static an_vm g_vm;

static const struct gpio_dt_spec led_red
  = GPIO_DT_SPEC_GET (DT_ALIAS (led0), gpios);
static const struct gpio_dt_spec led_green
  = GPIO_DT_SPEC_GET (DT_ALIAS (led1), gpios);
static const struct gpio_dt_spec ble_en
  = GPIO_DT_SPEC_GET (DT_ALIAS (ble_en), gpios);

static FATFS tf_fatfs;
static struct fs_mount_t tf_mp = {
  .type = FS_FATFS,
  .mnt_point = ALONZO_TF_MOUNT_POINT,
  .fs_data = &tf_fatfs,
};

static void board_io_init (void)
{
  if (gpio_is_ready_dt (&led_red))
    (void)gpio_pin_configure_dt (&led_red, GPIO_OUTPUT_INACTIVE);
  if (gpio_is_ready_dt (&led_green))
    (void)gpio_pin_configure_dt (&led_green, GPIO_OUTPUT_INACTIVE);
  /* ble_en is GPIO_ACTIVE_LOW (Q1 DMG2301L P-MOS): ACTIVE keeps BLE powered. */
  if (gpio_is_ready_dt (&ble_en))
    (void)gpio_pin_configure_dt (&ble_en, GPIO_OUTPUT_ACTIVE);
}

static uint8_t *load_program_from_tf (uint32_t *len_out)
{
  struct fs_dirent entry;
  struct fs_file_t file;
  uint8_t *buf;
  size_t want;
  size_t done = 0u;
  int rc;

  rc = fs_mount (&tf_mp);
  if (rc != 0)
  {
    printk ("animula: TF mount skipped/failed (%d)\n", rc);
    return NULL;
  }

  rc = fs_stat (ALONZO_PROGRAM_PATH, &entry);
  if (rc != 0)
  {
    printk ("animula: %s not found (%d)\n", ALONZO_PROGRAM_PATH, rc);
    (void)fs_unmount (&tf_mp);
    return NULL;
  }

  if (entry.size == 0u || entry.size > ALONZO_MAX_LEF_BYTES)
  {
    printk ("animula: %s invalid size %u\n", ALONZO_PROGRAM_PATH,
            (unsigned int)entry.size);
    (void)fs_unmount (&tf_mp);
    return NULL;
  }

  want = (size_t)entry.size;
  buf = os_malloc (want);
  if (!buf)
  {
    printk ("animula: os_malloc(%u) failed for %s\n", (unsigned int)want,
            ALONZO_PROGRAM_PATH);
    (void)fs_unmount (&tf_mp);
    return NULL;
  }

  fs_file_t_init (&file);
  rc = fs_open (&file, ALONZO_PROGRAM_PATH, FS_O_READ);
  if (rc != 0)
  {
    printk ("animula: open %s failed (%d)\n", ALONZO_PROGRAM_PATH, rc);
    os_free (buf);
    (void)fs_unmount (&tf_mp);
    return NULL;
  }

  while (done < want)
  {
    ssize_t r = fs_read (&file, buf + done, want - done);
    if (r <= 0)
    {
      printk ("animula: read %s failed (%d)\n", ALONZO_PROGRAM_PATH, (int)r);
      (void)fs_close (&file);
      os_free (buf);
      (void)fs_unmount (&tf_mp);
      return NULL;
    }
    done += (size_t)r;
  }

  (void)fs_close (&file);
  (void)fs_unmount (&tf_mp);
  *len_out = (uint32_t)done;
  return buf;
}

static an_status run_lef (const uint8_t *buf, uint32_t len, uint32_t *gc_out)
{
  an_prog prog;
  an_config cfg;
  char err[AN_ERRMSG];
  an_status st;

  err[0] = '\0';
  st = an_load (buf, len, AN_TIER_FULL, &prog, err, sizeof (err));
  if (st != AN_OK)
  {
    printk ("animula: load failed: %s (%s)\n", an_status_name (st), err);
    return st;
  }

  cfg.stack_slots = ALONZO_VM_STACK_SLOTS;
  cfg.heap_bytes = ALONZO_VM_HEAP_BYTES;
  cfg.scratch_bytes = 0u;
  cfg.depth_limit = ALONZO_VM_DEPTH_LIMIT;
  cfg.budget = 0u;
  cfg.tier = AN_TIER_FULL;

  st = an_vm_init (&g_vm, &prog, &cfg);
  if (st != AN_OK)
  {
    printk ("animula: vm_init failed: %s\n", an_status_name (st));
    an_unload (&prog);
    return st;
  }

  st = an_vm_run (&g_vm);
  if (gc_out)
    *gc_out = g_vm.gc_count;
  an_vm_fini (&g_vm);
  an_unload (&prog);
  return st;
}

static const struct device *const console_dev
  = DEVICE_DT_GET (DT_CHOSEN (zephyr_console));

static bool console_dtr_active (void)
{
  uint32_t dtr = 0u;

  if (!device_is_ready (console_dev))
    return false;
  if (uart_line_ctrl_get (console_dev, UART_LINE_CTRL_DTR, &dtr) != 0)
    return false;
  return dtr != 0u;
}

static an_status run_once (const char *gc_name)
{
  uint8_t *tf_buf;
  uint32_t lef_len = 0u;
  uint32_t gc_count = 0u;
  const uint8_t *src;
  const char *label;
  an_status st;

  printk ("animula-ng %s on %s (%s), gc=%s, pool=%d KiB\n", AN_VERSION,
          os_platform (), os_board_id (), gc_name, CONFIG_ANIMULA_POOL_KB);

  tf_buf = load_program_from_tf (&lef_len);
  if (tf_buf)
  {
    src = tf_buf;
    label = ALONZO_PROGRAM_PATH;
  }
  else
  {
    src = alonzo_demo_lef;
    lef_len = (uint32_t)sizeof (alonzo_demo_lef);
    label = "builtin:demo/hello.scm";
  }

  printk ("animula: running %s (%u bytes)\n", label, (unsigned int)lef_len);
  st = run_lef (src, lef_len, &gc_count);
  printk ("animula: done status=%s gc=%u\n", an_status_name (st),
          (unsigned int)gc_count);

  if (tf_buf)
    os_free (tf_buf);

  return st;
}

int main (void)
{
  an_status st;
  bool had_dtr = false;
  const struct gpio_dt_spec *hb_led;
  int hb_ms;
  int wait_i;
#if defined(CONFIG_ANIMULA_GC_OBG)
  const char *gc_name = "OBG-NG";
#else
  const char *gc_name = "mark-sweep";
#endif

  board_io_init ();

  /* Give a host terminal up to 3s to assert DTR; proceed anyway if headless. */
  for (wait_i = 0; wait_i < 30; wait_i++)
  {
    if (console_dtr_active ())
    {
      had_dtr = true;
      k_msleep (100);
      break;
    }
    k_msleep (100);
  }

  st = run_once (gc_name);

  if (st == AN_HALT)
  {
    hb_led = &led_green;
    hb_ms = 500;
  }
  else
  {
    hb_led = &led_red;
    hb_ms = 150;
  }

  while (1)
  {
    /* If the user connects a terminal after a headless boot, replay once so
     * live VM output is immediately visible in screen/minicom. */
    if (!had_dtr && console_dtr_active ())
    {
      had_dtr = true;
      k_msleep (100);
      st = run_once (gc_name);
      hb_led = (st == AN_HALT) ? &led_green : &led_red;
      hb_ms = (st == AN_HALT) ? 500 : 150;
    }
    if (gpio_is_ready_dt (hb_led))
      (void)gpio_pin_toggle_dt (hb_led);
    k_sleep (K_MSEC (hb_ms));
  }

  return 0;
}

/*
 * Copyright (c) 2026 HardenedLinux Animula
 * Author: Nala Ginrut <roy@hardenedlinux.org>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include "tf.h"

#include <ff.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>

static FATFS tf_fs;
static struct fs_mount_t tf_mp = {
  .type = FS_FATFS,
  .mnt_point = ALONZO_TF_MOUNT_POINT,
  .fs_data = &tf_fs,
};

/*
 * Zephyr 4.5.1 sdhc_spi_init_card() sets SPI_CS_ACTIVE_HIGH during the initial
 * 80 clocks, which spi_context_cs_control() does not invert to hold CS high.
 * Clock 10 dummy 0xFF bytes manually at 400 kHz with CS deasserted (high)
 * before handing control to FatFs/sdmmc.
 */
static void sd_spi_wakeup (void)
{
  const struct device *spi1 = DEVICE_DT_GET (DT_NODELABEL (spi1));
  const struct gpio_dt_spec cs
    = GPIO_DT_SPEC_GET (DT_NODELABEL (spi1), cs_gpios);
  static const uint8_t ff10[10]
    = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  struct spi_config cfg;
  struct spi_buf tx = {.buf = (void *)ff10, .len = sizeof (ff10)};
  struct spi_buf_set txs = {.buffers = &tx, .count = 1u};

  if (!device_is_ready (spi1) || !gpio_is_ready_dt (&cs))
    return;

  memset (&cfg, 0, sizeof (cfg));
  cfg.frequency = 400000u;
  cfg.operation = SPI_WORD_SET (8);

  (void)gpio_pin_configure_dt (&cs, GPIO_OUTPUT_INACTIVE);
  k_msleep (5);
  (void)spi_write (spi1, &cfg, &txs);
}

int tf_mount (void)
{
  sd_spi_wakeup ();
  return fs_mount (&tf_mp);
}

int tf_unmount (void)
{
  return fs_unmount (&tf_mp);
}

bool tf_file_exists (const char *path, size_t *size_out)
{
  struct fs_dirent entry;
  int rc = fs_stat (path, &entry);

  if (rc != 0)
  {
    return false;
  }
  if (size_out != NULL)
  {
    *size_out = entry.size;
  }
  return true;
}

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
 * Composite USB device lifecycle (CDC ACM console + on-demand MSC TF disk).
 *
 * At boot only CDC ACM is registered (PID 0x0100) so firmware owns FatFs
 * exclusively. `(usb-disk #t)` re-enumerates with PID 0x0101 exposing both
 * CDC ACM and the TF card LUN ("SD") over USB Mass Storage.
 */
#include "usb_mode.h"

#include <soc.h>
#include <zephyr/device.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/usb/class/usbd_msc.h>
#include <zephyr/usb/usbd.h>

#define ALONZO_USB_VID 0x2FE3u
#define ALONZO_USB_PID_CDC 0x0100u
#define ALONZO_USB_PID_DISK 0x0101u

USBD_DEFINE_MSC_LUN (sd, "SD", "Animula", "Alonzo TF", "0.1");

USBD_DEVICE_DEFINE (alonzo_usbd, DEVICE_DT_GET (DT_NODELABEL (zephyr_udc0)),
                    ALONZO_USB_VID, ALONZO_USB_PID_CDC);

USBD_DESC_LANG_DEFINE (alonzo_lang);
USBD_DESC_MANUFACTURER_DEFINE (alonzo_mfr, "HardenedVault");
USBD_DESC_PRODUCT_DEFINE (alonzo_product, "Animula Alonzo");
IF_ENABLED (CONFIG_HWINFO, (USBD_DESC_SERIAL_NUMBER_DEFINE (alonzo_sn)));
USBD_DESC_CONFIG_DEFINE (alonzo_fs_cfg_desc, "FS Configuration");

USBD_CONFIGURATION_DEFINE (alonzo_fs_config, 0, 125, &alonzo_fs_cfg_desc);

static bool g_disk_mode;

static int alonzo_usb_early_reset (void)
{
  /* Reset USB_OTG_FS before udc_stm32 POST_KERNEL init and pinctrl run so
   * PA11/PA12 AF10 pinmux is configured cleanly after DFU :leave. */
  RCC->AHB2RSTR |= RCC_AHB2RSTR_OTGFSRST;
  for (volatile int i = 0; i < 4000; i++)
  {
  }
  RCC->AHB2RSTR &= ~RCC_AHB2RSTR_OTGFSRST;
  return 0;
}

SYS_INIT (alonzo_usb_early_reset, PRE_KERNEL_2, 0);

static int alonzo_usb_boot_init (void)
{
  int err;

  err = usbd_add_descriptor (&alonzo_usbd, &alonzo_lang);
  if (err != 0)
    return err;

  err = usbd_add_descriptor (&alonzo_usbd, &alonzo_mfr);
  if (err != 0)
    return err;

  err = usbd_add_descriptor (&alonzo_usbd, &alonzo_product);
  if (err != 0)
    return err;

  IF_ENABLED (CONFIG_HWINFO,
              (err = usbd_add_descriptor (&alonzo_usbd, &alonzo_sn);))
  if (err != 0)
    return err;

  err = usbd_add_configuration (&alonzo_usbd, USBD_SPEED_FS, &alonzo_fs_config);
  if (err != 0)
    return err;

  err = usbd_register_class (&alonzo_usbd, "cdc_acm_0", USBD_SPEED_FS, 1);
  if (err != 0)
    return err;

  err = usbd_device_set_code_triple (&alonzo_usbd, USBD_SPEED_FS,
                                     USB_BCC_MISCELLANEOUS, 0x02, 0x01);
  if (err != 0)
    return err;

  err = usbd_init (&alonzo_usbd);
  if (err != 0)
    return err;

  return usbd_enable (&alonzo_usbd);
}

SYS_INIT (alonzo_usb_boot_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

int alonzo_usb_set_disk_mode (bool enable)
{
  int err;

  if (enable == g_disk_mode)
    return 0;

  (void)usbd_disable (&alonzo_usbd);
  (void)usbd_shutdown (&alonzo_usbd);
  k_msleep (150);

  if (enable)
  {
    err = usbd_register_class (&alonzo_usbd, "msc_0", USBD_SPEED_FS, 1);
    if (err != 0)
      return err;
    err = usbd_device_set_pid (&alonzo_usbd, ALONZO_USB_PID_DISK);
    if (err != 0)
      return err;
  }
  else
  {
    err = usbd_unregister_class (&alonzo_usbd, "msc_0", USBD_SPEED_FS, 1);
    if (err != 0)
      return err;
    err = usbd_device_set_pid (&alonzo_usbd, ALONZO_USB_PID_CDC);
    if (err != 0)
      return err;
  }

  err = usbd_init (&alonzo_usbd);
  if (err != 0)
    return err;

  err = usbd_enable (&alonzo_usbd);
  if (err != 0)
    return err;

  g_disk_mode = enable;
  return 0;
}

bool alonzo_usb_is_disk_mode (void)
{
  return g_disk_mode;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Explicit USB mode switching for Animula Alonzo (CDC ACM / CDC+MSC).
 */
#ifndef ALONZO_USB_MODE_H
#define ALONZO_USB_MODE_H

#include <stdbool.h>

int alonzo_usb_set_disk_mode (bool enable);
bool alonzo_usb_is_disk_mode (void);

#endif /* ALONZO_USB_MODE_H */

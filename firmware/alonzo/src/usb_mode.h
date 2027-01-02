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
 * Explicit USB mode switching for Animula Alonzo (CDC ACM / CDC+MSC).
 */
#ifndef ALONZO_USB_MODE_H
#define ALONZO_USB_MODE_H

#include <stdbool.h>

int alonzo_usb_set_disk_mode (bool enable);
bool alonzo_usb_is_disk_mode (void);

#endif /* ALONZO_USB_MODE_H */

/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Kernel build only: <stdint.h> for freestanding code (sonicboom-lite). */
#ifndef ANIMULA_BOOM_SHIM_STDINT_H
#define ANIMULA_BOOM_SHIM_STDINT_H
#include <linux/types.h>
#include <linux/limits.h>
#ifndef INT32_MIN
#  define INT32_MIN S32_MIN
#endif
#ifndef INT32_MAX
#  define INT32_MAX S32_MAX
#endif
#ifndef UINT32_MAX
#  define UINT32_MAX U32_MAX
#endif
#endif

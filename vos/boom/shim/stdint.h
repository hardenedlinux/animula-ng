/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Kernel build only: <stdint.h> for sonicboom-lite's freestanding code. */
#ifndef ANIMULA_BOOM_SHIM_STDINT_H
#define ANIMULA_BOOM_SHIM_STDINT_H
#include <linux/limits.h>
#include <linux/types.h>
#ifndef INT32_MIN
#define INT32_MIN S32_MIN
#endif
#ifndef INT32_MAX
#define INT32_MAX S32_MAX
#endif
#ifndef INT64_MIN
#define INT64_MIN S64_MIN
#endif
#ifndef INT64_MAX
#define INT64_MAX S64_MAX
#endif
#ifndef UINT32_MAX
#define UINT32_MAX U32_MAX
#endif
#endif

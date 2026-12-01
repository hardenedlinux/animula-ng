/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The only place that decides where fixed-width integer types come from.
 * Kernel builds may not include libc headers.
 */
#ifndef ANIMULA_VOS_TYPES_H
#define ANIMULA_VOS_TYPES_H

#if defined(__KERNEL__)
#include <linux/limits.h>
#include <linux/stddef.h>
#include <linux/types.h>
#ifndef INT32_MIN
#define INT32_MIN S32_MIN
#endif
#ifndef INT32_MAX
#define INT32_MAX S32_MAX
#endif
#ifndef UINT32_MAX
#define UINT32_MAX U32_MAX
#endif
#ifndef UINT64_MAX
#define UINT64_MAX U64_MAX
#endif
#else
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#endif

#endif /* ANIMULA_VOS_TYPES_H */

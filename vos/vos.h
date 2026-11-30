/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * VOS: the contract between the animula-ng core and the OS layer.
 *
 * The core calls only the functions declared here.  Each OS layer (vos/linux,
 * vos/boom, vos/boom-um, later zephyr, ...) implements them.  Nothing above
 * this file may include an OS header.
 *
 * Rules every implementation must keep:
 *   - os_malloc/os_free are only called while loading or unloading a program
 *     (process context on boom).  The interpreter never allocates through
 *     VOS: it runs inside memory handed to it at load time.
 *   - os_write never blocks for long and never calls back into the core.
 *   - No function here may fail by aborting the caller; failures are return
 *     values.
 */
#ifndef ANIMULA_VOS_H
#define ANIMULA_VOS_H

#include "vos_types.h"

/* Memory: load-time only. */
void *os_malloc (size_t size);
void os_free (void *ptr);

/* Byte sink used by display.  Kernel tier has no display; boom may still
 * implement it for diagnostics. */
void os_write (const char *buf, size_t len);

/* Diagnostics.  level: 0 error, 1 warning, 2 info, 3 debug. */
void os_log (int level, const char *msg);

/* Monotonic time in nanoseconds. */
uint64_t os_time_ns (void);

/* Platform name, for (version) and logs. */
const char *os_platform (void);

#endif /* ANIMULA_VOS_H */

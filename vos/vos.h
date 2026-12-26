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

/* Fixed VOS return codes (zero errno dependency). */
enum an_vos_err
{
  AN_VOS_OK = 0,
  AN_VOS_EINVAL = -1,
  AN_VOS_ENOTSUP = -2,
  AN_VOS_EAGAIN = -3,
  AN_VOS_ETIMEDOUT = -4,
  AN_VOS_EIO = -5,
  AN_VOS_ENOMEM = -6,
  AN_VOS_ENOENT = -7
};

/* Memory: load-time only. */
void *os_malloc (size_t size);
void os_free (void *ptr);

/* Byte sink used by display.  Kernel tier has no display; boom may still
 * implement it for diagnostics. */
void os_write (const char *buf, size_t len);

/* Byte source used by read-char/read-string/read-line.
 * timeout_ms: 0 = non-blocking, >0 = bounded wait, UINT32_MAX = block.
 * Returns bytes read (>= 0, 0 on EOF), or negative an_vos_err. */
int32_t os_read (uint8_t *buf, size_t cap, uint32_t timeout_ms);

/* Sleep for at least `us` microseconds. Returns AN_VOS_OK or negative err. */
int32_t os_sleep_us (uint32_t us);

/* Diagnostics.  level: 0 error, 1 warning, 2 info, 3 debug. */
void os_log (int level, const char *msg);

/* Monotonic time in nanoseconds. */
uint64_t os_time_ns (void);

/* Platform name, for (version) and logs. */
const char *os_platform (void);

/* Board / hardware identifier, for (get-board-id). */
const char *os_board_id (void);

#endif /* ANIMULA_VOS_H */

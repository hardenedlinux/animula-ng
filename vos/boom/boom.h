/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ANIMULA_BOOM_H
#define ANIMULA_BOOM_H

#include "../../core/an.h"
#include "boom_pool.h"
#include <linux/mutex.h>

struct boom_state
{
  struct mutex lock; /* serialises load/unload/run */
  boom_pool pool;
  void *region;
  bool loaded;
  an_prog prog;
  an_vm vm;
  an_status last_status;
  an_obj last_result;
  char last_error[128];
  u64 loads;
  u64 rejects;
  u64 queries;
  u32 helpers_mask; /* enabled helper categories (parsed from helpers=) */
};

extern struct boom_state boom_state;

#endif

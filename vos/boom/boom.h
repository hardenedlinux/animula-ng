/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ANIMULA_BOOM_H
#define ANIMULA_BOOM_H

#include "../../core/an.h"
#include "boom_pool.h"
#include <linux/atomic.h>
#include <linux/mutex.h>
#include <linux/rcupdate.h>

struct boom_slot
{
  an_prog prog;
  an_vm vm;
  u64 generation;
  an_status init_status;
  an_obj init_result;
  char init_error[128];
};

struct boom_state
{
  struct mutex lock; /* serialises load/swap/unload and boom_pool */
  boom_pool pool;
  void *region;
  struct boom_slot __rcu *active;
  u64 generation;
  an_status last_status;
  an_obj last_result;
  char last_error[128];
  u64 loads;
  u64 swaps;
  u64 rejects;
  atomic64_t queries;
  u32 helpers_mask; /* enabled helper categories (parsed from helpers=) */
};

extern struct boom_state boom_state;

#endif

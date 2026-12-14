/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ANIMULA_BOOM_H
#define ANIMULA_BOOM_H

#include "../../core/an.h"
#include "boom_pool.h"
#include "boom_react.h"
#include <linux/atomic.h>
#include <linux/mutex.h>
#include <linux/rcupdate.h>

struct boom_model_slot
{
  an_model_info info;
  void *model_mem; /* vmalloc backing store for info.model */
  void
    *scratch; /* persistent tensor scratch arena, guarded by boom_state.lock */
  u64 generation;
  u32 pkg_bytes;
};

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
  struct mutex lock; /* serialises load/swap/unload, events, and boom_pool */
  boom_pool pool;
  void *region;
  struct boom_slot __rcu *active;
  struct boom_model_slot __rcu *model;
  an_csexp *event_sexp; /* vzalloc workspace, guarded by lock */
  an_react event_react; /* scratch react buffer, guarded by lock */
  u64 generation;
  u64 model_generation;
  an_status last_status;
  an_obj last_result;
  char last_error[128];
  u64 loads;
  u64 swaps;
  u64 rejects;
  u64 model_loads;
  u64 model_swaps;
  u64 model_rejects;
  atomic64_t queries;
  atomic64_t events;
  u32 helpers_mask; /* enabled helper categories (parsed from helpers=) */
  u8 dev_model_pk[AN_MODEL_PK_BYTES];
  bool has_dev_model_pk;
};

extern struct boom_state boom_state;

#endif

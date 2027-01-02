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

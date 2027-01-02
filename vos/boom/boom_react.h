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
 * Kernel-tier event assessment ABI exported by animula_boom.ko for VED.
 */
#ifndef ANIMULA_BOOM_REACT_H
#define ANIMULA_BOOM_REACT_H

#include <linux/types.h>

#define BOOM_REACT_ABI 1u
#define BOOM_REACT_MAX_ACTS 32u
#define BOOM_REACT_STR_CAP 256u

#define BOOM_REACT_ARG_NONE 0u
#define BOOM_REACT_ARG_INT 1u
#define BOOM_REACT_ARG_STR 2u

enum boom_react_op
{
  BOOM_REACT_ALLOW = 1,
  BOOM_REACT_LOG,
  BOOM_REACT_ALERT,
  BOOM_REACT_RATE_LIMIT,
  BOOM_REACT_KILL,
  BOOM_REACT_BLOCK,
  BOOM_REACT_ISOLATE,
  BOOM_REACT_QUARANTINE
};

struct boom_react_act
{
  u16 op;
  u16 flags; /* bits 0..1: arg[0] kind, bits 2..3: arg[1] kind */
  u32 arg[2];
};

struct boom_react
{
  u32 version;
  u16 n_acts;
  u16 flags;
  u16 str_used;
  u16 pad;
  struct boom_react_act act[BOOM_REACT_MAX_ACTS];
  char strbuf[BOOM_REACT_STR_CAP];
};

/*
 * Assess a system-state (or pre-computed verdict) S-expression through the
 * active SBM model + signed Scheme policy, producing a bounded batch react.
 *
 * Context: process context only, may sleep (serialized internally by mutex).
 * Never call from atomic or interrupt context (-EWOULDBLOCK).
 */
int boom_react_assess (const u8 *prompt, u32 len, struct boom_react *out);

/* Render a validated boom_react into canonical S-expression text. */
int boom_react_render (const struct boom_react *r, char *buf, u32 cap);

#endif /* ANIMULA_BOOM_REACT_H */

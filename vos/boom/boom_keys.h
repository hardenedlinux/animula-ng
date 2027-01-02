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
 * Compile-time built-in trusted public keys for animula-boom lef signature
 * verification (SPHINCS+-BLAKE2s-128s), modeled after kernel module signing
 * keys: baked into the module image so they cannot be altered at run time.
 *
 * To embed trusted keys at build time, generate a header with
 *   tools/animula-sign pubkey-c <key.pub> > vos/boom/boom_keys_local.h
 * and build with:
 *   make kmod BOOM_KEYS=boom_keys_local.h
 */
#ifndef ANIMULA_BOOM_KEYS_H
#define ANIMULA_BOOM_KEYS_H

#include "../../core/an.h"

#ifdef BOOM_KEYS_INCLUDE
#include BOOM_KEYS_INCLUDE
#else
static const an_pubkey boom_trusted_keys[1] = {{{0}, {0}}};
#define BOOM_TRUSTED_KEY_COUNT 0u
#endif

#ifdef BOOM_MODEL_KEYS_INCLUDE
#include BOOM_MODEL_KEYS_INCLUDE
#else
static const uint8_t boom_model_trusted_keys[1][AN_MODEL_PK_BYTES] = {{0}};
#define BOOM_MODEL_TRUSTED_KEY_COUNT 0u
#endif

#endif /* ANIMULA_BOOM_KEYS_H */

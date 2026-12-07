/* SPDX-License-Identifier: GPL-2.0-or-later */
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

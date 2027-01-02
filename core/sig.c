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
 * Stateless hash-based signature verification: SPHINCS+-BLAKE2s-128s.
 *
 * Pure hash-based construction (FIPS 205 / SPHINCS+ 128s-simple parameter
 * set: n=16, h=63, d=7, hp=9, a=12, k=14, w=16, len=35) instantiated with
 * BLAKE2s-256 from sonicboom-lite so the kernel module, userland tools, and
 * Cortex-M MCUs share one fast 32-bit hash primitive with no number-theoretic
 * or lattice assumptions.
 *
 * Pre-hash mode: M_hash = BLAKE2s-256(key="an-lef-sig-v1-m", msg) so signing
 * and verification need no streaming state and zero heap allocation.
 */
#include "an_internal.h"
#include "blake2s.h"

#define SPX_N 16u
#define SPX_D 7u
#define SPX_HP 9u
#define SPX_A 12u
#define SPX_K 14u
#define SPX_W 16u
#define SPX_LEN1 32u
#define SPX_LEN2 3u
#define SPX_LEN (SPX_LEN1 + SPX_LEN2) /* 35 */
#define SPX_ADRS_LEN 32u
#define SPX_FORS_BYTES (SPX_K * (1u + SPX_A) * SPX_N)   /* 2912 */
#define SPX_WOTS_BYTES (SPX_LEN * SPX_N)                /* 560 */
#define SPX_LAYER_BYTES ((SPX_LEN + SPX_HP) * SPX_N)    /* 704 */
#define SPX_DIGEST_BYTES 30u                            /* 21 + 7 + 2 */
#define SPX_TREE_MASK ((uint64_t)0x003FFFFFFFFFFFFFULL) /* 54 bits */
#define SPX_LEAF_MASK 0x1FFu                            /* 9 bits */

enum
{
  ADRS_WOTS_HASH = 0u,
  ADRS_WOTS_PK = 1u,
  ADRS_TREE = 2u,
  ADRS_FORS_TREE = 3u,
  ADRS_FORS_ROOTS = 4u
};

static const uint8_t KEY_ID_DOMAIN[15]
  = {'a', 'n', '-', 'l', 'e', 'f', '-', 'k', 'e', 'y', 'i', 'd', '-', 'v', '1'};
static const uint8_t MSG_DOMAIN[15]
  = {'a', 'n', '-', 'l', 'e', 'f', '-', 's', 'i', 'g', '-', 'v', '1', '-', 'm'};
static const uint8_t HMSG_DOMAIN[14]
  = {'a', 'n', '-', 's', 'p', 'x', '-', 'h', 'm', 's', 'g', '-', 'v', '1'};

static void put_be32 (uint8_t *dst, uint32_t v)
{
  dst[0] = (uint8_t)(v >> 24);
  dst[1] = (uint8_t)(v >> 16);
  dst[2] = (uint8_t)(v >> 8);
  dst[3] = (uint8_t)v;
}

static void put_be64 (uint8_t *dst, uint64_t v)
{
  put_be32 (dst, (uint32_t)(v >> 32));
  put_be32 (dst + 4u, (uint32_t)v);
}

static void adrs_set_layer (uint8_t adrs[SPX_ADRS_LEN], uint32_t layer)
{
  put_be32 (adrs, layer);
}

static void adrs_set_tree (uint8_t adrs[SPX_ADRS_LEN], uint64_t tree)
{
  put_be32 (adrs + 4u, 0u);
  put_be64 (adrs + 8u, tree);
}

static void adrs_set_type (uint8_t adrs[SPX_ADRS_LEN], uint32_t type)
{
  put_be32 (adrs + 16u, type);
  an_memset (adrs + 20u, 0, 12u);
}

static void adrs_set_kp (uint8_t adrs[SPX_ADRS_LEN], uint32_t kp)
{
  put_be32 (adrs + 20u, kp);
}

static void adrs_set_word6 (uint8_t adrs[SPX_ADRS_LEN], uint32_t v)
{
  put_be32 (adrs + 24u, v);
}

static void adrs_set_word7 (uint8_t adrs[SPX_ADRS_LEN], uint32_t v)
{
  put_be32 (adrs + 28u, v);
}

/* Single-block tweaked hash F(PK.seed, ADRS, in) -> out (16 bytes). */
static void thash1 (uint8_t out[SPX_N], const uint8_t pk_seed[SPX_N],
                    const uint8_t adrs[SPX_ADRS_LEN], const uint8_t in[SPX_N])
{
  uint8_t buf[SPX_ADRS_LEN + SPX_N];
  an_memcpy (buf, adrs, SPX_ADRS_LEN);
  an_memcpy (buf + SPX_ADRS_LEN, in, SPX_N);
  (void)sbl_blake2s (out, SPX_N, pk_seed, SPX_N, buf, sizeof (buf));
}

/* Two-block tweaked hash H(PK.seed, ADRS, left || right) -> out (16 bytes). */
static void thash2 (uint8_t out[SPX_N], const uint8_t pk_seed[SPX_N],
                    const uint8_t adrs[SPX_ADRS_LEN], const uint8_t left[SPX_N],
                    const uint8_t right[SPX_N])
{
  uint8_t buf[SPX_ADRS_LEN + 2u * SPX_N];
  an_memcpy (buf, adrs, SPX_ADRS_LEN);
  an_memcpy (buf + SPX_ADRS_LEN, left, SPX_N);
  an_memcpy (buf + SPX_ADRS_LEN + SPX_N, right, SPX_N);
  (void)sbl_blake2s (out, SPX_N, pk_seed, SPX_N, buf, sizeof (buf));
}

/* Extract the i-th 12-bit FORS index (0 <= i < 14) from md[0..20]. */
static uint32_t fors_index (const uint8_t md[21], uint32_t i)
{
  uint32_t g = (i >> 1) * 3u;
  if ((i & 1u) == 0u)
    return (((uint32_t)md[g] << 4) | ((uint32_t)md[g + 1u] >> 4)) & 0xFFFu;
  return ((((uint32_t)md[g + 1u] & 0x0Fu) << 8) | (uint32_t)md[g + 2u])
         & 0xFFFu;
}

/* Recover the 16-byte FORS public key from the FORS signature. */
static void fors_pk_from_sig (uint8_t pk_out[SPX_N],
                              const uint8_t sig[SPX_FORS_BYTES],
                              const uint8_t md[21],
                              const uint8_t pk_seed[SPX_N],
                              uint8_t adrs[SPX_ADRS_LEN], uint32_t kp)
{
  uint8_t roots[SPX_ADRS_LEN + SPX_K * SPX_N];
  uint32_t i;

  an_memset (roots, 0, sizeof (roots));
  adrs_set_type (adrs, ADRS_FORS_TREE);
  adrs_set_kp (adrs, kp);

  /*@ loop variant SPX_K - i; */
  for (i = 0u; i < SPX_K; i++)
  {
    uint32_t off = i * (1u + SPX_A) * SPX_N;
    uint32_t idx = fors_index (md, i);
    uint32_t tidx = (i << SPX_A) + idx;
    uint8_t node[SPX_N];
    uint32_t h;

    adrs_set_word6 (adrs, 0u);
    adrs_set_word7 (adrs, tidx);
    thash1 (node, pk_seed, adrs, sig + off);

    /*@ loop variant SPX_A - h; */
    for (h = 0u; h < SPX_A; h++)
    {
      const uint8_t *auth = sig + off + (1u + h) * SPX_N;
      uint32_t right_child = tidx & 1u;
      tidx >>= 1;
      adrs_set_word6 (adrs, h + 1u);
      adrs_set_word7 (adrs, tidx);
      if (right_child == 0u)
        thash2 (node, pk_seed, adrs, node, auth);
      else
        thash2 (node, pk_seed, adrs, auth, node);
    }
    an_memcpy (roots + SPX_ADRS_LEN + i * SPX_N, node, SPX_N);
  }

  adrs_set_type (adrs, ADRS_FORS_ROOTS);
  adrs_set_kp (adrs, kp);
  an_memcpy (roots, adrs, SPX_ADRS_LEN);
  (void)sbl_blake2s (pk_out, SPX_N, pk_seed, SPX_N, roots, sizeof (roots));
}

/* Recover the 16-byte WOTS+ public key from a WOTS+ signature over msg. */
static void wots_pk_from_sig (uint8_t pk_out[SPX_N],
                              const uint8_t sig[SPX_WOTS_BYTES],
                              const uint8_t msg[SPX_N],
                              const uint8_t pk_seed[SPX_N],
                              uint8_t adrs[SPX_ADRS_LEN], uint32_t kp)
{
  uint8_t digits[SPX_LEN];
  uint8_t buf[SPX_ADRS_LEN + SPX_LEN * SPX_N];
  uint32_t i, csum = 0u;

  an_memset (buf, 0, sizeof (buf));
  /*@ loop variant SPX_N - i; */
  for (i = 0u; i < SPX_N; i++)
  {
    uint8_t hi = (uint8_t)(msg[i] >> 4);
    uint8_t lo = (uint8_t)(msg[i] & 0x0Fu);
    digits[2u * i] = hi;
    digits[2u * i + 1u] = lo;
    csum += (SPX_W - 1u - (uint32_t)hi) + (SPX_W - 1u - (uint32_t)lo);
  }
  digits[SPX_LEN1] = (uint8_t)((csum >> 8) & 0x0Fu);
  digits[SPX_LEN1 + 1u] = (uint8_t)((csum >> 4) & 0x0Fu);
  digits[SPX_LEN1 + 2u] = (uint8_t)(csum & 0x0Fu);

  adrs_set_type (adrs, ADRS_WOTS_HASH);
  adrs_set_kp (adrs, kp);

  /*@ loop variant SPX_LEN - i; */
  for (i = 0u; i < SPX_LEN; i++)
  {
    uint8_t cur[SPX_N];
    uint32_t s, start = digits[i];

    an_memcpy (cur, sig + i * SPX_N, SPX_N);
    adrs_set_word6 (adrs, i);
    /*@ loop variant (SPX_W - 1u) - s; */
    for (s = start; s < SPX_W - 1u; s++)
    {
      adrs_set_word7 (adrs, s);
      thash1 (cur, pk_seed, adrs, cur);
    }
    an_memcpy (buf + SPX_ADRS_LEN + i * SPX_N, cur, SPX_N);
  }

  adrs_set_type (adrs, ADRS_WOTS_PK);
  adrs_set_kp (adrs, kp);
  an_memcpy (buf, adrs, SPX_ADRS_LEN);
  (void)sbl_blake2s (pk_out, SPX_N, pk_seed, SPX_N, buf, sizeof (buf));
}

void an_sig_key_id (const uint8_t pk[AN_SIG_PK_BYTES],
                    uint8_t out[AN_SIG_KEYID_BYTES])
{
  (void)sbl_blake2s (out, AN_SIG_KEYID_BYTES, KEY_ID_DOMAIN,
                     sizeof (KEY_ID_DOMAIN), pk, AN_SIG_PK_BYTES);
}

bool an_sig_verify (const uint8_t *msg, uint32_t msg_len,
                    const uint8_t sig[AN_SIG_BYTES],
                    const uint8_t pk[AN_SIG_PK_BYTES])
{
  const uint8_t *pk_seed = pk;
  const uint8_t *pk_root = pk + SPX_N;
  uint8_t mhash[32];
  uint8_t hmsg_in[SPX_N + SPX_N + SPX_N + 32u];
  uint8_t digest[SPX_DIGEST_BYTES];
  uint8_t adrs[SPX_ADRS_LEN];
  uint8_t root[SPX_N];
  uint64_t idx_tree = 0u;
  uint32_t idx_leaf, layer, i;
  uint8_t diff = 0u;

  if ((msg == NULL && msg_len > 0u) || sig == NULL || pk == NULL)
    return false;

  an_memset (mhash, 0, sizeof (mhash));
  an_memset (digest, 0, sizeof (digest));
  an_memset (adrs, 0, sizeof (adrs));

  /* 1. Pre-hash the message, then derive FORS + hypertree indices. */
  (void)sbl_blake2s (mhash, sizeof (mhash), MSG_DOMAIN, sizeof (MSG_DOMAIN),
                     msg, msg_len);
  an_memcpy (hmsg_in, sig, SPX_N); /* R */
  an_memcpy (hmsg_in + SPX_N, pk_seed, SPX_N);
  an_memcpy (hmsg_in + 2u * SPX_N, pk_root, SPX_N);
  an_memcpy (hmsg_in + 3u * SPX_N, mhash, sizeof (mhash));
  (void)sbl_blake2s (digest, sizeof (digest), HMSG_DOMAIN, sizeof (HMSG_DOMAIN),
                     hmsg_in, sizeof (hmsg_in));

  /* digest[0..20] = md; digest[21..27] = idx_tree (54 bits);
   * digest[28..29] = idx_leaf (9 bits). */
  /*@ loop variant 7 - i; */
  for (i = 0u; i < 7u; i++)
    idx_tree = (idx_tree << 8) | (uint64_t)digest[21u + i];
  idx_tree &= SPX_TREE_MASK;
  idx_leaf
    = (((uint32_t)digest[28] << 8) | (uint32_t)digest[29]) & SPX_LEAF_MASK;

  /* 2. Recover FORS root. */
  adrs_set_layer (adrs, 0u);
  adrs_set_tree (adrs, idx_tree);
  fors_pk_from_sig (root, sig + SPX_N, digest, pk_seed, adrs, idx_leaf);

  /* 3. Walk the 7-layer hypertree up to PK.root. */
  /*@ loop variant SPX_D - layer; */
  for (layer = 0u; layer < SPX_D; layer++)
  {
    uint32_t loff = SPX_N + SPX_FORS_BYTES + layer * SPX_LAYER_BYTES;
    const uint8_t *lsig = sig + loff;
    uint8_t node[SPX_N];
    uint32_t tidx = idx_leaf, h;

    adrs_set_layer (adrs, layer);
    adrs_set_tree (adrs, idx_tree);
    wots_pk_from_sig (node, lsig, root, pk_seed, adrs, idx_leaf);

    adrs_set_type (adrs, ADRS_TREE);
    /*@ loop variant SPX_HP - h; */
    for (h = 0u; h < SPX_HP; h++)
    {
      const uint8_t *auth = lsig + SPX_WOTS_BYTES + h * SPX_N;
      uint32_t right_child = tidx & 1u;
      tidx >>= 1;
      adrs_set_word6 (adrs, h + 1u);
      adrs_set_word7 (adrs, tidx);
      if (right_child == 0u)
        thash2 (node, pk_seed, adrs, node, auth);
      else
        thash2 (node, pk_seed, adrs, auth, node);
    }
    an_memcpy (root, node, SPX_N);
    idx_leaf = (uint32_t)(idx_tree & SPX_LEAF_MASK);
    idx_tree >>= SPX_HP;
  }

  /* 4. Constant-time comparison against PK.root. */
  /*@ loop variant SPX_N - i; */
  for (i = 0u; i < SPX_N; i++)
    diff |= (uint8_t)(root[i] ^ pk_root[i]);
  return diff == 0u;
}

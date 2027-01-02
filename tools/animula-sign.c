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
 * animula-sign: offline SPHINCS+-BLAKE2s-128s key generator, C trusted-key
 * header emitter (for animula-boom compile-time built-in keys), and .lef
 * signer / verifier.
 *
 * Usage:
 *   animula-sign keygen <sk-file> <pk-file> [--seed=<96-hex>]
 *   animula-sign pubkey-c <pk-file> [<pk-file2> ...]
 *   animula-sign sign <sk-file> <in.lef> <out.lef>
 *   animula-sign verify <pk-file> <in.lef>
 */
#include "../core/an.h"
#include "blake2s.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SPX_N 16u
#define SPX_D 7u
#define SPX_HP 9u
#define SPX_HP_LEAVES (1u << SPX_HP) /* 512 */
#define SPX_A 12u
#define SPX_A_LEAVES (1u << SPX_A) /* 4096 */
#define SPX_K 14u
#define SPX_W 16u
#define SPX_LEN1 32u
#define SPX_LEN2 3u
#define SPX_LEN (SPX_LEN1 + SPX_LEN2)
#define SPX_ADRS_LEN 32u
#define SPX_SK_BYTES (4u * SPX_N) /* 64 */
#define SPX_FORS_BYTES (SPX_K * (1u + SPX_A) * SPX_N)
#define SPX_WOTS_BYTES (SPX_LEN * SPX_N)
#define SPX_LAYER_BYTES ((SPX_LEN + SPX_HP) * SPX_N)
#define SPX_DIGEST_BYTES 30u
#define SPX_TREE_MASK ((uint64_t)0x003FFFFFFFFFFFFFULL)
#define SPX_LEAF_MASK 0x1FFu

enum
{
  ADRS_WOTS_HASH = 0u,
  ADRS_WOTS_PK = 1u,
  ADRS_TREE = 2u,
  ADRS_FORS_TREE = 3u,
  ADRS_FORS_ROOTS = 4u,
  ADRS_WOTS_PRF = 5u,
  ADRS_FORS_PRF = 6u
};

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
  memset (adrs + 20u, 0, 12u);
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

static void thash1 (uint8_t out[SPX_N], const uint8_t pk_seed[SPX_N],
                    const uint8_t adrs[SPX_ADRS_LEN], const uint8_t in[SPX_N])
{
  uint8_t buf[SPX_ADRS_LEN + SPX_N];
  memcpy (buf, adrs, SPX_ADRS_LEN);
  memcpy (buf + SPX_ADRS_LEN, in, SPX_N);
  (void)sbl_blake2s (out, SPX_N, pk_seed, SPX_N, buf, sizeof (buf));
}

static void thash2 (uint8_t out[SPX_N], const uint8_t pk_seed[SPX_N],
                    const uint8_t adrs[SPX_ADRS_LEN], const uint8_t left[SPX_N],
                    const uint8_t right[SPX_N])
{
  uint8_t buf[SPX_ADRS_LEN + 2u * SPX_N];
  memcpy (buf, adrs, SPX_ADRS_LEN);
  memcpy (buf + SPX_ADRS_LEN, left, SPX_N);
  memcpy (buf + SPX_ADRS_LEN + SPX_N, right, SPX_N);
  (void)sbl_blake2s (out, SPX_N, pk_seed, SPX_N, buf, sizeof (buf));
}

static void prf_addr (uint8_t out[SPX_N], const uint8_t sk_seed[SPX_N],
                      const uint8_t pk_seed[SPX_N],
                      const uint8_t adrs[SPX_ADRS_LEN])
{
  uint8_t key[2u * SPX_N];
  memcpy (key, sk_seed, SPX_N);
  memcpy (key + SPX_N, pk_seed, SPX_N);
  (void)sbl_blake2s (out, SPX_N, key, sizeof (key), adrs, SPX_ADRS_LEN);
}

static uint32_t fors_index (const uint8_t md[21], uint32_t i)
{
  uint32_t g = (i >> 1) * 3u;
  if ((i & 1u) == 0u)
    return (((uint32_t)md[g] << 4) | ((uint32_t)md[g + 1u] >> 4)) & 0xFFFu;
  return ((((uint32_t)md[g + 1u] & 0x0Fu) << 8) | (uint32_t)md[g + 2u])
         & 0xFFFu;
}

static void wots_digits (const uint8_t msg[SPX_N], uint8_t digits[SPX_LEN])
{
  uint32_t i, csum = 0u;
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
}

static void wots_gen_pk (uint8_t pk_out[SPX_N], const uint8_t sk_seed[SPX_N],
                         const uint8_t pk_seed[SPX_N], uint32_t layer,
                         uint64_t tree, uint32_t kp)
{
  uint8_t adrs[SPX_ADRS_LEN];
  uint8_t buf[SPX_ADRS_LEN + SPX_LEN * SPX_N];
  uint32_t i, s;

  memset (adrs, 0, sizeof (adrs));
  adrs_set_layer (adrs, layer);
  adrs_set_tree (adrs, tree);

  for (i = 0u; i < SPX_LEN; i++)
  {
    uint8_t cur[SPX_N];
    adrs_set_type (adrs, ADRS_WOTS_PRF);
    adrs_set_kp (adrs, kp);
    adrs_set_word6 (adrs, i);
    adrs_set_word7 (adrs, 0u);
    prf_addr (cur, sk_seed, pk_seed, adrs);

    adrs_set_type (adrs, ADRS_WOTS_HASH);
    adrs_set_kp (adrs, kp);
    adrs_set_word6 (adrs, i);
    for (s = 0u; s < SPX_W - 1u; s++)
    {
      adrs_set_word7 (adrs, s);
      thash1 (cur, pk_seed, adrs, cur);
    }
    memcpy (buf + SPX_ADRS_LEN + i * SPX_N, cur, SPX_N);
  }
  adrs_set_type (adrs, ADRS_WOTS_PK);
  adrs_set_kp (adrs, kp);
  memcpy (buf, adrs, SPX_ADRS_LEN);
  (void)sbl_blake2s (pk_out, SPX_N, pk_seed, SPX_N, buf, sizeof (buf));
}

static void wots_sign (uint8_t sig_out[SPX_WOTS_BYTES],
                       const uint8_t msg[SPX_N], const uint8_t sk_seed[SPX_N],
                       const uint8_t pk_seed[SPX_N], uint32_t layer,
                       uint64_t tree, uint32_t kp)
{
  uint8_t digits[SPX_LEN];
  uint8_t adrs[SPX_ADRS_LEN];
  uint32_t i, s;

  wots_digits (msg, digits);
  memset (adrs, 0, sizeof (adrs));
  adrs_set_layer (adrs, layer);
  adrs_set_tree (adrs, tree);

  for (i = 0u; i < SPX_LEN; i++)
  {
    uint8_t cur[SPX_N];
    adrs_set_type (adrs, ADRS_WOTS_PRF);
    adrs_set_kp (adrs, kp);
    adrs_set_word6 (adrs, i);
    adrs_set_word7 (adrs, 0u);
    prf_addr (cur, sk_seed, pk_seed, adrs);

    adrs_set_type (adrs, ADRS_WOTS_HASH);
    adrs_set_kp (adrs, kp);
    adrs_set_word6 (adrs, i);
    for (s = 0u; s < digits[i]; s++)
    {
      adrs_set_word7 (adrs, s);
      thash1 (cur, pk_seed, adrs, cur);
    }
    memcpy (sig_out + i * SPX_N, cur, SPX_N);
  }
}

/* Compute an HP=9 Merkle tree root over 512 WOTS+ leaves; if auth_out != NULL,
 * record the 9-node authentication path for leaf idx_leaf. */
static void xmms_root_and_auth (uint8_t root_out[SPX_N], uint8_t *auth_out,
                                const uint8_t sk_seed[SPX_N],
                                const uint8_t pk_seed[SPX_N], uint32_t layer,
                                uint64_t tree, uint32_t idx_leaf)
{
  uint8_t nodes[SPX_HP_LEAVES * SPX_N];
  uint8_t adrs[SPX_ADRS_LEN];
  uint32_t i, h, level_n = SPX_HP_LEAVES;

  for (i = 0u; i < SPX_HP_LEAVES; i++)
    wots_gen_pk (nodes + i * SPX_N, sk_seed, pk_seed, layer, tree, i);

  memset (adrs, 0, sizeof (adrs));
  adrs_set_layer (adrs, layer);
  adrs_set_tree (adrs, tree);
  adrs_set_type (adrs, ADRS_TREE);

  for (h = 0u; h < SPX_HP; h++)
  {
    uint32_t sib = (idx_leaf >> h) ^ 1u;
    if (auth_out != NULL)
      memcpy (auth_out + h * SPX_N, nodes + sib * SPX_N, SPX_N);
    level_n >>= 1;
    adrs_set_word6 (adrs, h + 1u);
    for (i = 0u; i < level_n; i++)
    {
      adrs_set_word7 (adrs, i);
      thash2 (nodes + i * SPX_N, pk_seed, adrs, nodes + (2u * i) * SPX_N,
              nodes + (2u * i + 1u) * SPX_N);
    }
  }
  memcpy (root_out, nodes, SPX_N);
}

static void fors_sign (uint8_t sig_out[SPX_FORS_BYTES], uint8_t pk_out[SPX_N],
                       const uint8_t md[21], const uint8_t sk_seed[SPX_N],
                       const uint8_t pk_seed[SPX_N], uint64_t tree, uint32_t kp)
{
  uint8_t *nodes = (uint8_t *)malloc (SPX_A_LEAVES * SPX_N);
  uint8_t adrs[SPX_ADRS_LEN];
  uint8_t roots[SPX_ADRS_LEN + SPX_K * SPX_N];
  uint32_t i;

  if (!nodes)
  {
    fprintf (stderr, "out of memory\n");
    exit (1);
  }
  memset (adrs, 0, sizeof (adrs));
  adrs_set_layer (adrs, 0u);
  adrs_set_tree (adrs, tree);

  for (i = 0u; i < SPX_K; i++)
  {
    uint32_t off = i * (1u + SPX_A) * SPX_N;
    uint32_t idx = fors_index (md, i);
    uint32_t j, h, level_n = SPX_A_LEAVES;

    for (j = 0u; j < SPX_A_LEAVES; j++)
    {
      uint32_t tidx = (i << SPX_A) + j;
      uint8_t sk_val[SPX_N];

      adrs_set_type (adrs, ADRS_FORS_PRF);
      adrs_set_kp (adrs, kp);
      adrs_set_word6 (adrs, 0u);
      adrs_set_word7 (adrs, tidx);
      prf_addr (sk_val, sk_seed, pk_seed, adrs);
      if (j == idx)
        memcpy (sig_out + off, sk_val, SPX_N);

      adrs_set_type (adrs, ADRS_FORS_TREE);
      adrs_set_kp (adrs, kp);
      adrs_set_word6 (adrs, 0u);
      adrs_set_word7 (adrs, tidx);
      thash1 (nodes + j * SPX_N, pk_seed, adrs, sk_val);
    }

    adrs_set_type (adrs, ADRS_FORS_TREE);
    adrs_set_kp (adrs, kp);
    for (h = 0u; h < SPX_A; h++)
    {
      uint32_t sib = (idx >> h) ^ 1u;
      memcpy (sig_out + off + (1u + h) * SPX_N, nodes + sib * SPX_N, SPX_N);
      level_n >>= 1;
      adrs_set_word6 (adrs, h + 1u);
      for (j = 0u; j < level_n; j++)
      {
        uint32_t tidx = (i << (SPX_A - h - 1u)) + j;
        adrs_set_word7 (adrs, tidx);
        thash2 (nodes + j * SPX_N, pk_seed, adrs, nodes + (2u * j) * SPX_N,
                nodes + (2u * j + 1u) * SPX_N);
      }
    }
    memcpy (roots + SPX_ADRS_LEN + i * SPX_N, nodes, SPX_N);
  }
  free (nodes);

  adrs_set_type (adrs, ADRS_FORS_ROOTS);
  adrs_set_kp (adrs, kp);
  memcpy (roots, adrs, SPX_ADRS_LEN);
  (void)sbl_blake2s (pk_out, SPX_N, pk_seed, SPX_N, roots, sizeof (roots));
}

static void spx_sign (uint8_t sig_out[AN_SIG_BYTES], const uint8_t *msg,
                      uint32_t msg_len, const uint8_t sk[SPX_SK_BYTES])
{
  const uint8_t *sk_seed = sk;
  const uint8_t *sk_prf = sk + SPX_N;
  const uint8_t *pk_seed = sk + 2u * SPX_N;
  const uint8_t *pk_root = sk + 3u * SPX_N;
  uint8_t mhash[32];
  uint8_t prf_in[SPX_N + 32u];
  uint8_t hmsg_in[3u * SPX_N + 32u];
  uint8_t digest[SPX_DIGEST_BYTES];
  uint8_t root[SPX_N];
  uint64_t idx_tree = 0u;
  uint32_t idx_leaf, layer, i;

  (void)sbl_blake2s (mhash, sizeof (mhash), MSG_DOMAIN, sizeof (MSG_DOMAIN),
                     msg, msg_len);
  /* Deterministic randomizer R = BLAKE2s(16, key=SK.prf, PK.seed || M_hash). */
  memcpy (prf_in, pk_seed, SPX_N);
  memcpy (prf_in + SPX_N, mhash, sizeof (mhash));
  (void)sbl_blake2s (sig_out, SPX_N, sk_prf, SPX_N, prf_in, sizeof (prf_in));

  memcpy (hmsg_in, sig_out, SPX_N);
  memcpy (hmsg_in + SPX_N, pk_seed, SPX_N);
  memcpy (hmsg_in + 2u * SPX_N, pk_root, SPX_N);
  memcpy (hmsg_in + 3u * SPX_N, mhash, sizeof (mhash));
  (void)sbl_blake2s (digest, sizeof (digest), HMSG_DOMAIN, sizeof (HMSG_DOMAIN),
                     hmsg_in, sizeof (hmsg_in));

  for (i = 0u; i < 7u; i++)
    idx_tree = (idx_tree << 8) | (uint64_t)digest[21u + i];
  idx_tree &= SPX_TREE_MASK;
  idx_leaf
    = (((uint32_t)digest[28] << 8) | (uint32_t)digest[29]) & SPX_LEAF_MASK;

  fors_sign (sig_out + SPX_N, root, digest, sk_seed, pk_seed, idx_tree,
             idx_leaf);

  for (layer = 0u; layer < SPX_D; layer++)
  {
    uint32_t loff = SPX_N + SPX_FORS_BYTES + layer * SPX_LAYER_BYTES;
    uint8_t *lsig = sig_out + loff;
    wots_sign (lsig, root, sk_seed, pk_seed, layer, idx_tree, idx_leaf);
    xmms_root_and_auth (root, lsig + SPX_WOTS_BYTES, sk_seed, pk_seed, layer,
                        idx_tree, idx_leaf);
    idx_leaf = (uint32_t)(idx_tree & SPX_LEAF_MASK);
    idx_tree >>= SPX_HP;
  }
}

/* ------------------------------------------------------------ file I/O */

static int read_all (const char *path, uint8_t **out, uint32_t *out_len)
{
  FILE *f = fopen (path, "rb");
  long sz;
  uint8_t *buf;
  if (!f)
    return -1;
  if (fseek (f, 0, SEEK_END) != 0 || (sz = ftell (f)) < 0
      || (unsigned long)sz > (16UL << 20) || fseek (f, 0, SEEK_SET) != 0)
  {
    fclose (f);
    return -1;
  }
  buf = (uint8_t *)malloc (sz > 0 ? (size_t)sz : 1u);
  if (!buf)
  {
    fclose (f);
    return -1;
  }
  if (sz > 0 && fread (buf, 1, (size_t)sz, f) != (size_t)sz)
  {
    free (buf);
    fclose (f);
    return -1;
  }
  fclose (f);
  *out = buf;
  *out_len = (uint32_t)sz;
  return 0;
}

static int write_all (const char *path, const uint8_t *buf, size_t len,
                      mode_t mode)
{
  int fd = open (path, O_WRONLY | O_CREAT | O_TRUNC, mode);
  size_t off = 0;
  if (fd < 0)
    return -1;
  while (off < len)
  {
    ssize_t w = write (fd, buf + off, len - off);
    if (w <= 0)
    {
      close (fd);
      return -1;
    }
    off += (size_t)w;
  }
  return close (fd);
}

static int parse_hex (const char *s, uint8_t *out, size_t nbytes)
{
  size_t i;
  if (strlen (s) != nbytes * 2u)
    return -1;
  for (i = 0; i < nbytes; i++)
  {
    int hi, lo;
    char c0 = s[2u * i], c1 = s[2u * i + 1u];
    hi = (c0 >= '0' && c0 <= '9')   ? c0 - '0'
         : (c0 >= 'a' && c0 <= 'f') ? c0 - 'a' + 10
         : (c0 >= 'A' && c0 <= 'F') ? c0 - 'A' + 10
                                    : -1;
    lo = (c1 >= '0' && c1 <= '9')   ? c1 - '0'
         : (c1 >= 'a' && c1 <= 'f') ? c1 - 'a' + 10
         : (c1 >= 'A' && c1 <= 'F') ? c1 - 'A' + 10
                                    : -1;
    if (hi < 0 || lo < 0)
      return -1;
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return 0;
}

static int read_urandom (uint8_t *out, size_t len)
{
  int fd = open ("/dev/urandom", O_RDONLY);
  size_t off = 0;
  if (fd < 0)
    return -1;
  while (off < len)
  {
    ssize_t r = read (fd, out + off, len - off);
    if (r <= 0)
    {
      close (fd);
      return -1;
    }
    off += (size_t)r;
  }
  close (fd);
  return 0;
}

static int find_sig_off (const uint8_t *buf, uint32_t len, uint32_t *sig_off)
{
  uint32_t body, body_end, mend;
  if (len < 22u || buf[0] != 'L' || buf[1] != 'E' || buf[2] != 'F')
    return -1;
  body = an_be32 (buf + 6u) + an_be32 (buf + 10u) + an_be32 (buf + 14u)
         + an_be32 (buf + 18u);
  if (body > len - 22u)
    return -1;
  body_end = 22u + body;
  mend = body_end;
  if (body_end < len && len - body_end >= 8u && buf[body_end] == 'L'
      && buf[body_end + 1u] == 'E' && buf[body_end + 2u] == 'F'
      && buf[body_end + 3u] == 'M')
  {
    uint32_t mlen = an_be32 (buf + body_end + 4u);
    if (mlen > len - body_end - 8u)
      return -1;
    mend = body_end + 8u + mlen;
  }
  *sig_off = mend;
  return 0;
}

static int cmd_keygen (int argc, char **argv)
{
  uint8_t sk[SPX_SK_BYTES], pk[AN_SIG_PK_BYTES], kid[AN_SIG_KEYID_BYTES];
  uint32_t i;

  if (argc < 4 || argc > 5)
  {
    fprintf (
      stderr,
      "usage: animula-sign keygen <sk-file> <pk-file> [--seed=<96-hex>]\n");
    return 2;
  }
  if (argc == 5)
  {
    if (strncmp (argv[4], "--seed=", 7) != 0
        || parse_hex (argv[4] + 7, sk, 3u * SPX_N) != 0)
    {
      fprintf (stderr, "bad --seed (need 96 hex characters = 48 bytes)\n");
      return 2;
    }
  }
  else if (read_urandom (sk, 3u * SPX_N) != 0)
  {
    fprintf (stderr, "cannot read /dev/urandom\n");
    return 1;
  }

  xmms_root_and_auth (sk + 3u * SPX_N, NULL, sk, sk + 2u * SPX_N, SPX_D - 1u,
                      0u, 0u);
  memcpy (pk, sk + 2u * SPX_N, AN_SIG_PK_BYTES);
  an_sig_key_id (pk, kid);

  if (write_all (argv[2], sk, sizeof (sk), 0600) != 0)
  {
    fprintf (stderr, "cannot write %s: %s\n", argv[2], strerror (errno));
    return 1;
  }
  if (write_all (argv[3], pk, sizeof (pk), 0644) != 0)
  {
    fprintf (stderr, "cannot write %s: %s\n", argv[3], strerror (errno));
    return 1;
  }
  printf ("generated SPHINCS+-BLAKE2s-128s key_id=");
  for (i = 0u; i < AN_SIG_KEYID_BYTES; i++)
    printf ("%02x", kid[i]);
  printf ("\n");
  return 0;
}

static int cmd_pubkey_c (int argc, char **argv)
{
  int k;
  uint32_t i;
  if (argc < 3)
  {
    fprintf (stderr, "usage: animula-sign pubkey-c <pk-file> [...]\n");
    return 2;
  }
  printf ("/* SPDX-License-Identifier: GPL-2.0-or-later */\n");
  printf ("/* Generated by animula-sign pubkey-c. */\n");
  printf ("static const an_pubkey boom_trusted_keys[%d] = {\n", argc - 2);
  for (k = 2; k < argc; k++)
  {
    uint8_t *pk = NULL;
    uint32_t len = 0;
    uint8_t kid[AN_SIG_KEYID_BYTES];
    if (read_all (argv[k], &pk, &len) != 0 || len != AN_SIG_PK_BYTES)
    {
      free (pk);
      fprintf (stderr, "bad pubkey file %s (need %u bytes)\n", argv[k],
               AN_SIG_PK_BYTES);
      return 1;
    }
    an_sig_key_id (pk, kid);
    printf ("  { { ");
    for (i = 0u; i < AN_SIG_KEYID_BYTES; i++)
      printf ("0x%02xu%s", kid[i], i + 1u < AN_SIG_KEYID_BYTES ? ", " : "");
    printf (" },\n    { ");
    for (i = 0u; i < AN_SIG_PK_BYTES; i++)
    {
      printf ("0x%02xu%s", pk[i], i + 1u < AN_SIG_PK_BYTES ? ", " : "");
      if ((i & 7u) == 7u && i + 1u < AN_SIG_PK_BYTES)
        printf ("\n      ");
    }
    printf (" } },\n");
    free (pk);
  }
  printf ("};\n");
  printf ("#define BOOM_TRUSTED_KEY_COUNT %uu\n", (unsigned int)(argc - 2));
  return 0;
}

static int cmd_sign (int argc, char **argv)
{
  uint8_t *sk = NULL, *lef = NULL, *out = NULL;
  uint32_t sk_len = 0, lef_len = 0, sig_off = 0;
  uint8_t kid[AN_SIG_KEYID_BYTES];
  uint8_t *tr;

  if (argc != 5)
  {
    fprintf (stderr, "usage: animula-sign sign <sk-file> <in.lef> <out.lef>\n");
    return 2;
  }
  if (read_all (argv[2], &sk, &sk_len) != 0 || sk_len != SPX_SK_BYTES)
  {
    free (sk);
    fprintf (stderr, "bad secret key %s (need %u bytes)\n", argv[2],
             SPX_SK_BYTES);
    return 1;
  }
  if (read_all (argv[3], &lef, &lef_len) != 0
      || find_sig_off (lef, lef_len, &sig_off) != 0 || sig_off != lef_len)
  {
    free (sk);
    free (lef);
    fprintf (stderr, "input %s is not a clean unsigned lef\n", argv[3]);
    return 1;
  }

  out = (uint8_t *)malloc (lef_len + AN_SIG_TRAILER_BYTES);
  if (!out)
  {
    free (sk);
    free (lef);
    return 1;
  }
  memcpy (out, lef, lef_len);
  tr = out + lef_len;
  tr[0] = 'L';
  tr[1] = 'E';
  tr[2] = 'F';
  tr[3] = 'S';
  put_be32 (tr + 4u, AN_SIG_TRAILER_BYTES - 8u);
  tr[8] = 1u;
  tr[9] = AN_SIG_ALG_SPX_B2S_128S;
  tr[10] = 0u;
  tr[11] = 0u;
  an_sig_key_id (sk + 2u * SPX_N, kid);
  memcpy (tr + 12u, kid, AN_SIG_KEYID_BYTES);

  spx_sign (tr + AN_SIG_TRAILER_HDR, lef, lef_len, sk);

  /* Self-verify before writing. */
  if (!an_sig_verify (out, lef_len, tr + AN_SIG_TRAILER_HDR, sk + 2u * SPX_N))
  {
    fprintf (stderr, "internal error: self-verification failed\n");
    free (out);
    free (sk);
    free (lef);
    return 1;
  }

  if (write_all (argv[4], out, lef_len + AN_SIG_TRAILER_BYTES, 0644) != 0)
  {
    fprintf (stderr, "cannot write %s: %s\n", argv[4], strerror (errno));
    free (out);
    free (sk);
    free (lef);
    return 1;
  }
  free (out);
  free (sk);
  free (lef);
  return 0;
}

static int cmd_verify (int argc, char **argv)
{
  uint8_t *pk = NULL, *lef = NULL;
  uint32_t pk_len = 0, lef_len = 0, sig_off = 0;
  uint8_t kid[AN_SIG_KEYID_BYTES];

  if (argc != 4)
  {
    fprintf (stderr, "usage: animula-sign verify <pk-file> <in.lef>\n");
    return 2;
  }
  if (read_all (argv[2], &pk, &pk_len) != 0 || pk_len != AN_SIG_PK_BYTES)
  {
    free (pk);
    fprintf (stderr, "bad public key %s\n", argv[2]);
    return 1;
  }
  if (read_all (argv[3], &lef, &lef_len) != 0
      || find_sig_off (lef, lef_len, &sig_off) != 0
      || lef_len - sig_off != AN_SIG_TRAILER_BYTES
      || memcmp (lef + sig_off, "LEFS", 4) != 0
      || an_be32 (lef + sig_off + 4u) != AN_SIG_TRAILER_BYTES - 8u
      || lef[sig_off + 8u] != 1u || lef[sig_off + 9u] != AN_SIG_ALG_SPX_B2S_128S
      || lef[sig_off + 10u] != 0u || lef[sig_off + 11u] != 0u)
  {
    free (pk);
    free (lef);
    fprintf (stderr, "invalid or missing LEFS signature trailer\n");
    return 1;
  }
  an_sig_key_id (pk, kid);
  if (memcmp (lef + sig_off + 12u, kid, AN_SIG_KEYID_BYTES) != 0)
  {
    free (pk);
    free (lef);
    fprintf (stderr, "key_id mismatch\n");
    return 1;
  }
  if (!an_sig_verify (lef, sig_off, lef + sig_off + AN_SIG_TRAILER_HDR, pk))
  {
    free (pk);
    free (lef);
    fprintf (stderr, "signature verification FAILED\n");
    return 1;
  }
  free (pk);
  free (lef);
  printf ("ok\n");
  return 0;
}

int main (int argc, char **argv)
{
  if (argc < 2)
  {
    fprintf (stderr, "usage: animula-sign <keygen|pubkey-c|sign|verify> ...\n");
    return 2;
  }
  if (strcmp (argv[1], "keygen") == 0)
    return cmd_keygen (argc, argv);
  if (strcmp (argv[1], "pubkey-c") == 0)
    return cmd_pubkey_c (argc, argv);
  if (strcmp (argv[1], "sign") == 0)
    return cmd_sign (argc, argv);
  if (strcmp (argv[1], "verify") == 0)
    return cmd_verify (argc, argv);
  fprintf (stderr, "unknown subcommand '%s'\n", argv[1]);
  return 2;
}

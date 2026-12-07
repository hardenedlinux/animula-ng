/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Eva: SBLP v2 scalar reference kernels (sonicboom-lite/src/kern_scalar.c) on
 * unknown activations, weights, biases, LUTs, and verified-range parameters.
 * Proves absence of out-of-bounds access, division by zero, and signed
 * integer overflow across all Qwen2.5-0.5B fixed-point operators.
 */
#include "../../sonicboom-lite/src/kern.h"
#include "__fc_builtin.h"
#include <stddef.h>

int main (void)
{
  /* Shared small tensors exercising every loop & edge case (4-row tile + tail).
   */
  static int8_t a[2 * 32];
  static int8_t b[2 * 32];
  static int8_t out_i8[2 * 32];
  static int32_t out_i32[5];
  static int32_t gamma[32];
  static int16_t cos_t[4 * 2];
  static int16_t sin_t[4 * 2];
  static int16_t silu_lut[256];
  static int32_t exp_tab[256];
  static uint8_t w_q4[5 * 18];
  static uint8_t w_q8[5 * 36];
  static int32_t bias[5];
  static int32_t shift_tab[5];
  static uint32_t ids[4];
  static uint32_t rids[3];
  uint32_t i;

  Frama_C_make_unknown ((char *)a, sizeof (a));
  Frama_C_make_unknown ((char *)b, sizeof (b));
  Frama_C_make_unknown ((char *)cos_t, sizeof (cos_t));
  Frama_C_make_unknown ((char *)sin_t, sizeof (sin_t));
  Frama_C_make_unknown ((char *)silu_lut, sizeof (silu_lut));
  Frama_C_make_unknown ((char *)w_q4, sizeof (w_q4));
  Frama_C_make_unknown ((char *)w_q8, sizeof (w_q8));
  Frama_C_make_unknown ((char *)bias, sizeof (bias));
  Frama_C_make_unknown ((char *)ids, sizeof (ids));

  /* Parameters constrained to the exact invariants enforced by sbl_plan_verify.
   */
  for (i = 0u; i < 32u; i++)
    gamma[i] = Frama_C_int_interval (-(1 << 24), (1 << 24));
  exp_tab[0] = Frama_C_int_interval (1, 65536);
  for (i = 1u; i < 256u; i++)
    exp_tab[i] = Frama_C_int_interval (0, 65536);
  for (i = 0u; i < 5u; i++)
    shift_tab[i] = Frama_C_int_interval (0, 62);
  for (i = 0u; i < 3u; i++)
    rids[i] = Frama_C_unsigned_int_interval (0u, 4u);

  int32_t shift = Frama_C_int_interval (0, 62);
  int32_t bshift = Frama_C_int_interval (0, 24);
  int32_t eps_q16 = Frama_C_int_interval (0, 1 << 20);
  int32_t qk_shift = Frama_C_int_interval (0, 31);

  /* 1. Gather (u32, including out-of-range IDs) and transpose. */
  (void)sbl_k_gather_u32 (ids, a, 2u, 2u, 32u, out_i8);
  sbl_k_transpose (a, 2u, 32u, out_i8);

  /* 2. RMSNorm. */
  sbl_k_rmsnorm (a, gamma, shift, eps_q16, 2u, 32u, out_i8);

  /* 3. NeoX RoPE (T=2, H=2, D=4, pos_offset in [0..2]). */
  sbl_k_rope_neox (a, cos_t, sin_t, 2u, 2u, 4u,
                   Frama_C_unsigned_int_interval (0u, 2u), out_i8);

  /* 4. Fused SwiGLU. */
  sbl_k_swiglu_rq (a, b, silu_lut, shift, 64u, out_i8);

  /* 5. Causal GQA attention (T=2, Hq=2, Hkv=1, D=4). */
  sbl_k_gqa_causal_attn (a, b, a, exp_tab, 2u, 2u, 1u, 4u, qk_shift, out_i8);

  /* 6. Group-32 Q4 & Q8 matmul (M=2, N=5 exercises both 4-row block and tail).
   */
  sbl_k_q4g32_matmul_rq_scalar (a, w_q4, bias, shift_tab, shift, bshift, 2u, 5u,
                                32u, out_i8);
  sbl_k_q4g32_matmul_rq_scalar (a, w_q4, NULL, NULL, shift, bshift, 2u, 5u, 32u,
                                out_i8);
  sbl_k_q8g32_matmul_rq_scalar (a, w_q8, bias, shift_tab, shift, bshift, 2u, 5u,
                                32u, out_i8);
  sbl_k_q8g32_matmul_rq_scalar (a, w_q8, NULL, NULL, shift, bshift, 2u, 5u, 32u,
                                out_i8);

  /* 7. Final-token LM-head (full V=5 and pruned K=3). */
  sbl_k_q4g32_lmhead_i32_scalar (a, w_q4, bias, shift_tab, NULL, shift, bshift,
                                 5u, 32u, out_i32);
  sbl_k_q4g32_lmhead_i32_scalar (a, w_q4, bias, shift_tab, rids, shift, bshift,
                                 3u, 32u, out_i32);
  sbl_k_q8g32_lmhead_i32_scalar (a, w_q8, bias, shift_tab, NULL, shift, bshift,
                                 5u, 32u, out_i32);
  sbl_k_q8g32_lmhead_i32_scalar (a, w_q8, bias, shift_tab, rids, shift, bshift,
                                 3u, 32u, out_i32);
  return 0;
}

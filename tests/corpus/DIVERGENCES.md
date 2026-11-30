<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Where animula-ng intentionally differs from the old VM

`*.expected` are laco's reference outputs (old VM).  Where ng is right and
the old VM is not, `*.expected.ng` holds ng's output and the runner uses it.

| test | expression | old VM | ng | why |
|---|---|---|---|---|
| add_sub | `(- -2147483648 -2147483648)` | `0.000000e+00` | `0` | exact operands, exact result that fits: stays exact |
| rational-division | `(/ 6553 1/40)`, `(/ -6553 1/40)` | `262120.000000` | `262120` | integral result fits 32 bits |
| rational-division | `(/ -2147483648 -2147483648)` | `1.000000` | `1` | same |

Expected failures (`XFAIL-full`):
- `raise`: rejected by the verifier, the `if` arms in the handler are
  unbalanced (laco issue 1).
- `raise-cont`: `raise-continuable` is not supported, by design.

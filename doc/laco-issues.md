<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# laco issues found while bringing up animula-ng

## Fixed
- `--tier=kernel` (patch: `laco-0001-kernel-tier.patch`): leaves out the
  default definitions that use display or device I/O (`newline`, `pk`,
  `ble-*`).  Without it every lef contains a `display` call and the
  kernel-tier verifier rejects it.
- **`if` arms leaving different stack depths** (was open #1): fixed in the
  R7RS series; unused statement values are now popped, including `if`s with
  call arms.  `tests/corpus/raise.lef` recompiled with current laco passes
  the verifier and matches `tests/corpus/raise.expected`.
- **Variadic arithmetic and comparisons in legacy mode** (was open #1):
  `laco/parser.scm` now expands 0-, 1-, and 3+-argument calls to `+`, `*`,
  `-`, `/`, `=`, `<`, `>`, `<=`, `>=` into nested binary calls (and
  single-evaluation chained comparisons), matching library-mode `laco-inline`.
- **Constant-folding overflow** (was open #4): `laco/pass/delta-reduction.scm`
  guards folding with `representable-number-constant?` (signed 32-bit
  integers, signed 16-bit rationals) and `div-by-zero?`, leaving overflowing
  expressions such as `(* 2147483647 2)` unfolded for runtime handling.
- **Compile-time kernel-tier primitive and float checks** (was open #5):
  under `--tier=kernel`, `laco/sasm-opt.scm` validates emitted primitives and
  numeric literals against `core/prim_table.h`'s kernel-tier allowlist after
  dead-code and unreachable-global pruning, rejecting disallowed primitives
  (e.g. `display`, `sqrt`) and inexact floats at compile time.
- **Deterministic output layout** (was open #7): `laco/env.scm` iterates
  `top-level-for-each` and `top-level->body-list` in sorted symbol-name order
  so CPS lowering, LIR optimization, and SASM codegen (global and program
  segments) produce byte-identical `.lef` files across runs.

## Open
1. **Non-escaping closures read parent locals through the static link**
   instead of capturing them; ng keeps the parent region alive on tail calls
   into such closures.  Capturing would allow real tail calls there.
2. `set!` leaves NONE only for globals (`GLOBAL_VAR_ASSIGN` pushes, local
   and free assignment do not); tracked for a coordinated VM/LEF ABI change.
3. lef metadata trailer: laco now emits `(learn ...)` (per-object
   declarations) and `(rest ...)` (closures with rest parameters); the
   function table and max stack are not emitted yet (the verifier recomputes
   them, so that is an optimisation only).

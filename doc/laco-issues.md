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

## Open
1. **Variadic `+` with three non-constant arguments** (legacy mode only):
   fixed in library mode (`(import (scheme base))` expands n-ary `+` via
   `laco-inline`).  In legacy mode (no imports), `(+ a b c)` still emits a
   three-argument call against a binary prelude and is rejected by the
   verifier.
2. **Non-escaping closures read parent locals through the static link**
   instead of capturing them; ng keeps the parent region alive on tail calls
   into such closures.  Capturing would allow real tail calls there.
3. `set!` leaves NONE only for globals (`GLOBAL_VAR_ASSIGN` pushes, local
   and free assignment do not).
4. Constant folding of an overflowing expression (`(* 2147483647 2)`) makes
   compilation fail (`integer-obj-encode` rejects values outside 32 bits).
5. Kernel tier: laco still compiles disallowed primitives (e.g. `display`)
   under `--tier=kernel` and leaves rejection to the VM verifier instead of
   checking `core/prim_table.h`'s tier bits at compile time.
6. lef metadata trailer: laco now emits `(learn ...)` (per-object
   declarations) and `(rest ...)` (closures with rest parameters); the
   function table and max stack are not emitted yet (the verifier recomputes
   them, so that is an optimisation only).
7. **Output layout still depends on hash-table order in codegen.**
   `laco/compile.scm` now sorts globals by name for the CPS `optimize` pass,
   but `laco/codegen.scm` (`gen-sasm`, global and program segments) and
   `laco/compile.scm` (`lir-optimize`) still iterate `top-level-for-each`
   in Guile hash-table order; bad for reproducible builds and for signing.

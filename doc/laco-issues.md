<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# laco issues found while bringing up animula-ng

## Fixed (patch: `laco-0001-kernel-tier.patch`)
- `--tier=kernel`: leaves out the default definitions that use display or
  device I/O (`newline`, `pk`, `ble-*`).  Without it every lef contains a
  `display` call and the kernel-tier verifier rejects it.

## Open
1. **`if` arms leave different stack depths** when one arm has extra
   statements (each statement value stays on the stack).  The verifier
   rejects this (corpus test `raise`).  Fix: POP statement values that are
   not used; at minimum, balance the arms before the join.
2. **Variadic `+` with three non-constant arguments** compiles to a single
   binary `+` with three operands pushed; one value is stranded and the
   result is wrong (`(+ a b c)` gave `b + c`).
3. **Non-escaping closures read parent locals through the static link**
   instead of capturing them; ng keeps the parent region alive on tail calls
   into such closures.  Capturing would allow real tail calls there.
4. `set!` leaves NONE only for globals (`GLOBAL_VAR_ASSIGN` pushes, local
   and free assignment do not).
5. Constant folding of an overflowing expression (`(* 2147483647 2)`) makes
   compilation fail.
6. Kernel tier: laco should also reject primitives the kernel tier does not
   accept (use `core/prim_table.h`'s tier bits) instead of leaving it to the
   verifier.
7. lef metadata trailer: laco now writes `(learn-bytes N)`; the function
   table and max stack are not emitted yet (the verifier recomputes them,
   so that is an optimisation only).
8. **Output layout depends on unrelated tables.**  Adding entries to the
   primitive table reorders procedures in the global segment of unrelated
   programs (same behaviour, different bytes).  Probably hash-table
   iteration order; bad for reproducible builds and for signing.

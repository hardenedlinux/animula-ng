<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# animula-ng design notes (0.0.1)

## Compatibility
The only compatibility promise is the existing bytecode encoding
(`bytecode.h`, laco's assembler).  Everything else is new.  Where the old VM
had a bug, ng implements the intended semantics and the difference is
recorded (`tests/corpus/DIVERGENCES.md`), it is not reproduced.

## Values
One value = 8 bytes on every target: `t` tag (object.h numbering), `f`
flag, `x` 16-bit field, `v` 32-bit payload.  Heap references are word
indices into the VM heap, never pointers, so a value means the same on 32-
and 64-bit hosts and can always be bounds-checked.  (object.h specifies a
packed 5-byte layout; 8 bytes keeps every access aligned, which Cortex-M0
requires.  Open question for the MCU tier.)

Lists are pair chains; the bytecode `list` literal builds pairs.  Strings,
keywords, symbols and immutable bytevectors from the lef point into the lef
body; mutable ones live in the heap.

## Load pipeline (`core/verify.c`)
1. header, body copy, segment sizes; symbol table in the memory segment
2. linear decode of the global-init and program segments: every byte belongs
   to exactly one instruction; reserved encodings are rejected
3. functions: global init, main, every procedure literal, every closure
4. per function, abstract interpretation over the CFG.  State = depth above
   the activation base + chain of pending preludes.  Rules: equal state at
   every join; pops never go below the innermost pending frame; local
   references never touch a frame header; every call consumes exactly the
   arguments its prelude announced; tail preludes cannot sit inside argument
   position; primitives and primitive literals are whitelisted per tier
5. IR: one 32-bit word per bytecode instruction (op, a, b) plus a constant
   pool.  Jump targets map 1:1.  Prelude modes become CALL-* vs TCALL-*
   opcodes; no run-time state depends on them.

The verifier also computes each function's maximum stack.  The interpreter
checks `base + max_stack <= capacity` at every function entry.

## Calling convention
See `spec/isa-spec.scm` (calling-convention).  In short: a normal prelude
pushes a 2-slot header right below the arguments; any callable value is
called the same way (procedures and closures are entered, primitives 0/14
are continuations, other primitives take arg0 as their continuation); a
normal call leaves exactly one value.

Tail calls reuse the activation, with one exception: a closure whose static
link points into the current activation keeps that region alive, because
laco lets non-escaping closures read their parent's locals through the
static link instead of capturing them (corpus test `local-def-4`).  Moving
that variable into the closure environment in laco would remove the
exception.

## Builtin frames
map, for-each, apply and with-exception-handler are not C loops that
re-enter the interpreter.  They push a frame of their own kind and set the
callee's return address to `AN_PC_RESUME`; the main loop resumes them.  raise
unwinds to the nearest handler frame (escape only, no raise-continuable).
Kernel builds compile none of this; raise aborts the invocation.

## Heap
One arena from the OS layer at load time, precise non-moving mark-sweep,
first-fit free list with coalescing.  Marking uses a fixed stack and
rescans on overflow, so there is no recursion.  Allocation failure after a
collection is `AN_E_HEAP`.

## Numbers
32-bit integers, 16/16 rationals with the sign in the tag, single-precision
reals (full tier only).  Results that do not fit become inexact in the full
tier and `AN_E_OVERFLOW` in the kernel tier.  No bignum yet.

## Dispatch
Computed-goto jump table by default; `AN_DISPATCH_SWITCH` selects a switch.
Frama-C, CBMC, wasm and the kernel module use the switch (no indirect jumps
in the kernel: retpoline / IBT / objtool).

## Tiers and build switches
`AN_KERNEL` (set by boom and boom-um) removes floating point, display, I/O
and the higher-order primitives from the build; the verifier then accepts
only kernel-tier programs.  A full build can still verify and run with
`--tier=kernel`, and the kernel-tier number rules apply at run time.

## Not in 0.0.1
Signatures (sonicboom-lite brings BLAKE2s + Ed25519; reusing them is the
obvious choice), lef metadata trailer (verifier recomputes everything
today), RCU hot swap, VED/LSM event entry, helper ABI, `choose`, audit log,
s-expr reader, device/IO primitives (VOS contract to be grown from real
use), Zephyr layer.

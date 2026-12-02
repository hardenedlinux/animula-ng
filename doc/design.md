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

Lists are pair chains; the bytecode `list` literal builds pairs.  The
`vector` literal takes its elements from the stack with element 0 at TOS, as
the old VM did (laco pushes the elements last to first).  Strings,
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

## Concurrency model
The VM is single-threaded (matching the MCU design).  An `an_vm` instance
holds all mutable execution, heap and learning state without internal locks;
in the kernel module (`vos/boom`), `animula-boom` serializes entry into the
VM (`boom_state.lock`) so policy execution and online-learning updates run
in a strict total order.

## Tiers and build switches
`AN_KERNEL` (set by boom and boom-um) removes floating point, display, I/O
and the higher-order primitives from the build; the verifier then accepts
only kernel-tier programs.  A full build can still verify and run with
`--tier=kernel`, and the kernel-tier number rules apply at run time.

## Learning state and helper functions
Helper functions are primitives numbered from 128 (122..127 reserved), so
they use the normal PRIMITIVE_EXT encoding, verifier whitelist and budget.
Each helper belongs to a named category in the `(helpers ...)` section of
`spec/isa-spec.scm` (`make prim-table` and `make laco-helpers` generate the
VM's and laco's tables from it).  In the kernel module, the `helpers=`
module parameter selects which categories are enabled (`learn` by default,
or `all` / `none` / a comma-separated list); the verifier rejects any lef
that calls a helper (or declares state) belonging to a disabled category.
Each category maps one to one to a laco R7RS library (`learn` -> `(boom
learn)`), so programs that do not import a library carry none of its code.

The `learn` helper category wraps sonicboom-lite's `sbl_learn.h` (EWMA,
count-min sketch, histogram, bounded online linear head, state hash).
Their state lives in a non-moving, pointer-free learning-state region
outside the GC heap, declared statically per object rather than allocated
at run time:
- Scheme programs import `(boom learn)` and declare each object at top level
  with `define-learn`:
  ```scheme
  (import (laco core) (boom learn))
  (define-learn rate (ewma 4))
  (define-learn seen (cms 8 4))
  (define-learn lat  (hist (10 20 50 100 200)))
  (define-learn head (lin 4 655 64 -1000 1000))
  ```
  laco validates each declaration, writes `(learn OBJ ...)` into the lef
  metadata trailer, and lowers `(define-learn NAME SPEC)` to
  `(define NAME (%learn-ref IDX))`;
- each declared object in `(learn OBJ ...)` has one of four forms:
  - `(ewma SHIFT)` (`SHIFT` in `1..16`, 24-byte payload)
  - `(cms WIDTH_LOG2 DEPTH)` (`WIDTH_LOG2` in `1..24`, `DEPTH` in `1..4`,
    `16 + 4 * (DEPTH << WIDTH_LOG2)` bytes)
  - `(hist (EDGE0 EDGE1 ...))` (`1..4096` strictly ascending signed 32-bit
    integers, `16 + 4 * N + 4 * (N + 1)` bytes)
  - `(lin N LR_Q16 MAX_STEP W_MIN W_MAX)` (`N` in `1..65536`, `LR_Q16 >= 0`,
    `MAX_STEP >= 0`, `W_MIN <= W_MAX`, `24 + 4 * N` bytes)
- at load time, the verifier validates every object's parameters, computes
  every 8-byte-aligned object offset and the exact region size, and rejects
  any lef that has a malformed declaration or exceeds `learn_max` (module
  parameter, bytes, mode `0644` so an administrator may adjust it at run
  time for subsequent loads; capped at `AN_MAX_LEARN` = 16 MiB);
- `an_learn_init` allocates the exact region (plus a reference area of the
  same size for snapshots) and initializes every declared object before any
  bytecode runs.  There are no runtime `*-make` helpers and no open-at-run-time
  allocation phase; a lef using a `learn` helper without declaring any
  learning object is rejected by the verifier;
- the region holds data only (`+0` u32 region bytes, `+4` u32 magic `"LRN1"`,
  followed by 8-byte-aligned `[u32 kind, u32 size, payload]` objects).  The
  `sbl_*` structs contain pointers, so they are rebuilt on the C stack for
  every call and their scalar fields written back.  The region's bytes
  therefore depend only on the declared objects and the updates: the state
  hash (BLAKE2s-256 over the whole region) is identical across machines,
  allocators and loads (checked on `linux` and `boom-um`), snapshots can be
  restored anywhere, and no kernel address reaches an audit record;
- Scheme sees opaque handles (type tag 23, kind + offset) returned by
  `%learn-ref`; every use re-validates the handle against the region;
- `learn-snapshot!` / `learn-restore!` copy the whole region to / from the
  reference area; `learn-state-hash` / `learn-reference-hash` hash them.

Sketch keys: an int is used as is; a string, symbol, keyword or bytevector
(up to 256 bytes) is reduced to the first 8 bytes of its BLAKE2s-256 hash.

## Metadata trailer
After the lef body: `"LEFM"`, a big-endian u32 length, then one canonical
s-expression `(lef-meta (version 1) [(learn OBJ ...)] [(rest OFF IDX ...)])`.
`learn` lists the statically declared learning objects (see above).
`rest` lists the closures with a rest parameter: OFF is the program offset of
the closure literal, IDX the index of its rest parameter (see below).
Parsed by `core/csexp.c` (bounded, non-recursive, read-only).  Unknown or
repeated keys and any other trailing data are rejected.  The old VM reads
exactly header + body and ignores the trailer.

## R7RS support (laco's `(scheme base)`)
Rest parameters.  A procedure literal carries its rest index in the opt
field; a closure gets it from the `rest` metadata entry (the closure literal
has no field for it).  On entry the VM folds the arguments from that index
on into a list, so `(lambda (a . r) ...)` and `apply` work for any callable.
An entry that does not name a closure literal is rejected at load.

Multiple values (no first-class continuations, so no stack protocol is
needed).  `%values` (prim 199) returns one value as itself, zero values as
`AN_T_VALUES0`, several as an `AN_T_VALUES` object holding the list.
`call-with-values` (prim 200) calls the producer under a builtin frame
`AN_FK_CWV`, then calls the consumer with the values spread as arguments.

Errors.  `%error` (prim 48) raises an `AN_T_ERROR` object (message and
irritants; `error-object?` and friends are 49-51).  `%guard` (prim 201)
calls a thunk under an `AN_FK_GUARD` frame; a raise unwinds to it and the
handler gets the condition.  Escape only, like `with-exception-handler`.
In the full tier run-time errors of primitives (type, range, arity, divide
by zero, overflow) are raised as error objects too, e.g. `car: wrong type`,
so `guard` catches them; in the kernel tier they abort the invocation.

## LEF signatures (`core/sig.c`, `tools/animula-sign`)
Signed `.lef` files carry a `LEFS` trailer after the optional `LEFM` metadata:
`"LEFS"` (4 B), big-endian payload length `7868` (4 B), version `1` (1 B),
algorithm `1` (`SPHINCS+-BLAKE2s-128s`, 1 B), reserved `0` (2 B), 8-byte
`key_id`, and the 7,856-byte stateless hash-based signature covering every
preceding byte (`header + body + optional LEFM`).

The signature scheme uses the FIPS 205 / SPHINCS+ `128s-simple` construction
instantiated with `sonicboom-lite`'s BLAKE2s-256 (`sbl_blake2s`), avoiding
RSA/ECC and lattice assumptions while sharing one fast 32-bit hash across
the kernel module, userland, and Cortex-M MCUs.  Verification runs in
`an_load_with` before allocating or parsing bytecode or metadata, with zero
heap allocation and < 1 KiB stack.

In `vos/boom` (and `boom-um`), signature support (`AN_SIG`) is always
compiled in; on maker / standard VOS targets (`linux`, future MCU layers),
`core/sig.c` is excluded by default (`ENABLE_SIG=0`) to keep images lean and
can be opted into with `make ENABLE_SIG=1`.

In `vos/boom`, trusted public keys are compiled into the module image
(`vos/boom/boom_keys.h`, generated via `animula-sign pubkey-c` and passed
with `make kmod BOOM_KEYS=...`), mirroring Linux module signing so trust
anchors cannot be modified at run time.  The read-only (`0444`) module
parameter `sig_enforce` defaults to true whenever built-in keys are present.
A plain `make kmod` builds with `sig_enforce=0` for development convenience
and prints a reminder; `make release [LEFS="..."]` (or `make kmod-key`)
handles key generation, embedding the public key into `animula_boom.ko`, and
signing `.lef` policies in one step.

## Query device and RCU hot swap (`vos/boom`)
`/dev/animula-boom` parses requests with `an_sexp_parse` in `core/csexp.c`
(a bounded, read-only, non-recursive readable s-expression reader sharing the
`an_csexp` node array with canonical metadata parsing).  Supported commands
in 0.0.1: `(status)`, `(version)`, `(params)`, `(helpers)`, `(learn-info)`,
and `(ping [atom|string])`.

`/dev/animula-boom-ctl` swaps programs using an RCU-protected `boom_slot`
pointer (`boom_state.active`).  The replacement lef is verified and
initialized in fresh `boom_pool` memory while the previous slot remains live;
a rejected lef or pool exhaustion leaves the active slot untouched.  After
`rcu_assign_pointer`, the writer waits for one `synchronize_rcu()` grace
period and frees the old slot in process context under `boom_state.lock` so
`boom_pool_free` never runs in atomic context.

Open design question (hot swap): the prototype initializes fresh learning
state for the new lef and discards the old lef's learning and cross-event
state after the grace period.  Whether and how compatible learning state
should migrate across hot swaps is not yet decided.

## Not in 0.0.1
Lef metadata function-table/max-stack optimization (verifier recomputes them
today), VED/LSM event entry, `choose`, audit log, cross-swap learning-state
migration, device/IO primitives (VOS contract to be grown from real use),
Zephyr layer.

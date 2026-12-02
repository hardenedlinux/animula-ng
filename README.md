<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# animula-ng 0.0.1

A rewrite of the [Animula](https://github.com/hardenedlinux/animula) Scheme VM.
It runs the existing Animula bytecode (`.lef`, compiled by
[laco](https://github.com/hardenedlinux/laco)) from one code base on Linux
userland, inside the Linux kernel (animula-boom) and, later, on MCUs.

- **Verified before it runs.** Every lef goes through a verifier that does
  abstract interpretation over the control-flow graph: jump targets, stack
  depth at every join, prelude/call pairing, local and constant indices, the
  primitive whitelist of the target tier.  Accepted bytecode is translated to
  an internal representation; tail calls are explicit there, not hidden VM
  state.
- **No JIT, no eval, no source in the kernel.**  Bytecode only.
- **Bounded.**  Instruction budget, call-depth limit, fixed heap and stack;
  every failure is a status code (fail closed), nothing aborts.
- **One core, many OS layers (VOS).**  `vos/linux` for development and CI,
  `vos/boom` for the kernel module, `vos/boom-um` to test the boom layer in
  userland with the module's own allocator.

## Layout
| path | content |
|---|---|
| `core/` | VM core: loader + verifier (`verify.c`), interpreter (`interp.c`), heap/GC (`heap.c`), primitives (`prim.c`), display (`print.c`, not in kernel builds) |
| `spec/isa-spec.scm` | instruction/primitive spec, single source of truth; `core/prim_table.h` is generated from it |
| `vos/` | VOS contract (`vos.h`) and OS layers: `linux`, `boom` (kernel module), `boom-um` |
| `sonicboom-lite/` | model executor (git submodule); the VM links only what it calls (online learning + BLAKE2s today) |
| `tools/` | `animula-vm` CLI, `gen-prim-table.scm` |
| `tests/` | laco corpus (full tier), kernel-tier suite, fuzz target |
| `verify/` | Frama-C Eva and CBMC harnesses |
| `doc/` | design notes, coding rules, laco issues found |

## Build
```
git submodule update --init
make                         # build/linux/animula-vm
make test                    # corpus on linux; kernel-tier suite on linux and boom-um
make asan ubsan test-switch  # sanitizer builds; switch dispatch instead of jump table
make fuzz fuzz-run SECONDS=60
make eva cbmc                # formal analysis (Frama-C, CBMC)
make kmod KDIR=/lib/modules/$(uname -r)/build
```

```
build/linux/animula-vm prog.lef                 # run (full tier)
build/linux/animula-vm --tier=kernel --verify prog.lef
build/linux/animula-vm --dump prog.lef          # print the IR
```
Kernel-tier programs are compiled with `laco --tier=kernel`.  Programs
that keep learning state import `(boom learn)` and declare each object
statically with `(define-learn name (ewma 4))` / `(cms ...)` / `(hist ...)` /
`(lin ...)`; the verifier validates every object and checks total size
against `learn_max` and enabled `helpers=` categories at load time.  The
helpers are listed in `spec/isa-spec.scm`.

## Kernel module (animula-boom)
`/dev/animula-boom-ctl` loads a lef (CAP_SYS_ADMIN), `/dev/animula-boom`
answers `(status)` and `(version)`, `/sys/kernel/animula-boom/` shows status.
Memory is reserved once at module init (`pool_kb`); the interpreter never
allocates.  Module parameters `learn_max` (bytes, mode 0644), `helpers`
(comma-separated category list, default `learn`), and `sig_enforce` (mode
0444, defaults on when compile-time trusted keys are embedded via
`BOOM_KEYS=` or `make release`) govern learning-state size, enabled helper
categories, and stateless `SPHINCS+-BLAKE2s-128s` `.lef` signature
enforcement (`make sign-tool` -> `build/sign/animula-sign`).  Signatures are
always compiled into `boom`/`boom-um` (a plain `make kmod` warns when built
without embedded keys), and are opt-in (`ENABLE_SIG=1`) on maker / standard
VOS builds.  The VM is single-threaded and boom serializes entry;
`/dev/animula-boom` parses readable s-expression queries via `an_sexp_parse`,
and `/dev/animula-boom-ctl` hot-swaps programs via RCU (keeping the active
program live if a replacement fails signature check or verification).
0.0.1 does not yet have: the event entry point for VED/LSM hooks, the audit
log, or cross-swap learning-state migration.

## Status
- laco corpus (71 programs): 70 pass; `raise-cont` is expected to fail by
  design (no `raise-continuable`).  Two expected outputs differ from the old
  VM on purpose: `tests/corpus/DIVERGENCES.md`.
- Kernel-tier suite: 21/21 on linux and boom-um, including per-object
  learning declarations, `learn_max` and `helpers=` gating (state hash
  identical on both); signature suite 12/12 on linux and boom-um; boom-um
  unit tests 42/42.
- ASan, UBSan (incl. `-fsanitize=integer`): clean.  Fuzzing: 2.4M runs, no
  findings.  CBMC: parser and decoder, lef up to 40 bytes, 0 of 6162
  properties fail.  Eva: all five fast jobs (`csexp`, `load`, `learn`,
  `heap`, `sig`) at zero alarms (`EVA_STRICT=2` default).

## Licence
GPL-2.0-or-later.

<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# animula-ng

A verified, bounded Scheme bytecode VM — a ground-up rewrite of
[Animula](https://github.com/hardenedlinux/animula) executing `.lef` bytecode
compiled by [laco](https://github.com/hardenedlinux/laco).

One C11 core serves two deployment profiles isolated through the VOS
(Virtual OS) layer:

- **Embedded / Maker & IoT VM** (`vos/linux`, future MCU RTOS layers): lean
  bytecode runtime for Cortex-M class hardware (96 KiB RAM target) and Linux
  userland, with optional cryptographic signing excluded by default so small
  images carry zero extra footprint.
- **Linux Kernel Policy VM (`animula-boom`, `vos/boom`)**: a hardened,
  no-FPU, no-allocation-at-runtime kernel-tier VM for running customer
  Scheme policies alongside [sonicboom-lite](https://github.com/hardenedlinux/sonicboom-lite)
  online-learning primitives, with mandatory-ready stateless hash-based `.lef`
  signatures, RCU hot swap, and formal static verification.

> For full Animula ecosystem documentation, hardware guides, and tutorials,
> see **[animula-docs](https://github.com/hardenedlinux/animula-docs)**.

---

## History & Ecosystem

`animula-ng` is the next-generation evolution of the
[Animula](https://github.com/hardenedlinux/animula) embedded Scheme VM
(originally inspired by Picobit and built to bring real Scheme to
Cortex-M MCUs and Zephyr RTOS).  Earlier versions split the runtime across
separate `animula`, `animula-linux`, and `animula-zephyr` repositories.
`animula-ng` unifies all targets into a single clean-room C11 codebase
isolated by the VOS layer while preserving the compact `.lef` bytecode
format — adding a static CFG/stack verifier, formal verification (Frama-C
Eva and CBMC), and the `animula-boom` Linux kernel module layer alongside
the original embedded/maker hardware path.

### The Compiler: [laco](https://github.com/hardenedlinux/laco)

`animula-ng` stays tiny, fast, and statically verifiable without a JIT
because the heavy lifting happens ahead of time in
**[laco](https://github.com/hardenedlinux/laco)** — a full CPS-optimizing
R7RS-small Scheme compiler (`Scheme -> CPS -> optimizer -> LIR -> .lef`):

- **Real CPS optimization pipeline:** alpha-renaming, beta/eta reduction,
  constant folding, escape analysis, closure conversion, lambda lifting,
  and assignment conversion.
- **Modern R7RS-small support:** hygienic `syntax-rules` macros,
  `define-library` / `import` (including unmodified chibi `(srfi 1)` and
  zero-overhead `(boom learn)`), rest parameters, multiple values, and
  escape-only `guard` / exceptions.
- **Compile-time specialization (`laco-inline`):** variadic library
  procedures like `+`, `<`, and `append` fold directly into single VM
  instructions when called with known arity, while remaining first-class
  procedures everywhere else.
- **Tight VM contract:** emits compact `.lef` binaries with canonical
  s-expression metadata trailers (`(learn ...)`, `(rest ...)`), letting the
  VM verifier prove safety statically and keeping both 96 KiB MCUs and
  Linux kernel modules lean.

---

## Core Design

- **Verify before execution.**  Every `.lef` passes a static verifier
  (`core/verify.c`) performing abstract interpretation over the control-flow
  graph: instruction decoding, jump targets, stack-depth balance at every
  join, prelude/call pairing, local/global/constant bounds, arity and rest
  metadata, and tier/helper whitelists.  Verified bytecode is lowered to a
  typed internal IR with explicit tail calls.
- **No JIT, no `eval`, no source in the kernel.**  Bytecode only; no
  `call/cc` or `raise-continuable` in any tier.
- **Strictly bounded, fail closed.**  Every run is capped by instruction
  budget, call-depth limit, fixed stack, and fixed GC heap.  No `abort`, no
  recursion in core C, no function pointers (`switch` dispatch in kernel
  builds); every failure returns an `an_status` code.
- **Single-threaded VM.**  Designed for MCUs and deterministic execution; in
  `animula-boom`, the OS layer serializes VM entry.
- **Clean separation of compute and policy.**  Online-learning math and
  BLAKE2s hashing live in `sonicboom-lite` (submodule), operating on a
  non-moving, pointer-free learning region outside the GC heap; Scheme sees
  opaque handles only.
- **Dual-GC architecture (`GC=mas` default, opt-in experimental `GC=obg`).**
  Retains the classic non-moving mark-sweep collector (`core/heap.c`) as the
  stable default, while providing **`OBG-NG`** (`core/heap_obg.c`) — an
  experimental, opt-in real-time low-latency generational GC with per-size-class
  caches and an optional per-event scratch region.

---

## Real-Time Low-Latency GC (`OBG-NG`, opt-in experimental `GC=obg`)

`animula-ng` ships an opt-in, **experimental** real-time low-latency garbage
collector built for deterministic kernel event handling and tight-latency MCU
loops (`GC=obg`, `-DAN_GC_OBG`), usable across both userland and
`animula_boom.ko`. `GC=mas` remains the stable default.

- **Intrusive per-size-class free caches:** Fixed pools (`4, 8, 16, 32, 64,
  128, 256` words plus a bounded overflow class) satisfy `98.6%–99.9%` of
  steady-state allocations directly in O(1) without touching the heap or
  triggering GC (`rebal=0`).
- **Incremental tri-color + generational collection:** `GEN1`/`GEN2`/`PERM`
  segregation combined with bounded-step incremental marking (`8` objects per
  allocation) keeps steady-state pause tails flat under continuous load.
  *Exception:* when a size class runs dry and the bump area is exhausted, an
  allocation falls back to a synchronous full major GC (and
  `rebalance_free_runs`), and mark-stack overflow triggers a full-heap
  `rescan_gray` pass — so abrupt size-shift workloads (e.g., `W6`) are not
  bounded to a single step.
- **Optional per-event Scratch Region:** Ephemeral objects allocated during a
  single security/sensor event reset in O(1) at event completion with fail-closed
  OOM and iterative escape promotion for surviving results.
- **Pure bitwise hot path:** Zero `*`, `/`, or `%` operators anywhere in
  `core/heap_obg.c`; precomputed bitshift thresholds, 32/64-bit type masks,
  cache-line packed VM hot fields, and configurable 1-bit steppable single-object
  size caps (`AN_HDR_SIZE_BITS` from 16 bits / 256 KiB up to 20 bits / 4 MiB).
- **Separated runtime telemetry & formal proof:** Exposes `alloc_cache_hits`,
  `alloc_heap_carves`, `alloc_scratch_hits`, and `gc_rebalance_count`; verified
  under Frama-C Eva (`eva:heap-obg`) at **0 alarms**.

### Measured Pause & Throughput (`make bench-gc`, Intel Core Ultra 9 185H, CPU 0)

| Workload | `mark-sweep` (`GC=mas`) | `OBG-NG` (`GC=obg`) | Speedup / Pause Reduction |
|---|---:|---:|---|
| **W1** (64 KiB MCU, 500 live, 100k allocs) | 1.15 ms (Max 8.93 us) | 1.00–1.25 ms (**Max 1.64 us**) | **5.4x** lower Max pause (`cache=99.9%`) |
| **W2** (256 KiB, 2k live, 100k allocs) | 1.07 ms (Max 34.91 us) | **0.97 ms** (**Max 3.53 us**) | **10x** lower Max pause (`cache=99.5%`) |
| **W3** (1 MiB, 20k live, 100k allocs) | 1.44–1.55 ms (Max 198–222 us) | **0.88–0.92 ms** (**Max 0.34–3.79 us**) | **1.7x** faster, **50x+** lower Max pause |
| **W4** (1 MiB event stream, 2k x 64 allocs) | P99.9 170.8–181.3 us (Max 191 us) | **P99.9 2.24–2.40 us** (Max 2.44–4.04 us) | **47–71x** lower Max pause (`obg+scratch` **1.12–1.22 ms**, `gc=0`) |
| **W5** (256 KiB fragmented, 50k allocs) | 2.86–3.07 ms (P99 1.34–1.47 us) | **0.44–0.48 ms** (**P99 0.05 us**, Max 0.09–1.51 us) | **6.4x** faster, **29x** lower P99 |

### Real-Time Worst-Case Pause Windows (96 MHz STM32F411 Alonzo, 24 KiB OBG Heap)

Measured directly on bare-metal hardware via Zephyr `k_cycle_get_32()` (`10.42 ns/cycle`, `34,040` timed allocations across 8 scenarios). Zero pauses `> 1 ms`. Zero `rebalance_free_runs()` calls. Zero static RAM overhead.

| Scenario | n | avg (ns) | Max (us) | Max (cycles) | gc (`min/maj/reb`) | Exceedances (`>20/50/100/250/500/1000 us`) |
|---|---:|---:|---:|---:|---:|---|
| `rt2-burst-scratch` (8 KiB scratch) | 6,000 | 2,781 | **21** | 2,038 | `0/0/0` | `1 / 0 / 0 / 0 / 0 / 0` |
| `rt1-steady-24k` (250 live, mixed) | 6,000 | 4,844 | **82** | 7,846 | `12/1/0` | `67 / 12 / 0 / 0 / 0 / 0` |
| `rt4-mark-ovf` (450-node deep chain) | 5,000 | 4,365 | **88** | 8,422 | `9/1/0` | `72 / 19 / 0 / 0 / 0 / 0` |
| `rt2-burst-long` (300 live, 150x40) | 6,000 | 4,365 | **93** | 8,975 | `9/1/0` | `84 / 15 / 0 / 0 / 0 / 0` |
| `rt6-occ-92pct` (92% live) | 4,000 | 62,823 | **168** | 16,170 | `400/49/0` | `3599 / 1243 / 1144 / 0 / 0 / 0` |
| `rt6-occ-85pct` (85% live) | 4,000 | 41,917 | **171** | 16,376 | `271/33/0` | `2386 / 1231 / 191 / 0 / 0 / 0` |
| `rt5-rem-ovf` (200 GEN2 parents) | 5,000 | 8,073 | **343** | 32,894 | `20/3/0` | `281 / 98 / 23 / 3 / 0 / 0` |
| `rt3-phase-rebal` (`cls 0` -> `64w/260w`) | 40 | 51,302 | **812** | 77,974 | `8/1/0` | `14 / 9 / 2 / 1 / 1 / 0` |

```sh
make GC=obg                                   # Build userland VM with OBG-NG
make kmod GC=obg KDIR=/lib/modules/$(uname -r)/build  # Build kernel module with OBG-NG
make bench-gc                                 # Run pinned MS vs OBG-NG pause & throughput suite
make bench-gc-rt                              # Run pinned real-time pause-window & spike-attribution suite
sh tests/bench-gc-rt.sh --runs 3              # Repeat PC real-time pause-window benchmark 3 times
sh tests/bench-alonzo-gc.sh --port /dev/ttyACM0       # Run bare-metal (gc-bench) on Alonzo via USB
sh tests/bench-alonzo-gc.sh --ble --addr <MAC>        # Run bare-metal (gc-bench) on Alonzo via BLE
```

---

## Repository Layout

| Path | Contents |
|---|---|
| `core/` | Portable VM core (`verify.c`, `interp.c`, `prim.c`, `heap.c`, `heap_obg.c`, `learn.c`, `model.c`, `event.c`, `csexp.c`, `sig.c`, `print.c`); includes only `vos/vos.h` |
| `spec/isa-spec.scm` | Machine-readable ISA, primitive, and helper specification (single source of truth); generates `core/prim_table.h` and laco helper tables |
| `vos/` | VOS contract (`vos.h`) and OS layers: `linux` (userland/CI), `boom` (Linux kernel module + pre-allocated `boom_pool`), `boom-um` (boom layer in userland) |
| `sonicboom-lite/` | Git submodule: freestanding integer online learning (`sbl_learn`) and BLAKE2s-256 (`blake2s`) |
| `tools/` | `animula-vm` CLI, `animula-sign` offline key/signature tool, `gen-prim-table.scm` |
| `tests/` | laco full-tier corpus, kernel-tier suite, signature suite (`run-sig.sh`), `boom-um` unit tests (`test_boom.c`), libFuzzer target |
| `verify/` | Frama-C Eva and CBMC formal verification harnesses (`verify/run.sh`, `verify/TRIAGE.md`) |
| `doc/` | `design.md`, `coding-rules.md`, `laco-issues.md` |

---

## Building & Running

```sh
git submodule update --init

# 1. Standard / Maker build (signatures excluded by default: ENABLE_SIG=0)
make
build/linux/animula-vm prog.lef
build/linux/animula-vm --dump prog.lef

# 2. Opt-in signature verification on non-boom VOS
make ENABLE_SIG=1
build/linux/animula-vm --tier=kernel --pubkey=boom.pk prog.signed.lef

# 3. Userland simulation of animula-boom (kernel tier, boom_pool, signatures on)
make VOS=boom-um
build/boom-um/animula-vm --tier=kernel --verify prog.lef

# 4. Offline signing tool (build/sign/animula-sign)
make sign-tool
```

Useful CLI flags on `animula-vm`:
- `--tier=full|kernel`, `--verify`, `--dump`, `--print-result`
- `--budget=N`, `--heap=N`, `--stack=N`, `--depth=N`
- `--learn-max=N`, `--helpers=learn|all|none`
- `--pubkey=<file>`, `--require-sig` (when built with `ENABLE_SIG=1` or `VOS=boom-um`)

---

## Kernel Module (`animula-boom`)

### Development vs. Release Builds

`vos/boom` always compiles with signature support (`AN_SIG`) enabled.

- **Local development** (unsigned `.lef` allowed; prints a reminder after
  building):
  ```sh
  make kmod KDIR=/lib/modules/$(uname -r)/build
  ```
- **Production release** (embeds trusted public key(s) into `animula_boom.ko`
  at compile time — mirroring Linux module signing so trust anchors cannot be
  altered at run time — enables `sig_enforce=1` by default, and signs `.lef`
  policies):
  ```sh
  # Print full parameter help and examples:
  make release

  # First-time release (generates keypair under build/keys/ and signs LEFS):
  make release GEN_KEY=1 LEFS="policy.lef"

  # Release using an existing offline keypair:
  make release SIGN_KEY=/secure/boom.sk PUB_KEY=/secure/boom.pk LEFS="a.lef b.lef"

  # Build only the signature-enforcing module from a public key:
  make release PUB_KEY=/secure/boom.pk KMOD_ONLY=1
  ```

### LEF Signatures (`SPHINCS+-BLAKE2s-128s`)

Signed `.lef` files carry a `LEFS` trailer after the optional `LEFM` metadata,
covering every preceding byte (`header + body + optional LEFM`).  The loader
verifies the signature **before** allocating memory or parsing bytecode or
metadata.

- **Algorithm:** stateless hash-based `SPHINCS+-128s-simple` (FIPS 205
  construction) instantiated with `sonicboom-lite`'s BLAKE2s-256 — zero
  RSA/ECC or lattice assumptions, sharing one fast 32-bit hash across kernel,
  userland, and Cortex-M MCUs.
- **Footprint:** 32 B public key, 7,856 B signature, zero heap allocation and
  < 1 KiB stack during verification (~0.2 ms verify on x86_64).
- **Offline tool (`build/sign/animula-sign`):**
  ```sh
  build/sign/animula-sign keygen boom.sk boom.pk
  build/sign/animula-sign pubkey-c boom.pk > keys.h
  build/sign/animula-sign sign boom.sk policy.lef policy.signed.lef
  build/sign/animula-sign verify boom.pk policy.signed.lef
  ```

### Devices, Queries & Hot Swap

- `/dev/animula-boom-ctl` (`0600`, `CAP_SYS_ADMIN`): write one `.lef` to
  verify, initialize, and publish via **RCU hot swap**.  A replacement that
  fails signature check, verification, or pool allocation leaves the active
  program untouched; the old slot is reclaimed after `synchronize_rcu()` in
  process context.
- `/dev/animula-boom` (`0600`): session-based query device parsed by the
  verified, bounded readable s-expression reader (`an_sexp_parse` in
  `core/csexp.c`).  Write one request, read one answer:
  - `(status)` — load state, signature flag, generation, swap/reject/query
    counts, pool usage, GC count
  - `(version)` — VM version, platform, tier
  - `(params)` — active module limits, `sig-enforce`, trusted key count
  - `(helpers)` — enabled helper categories
  - `(learn-info)` — statically declared learning objects and byte layout
  - `(ping)` / `(ping <atom|string>)` — session echo / parser check
- `/sys/kernel/animula-boom/`: read-only `status`, `version`, and
  `last_error` attributes.

### Module Parameters

| Parameter | Mode | Default | Description |
|---|---|---|---|
| `pool_kb` | `0444` | `4096` | Single pre-allocated region reserved at module init (KiB); the interpreter never allocates from the kernel |
| `heap_kb` | `0444` | `1024` | GC heap per loaded program (KiB) |
| `stack_slots` | `0444` | `4096` | VM stack capacity in slots |
| `depth_limit` | `0444` | `256` | Maximum call depth |
| `budget` | `0444` | `1000000` | Instruction budget per run (clamped >= 1 in kernel) |
| `learn_max` | `0644` | `1048576` | Max learning-state region per `.lef` in bytes (writable at run time; applies to subsequent loads) |
| `helpers` | `0444` | `"learn"` | Comma-separated enabled helper categories (`learn`, `all`, `none`) |
| `sig_enforce` | `0444` | `1` if keys built in, else `0` | Require valid `SPHINCS+-BLAKE2s` signature on every `.lef` (read-only at run time) |

### Static Learning-State Declarations

Kernel-tier policies using online learning import `(boom learn)` (compiled
with `laco --tier=kernel`) and declare objects statically:

```scheme
(import (laco core) (boom learn))
(define-learn lat  (ewma 4))
(define-learn freq (cms 8 4))
(define-learn dist (hist (0 10 100 1000)))
(define-learn head (lin 8 1024 65536 -65536 65536))
```

`laco` emits a `(learn ...)` metadata trailer; the loader validates every
declaration against `learn_max` and `helpers=`, allocates the exact region
and reference snapshot once at load time, and exposes opaque handles via
`%learn-ref`.

---

## Testing & Formal Verification

```sh
make test                    # corpus + kernel suite + sig suite (linux & boom-um) + boom-um unit tests
make test-switch asan ubsan  # switch dispatch, ASan, UBSan (incl. -fsanitize=integer)
make fuzz fuzz-run SECONDS=60
make eva                     # Frama-C Eva (EVA_STRICT=2 default: fails on any alarm)
make cbmc                    # CBMC bounded model checking
```

### Current Verification Status (`0.0.1`)

- **laco full-tier corpus (71 programs):** 70 pass, 0 fail, 1 XFAIL
  (`raise-cont`, unsupported by design; see `tests/corpus/DIVERGENCES.md`).
- **Kernel-tier suite:** 21/21 pass on both `linux` and `boom-um` (identical
  BLAKE2s learning-state hash across both platforms).
- **Signature suite (`run-sig.sh`):** 12/12 pass on `linux` (`ENABLE_SIG=1`),
  `boom-um`, ASan, and UBSan (signed with/without metadata, unsigned reject,
  untrusted key reject, tampered bytecode/metadata/signature/truncated
  reject, `pubkey-c`).
- **`boom-um` unit suite (`test-boom`):** 73/73 pass (readable s-expression
  spans, VM event ABI, event-input helpers, bounded react validator/renderer,
  and two-slot RCU hot-swap lifecycle over `boom_pool`).
- **`OBG-NG` GC suite (`linux-obg/test-gc`):** 463,239/463,239 pass (per-class
  cache recycling, generational promotion, sweep-phase promotion barrier,
  major-sweep `rem_overflow` retention, incremental tri-color GC, scratch
  region reset/escape, and phase-shift rebalancing).
- **Sanitizers & Fuzzing:** ASan and UBSan (including `-fsanitize=integer`)
  clean; libFuzzer 2.4M runs with no findings.
- **Frama-C Eva (`EVA_STRICT=2`):** 8/8 verification targets at **0 alarms** —
  `eva:csexp`, `eva:load`, `eva:learn`, `eva:heap`, `eva:heap-obg`, `eva:sig`,
  `eva:model`, and `eva:kern`.
- **CBMC:** parser, decoder, metadata, and `boom_pool` harnesses (0 failed
  properties).
- **Kernel module:** builds cleanly with `make kmod` (`GC=mas` and `GC=obg`) and
  `make release`.

### Planned Beyond `0.0.1`

- Graduating opt-in `OBG-NG` (`GC=obg`) after field soak alongside `mark-sweep`
- Kernel event entry point (LSM/event hooks) and hash-chained audit log
- Cross-swap learning-state migration policy
- Zephyr / Cortex-M VOS layer

---

## Licence

`GPL-2.0-or-later`.

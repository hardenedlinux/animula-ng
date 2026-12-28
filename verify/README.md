<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Verification harnesses

These harnesses check selected safety properties of the kernel-tier C core.
They are complementary analyses, not a proof of the complete VM semantics.

## Running

```sh
make verify          # every job except the slow ones
make cbmc            # CBMC jobs only
make eva             # Eva jobs only
make writ            # Writ + Z3 Alonzo lifecycle and link protocol specs
make verify-slow     # eva:interp
make eva-baseline    # accept the current Eva alarms (see TRIAGE.md)
verify/run.sh --list
verify/run.sh cbmc:meta eva:learn     # selected jobs
```

The work is split into small jobs, one property area each, so that a
failure points at one component, a single job can be rerun, and each
model stays small enough for the tool. `verify/run.sh` runs them one at a
time. On a terminal it shows the job, the elapsed time and the tool's
current phase (the function Eva is analyzing, or CBMC's last step), then a
result line per job and a summary. Without a terminal it prints only the
start and result lines. Logs and reports are in `build/verify/<job>.*`.

Environment: `TIMEOUT` (seconds per job, default 900), `EVA_PRECISION`
(default 1), `EVA_STRICT` (default 1: fail on alarms not in the
baseline; 2: fail on any alarm; 0: report only), `EVA_PROGRAMS` and `EVA_BUDGET` for `eva:interp`.

| job | harness | checks | time* |
|---|---|---|---|
| cbmc:decode | `cbmc/decode.c` | one instruction decoded from arbitrary bytes, with its inline payload, lies inside its segment | 1 s |
| cbmc:header | `cbmc/header.c` | lef header and symbol table on arbitrary 40-byte input: body fits the buffer, symbols and entry inside the memory segment | 1 s |
| cbmc:csexp | `cbmc/csexp.c` | canonical s-expression parser, 10-byte input: atoms inside the input, links to existing nodes | 27 s |
| cbmc:meta | `cbmc/meta.c` | lef metadata trailer parser, 10-byte input | 67 s |
| cbmc:pool | `cbmc/pool.c` | boom pool allocator, any 4 alloc/free operations: alignment, inside region, disjoint, `boom_pool_check` | 41 s |
| eva:csexp | `eva/csexp.c` | s-expression parser on unknown input | 1 s |
| eva:load | `eva/load.c` | loader, verifier and IR translation on an unknown 40-byte lef | 25 s |
| eva:learn | `eva/learn.c` | learning-state helpers with unknown arguments and a forged handle | 14 s |
| eva:heap | `eva/heap.c` | GC heap: unknown allocation kinds and sizes, collections | 55 s |
| eva:interp (slow) | `eva/interp.c` | interpreter running kernel-tier test lefs embedded by `embed-programs.sh` | > 7 min |

\* two-core machine, `EVA_PRECISION=1`; all of `make verify` takes about
four minutes.

The CBMC harnesses include the C file they test, so that static functions
(`lef_header`, `lef_symtab`, the decoder, `parse_meta`) can be called
directly. The s-expression jobs build with `AN_CSEXP_NODES=8` and
`AN_CSEXP_DEPTH=4` so that the model stays small. `vos_stub.c` stands in
for the OS layer.

## CBMC results

CBMC is bounded model checking. Unwinding assertions are on, so a bound
that is too small fails the job instead of hiding paths. A pass means the
bounds, pointer, overflow, conversion and division checks hold for every
input within the stated size. All five jobs currently pass.

## Writ protocol and lifecycle proofs

State-machine proofs for the Alonzo board lifecycle and the Animula Link
protocol live under `verify/writ/` (`make writ`). See `verify/writ/README.md`
for the proved invariants, source mappings, and Mermaid state diagrams.

## Eva results

A job's result counts the properties in animula-ng's own files (Frama-C's
libc model is ignored). `Unknown`, `Invalid` and `Partially proven` are
open alarms. Every job still has alarms at precision 1 (csexp 7, load 338,
learn 90, heap 32); most are `\initialized` and `\valid_read` on parser
and decoder state, which look like loss of precision (CBMC proves the same
bounds for the parsers).

These are recorded in `verify/baseline/`. `make eva` fails only on alarms
that are not in the baseline, so a change that adds an alarm is caught
while the known ones are being worked off; `EVA_STRICT=2` fails on any
alarm. Each job writes `build/verify/<job>.report.md` with the alarms
grouped and listed with their source lines. How to work them off is in
`TRIAGE.md`.

## What these checks do not prove

Neither harness currently proves that the bytecode verifier establishes every
semantic precondition required by the interpreter, that evaluation matches
Scheme semantics, or that all accepted programs terminate. Eva checks
run-time-error properties over its abstract states; CBMC checks its bounded
model. The VM's resource limits and run-time status checks remain part of the
safety design.

The next formal step is to state the verifier/interpreter boundary as ACSL
contracts and invariants, then discharge those contracts with Frama-C WP.
Examples of suitable lemmas include:

* every decoded instruction occupies a complete range within its code segment;
* every jump target denotes an instruction boundary in the same segment;
* verifier-produced stack-depth facts hold at every reachable instruction;
* local and constant-pool references are within their corresponding tables;
* every interpreter dispatch reads only operands established by verification.

These are proof obligations to implement and discharge, not claims established
by the current Eva or CBMC harnesses.

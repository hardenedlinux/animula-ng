<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Verification harnesses

These harnesses check selected safety properties of the kernel-tier C core.
They are complementary analyses, not a proof of the complete VM semantics.

## Frama-C Eva

Run:

```sh
make eva
```

`eva_main.c` makes the input buffer unknown to Eva, chooses a length in
`[0, EVA_LEN]`, and sends it through `an_load`. If the loader accepts it, the
harness initializes a small kernel-tier VM and calls `an_vm_run`. The analyzed
translation units are the heap, loader/verifier, interpreter, primitive
implementation, the learning-state helpers with the parts of sonicboom-lite
they call, and the canonical s-expression parser used for the lef metadata
trailer.

The script writes the full log and consolidated property report to
`build/eva/`. It fails if Frama-C fails, if no report is produced, or if any
reported property is not `Valid`. `EVA_PRECISION` controls Eva's precision
(default: 5); increasing it can improve precision at additional analysis cost.

Eva uses abstract interpretation. A `Valid` alarm property means the
corresponding run-time error is absent in the analyzed abstract states. An
`Unknown` or `Invalid` status is not a pass. The harness's bounded input size
and resource configuration are part of the analyzed scenario; they do not
establish safety for every possible LEF file or every possible VM
configuration.

## CBMC

Run:

```sh
make cbmc
```

`cbmc_lef.c` creates a symbolic input of at most `CBMC_LEN` bytes and invokes
the loader. CBMC checks the configured bounds, pointer, overflow, conversion,
and division-by-zero properties. `CBMC_UNWIND` controls the loop-unwinding
bound. Unwinding assertions are enabled: if the selected bound is insufficient
to cover a loop, the run must not be reported as a successful complete check.

CBMC is bounded model checking, not an unbounded proof. Passing means the
configured properties hold within the modeled input and unwinding bounds.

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

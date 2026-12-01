<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Triaging Eva alarms

An Eva alarm is a property Eva could not prove (`Unknown`) or found false
(`Invalid`). It is either a real bug, a loss of precision, or an artifact
of the harness. The job is to decide which, and remove it the right way.

## Where things are

* `make eva` runs the Eva jobs. A job fails only on alarms that are not in
  its baseline, `verify/baseline/<job>.txt`; known alarms are reported as
  `known`. `EVA_STRICT=2 make eva` fails on any alarm.
* `build/verify/<job>.report.md` is the starting point for a job: alarm
  counts by function and kind, a note on each kind, and every alarm with
  its source line (new ones first).
* `build/verify/<job>.alarms` has one alarm per line
  (`path:line  function  kind  status  property`), `build/verify/<job>.log`
  the full Eva output.
* Run one job with `verify/run.sh eva:csexp`. Harnesses are in
  `verify/eva/`, the commands in `job_cmd` in `verify/run.sh`.

## Goal

Every baseline file shrinks to empty. Then `EVA_STRICT=2` becomes the
default and Eva is a real gate.

Suggested order, smallest first: `eva:csexp` (7; CBMC already proves the
same bounds, so these should all be precision), `eva:heap` (32),
`eva:learn` (90), `eva:load` (338).

## For each alarm

1. Read the source line and the property in the report. Ask what the code
   relies on for the property to hold: a bounds check earlier, a verifier
   guarantee, a loop invariant.

2. Decide the class.

   * **Real bug**: an input can actually violate the property. Confirm it
     with a concrete input (a lef under `tests/`, the fuzzer, or a small
     CBMC harness that finds a counterexample). Fix the code and add the
     input as a regression test.
   * **Precision**: the code is right but Eva merged states and lost the
     fact. Fix in this order:
     1. restructure the code slightly so the fact is local (check the
        bound right before the access, use a local copy of a field);
     2. add an ACSL `/*@ assert ...; */` or loop invariant stating the
        fact, which Eva must then prove itself (it shows up as its own
        property; it must end up Valid);
     3. raise precision only where needed, in that job's command in
        `job_cmd`: `-eva-slevel-function f:N`, `-eva-partition-value`,
        `-eva-split-return`. Do not raise `EVA_PRECISION` globally.
   * **Harness**: the alarm comes from what the harness feeds in, not from
     anything a real caller can do (unknown memory where the API requires
     initialized memory, a bool that is not 0/1, a stub that does not
     match the VOS contract). Fix the harness so it models the real
     caller. Do not narrow it further than the real contract.

3. Run the job again; the alarm must be gone and no new ones may appear.

## When a job is clean of the alarms you handled

```sh
make eva-baseline          # rewrite verify/baseline/ from the current run
git diff verify/baseline   # must show only removed lines
make test test-switch cbmc
```

Commit the fix and the smaller baseline together; say in the message
which class each removed alarm was.

## Not allowed

* Adding lines to a baseline to make a run pass. A new alarm is either
  fixed or explained in the commit that adds it, and that should be rare.
* Silencing a class of alarms with an option (`-eva-warn-*`,
  `-eva-no-alarm-*` and the like) or `//@ admit`.
* Removing paths from a harness, shrinking input ranges or turning
  unknown inputs into constants just to lose alarms.
* Changing behaviour in `core/` without running `make test test-switch`.

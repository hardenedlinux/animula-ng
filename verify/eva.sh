#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Frama-C Eva over the kernel-tier core (loader, verifier, interpreter, heap,
# primitives).  Alarms are written to build/eva/alarms.txt; the goal is zero
# alarms or a written justification for each one in verify/eva-alarms.md.
set -e
cd "$(dirname "$0")/.."
mkdir -p build/eva
frama-c -cpp-extra-args="-DAN_KERNEL -DAN_DISPATCH_SWITCH -I." \
  -machdep x86_64 \
  -eva -eva-precision ${EVA_PRECISION:-1} -eva-no-show-progress \
  -eva-warn-undefined-pointer-comparison none \
  verify/eva_main.c core/heap.c core/verify.c core/interp.c core/prim.c \
  -then -report -report-csv build/eva/alarms.csv \
  > build/eva/eva.log 2>&1 || true
grep -E "alarm|Alarm|error" build/eva/eva.log | tail -40 > build/eva/alarms.txt || true
tail -25 build/eva/eva.log

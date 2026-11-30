#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# CBMC bounded model checking of the lef parser and bytecode decoder.
set -e
cd "$(dirname "$0")/.."
mkdir -p build/cbmc
cbmc -DAN_KERNEL -DAN_DISPATCH_SWITCH -I. -DCBMC_LEN=${CBMC_LEN:-40} \
  --bounds-check --pointer-check --signed-overflow-check \
  --unsigned-overflow-check --conversion-check --div-by-zero-check \
  --unwind ${CBMC_UNWIND:-48} --no-unwinding-assertions \
  --object-bits 12 \
  verify/cbmc_lef.c core/verify.c core/heap.c core/prim.c core/interp.c \
  --function main > build/cbmc/cbmc.log 2>&1 || true
grep -E "VERIFICATION|FAILURE" build/cbmc/cbmc.log | head -40

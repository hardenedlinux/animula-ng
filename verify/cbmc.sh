#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# CBMC bounded model checking of the lef parser and bytecode decoder.
set -eu
cd "$(dirname "$0")/.."
mkdir -p build/cbmc
if ! cbmc -DAN_KERNEL -DAN_DISPATCH_SWITCH -I. -Isonicboom-lite/include -DCBMC_LEN="${CBMC_LEN:-40}" \
  --bounds-check --pointer-check --signed-overflow-check \
  --unsigned-overflow-check --conversion-check --div-by-zero-check \
  --unwind "${CBMC_UNWIND:-48}" --unwinding-assertions \
  --object-bits 12 \
  verify/cbmc_lef.c core/verify.c core/heap.c core/prim.c core/interp.c \
  core/learn.c core/csexp.c sonicboom-lite/src/learn.c sonicboom-lite/src/blake2s.c \
  --function main > build/cbmc/cbmc.log 2>&1; then
  cat build/cbmc/cbmc.log
  echo "CBMC failed; see build/cbmc/cbmc.log" >&2
  exit 1
fi

if ! grep -q '^VERIFICATION SUCCESSFUL$' build/cbmc/cbmc.log; then
  cat build/cbmc/cbmc.log
  echo "CBMC did not report complete verification success" >&2
  exit 1
fi

grep -E 'VERIFICATION|FAILURE' build/cbmc/cbmc.log | head -40
echo "CBMC: all configured checks passed."

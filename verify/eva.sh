#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Frama-C Eva over the kernel-tier core (loader, verifier, interpreter, heap,
# primitives). A successful run requires every reported property to be Valid.
set -eu
cd "$(dirname "$0")/.."
mkdir -p build/eva

if ! frama-c -cpp-extra-args="-DAN_KERNEL -DAN_DISPATCH_SWITCH -I. -Isonicboom-lite/include" \
  -machdep x86_64 \
  -eva -eva-precision "${EVA_PRECISION:-5}" \
  -eva-warn-undefined-pointer-comparison none -eva-no-show-progress \
  verify/eva_main.c core/heap.c core/verify.c core/interp.c core/prim.c \
  core/learn.c core/csexp.c sonicboom-lite/src/learn.c sonicboom-lite/src/blake2s.c \
  -then -report -report-untried -report-csv build/eva/alarms.csv \
  > build/eva/eva.log 2>&1; then
  cat build/eva/eva.log
  echo "Eva failed; see build/eva/eva.log" >&2
  exit 1
fi

if [ ! -s build/eva/alarms.csv ]; then
  cat build/eva/eva.log
  echo "Eva did not produce a property report" >&2
  exit 1
fi

# Frama-C's report CSV is tab-separated despite the .csv suffix. Its columns
# are: directory, file, line, function, property kind, status, property.
# Do not silently accept Unknown, Invalid, or untried properties.
awk -F '\t' '
  NR == 1 {
    if ($6 != "status") {
      print "Unexpected Frama-C report format" > "/dev/stderr"
      exit 2
    }
    next
  }
  $6 != "Valid" {
    printf "Unproved property (%s): %s:%s %s\n", $6, $2, $3, $7 > "/dev/stderr"
    failed = 1
  }
  END {
    if (NR < 2) {
      print "Frama-C report contains no properties" > "/dev/stderr"
      exit 2
    }
    if (failed) exit 1
  }
' build/eva/alarms.csv

awk 'tolower($0) ~ /alarm|warning|error/ { print }' build/eva/eva.log > build/eva/alarms.txt
tail -25 build/eva/eva.log

echo "Eva: all reported properties are Valid."

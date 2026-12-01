#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Kernel-tier tests: tests/kernel/*.lef, compiled with laco --tier=kernel.
# expected.txt: name exit-status (result | error class) [extra animula-vm flags...]
# usage: tests/run-kernel.sh <animula-vm>
vm=$1; dir=$(dirname "$0")/kernel; fail=0; pass=0
while read -r n code want extra; do
  # shellcheck disable=SC2086
  out=$("$vm" --tier=kernel --print-result --budget=5000000 --heap=16384 \
        --stack=2048 --depth=200 $extra "$dir/$n.lef" 2>&1); got=$?
  if [ "$got" != "$code" ]; then
    echo "FAIL $n ($extra): exit $got (want $code): $out"; fail=$((fail+1)); continue
  fi
  case "$code" in
    0) [ "$out" = "$want" ] || { echo "FAIL $n: got '$out' want '$want'"; fail=$((fail+1)); continue; } ;;
    *) echo "$out" | grep -q "($want)" || { echo "FAIL $n ($extra): $out"; fail=$((fail+1)); continue; } ;;
  esac
  pass=$((pass+1))
done < "$dir/expected.txt"
echo "[kernel] pass=$pass fail=$fail"
[ $fail = 0 ]

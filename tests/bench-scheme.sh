#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Scheme VM benchmark suite runner (host and Alonzo BLE board).
#
# Usage:
#   sh tests/bench-scheme.sh                     # host: threaded / switch / obg
#   sh tests/bench-scheme.sh --ble <MAC>         # Alonzo board via BLE run-ram
set -eu

DIR="tests/bench-scheme"
BENCHES="loop-sum fib tak closure list-alloc vec-sieve bignum-fact"
REPS=3

if [ "${1:-}" = "--ble" ]; then
  ADDR="${2:?usage: bench-scheme.sh --ble <MAC>}"
  CLI="./build/animula-cli"
  echo "=== Alonzo BLE Scheme benchmark ($ADDR) ==="
  printf "%-14s %10s %8s %s\n" "bench" "wall(ms)" "gc" "status"
  for name in $BENCHES; do
    lef="$DIR/$name.lef"
    exp="$DIR/$name.expected"
    t0=$(date +%s%N)
    out=$("$CLI" --ble --addr "$ADDR" run-ram "$lef")
    t1=$(date +%s%N)
    ms=$(( (t1 - t0) / 1000000 ))
    gc=$(printf "%s\n" "$out" | sed -n 's/.*(gc \. \([0-9]*\)).*/\1/p' | tail -n 1)
    body=$(printf "%s\n" "$out" | sed '/^(ok /d')
    want=$(cat "$exp")
    if [ "$body" = "$want" ]; then
      st="ok"
    else
      st="MISMATCH(got=$body)"
    fi
    printf "%-14s %10d %8s %s\n" "$name" "$ms" "${gc:-?}" "$st"
  done
  exit 0
fi

VM_THR="${VM_THR:-build/linux/animula-vm}"
VM_SW="${VM_SW:-build/linux-switch/animula-vm}"
VM_OBG="${VM_OBG:-build/linux-obg/animula-vm}"

run_avg_ms() {
  vm="$1"
  lef="$2"
  exp="$3"
  sum=0
  i=0
  while [ "$i" -lt "$REPS" ]; do
    t0=$(date +%s%N)
    out=$("$vm" "$lef")
    t1=$(date +%s%N)
    if [ "$i" -eq 0 ]; then
      want=$(cat "$exp")
      if [ "$out" != "$want" ]; then
        echo "MISMATCH: $vm $lef: got '$out' expected '$want'" >&2
        exit 1
      fi
    fi
    sum=$(( sum + (t1 - t0) ))
    i=$(( i + 1 ))
  done
  # print ms with 2 decimals
  avg_us=$(( sum / REPS / 1000 ))
  printf "%d.%02d" $(( avg_us / 1000 )) $(( (avg_us % 1000) / 10 ))
}

echo "=== Host Scheme benchmark (avg of $REPS runs, ms) ==="
printf "%-14s %12s %12s %12s\n" "bench" "threaded" "switch" "obg"
for name in $BENCHES; do
  lef="$DIR/$name.lef"
  exp="$DIR/$name.expected"
  t_thr=$(run_avg_ms "$VM_THR" "$lef" "$exp")
  t_sw=$(run_avg_ms "$VM_SW" "$lef" "$exp")
  t_obg=$(run_avg_ms "$VM_OBG" "$lef" "$exp")
  printf "%-14s %12s %12s %12s\n" "$name" "$t_thr" "$t_sw" "$t_obg"
done

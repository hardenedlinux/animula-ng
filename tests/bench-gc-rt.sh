#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Reproducible real-time GC pause-window & spike-attribution benchmark
# comparing default mark-sweep (GC=mas) and OBG-NG (GC=obg) pinned to CPU 0.
set -eu

top=$(cd "$(dirname "$0")/.." && pwd)
runs=1

while [ "$#" -gt 0 ]; do
  case "$1" in
    --runs)
      shift
      runs="$1"
      ;;
    --help|-h)
      echo "usage: sh tests/bench-gc-rt.sh [--runs N]"
      exit 0
      ;;
    *)
      echo "error: unknown option '$1'" >&2
      echo "usage: sh tests/bench-gc-rt.sh [--runs N]" >&2
      exit 1
      ;;
  esac
  shift
done

case "$runs" in
  ''|*[!0-9]*|0)
    echo "error: --runs must be a positive integer (got '$runs')" >&2
    exit 1
    ;;
esac

pin=""
if command -v taskset >/dev/null 2>&1; then
  pin="taskset -c 0"
fi

cpu_info=$(grep -m1 "model name" /proc/cpuinfo 2>/dev/null | sed 's/^[^:]*:[[:space:]]*//' || true)
cc_info=$(cc --version 2>/dev/null | head -n 1 || true)

echo "=== Animula-NG Real-Time GC Pause-Window Benchmark ==="
[ -n "$cpu_info" ] && echo "CPU      : $cpu_info"
[ -n "$cc_info" ]  && echo "Compiler : $cc_info"
echo "Pinning  : ${pin:-none}"
echo "Runs     : $runs"
echo "Columns  : P50 / P95 / P99 / P99.9 / P99.99 / Max (us), >threshold counts, max spike attribution"

if [ ! -x "$top/build/linux/bench-gc-rt" ] || [ ! -x "$top/build/linux-obg/bench-gc-rt" ]; then
  echo "error: build/linux/bench-gc-rt or build/linux-obg/bench-gc-rt missing (run 'make bench-gc-rt')" >&2
  exit 1
fi

i=1
while [ "$i" -le "$runs" ]; do
  echo ""
  echo "--- Run $i/$runs: mark-sweep (GC=mas) ---"
  $pin "$top/build/linux/bench-gc-rt"
  echo "--- Run $i/$runs: OBG-NG (GC=obg) ---"
  $pin "$top/build/linux-obg/bench-gc-rt"
  i=$((i + 1))
done

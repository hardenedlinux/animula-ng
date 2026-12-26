#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Side-by-side P-core benchmark comparing default mark-sweep (GC=mas) and
# experimental OBG-NG (GC=obg) on microbenchmarks + a real Scheme workload.
set -eu

top=$(cd "$(dirname "$0")/.." && pwd)
pin=""
if command -v taskset >/dev/null 2>&1; then
  pin="taskset -c 0"
fi

echo "=== 1. Allocation & Event Pause Distribution (pinned to CPU 0) ==="
echo "backend        | workload           | gc      | total           | P50     | P99     | P99.9    | Max"
echo "---------------+--------------------+---------+-----------------+---------+---------+----------+------------"
$pin "$top/build/linux/bench-gc"
$pin "$top/build/linux-obg/bench-gc"

# 2. End-to-end Scheme allocation churn (requires laco).
laco_cmd=""
if [ -x "$top/../../laco/pre-inst-env" ]; then
  laco_cmd="$top/../../laco/pre-inst-env laco"
elif command -v laco >/dev/null 2>&1; then
  laco_cmd="laco"
fi

if [ -n "$laco_cmd" ]; then
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  cat > "$tmp/gc-churn.scm" <<'SCM'
(import (scheme base))
(define (make-list n acc)
  (if (= n 0) acc (make-list (- n 1) (cons n acc))))
(define (sum-list xs acc)
  (if (null? xs) acc (sum-list (cdr xs) (+ acc (car xs)))))
(define live (make-list 2000 '()))
(define (churn rounds acc)
  (if (= rounds 0)
      (+ acc (sum-list live 0))
      (let ((tmp (make-list 200 '())))
        (churn (- rounds 1) (+ acc (car tmp))))))
(churn 400 0)
SCM
  $laco_cmd -o "$tmp/gc-churn.lef" "$tmp/gc-churn.scm" >/dev/null
  echo ""
  echo "=== 2. End-to-End Scheme Allocation Churn (2000 live + 400x200 temp pairs, 5 runs) ==="
  python3 - "$pin" "$top/build/linux/animula-vm" "$top/build/linux-obg/animula-vm" "$tmp/gc-churn.lef" <<'PY'
import shlex, subprocess, sys, time
pin, vm_ms, vm_obg, lef = sys.argv[1:5]
prefix = shlex.split(pin) if pin else []
for name, vm in [("mark-sweep", vm_ms), ("obg-ng    ", vm_obg)]:
    times = []
    out = ""
    for _ in range(5):
        t0 = time.perf_counter()
        r = subprocess.run(prefix + [vm, "--heap=262144", "--print-result", lef],
                           capture_output=True, text=True, check=True)
        t1 = time.perf_counter()
        times.append((t1 - t0) * 1000.0)
        out = r.stdout.strip()
    times.sort()
    print(f"{name} | result={out} | min={times[0]:.2f} ms  median={times[2]:.2f} ms  max={times[4]:.2f} ms")
PY
fi

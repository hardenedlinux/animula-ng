#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# End-to-end test: compiled kernel-tier Scheme policy calling (boom model)
# helpers against a real signed sonicboom-lite dual-encoder package.
#
# Usage: tests/run-model.sh <animula-vm> [laco-cmd]
set -eu

vm="${1:?usage: tests/run-model.sh <animula-vm> [laco-cmd]}"
laco_cmd="${2:-}"
top=$(cd "$(dirname "$0")/.." && pwd)

if [ -z "$laco_cmd" ]; then
  if [ -x "$top/../../laco/pre-inst-env" ]; then
    laco_cmd="$top/../../laco/pre-inst-env laco"
  elif command -v laco >/dev/null 2>&1; then
    laco_cmd="laco"
  else
    echo "[model] skipped (laco not found)"
    exit 0
  fi
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# 1. Build sbl-sign (SPHINCS+-BLAKE2s-128s) and generate signed test packages.
cc -std=gnu11 -O2 -I"$top/sonicboom-lite/include" -I"$top/sonicboom-lite/src" \
  "$top/sonicboom-lite/tools/sbl-sign.c" \
  "$top/sonicboom-lite/src/blake2s.c" \
  "$top/sonicboom-lite/src/spx_b2s.c" -o "$tmp/sbl-sign"
python3 "$top/sonicboom-lite/tests/gen.py" "$tmp/data" "$tmp/sbl-sign" >/dev/null

# Parse the first dual-encoder test case from manifest.txt.
python3 - "$tmp/data" "$tmp/policy.scm" "$tmp/want.txt" <<'PY'
import os, sys

data_dir, scm_out, want_out = sys.argv[1:4]
with open(os.path.join(data_dir, "manifest.txt")) as f:
    for line in f:
        parts = line.strip().split()
        if parts and parts[0] == "dual":
            pkg = parts[1]
            in_file = parts[2]
            scores = [int(x) for x in parts[3:]]
            break
    else:
        raise SystemExit("no dual case in manifest.txt")

with open(os.path.join(data_dir, in_file), "rb") as f:
    raw = f.read()

best_all = max(range(len(scores)), key=lambda i: scores[i])
sub_ids = [5, 1]
best_sub = 0 if scores[sub_ids[0]] >= scores[sub_ids[1]] else 1

bv_lit = "#u8(" + " ".join(str(b) for b in raw) + ")"

scm = f"""(import (scheme base) (boom model))
(define ctx {bv_lit})
(define (main)
  (if (not (model-loaded?))
      (if (and (= (model-cost) 0) (not (model-hash)))
          999
          -1)
      (let* ((c (model-cost))
             (h (model-hash))
             (a (model-choose ctx))
             (s1 (model-choose-ids ctx '(5 1)))
             (s2 (model-choose-ids ctx #(5 1))))
        (if (and (> c 0)
                 (bytevector? h)
                 (= (bytevector-length h) 32)
                 (= a {best_all})
                 (= s1 {best_sub})
                 (= s2 {best_sub}))
            (+ (* a 100) (* s1 10) s2)
            -2))))
(main)
"""
with open(scm_out, "w") as f:
    f.write(scm)
with open(want_out, "w") as f:
    f.write(f"{pkg} {best_all * 100 + best_sub * 10 + best_sub}\n")
PY

read -r pkg want < "$tmp/want.txt"

# 2. Compile the policy for kernel tier via laco.
# shellcheck disable=SC2086
$laco_cmd --tier=kernel -o "$tmp/policy.lef" "$tmp/policy.scm"

# 3. Run without --model: model-loaded? must be #f, returns 999.
out=$("$vm" --tier=kernel --print-result "$tmp/policy.lef")
[ "$out" = "999" ] || { echo "FAIL no-model: got '$out' want '999'" >&2; exit 1; }

# 4. Run with real signed dual package: must match Python reference argmax.
out=$("$vm" --tier=kernel --print-result \
  --model="$tmp/data/$pkg" --model-pubkey="$tmp/data/pub.key" \
  --policy="$tmp/policy.lef")
[ "$out" = "$want" ] || { echo "FAIL dual-model: got '$out' want '$want'" >&2; exit 1; }

# 5. Tampered package must be rejected with exit code 2 (AN_E_SIG).
cp "$tmp/data/$pkg" "$tmp/data/tampered.sbm"
python3 - "$tmp/data/tampered.sbm" <<'PY'
import sys
p = sys.argv[1]
with open(p, "r+b") as f:
    f.seek(80)
    b = f.read(1)
    f.seek(80)
    f.write(bytes([b[0] ^ 0xff]))
PY
if "$vm" --tier=kernel --model="$tmp/data/tampered.sbm" \
   --model-pubkey="$tmp/data/pub.key" --policy="$tmp/policy.lef" >/dev/null 2>&1; then
  echo "FAIL tampered: expected rejection" >&2
  exit 1
fi

echo "[model] pass=3 fail=0 ($pkg -> $want)"

#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Run every tests/corpus/*.lef and compare stdout with *.expected.
# usage: tests/run-corpus.sh <animula-vm> <full|kernel>
# Expected failures are listed (one name per line) in tests/corpus/XFAIL-<tier>.
vm=$1; tier=${2:-full}
dir=$(dirname "$0")/corpus
xfail="$dir/XFAIL-$tier"
pass=0; fail=0; xf=0; xpass=0
for lef in "$dir"/*.lef; do
  n=$(basename "$lef" .lef)
  out=$(mktemp)
  "$vm" --tier="$tier" --budget=10000000 "$lef" > "$out" 2>"$out.err"
  exp="$dir/$n.expected"; [ -f "$exp.ng" ] && exp="$exp.ng"
  if cmp -s "$out" "$exp"; then ok=1; else ok=0; fi
  if [ -f "$xfail" ] && grep -qx "$n" "$xfail"; then
    if [ $ok = 1 ]; then echo "XPASS $n"; xpass=$((xpass+1)); else xf=$((xf+1)); fi
  elif [ $ok = 1 ]; then pass=$((pass+1))
  else
    fail=$((fail+1)); echo "FAIL  $n: $(head -c 200 "$out.err")"
  fi
  rm -f "$out" "$out.err"
done
echo "[$tier] pass=$pass fail=$fail xfail=$xf xpass=$xpass"
[ $fail = 0 ]

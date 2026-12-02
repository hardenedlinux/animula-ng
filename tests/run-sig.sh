#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Test SPHINCS+-BLAKE2s-128s LEFS signing and verification end-to-end.
# usage: tests/run-sig.sh <animula-vm> <animula-sign>
set -u
vm=$1
signer=$2
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

pass=0
fail=0

ok () { pass=$((pass + 1)); }
bad () { echo "FAIL  sig: $1"; fail=$((fail + 1)); }

seed1=000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f
seed2=ff0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f

if "$signer" keygen "$tmp/k1.sk" "$tmp/k1.pk" --seed="$seed1" >/dev/null 2>&1 \
   && "$signer" keygen "$tmp/k2.sk" "$tmp/k2.pk" --seed="$seed2" >/dev/null 2>&1; then
  ok
else
  bad "keygen"
fi

# Sign both a lef with LEFM metadata (learn.lef) and one without (fact.lef).
if "$signer" sign "$tmp/k1.sk" tests/kernel/learn.lef "$tmp/learn.s.lef" \
   && "$signer" sign "$tmp/k1.sk" tests/kernel/fact.lef "$tmp/fact.s.lef" \
   && "$signer" verify "$tmp/k1.pk" "$tmp/learn.s.lef" >/dev/null \
   && "$signer" verify "$tmp/k1.pk" "$tmp/fact.s.lef" >/dev/null; then
  ok
else
  bad "sign + verify"
fi

# Valid signature with metadata runs and returns 72.
out=$("$vm" --tier=kernel --pubkey="$tmp/k1.pk" --print-result "$tmp/learn.s.lef" 2>"$tmp/e")
rc=$?
if [ "$rc" = 0 ] && [ "$out" = "72" ]; then ok; else bad "valid learn.s.lef (rc=$rc out=$out)"; fi

# Valid signature without metadata runs and returns 3628800.
out=$("$vm" --tier=kernel --pubkey="$tmp/k1.pk" --print-result "$tmp/fact.s.lef" 2>"$tmp/e")
rc=$?
if [ "$rc" = 0 ] && [ "$out" = "3628800" ]; then ok; else bad "valid fact.s.lef (rc=$rc out=$out)"; fi

# Signed lef still runs in non-enforcing dev mode (no --pubkey, no --require-sig).
out=$("$vm" --tier=kernel --print-result "$tmp/learn.s.lef" 2>"$tmp/e")
rc=$?
if [ "$rc" = 0 ] && [ "$out" = "72" ]; then ok; else bad "signed lef without pubkey (rc=$rc)"; fi

# Unsigned lef rejected under --require-sig.
"$vm" --tier=kernel --require-sig tests/kernel/learn.lef >/dev/null 2>"$tmp/e"
rc=$?
if [ "$rc" = 2 ] && grep -q "rejected (signature):" "$tmp/e"; then ok; else bad "reject unsigned (rc=$rc)"; fi

# Wrong trusted key rejected.
"$vm" --tier=kernel --pubkey="$tmp/k2.pk" "$tmp/learn.s.lef" >/dev/null 2>"$tmp/e"
rc=$?
if [ "$rc" = 2 ] && grep -q "untrusted signature key" "$tmp/e"; then ok; else bad "reject wrong key (rc=$rc)"; fi

# Tampered bytecode rejected.
cp "$tmp/learn.s.lef" "$tmp/t1.lef"
printf '\xff' | dd of="$tmp/t1.lef" bs=1 seek=25 conv=notrunc 2>/dev/null
"$vm" --tier=kernel --pubkey="$tmp/k1.pk" "$tmp/t1.lef" >/dev/null 2>"$tmp/e"
rc=$?
if [ "$rc" = 2 ] && grep -q "invalid lef signature" "$tmp/e"; then ok; else bad "reject tampered body (rc=$rc)"; fi

# Tampered LEFM metadata rejected (flip a byte just before LEFS).
orig_sz=$(wc -c < tests/kernel/learn.lef)
cp "$tmp/learn.s.lef" "$tmp/t2.lef"
printf 'X' | dd of="$tmp/t2.lef" bs=1 seek=$((orig_sz - 2)) conv=notrunc 2>/dev/null
"$vm" --tier=kernel --pubkey="$tmp/k1.pk" "$tmp/t2.lef" >/dev/null 2>"$tmp/e"
rc=$?
if [ "$rc" = 2 ] && grep -q "invalid lef signature" "$tmp/e"; then ok; else bad "reject tampered meta (rc=$rc)"; fi

# Tampered signature byte rejected.
cp "$tmp/learn.s.lef" "$tmp/t3.lef"
printf '\xaa' | dd of="$tmp/t3.lef" bs=1 seek=$((orig_sz + 40)) conv=notrunc 2>/dev/null
"$vm" --tier=kernel --pubkey="$tmp/k1.pk" "$tmp/t3.lef" >/dev/null 2>"$tmp/e"
rc=$?
if [ "$rc" = 2 ] && grep -q "invalid lef signature" "$tmp/e"; then ok; else bad "reject tampered sig (rc=$rc)"; fi

# Truncated LEFS trailer rejected.
dd if="$tmp/learn.s.lef" of="$tmp/t4.lef" bs=1 count=$((orig_sz + 100)) 2>/dev/null
"$vm" --tier=kernel --pubkey="$tmp/k1.pk" "$tmp/t4.lef" >/dev/null 2>"$tmp/e"
rc=$?
if [ "$rc" = 2 ] && grep -q "malformed signature trailer" "$tmp/e"; then ok; else bad "reject truncated sig (rc=$rc)"; fi

# pubkey-c emits expected macro.
if "$signer" pubkey-c "$tmp/k1.pk" | grep -q "BOOM_TRUSTED_KEY_COUNT 1u"; then ok; else bad "pubkey-c output"; fi

echo "[sig] pass=$pass fail=$fail"
[ "$fail" = 0 ]

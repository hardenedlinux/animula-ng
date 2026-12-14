#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Run the verification harnesses with live progress.
#
#   verify/run.sh               all jobs
#   verify/run.sh cbmc          CBMC jobs only
#   verify/run.sh eva           Eva jobs only
#   verify/run.sh slow          slow jobs (not in "all"), e.g. eva:interp
#   verify/run.sh cbmc:meta eva:learn     selected jobs
#   verify/run.sh --list        list jobs
#
# Environment:
#   TIMEOUT=900          seconds per job
#   EVA_PRECISION=1      Eva precision (higher is slower, fewer alarms)
#   EVA_PROGRAMS="tests/kernel/fact.lef"   programs run by eva:interp
#   EVA_BUDGET=400       instruction budget per program in eva:interp
#   EVA_STRICT=2         2 = fail on any alarm (default); 1 = fail only on
#                        alarms not in verify/baseline/<job>.txt;
#                        0 = report only
#
#   verify/run.sh --baseline eva    record the current alarms as the baseline
#
# Logs and reports go to build/verify/<job>.*; alarms in our own code are
# listed in build/verify/<job>.alarms.
set -u
cd "$(dirname "$0")/.."

TIMEOUT=${TIMEOUT:-900}
EVA_PRECISION=${EVA_PRECISION:-1}
EVA_STRICT=${EVA_STRICT:-2}
BASELINE=0
OUT=build/verify
mkdir -p "$OUT"

DEFS=(-DAN_KERNEL -DAN_SIG -DAN_DISPATCH_SWITCH -I. -Isonicboom-lite/include -Isonicboom-lite/src -I"$OUT")
SBL=(sonicboom-lite/src/learn.c sonicboom-lite/src/blake2s.c)
SBL_MODEL=(sonicboom-lite/src/sbl.c sonicboom-lite/src/plan.c
           sonicboom-lite/src/kern_scalar.c sonicboom-lite/src/blake2s.c
           sonicboom-lite/src/spx_b2s.c)
CORE_ALL=(core/verify.c core/heap.c core/prim.c core/interp.c core/csexp.c
          core/learn.c core/event.c core/sig.c "${SBL[@]}")
CBMC_CHECKS=(--bounds-check --pointer-check --signed-overflow-check
             --unsigned-overflow-check --conversion-check --div-by-zero-check
             --unwinding-assertions --object-bits 12)
SMALL_CSEXP=(-DAN_CSEXP_NODES=8u -DAN_CSEXP_DEPTH=4u)

ALL_JOBS=(cbmc:decode cbmc:header cbmc:csexp cbmc:meta cbmc:pool cbmc:sbl
          eva:csexp eva:load eva:learn eva:heap eva:heap-obg eva:sig eva:model eva:kern)
# not part of "all": the interpreter does not finish in reasonable time at
# EVA_PRECISION=1; run it by name with a large TIMEOUT
SLOW_JOBS=(eva:interp)

describe () {
  case "$1" in
    cbmc:decode) echo "one instruction from arbitrary bytes stays inside its segment" ;;
    cbmc:header) echo "lef header and symbol table on arbitrary bytes" ;;
    cbmc:csexp)  echo "canonical s-expression parser: atoms and links in bounds" ;;
    cbmc:meta)   echo "lef metadata trailer parser" ;;
    cbmc:pool)   echo "boom pool allocator under any alloc/free sequence" ;;
    cbmc:sbl)    echo "sbm package header query and SBLP v2 plan verifier on arbitrary bytes" ;;
    eva:csexp)   echo "s-expression parser on unknown input" ;;
    eva:load)    echo "loader + verifier + IR translation on an unknown lef" ;;
    eva:learn)   echo "learning-state helpers, unknown arguments, forged handles" ;;
    eva:heap)    echo "GC heap (default mark-sweep): unknown allocations, roots and collections" ;;
    eva:heap-obg) echo "GC heap (experimental OBG-NG): caches, write barriers, incremental GC, scratch" ;;
    eva:sig)     echo "SPHINCS+-BLAKE2s-128s signature verifier on unknown input" ;;
    eva:model)   echo "read-only model slot, SBLP v2 plan verifier, and model helpers (145..149)" ;;
    eva:kern)    echo "SBLP v2 Qwen2.5-0.5B fixed-point scalar kernels on unknown inputs" ;;
    eva:interp)  echo "interpreter running the kernel-tier test programs" ;;
  esac
}

# command line for a job, in the global array CMD
job_cmd () {
  local eva=(frama-c -c11 -machdep x86_64 -eva -eva-precision "$EVA_PRECISION"
             -eva-warn-undefined-pointer-comparison none
             -eva-malloc-functions os_malloc -eva-split-return auto
             -eva-builtin an_memset:Frama_C_memset,an_memcpy:Frama_C_memcpy
             -eva-show-progress)
  local cpp=()
  local d
  for d in "${DEFS[@]}"; do cpp+=(-cpp-extra-args="$d"); done
  case "$1" in
    cbmc:decode)
      CMD=(cbmc "${DEFS[@]}" "${CBMC_CHECKS[@]}" --unwind 16
           verify/cbmc/decode.c core/heap.c verify/vos_stub.c) ;;
    cbmc:header)
      CMD=(cbmc "${DEFS[@]}" "${CBMC_CHECKS[@]}" --unwind 24
           verify/cbmc/header.c core/heap.c verify/vos_stub.c) ;;
    cbmc:csexp)
      CMD=(cbmc "${DEFS[@]}" "${SMALL_CSEXP[@]}" -DCSEXP_LEN=10
           "${CBMC_CHECKS[@]}" --unwind 14
           verify/cbmc/csexp.c core/heap.c core/csexp.c verify/vos_stub.c) ;;
    cbmc:meta)
      CMD=(cbmc "${DEFS[@]}" "${SMALL_CSEXP[@]}" -DMETA_LEN=10
           "${CBMC_CHECKS[@]}" --unwind 18
           verify/cbmc/meta.c core/heap.c core/csexp.c verify/vos_stub.c) ;;
    cbmc:pool)
      CMD=(cbmc "${DEFS[@]}" "${CBMC_CHECKS[@]}" --unwind 10
           verify/cbmc/pool.c vos/boom/boom_pool.c) ;;
    cbmc:sbl)
      CMD=(cbmc "${DEFS[@]}" "${CBMC_CHECKS[@]}" --unwind 8
           verify/cbmc/sbl.c sonicboom-lite/src/sbl.c sonicboom-lite/src/plan.c
           sonicboom-lite/src/kern_scalar.c sonicboom-lite/src/blake2s.c
           sonicboom-lite/src/spx_b2s.c) ;;
    eva:csexp)
      CMD=("${eva[@]}" "${cpp[@]}"
           verify/eva/csexp.c core/csexp.c core/heap.c verify/vos_stub.c) ;;
    eva:load)
      CMD=("${eva[@]}" "${cpp[@]}" -cpp-extra-args=-DEVA_LEN=40
           -eva-slevel-function an_strlcpy:65
           -eva-slevel-function an_set_err:65
           verify/eva/load.c "${CORE_ALL[@]}" verify/vos_stub.c) ;;
    eva:learn)
      CMD=("${eva[@]}" "${cpp[@]}" -eva-slevel-function sbl_blake2s:65
           -eva-domains-function equality:sbl_div_round
           verify/eva/learn.c core/learn.c core/event.c core/csexp.c
           core/heap.c core/prim.c "${SBL[@]}" verify/vos_stub.c) ;;
    eva:heap)
      CMD=("${eva[@]}" "${cpp[@]}"
           verify/eva/heap.c core/heap.c verify/vos_stub.c) ;;
    eva:heap-obg)
      CMD=("${eva[@]}" "${cpp[@]}" -cpp-extra-args=-DAN_GC_OBG
           verify/eva/heap_obg.c core/heap.c verify/vos_stub.c) ;;
    eva:sig)
      CMD=("${eva[@]}" "${cpp[@]}" -eva-slevel-function sbl_blake2s:140
           verify/eva/sig.c core/sig.c core/heap.c sonicboom-lite/src/blake2s.c
           verify/vos_stub.c) ;;
    eva:model)
      CMD=("${eva[@]}" "${cpp[@]}" -cpp-extra-args=-DAN_MODEL
           -eva-domains-function equality:sbl_div_round
           verify/eva/model.c core/model.c core/learn.c core/event.c
           core/csexp.c core/heap.c core/prim.c
           sonicboom-lite/src/learn.c "${SBL_MODEL[@]}" verify/vos_stub.c) ;;
    eva:kern)
      CMD=(frama-c -c11 -machdep x86_64 -eva -eva-precision "$EVA_PRECISION"
           -eva-auto-loop-unroll 32
           -eva-warn-undefined-pointer-comparison none
           -eva-split-return auto -eva-show-progress
           "${cpp[@]}" -eva-domains-function equality:sbl_div_round
           verify/eva/kern.c sonicboom-lite/src/kern_scalar.c) ;;
    eva:interp)
      # shellcheck disable=SC2086
      verify/embed-programs.sh "$OUT/programs.h" \
        ${EVA_PROGRAMS:-tests/kernel/fact.lef}
      CMD=("${eva[@]}" "${cpp[@]}" -cpp-extra-args=-DEVA_BUDGET="${EVA_BUDGET:-400}u"
           verify/eva/interp.c "${CORE_ALL[@]}" verify/vos_stub.c) ;;
    *) return 1 ;;
  esac
  if [[ $1 == eva:* ]]; then
    CMD+=(-then -report-csv "$OUT/${1/:/-}.csv")
  fi
}

# ------------------------------------------------------------ results

# file <TAB> function <TAB> kind <TAB> property, from an .alarms file
alarm_keys () {
  awk -F '\t' '{ f = $1; sub(/:[0-9]+$/, "", f); print f "\t" $2 "\t" $3 "\t" $5 }' "$1" | sort -u
}

hint () {
  case "$1" in
    initialization) echo "read of a possibly uninitialized value: initialize it, or state the invariant that makes it initialized (ACSL assert/loop invariant); if the harness leaves it unknown on purpose, fix the harness" ;;
    mem_access) echo "pointer or index not proved in bounds: add the bounds check the code relies on, or an ACSL requires/assert stating it; if the check exists but Eva loses it, raise precision for that function (-eva-slevel-function f:N) or split the state (-eva-split-return / -eva-partition-value)" ;;
    index_bound) echo "array index not proved in range: same as mem_access" ;;
    overflow|signed_overflow|unsigned_overflow) echo "arithmetic may overflow: check the range, or use explicit wrapping on unsigned types where wrap is intended" ;;
    division_by_zero) echo "divisor may be zero: add the check" ;;
    dangling_pointer) echo "pointer may refer to freed or out-of-scope memory: usually a real issue or a harness stub problem; look first" ;;
    bool_value) echo "_Bool holding a value other than 0/1: usually from unknown harness memory; make the harness produce valid bools" ;;
    precondition*) echo "a callee's ACSL precondition (often Frama-C libc or Frama_C_* builtins in the harness) is not met: fix the call or the harness" ;;
    *) echo "see verify/TRIAGE.md" ;;
  esac
}

# markdown report for a job: grouped counts, new alarms with source, hints
write_report () {
  local job=$1 base=$2 bl=$3 r="$2.report.md"
  {
    echo "# $job: Eva alarms"
    echo
    echo "$(describe "$job")."
    echo "Open: $(wc -l < "$base.alarms"); not in baseline \`$bl\`: $(wc -l < "$base.new");"
    echo "fixed since baseline: $(wc -l < "$base.fixed"). Workflow: verify/TRIAGE.md."
    echo
    echo "## By function and kind"
    echo
    echo "| count | function | kind | file |"
    echo "|---|---|---|---|"
    awk -F '\t' '{ f = $1; sub(/:[0-9]+$/, "", f); print $2 "\t" $3 "\t" f }' "$base.alarms" \
      | sort | uniq -c | sort -rn \
      | awk '{ c = $1; sub(/^ *[0-9]+ /, ""); split($0, a, "\t");
               printf "| %d | %s | %s | %s |\n", c, a[1], a[2], a[3] }'
    echo
    echo "## What each kind means here"
    echo
    cut -f3 "$base.alarms" | sort -u | while read -r k; do
      echo "* **$k**: $(hint "$k")"
    done
    echo
    if [ -s "$base.new" ]; then
      echo "## Alarms not in the baseline (fix these first)"
      local keys="$base.new"
    else
      echo "## All alarms"
      local keys="$base.keys"
    fi
    echo
    # list each alarm with its source line
    awk -F '\t' 'NR == FNR { want[$0] = 1; next }
        { f = $1; sub(/:[0-9]+$/, "", f); k = f "\t" $2 "\t" $3 "\t" $5
          if (k in want) print }' "$keys" "$base.alarms" \
    | while IFS=$'\t' read -r loc fn kind status prop; do
        local file=${loc%:*} line=${loc##*:} src=""
        [ -f "$file" ] && src=$(sed -n "${line}p" "$file" | sed 's/^[[:space:]]*//')
        echo "* \`$loc\` in \`$fn\` [$kind, $status]: \`$prop\`"
        [ -n "$src" ] && echo "  source: \`$src\`"
      done
  } > "$r"
}

# sets RESULT (ok|fail|alarms|timeout) and DETAIL
judge () {
  local job=$1 code=$2 log=$3
  local base="$OUT/${job/:/-}"
  if [ "$code" = 124 ] || [ "$code" = 137 ]; then
    RESULT=timeout
    DETAIL="no result after ${TIMEOUT}s"
    [ "$code" = 137 ] && DETAIL="killed (out of memory?)"
    return
  fi
  if [[ $job == cbmc:* ]]; then
    local summary
    summary=$(grep -E '^\*\* [0-9]+ of [0-9]+ failed' "$log" | tail -1)
    if grep -q '^VERIFICATION SUCCESSFUL$' "$log"; then
      RESULT=ok
      DETAIL=$(echo "$summary" | sed -E 's/\*\* 0 of ([0-9]+) failed.*/all \1 properties hold/')
    else
      RESULT=fail
      grep -E 'FAILURE$' "$log" | sed 's/^ *//' > "$base.alarms"
      DETAIL="${summary#\*\* }; see $base.alarms"
    fi
    return
  fi
  # Eva
  local csv="$base.csv"
  if [ "$code" != 0 ] || [ ! -s "$csv" ]; then
    RESULT=fail
    DETAIL="frama-c failed (exit $code); see $log"
    return
  fi
  # report columns: directory file line function kind status property
  if [ "$(head -1 "$csv" | cut -f6)" != status ]; then
    RESULT=fail
    DETAIL="unexpected Frama-C report format in $csv"
    return
  fi
  # Count only animula-ng's own code, not Frama-C's libc model.
  # one alarm per line: path:line <TAB> function <TAB> kind <TAB> status <TAB> property
  awk -F '\t' 'NR > 1 && $1 !~ /FRAMAC_SHARE/ &&
      ($6 == "Unknown" || $6 == "Invalid" || $6 == "Partially proven") {
        d = $1; sub(/^\.\/?/, "", d); f = (d == "" || d == ".") ? $2 : d "/" $2
        printf "%s:%s\t%s\t%s\t%s\t%s\n", f, $3, $4, $5, $6, $7 }' "$csv" \
    | sort -u > "$base.alarms"
  local valid open new fixed bl="verify/baseline/${job/:/-}.txt"
  valid=$(awk -F '\t' 'NR > 1 && $1 !~ /FRAMAC_SHARE/ && $6 == "Valid"' "$csv" | wc -l)
  open=$(wc -l < "$base.alarms")
  # baseline key: file, function, kind, property (no line numbers, so that
  # unrelated edits do not make known alarms look new)
  alarm_keys "$base.alarms" > "$base.keys"
  if [ "$BASELINE" = 1 ]; then
    mkdir -p verify/baseline
    cp "$base.keys" "$bl"
  fi
  comm -13 <(sort -u "$bl" 2>/dev/null) "$base.keys" > "$base.new"
  comm -23 <(sort -u "$bl" 2>/dev/null) "$base.keys" > "$base.fixed"
  new=$(wc -l < "$base.new")
  fixed=$(wc -l < "$base.fixed")
  write_report "$job" "$base" "$bl"
  if [ "$open" -eq 0 ]; then
    RESULT=ok
    DETAIL="$valid valid, no alarms"
  elif [ "$new" -eq 0 ] && [ "$EVA_STRICT" != 2 ]; then
    RESULT=known
    DETAIL="$open known alarms (baseline)"
  else
    RESULT=alarms
    DETAIL="$open open, $new not in baseline"
  fi
  [ "$fixed" -gt 0 ] && DETAIL="$DETAIL, $fixed fixed (run: make eva-baseline)"
  DETAIL="$DETAIL; report: $base.report.md"
}

# ------------------------------------------------------------ progress

TTY=0
[ -t 1 ] && TTY=1
COLS=$( (tput cols 2>/dev/null || echo 100) | head -1)

phase_of () {
  # last informative line of the log, shortened
  local job=$1 log=$2 line src
  # ignore a last line that is still being written
  src=$(cat "$log" 2>/dev/null)
  [ -n "$(tail -c1 "$log" 2>/dev/null)" ] && src=$(printf '%s\n' "$src" | sed '$d')
  if [[ $job == eva:* ]]; then
    line=$(printf '%s\n' "$src" | grep -E '^\[eva\] (computing for function|Analyzing|done for function|.*merge loop)' \
             | tail -1 | sed -E 's/^\[eva\] //; s/computing for function /in /; s/ <-.*//')
  else
    line=$(printf '%s\n' "$src" | grep -vE '^\s*$' | tail -1)
  fi
  echo "${line:0:$((COLS - 40))}"
}

fmt_time () { printf '%d:%02d' $(($1 / 60)) $(($1 % 60)); }

run_job () {
  local idx=$1 total=$2 job=$3
  local log="$OUT/${job/:/-}.log"
  local start=$SECONDS spin='|/-\' i=0 pid code
  job_cmd "$job" || { echo "unknown job $job" >&2; return 2; }
  printf '[%d/%d] %-12s %s\n' "$idx" "$total" "$job" "$(describe "$job")"
  timeout --kill-after=10 "$TIMEOUT" "${CMD[@]}" > "$log" 2>&1 &
  pid=$!
  while kill -0 "$pid" 2>/dev/null; do
    if [ $TTY = 1 ]; then
      printf '\r\033[K       %s %s  %s' "${spin:i++%4:1}" \
        "$(fmt_time $((SECONDS - start)))" "$(phase_of "$job" "$log")"
    fi
    sleep 1
  done
  wait "$pid"
  code=$?
  judge "$job" "$code" "$log"
  local mark
  case $RESULT in
    ok) mark='ok     ' ;;
    known) mark='known  ' ;;
    alarms) mark='ALARMS ' ;;
    timeout) mark='TIMEOUT' ;;
    *) mark='FAIL   ' ;;
  esac
  [ $TTY = 1 ] && printf '\r\033[K'
  printf '       %s %s  %s\n' "$mark" "$(fmt_time $((SECONDS - start)))" "$DETAIL"
  SUMMARY+=("$(printf '%-12s %-7s %6s  %s' "$job" "$RESULT" "$(fmt_time $((SECONDS - start)))" "$DETAIL")")
  case $RESULT in
    ok|known) return 0 ;;
    alarms) [ "$EVA_STRICT" != 0 ] && return 1 || return 0 ;;
    *) return 1 ;;
  esac
}

# ------------------------------------------------------------ main

if [ "${1:-}" = "--baseline" ]; then
  BASELINE=1
  shift
fi

if [ "${1:-}" = "--list" ]; then
  for j in "${ALL_JOBS[@]}"; do printf '%-12s %s\n' "$j" "$(describe "$j")"; done
  for j in "${SLOW_JOBS[@]}"; do printf '%-12s %s (slow)\n' "$j" "$(describe "$j")"; done
  exit 0
fi

JOBS=()
if [ $# -eq 0 ] || [ "$1" = all ]; then
  JOBS=("${ALL_JOBS[@]}")
else
  for a in "$@"; do
    case $a in
      slow) JOBS+=("${SLOW_JOBS[@]}") ;;
      cbmc|eva) for j in "${ALL_JOBS[@]}"; do [[ $j == $a:* ]] && JOBS+=("$j"); done ;;
      *) JOBS+=("$a") ;;
    esac
  done
fi

SUMMARY=()
failed=0
n=0
for job in "${JOBS[@]}"; do
  n=$((n + 1))
  run_job "$n" "${#JOBS[@]}" "$job" || failed=$((failed + 1))
done

echo
echo "summary (TIMEOUT=${TIMEOUT}s, EVA_PRECISION=$EVA_PRECISION, EVA_STRICT=$EVA_STRICT)"
for s in "${SUMMARY[@]}"; do echo "  $s"; done
if [ $failed -ne 0 ]; then
  echo
  echo "failed; each job's report.md lists the alarms with source lines and"
  echo "what to do; the workflow is in verify/TRIAGE.md"
fi
[ $failed -eq 0 ]

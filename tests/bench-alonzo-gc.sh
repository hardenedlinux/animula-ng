#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Reproducible bare-metal cycle-accurate (k_cycle_get_32) OBG-NG benchmark
# runner for the Animula Alonzo (STM32F411, 96 MHz Cortex-M4) firmware.
set -eu

top=$(cd "$(dirname "$0")/.." && pwd)
cli="$top/build/animula-cli"
use_ble=0
port="/dev/ttyACM0"
addr=""

while [ "$#" -gt 0 ]; do
  case "$1" in
    --ble)
      use_ble=1
      ;;
    --addr)
      shift
      addr="$1"
      ;;
    --port)
      shift
      port="$1"
      ;;
    --help|-h)
      cat <<'EOF'
usage: sh tests/bench-alonzo-gc.sh [--port /dev/ttyACM0 | --ble --addr MAC]

Runs the firmware (gc-bench) and (info) commands via build/animula-cli REPL
with explicit drain delays so all 8 scenarios (including rt6-occ-92pct) are
captured cleanly without truncation.
EOF
      exit 0
      ;;
    *)
      echo "error: unknown option '$1'" >&2
      echo "usage: sh tests/bench-alonzo-gc.sh [--port /dev/ttyACM0 | --ble --addr MAC]" >&2
      exit 1
      ;;
  esac
  shift
done

if [ ! -x "$cli" ]; then
  echo "error: $cli not found (run 'make animula-cli' first)" >&2
  exit 1
fi

if [ "$use_ble" -eq 1 ]; then
  if [ -n "$addr" ]; then
    (
      printf '(gc-bench)\n'
      sleep 4
      printf '(info)\n'
      sleep 1
      printf ':quit\n'
    ) | "$cli" --ble --addr "$addr" repl
  else
    (
      printf '(gc-bench)\n'
      sleep 4
      printf '(info)\n'
      sleep 1
      printf ':quit\n'
    ) | "$cli" --ble repl
  fi
else
  (
    printf '(gc-bench)\n'
    sleep 4
    printf '(info)\n'
    sleep 1
    printf ':quit\n'
  ) | "$cli" --port "$port" repl
fi

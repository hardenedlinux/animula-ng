#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Startup and RCU hot-reload helper for animula-boom.service.
# Uses boomctl (zero-dependency C CLI) over plain open/write/close devices
# (/dev/animula-boom-model and /dev/animula-boom-ctl); no ioctl required.

set -eu

BOOM_CONF="${BOOM_CONF:-/etc/animula-boom/animula-boom.conf}"
if [ -r "$BOOM_CONF" ]; then
  # shellcheck disable=SC1090
  . "$BOOM_CONF"
fi

BOOM_MODULE="${BOOM_MODULE:-animula_boom}"
BOOM_MOD_ARGS="${BOOM_MOD_ARGS:-}"
BOOM_MODEL="${BOOM_MODEL:-}"
BOOM_POLICY="${BOOM_POLICY:-}"
BOOM_CTL_DEV="${BOOM_CTL_DEV:-/dev/animula-boom-ctl}"
BOOM_MODEL_DEV="${BOOM_MODEL_DEV:-/dev/animula-boom-model}"
BOOM_SYSFS_DIR="${BOOM_SYSFS_DIR:-/sys/kernel/animula-boom}"
BOOM_BIN="${BOOM_BIN:-/usr/sbin/boomctl}"
BOOM_UNLOAD_ON_STOP="${BOOM_UNLOAD_ON_STOP:-0}"

die() {
  printf 'animula-boom-start: %s\n' "$*" >&2
  exit 1
}

wait_for_dev() {
  dev="$1"
  i=0
  while [ "$i" -lt 50 ]; do
    [ -c "$dev" ] && return 0
    sleep 0.1
    i=$((i + 1))
  done
  return 1
}

ensure_module() {
  if [ -c "$BOOM_CTL_DEV" ]; then
    return 0
  fi
  case "$BOOM_MODULE" in
    */*|*.ko)
      [ -r "$BOOM_MODULE" ] || die "module file not found: $BOOM_MODULE"
      # Intentional word splitting for module_param key=val arguments.
      # shellcheck disable=SC2086
      insmod "$BOOM_MODULE" $BOOM_MOD_ARGS
      ;;
    *)
      # shellcheck disable=SC2086
      modprobe "$BOOM_MODULE" $BOOM_MOD_ARGS
      ;;
  esac
  wait_for_dev "$BOOM_CTL_DEV" || die "timed out waiting for $BOOM_CTL_DEV"
}

require_boomctl() {
  if [ -x "$BOOM_BIN" ]; then
    return 0
  fi
  if command -v boomctl >/dev/null 2>&1; then
    BOOM_BIN="$(command -v boomctl)"
    return 0
  fi
  die "boomctl not found at '$BOOM_BIN' (build with 'make boomctl')"
}

load_artifacts() {
  require_boomctl

  if [ -n "$BOOM_MODEL" ]; then
    [ -r "$BOOM_MODEL" ] || die "model file not readable: $BOOM_MODEL"
    [ -c "$BOOM_MODEL_DEV" ] || die "model device not present: $BOOM_MODEL_DEV"
    "$BOOM_BIN" load-model "$BOOM_MODEL" "$BOOM_MODEL_DEV"
  fi

  if [ -n "$BOOM_POLICY" ]; then
    [ -r "$BOOM_POLICY" ] || die "policy file not readable: $BOOM_POLICY"
    [ -c "$BOOM_CTL_DEV" ] || die "ctl device not present: $BOOM_CTL_DEV"
    "$BOOM_BIN" load-policy "$BOOM_POLICY" "$BOOM_CTL_DEV"
  fi
}

cmd_start() {
  ensure_module
  load_artifacts
}

cmd_reload() {
  [ -c "$BOOM_CTL_DEV" ] || die "$BOOM_CTL_DEV not present (module not loaded?)"
  load_artifacts
}

cmd_stop() {
  if [ "$BOOM_UNLOAD_ON_STOP" = "1" ]; then
    rmmod animula_boom
  fi
}

cmd_status() {
  if [ -x "$BOOM_BIN" ]; then
    exec "$BOOM_BIN" status "$BOOM_SYSFS_DIR"
  fi
  for attr in version status last_error; do
    if [ -r "$BOOM_SYSFS_DIR/$attr" ]; then
      printf '%s: ' "$attr"
      cat "$BOOM_SYSFS_DIR/$attr"
    fi
  done
}

usage() {
  printf 'Usage: %s {start|reload|stop|status}\n' "$0" >&2
  exit 2
}

case "${1:-}" in
  start)  cmd_start ;;
  reload) cmd_reload ;;
  stop)   cmd_stop ;;
  status) cmd_status ;;
  *)      usage ;;
esac

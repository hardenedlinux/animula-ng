#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Frama-C Eva jobs; see verify/run.sh and verify/README.md.
exec "$(dirname "$0")/run.sh" eva "$@"

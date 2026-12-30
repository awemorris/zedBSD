#!/bin/sh
# Builds and runs tests/cloud-local-host-test.c: the files not synced moved
# into the home, dropped and renamed (local.c, control.c), against the same
# daemon, fake kernel and fake services as tests/cloud-run-host-test.sh.
#
#   sh tests/cloud-local-host-test.sh OUTDIR
#
# The last line is "cloud-local: PASS" or "cloud-local: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CLOUD_RUN_LIMIT=1800 CLOUD_DAEMON_TEST=cloud-local exec sh "$ROOT/tests/cloud-run-host-test.sh" "$1"

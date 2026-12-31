#!/bin/sh
# Builds and runs tests/cloud-leave-host-test.c: an account taken away while
# files have not reached the service (leave.c), against the same daemon, fake
# kernel and fake services as tests/cloud-run-host-test.sh.  The copy into
# the home can be made to run out of space.
#
#   sh tests/cloud-leave-host-test.sh OUTDIR
#
# The last line is "cloud-leave: PASS" or "cloud-leave: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CLOUD_RUN_LIMIT=1800 CLOUD_DAEMON_TEST=cloud-leave CLOUD_KEEP_FLAGS=-DOL_KEEP_TEST_HOOKS \
	exec sh "$ROOT/tests/cloud-run-host-test.sh" "$1"

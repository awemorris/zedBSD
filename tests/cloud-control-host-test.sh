#!/bin/sh
# Builds and runs tests/cloud-control-host-test.c: what the windows ask of the
# cloudsync daemon over its control socket, against the same daemon, fake
# kernel and fake services as tests/cloud-run-host-test.sh.
#
#   sh tests/cloud-control-host-test.sh OUTDIR
#
# The last line is "cloud-control: PASS" or "cloud-control: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CLOUD_DAEMON_TEST=cloud-control exec sh "$ROOT/tests/cloud-run-host-test.sh" "$1"

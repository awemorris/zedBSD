#!/bin/sh
# Builds and runs tests/cloud-stream-host-test.c: the stream socket of the
# cloudsync daemon (stream.c, stream-serve.c), against the same daemon, fake
# kernel and fake services as tests/cloud-run-host-test.sh.
#
#   sh tests/cloud-stream-host-test.sh OUTDIR
#
# CLOUD_RUN_SANITIZE=thread builds it for ThreadSanitizer.  The last line is
# "cloud-stream: PASS" or "cloud-stream: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CLOUD_STREAM_FLAGS="-include $ROOT/tests/cloud-stream-host.h"
export CLOUD_STREAM_FLAGS
# The test makes an account's end late, and counts the rounds the stream wakes.
CLOUD_STREAM_LINK="-Wl,--wrap=cl_run_end -Wl,--wrap=cl_run_stream_changed"
export CLOUD_STREAM_LINK
CLOUD_DAEMON_TEST=cloud-stream exec sh "$ROOT/tests/cloud-run-host-test.sh" "$1"

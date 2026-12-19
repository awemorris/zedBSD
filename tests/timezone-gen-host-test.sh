#!/bin/sh
# Runs tests/timezone-gen-host-test.py, the host test of the zone table tool.
#
#   sh tests/timezone-gen-host-test.sh [WORKDIR]
#
# WORKDIR is where the test files go (default build/tmp/timezone-gen).  The
# last line is `timezone-gen-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
exec timeout 300 /usr/bin/python3 "$ROOT/tests/timezone-gen-host-test.py" "$@"

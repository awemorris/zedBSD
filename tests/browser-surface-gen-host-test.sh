#!/bin/sh
# Runs tests/browser-surface-gen-host-test.py, the host test of the tool that writes the table of the
# interfaces the global object holds without the prelude.
#
#   sh tests/browser-surface-gen-host-test.sh [WORKDIR]
#
# WORKDIR is where the test files go (default build/tmp/browser-surface-gen).  The last line is
# `browser-surface-gen-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
exec timeout 300 /usr/bin/python3 "$ROOT/tests/browser-surface-gen-host-test.py" "$@"

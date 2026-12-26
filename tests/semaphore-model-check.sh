#!/bin/sh
# Builds and runs the exhaustive semaphore protocol model checker.
#
#   sh tests/semaphore-model-check.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/semaphore-model-check.XXXXXX")}
mkdir -p "$WORK"

cc -Wall -Wextra -Werror -O2 -g \
	"$ROOT/tests/semaphore-model-check.c" \
	-o "$WORK/semaphore-model-check"

timeout 60 "$WORK/semaphore-model-check"

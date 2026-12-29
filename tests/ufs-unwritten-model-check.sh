#!/bin/sh
# Builds and runs the exhaustive model of how a read decides that no
# unwritten page run remains in the journal tables
# (tests/ufs-unwritten-model-check.c).
#
#   sh tests/ufs-unwritten-model-check.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/ufs-unwritten-model.XXXXXX")}
mkdir -p "$WORK"

cc -std=gnu11 -Wall -Wextra -Werror -O2 -g \
	"$ROOT/tests/ufs-unwritten-model-check.c" \
	-o "$WORK/ufs-unwritten-model-check"

timeout 60 "$WORK/ufs-unwritten-model-check"

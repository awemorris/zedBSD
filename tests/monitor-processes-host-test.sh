#!/bin/sh
# Builds and runs the host check of the System Monitor's process list
# (processes.c) with a reader of the test's own and kill() taken over, under
# ASan and UBSan.
#
#   sh tests/monitor-processes-host-test.sh [WORKDIR [SOURCEDIR]]
#
# SOURCEDIR holds userland/desktop/monitor/processes.c to build instead of
# the tree's (a copy to show what the check catches).
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/monitor-processes}
SOURCES=${2:-.}
CC=${CC:-cc}
FLAGS="-std=gnu11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Iuserland/desktop/monitor"

mkdir -p "$WORK"
cd "$ROOT"
$CC $FLAGS -Wl,--wrap=kill tests/monitor-processes-host-test.c "$SOURCES/userland/desktop/monitor/processes.c" -o "$WORK/processes"
"$WORK/processes" > "$WORK/processes.log" || { grep -v '^ZMON' "$WORK/processes.log"; exit 1; }
grep -v '^ZMON' "$WORK/processes.log"

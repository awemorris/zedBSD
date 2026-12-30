#!/bin/sh
# Builds and runs tests/calendarsync-graph-rule-host-test.c against the
# recurrence of Microsoft Graph (calendarsync/graph-rule.c) and the small
# parts of a URL (libonline/link.c).
#
#   sh tests/calendarsync-graph-rule-host-test.sh [OUTDIR]
#
# The last line is `calendarsync-graph-rule: PASS` or
# `calendarsync-graph-rule: FAIL (N)`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendarsync-graph-rule}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core

mkdir -p "$OUT" || exit 2

$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" \
	"$ROOT/tests/calendarsync-graph-rule-host-test.c" \
	"$ROOT/userland/desktop/calendarsync/graph-rule.c" \
	"$ROOT/userland/desktop/libonline/link.c" \
	"$CORE/recur.c" \
	"$CORE/zone.c" \
	"$CORE/zone-data.c" \
	"$CORE/windows-zones.c" \
	"$CORE/ical.c" \
	"$ROOT/userland/desktop/libonline/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	-pthread -o "$OUT/calendarsync-graph-rule-host-test" || exit 2

exec timeout 300 "$OUT/calendarsync-graph-rule-host-test"

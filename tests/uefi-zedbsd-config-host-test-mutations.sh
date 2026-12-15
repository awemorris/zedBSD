#!/bin/sh
# Mutation check of tests/uefi-zedbsd-config-host-test.c.
#
#   sh tests/uefi-zedbsd-config-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of bootloader/uefi/zedbsd-config.c
# or root-config.c; the test, built against the copy, must FAIL.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if any
# mutation survived or did not apply.  The unmutated sources must PASS first.
# CC (default clang) builds it.  Nothing in the tree is changed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
CONFIG=$ROOT/bootloader/uefi/zedbsd-config.c
ROOTCFG=$ROOT/bootloader/uefi/root-config.c
DOC=$ROOT/docs/specs/kernel-boot-parameters.md
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/uefi-zedbsd-config-mut.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
survived=0
n=0

# build_run NAME CONFIG_SOURCE ROOT_SOURCE: builds the test against the two sources and runs it.
build_run() {
	$CC -std=c11 -O1 -Wall -Wextra -Werror -I"$ROOT/include" -I"$ROOT" -I"$ROOT/bootloader/uefi" \
		"$2" "$3" "$ROOT/tests/uefi-zedbsd-config-host-test.c" -o "$WORK/$1" >"$WORK/$1.log" 2>&1 || return 2
	timeout 60 "$WORK/$1" "$DOC" >>"$WORK/$1.log" 2>&1
}

# mutate ID WHICH OLD NEW: replaces the first OLD (an exact string) with NEW in a copy
# of the config source (WHICH=config) or the root-config source (WHICH=root), then runs the test.
mutate() {
	id=$1
	which=$2
	n=$((n + 1))
	if [ "$which" = config ]; then
		src=$CONFIG
		out=$WORK/$id-zedbsd-config.c
	else
		src=$ROOTCFG
		out=$WORK/$id-root-config.c
	fi
	if ! OLD=$3 NEW=$4 SRC=$src OUT=$out /usr/bin/python3 -I -c '
import os
s = open(os.environ["SRC"]).read()
if os.environ["OLD"] not in s:
    raise SystemExit(1)
open(os.environ["OUT"], "w").write(s.replace(os.environ["OLD"], os.environ["NEW"], 1))
'; then
		echo "$id: DID NOT APPLY"
		survived=$((survived + 1))
		return
	fi
	if [ "$which" = config ]; then
		build_run "$id" "$out" "$ROOTCFG"
	else
		build_run "$id" "$CONFIG" "$out"
	fi
	if [ $? -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED"
	fi
}

build_run base "$CONFIG" "$ROOTCFG" || { echo "unmutated sources fail"; cat "$WORK/base.log"; exit 1; }

# m1: a space is a plain byte (the blank check starts at 0x20 instead of 0x21).
mutate m1 config 'if (byte < 0x21U || byte > 0x7eU)' 'if (byte < 0x20U || byte > 0x7eU)'
# m2: a failing first pass leaves the kernel path it already took (the result is not cleared).
mutate m2 config '			error_line_set(error_line, iterator.count);
			configuration_zero(configuration);
			return result;' '			error_line_set(error_line, iterator.count);
			return result;'
# m3: a rejected zedonce.cfg is reported under zedbsd.cfg's name.
mutate m3 root 'rejection_append(rejection->text, sizeof(rejection->text), &used, "zedonce.cfg rejected: ");' 'rejection_append(rejection->text, sizeof(rejection->text), &used, "zedbsd.cfg rejected: ");'
# m4: a rejected zedonce.cfg is not held on the screen.
mutate m4 root 'rejection->hold_seconds = ZBL_UEFI_CONFIG_ONCE_HOLD_SECONDS;' 'rejection->hold_seconds = 0U;'
# m5: the failing line is reported one too high.
mutate m5 config 'error_line_set(error_line, iterator.count);' 'error_line_set(error_line, iterator.count + 1U);'

echo "mutations: $n, survived: $survived"
[ "$survived" -eq 0 ]

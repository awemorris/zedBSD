#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Breaks userland/base/ps/main.c in ways ps-terminal-host-test.c must notice
# and reports each one the test fails on.  Run from the top of the tree with
# TMPDIR set; the work goes under $TMPDIR.  The last line is
# "ps-terminal mutations: PASS" when every one was caught.

set -u
export PATH=/usr/bin:$PATH
work="${TMPDIR:?TMPDIR must be set}/ps-terminal-mutants"
mkdir -p "$work"
source=userland/base/ps/main.c
missed=0

# mutate NAME OLD NEW: replaces the one line OLD with NEW and runs the test.
mutate() {
	name=$1
	old=$2
	new=$3
	file="$work/$name.c"
	OLD=$old NEW=$new /usr/bin/python3 -I - "$source" "$file" <<'PY'
import os, sys
text = open(sys.argv[1]).read()
old, new = os.environ['OLD'], os.environ['NEW']
if text.count(old) != 1:
    sys.exit('mutation target not found exactly once: ' + old)
open(sys.argv[2], 'w').write(text.replace(old, new))
PY
	[ $? -eq 0 ] || { echo "SETUP FAIL $name"; missed=1; return; }
	if ! cc -std=c99 -D_GNU_SOURCE -O1 -Wall -Wextra -Iinclude \
	    -DPS_MAIN_SOURCE="\"$file\"" -Iuserland/base/ps \
	    tests/ps-terminal-host-test.c userland/base/ps/snapshot.c \
	    userland/base/ps/state.c -o "$work/$name" 2>"$work/$name.log"; then
		echo "BUILD FAIL $name (see $work/$name.log)"
		missed=1
		return
	fi

	if "$work/$name" 2>&1 | grep -q '^FAIL'; then
		echo "killed $name"
	else
		echo "SURVIVED $name"
		missed=1
	fi
}

mutate no-tty-prefix \
	'	length = snprintf(path, sizeof(path), "/dev/tty%s", name);' \
	'	length = snprintf(path, sizeof(path), "/dev/%s", name);'
mutate limit-is-columns \
	'	if (width > LINE_MAX) {
		return (size_t)width;
	}' \
	'	return (size_t)width;'
mutate no-utf8-backoff \
	'		while (length > 0 && ((unsigned char)text[length] & 0xC0U) == 0x80U) {
			length--;
		}' \
	''
mutate wide-twice-ignored \
	'	if (wide > 1) {
		return 0;
	}' \
	''
mutate terms-not-selected \
	'		listed = ps_terms_has(&request->terms, info->has_controlling_terminal);' \
	'		listed = 0;'
mutate console-not-ttyv0 \
	'		return ps_term_stat("/dev/ttyv0", device);' \
	'		return ps_term_stat("/dev/console", device);'
mutate bare-terminal-lost \
	'	if (device == 1U) {
		(void)snprintf(buffer, size, "tty");
		return;
	}' \
	''
mutate unknown-number-as-tty \
	'	/* No node has it. */
	(void)snprintf(buffer, size, "?");' \
	'	/* No node has it. */
	(void)snprintf(buffer, size, "tty");'
mutate serial-not-named \
	'			skip = skip || strcmp(entry->d_name, "console") == 0 || strcmp(entry->d_name, "tty") == 0;' \
	'			skip = skip || strcmp(entry->d_name, "console") == 0 || strcmp(entry->d_name, "tty") == 0 || strncmp(entry->d_name, "ttyU", 4) == 0;'
mutate failure-not-recorded \
	'			fprintf(stderr, "ps: %s: unknown terminal\n", item);
			terms->failed = 1;' \
	'			fprintf(stderr, "ps: %s: unknown terminal\n", item);'

if [ $missed -eq 0 ]; then
	echo "ps-terminal mutations: PASS"
else
	echo "ps-terminal mutations: FAIL"
	exit 1
fi

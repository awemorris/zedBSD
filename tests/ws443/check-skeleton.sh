#!/bin/bash
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks that the skeleton of the ACE audio driver keeps its shape.
#
# Usage: BASE=<commit> check-skeleton.sh
#
# BASE is the commit that fixed the headers.  Against it the script checks:
#   - include/drivers/audio/pci-ace.h is unchanged;
#   - src/drivers/audio/ace/ace-internal.h only gained lines (no line of it
#     was removed or changed);
#   - every other src/drivers/audio/ace/*.h lost no line, and every line it
#     gained lies between a "fields: begin" marker and the "fields: end"
#     marker that follows it; a marker line itself cannot be added or removed.
# A file that does not exist at BASE is new and is not compared.  Without
# BASE the comparison is skipped and the script says so.
#
# Independent of BASE it checks:
#   - the markers of every header pair up (begin, end, begin, end ...);
#   - every header compiles on its own, and every .c compiles without a
#     warning, with cc and clang (-std=gnu89 -pedantic -Wall -Wextra -Werror);
#   - sdw-bus-locked.h is included only from sdw-bus.c, sdw-port.c and
#     sdw-port.h.
#
# The last line is "check-skeleton: PASS" or "check-skeleton: FAIL".

set -u

DIR=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$DIR/../.." && pwd)
ACE=src/drivers/audio/ace
BASE=${BASE:-}
status=0

fail() {
	echo "FAIL: $*"
	status=1
}

cd "$ROOT" || { echo "check-skeleton: FAIL"; exit 1; }

# The files at BASE.
have_base() {
	[ -n "$BASE" ] && git cat-file -e "$BASE:$1" 2>/dev/null
}

if [ -n "$BASE" ] && ! git rev-parse --verify --quiet "$BASE^{commit}" >/dev/null; then
	fail "BASE $BASE is not a commit"
	BASE=
fi

if [ -z "$BASE" ]; then
	echo "note: BASE is not set; the comparison with the base is skipped"
fi

# The public header is unchanged.
pub=include/drivers/audio/pci-ace.h
if [ ! -f "$pub" ]; then
	fail "$pub is missing"
elif have_base "$pub"; then
	if ! git diff --quiet "$BASE" -- "$pub"; then
		fail "$pub differs from BASE"
	fi
fi

# Lines of the working file that lie between a begin marker and its end.
# Prints the first and last line numbers of every pair, one per line.
pairs() {
	awk '
	/\/\* fields: begin \*\// { if (open) bad = 1; open = 1; start = NR; next }
	/\/\* fields: end \*\// { if (!open) bad = 1; else print start, NR; open = 0; next }
	END { if (open || bad) print "bad" }
	' "$1"
}

# Compares one header with BASE.  $2 is "add" for the file that may only
# gain lines anywhere, "markers" for the files that may only gain lines
# between the markers.
compare() {
	local file=$1 mode=$2
	local diff removed
	have_base "$file" || return 0
	diff=$(git diff --unified=0 "$BASE" -- "$file") || return 0
	removed=$(printf '%s\n' "$diff" | grep -c '^-[^-]' || true)
	if [ "$removed" -ne 0 ]; then
		fail "$file lost or changed $removed lines"
	fi
	[ "$mode" = "add" ] && return 0
	local ranges
	ranges=$(pairs "$file")
	printf '%s\n' "$diff" | awk -v ranges="$ranges" -v file="$file" '
	BEGIN {
		n = split(ranges, lines, "\n")
		for (i = 1; i <= n; i++) {
			split(lines[i], pair, " ")
			lo[i] = pair[1]; hi[i] = pair[2]
		}
		count = n
		bad = 0
	}
	/^@@/ {
		match($0, /\+[0-9]+/)
		line = substr($0, RSTART + 1, RLENGTH - 1) + 0
		next
	}
	/^\+\+\+/ { next }
	/^\+/ {
		inside = 0
		for (i = 1; i <= count; i++)
			if (line > lo[i] && line < hi[i]) inside = 1
		if (!inside) {
			printf "FAIL: %s:%d: a line added outside the markers: %s\n", file, line, substr($0, 2)
			bad = 1
		}
		line++
	}
	END { exit bad }
	' || status=1
}

# Markers pair up in every header, and the headers keep their shape.
for h in "$ACE"/*.h; do
	name=$(basename "$h")
	out=$(pairs "$h")
	if printf '%s\n' "$out" | grep -q '^bad$'; then
		fail "$h: the fields markers do not pair up"
	fi
	if [ "$name" = "ace-internal.h" ]; then
		compare "$h" add
	else
		compare "$h" markers
	fi
done

# The headers compile on their own, and the sources without a warning.
FLAGS="-std=gnu89 -pedantic -Wall -Wextra -Werror -Wno-long-long -fsyntax-only -I $DIR/fake -isystem include -I $ACE"
jobs=()
for h in "$ACE"/*.h; do
	for cc in cc clang; do
		jobs+=("$cc -x c $h")
	done
done
for c in "$ACE"/*.c; do
	for cc in cc clang; do
		jobs+=("$cc $c")
	done
done
if ! printf '%s\n' "${jobs[@]}" | xargs -P4 -I{} sh -c '
	set -- {}
	cc=$1; shift
	if out=$("$cc" '"$FLAGS"' "$@" 2>&1); then exit 0; fi
	echo "FAIL: $cc $*"; printf "%s\n" "$out" | head -10
	exit 1
'; then
	status=1
fi

# sdw-bus-locked.h has three includers.
includers=$(grep -rlE '#[[:space:]]*include[[:space:]]*["<][^">]*sdw-bus-locked\.h[">]' src include tests/ws443 2>/dev/null | sort)
allowed=$(printf '%s\n' "$ACE/sdw-bus.c" "$ACE/sdw-port.c" "$ACE/sdw-port.h" | sort)
for f in $includers; do
	if ! printf '%s\n' "$allowed" | grep -qx "$f"; then
		fail "$f includes sdw-bus-locked.h; only sdw-bus.c, sdw-port.c and sdw-port.h may"
	fi
done

if [ $status -ne 0 ]; then
	echo "check-skeleton: FAIL"
	exit 1
fi
echo "check-skeleton: PASS"

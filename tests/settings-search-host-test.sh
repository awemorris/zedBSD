#!/bin/sh
# Checks what Settings' search finds in English and in another language
# (the matching cut out of userland/desktop/settings/search.c).
# Last line: settings-search-host-test: PASS or FAIL.
#   sh tests/settings-search-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/settings-search}
CC=${CC:-cc}
mkdir -p "$WORK" || exit 1

# The sizes, the query's words, the declarations and the four functions.
awk '
	/^#define[[:space:]]+SEARCH_WORDS?[[:space:]]/ { print }
	/^struct search_words \{/ { block = 1 }
	block { print; if (/^};/) block = 0 }
	/^static .*search_(split|matches|begins|shown)\(.*;$/ { print }
	/^search_(split|matches|begins|shown)\($/ {
		print (/split/ ? "static void" : "static int")
		on = 1
	}
	on { print; if (/^}/) on = 0 }
' "$ROOT/userland/desktop/settings/search.c" >"$WORK/settings-search.inc"

if ! "$CC" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$WORK" "$ROOT/tests/settings-search-host-test.c" -o "$WORK/test"; then
	echo "settings-search-host-test: FAIL (build)"
	exit 1
fi

timeout 60 "$WORK/test"

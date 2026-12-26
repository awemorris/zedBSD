#!/bin/sh
# Builds zedBSD sh on the host and verifies character-level IFS field
# splitting, "$*" joining, and read splitting with multibyte UTF-8 characters,
# invalid byte sequences, and ASCII/quoted/empty/C-locale guard cases.
#
#   sh tests/sh-ifs-multibyte-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp" || exit 2
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK" || exit 2
else
	WORK=$(mktemp -d "$ROOT/build/tmp/sh-ifs-mb.XXXXXX") || exit 2
fi
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"
SH="$WORK/sh"
mkdir -p "$WORK/shim/uapi" "$WORK/obj" || exit 2

printf '#define KERN_CONSOLE_CLEAR 0\n' > "$WORK/shim/uapi/console.h"
printf '#include <stdio_ext.h>\n#define fpurge __fpurge\n' > "$WORK/shim/compat.h"

objects=
for source in "$ROOT/userland/base/sh"/*.c; do
	object="$WORK/obj/$(basename "$source" .c).o"
	cc -g -O1 -Wall -Wextra -Werror -std=gnu11 -D_GNU_SOURCE \
		-include stdio.h -include stddef.h -include "$WORK/shim/compat.h" \
		-I"$WORK/shim" -I"$ROOT" -c "$source" -o "$object" || exit 2
	objects="$objects $object"
done
cc $objects -lreadline -o "$SH" || exit 2

bad=0
all=0
check() {
	name=$1
	want=$2
	got=$3
	all=$((all + 1))
	if [ "$want" != "$got" ]; then
		bad=$((bad + 1))
		echo "FAIL $name: want [$want] got [$got]"
	fi
}

run_utf8() {
	timeout 20 env -i PATH=/usr/bin:/bin LANG=C.UTF-8 "$SH" -c "$1" 2>&1
}

# 1. Non-ASCII IFS=é does not split on à (same first byte 0xC3), splits on é.
check "split-e-acute" "2:[aàb][c]" "$(run_utf8 'IFS=$(printf "\303\251"); x=$(printf "a\303\240b\303\251c"); set -- $x; printf "%d:[%s][%s]" "$#" "$1" "$2"')"
check "read-e-acute" "[aàb][c][]" "$(run_utf8 'IFS=$(printf "\303\251"); printf "a\303\240b\303\251c\n" | { read -r a b c; printf "[%s][%s][%s]" "$a" "$b" "$c"; }')"

# 2. Consecutive non-ASCII IFS separators produce empty middle field.
check "split-consec" "3:[a][][b]" "$(run_utf8 'IFS=$(printf "\303\251"); x=$(printf "a\303\251\303\251b"); set -- $x; printf "%d:[%s][%s][%s]" "$#" "$1" "$2" "$3"')"
check "read-consec" "[a][][b]" "$(run_utf8 'IFS=$(printf "\303\251"); printf "a\303\251\303\251b\n" | { read -r a b c; printf "[%s][%s][%s]" "$a" "$b" "$c"; }')"

# 3. 3-byte UTF-8 IFS (Japanese comma U+3001) + ASCII whitespace in IFS.
check "split-3byte-ws" "3:[あ][い][う]" "$(run_utf8 'IFS=$(printf " \343\200\201"); x=$(printf " あ \343\200\201 い \343\200\201 う "); set -- $x; printf "%d:[%s][%s][%s]" "$#" "$1" "$2" "$3"')"
check "read-3byte-ws" "[あ][い][う]" "$(run_utf8 'IFS=$(printf " \343\200\201"); printf " あ \343\200\201 い \343\200\201 う \n" | { read -r a b c; printf "[%s][%s][%s]" "$a" "$b" "$c"; }')"

# 4. "$*" joins with the full first multibyte character of IFS.
check "star-multibyte" "xéyéz" "$(run_utf8 'IFS=$(printf "\303\251"); set -- x y z; printf "%s" "$*"')"

# 5. Broken byte sequences step 1 byte at a time and do not falsely match multibyte IFS.
check "split-broken" "2:61c362:63" "$(run_utf8 'IFS=$(printf "\303\251"); x=$(printf "a\303b\303\251c"); set -- $x; printf "%d:%s:%s" "$#" "$(printf "%s" "$1" | od -An -tx1 | tr -d " \n")" "$(printf "%s" "$2" | od -An -tx1 | tr -d " \n")"')"
check "read-broken" "61c362:63" "$(run_utf8 'IFS=$(printf "\303\251"); printf "a\303b\303\251c\n" | { read -r a b; printf "%s:%s" "$(printf "%s" "$a" | od -An -tx1 | tr -d " \n")" "$(printf "%s" "$b" | od -An -tx1 | tr -d " \n")"; }')"

# Guard 1: ASCII-only IFS on UTF-8 text (fast path).
check "guard-ascii-ifs" "3:[あ][い][う]" "$(run_utf8 'IFS=:; x="あ:い:う"; set -- $x; printf "%d:[%s][%s][%s]" "$#" "$1" "$2" "$3"')"
check "guard-ascii-read" "[あ][い][う]" "$(run_utf8 'IFS=:; printf "あ:い:う\n" | { read -r a b c; printf "[%s][%s][%s]" "$a" "$b" "$c"; }')"

# Guard 2: Quoted expansion and backslash-escaped read do not split on multibyte IFS.
check "guard-quoted" "1:[aéb]" "$(run_utf8 'IFS=$(printf "\303\251"); x=$(printf "a\303\251b"); set -- "$x"; printf "%d:[%s]" "$#" "$1"')"
check "guard-escaped-read" "[aéb][]" "$(run_utf8 'IFS=$(printf "\303\251"); printf "a\\\\\303\251b\n" | { read a b; printf "[%s][%s]" "$a" "$b"; }')"

# Guard 3: Empty IFS does not split; C locale operates on single bytes.
check "guard-empty-ifs" "1:[a b]" "$(run_utf8 'IFS=""; x="a b"; set -- $x; printf "%d:[%s]" "$#" "$1"')"
check "guard-c-locale" "3:[a][b][c]" "$(timeout 20 env -i PATH=/usr/bin:/bin LC_ALL=C "$SH" -c 'IFS=:; x="a:b:c"; set -- $x; printf "%d:[%s][%s][%s]" "$#" "$1" "$2" "$3"')"

if [ "$bad" -ne 0 ]; then
	echo "sh-ifs-multibyte-host-test: FAIL ($bad/$all)"
	exit 1
fi
echo "sh-ifs-multibyte-host-test: PASS ($all/$all)"
exit 0

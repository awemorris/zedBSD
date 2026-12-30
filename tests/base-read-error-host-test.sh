#!/bin/sh
# Builds base text utilities on the host and verifies that read errors
# (such as passing a directory on stdin or as a file operand) are diagnosed
# on stderr with a non-zero exit status while remaining operands are still
# processed, and that normal inputs produce expected output.
#
#   sh tests/base-read-error-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp" || exit 2
if [ $# -ge 1 ]; then
	WORK=$1
	mkdir -p "$WORK" || exit 2
else
	WORK=$(mktemp -d "$ROOT/build/tmp/base-read-error.XXXXXX") || exit 2
fi
WORK=$(cd "$WORK" && pwd) || exit 2
export TMPDIR="$WORK"
BIN="$WORK/bin"
mkdir -p "$BIN" "$WORK/dir" || exit 2

CC=${CC:-cc}
FLAGS="-O1 -Wall -Wextra -Werror -D_GNU_SOURCE -I$ROOT -I$ROOT/userland/base/common -include $ROOT/tests/host-getprogname.h"
COMMON="$ROOT/userland/base/common/command.c"
MB="$ROOT/userland/base/common/multibyte.c"

for tool in sort head uniq join paste od fmt iconv tr xargs cmp; do
	$CC $FLAGS "$ROOT/userland/base/$tool/main.c" "$COMMON" "$MB" -o "$BIN/$tool" || exit 2
done
$CC $FLAGS "$ROOT"/userland/base/awk/*.c "$COMMON" "$MB" -lm -o "$BIN/awk" || exit 2
$CC $FLAGS "$ROOT"/userland/base/sed/*.c "$COMMON" "$MB" -o "$BIN/sed" || exit 2

printf "alpha\nbeta\n" > "$WORK/ok.txt"
printf "alpha 1\nbeta 2\n" > "$WORK/j1.txt"
printf "alpha x\nbeta y\n" > "$WORK/j2.txt"

bad=0
all=0

check_fail() {
	name=$1
	rc=$2
	errfile=$3
	want_substr=$4
	all=$((all + 1))
	if [ "$rc" -eq 0 ]; then
		bad=$((bad + 1))
		echo "FAIL $name: expected non-zero rc, got 0"
		return
	fi
	if ! grep -F -q -- "$want_substr" "$errfile"; then
		bad=$((bad + 1))
		echo "FAIL $name: stderr missing [$want_substr], got [$(cat "$errfile")]"
	fi
}

check_eq() {
	name=$1
	want=$2
	got=$3
	all=$((all + 1))
	if [ "$want" != "$got" ]; then
		bad=$((bad + 1))
		echo "FAIL $name: want [$want] got [$got]"
	fi
}

# 1. Directory on stdin for all 12 tools.
"$BIN/awk" '{print}' < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "awk-stdin" "$?" "$WORK/err" "standard input"
"$BIN/sort" < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "sort-stdin" "$?" "$WORK/err" "-"
"$BIN/sed" 'p' < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "sed-stdin" "$?" "$WORK/err" "standard input"
"$BIN/head" < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "head-stdin" "$?" "$WORK/err" "standard input"
"$BIN/uniq" < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "uniq-stdin" "$?" "$WORK/err" "standard input"
"$BIN/join" - "$WORK/j2.txt" < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "join-stdin" "$?" "$WORK/err" "standard input"
"$BIN/paste" - < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "paste-stdin" "$?" "$WORK/err" "standard input"
"$BIN/od" < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "od-stdin" "$?" "$WORK/err" "standard input"
"$BIN/fmt" < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "fmt-stdin" "$?" "$WORK/err" "standard input"
"$BIN/iconv" -f UTF-8 -t UTF-8 < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "iconv-stdin" "$?" "$WORK/err" "standard input"
"$BIN/tr" a b < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "tr-stdin" "$?" "$WORK/err" "read error"
"$BIN/xargs" echo < "$WORK/dir" >"$WORK/out" 2>"$WORK/err"; check_fail "xargs-stdin" "$?" "$WORK/err" "standard input"

# 2. Directory operand followed by a regular file operand (continues remaining operands).
"$BIN/awk" '{print}' "$WORK/dir" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "awk-dir" "$?" "$WORK/err" "$WORK/dir"
check_eq "awk-dir-cont" "$(printf 'alpha\nbeta')" "$(cat "$WORK/out")"

"$BIN/sort" "$WORK/dir" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "sort-dir" "$?" "$WORK/err" "$WORK/dir"
check_eq "sort-dir-cont" "$(printf 'alpha\nbeta')" "$(cat "$WORK/out")"

"$BIN/sed" -n 'p' "$WORK/dir" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "sed-dir" "$?" "$WORK/err" "$WORK/dir"
check_eq "sed-dir-cont" "$(printf 'alpha\nbeta')" "$(cat "$WORK/out")"

"$BIN/head" -q "$WORK/dir" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "head-dir" "$?" "$WORK/err" "$WORK/dir"
check_eq "head-dir-cont" "$(printf 'alpha\nbeta')" "$(cat "$WORK/out")"

"$BIN/uniq" "$WORK/dir" >"$WORK/out" 2>"$WORK/err"
check_fail "uniq-dir" "$?" "$WORK/err" "$WORK/dir"

"$BIN/join" -a 2 "$WORK/dir" "$WORK/j2.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "join-dir1" "$?" "$WORK/err" "$WORK/dir"
check_eq "join-dir1-cont" "$(printf 'alpha x\nbeta y')" "$(cat "$WORK/out")"

"$BIN/join" -a 1 "$WORK/j1.txt" "$WORK/dir" >"$WORK/out" 2>"$WORK/err"
check_fail "join-dir2" "$?" "$WORK/err" "$WORK/dir"
check_eq "join-dir2-cont" "$(printf 'alpha 1\nbeta 2')" "$(cat "$WORK/out")"

"$BIN/paste" "$WORK/dir" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "paste-dir" "$?" "$WORK/err" "$WORK/dir"
check_eq "paste-dir-cont" "$(printf '\talpha\n\tbeta')" "$(cat "$WORK/out")"

"$BIN/paste" -s "$WORK/dir" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "paste-s-dir" "$?" "$WORK/err" "$WORK/dir"
check_eq "paste-s-dir-cont" "$(printf '\nalpha\tbeta')" "$(cat "$WORK/out")"

"$BIN/paste" -s "$WORK/dir" "$WORK/ok.txt" 2>/dev/null | od -An -c >"$WORK/out"
check_eq "paste-s-dir-line" "$(printf '\nalpha\tbeta\n' | od -An -c)" "$(cat "$WORK/out")"

# sort leaves the -o file alone when an input was not read whole.
printf 'keep\n' > "$WORK/kept.txt"
"$BIN/sort" -o "$WORK/kept.txt" "$WORK/ok.txt" "$WORK/dir" 2>"$WORK/err"
check_fail "sort-o-dir" "$?" "$WORK/err" "$WORK/dir"
check_eq "sort-o-kept" "keep" "$(cat "$WORK/kept.txt")"

# sort -c does not call an input it could not read sorted.
"$BIN/sort" -c "$WORK/dir" 2>"$WORK/err"
check_fail "sort-c-dir" "$?" "$WORK/err" "$WORK/dir"

# awk reports a program file it could not read; getline from one gives -1.
"$BIN/awk" -f "$WORK/dir" < "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "awk-program-dir" "$?" "$WORK/err" "error reading source file $WORK/dir"
check_eq "awk-getline-dir" "-1" "$("$BIN/awk" -v f="$WORK/dir" 'BEGIN { print (getline line < f) }' 2>/dev/null)"

# sed -i keeps the original when the input fails part way: a getc that closes
# the descriptor after the first bytes makes the next refill fail.
cat > "$WORK/getc-fails.h" << 'EOF'
#include <stdio.h>
#include <unistd.h>
static __inline int
getc_fails(FILE *stream)
{
	static int calls;

	if (++calls == 2)
		(void)close(fileno(stream));
	return fgetc(stream);
}
#undef getc
#define getc(stream) getc_fails(stream)
EOF
$CC $FLAGS -include "$WORK/getc-fails.h" "$ROOT"/userland/base/sed/*.c "$COMMON" "$MB" -o "$BIN/sed-fails" || exit 2
mkdir "$WORK/edit" || exit 2
/usr/bin/awk 'BEGIN { for (i = 0; i < 20000; i++) print "line " i }' > "$WORK/edit/big.txt"
cp "$WORK/edit/big.txt" "$WORK/big.orig" || exit 2
"$BIN/sed-fails" -i 's/line/LINE/' "$WORK/edit/big.txt" 2>"$WORK/err"
check_fail "sed-i-read" "$?" "$WORK/err" "couldn't read"
check_eq "sed-i-read-kept" "$(cksum < "$WORK/big.orig")" "$(cksum < "$WORK/edit/big.txt")"
check_eq "sed-i-read-temporary" "big.txt" "$(ls -A "$WORK/edit")"

# sed -i keeps the original when the output cannot be written whole.
(trap '' XFSZ; ulimit -f 8; exec "$BIN/sed" -i 's/line/LINE/' "$WORK/edit/big.txt") 2>"$WORK/err"
check_fail "sed-i-write" "$?" "$WORK/err" "sed:"
check_eq "sed-i-write-kept" "$(cksum < "$WORK/big.orig")" "$(cksum < "$WORK/edit/big.txt")"
check_eq "sed-i-write-temporary" "big.txt" "$(ls -A "$WORK/edit")"

# An edit that goes well still replaces the file.
"$BIN/sed" -i 's/line/LINE/' "$WORK/edit/big.txt" 2>"$WORK/err"
check_eq "sed-i-ok" "$(sed 's/line/LINE/' "$WORK/big.orig" | cksum)" "$(cksum < "$WORK/edit/big.txt")"

"$BIN/od" -An -tx1 "$WORK/dir" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "od-dir" "$?" "$WORK/err" "$WORK/dir"
check_eq "od-dir-cont" " 61 6c 70 68 61 0a 62 65 74 61 0a" "$(cat "$WORK/out")"

"$BIN/fmt" "$WORK/dir" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "fmt-dir" "$?" "$WORK/err" "$WORK/dir"
"$BIN/fmt" "$WORK/ok.txt" >"$WORK/fmt-ok.out" 2>/dev/null
check_eq "fmt-dir-cont" "$(cat "$WORK/fmt-ok.out")" "$(cat "$WORK/out")"

"$BIN/iconv" -f UTF-8 -t UTF-8 "$WORK/dir" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_fail "iconv-dir" "$?" "$WORK/err" "$WORK/dir"
check_eq "iconv-dir-cont" "$(printf 'alpha\nbeta')" "$(cat "$WORK/out")"

"$BIN/xargs" -a "$WORK/dir" echo >"$WORK/out" 2>"$WORK/err"
check_fail "xargs-a-dir" "$?" "$WORK/err" "$WORK/dir"

# 3. Normal inputs succeed with rc=0.
"$BIN/awk" '{print}' "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "awk-ok-rc" "0" "$?"
check_eq "awk-ok-out" "$(printf 'alpha\nbeta')" "$(cat "$WORK/out")"

"$BIN/sort" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "sort-ok-rc" "0" "$?"

"$BIN/sed" -n 'p' "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "sed-ok-rc" "0" "$?"

"$BIN/head" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "head-ok-rc" "0" "$?"

"$BIN/uniq" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "uniq-ok-rc" "0" "$?"

"$BIN/join" "$WORK/j1.txt" "$WORK/j2.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "join-ok-rc" "0" "$?"

"$BIN/paste" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "paste-ok-rc" "0" "$?"

"$BIN/od" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "od-ok-rc" "0" "$?"

"$BIN/fmt" "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "fmt-ok-rc" "0" "$?"

"$BIN/iconv" -f UTF-8 -t UTF-8 "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "iconv-ok-rc" "0" "$?"

"$BIN/tr" a A < "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "tr-ok-rc" "0" "$?"
check_eq "tr-ok-out" "$(printf 'AlphA\nbetA')" "$(cat "$WORK/out")"

"$BIN/xargs" echo < "$WORK/ok.txt" >"$WORK/out" 2>"$WORK/err"
check_eq "xargs-ok-rc" "0" "$?"
check_eq "xargs-ok-out" "alpha beta" "$(cat "$WORK/out")"

# cmp names a file it cannot open, unless -s asks for the exit status alone.
"$BIN/cmp" "$WORK/ok.txt" "$WORK/none" > /dev/null 2> "$WORK/err"
check_fail "cmp missing" $? "$WORK/err" "none"
"$BIN/cmp" -s "$WORK/ok.txt" "$WORK/none" > "$WORK/out" 2>&1
check_eq "cmp -s missing status" "2" "$?"
check_eq "cmp -s missing output" "" "$(cat "$WORK/out")"
"$BIN/cmp" -s "$WORK/none" "$WORK/ok.txt" > "$WORK/out" 2>&1
check_eq "cmp -s missing first" "2:" "$?:$(cat "$WORK/out")"

if [ "$bad" -ne 0 ]; then
	echo "base-read-error-host-test: FAIL ($bad/$all)"
	exit 1
fi
echo "base-read-error-host-test: PASS ($all/$all)"
exit 0

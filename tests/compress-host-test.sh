#!/bin/sh
# Builds compress (userland/base/compress) for the host with the sanitizers and runs its cases.
#
#   sh tests/compress-host-test.sh
#
# Run it from anywhere; it works from the root of its worktree.  COMPRESS_SOURCE names another
# main.c to build instead (the mutation script uses it).  The host's gzip stands in for
# /bin/gzip, through a wrapper that records the arguments it is given.  The work files go to
# build/tmp/ws432-host/compress-test.NNNNN, which is left for the caller to remove.
# The last line is "run-compress: PASS" or "run-compress: FAIL".  Exit status: 0 pass, 1 fail.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
SOURCE=${COMPRESS_SOURCE:-userland/base/compress/main.c}
BASE=$ROOT/build/tmp/ws432-host
mkdir -p "$BASE"
WORK=$(mktemp -d "$BASE/compress-test.XXXXX")

CC=cc
for candidate in gcc clang; do
	if command -v "$candidate" >/dev/null 2>&1; then
		CC=$candidate
		break
	fi
done
REAL_GZIP=$(command -v gzip)
BIN=$WORK/bin
mkdir -p "$BIN"

# The gzip stand-in: records its arguments, then runs the real one.
GZIP_LOG=$WORK/gzip.log
cat > "$BIN/gzip" <<WRAP
#!/bin/sh
echo "\$*" >> "$GZIP_LOG"
exec "$REAL_GZIP" "\$@"
WRAP
chmod +x "$BIN/gzip"

FLAGS="-std=c17 -D_POSIX_C_SOURCE=200809L -D_XOPEN_SOURCE=700 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I."
# shellcheck disable=SC2086
"$CC" $FLAGS -c tests/compress-host-unlink.c -o "$BIN/unlink.o" &&
"$CC" $FLAGS -DCOMPRESS_GZIP_PATH="\"$BIN/gzip\"" -Dunlink=compress_test_unlink \
	"$SOURCE" userland/base/common/lzw.c "$BIN/unlink.o" -o "$BIN/compress" || {
	echo "run-compress: FAIL (build)"
	exit 1
}
ln -s compress "$BIN/uncompress"
C=$BIN/compress
U=$BIN/uncompress

FAILURES=0
CASE=0
NOTE=""

fail() {
	FAILURES=$((FAILURES + 1))
	echo "FAIL case $CASE: $*"
}

# Starts a case in its own directory, with the files every case may use.
begin() {
	CASE=$1
	NOTE=$2
	DIR=$WORK/case$CASE
	mkdir -p "$DIR"
	cd "$DIR" || exit 1
	seq 1 3000 > orig
	cp orig f
	chmod 640 f
	touch -d '2001-02-03 04:05:06' f
	: > err
}

# Checks the exit status of the last command: want $1, got $2.
status_is() {
	[ "$2" -eq "$1" ] || fail "$NOTE: exit status $2, expected $1"
}

# Checks that two files have the same bytes.
same() {
	cmp -s "$1" "$2" || fail "$NOTE: $1 differs from $2"
}

# Checks that a file does not exist.
absent() {
	[ ! -e "$1" ] || fail "$NOTE: $1 exists"
}

# Checks that a file exists.
present() {
	[ -e "$1" ] || fail "$NOTE: $1 is missing"
}

# 1: -g makes f.gz that gzip reads, removes f and keeps the mode and the time.
begin 1 "compress -g"
want=$(stat -c '%a %Y' f)
"$C" -g f < /dev/null 2> err; status_is 0 $?
present f.gz; absent f
"$REAL_GZIP" -dc f.gz | cmp -s - orig || fail "$NOTE: f.gz does not expand to the original"
[ "$(stat -c '%a %Y' f.gz)" = "$want" ] || fail "$NOTE: mode or mtime lost: $(stat -c '%a %Y' f.gz), expected $want"
case $want in 640\ *) ;; *) fail "$NOTE: the test file has an unexpected mode: $want" ;; esac

# 2: both ends of the level range with -m deflate; out-of-range levels are usage errors.
begin 2 "compress -m deflate -b"
cp orig f1; cp orig f9
"$C" -m deflate -b 1 f1 < /dev/null 2> err; status_is 0 $?
"$C" -m deflate -b 9 f9 < /dev/null 2> err; status_is 0 $?
"$REAL_GZIP" -dc f1.gz | cmp -s - orig || fail "$NOTE: level 1 does not round trip"
"$REAL_GZIP" -dc f9.gz | cmp -s - orig || fail "$NOTE: level 9 does not round trip"
"$C" -m deflate -b 0 f < /dev/null 2> err; status_is 2 $?
"$C" -m deflate -b 10 f < /dev/null 2> err; status_is 2 $?
"$C" -b 8 f < /dev/null 2> err; status_is 2 $?
"$C" -b 17 f < /dev/null 2> err; status_is 2 $?
"$C" -b 12 -m deflate f < /dev/null 2> err; status_is 2 $?
same f orig; absent f.Z; absent f.gz.tmp

# 3: an unknown method is refused with a status above 2 and leaves the file alone.
begin 3 "compress -m nosuch"
"$C" -m nosuch f < /dev/null 2> err; rc=$?
[ "$rc" -gt 2 ] || fail "$NOTE: exit status $rc, expected above 2"
same f orig; absent f.Z; absent f.gz

# 4: -d expands .gz and .Z files back to the original.
begin 4 "compress -d"
"$C" -g f < /dev/null 2> err; status_is 0 $?
"$C" -d f.gz < /dev/null 2> err; status_is 0 $?
same f orig; absent f.gz
"$C" f < /dev/null 2> err; status_is 0 $?
present f.Z; absent f
"$C" -d f.Z < /dev/null 2> err; status_is 0 $?
same f orig; absent f.Z

# 5: -cd tells the format from the content, whatever the name.
begin 5 "compress -cd on a name without suffix"
"$REAL_GZIP" -c orig > x
"$C" -cd x < /dev/null > out 2> err; status_is 0 $?
same out orig
cp orig y
"$C" -c y < /dev/null > y.lzw 2> err; status_is 0 $?
cp y.lzw z
"$C" -cd z < /dev/null > out 2> err; status_is 0 $?
same out orig

# 6: a file that would grow is left alone and reported with status 2.
begin 6 "compress of a file that grows"
printf 'abcdefghij' > s
cp s s.orig
"$C" s < /dev/null 2> err; status_is 2 $?
same s s.orig; absent s.Z

# 7: -f keeps the larger output.
begin 7 "compress -f of a file that grows"
printf 'abcdefghij' > s
"$C" -f s < /dev/null 2> err; status_is 0 $?
present s.Z; absent s

# 8: one file that grows among others gives status 2, and the others are done.
begin 8 "two files, one grows"
printf 'abcdefghij' > s
"$C" f s < /dev/null 2> err; status_is 2 $?
present f.Z; absent f; present s; absent s.Z

# 8b: an error outranks the report of a file that grew.
"$C" s nosuchfile < /dev/null 2> err; status_is 1 $?

# 9: the operand - and no operand work on the streams, and expansion reads a pipe.
begin 9 "streams"
"$C" - < orig > g 2> err; status_is 0 $?
[ "$(od -An -tx1 -N2 g | tr -d ' ')" = "1f9d" ] || fail "$NOTE: g is not in the .Z form"
"$C" -d < g > out 2> err; status_is 0 $?
same out orig
cat g | "$C" -d > out 2> err; status_is 0 $?
same out orig
cat orig | "$C" > g2 2> err; status_is 0 $?
same g g2
cat orig | "$C" -g | "$C" -d > out 2> err; status_is 0 $?
same out orig
cat orig | "$C" -g - | "$C" -d - > out 2> err; status_is 0 $?
same out orig
cat orig | "$C" -d > out 2> err; status_is 1 $?
grep -q "not in compressed format" err || fail "$NOTE: no message for plain data"

# 10: an existing output without a terminal on standard input is not overwritten.
begin 10 "existing output"
echo marker > f.Z
"$C" f < /dev/null 2> err; status_is 1 $?
[ "$(cat f.Z)" = "marker" ] || fail "$NOTE: f.Z was overwritten"
present f
[ -s err ] || fail "$NOTE: no diagnostic"
"$C" -f f < /dev/null 2> err; status_is 0 $?
absent f

# 11: the last of -g and -m wins.
begin 11 "-g and -m order"
cp orig g1; cp orig g2
"$C" -g -m lzw g1 < /dev/null 2> err; status_is 0 $?
"$C" -m lzw -g g2 < /dev/null 2> err; status_is 0 $?
present g1.Z; absent g1.gz; present g2.gz; absent g2.Z

# 12: when the input cannot be removed, the output goes unless -f is given.
begin 12 "input not removable"
cp orig nounlink-f
"$C" nounlink-f < /dev/null 2> err; status_is 1 $?
present nounlink-f; absent nounlink-f.Z
"$C" -f nounlink-f < /dev/null 2> err; status_is 0 $?
present nounlink-f; present nounlink-f.Z
[ -s err ] || fail "$NOTE: no warning"

# 13: uncompress behaves as before.
begin 13 "uncompress"
"$C" f < /dev/null 2> err; status_is 0 $?
cp f.Z keep.Z
"$U" f.Z < /dev/null 2> err; status_is 0 $?
same f orig; absent f.Z
"$U" -c keep.Z < /dev/null > out 2> err; status_is 0 $?
same out orig; present keep.Z
"$U" -d keep.Z < /dev/null 2> err; status_is 2 $?
"$U" -b 12 keep.Z < /dev/null 2> err; status_is 2 $?

# 14: gzip is run with the level asked for, and with -6 when none is.
begin 14 "gzip arguments"
: > "$GZIP_LOG"
"$C" -g f < /dev/null 2> err; status_is 0 $?
grep -qx -- "-c -n -6" "$GZIP_LOG" || fail "$NOTE: default level not passed: $(cat "$GZIP_LOG")"
: > "$GZIP_LOG"
cp orig f3
"$C" -m gzip -b 3 f3 < /dev/null 2> err; status_is 0 $?
grep -qx -- "-c -n -3" "$GZIP_LOG" || fail "$NOTE: level 3 not passed: $(cat "$GZIP_LOG")"
: > "$GZIP_LOG"
"$C" -d f3.gz < /dev/null 2> err; status_is 0 $?
grep -qx -- "-d -c" "$GZIP_LOG" || fail "$NOTE: expansion arguments wrong: $(cat "$GZIP_LOG")"

# 15: an operand with no suffix names the output; the input is its .Z, else its .gz.
begin 15 "expansion with no suffix"
"$C" f < /dev/null 2> err; status_is 0 $?
"$C" -d f < /dev/null 2> err; status_is 0 $?
same f orig; absent f.Z
"$C" -g f < /dev/null 2> err; status_is 0 $?
"$C" -d f < /dev/null 2> err; status_is 0 $?
same f orig; absent f.gz
"$C" -d f < /dev/null 2> err; status_is 1 $?

# 16: data that is not compressed makes the file fail and is left alone.
begin 16 "-d of plain data"
cp orig plain.Z
"$C" -d plain.Z < /dev/null 2> err; status_is 1 $?
present plain.Z; absent plain
grep -q "not in compressed format" err || fail "$NOTE: no message"
absent plain.tmp

# 17: -v writes the replacement and the saving, to standard error.
begin 17 "-v"
"$C" -v f < /dev/null 2> err; status_is 0 $?
grep -Eq '^f: -- replaced with f\.Z Compression: [0-9]+\.[0-9][0-9]%$' err || fail "$NOTE: verbose line: $(cat err)"

# 18: the name made by compression must fit a file name.
begin 18 "name too long"
long=$(printf 'a%.0s' $(seq 1 254))
cp orig "$long"
"$C" "$long" < /dev/null 2> err; status_is 1 $?
present "$long"

cd "$ROOT" || exit 1
if [ "$FAILURES" -eq 0 ]; then
	echo "run-compress: PASS"
	exit 0
fi
echo "run-compress: FAIL ($FAILURES)"
exit 1

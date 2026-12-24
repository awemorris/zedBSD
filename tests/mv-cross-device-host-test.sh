#!/bin/sh
# Builds mv (userland/base/mv) for the host with the sanitizers, with every
# rename refused as one to another file system, and runs the copy and removal
# that mv does instead.
#
#   sh tests/mv-cross-device-host-test.sh
#
# Run it from anywhere; it works from the root of its worktree.  MV_SOURCE
# names another main.c to build instead.  Everything it makes or moves, the
# targets of the links included, is in a new directory under build/tmp, which
# is left for the caller to remove.
# The last line is "mv-cross-device-host-test.sh: PASS" or ": FAIL".
# Exit status: 0 pass, 1 fail.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
SOURCE=${MV_SOURCE:-userland/base/mv/main.c}
mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/mv-cross-device.XXXXXX") || exit 1
echo "work directory: $WORK"
MV=$WORK/mv

# renameat2 and its flag are declared only with _GNU_SOURCE on the host.
if ! timeout 300 "${CC:-cc}" -std=c17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I. \
    -Drename=mv_test_rename -Drenameat2=mv_test_renameat2 -include tests/host-getprogname.h \
    "$SOURCE" userland/base/cp/copy.c userland/base/common/command.c \
    tests/mv-cross-device-host-rename.c -o "$MV" >"$WORK/build.log" 2>&1; then
	tail -n 20 "$WORK/build.log"
	echo "mv-cross-device-host-test.sh: FAIL (build)"
	exit 1
fi

FAILURES=0
CASE=

fail()
{
	FAILURES=$((FAILURES + 1))
	echo "FAIL $CASE: $*"
}

# Makes the names of one case in a directory of its own and enters it.
begin()
{
	CASE=$1
	mkdir "$WORK/$CASE" && cd "$WORK/$CASE" || exit 1
	mkdir dir dir/sub into
	echo one >dir/file
	echo two >dir/sub/file
	echo plain >plain
	ln -s dir ldir
	ln -s ldir lldir
	ln -s plain lplain
	ln -s missing dangle
}

# Runs mv and keeps its status and its messages.
run()
{
	timeout 60 "$MV" "$@" >out 2>err </dev/null
	STATUS=$?
}

refused()
{
	[ "$STATUS" -eq 1 ] || fail "status $STATUS, not 1"
	grep -q "$1" err || fail "the message is not '$1': $(head -n 1 err)"
}

moved()
{
	[ "$STATUS" -eq 0 ] || fail "status $STATUS: $(head -n 1 err)"
}

# The directory the links lead to still has all it had.
whole()
{
	[ "$(cat "$1/file" 2>/dev/null)" = one ] || fail "$1/file is gone"
	[ "$(cat "$1/sub/file" 2>/dev/null)" = two ] || fail "$1/sub/file is gone"
}

is_link()
{
	[ "$(readlink "$1")" = "$2" ] || fail "$1 is not the link to $2"
}

absent()
{
	if [ -e "$1" ] || [ -L "$1" ]; then
		fail "$1 is there"
	fi
}

# A link to a directory, written with a slash, is refused and nothing changes.
for name in ldir/ ldir// lldir/ ./ldir/; do
	begin "refuse-$(echo "$name" | tr / _)"
	run "$name" new
	refused "Not a directory"
	whole dir
	is_link ldir dir
	is_link lldir ldir
	absent new
done

begin refuse-absolute
run "$WORK/$CASE/ldir/" new
refused "Not a directory"
whole dir
is_link ldir dir
absent new

begin refuse-into
run ldir/ into
refused "Not a directory"
whole dir
is_link ldir dir
absent into/ldir

begin refuse-force
run -f ldir/ new
refused "Not a directory"
whole dir
absent new

# The empty directory that the copy would replace stays.
begin refuse-replace
run -T ldir/ into
refused "Not a directory"
whole dir
[ -d into ] || fail "into is gone"

# The other operands are still moved.
begin refuse-one-of-two
run ldir/ plain into
refused "Not a directory"
whole dir
absent into/ldir
[ "$(cat into/plain 2>/dev/null)" = plain ] || fail "into/plain is missing"
absent plain

# A slash after a file, a link to a file or a link to nothing.
begin refuse-file
run plain/ new
refused "Not a directory"
run lplain/ new
refused "Not a directory"
run dangle/ new
refused "No such file"
[ "$(cat plain)" = plain ] || fail "plain changed"
is_link lplain plain
is_link dangle missing
absent new

# A new name with a slash after it takes only a directory.
begin refuse-new-name
run plain new/
refused "new/"
run ldir new/
refused "new/"
[ "$(cat plain)" = plain ] || fail "plain changed"
is_link ldir dir
absent new
run dir/ new/
moved
absent dir
whole new

# Without the slash the link itself moves.
begin link
run ldir new
moved
absent ldir
is_link new dir
whole dir

begin link-dangle
run dangle new
moved
absent dangle
is_link new missing

# A directory moves with or without the slash.
for name in dir dir/ dir//; do
	begin "directory-$(echo "$name" | tr / _)"
	run "$name" new
	moved
	absent dir
	whole new
done

begin directory-into
run dir/ into
moved
absent dir
whole into/dir

# A link before the last component is followed, as in any pathname.
begin directory-through-link
run ldir/sub/ new
moved
absent dir/sub
[ "$(cat new/file 2>/dev/null)" = two ] || fail "new/file is missing"
[ "$(cat dir/file)" = one ] || fail "dir/file is gone"
is_link ldir dir

# A link inside a moved directory moves as a link.
begin directory-with-link
mkdir tree
ln -s ../dir tree/inner
run tree/ new
moved
absent tree
is_link new/inner ../dir
whole dir

# With --strip-trailing-slashes the name without the slash is moved.
begin strip-link
run --strip-trailing-slashes ldir/ new
moved
absent ldir
is_link new dir
whole dir

begin strip-several
run --strip-trailing-slashes -v ldir/ lldir// plain/ dir/// into
moved
for name in ldir lldir plain dir; do
	absent "$name"
	grep -qx "copied '$name' -> 'into/$name'" out || fail "$name is not told of without its slashes"
done
is_link into/ldir dir
is_link into/lldir ldir
[ "$(cat into/plain 2>/dev/null)" = plain ] || fail "into/plain is missing"
whole into/dir

begin strip-into
run --strip-trailing-slashes -t into/ dangle/
moved
absent dangle
is_link into/dangle missing

# The target keeps its slash, and takes only a directory.
begin strip-target
run --strip-trailing-slashes plain/ new/
refused "new/"
[ "$(cat plain)" = plain ] || fail "plain changed"
absent new

# -n still keeps what is there.
begin keep
run -n ldir/ plain
moved
whole dir
is_link ldir dir
[ "$(cat plain)" = plain ] || fail "plain changed"

cd "$ROOT" || exit 1
if [ "$FAILURES" -ne 0 ]; then
	echo "$FAILURES checks failed"
	echo "mv-cross-device-host-test.sh: FAIL"
	exit 1
fi
echo "mv-cross-device-host-test.sh: PASS"

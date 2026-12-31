#!/bin/sh
# Builds mv (userland/base/mv) for the host with the sanitizers, with the names
# looked up as a file system that takes a name in any case takes them, and
# runs the renames that only change the case of a name.
#
#   sh tests/mv-respell-host-test.sh
#
# Run it from anywhere; it works from the root of its worktree.  MV_SOURCE
# names another main.c to build instead.  Everything it makes or moves is in a
# new directory under build/tmp, which is left for the caller to remove.
# The last line is "mv-respell-host-test.sh: PASS" or ": FAIL".
# Exit status: 0 pass, 1 fail.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
cd "$ROOT" || exit 1
SOURCE=${MV_SOURCE:-userland/base/mv/main.c}
mkdir -p build/tmp
WORK=$(mktemp -d "$ROOT/build/tmp/mv-respell.XXXXXX") || exit 1
echo "work directory: $WORK"
MV=$WORK/mv

# The stand-ins are built apart, so that they reach the host's own calls.
if ! timeout 300 "${CC:-cc}" -std=c17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -c tests/mv-respell-host-names.c -o "$WORK/names.o" >"$WORK/build.log" 2>&1 ||
    ! timeout 300 "${CC:-cc}" -std=c17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I. \
    '-Dlstat(p,s)=mv_test_lstat(p,s)' '-Dstat(p,s)=mv_test_stat(p,s)' \
    -Drename=mv_test_rename -Drenameat2=mv_test_renameat2 -include tests/host-getprogname.h \
    "$SOURCE" userland/base/cp/copy.c userland/base/common/command.c \
    "$WORK/names.o" -o "$MV" >>"$WORK/build.log" 2>&1; then
	tail -n 20 "$WORK/build.log"
	echo "mv-respell-host-test.sh: FAIL (build)"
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
	mkdir dir into
	echo one >dir/file
	echo plain >plain
}

# Runs mv and keeps its status and its messages.
run()
{
	timeout 60 "$MV" "$@" >out 2>err </dev/null
	STATUS=$?
}

moved()
{
	[ "$STATUS" -eq 0 ] || fail "status $STATUS: $(head -n 1 err)"
}

refused()
{
	[ "$STATUS" -eq 1 ] || fail "status $STATUS, not 1"
	grep -q "$1" err || fail "the message is not '$1': $(head -n 1 err)"
}

# The names a directory lists, on one line.
names()
{
	LC_ALL=C ls "$1" | grep -v -x -e out -e err | tr '\n' ' '
}

listed()
{
	[ "$(names .)" = "$1" ] || fail "the names are '$(names .)', not '$1'"
}

# A new spelling is renamed, with no question and nothing kept in its place.
for option in "" -n -u -f --update=none-fail; do
	begin "spelling$option"
	run $option plain PLAIN
	moved
	listed "PLAIN dir into "
	[ "$(cat PLAIN 2>/dev/null)" = plain ] || fail "PLAIN lost its content"
done

# -i asks nothing: the answer "no" of an empty input would leave the name.
begin spelling-ask
run -i -v plain Plain
moved
listed "Plain dir into "
grep -qx "renamed 'plain' -> 'Plain'" out || fail "the rename is not told of"

# Within a directory, given by a longer path.
begin spelling-below
run dir/file ./dir/File
moved
[ "$(names dir)" = "File " ] || fail "dir holds '$(names dir)'"

# A directory is renamed, not moved into itself, with or without a slash.
for name in DIR DIR/; do
	begin "spelling-directory-$(echo "$name" | tr / _)"
	run dir "$name"
	moved
	listed "DIR into plain "
	[ "$(cat DIR/file 2>/dev/null)" = one ] || fail "DIR/file is missing"
done

# The same name is still the same file.
begin same
run plain ./plain
refused "same file"
run dir dir
refused "mv:"
listed "dir into plain "

# Two links of one file are two names, whatever their case.
begin links
ln plain other
run plain other
refused "same file"
listed "dir into other plain "

# The same name in another directory is not a new spelling.
begin other-directory
ln -s . again
run plain again/plain
refused "same file"

# Another directory is still moved into.
begin into
run plain into
moved
[ "$(names into)" = "plain " ] || fail "into holds '$(names into)'"

cd "$ROOT" || exit 1
if [ "$FAILURES" -ne 0 ]; then
	echo "$FAILURES checks failed"
	echo "mv-respell-host-test.sh: FAIL"
	exit 1
fi
echo "mv-respell-host-test.sh: PASS"

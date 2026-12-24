#!/bin/sh
# Host test of mk/tools/sysroot-headers.c, the tool that takes the headers the
# tree no longer has out of the build's sysroot: what it removes and keeps,
# what it refuses, when it leaves its list alone, and what it does when
# another process changes the tree under it.
#
#   sh tests/sysroot-headers-host-test.sh [WORKDIR]
#
# Builds the tool under ASan and UBSan and runs it on trees it makes in
# WORKDIR (default: a new directory under build/tmp, whose path is printed).
# Every directory the tool is pointed at, and everything a link of these
# trees leads to, is inside WORKDIR.  Nothing is removed but by the tool
# itself.
#
# SOURCE names another source of the tool to test in place of the tree's.
# REFERENCE names a command that takes the same command line; each case is
# then run with it too, on a tree of its own, and both must give the same
# exit status, messages, tree and list.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
SOURCE=${SOURCE:-$ROOT/mk/tools/sysroot-headers.c}
REFERENCE=${REFERENCE:-}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/sysroot-headers.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd -P)
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR
# The tool gives its memory back by ending; only errors of its use count.
ASAN_OPTIONS=detect_leaks=0
export ASAN_OPTIONS

FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror"
# A compiler without the sanitizers builds the tool as it is.
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all"
echo 'int main(void) { return 0; }' >"$WORK/probe.c"
$CC $SANITIZE "$WORK/probe.c" -o "$WORK/probe" >"$WORK/probe.log" 2>&1 &&
    "$WORK/probe" >>"$WORK/probe.log" 2>&1 || {
	echo "NOTE: $CC has no ASan and UBSan here: the tool is built without them"
	SANITIZE=
}

# The changes another process makes in the middle of a run: before the first
# call RACE_CALL (open, stat or unlink) on the name RACE_NAME, the name is
# moved into RACE_AWAY and, when RACE_LINK is set, a link to it takes its place.
cat >"$WORK/race.c" <<'RACE_SOURCE'
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int race_openat(int directory, const char *name, int flags, ...);
int race_fstatat(int directory, const char *name, struct stat *status, int flags);
int race_unlinkat(int directory, const char *name, int flags);

static void
race(int directory, const char *name, const char *call)
{
	static int done;
	const char *wanted_call = getenv("RACE_CALL");
	const char *wanted_name = getenv("RACE_NAME");
	const char *target = getenv("RACE_LINK");
	char away[4096];

	if (done || wanted_call == NULL || wanted_name == NULL)
		return;
	if (strcmp(wanted_call, call) != 0 || strcmp(wanted_name, name) != 0)
		return;
	done = 1;
	snprintf(away, sizeof(away), "%s/%s", getenv("RACE_AWAY"), name);
	if (renameat(directory, name, AT_FDCWD, away) != 0) {
		perror("race: rename");
		exit(70);
	}
	if (target != NULL && symlinkat(target, directory, name) != 0) {
		perror("race: link");
		exit(70);
	}
	fprintf(stderr, "race: %s moved before %s\n", name, call);
}

int
race_openat(int directory, const char *name, int flags, ...)
{
	race(directory, name, "open");
	return openat(directory, name, flags);
}

int
race_fstatat(int directory, const char *name, struct stat *status, int flags)
{
	race(directory, name, "stat");
	return fstatat(directory, name, status, flags);
}

int
race_unlinkat(int directory, const char *name, int flags)
{
	race(directory, name, "unlink");
	return unlinkat(directory, name, flags);
}
RACE_SOURCE

# build COMMAND...: compiles, or ends the test with the compiler's words.
build() {
	"$@" >"$WORK/build.log" 2>&1 || {
		echo "BUILD FAILED"
		cat "$WORK/build.log"
		exit 1
	}
}
build $CC $FLAGS $SANITIZE "$SOURCE" -o "$WORK/tool"
build $CC $FLAGS $SANITIZE -Dopenat=race_openat -Dfstatat=race_fstatat -Dunlinkat=race_unlinkat -c "$SOURCE" -o "$WORK/tool-race.o"
build $CC $FLAGS $SANITIZE -c "$WORK/race.c" -o "$WORK/race.o"
build $CC $SANITIZE "$WORK/tool-race.o" "$WORK/race.o" -o "$WORK/tool-race"

# The headers the cases ask for, out of order and one of them twice.
HEADERS="sub/deep/c.h a.h sub/b.h alias.h kept-empty/future.h a.h"

# fixture: a build in $F with headers the list names, headers and directories
# it does not, links that lead out of the sysroot, and what they lead to.
fixture() {
	include=$F/build/sysroot/usr/include
	mkdir -p "$include/sub/deep" "$include/old/older" "$include/extra-empty" "$include/kept-empty" "$F/outside/dir"
	for header in a.h sub/b.h sub/deep/c.h sub/stale.h stale.h old/d.h old/older/e.h; do
		echo "$header" >"$include/$header"
	done
	echo keep >"$F/outside/keep.h"
	echo keep >"$F/outside/dir/inner.h"
	ln -s ../../../../outside "$include/linkdir"
	ln -s ../../../../outside/keep.h "$include/link.h"
	ln -s a.h "$include/alias.h"
}

# tool ARGUMENT...: runs the tool under test and keeps what it says and its status.
tool() {
	$TOOL "$@" >>"$F.out" 2>&1
	echo "rc=$?" >>"$F.out"
}

# usual HEADER...: the command line as make writes it.
usual() {
	tool --build "$F/build" --include "$F/build/sysroot/usr/include" --list "$F/build/sysroot/.headers-list" "$@"
}

# snapshot: every name of the tree of $F, and what each list says.
snapshot() {
	(cd "$F" && find . | LC_ALL=C sort | while IFS= read -r path; do
		if [ -h "$path" ]; then
			echo "link $path"
		elif [ -d "$path" ]; then
			echo "dir $path"
		else
			echo "file $path"
			case $path in
			*/.headers-list | */list)
				sed 's/^/    /' "$path"
				;;
			esac
		fi
	done)
}

# run NAME DIRECTORY TOOL: one case with one tool, its result in DIRECTORY.result.
run() {
	F=$2
	TOOL=$3
	mkdir -p "$F"
	: >"$F.out"
	(cd "$F" && "case_$1")
	{
		cat "$F.out"
		snapshot
	} | sed -e "s|$F|@|g" -e 's|\.tmp\.[0-9][0-9]*|.tmp.PID|g' >"$F.result"
}

FAILED=0
# report NAME EXPECTED GOT: PASS when the two files are the same.
report() {
	if diff -u "$2" "$3" >"$WORK/diff.log" 2>&1; then
		echo "PASS $1"
	else
		echo "FAIL $1"
		sed 's/^/    /' "$WORK/diff.log"
		FAILED=1
	fi
}

# check NAME: runs case_NAME and compares its result with NAME.expected.
check() {
	run "$1" "$WORK/$1" "$WORK/tool"
	report "$1" "$WORK/$1.expected" "$WORK/$1.result"
	if [ -n "$REFERENCE" ]; then
		run "$1" "$WORK/$1.reference" "$REFERENCE"
		report "$1 (as the reference)" "$WORK/$1.reference.result" "$WORK/$1.result"
	fi
}

# The tree of the fixture as it is made, without the lists.
untouched() {
	cat <<'UNTOUCHED'
dir .
dir ./build
dir ./build/sysroot
dir ./build/sysroot/usr
dir ./build/sysroot/usr/include
file ./build/sysroot/usr/include/a.h
link ./build/sysroot/usr/include/alias.h
dir ./build/sysroot/usr/include/extra-empty
dir ./build/sysroot/usr/include/kept-empty
link ./build/sysroot/usr/include/link.h
link ./build/sysroot/usr/include/linkdir
dir ./build/sysroot/usr/include/old
file ./build/sysroot/usr/include/old/d.h
dir ./build/sysroot/usr/include/old/older
file ./build/sysroot/usr/include/old/older/e.h
file ./build/sysroot/usr/include/stale.h
dir ./build/sysroot/usr/include/sub
file ./build/sysroot/usr/include/sub/b.h
dir ./build/sysroot/usr/include/sub/deep
file ./build/sysroot/usr/include/sub/deep/c.h
file ./build/sysroot/usr/include/sub/stale.h
dir ./outside
dir ./outside/dir
file ./outside/dir/inner.h
file ./outside/keep.h
UNTOUCHED
}

# The tree once every header the list does not name is gone.
cleaned() {
	cat <<'CLEANED'
dir .
dir ./build
dir ./build/sysroot
file ./build/sysroot/.headers-list
    a.h
    alias.h
    kept-empty/future.h
    sub/b.h
    sub/deep/c.h
dir ./build/sysroot/usr
dir ./build/sysroot/usr/include
file ./build/sysroot/usr/include/a.h
link ./build/sysroot/usr/include/alias.h
dir ./build/sysroot/usr/include/kept-empty
dir ./build/sysroot/usr/include/sub
file ./build/sysroot/usr/include/sub/b.h
dir ./build/sysroot/usr/include/sub/deep
file ./build/sysroot/usr/include/sub/deep/c.h
dir ./outside
dir ./outside/dir
file ./outside/dir/inner.h
file ./outside/keep.h
CLEANED
}

# beside LINE...: the tree on the input with these lines after its first one.
beside() {
	IFS= read -r first
	printf '%s\n' "$first" "$@"
	cat
}

# Stale files and directories go, a link goes without what it leads to, a
# directory that leads to a header stays also when it is empty.
case_removes() {
	fixture
	usual $HEADERS
}
{ echo rc=0; cleaned; } >"$WORK/removes.expected"
check removes

# The same set of headers again: nothing is removed and the list is not written.
case_same_list() {
	fixture
	usual $HEADERS
	echo late >"$F/build/sysroot/usr/include/late.h"
	before=$(ls -i "$F/build/sysroot/.headers-list" | awk '{print $1}')
	usual kept-empty/future.h sub/deep/c.h sub/b.h alias.h a.h
	after=$(ls -i "$F/build/sysroot/.headers-list" | awk '{print $1}')
	if [ "$before" = "$after" ]; then
		echo "the list was left alone" >>"$F.out"
	else
		echo "the list was replaced" >>"$F.out"
	fi
}
cat >"$WORK/same_list.expected" <<'SAME_LIST'
rc=0
rc=0
the list was left alone
dir .
dir ./build
dir ./build/sysroot
file ./build/sysroot/.headers-list
    a.h
    alias.h
    kept-empty/future.h
    sub/b.h
    sub/deep/c.h
dir ./build/sysroot/usr
dir ./build/sysroot/usr/include
file ./build/sysroot/usr/include/a.h
link ./build/sysroot/usr/include/alias.h
dir ./build/sysroot/usr/include/kept-empty
file ./build/sysroot/usr/include/late.h
dir ./build/sysroot/usr/include/sub
file ./build/sysroot/usr/include/sub/b.h
dir ./build/sysroot/usr/include/sub/deep
file ./build/sysroot/usr/include/sub/deep/c.h
dir ./outside
dir ./outside/dir
file ./outside/dir/inner.h
file ./outside/keep.h
SAME_LIST
check same_list

# A list that is shorter than the last one, and then one that is longer.
case_changed_list() {
	fixture
	usual a.h sub/b.h
	usual a.h
	echo "sub/b.h back" >"$F/build/sysroot/usr/include/late.h"
	usual a.h late.h
}
{
	cat <<'CHANGED'
rc=0
rc=0
rc=0
dir .
dir ./build
dir ./build/sysroot
file ./build/sysroot/.headers-list
    a.h
    late.h
dir ./build/sysroot/usr
dir ./build/sysroot/usr/include
file ./build/sysroot/usr/include/a.h
file ./build/sysroot/usr/include/late.h
dir ./outside
dir ./outside/dir
file ./outside/dir/inner.h
file ./outside/keep.h
CHANGED
} >"$WORK/changed_list.expected"
check changed_list

# A build without a sysroot yet, and one without even its directory.
case_no_sysroot() {
	mkdir build
	usual a.h
}
cat >"$WORK/no_sysroot.expected" <<'NO_SYSROOT'
rc=0
dir .
dir ./build
dir ./build/sysroot
file ./build/sysroot/.headers-list
    a.h
NO_SYSROOT
check no_sysroot

case_no_build() {
	usual a.h
}
cp "$WORK/no_sysroot.expected" "$WORK/no_build.expected"
check no_build

# Relative paths, as some platforms give them.
case_relative() {
	fixture
	tool --build build --include build/sysroot/usr/include --list build/sysroot/.headers-list $HEADERS
}
{ echo rc=0; cleaned; } >"$WORK/relative.expected"
check relative

# A build reached through a link, "..", a trailing separator and "--name=value".
case_linked_build() {
	fixture
	ln -s build build-link
	tool "--build=$F/build-link" "--include=$F/build-link/sysroot/usr/../usr/include/" "--list=$F/build/sysroot/.headers-list" $HEADERS
}
{
	echo rc=0
	# "-" sorts before "/", so the link comes before what is in build.
	cleaned | sed 's|^dir ./build$|&\
link ./build-link|'
} >"$WORK/linked_build.expected"
check linked_build

# The directory of the headers must be the build's own sysroot/usr/include.
case_outside_include() {
	fixture
	tool --build "$F/build" --include "$F/outside" --list "$F/build/sysroot/.headers-list" a.h
}
{
	printf '%s\n' 'sysroot-headers: the directory of the headers is @/outside, not @/build/sysroot/usr/include; nothing is removed' rc=1
	untouched
} >"$WORK/outside_include.expected"
check outside_include

# The sysroot's include is a link to another directory.
case_include_link() {
	mkdir -p build/sysroot/usr outside
	echo keep >outside/keep.h
	ln -s ../../../outside build/sysroot/usr/include
	usual a.h
}
cat >"$WORK/include_link.expected" <<'INCLUDE_LINK'
sysroot-headers: the directory of the headers is @/outside, not @/build/sysroot/usr/include; nothing is removed
rc=1
dir .
dir ./build
dir ./build/sysroot
dir ./build/sysroot/usr
link ./build/sysroot/usr/include
dir ./outside
file ./outside/keep.h
INCLUDE_LINK
check include_link

# A directory above it is a link.
case_usr_link() {
	mkdir -p build/sysroot other/include
	echo keep >other/include/keep.h
	ln -s ../../other build/sysroot/usr
	usual a.h
}
cat >"$WORK/usr_link.expected" <<'USR_LINK'
sysroot-headers: the directory of the headers is @/other/include, not @/build/sysroot/usr/include; nothing is removed
rc=1
dir .
dir ./build
dir ./build/sysroot
link ./build/sysroot/usr
dir ./other
dir ./other/include
file ./other/include/keep.h
USR_LINK
check usr_link

# Empty and blank values.
case_empty_values() {
	fixture
	tool --build "" --include build/sysroot/usr/include --list build/sysroot/.headers-list a.h
	tool --build build --include "  " --list build/sysroot/.headers-list a.h
}
{
	printf '%s\n' "sysroot-headers: the build directory ('') or the directory of the headers ('build/sysroot/usr/include') is empty" rc=1
	printf '%s\n' "sysroot-headers: the build directory ('build') or the directory of the headers ('  ') is empty" rc=1
	untouched
} >"$WORK/empty_values.expected"
check empty_values

case_no_headers() {
	fixture
	usual
}
{
	printf '%s\n' 'sysroot-headers: no header is given; nothing is removed' rc=1
	untouched
} >"$WORK/no_headers.expected"
check no_headers

# Headers that are not plain paths below the directory.
case_bad_headers() {
	fixture
	tab=$(printf 'x\ty/.')
	for header in ../x /abs a//b a/./b a/.. a/../b "" . .. sub/ "it's/.." "$tab" 'back\slash/.'; do
		usual a.h "$header"
	done
}
{
	for shown in "'../x'" "'/abs'" "'a//b'" "'a/./b'" "'a/..'" "'a/../b'" "''" "'.'" "'..'" "'sub/'" "\"it's/..\"" "'x\\ty/.'" "'back\\\\slash/.'"; do
		printf '%s\n' "sysroot-headers: $shown is not a path below the directory of the headers; nothing is removed" rc=1
	done
	untouched
} >"$WORK/bad_headers.expected"
check bad_headers

# A list that cannot be read: nothing is removed.
case_list_directory() {
	fixture
	mkdir build/sysroot/.headers-list
	usual a.h
}
{
	printf '%s\n' "sysroot-headers: [Errno 21] Is a directory: '@/build/sysroot/.headers-list'" rc=1
	untouched | sed 's|^dir ./build/sysroot$|&\
dir ./build/sysroot/.headers-list|'
} >"$WORK/list_directory.expected"
check list_directory

# Permissions stop nothing for root.
if [ "$(id -u)" -ne 0 ]; then
	# A list that cannot be written: the headers go, the list stays as it was.
	case_list_read_only() {
		fixture
		mkdir locked
		echo old >locked/list
		chmod 555 locked
		tool --build "$F/build" --include "$F/build/sysroot/usr/include" --list "$F/locked/list" $HEADERS
		chmod 755 locked
	}
	cat >"$WORK/list_read_only.expected" <<'READ_ONLY'
sysroot-headers: [Errno 13] Permission denied: '@/locked/list.tmp.PID'
rc=1
dir .
dir ./build
dir ./build/sysroot
dir ./build/sysroot/usr
dir ./build/sysroot/usr/include
file ./build/sysroot/usr/include/a.h
link ./build/sysroot/usr/include/alias.h
dir ./build/sysroot/usr/include/kept-empty
dir ./build/sysroot/usr/include/sub
file ./build/sysroot/usr/include/sub/b.h
dir ./build/sysroot/usr/include/sub/deep
file ./build/sysroot/usr/include/sub/deep/c.h
dir ./locked
file ./locked/list
    old
dir ./outside
dir ./outside/dir
file ./outside/dir/inner.h
file ./outside/keep.h
READ_ONLY
	check list_read_only

	# A file that cannot be removed: what came before it is gone, the list stays.
	case_file_locked() {
		fixture
		echo old >build/sysroot/.headers-list
		chmod 555 build/sysroot/usr/include/old
		usual $HEADERS
		chmod 755 build/sysroot/usr/include/old
	}
	cat >"$WORK/file_locked.expected" <<'FILE_LOCKED'
sysroot-headers: [Errno 13] Permission denied: 'd.h'
rc=1
dir .
dir ./build
dir ./build/sysroot
file ./build/sysroot/.headers-list
    old
dir ./build/sysroot/usr
dir ./build/sysroot/usr/include
file ./build/sysroot/usr/include/a.h
link ./build/sysroot/usr/include/alias.h
dir ./build/sysroot/usr/include/kept-empty
dir ./build/sysroot/usr/include/old
file ./build/sysroot/usr/include/old/d.h
dir ./build/sysroot/usr/include/old/older
file ./build/sysroot/usr/include/old/older/e.h
file ./build/sysroot/usr/include/stale.h
dir ./build/sysroot/usr/include/sub
file ./build/sysroot/usr/include/sub/b.h
dir ./build/sysroot/usr/include/sub/deep
file ./build/sysroot/usr/include/sub/deep/c.h
file ./build/sysroot/usr/include/sub/stale.h
dir ./outside
dir ./outside/dir
file ./outside/dir/inner.h
file ./outside/keep.h
FILE_LOCKED
	check file_locked

	# A directory that cannot be read.
	case_directory_locked() {
		fixture
		echo old >build/sysroot/.headers-list
		chmod 000 build/sysroot/usr/include/sub
		usual $HEADERS
		chmod 755 build/sysroot/usr/include/sub
	}
	cat >"$WORK/directory_locked.expected" <<'DIRECTORY_LOCKED'
sysroot-headers: [Errno 13] Permission denied: 'sub'
rc=1
dir .
dir ./build
dir ./build/sysroot
file ./build/sysroot/.headers-list
    old
dir ./build/sysroot/usr
dir ./build/sysroot/usr/include
file ./build/sysroot/usr/include/a.h
link ./build/sysroot/usr/include/alias.h
dir ./build/sysroot/usr/include/kept-empty
dir ./build/sysroot/usr/include/sub
file ./build/sysroot/usr/include/sub/b.h
dir ./build/sysroot/usr/include/sub/deep
file ./build/sysroot/usr/include/sub/deep/c.h
file ./build/sysroot/usr/include/sub/stale.h
dir ./outside
dir ./outside/dir
file ./outside/dir/inner.h
file ./outside/keep.h
DIRECTORY_LOCKED
	check directory_locked
else
	echo "NOTE: run as root: the cases of permissions are skipped"
fi

# A command line that cannot be read ends with status 2.
case_usage() {
	fixture
	{
		$TOOL --build build --include build/sysroot/usr/include a.h
		echo "rc=$?"
		$TOOL --build build --include build/sysroot/usr/include a.h --list
		echo "rc=$?"
		$TOOL --build build --include build/sysroot/usr/include --list build/list --other a.h
		echo "rc=$?"
	} 2>/dev/null >>"$F.out"
}
{
	printf '%s\n' rc=2 rc=2 rc=2
	untouched
} >"$WORK/usage.expected"
check usage

# Four runs at once on the same tree, as two makes would.
case_at_once() {
	include=$F/build/sysroot/usr/include
	mkdir -p "$include"
	echo a >"$include/a.h"
	for directory in 1 2 3 4 5 6 7 8 9 10; do
		mkdir -p "$include/d$directory/e"
		for file in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
			echo x >"$include/d$directory/$file.h"
			echo x >"$include/d$directory/e/$file.h"
		done
	done
	for make in 1 2 3 4; do
		$TOOL --build "$F/build" --include "$include" --list "$F/build/sysroot/.headers-list" a.h >"$F.$make" 2>&1 &
		eval "pid$make=\$!"
	done
	for make in 1 2 3 4; do
		eval "wait \$pid$make"
		echo "rc=$?" >>"$F.out"
		cat "$F.$make" >>"$F.out"
	done
}
cat >"$WORK/at_once.expected" <<'AT_ONCE'
rc=0
rc=0
rc=0
rc=0
dir .
dir ./build
dir ./build/sysroot
file ./build/sysroot/.headers-list
    a.h
dir ./build/sysroot/usr
dir ./build/sysroot/usr/include
file ./build/sysroot/usr/include/a.h
AT_ONCE
check at_once

# The changes made in the middle of a run, which only the tool built with them
# can see.
REFERENCE=

# raced CALL NAME [LINK]: the usual command line with one change.
raced() {
	mkdir away
	RACE_CALL=$1
	RACE_NAME=$2
	RACE_AWAY=$F/away
	export RACE_CALL RACE_NAME RACE_AWAY
	if [ $# -gt 2 ]; then
		RACE_LINK=$3
		export RACE_LINK
	fi
	TOOL=$WORK/tool-race
	usual $HEADERS
}

# A name another make takes away first: the run goes on.
case_gone_at_stat() {
	fixture
	raced stat stale.h
}
{
	printf '%s\n' 'race: stale.h moved before stat' rc=0
	cleaned | beside "dir ./away" "file ./away/stale.h"
} >"$WORK/gone_at_stat.expected"
check gone_at_stat

case_gone_at_unlink() {
	fixture
	raced unlink stale.h
}
{
	printf '%s\n' 'race: stale.h moved before unlink' rc=0
	cleaned | beside "dir ./away" "file ./away/stale.h"
} >"$WORK/gone_at_unlink.expected"
check gone_at_unlink

case_gone_at_open() {
	fixture
	raced open old
}
{
	printf '%s\n' 'race: old moved before open' rc=0
	cleaned | beside "dir ./away" "dir ./away/old" "file ./away/old/d.h" "dir ./away/old/older" "file ./away/old/older/e.h"
} >"$WORK/gone_at_open.expected"
check gone_at_open

# The directory is gone when it is to be removed itself.
case_gone_at_rmdir() {
	fixture
	raced unlink extra-empty
}
{
	printf '%s\n' 'race: extra-empty moved before unlink' rc=0
	cleaned | beside "dir ./away" "dir ./away/extra-empty"
} >"$WORK/gone_at_rmdir.expected"
check gone_at_rmdir

# A link put in the place of a directory meanwhile leads nowhere.
case_swapped_sub() {
	fixture
	raced open sub "$F/outside/dir"
}
cat >"$WORK/swapped_sub.expected" <<'SWAPPED_SUB'
race: sub moved before open
sysroot-headers: [Errno 20] Not a directory: 'sub'
rc=1
dir .
dir ./away
dir ./away/sub
file ./away/sub/b.h
dir ./away/sub/deep
file ./away/sub/deep/c.h
file ./away/sub/stale.h
dir ./build
dir ./build/sysroot
dir ./build/sysroot/usr
dir ./build/sysroot/usr/include
file ./build/sysroot/usr/include/a.h
link ./build/sysroot/usr/include/alias.h
dir ./build/sysroot/usr/include/kept-empty
link ./build/sysroot/usr/include/sub
dir ./outside
dir ./outside/dir
file ./outside/dir/inner.h
file ./outside/keep.h
SWAPPED_SUB
check swapped_sub

# The same on the way down to the directory of the headers.
case_swapped_usr() {
	fixture
	mkdir -p decoy/include
	echo victim >decoy/include/victim.h
	raced open usr "$F/decoy"
}
{
	printf '%s\n' 'race: usr moved before open' "sysroot-headers: [Errno 20] Not a directory: 'usr'" rc=1
	printf '%s\n' 'dir .' 'dir ./away'
	untouched | sed -n 's|^\([a-z]*\) ./build/sysroot/usr|\1 ./away/usr|p'
	cat <<'SWAPPED_USR'
dir ./build
dir ./build/sysroot
link ./build/sysroot/usr
dir ./decoy
dir ./decoy/include
file ./decoy/include/victim.h
dir ./outside
dir ./outside/dir
file ./outside/dir/inner.h
file ./outside/keep.h
SWAPPED_USR
} >"$WORK/swapped_usr.expected"
check swapped_usr

if [ "$FAILED" -ne 0 ]; then
	echo "sysroot-headers: FAILED"
	exit 1
fi
echo "sysroot-headers: all checks passed"

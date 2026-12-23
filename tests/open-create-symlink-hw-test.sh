#!/bin/sh
# Checks on a running system that open with O_CREAT creates the target of a
# symbolic link that leads nowhere, and what it refuses.
#
#   sh open-create-symlink-hw-test.sh PROGRAM [PARENT [OTHER]]
#
# PROGRAM is tests/open-create-symlink-hw-test.c built for the system, for
# example with its own compiler:
#   cc -o open-create-symlink-hw-test open-create-symlink-hw-test.c
#
# Run it as an ordinary user.  Everything happens in a new directory made in
# PARENT (the current directory by default); with OTHER, a directory on
# another file system, a new directory is made there too and a link leads
# from the first into it.  Nothing is removed: the last line but one names
# the directories.  Each check prints PASS or FAIL, and the script exits 1
# if any failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u

if [ $# -lt 1 ] || [ ! -x "$1" ]; then
	echo "usage: sh $0 PROGRAM [PARENT [OTHER]]" >&2
	exit 2
fi
if [ "$(id -u)" -eq 0 ]; then
	echo "run this as an ordinary user, not as root" >&2
	exit 2
fi

# The program and the parents by absolute paths, for the cd below.
case $1 in
/*) PROGRAM=$1 ;;
*) PROGRAM=$(pwd)/$1 ;;
esac
PARENT=$(cd "${2:-.}" && pwd) || exit 2
OTHER=
if [ $# -ge 3 ]; then
	OTHER=$(cd "$3" && pwd) || exit 2
fi

WORK=$PARENT/open-create-symlink.$$
mkdir "$WORK" || exit 2
cd "$WORK" || exit 2
umask 022
passed=0
failed=0

# result NAME GOT WANTED: WANTED may give alternatives as A|B.
result() {
	case "|$3|" in
	*"|$2|"*)
		echo "PASS $1"
		passed=$((passed + 1))
		;;
	*)
		echo "FAIL $1: got $2, expected $3"
		failed=$((failed + 1))
		;;
	esac
}

# opened NAME WANTED FLAGS PATH [DIRECTORY]: one open and its result.
opened() {
	name=$1
	wanted=$2
	shift 2
	result "$name" "$("$PROGRAM" open "$@" 2>&1)" "$wanted"
}

# made NAME PATH: the path is a regular file and no link.
made() {
	if [ -f "$2" ] && [ ! -h "$2" ]; then
		result "$1" yes yes
	else
		result "$1" no yes
	fi
}

# absent NAME PATH: nothing has the name.
absent() {
	if [ -e "$2" ] || [ -h "$2" ]; then
		result "$1" there absent
	else
		result "$1" absent absent
	fi
}

mkdir store store/sub locked || exit 2

# The shell's own redirection: the target is made and written.
ln -s store/x l
if { echo a > l; } 2>/dev/null; then
	result "redirect to a dangling link" OK OK
else
	result "redirect to a dangling link" refused OK
fi
made "redirect made the target" store/x
result "redirect wrote the target" "$(cat store/x 2>/dev/null)" a
if [ -h l ]; then
	result "the link is still a link" yes yes
else
	result "the link is still a link" no yes
fi

# Where the link leads.
ln -s "$WORK/store/abs" to-abs
opened "absolute target" OK wc to-abs
made "absolute target made" store/abs
ln -s chain2 chain1
ln -s store/near chain2
ln -s sub/deep store/near
opened "chain of links" OK wc chain1
made "chain made its end" store/sub/deep
absent "chain left no name beside it" sub/deep
ln -s ../over store/back
opened "target above the link" OK wc store/back
made "target above the link made" over
ln -s near2 store/at
opened "openat from a directory" OK wc at store
made "openat made it beside the link" store/near2
absent "openat left nothing here" near2
ln -s ro store/read
opened "read-only open creates too" OK rc store/read
made "read-only open made the target" store/ro

# O_EXCL and O_NOFOLLOW stop at the link.
ln -s store/excl to-excl
opened "O_EXCL on a dangling link" EEXIST wcx to-excl
opened "O_EXCL and O_NOFOLLOW on it" EEXIST wcxn to-excl
opened "O_NOFOLLOW on it" ELOOP wcn to-excl
absent "they made nothing" store/excl
ln -s store/x to-x
opened "O_EXCL on a link to a file" EEXIST wcx to-x
opened "O_EXCL on a new name" OK wcx store/fresh
opened "O_EXCL on it again" EEXIST wcx store/fresh

# What cannot be made.
ln -s loop2 loop1
ln -s loop1 loop2
opened "loop" ELOOP wc loop1
opened "O_EXCL on a loop" EEXIST wcx loop1
ln -s nodir/x to-nodir
opened "target directory is missing" ENOENT wc to-nodir
ln -s store/x/y to-under-file
opened "target is below a file" ENOTDIR wc to-under-file
ln -s store/slash/ to-slash
opened "target ends in a slash" "ENOENT|ENOTDIR" wc to-slash
absent "slash made nothing" store/slash
ln -s store/slash2 to-slash2
opened "link followed by a slash" "ENOENT|ENOTDIR" wc to-slash2/
absent "link and slash made nothing" store/slash2
opened "new name followed by a slash" "ENOENT|ENOTDIR" wc plain/
absent "name and slash made nothing" plain
opened "existing file followed by a slash" ENOTDIR wc store/x/
opened "link to a file followed by a slash" ENOTDIR wc to-x/
ln -s store to-dir
opened "target is a directory" EISDIR wc to-dir
opened "read-only O_CREAT of a directory" EISDIR rc store
opened "read-only O_CREAT of a link to one" EISDIR rc to-dir
opened "read-only open of a directory" OK r store
chmod 555 locked
ln -s locked/x to-locked
opened "target directory is not writable" EACCES wc to-locked
absent "nothing made there" locked/x
opened "no O_CREAT" ENOENT w to-excl

# A link to a file that is there keeps and truncates it as before.
opened "link to a file" OK wc to-x
result "its data is kept" "$(cat store/x 2>/dev/null)" a
opened "link to a file, O_TRUNC" OK wct to-x
if [ -s store/x ]; then
	result "its data is gone" no yes
else
	result "its data is gone" yes yes
fi

# Many processes make the end of one link at once: one file, no failure.
round=1
bad=0
while [ "$round" -le 20 ]; do
	ln -s "store/race$round" "to-race$round"
	answer=$("$PROGRAM" race "to-race$round" 16 2>&1)
	lines=$(grep -c line "store/race$round" 2>/dev/null)
	if [ "$answer" != OK ] || [ "${lines:-0}" -ne 16 ]; then
		echo "  round $round: $answer, ${lines:-no} lines"
		bad=$((bad + 1))
	fi
	round=$((round + 1))
done
result "16 processes at once, 20 rounds" "$bad" 0

# A link into another file system.
if [ -n "$OTHER" ]; then
	FAR=$OTHER/open-create-symlink.$$
	mkdir "$FAR" || exit 2
	ln -s "$FAR/x" to-far
	opened "target on another file system" OK wc to-far
	made "target made there" "$FAR/x"
	echo "directories: $WORK $FAR"
else
	echo "SKIP target on another file system (no OTHER given)"
	echo "directories: $WORK"
fi

if [ "$failed" -ne 0 ]; then
	echo "open-create-symlink-hw-test: FAIL ($passed passed, $failed failed)"
	exit 1
fi
echo "open-create-symlink-hw-test: PASS ($passed passed)"

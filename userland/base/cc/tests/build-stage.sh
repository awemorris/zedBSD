#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds one self-host stage: every source of selfhost-sources.txt is
# compiled from SRCDIR with its relative path (so __FILE__ is the same on
# every host), each program is linked, and the cksum of every object and
# program is written to OUTDIR/sums.txt with paths relative to OUTDIR.
# The last line is "build-stage: PASS <files>".
#
# usage: sh build-stage.sh CC OUTDIR SRCDIR [CCFLAG...]
#
# CC is the compiler command as words ("/path/cc --target x86_64 --sysroot
# /path/sysroot"), expanded without quoting, so a path must not hold a
# space.  The script changes into SRCDIR, so every path in CC must be
# absolute (or relative to SRCDIR).  OUTDIR may be relative to the current
# directory of the call and must not hold objects or programs of an earlier
# run.  SRCDIR holds the sources and tests/selfhost-sources.txt, whose
# lines are "program: file file ...".  Every file is compiled once, in the
# order of its first appearance, as "CC -c -O1 -I . CCFLAG... -o
# OUTDIR/obj/<file with .o> <file>", and a program is linked as "CC
# CCFLAG... -o OUTDIR/bin/<program> <its objects in the order of its line>".
#

set -u

# Refuses a call with too few arguments with the usage line.
if [ $# -lt 3 ]; then
	echo "usage: sh build-stage.sh CC OUTDIR SRCDIR [CCFLAG...]" >&2
	exit 2
fi

cc=$1
outdir=$2
srcdir=$3
shift 3

# Makes OUTDIR absolute, since the script changes the directory.
case $outdir in
/*) ;;
*) outdir=$(pwd)/$outdir ;;
esac

# Refuses an OUTDIR that holds an earlier run (nothing is removed, and old
# files must not get into the sums).
if [ -e "$outdir/obj" ] || [ -e "$outdir/bin" ]; then
	echo "build-stage: FAIL (OUTDIR is not empty)"
	exit 1
fi

if ! cd "$srcdir" 2> /dev/null; then
	echo "build-stage: FAIL (no SRCDIR)"
	exit 1
fi
list=tests/selfhost-sources.txt
if [ ! -f "$list" ]; then
	echo "build-stage: FAIL (no $list)"
	exit 1
fi

mkdir -p "$outdir/obj" "$outdir/bin"

# Compiles each source once, in the order of its first appearance.
seen=" "
while read -r name files; do
	case $name in
	''|'#'*) continue ;;
	esac
	for source in $files; do
		case $seen in
		*" $source "*) continue ;;
		esac
		seen="$seen$source "
		object=$outdir/obj/${source%.c}.o
		mkdir -p "$(dirname "$object")"
		if ! $cc -c -O1 -I . "$@" -o "$object" "$source" < /dev/null; then
			echo "build-stage: FAIL (compile of $source)"
			exit 1
		fi
	done
done < "$list"

# Links each program from the objects of its line.
while read -r name files; do
	case $name in
	''|'#'*) continue ;;
	esac
	program=${name%:}
	objects=
	for source in $files; do
		objects="$objects $outdir/obj/${source%.c}.o"
	done
	if ! $cc "$@" -o "$outdir/bin/$program" $objects < /dev/null; then
		echo "build-stage: FAIL (link of $program)"
		exit 1
	fi
done < "$list"

# Writes the cksum of every file, in the order of its path, relative to OUTDIR.
cd "$outdir" || exit 1
if ! cksum $(find obj bin -type f | LC_ALL=C sort) > sums.txt.tmp || ! mv -f sums.txt.tmp sums.txt; then
	echo "build-stage: FAIL (sums)"
	exit 1
fi

echo "build-stage: PASS $(grep -c . sums.txt)"
exit 0

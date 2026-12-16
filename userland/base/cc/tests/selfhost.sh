#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the self-host stages S0h, S1, S2, S3 and S1z and compares them: S2
# and S3 byte for byte, and the objects of S1 with those of S2 and of S1z.
# The last line is "selfhost: PASS (a) (b) (c)" or "selfhost: FAIL ..." (the
# comparisons that failed); the exit status is 0 for PASS, 1 for FAIL and 2
# when the call or its preparation is wrong.
#
# usage: sh selfhost.sh --arch ARCH --mode static|dynamic --sysroot DIR --out DIR [--s0z FILE] [--guest-dir DIR]
#        sh selfhost.sh --compare OUT
#
# The stages:
#   S0h  the tools built on the host as cross tools (build-host-tools.sh).
#   S1   the tools built on the host by S0h (build-stage.sh), for the guest.
#   S2   built in the guest by S1 from the source tree sent to the guest.
#   S3   built in the guest by S2.
#   S1z  built in the guest by S0z, the tools built by another compiler
#        (--s0z FILE, a program for the guest; /usr/bin/cc of the guest
#        when it is not given).
# The comparisons:
#   (a) the objects and programs of S2 and S3 are the same.
#   (b) the objects of S1 and S2 are the same.
#   (c) the objects of S1 and S1z are the same.
# A comparison with no files in a stage fails.  The programs of S1 and S1z
# are not compared, since they depend on the libraries they were linked
# with.
#
# The guest is driven through the command in the environment variable
# ZCC_GUEST_SHELL, called as "$ZCC_GUEST_SHELL ARCH COMMAND": it runs
# COMMAND with the shell of the guest, gives its own standard input to the
# command and returns the standard output and the exit status of the
# command.  It is also the one that limits the time of a command.
#
# --guest-dir (default /tmp/zcc-selfhost, an absolute path) must not exist in
# the guest; it receives the sources (src), S1 (s1), S0z (s0z) and the stages
# (s2, s3, s1z).  --out receives the stages (s0h, s1, s2, s3, s1z; each of
# the guest's has its sums.txt), the log of each stage (NAME.log), what is
# sent to the guest (send) and the files of the guest that differ (diff/STAGE/PATH).
#
# --compare OUT only compares the existing OUT/{s1,s2,s3,s1z}/sums.txt.
#

set -u

usage="usage: sh selfhost.sh --arch ARCH --mode static|dynamic --sysroot DIR --out DIR [--s0z FILE] [--guest-dir DIR] | --compare OUT"

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "$usage" >&2
	exit 2
fi

arch=
mode=
sysroot=
out=
s0z=
guest=/tmp/zcc-selfhost
compare_only=

# Reads the options.
while [ $# -gt 0 ]; do
	if [ $# -lt 2 ]; then
		echo "$usage" >&2
		exit 2
	fi
	case $1 in
	--arch) arch=$2 ;;
	--mode) mode=$2 ;;
	--sysroot) sysroot=$2 ;;
	--out) out=$2 ;;
	--s0z) s0z=$2 ;;
	--guest-dir) guest=$2 ;;
	--compare) compare_only=$2 ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	shift 2
done

if [ -n "$compare_only" ]; then
	if [ -n "$arch$mode$sysroot$out$s0z" ]; then
		echo "$usage" >&2
		exit 2
	fi
	out=$compare_only
else
	case $mode in
	static|dynamic) ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	if [ -z "$arch" ] || [ -z "$sysroot" ] || [ -z "$out" ]; then
		echo "$usage" >&2
		exit 2
	fi
fi

script_dir=$(cd "$(dirname "$0")" && pwd)
cc_dir=$(cd "$script_dir/.." && pwd)

# The files of one stage with the lines of sums.txt that match a pattern, in
# the order of the path.
sums_lines() {
	grep "$3" "$1/$2/sums.txt" | LC_ALL=C sort -u
}

# Takes a file of the guest that differs into OUT/diff/STAGE/PATH (once).
fetch_diff() {
	if [ -n "$compare_only" ] || [ -e "$out/diff/$1/$2" ]; then
		return
	fi
	if ! $ZCC_GUEST_SHELL "$arch" "test -f $guest/$1/$2" < /dev/null; then
		return
	fi
	mkdir -p "$out/diff/$1/$(dirname "$2")"
	$ZCC_GUEST_SHELL "$arch" "cat $guest/$1/$2" > "$out/diff/$1/$2" < /dev/null
}

failed=

# Compares the lines of two stages that match a pattern: label, first stage,
# second stage, pattern, the stages of the guest to fetch the files from.
compare_stages() {
	label=$1
	first=$(sums_lines "$out" "$2" "$4")
	second=$(sums_lines "$out" "$3" "$4")
	if [ -z "$first" ]; then
		echo "selfhost: $label: no files in $2"
		failed="$failed $label"
		return
	fi
	if [ -z "$second" ]; then
		echo "selfhost: $label: no files in $3"
		failed="$failed $label"
		return
	fi
	# The lines that only one of the stages has, as paths.
	differing=$( { printf '%s\n' "$first"; printf '%s\n' "$second"; } | LC_ALL=C sort | uniq -u | sed 's/^[0-9]* [0-9]* //' | LC_ALL=C sort -u)
	if [ -z "$differing" ]; then
		return
	fi
	failed="$failed $label"
	for path in $differing; do
		echo "selfhost: $label: $2 and $3 differ in $path"
		for stage in $5; do
			fetch_diff "$stage" "$path"
		done
	done
}

# Runs the three comparisons and ends.
compare_and_exit() {
	for stage in s1 s2 s3 s1z; do
		if [ ! -f "$out/$stage/sums.txt" ]; then
			echo "selfhost: FAIL (no $out/$stage/sums.txt)"
			exit 2
		fi
	done
	objects='^[0-9][0-9]* [0-9][0-9]* obj/'
	compare_stages '(a)' s2 s3 . 's2 s3'
	compare_stages '(b)' s1 s2 "$objects" s2
	compare_stages '(c)' s1 s1z "$objects" s1z
	if [ -z "$failed" ]; then
		echo "selfhost: PASS (a) (b) (c)"
		exit 0
	fi
	echo "selfhost: FAIL$failed"
	exit 1
}

if [ -n "$compare_only" ]; then
	compare_and_exit
fi

# Needs the guest before any stage is built.
if [ -z "${ZCC_GUEST_SHELL:-}" ]; then
	echo "selfhost: FAIL (ZCC_GUEST_SHELL is not set)"
	exit 2
fi
case $guest in
/*) ;;
*)
	echo "selfhost: FAIL (--guest-dir is not an absolute path)"
	exit 2
	;;
esac
if [ ! -d "$sysroot" ]; then
	echo "selfhost: FAIL (no sysroot $sysroot)"
	exit 2
fi
if [ -n "$s0z" ] && [ ! -f "$s0z" ]; then
	echo "selfhost: FAIL (no S0z $s0z)"
	exit 2
fi

# Makes the paths absolute, since the stages run in other directories.
sysroot=$(cd "$sysroot" && pwd)
case $out in
/*) ;;
*) out=$(pwd)/$out ;;
esac
case $s0z in
''|/*) ;;
*) s0z=$(pwd)/$s0z ;;
esac

# Refuses an OUT that holds an earlier run (nothing is removed).
for name in s0h s1 s2 s3 s1z send diff; do
	if [ -e "$out/$name" ]; then
		echo "selfhost: FAIL ($out/$name exists)"
		exit 2
	fi
done

# The language and namespace of the host build (build-host-tools.sh): strict
# C89 with the POSIX names the sources use (vsnprintf, getpid).
flags="-std=c89 -D_POSIX_C_SOURCE=200809L"
if [ "$mode" = static ]; then
	flags="$flags -static"
fi

# Runs the guest's command and returns its status.
guest_run() {
	$ZCC_GUEST_SHELL "$arch" "$1"
}

if ! guest_run "test ! -e $guest" < /dev/null; then
	echo "selfhost: FAIL ($guest exists in the guest, or the guest does not answer)"
	exit 2
fi
mkdir -p "$out"

# Ends the run when the stage did not finish with "build-stage: PASS".
check_stage() {
	name=$1
	seconds=$(($(date +%s) - $2))
	last=$(tail -n 1 "$out/$name.log")
	case $last in
	'build-stage: PASS '*|'build-host-tools: PASS '*)
		echo "selfhost: $name built in $seconds s"
		;;
	*)
		echo "selfhost: FAIL (stage $name, see $out/$name.log)"
		exit 1
		;;
	esac
}

# S0h and S1 on the host.
start=$(date +%s)
sh "$script_dir/build-host-tools.sh" "$out/s0h" > "$out/s0h.log" 2>&1
check_stage s0h "$start"
start=$(date +%s)
sh "$script_dir/build-stage.sh" "$out/s0h/cc --target $arch --sysroot $sysroot" "$out/s1" "$cc_dir" $flags > "$out/s1.log" 2>&1
check_stage s1 "$start"

# Collects what the guest needs: the sources of the tools (the manifest's
# files outside tests/, and the two files of the stage), S1 and S0z.
mkdir -p "$out/send/src/tests" "$out/send/s1"
while read -r file; do
	case $file in
	''|tests/*) continue ;;
	esac
	mkdir -p "$out/send/src/$(dirname "$file")"
	if ! cp "$cc_dir/$file" "$out/send/src/$file"; then
		echo "selfhost: FAIL (copy of $file)"
		exit 2
	fi
done < "$script_dir/manifest.txt"
cp "$script_dir/build-stage.sh" "$script_dir/selfhost-sources.txt" "$out/send/src/tests" || exit 2
cp "$out"/s1/bin/* "$out/send/s1" || exit 2
sent="src s1"
modes="s1/*"
if [ -n "$s0z" ]; then
	mkdir -p "$out/send/s0z"
	cp "$s0z" "$out/send/s0z/cc" || exit 2
	sent="$sent s0z"
	modes="$modes s0z/cc"
fi

# Sends it into the guest directory.
if ! (cd "$out/send" && tar cf - $sent) | guest_run "test ! -e $guest && mkdir -p $guest && cd $guest && tar xf - && chmod 755 $modes"; then
	echo "selfhost: FAIL (sending to the guest)"
	exit 1
fi

# S2, S3 and S1z in the guest, and their sums.
if [ -n "$s0z" ]; then
	zcc=$guest/s0z/cc
else
	zcc=/usr/bin/cc
fi
for pair in "s2:$guest/s1/cc" "s3:$guest/s2/bin/cc" "s1z:$zcc"; do
	name=${pair%%:*}
	start=$(date +%s)
	guest_run "sh $guest/src/tests/build-stage.sh ${pair#*:} $guest/$name $guest/src $flags" > "$out/$name.log" 2>&1 < /dev/null
	check_stage "$name" "$start"
	mkdir -p "$out/$name"
	if ! guest_run "cat $guest/$name/sums.txt" > "$out/$name/sums.txt" < /dev/null; then
		echo "selfhost: FAIL (sums of $name)"
		exit 1
	fi
done

compare_and_exit

#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds stage S0h: cc, c89, cpp, as and ld as host programs with the
# host compiler in strict C89, without sanitizers, as cross tools for
# zedBSD.  Every source is compiled from the compiler's directory with its
# relative path, so __FILE__, and with it the tools, do not depend on where
# the tree is.
#
# usage: sh build-host-tools.sh OUTDIR
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh build-host-tools.sh OUTDIR" >&2
	exit 2
fi

script_dir=$(cd "$(dirname "$0")" && pwd)
cc_dir=$(cd "$script_dir/.." && pwd)

outdir=$1
case $outdir in
/*) ;;
*) outdir=$(pwd)/$outdir ;;
esac

# The host compiler: gcc, or cc when there is no gcc.
compiler=gcc
if ! command -v gcc > /dev/null 2>&1; then
	compiler=cc
fi
flags="-std=c89 -pedantic -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I ."

# The files that hold a main; every other program source goes into the library.
mains="driver/ccd_main.c driver/ccd_c89.c driver/ccd_c99.c driver/ccd_c11.c driver/ccd_c17.c driver/ccd_c23.c cpp/pp_main.c as/as_main.c ld/ld_main.c"

mkdir -p "$outdir/obj"

# Works in the compiler's directory; OUTDIR is already absolute.
cd "$cc_dir" || exit 1

# The program sources of the tools (the manifest's .c files outside
# tests/), each as SOURCE:OBJECT with the object named after the path.
pairs=$(grep '\.c$' "$script_dir/manifest.txt" | grep -v '^tests/' | sed 'h; s|/|_|g; s|\.c$|.o|; H; x; s|\n|:|')

# The number of compiles that run at once: the online processors, or 4
# when the system does not say.
jobs=$(getconf NPROCESSORS_ONLN 2> /dev/null || getconf _NPROCESSORS_ONLN 2> /dev/null || nproc 2> /dev/null)
case $jobs in
'' | *[!0-9]* | 0) jobs=4 ;;
esac

# Compiles the sources in parallel: worker K compiles every JOBS-th source
# from the K-th, one at a time, and leaves "ok" or the source that failed
# in its status file.  The objects do not depend on the order.
worker=0
while [ "$worker" -lt "$jobs" ]; do
	: > "$outdir/obj/worker.$worker"
	(
		status=ok
		index=0
		for pair in $pairs; do
			if [ $((index % jobs)) -eq "$worker" ]; then
				source=${pair%%:*}
				if ! $compiler $flags -c "$source" -o "$outdir/obj/${pair#*:}"; then
					status=$source
					break
				fi
			fi
			index=$((index + 1))
		done
		echo "$status" > "$outdir/obj/worker.$worker"
	) &
	worker=$((worker + 1))
done
wait

# Fails on the first worker that did not finish its sources.
worker=0
while [ "$worker" -lt "$jobs" ]; do
	status=$(cat "$outdir/obj/worker.$worker")
	if [ "$status" != ok ]; then
		echo "build-host-tools: FAIL (compile of ${status:-a source})"
		exit 1
	fi
	worker=$((worker + 1))
done

# Lists the objects without a main in the manifest's order.
library_objects=
for pair in $pairs; do
	case " $mains " in
	*" ${pair%%:*} "*) ;;
	*) library_objects="$library_objects $outdir/obj/${pair#*:}" ;;
	esac
done

# Collects the objects without a main into one library.
if ! ar rcs "$outdir/libcctools.a.tmp" $library_objects || ! mv -f "$outdir/libcctools.a.tmp" "$outdir/libcctools.a"; then
	echo "build-host-tools: FAIL (libcctools.a)"
	exit 1
fi

# Links each program from its main and the library.
for pair in cc:driver_ccd_main.o c89:driver_ccd_c89.o cpp:cpp_pp_main.o as:as_as_main.o ld:ld_ld_main.o; do
	program=${pair%%:*}
	object=${pair#*:}
	if ! $compiler $flags -o "$outdir/$program" "$outdir/obj/$object" "$outdir/libcctools.a"; then
		echo "build-host-tools: FAIL (link of $program)"
		exit 1
	fi
done

echo "build-host-tools: PASS 5"
exit 0

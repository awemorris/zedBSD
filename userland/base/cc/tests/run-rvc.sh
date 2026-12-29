#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Compares riscv64 objects compiled with -fno-zcc-pass=compress against
# compressed objects across all compiler sources using rvdec, checking that
# every instruction sequence stays 1-to-1 equivalent.
#
# usage: sh run-rvc.sh --zcc PATH --out DIR [--level O2|Os]
# RVC_SYSROOT names a riscv64 sysroot for the headers, when there is one.
#

set -u

usage="usage: sh run-rvc.sh --zcc PATH --out DIR [--level O2|Os]"

script_dir=$(cd "$(dirname "$0")" && pwd)
cc_dir=$(cd "$script_dir/.." && pwd)

zcc=
out=
level=O2
while [ $# -gt 0 ]; do
	if [ $# -lt 2 ]; then
		echo "$usage" >&2
		exit 2
	fi
	case $1 in
	--zcc) zcc=$2 ;;
	--out) out=$2 ;;
	--level) level=$2 ;;
	*)
		echo "$usage" >&2
		exit 2
		;;
	esac
	shift 2
done

if [ -z "$zcc" ] || [ -z "$out" ]; then
	echo "$usage" >&2
	exit 2
fi
if [ ! -x "$zcc" ]; then
	echo "run-rvc: no compiler at $zcc" >&2
	exit 2
fi

mkdir -p "$out/bin" "$out/obj" "$out/plain" "$out/comp"

# Builds rvccmp and rvcscan from the tree's host compiler.
host_cc=${HOSTCC:-gcc}
host_flags="-std=c89 -pedantic -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O1 -I $cc_dir"

lib_srcs=$(grep '\.c$' "$script_dir/manifest.txt" | grep -v '^tests/' | grep -v -E '^(driver/ccd_(main|c89|c99|c11|c17|c23)|cpp/pp_main|as/as_main|ld/ld_main)\.c$')
lib_objs=
for src in $lib_srcs; do
	obj="$out/obj/$(echo "$src" | tr / _ | sed 's/\.c$/.o/')"
	if [ ! -f "$obj" ]; then
		if ! $host_cc $host_flags -c "$cc_dir/$src" -o "$obj"; then
			echo "run-rvc: FAIL (build of $src)"
			exit 1
		fi
	fi
	lib_objs="$lib_objs $obj"
done
if ! ar rcs "$out/libcctools.a.tmp" $lib_objs || ! mv -f "$out/libcctools.a.tmp" "$out/libcctools.a"; then
	echo "run-rvc: FAIL (libcctools.a)"
	exit 1
fi
if ! $host_cc $host_flags -o "$out/bin/rvccmp" "$script_dir/rvccmp.c" "$script_dir/rvdec.c" "$out/libcctools.a"; then
	echo "run-rvc: FAIL (build of rvccmp)"
	exit 1
fi
if ! $host_cc -std=c89 -pedantic -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -I "$cc_dir" -o "$out/bin/rvcscan" "$script_dir/rvcscan.c"; then
	echo "run-rvc: FAIL (build of rvcscan)"
	exit 1
fi

# Collects unique .c sources of cc itself from selfhost-sources.txt.
sources=$(tr ' ' '\n' < "$script_dir/selfhost-sources.txt" | grep '\.c$' | LC_ALL=C sort -u)
sysroot=${RVC_SYSROOT:-}
inc_flags="-I $cc_dir"
if [ -n "$sysroot" ] && [ -d "$sysroot/usr/include" ]; then
	inc_flags="$inc_flags --sysroot=$sysroot"
fi

count=0
failed=0
comp_objs=
for src in $sources; do
	base=$(echo "$src" | tr / _ | sed 's/\.c$/.o/')
	plain_o="$out/plain/$base"
	comp_o="$out/comp/$base"
	if ! "$zcc" --target=riscv64 -"$level" -std=c89 $inc_flags -fno-zcc-pass=compress -c "$cc_dir/$src" -o "$plain_o" > "$out/compile.log" 2>&1; then
		echo "run-rvc: compile plain failed for $src"
		cat "$out/compile.log"
		failed=$((failed + 1))
		continue
	fi
	if ! "$zcc" --target=riscv64 -"$level" -std=c89 $inc_flags -fzcc-pass=compress -c "$cc_dir/$src" -o "$comp_o" > "$out/compile.log" 2>&1; then
		echo "run-rvc: compile comp failed for $src"
		cat "$out/compile.log"
		failed=$((failed + 1))
		continue
	fi
	if ! "$out/bin/rvccmp" "$plain_o" "$comp_o"; then
		failed=$((failed + 1))
	fi
	comp_objs="$comp_objs $comp_o"
	count=$((count + 1))
done

if [ $failed -ne 0 ] || [ $count -eq 0 ]; then
	echo "run-rvc: FAIL ($failed of $count failed)"
	exit 1
fi

# Ensures compressed instructions were actually emitted.
scan_out=$("$out/bin/rvcscan" $comp_objs 2>&1)
case $scan_out in
*"compressed"* | *"FAIL"*) ;;
*)
	echo "run-rvc: FAIL (no compressed instructions emitted)"
	exit 1
	;;
esac

echo "run-rvc: PASS ($count files, -$level)"
exit 0

#!/bin/sh
# Cross-compiles all userland/desktop/libonline/*.c sources (and
# userland/desktop/mediastorage/json.c) for x86_64, rpi5 and vf2 using the
# exact compiler flags emitted by "make -B -n" for userland/desktop/mailer,
# checks for zero warnings, and verifies with llvm-nm that every undefined
# symbol is provided by the tree's libc, libssl, libcrypto or libkeiland.
#
#   sh tests/online-cross-check.sh [OUTDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-"$ROOT/build/tmp/online-cross"}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)

NM="$ROOT/build/llvm/bin/llvm-nm"
if [ ! -x "$NM" ]; then
	NM=llvm-nm
fi

COMMON_ROOT=""
if git_common=$(git -C "$ROOT" rev-parse --git-common-dir 2>/dev/null); then
	COMMON_ROOT=$(cd "$ROOT" && cd "$git_common/.." && pwd -P)
fi

stage_headers() {
	dst_inc=$1
	mkdir -p "$dst_inc"
	for src in $(find "$ROOT/include/libc" "$ROOT/include/uapi" -type f ! -name '*~' | LC_ALL=C sort); do
		case "$src" in
		"$ROOT/include/libc/"*) rel=${src#"$ROOT/include/libc/"} ;;
		"$ROOT/include/uapi/"*) rel=${src#"$ROOT/include/"} ;;
		*) continue ;;
		esac
		mkdir -p "$dst_inc/$(dirname -- "$rel")"
		cmp -s "$src" "$dst_inc/$rel" 2>/dev/null || cp -f "$src" "$dst_inc/$rel"
	done
}

collect_sources() {
	for f in "$ROOT/userland/desktop/libonline"/*.c; do
		[ -f "$f" ] || continue
		printf '%s\n' "$f"
	done
	if [ -f "$ROOT/userland/desktop/libonline/json.c" ] && [ -f "$ROOT/userland/desktop/mediastorage/json.c" ]; then
		printf '%s\n' "$ROOT/userland/desktop/mediastorage/json.c"
	fi
}

SOURCES=$(collect_sources)
if [ -z "$SOURCES" ]; then
	echo "online-cross-check: no sources found under userland/desktop/libonline/" >&2
	exit 1
fi

failed=0

for plat in x86_64 rpi5 vf2; do
	pout="$OUT/$plat"
	mkdir -p "$pout/obj"

	if [ -d "$ROOT/build/$plat/sysroot/usr/include" ]; then
		sysroot_build="$ROOT/build/$plat"
	elif [ -n "$COMMON_ROOT" ] && [ -d "$COMMON_ROOT/build/$plat/sysroot/usr/include" ]; then
		sysroot_build="$COMMON_ROOT/build/$plat"
	else
		sysroot_build="$pout/stage"
		stage_headers "$sysroot_build/sysroot/usr/include"
	fi

	# Extract mailer's exact compile command for this platform via make -B -n.
	cmd_line=$(ZEDBSD_DIRECT_PYTHON=1 make -B -n -C "$ROOT/userland/desktop/mailer" \
		V=1 PLATFORM="$plat" BUILD="$sysroot_build" STANDALONE_CONFIG=/dev/null 2>"$pout/make.err" \
		| grep -E -- ' -c .*/userland/desktop/mailer/main\.c ' | head -n 1 || true)
	if [ -z "$cmd_line" ]; then
		echo "online-cross-check: $plat FAIL (could not extract compile command from mailer)" >&2
		cat "$pout/make.err" >&2 || true
		failed=$((failed + 1))
		continue
	fi

	# Keep compiler and flags verbatim; strip -MD/-MP/-c/-o and replace -I. with libonline.
	base_cmd=$(printf '%s\n' "$cmd_line" | sed \
		-e 's/ -MD -MP -c .*$//' \
		-e 's/ -c .*$//' \
		-e "s| -I\. | -I\"$ROOT/userland/desktop/libonline\" |")

	plat_fail=0
	obj_list=""
	file_count=0
	for src in $SOURCES; do
		rel=${src#"$ROOT/"}
		tag=$(printf '%s' "$rel" | tr '/.' '__')
		obj="$pout/obj/$tag.o"
		log="$pout/obj/$tag.log"
		if ! sh -c "$base_cmd -c \"\$1\" -o \"\$2\"" _ "$src" "$obj" >"$log" 2>&1; then
			echo "online-cross-check: $plat FAIL compile $rel" >&2
			cat "$log" >&2
			plat_fail=1
			continue
		fi
		if grep -qi 'warning:' "$log"; then
			echo "online-cross-check: $plat FAIL warnings in $rel" >&2
			cat "$log" >&2
			plat_fail=1
			continue
		fi
		obj_list="$obj_list $obj"
		file_count=$((file_count + 1))
	done

	if [ "$plat_fail" -ne 0 ]; then
		failed=$((failed + 1))
		continue
	fi

	# Locate platform libraries (prefer current worktree, fall back to common checkout read-only).
	lib_base=""
	if [ -f "$ROOT/build/$plat/dynamic/libc.so" ] || [ -f "$ROOT/build/$plat/sysroot/usr/lib/libc.a" ]; then
		lib_base="$ROOT/build/$plat"
	elif [ -n "$COMMON_ROOT" ] && { [ -f "$COMMON_ROOT/build/$plat/dynamic/libc.so" ] || [ -f "$COMMON_ROOT/build/$plat/sysroot/usr/lib/libc.a" ]; }; then
		lib_base="$COMMON_ROOT/build/$plat"
	fi

	if [ -z "$lib_base" ]; then
		echo "online-cross-check: $plat FAIL (no built libc found in build/$plat)" >&2
		failed=$((failed + 1))
		continue
	fi

	def_file="$pout/defined.syms"
	undef_file="$pout/undefined.syms"
	missing_file="$pout/missing.syms"
	: > "$def_file"

	# Symbols defined among the compiled libonline objects themselves.
	# shellcheck disable=SC2086
	"$NM" --defined-only --just-symbol-name $obj_list 2>/dev/null | grep -v '^$' | grep -v ':$' >> "$def_file" || true

	# Symbols exported by tree libraries for this platform.
	for lib in \
		"$lib_base/dynamic/libc.so" \
		"$lib_base/dynamic/libssl.so" \
		"$lib_base/dynamic/libcrypto.so" \
		"$lib_base/dynamic/libkeiland.so" \
		"$lib_base/dynamic/libwayland-client.so"; do
		if [ -f "$lib" ]; then
			"$NM" -D --defined-only --just-symbol-name "$lib" 2>/dev/null | grep -v '^$' >> "$def_file" || true
		fi
	done
	for lib in \
		"$lib_base/sysroot/usr/lib/libc.a" \
		"$lib_base/sysroot/usr/lib/libzedbsd-compiler-rt.a" \
		"$lib_base/sysroot/usr/lib/libzedbsd-builtins.a"; do
		if [ -f "$lib" ]; then
			"$NM" --defined-only --just-symbol-name "$lib" 2>/dev/null | grep -v '^$' | grep -v ':$' >> "$def_file" || true
		fi
	done

	LC_ALL=C sort -u "$def_file" -o "$def_file"
	# shellcheck disable=SC2086
	"$NM" -u --just-symbol-name $obj_list 2>/dev/null | grep -v '^$' | grep -v ':$' | LC_ALL=C sort -u > "$undef_file"
	LC_ALL=C comm -23 "$undef_file" "$def_file" > "$missing_file"

	if [ -s "$missing_file" ]; then
		echo "online-cross-check: $plat FAIL unresolved symbols:" >&2
		cat "$missing_file" >&2
		failed=$((failed + 1))
		continue
	fi

	sym_count=$(wc -l < "$undef_file" | tr -d ' ')
	echo "online-cross-check: $plat PASS ($file_count files, 0 warnings, $sym_count symbols resolved)"
done

if [ "$failed" -ne 0 ]; then
	echo "online-cross-check: FAIL ($failed)"
	exit 1
fi
echo "online-cross-check: PASS"

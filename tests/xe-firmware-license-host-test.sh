#!/bin/sh
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks that the xe firmware is fetched only once both of its licenses are
# accepted, with small stand-in files served from the disk.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
mkdir -p "${TMPDIR:-$root/build/tmp}"
work=$(mktemp -d "${TMPDIR:-$root/build/tmp}/xe-firmware-license.XXXXXX")
revision=0123456789abcdef0123456789abcdef01234567
failures=0

# The stand-in files, and the entries that describe them.
mkdir "$work/upstream"
printf 'firmware\n' > "$work/upstream/blob.bin"
printf 'the first license\n' > "$work/upstream/LICENSE.xe"
printf 'the second license\n' > "$work/upstream/LICENSE.i915"
files=
for name in blob.bin LICENSE.xe LICENSE.i915; do
	size=$(wc -c < "$work/upstream/$name" | tr -d '[:space:]')
	hash=$(sha256sum "$work/upstream/$name" | awk '{print $1}')
	files="$files $name|$name|$size|$hash"
done

# Fetches into the cache root of one case, the answers coming from a file.
fetch() {
	make -C "$root/userland/firmware/xe" xe-firmware-fixture-cache \
		XE_FIRMWARE_CACHE_ROOT="$work/$1" \
		XE_FIRMWARE_BASE_URL="file://$work/upstream" \
		XE_FIRMWARE_REVISION="$revision" \
		XE_FIRMWARE_FILES="$files" \
		XE_FIRMWARE_LICENSE_PROMPT=y \
		XE_FIRMWARE_FETCH='curl --fail --silent --show-error' \
		< "$work/$1.answers" > "$work/$1.log" 2>&1
}

# A refusal has to fail and to leave no firmware behind.
refused() {
	status=0
	fetch "$1" || status=$?
	if test "$status" = 0; then
		echo "FAIL: $1: the fetch succeeded"
		failures=$((failures + 1))
	fi
	if ! grep -q 'the license was not accepted' "$work/$1.log"; then
		echo "FAIL: $1: the license was not asked about"
		failures=$((failures + 1))
	fi
	found=$(find "$work/$1" -name 'blob.bin' -o -name "*$revision*")
	if test -n "$found"; then
		echo "FAIL: $1: fetched without the license: $found"
		failures=$((failures + 1))
	fi
}

# No answer, a refusal of the first license, and a refusal of the second.
: > "$work/silent.answers"
printf 'no\n' > "$work/first.answers"
printf 'yes\nno\n' > "$work/second.answers"
refused silent
refused first
refused second

# Both accepted: the firmware is there and both texts are recorded.
printf 'yes\nyes\n' > "$work/accepted.answers"
if ! fetch accepted; then
	echo "FAIL: accepted: the fetch failed"
	failures=$((failures + 1))
fi
if ! cmp -s "$work/upstream/blob.bin" "$work/accepted/$revision/blob.bin"; then
	echo "FAIL: accepted: the firmware is missing"
	failures=$((failures + 1))
fi
recorded=$(wc -l < "$work/accepted/license-accepted" | tr -d '[:space:]')
if test "$recorded" != 2; then
	echo "FAIL: accepted: $recorded licenses recorded"
	failures=$((failures + 1))
fi

# Reports the outcome.
if test "$failures" != 0; then
	echo "FAIL ($failures; $work)"
	exit 1
fi
echo PASS

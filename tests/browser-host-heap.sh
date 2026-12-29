# Outputs the compiler flag for the heap a Linux host build was built with
# (<build_dir>/engine-heap): -DVM_HEAP_NEW=1 for new, nothing for old, and
# fails when the stamp is missing or unrecognized.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

browser_host_heap_flags() {
	_bhh_dir=$1
	_bhh_stamp="$_bhh_dir/engine-heap"
	if [ ! -r "$_bhh_stamp" ]; then
		printf 'browser-host-heap: missing %s\n' "$_bhh_stamp" >&2
		return 1
	fi
	if ! IFS= read -r _bhh_kind < "$_bhh_stamp"; then
		printf 'browser-host-heap: empty %s\n' "$_bhh_stamp" >&2
		return 1
	fi
	case "$_bhh_kind" in
	new)
		printf '%s\n' '-DVM_HEAP_NEW=1'
		;;
	old)
		;;
	*)
		printf 'browser-host-heap: unknown heap "%s" in %s\n' "$_bhh_kind" "$_bhh_stamp" >&2
		return 1
		;;
	esac
}

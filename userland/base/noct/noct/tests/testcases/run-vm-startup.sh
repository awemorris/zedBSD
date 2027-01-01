#!/bin/sh

#
# Starts VMs with too little memory and with small heaps.
#

set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
build_dir=${1:-"$root/build-static"}
case "$build_dir" in
/*) ;;
*) build_dir="$root/$build_dir" ;;
esac
cc=${CC:-cc}

# The test replaces the allocator of the library.
wrap='-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc'
wrap="$wrap -Wl,--wrap=strdup -Wl,--wrap=free"

# shellcheck disable=SC2086
"$cc" -I"$root/include" "$root/tests/testcases/alloc-failure-test.c" \
	"$build_dir/libnoct.a" -lm -lpthread $wrap \
	-o "$build_dir/alloc-failure-test"
"$build_dir/alloc-failure-test"

# A mistake in the collector can turn the start into an endless loop.
limit=
if command -v timeout >/dev/null 2>&1; then
    limit='timeout 120'
fi

"$cc" -I"$root/include" "$root/tests/testcases/small-nursery-test.c" \
	"$build_dir/libnoct.a" -lm -lpthread \
	-o "$build_dir/small-nursery-test"
$limit "$build_dir/small-nursery-test"

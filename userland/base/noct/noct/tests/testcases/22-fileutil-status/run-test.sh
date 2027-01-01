#!/bin/sh

set -eu

case "$(uname -s 2>/dev/null || echo unknown)" in
MINGW*|MSYS*|CYGWIN*|Windows_NT)
    echo 'Skipping FileUtil status tests on Windows.'
    exit 0
    ;;
esac

suite_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$suite_dir/../../.." && pwd)
build_dir=${1:-"$root/build-static"}
case "$build_dir" in
/*) ;;
*) build_dir="$root/$build_dir" ;;
esac
noct=${NOCT:-"$build_dir/noct"}

if [ -f "$build_dir/CMakeCache.txt" ] &&
   ! grep -q '^NOCT_ENABLE_API_FILE:BOOL=ON$' "$build_dir/CMakeCache.txt"; then
    echo 'Skipping FileUtil status tests (NOCT_ENABLE_API_FILE=OFF).'
    exit 0
fi

check_system=1
if [ -f "$build_dir/CMakeCache.txt" ] &&
   ! grep -q '^NOCT_ENABLE_API_SYSTEM:BOOL=ON$' "$build_dir/CMakeCache.txt"; then
    check_system=0
fi

tmp_root=${TMPDIR:-"$build_dir/test-tmp"}
mkdir -p "$tmp_root"
work=$(mktemp -d "$tmp_root/22-fileutil-status.XXXXXX")

cleanup()
{
    if [ -f "$work/unreadable.txt" ]; then
        chmod 644 "$work/unreadable.txt" 2>/dev/null || true
    fi
    rm -rf -- "$work"
}
trap cleanup EXIT HUP INT TERM

: > "$work/empty.txt"
printf 'abcde' > "$work/sized.txt"
mkdir -p "$work/dir"
printf 'abcde' > "$work/unreadable.txt"

check_unreadable=1
if [ "$(id -u)" -eq 0 ]; then
    check_unreadable=0
else
    chmod 000 "$work/unreadable.txt"
fi

echo 'FileUtil status tests'

run_one()
{
    label=$1
    shift
    echo "  $label"
    (
        ulimit -n 40
        out=$("$noct" "$@" "$suite_dir/status.noct" \
            "$work" "$check_unreadable" "$check_system")
        test "$out" = ok
    )
}

run_one 'interpreter' -j0
run_one 'JIT' -j
run_one 'JIT + -O2' -j -O2

echo 'All FileUtil status tests passed.'

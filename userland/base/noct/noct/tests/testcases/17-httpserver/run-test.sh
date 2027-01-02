#!/bin/sh

set -eu

suite_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$suite_dir/../../.." && pwd)
NOCT=${NOCT:-"$root/build-static/noct"}
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT HUP INT TERM

cd "$suite_dir"

# A single-threaded build has no Thread API, which some of the cases use.
threads=1
build_dir=$(dirname -- "$NOCT")
if [ -f "$build_dir/CMakeCache.txt" ]; then
    for option in NOCT_ENABLE_MULTITHREAD NOCT_ENABLE_API_THREAD; do
        if ! grep -q "^$option:BOOL=ON\$" "$build_dir/CMakeCache.txt"; then
            threads=0
        fi
    done
fi
if [ -f "$build_dir/CMakeCache.txt" ] &&
   ! grep -q '^NOCT_ENABLE_API_HTTPSERVER:BOOL=ON$' "$build_dir/CMakeCache.txt"; then
    echo 'NoctLang HttpServer Tests (skipped: the build has no HttpServer API)'
    exit 0
fi

# Tells whether a case cannot run in this build.
skipped()
{
    [ "$threads" -eq 0 ] && grep -q 'Thread\.' "$1"
}

echo 'NoctLang HttpServer Tests'
echo

echo '(Interpreter)'
for tc in *.noct; do
    if skipped "$tc"; then
        echo "$tc (skipped: the build has no Thread API)"
        continue
    fi
    echo "$tc"
    "$NOCT" -j0 "$tc" > "$tmp/out" || true
    diff "$tc.out" "$tmp/out"
done
echo '(JIT)'
for tc in *.noct; do
    if skipped "$tc"; then
        echo "$tc (skipped: the build has no Thread API)"
        continue
    fi
    echo "$tc"
    "$NOCT" -j "$tc" > "$tmp/out" || true
    diff "$tc.out" "$tmp/out"
done
echo 'All HttpServer tests passed.'

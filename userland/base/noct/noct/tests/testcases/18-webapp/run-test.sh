#!/bin/sh

set -eu

suite_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$suite_dir/../../.." && pwd)
NOCT=${NOCT:-"$root/build-static/noct"}
FRAMEWORK="$root/resources/apps/webapp/framework.noct"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT HUP INT TERM

cd "$suite_dir"

# The framework is a server whose workers are threads.
server=1
build_dir=$(dirname -- "$NOCT")
if [ -f "$build_dir/CMakeCache.txt" ]; then
    for option in NOCT_ENABLE_MULTITHREAD NOCT_ENABLE_API_THREAD NOCT_ENABLE_API_HTTPSERVER; do
        if ! grep -q "^$option:BOOL=ON\$" "$build_dir/CMakeCache.txt"; then
            server=0
        fi
    done
fi
if [ "$server" -eq 0 ]; then
    echo 'NoctLang WebApp Tests (skipped: the build has no Thread or no HttpServer API)'
    exit 0
fi

echo 'NoctLang WebApp Tests'
echo

for tc in *.noct; do
    name=$(basename "$tc" .noct)
    cat "$FRAMEWORK" "$tc" > "$tmp/$name.noct"
done

echo '(Interpreter)'
for tc in *.noct; do
    name=$(basename "$tc" .noct)
    echo "$tc"
    "$NOCT" -j0 "$tmp/$name.noct" > "$tmp/out" || true
    diff "$tc.out" "$tmp/out"
done
echo '(JIT)'
for tc in *.noct; do
    name=$(basename "$tc" .noct)
    echo "$tc"
    "$NOCT" -j "$tmp/$name.noct" > "$tmp/out" || true
    diff "$tc.out" "$tmp/out"
done
echo 'All WebApp tests passed.'

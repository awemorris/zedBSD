#!/bin/sh

set -eu

suite_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$suite_dir/../../.." && pwd)
NOCT=${NOCT:-"$root/build-static/noct"}
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT HUP INT TERM

cd "$suite_dir"

echo 'NoctLang Thread Tests'
echo

# ASan reserves large virtual address space, which conflicts with ulimit -v.
is_asan=0
build_dir=$(dirname -- "$NOCT")
if [ -f "$build_dir/CMakeCache.txt" ] &&
   grep -q -- '-fsanitize=address' "$build_dir/CMakeCache.txt"; then
    is_asan=1
elif command -v nm >/dev/null 2>&1 &&
     nm "$NOCT" 2>/dev/null | grep -q '__asan_'; then
    is_asan=1
fi

run_one()
{
    mode=$1
    tc=$2
    case "$tc" in
    14-no-join.noct|16-create-fail.noct)
        if [ "$is_asan" -eq 1 ]; then
            echo "$tc (skipped under ASan)"
            return 0
        fi
        echo "$tc"
        (ulimit -v 1000000 && "$NOCT" "$mode" "$tc" > "$tmp/out") || true
        ;;
    *)
        echo "$tc"
        "$NOCT" "$mode" "$tc" > "$tmp/out" || true
        ;;
    esac
    diff "$tc.out" "$tmp/out"
}

echo '(Interpreter)'
for tc in *.noct; do
    run_one -j0 "$tc"
done
echo '(JIT)'
for tc in *.noct; do
    run_one -j "$tc"
done
echo 'All thread tests passed.'

#!/bin/sh

# Checks that malformed bytecode descriptors are rejected at registration time
# and that matching valid bytecode descriptors run in both the interpreter and
# the JIT.  Each case runs in a new process.
#
#   run-bytecode-shape.sh BUILD_DIR

set -eu

case_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH= cd -- "$case_dir/../.." && pwd)
build_dir=${1:-build-static}
case "$build_dir" in
/*) ;;
*) build_dir="$root/$build_dir" ;;
esac

cc=${CC:-cc}
flags=$build_dir/CMakeFiles/noct.dir/flags.make
defines=$(grep '^C_DEFINES' "$flags" | tr ' ' '\n' | grep '^-DNOCT_USE_' || true)

# shellcheck disable=SC2086
$cc -O1 -g -Wall -Wextra -Werror $defines -I"$root/include" -I"$root/include/noct" \
    -I"$root/src/core" -I"$root/src/optimizer" \
    "$case_dir/bytecode-shape-test.c" \
    "$build_dir/libnoctapi.a" "$build_dir/libnoct.a" \
    -lm -lpthread -ldl -lutil -o "$build_dir/bytecode-shape-test"

modes=interpreter
case " $(echo "$defines" | tr '\n' ' ') " in
*' -DNOCT_USE_JIT '*) modes='interpreter jit' ;;
*) echo 'Skipped: the JIT, which the build does not have.' ;;
esac

cases='opcode operand-length operand-range call-arg-range string-empty string-length string-nul jump-target jump-end'
case " $(echo "$defines" | tr '\n' ' ') " in
*' -DNOCT_USE_OPTIMIZER '*)
    cases="$cases vector-range lane-range predicate-range subjnz-target"
    ;;
*)
    cases="$cases opt-opcode"
    ;;
esac

failed=0
for mode in $modes; do
    for tc in $cases; do
        for kind in invalid valid; do
            status=0
            timeout 60 "$build_dir/bytecode-shape-test" "$tc" "$mode" "$kind" || status=$?
            if [ "$status" -ne 0 ]; then
                echo "$tc $mode $kind: failed, exit status $status" >&2
                failed=$((failed + 1))
            fi
        done
    done
done

if [ "$failed" -ne 0 ]; then
    echo "$failed cases failed." >&2
    exit 1
fi
echo 'All tests passed.'

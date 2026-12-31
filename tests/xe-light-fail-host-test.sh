#!/bin/sh
# Builds and runs src/drivers/gpu/xe/tests/host-xe-light-fail-test.c (the xe
# driver's display/outputs.c unchanged), from the top of the tree: one
# failed lighting of an external output leaves it to be leased and lit
# again, the second in a row limits it.
# The functions outputs.c names and the test does not reach stay undefined
# at the link.
# Last line: PASS or FAIL.
#   sh tests/xe-light-fail-host-test.sh [BUILD_DIR]
# OUTPUTS_C names another copy of the source (a mutation).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/xe-light-fail}
mkdir -p "$out"
xe=src/drivers/gpu/xe
flags="-std=gnu99 -O1 -g -Wall -Wextra -Werror -DHAL_ARCH_AMD64 -DKERN_USER_ABI_LP64 -DKERN_UAPI_NATIVE -I include -I src -I $xe -I $xe/display"
${CC:-cc} $flags -c ${OUTPUTS_C:-$xe/display/outputs.c} -o "$out/outputs.o" || { echo "FAIL (build)"; exit 1; }
${CC:-cc} $flags -c $xe/tests/host-xe-light-fail-test.c -o "$out/test.o" || { echo "FAIL (build)"; exit 1; }
${CC:-cc} -no-pie -Wl,--unresolved-symbols=ignore-all "$out/test.o" "$out/outputs.o" -o "$out/test" || { echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
status=$?
if [ $status -ne 0 ]; then
	echo "FAIL (status $status)"
	exit 1
fi
echo PASS

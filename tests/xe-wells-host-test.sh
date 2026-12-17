#!/bin/sh
# Builds and runs src/drivers/gpu/xe/tests/host-xe-wells-test.c (the xe
# display's power-well.c unchanged) under ASan and UBSan, from the top of
# the tree, and checks that xe_native_core_start() takes power well 1 as the
# driver's after the takeover (the call the model's start stands for).
# Last line: PASS or FAIL.
#   sh tests/xe-wells-host-test.sh [BUILD_DIR]
# POWER_WELL_C and NATIVE_C name other copies of the two sources (a mutation).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/xe-wells}
mkdir -p "$out"
xe=src/drivers/gpu/xe
${CC:-cc} -std=gnu99 -O1 -g -Wall -Wextra -Werror -DHAL_ARCH_AMD64 \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I include -I src -I $xe -I $xe/display \
    $xe/tests/host-xe-wells-test.c ${POWER_WELL_C:-$xe/display/power-well.c} \
    -o "$out/test" || { echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" 2>"$out/test.log"
status=$?
if [ $status -ne 0 ]; then
	echo "FAIL (model test, status $status)"
	exit 1
fi

# The start in native.c: the takeover, then power well 1, then the DMC.
native=${NATIVE_C:-$xe/display/native.c}
order=$(awk '
	/^xe_native_core_start\(/ { inside = 1 }
	inside && /drv_xe_de_wells_take\(/ { take = NR }
	inside && /drv_xe_de_well_on\(&native->de, XE_DE_WELL_1\)/ { on = NR }
	inside && /drv_xe_dmc_init\(/ && dmc == 0 { dmc = NR }
	inside && /^}/ { inside = 0 }
	END { if (take > 0 && on > take && dmc > on) print "ok" }
' "$native")
if [ "$order" != "ok" ]; then
	echo "FAIL (xe_native_core_start does not take power well 1 after the takeover)"
	exit 1
fi
echo PASS

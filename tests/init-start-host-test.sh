#!/bin/sh
# Builds and runs tests/init-start-host-test.c, which takes in init's main.c
# (userland/base/init/main.c, unchanged): what init does with a halt, power-off
# or reboot asked for while it starts a service.
#
#   sh tests/init-start-host-test.sh [BUILD_DIR]
#
# It is built, checked and run by tests/init-power-host-test.sh, whose check of
# the objects refuses to run a test that could act on the host; INIT_MAIN_C,
# TEST_C and GATE_ONLY mean what they mean there.  Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
TEST_C=${TEST_C:-tests/init-start-host-test.c}
export TEST_C
exec sh tests/init-power-host-test.sh "${1:-build/tmp/init-start}"

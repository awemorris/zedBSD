#!/bin/sh
# Host test of the options of a service: "service option" and the reader of
# the declarations (userland/base/service/service-option.c), on the service
# definitions and the rc.conf of the tree.
#
#   sh tests/service-option-host-test.sh [WORKDIR]
#
# The last line is `service-option-host-test: ok` or a failure line.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/service-option-host}
mkdir -p "$work/definitions" || exit 2
b=userland/base/service
timeout 300 cc -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all -I. \
	tests/service-option-host-test.c $b/service-command.c $b/service-config.c $b/service-option.c \
	$b/rcconf.c $b/zsv1-protocol.c $b/zsv1-client.c \
	-o "$work/test" >"$work/build.log" 2>&1 ||
	{ cat "$work/build.log"; echo "service-option-host-test: FAIL (does not build)"; exit 1; }
timeout 60 "$work/test" "$work"

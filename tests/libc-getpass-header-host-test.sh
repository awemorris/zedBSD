#!/bin/sh
# Checks which feature-test settings make <unistd.h> declare getpass.
#
#   sh tests/libc-getpass-header-host-test.sh [WORKDIR]
#
# Prints `PASS:` or `FAIL:` for each case and exits 1 on any failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libc-getpass-header}
mkdir -p "$WORK"
cat >"$WORK/use.c" <<'EOC'
#include <unistd.h>

char *
use(void)
{
	return getpass("x");
}
EOC
bad=0

# try NAME SEES FLAGS...: SEES is yes or no.
try() {
	name=$1
	sees=$2
	shift 2
	if cc -std=gnu11 -fsyntax-only -Werror=implicit-function-declaration \
	    -nostdinc -isystem "$ROOT/include/libc" -I"$ROOT/include" \
	    -DKERN_UAPI_NATIVE -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64 \
	    "$@" "$WORK/use.c" >"$WORK/$name.log" 2>&1; then
		got=yes
	else
		got=no
	fi
	if [ "$got" = "$sees" ]; then
		echo "PASS: $name (visible: $got)"
	else
		echo "FAIL: $name (visible: $got, expected $sees)"
		bad=1
	fi
}

try default yes
try posix2008 no -D_POSIX_C_SOURCE=200809L
try xopen500 yes -D_XOPEN_SOURCE=500
try xopen600 no -D_XOPEN_SOURCE=600
try xopen700 no -D_XOPEN_SOURCE=700
try xopen700-default yes -D_XOPEN_SOURCE=700 -D_DEFAULT_SOURCE
exit $bad

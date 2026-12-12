#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Compiles every header of include/libc, one at a time after a POSIX or an
# XSI feature macro, and reports each as ok or with its first diagnostic.
# The last line is "header-sweep: PASS <n>" or "header-sweep: FAIL <n>".
#
# usage: sh header-sweep.sh --std c89|c17 --cc CC [--sysroot DIR]
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh header-sweep.sh --std c89|c17 --cc CC [--sysroot DIR]" >&2
	exit 2
fi

# The script is not written yet.
echo "header-sweep: not implemented" >&2
exit 2

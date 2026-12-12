#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds stage S0h: cc, c89, cpp, as and ld as host programs with the
# host compiler in strict C89, without sanitizers, as cross tools for
# zedBSD.
#
# usage: sh build-host-tools.sh OUTDIR
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh build-host-tools.sh OUTDIR" >&2
	exit 2
fi

# The script is not written yet.
echo "build-host-tools: not implemented" >&2
exit 2

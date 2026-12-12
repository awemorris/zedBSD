#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds the chosen base userland programs with the given compiler.  The
# last line is "build-userland: PASS <programs>".
#
# usage: sh build-userland.sh CC OUTDIR
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh build-userland.sh CC OUTDIR" >&2
	exit 2
fi

# The script is not written yet.
echo "build-userland: not implemented" >&2
exit 2

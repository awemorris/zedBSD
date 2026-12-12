#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Builds one self-host stage: every source of selfhost-sources.txt is
# compiled from SRCDIR with its relative path (so __FILE__ is the same on
# every host), each program is linked, and the cksum of every object and
# program is written to OUTDIR/sums.txt with paths relative to OUTDIR.
# The last line is "build-stage: PASS <files>".
#
# usage: sh build-stage.sh CC OUTDIR SRCDIR [CCFLAG...]
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh build-stage.sh CC OUTDIR SRCDIR [CCFLAG...]" >&2
	exit 2
fi

# The script is not written yet.
echo "build-stage: not implemented" >&2
exit 2

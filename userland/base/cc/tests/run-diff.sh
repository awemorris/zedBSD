#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the programs gen-expr writes for each seed in every mode and checks
# that their checksum line and exit status agree.  The last line is
# "run-diff: PASS <seeds>" or "run-diff: FAIL <seeds>".
#
# usage: sh run-diff.sh --seeds A-B [--size N] --modes interp-O0,interp-O1[,qemu-ARCH-O0,...] --out DIR [--tools DIR]
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh run-diff.sh --seeds A-B [--size N] --modes interp-O0,interp-O1[,qemu-ARCH-O0,...] --out DIR [--tools DIR]" >&2
	exit 2
fi

# The script is not written yet.
echo "run-diff: not implemented" >&2
exit 2

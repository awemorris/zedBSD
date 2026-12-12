#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the conformance test programs in the IR interpreter on the host
# (--interp) or as zedBSD programs under QEMU (--qemu), and judges each by
# its exit status, the absence of "not ok" lines and its last line.  The
# last line is "run-c90: PASS n/m" or "run-c90: FAIL <names>".
#
# usage: sh run-c90.sh --interp [-O0|-O1] [--target T] [--suite c90|c99|c17] [NAME...] | --qemu ARCH [--static|--dynamic] [-O0|-O1] --tools DIR --out DIR
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh run-c90.sh --interp [-O0|-O1] [--target T] [--suite c90|c99|c17] [NAME...] | --qemu ARCH [--static|--dynamic] [-O0|-O1] --tools DIR --out DIR" >&2
	exit 2
fi

# The script is not written yet.
echo "run-c90: not implemented" >&2
exit 2

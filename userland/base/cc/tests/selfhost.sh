#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Runs the self-host stages S0h, S1, S2, S3 and S1z and compares them: S2
# and S3 byte for byte, and the objects of S1 with those of S2 and of S1z.
# The last line is "selfhost: PASS (a) (b) (c)" or "selfhost: FAIL ...".
#
# usage: sh selfhost.sh --arch ARCH --mode static|dynamic --sysroot DIR --out DIR
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh selfhost.sh --arch ARCH --mode static|dynamic --sysroot DIR --out DIR" >&2
	exit 2
fi

# The script is not written yet.
echo "selfhost: not implemented" >&2
exit 2

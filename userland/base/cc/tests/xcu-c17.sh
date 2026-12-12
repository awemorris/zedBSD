#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Checks the c17 (and c99) utility against the cases written from the
# POSIX.1-2024 c17 page.  The last line is "xcu-c17: PASS <n>" or
# "xcu-c17: FAIL <cases>".
#
# usage: sh xcu-c17.sh [--c17 PATH] [--c99 PATH]
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh xcu-c17.sh [--c17 PATH] [--c99 PATH]" >&2
	exit 2
fi

# The script is not written yet.
echo "xcu-c17: not implemented" >&2
exit 2

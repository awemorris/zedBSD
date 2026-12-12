#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Counts the section types and relocation types of every member of the
# given archives with the independent ELF dump, to compare the inputs the
# linker must accept with its acceptance table.
#
# usage: sh tests/ld/count-inputs.sh ELFDUMP ARCHIVE...
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh tests/ld/count-inputs.sh ELFDUMP ARCHIVE..." >&2
	exit 2
fi

# The script is not written yet.
echo "count-inputs: not implemented" >&2
exit 2

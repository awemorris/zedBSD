#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Links an arm64 object with a64run-start.s and runs it under the host's
# qemu-aarch64 user mode, to check generated code before the integration
# under QEMU.
#
# usage: sh a64run.sh OBJECT [ARG...]
#

set -u

# Refuses a call without arguments with the usage line.
if [ $# -eq 0 ]; then
	echo "usage: sh a64run.sh OBJECT [ARG...]" >&2
	exit 2
fi

# The script is not written yet.
echo "a64run: not implemented" >&2
exit 2

#!/bin/sh
# zedBSD
# Copyright (C) 2027 Awe Morris
#
# SPDX-License-Identifier: Zlib
# The releases' list and the choice of the old ones, when CI builds end in another order than their commits.
set -eu
top=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
"${PYTHON:-/usr/bin/python3}" "$top/tests/release-r2-host-test.py"
echo "release-r2-host-test: PASS"

#!/bin/sh
#
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
#
# Runs the self test of the fake SMB server that the SMB client's tests use.
#
#   sh tests/smb-server-fake-host-test.sh
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
work=$root/build/tmp/smb-server-fake
mkdir -p "$work"
TMPDIR=$work
export TMPDIR

timeout 120 /usr/bin/python3 -W error "$root/tests/smb-server-fake.py" --self-test
echo "smb-server-fake: PASS"

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The signal disposition probe (BUG-849): prints how a program starts, for each signal, so that the shell's
# background commands can be checked from the shell on a machine.  Test images only.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,sigprobe,signal disposition probe,*,n,basic,userland/tests/sigprobe/main.c,y,tests,tests/sigprobe,,0755,program,,,bin))

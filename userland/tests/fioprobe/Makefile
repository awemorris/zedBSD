include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The file ioctl probe: asks FIONREAD of each kind of file and says what came back, so that the
# kernel's answers can be checked from a shell on a machine.  Test images only.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,fioprobe,file ioctl probe,*,n,basic,userland/tests/fioprobe/main.c,y,tests,tests/fioprobe,,0755,program,,,bin))

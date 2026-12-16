include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The POSIX error number probe: calls the interfaces whose failures POSIX names with a specific error number and
# says whether the number that came back is the required one.  Test images only.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,posix-errno,POSIX error number probe,*,n,basic,userland/tests/posix-errno/main.c,y,tests,tests/posix-errno,,0755,program,,,bin))

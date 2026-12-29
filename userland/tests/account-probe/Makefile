include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# Verifies accountd user separation, permissions, trace isolation and restart on a running system.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
ACCOUNT_PROBE_SOURCES := \
	userland/tests/account-probe/main.c \
	userland/desktop/accountd/protocol.c
$(eval $(call USERLAND_PACKAGE,account-probe,verify accountd user isolation,*,n,basic,$(ACCOUNT_PROBE_SOURCES),y,tests,tests/account-probe,,0755,program,,,bin))

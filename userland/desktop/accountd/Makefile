# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# accountd (accountd(8), docs/architecture/online-accounts.md): the daemon that keeps the users' online accounts and
# named secrets, in processes of two users of its own.
ACCOUNTD_SOURCES := \
	userland/desktop/accountd/main.c \
	userland/desktop/accountd/privsep.c \
	userland/desktop/accountd/store.c \
	userland/desktop/accountd/state.c \
	userland/desktop/accountd/ops.c \
	userland/desktop/accountd/worker.c \
	userland/desktop/accountd/records.c \
	userland/desktop/accountd/vault.c \
	userland/desktop/accountd/key.c \
	userland/desktop/accountd/protocol.c \
	userland/base/libpasskey/crypto-openssl.c

ACCOUNTD_DATA := \
	/etc/service.d/accountd=userland/desktop/accountd/accountd.service

$(eval $(call USERLAND_PACKAGE,accountd,accountd - Online account daemon,*,y,basic,$(ACCOUNTD_SOURCES),y,desktop,desktop/accountd,base/libssl base/libcrypto,0755,program,$(ACCOUNTD_DATA),,usr/sbin))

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
	userland/desktop/accountd/refresh.c \
	userland/desktop/accountd/keep.c \
	userland/desktop/accountd/worker.c \
	userland/desktop/accountd/signin.c \
	userland/desktop/accountd/https.c \
	userland/desktop/accountd/loopback.c \
	userland/desktop/accountd/provider.c \
	userland/desktop/accountd/provider-table.c \
	userland/desktop/accountd/oauth.c \
	userland/desktop/accountd/authorize.c \
	userland/desktop/accountd/identity.c \
	userland/desktop/accountd/apple.c \
	userland/desktop/accountd/records.c \
	userland/desktop/accountd/vault.c \
	userland/desktop/accountd/key.c \
	userland/desktop/accountd/protocol.c \
	userland/desktop/libonline/tls.c \
	userland/desktop/libonline/http.c \
	userland/base/libpasskey/crypto-openssl.c \
	userland/desktop/mediastorage/json.c

ACCOUNTD_DATA := \
	/etc/service.d/accountd=userland/desktop/accountd/accountd.service \
	/etc/keiland/account-providers.conf=userland/desktop/accountd/account-providers.conf

$(eval $(call USERLAND_PACKAGE,accountd,accountd - Online account daemon,*,y,basic,$(ACCOUNTD_SOURCES),y,desktop,desktop/accountd,base/libssl base/libcrypto,0755,program,$(ACCOUNTD_DATA),,usr/sbin))

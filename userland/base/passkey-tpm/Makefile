# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# passkey-tpm:
# the Secure PIN's side of /usr/sbin/passkey, which speaks to the machine's
# TPM 2.0.  Root only, mode 0500, in /usr/libexec (outside PATH); no
# platform's list of programs names it yet.
#

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

PASSKEY_TPM_SOURCES := \
	userland/base/passkey-tpm/main.c \
	userland/base/passkey-tpm/enroll.c \
	userland/base/passkey-tpm/state.c \
	userland/base/passkey-tpm/helper.c \
	userland/base/passkey-tpm/chip.c \
	userland/base/passkey-tpm/store.c \
	userland/base/passkey-tpm/wire.c \
	userland/base/passkey-fido2/wire.c \
	userland/base/passkey/record.c \
	userland/base/passkey/request.c \
	userland/base/common/account.c \
	userland/base/login/verify.c \
	userland/base/libsecurity/device-zedbsd.c \
	userland/base/libsecurity/tpm2-codec.c \
	userland/base/libsecurity/tpm2-key.c \
	userland/base/libsecurity/tpm2-session.c \
	userland/base/libsecurity/tpm2-template.c \
	userland/base/libpasskey/crypto-openssl.c

$(eval $(call USERLAND_PACKAGE,passkey-tpm,passkey-tpm,*,y,basic,$(PASSKEY_TPM_SOURCES),y,base,base/passkey-tpm,base/passkey base/libcrypto,0500,program,,,usr/libexec))

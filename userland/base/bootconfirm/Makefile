# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# bootconfirm makes the settings saved in the start menu the usual ones once a
# start with them reaches the login.  It decides with the same code as the
# loader, so the loader's choice and parsers are built into it.
#

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

BOOTCONFIRM_SOURCES := \
	userland/base/bootconfirm/main.c \
	userland/base/bootconfirm/confirm.c \
	userland/base/bootconfirm/copy.c \
	userland/base/bootconfirm/login.c \
	userland/base/service/zsv1-client.c \
	userland/base/service/zsv1-protocol.c \
	bootloader/common/boot-choice.c \
	bootloader/common/boot-config-edit.c \
	bootloader/uefi/zedbsd-config.c \
	bootloader/uefi/root-config.c

BOOTCONFIRM_DATA := /etc/service.d/boot_confirm=userland/base/bootconfirm/service

$(eval $(call USERLAND_PACKAGE,bootconfirm,bootconfirm,*,y,basic,$(BOOTCONFIRM_SOURCES),y,base,,,0755,program,$(BOOTCONFIRM_DATA),,sbin))

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The package tool.  Its unpacking, gzip, SHA-256 and index-digest code is the
# installer helper's, compiled in as sysinst does (shared_*.c).

PROG := pkg
CLASS := basic
MODE := 0755
INSTALL_DIR := usr/sbin
SRCS := \
	main.c \
	conf.c \
	db.c \
	meta.c \
	manifest.c \
	archive.c \
	install.c \
	remove.c \
	repo.c \
	update.c \
	query.c \
	util.c \
	shared_unpack.c \
	shared_index.c \
	shared_common.c

include ../package.mk

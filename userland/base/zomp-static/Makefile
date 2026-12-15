# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# libzomp.a: the OpenMP runtime as a static archive in /usr/lib, made from
# the sources of the package zomp, for programs linked with -static.
#
# The declaration is named zomp-static, not zomp, so that its objects and
# stamps do not share the directory of the package zomp (whose objects are
# compiled with other flags); the archive it makes, libzomp-static.a, is
# installed as /usr/lib/libzomp.a.  A userland linked statically does not
# select this package: the package zomp makes libzomp.a there.
#

# The objects go into archives that position-independent programs link.
override CFLAGS += -fPIC

LIB := zomp-static
SRCS := \
	../zomp/zomp_icv.c \
	../zomp/zomp_bar.c \
	../zomp/zomp_thr.c \
	../zomp/zomp_ws.c \
	../zomp/zomp_sync.c \
	../zomp/zomp_lock.c \
	../zomp/zomp_api.c
DATA = /usr/lib/libzomp.a=$(STANDALONE_LIB_DIR)/libzomp-static.a

include ../package.mk

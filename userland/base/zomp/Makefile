# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# libzomp: the OpenMP runtime of the C compiler, as a shared library in
# /usr/lib with its header <omp.h> in /usr/include.  Its static archive is
# the package zomp-static (a declaration makes one or the other); a userland
# linked statically gets the archive from this package as well.
#
# The sources are C11 (atomics and thread-local storage).  The tests are
# host programs (tests/run-host.sh) and are not built here.
#

SHLIB := zomp
SO_NAME := libzomp
INSTALL_DIR := usr/lib
SRCS := \
	zomp_icv.c \
	zomp_bar.c \
	zomp_thr.c \
	zomp_ws.c \
	zomp_sync.c \
	zomp_lock.c \
	zomp_api.c
DATA = /usr/include/omp.h=userland/base/zomp/omp.h

include ../package.mk

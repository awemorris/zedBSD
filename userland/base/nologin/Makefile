# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# nologin is the login shell of the accounts that must not log in (the
# system accounts of /etc/passwd).  It lives in /sbin, where those entries
# name it.
#

PROG := nologin
SRCS := main.c
CLASS := basic
INSTALL_DIR := sbin

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

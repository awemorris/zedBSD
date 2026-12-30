# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The source list of libntlm: NTLMv2 and SPNEGO, without input or output of
# their own.  No library is made of them: each program that uses them lists
# these files among its own and links libcrypto, whose wiping and comparison
# they use.
#

LIBNTLM_SOURCES := \
	userland/base/libntlm/ntlm-hash.c \
	userland/base/libntlm/ntlm.c \
	userland/base/libntlm/spnego.c

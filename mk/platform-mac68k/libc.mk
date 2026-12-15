# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The platform has no C library yet: the kernel and the loader read the
# headers in include/libc.
#

.PHONY: libc-platform
libc-platform:

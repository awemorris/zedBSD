# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The test of the PDF helper keiland-pdf on zedBSD (test images only).
$(eval $(call USERLAND_PACKAGE,pdfhelpertest,PDF helper test,x86_64,n,basic,userland/tests/pdfhelpertest/main.c userland/desktop/pdfhelper/protocol.c,y,tests,tests/pdfhelpertest,,0755,program,,,bin))

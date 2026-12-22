# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Standalone entry point for the zcc toolchain.

ZEDBSD_REPO_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../..)

include $(ZEDBSD_REPO_ROOT)/mk/toolchain-zcc/zcc.mk

.DEFAULT_GOAL := toolchain-zcc

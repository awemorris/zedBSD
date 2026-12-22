# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Standalone entry point for the project-built GCC toolchain.

ZEDBSD_REPO_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../..)

include $(ZEDBSD_REPO_ROOT)/mk/toolchain-gcc/gcc.mk

.DEFAULT_GOAL := toolchain-gcc

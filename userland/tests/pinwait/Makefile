include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The pin wait test: a thread that sleeps in a system call holding a pin on a page of the process must not stall
# the faults, protection changes, forks and unmaps of the other threads.  Test images only.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,pinwait,pin wait test,*,n,basic,userland/tests/pinwait/main.c,y,tests,tests/pinwait,,0755,program,,,bin))

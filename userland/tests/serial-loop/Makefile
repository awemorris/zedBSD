include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# Checks a serial port on a real adapter: writes a pattern and reads it back, sweeps the speeds, sends a break and waits for a hangup (test images only).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
SERIAL_LOOP_SOURCES := userland/tests/serial-loop/main.c userland/tests/serial-loop/pattern.c
$(eval $(call USERLAND_PACKAGE,serial-loop,serial port loop test,*,n,basic,$(SERIAL_LOOP_SOURCES),y,tests,tests/serial-loop,,0755,program,,,bin))

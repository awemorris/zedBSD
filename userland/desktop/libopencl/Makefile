# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LIBOPENCL_SOURCES := \
	userland/desktop/libopencl/port/kern-runtime.c \
	userland/desktop/libopencl/front/ocl-module.c \
	userland/desktop/libopencl/front/ocl-pointer.c \
	userland/desktop/libopencl/front/ocl-lower.c \
	userland/desktop/libopencl/native/ocl-native.c \
	userland/desktop/libopencl/api/platform.c \
	userland/desktop/libopencl/api/device.c \
	userland/desktop/libopencl/api/context.c \
	userland/desktop/libopencl/api/memory.c \
	userland/desktop/libopencl/api/event.c \
	userland/desktop/libopencl/api/program.c \
	userland/desktop/libopencl/api/kernel.c \
	userland/desktop/libopencl/api/queue.c \
	userland/desktop/libopencl/api/enqueue.c \
	src/drivers/gpu/compiler/optimize.c \
	src/drivers/gpu/compiler/skip.c \
	src/drivers/gpu/compiler/spirv.c \
	src/drivers/gpu/i915/compiler/compile.c \
	src/drivers/gpu/i915/compiler/eu.c \
	src/drivers/gpu/ghci/compiler/gsi1-compile.c \
	src/drivers/gpu/ghci/compiler/gsi1-encode.c \
	src/drivers/gpu/ghci/compiler/gsi1-io.c \
	src/drivers/gpu/ghci/compiler/gsi1-memory.c \
	src/drivers/gpu/ghci/compiler/gsi1-image.c \
	src/drivers/gpu/ghci/compiler/gsi1-texture.c \
	src/drivers/gpu/ghci/compiler/gsi1-schedule.c \
	src/drivers/gpu/ghci/compiler/gsi1-spill.c

$(eval $(call USERLAND_PACKAGE,libopencl,libOpenCL,x86_64,y,library,$(LIBOPENCL_SOURCES),y,desktop,desktop/libopencl,desktop/libvulkan,,shared-library,,,usr/lib))

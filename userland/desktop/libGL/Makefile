# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LIBGL_GLSL_SOURCES := \
	userland/desktop/libglesv2/glsl/arena.c \
	userland/desktop/libglesv2/glsl/lex.c \
	userland/desktop/libglesv2/glsl/preprocess.c \
	userland/desktop/libglesv2/glsl/pack.c \
	userland/desktop/libglesv2/glsl/parse.c \
	userland/desktop/libglesv2/glsl/types.c \
	userland/desktop/libglesv2/glsl/builtins.c \
	userland/desktop/libglesv2/glsl/check.c \
	userland/desktop/libglesv2/glsl/fold.c \
	userland/desktop/libglesv2/glsl/glsl.c \
	userland/desktop/libglesv2/glsl/module.c \
	userland/desktop/libglesv2/glsl/emit.c \
	userland/desktop/libglesv2/glsl/emit-builtin.c \
	userland/desktop/libglesv2/glsl/link.c \
	userland/desktop/libglesv2/glsl/webgl.c \
	userland/desktop/libglesv2/glsl/limits.c

LIBGL_SOURCES := \
	userland/desktop/libGL/context.c \
	userland/desktop/libGL/fixed.c \
	userland/desktop/libGL/immediate.c \
	userland/desktop/libGL/gl3.c \
	userland/desktop/libGL/gl33.c \
	userland/desktop/libGL/gl40.c \
	userland/desktop/libGL/gl43.c \
	userland/desktop/libGL/gl45.c \
	userland/desktop/libGL/debug.c \
	userland/desktop/libglesv2/gles.c \
	userland/desktop/libglesv2/buffer.c \
	userland/desktop/libglesv2/texture.c \
	userland/desktop/libglesv2/texture-copy.c \
	userland/desktop/libglesv2/spirv.c \
	userland/desktop/libglesv2/program.c \
	userland/desktop/libglesv2/draw.c \
	userland/desktop/libglesv2/framebuffer.c \
	userland/desktop/libglesv2/format.c \
	userland/desktop/libglesv2/etc2.c \
	userland/desktop/libglesv2/pixels.c \
	userland/desktop/libglesv2/query.c \
	userland/desktop/libglesv2/feedback.c \
	userland/desktop/libglesv2/memory.c \
	userland/desktop/libglesv2/compute.c \
	$(LIBGL_GLSL_SOURCES)

$(eval $(call USERLAND_PACKAGE,libgl,libGL,x86_64,y,library,$(LIBGL_SOURCES),y,desktop,desktop/libGL,desktop/libegl,,shared-library,,,usr/lib))

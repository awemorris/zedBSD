# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Shared-library Linux build of libwayland-client, libwayland-egl, libvulkan,
# libEGL, libGLESv2, libGL and dynamic test programs (egltest, glescompute,
# mview, vkquad and vkcompute).  Included by apps/gpu0-linux/Makefile.

# Set to y to also install mview's model data from install-shared.  Default n
# because Keiland installs the same files under share/mview.
GPU0_LINUX_INSTALL_MVIEW_DATA ?= n

GPU0_LINUX_SHARED_CFLAGS := $(GPU0_LINUX_CFLAGS) -fPIC
GPU0_LINUX_SHARED_LINK_FLAGS := -L$(GPU0_LINUX_BUILD)/lib -Wl,-rpath-link,$(GPU0_LINUX_BUILD)/lib

# Copy only EGL, GLES2, GLES3, GL and KHR headers in addition to the static
# build's uapi and Vulkan headers; never pass -Iinclude or -Iinclude/libc.
GPU0_LINUX_EGL_HEADERS := $(sort $(wildcard include/libc/EGL/*.h))
GPU0_LINUX_GLES2_HEADERS := $(sort $(wildcard include/libc/GLES2/*.h))
GPU0_LINUX_GLES3_HEADERS := $(sort $(wildcard include/libc/GLES3/*.h))
GPU0_LINUX_GL_HEADERS := $(sort $(wildcard include/libc/GL/*.h))
GPU0_LINUX_KHR_HEADERS := $(sort $(wildcard include/libc/KHR/*.h))
GPU0_LINUX_SHARED_HEADER_COPIES := \
	$(GPU0_LINUX_HEADER_COPIES) \
	$(patsubst include/libc/EGL/%,$(GPU0_LINUX_BUILD)/include/EGL/%,$(GPU0_LINUX_EGL_HEADERS)) \
	$(patsubst include/libc/GLES2/%,$(GPU0_LINUX_BUILD)/include/GLES2/%,$(GPU0_LINUX_GLES2_HEADERS)) \
	$(patsubst include/libc/GLES3/%,$(GPU0_LINUX_BUILD)/include/GLES3/%,$(GPU0_LINUX_GLES3_HEADERS)) \
	$(patsubst include/libc/GL/%,$(GPU0_LINUX_BUILD)/include/GL/%,$(GPU0_LINUX_GL_HEADERS)) \
	$(patsubst include/libc/KHR/%,$(GPU0_LINUX_BUILD)/include/KHR/%,$(GPU0_LINUX_KHR_HEADERS))

GPU0_LINUX_LIBWAYLAND_EGL_SOURCES := userland/desktop/libwayland-egl/wayland-egl.c

GPU0_LINUX_LIBEGL_SOURCES := \
	userland/desktop/libegl/egl.c \
	userland/desktop/libegl/vulkan.c

GPU0_LINUX_LIBGLESV2_GLSL_SOURCES := \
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

GPU0_LINUX_LIBGLESV2_SOURCES := \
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
	userland/desktop/libglesv2/compute.c \
	userland/desktop/libglesv2/es31.c \
	userland/desktop/libglesv2/memory.c \
	$(GPU0_LINUX_LIBGLESV2_GLSL_SOURCES)

# libGL reuses the shared libglesv2 translation sources except es31.c.
GPU0_LINUX_LIBGL_SOURCES := \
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
	$(GPU0_LINUX_LIBGLESV2_GLSL_SOURCES)

GPU0_LINUX_EGLTEST_SOURCES := \
	userland/tests/egltest/main.c \
	userland/tests/egltest/scene.c \
	userland/tests/egltest/cube.c \
	userland/tests/egltest/es3.c \
	userland/tests/egltest/formats.c \
	userland/tests/egltest/volumes.c \
	userland/tests/egltest/targets.c \
	userland/tests/egltest/blits.c \
	userland/tests/egltest/queries.c \
	userland/tests/egltest/feedback.c \
	userland/tests/egltest/es2.c \
	userland/tests/egltest/etc2.c

GPU0_LINUX_GLESCOMPUTE_SOURCES := userland/tests/glescompute/main.c

GPU0_LINUX_SHARED_LIBWAYLAND_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_LIBWAYLAND_SOURCES))
GPU0_LINUX_SHARED_LIBWAYLAND_EGL_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_LIBWAYLAND_EGL_SOURCES))
GPU0_LINUX_SHARED_LIBVULKAN_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_LIBVULKAN_SOURCES))
GPU0_LINUX_SHARED_LIBEGL_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_LIBEGL_SOURCES))
GPU0_LINUX_SHARED_LIBGLESV2_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_LIBGLESV2_SOURCES))
GPU0_LINUX_SHARED_LIBGL_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_LIBGL_SOURCES))
GPU0_LINUX_SHARED_EGLTEST_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_EGLTEST_SOURCES))
GPU0_LINUX_SHARED_GLESCOMPUTE_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_GLESCOMPUTE_SOURCES))
GPU0_LINUX_SHARED_MVIEW_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_MVIEW_SOURCES))
GPU0_LINUX_SHARED_VKQUAD_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_VKQUAD_SOURCES))
GPU0_LINUX_SHARED_VKCOMPUTE_OBJS := $(patsubst %.c,$(GPU0_LINUX_BUILD)/obj-shared/%.o,$(GPU0_LINUX_VKCOMPUTE_SOURCES))

GPU0_LINUX_ALL_SHARED_OBJS := $(sort \
	$(GPU0_LINUX_SHARED_LIBWAYLAND_OBJS) \
	$(GPU0_LINUX_SHARED_LIBWAYLAND_EGL_OBJS) \
	$(GPU0_LINUX_SHARED_LIBVULKAN_OBJS) \
	$(GPU0_LINUX_SHARED_LIBEGL_OBJS) \
	$(GPU0_LINUX_SHARED_LIBGLESV2_OBJS) \
	$(GPU0_LINUX_SHARED_LIBGL_OBJS) \
	$(GPU0_LINUX_SHARED_EGLTEST_OBJS) \
	$(GPU0_LINUX_SHARED_GLESCOMPUTE_OBJS) \
	$(GPU0_LINUX_SHARED_MVIEW_OBJS) \
	$(GPU0_LINUX_SHARED_VKQUAD_OBJS) \
	$(GPU0_LINUX_SHARED_VKCOMPUTE_OBJS))

GPU0_LINUX_SHARED_LIBWAYLAND := $(GPU0_LINUX_BUILD)/lib/libwayland-client.so.0
GPU0_LINUX_SHARED_LIBWAYLAND_EGL := $(GPU0_LINUX_BUILD)/lib/libwayland-egl.so.1
GPU0_LINUX_SHARED_LIBVULKAN := $(GPU0_LINUX_BUILD)/lib/libvulkan.so.1
GPU0_LINUX_SHARED_LIBEGL := $(GPU0_LINUX_BUILD)/lib/libEGL.so.1
GPU0_LINUX_SHARED_LIBGLESV2 := $(GPU0_LINUX_BUILD)/lib/libGLESv2.so.2
GPU0_LINUX_SHARED_LIBGL := $(GPU0_LINUX_BUILD)/lib/libGL.so.1

GPU0_LINUX_SHARED_LIBWAYLAND_LINK := $(GPU0_LINUX_BUILD)/lib/libwayland-client.so
GPU0_LINUX_SHARED_LIBWAYLAND_EGL_LINK := $(GPU0_LINUX_BUILD)/lib/libwayland-egl.so
GPU0_LINUX_SHARED_LIBVULKAN_LINK := $(GPU0_LINUX_BUILD)/lib/libvulkan.so
GPU0_LINUX_SHARED_LIBEGL_LINK := $(GPU0_LINUX_BUILD)/lib/libEGL.so
GPU0_LINUX_SHARED_LIBGLESV2_LINK := $(GPU0_LINUX_BUILD)/lib/libGLESv2.so
GPU0_LINUX_SHARED_LIBGL_LINK := $(GPU0_LINUX_BUILD)/lib/libGL.so

GPU0_LINUX_SHARED_EGLTEST := $(GPU0_LINUX_BUILD)/bin-shared/egltest
GPU0_LINUX_SHARED_GLESCOMPUTE := $(GPU0_LINUX_BUILD)/bin-shared/glescompute
GPU0_LINUX_SHARED_MVIEW := $(GPU0_LINUX_BUILD)/bin-shared/mview
GPU0_LINUX_SHARED_VKQUAD := $(GPU0_LINUX_BUILD)/bin-shared/vkquad
GPU0_LINUX_SHARED_VKCOMPUTE := $(GPU0_LINUX_BUILD)/bin-shared/vkcompute

GPU0_LINUX_SHARED_LIBS := \
	libwayland-client.so.0 \
	libwayland-egl.so.1 \
	libvulkan.so.1 \
	libEGL.so.1 \
	libGLESv2.so.2 \
	libGL.so.1

# Each unversioned symlink pairs with its versioned SONAME.  libGLESv2.so is
# required at runtime because libEGL loads it via dlopen("libGLESv2.so").
GPU0_LINUX_SHARED_LIB_LINKS := \
	libwayland-client.so:libwayland-client.so.0 \
	libwayland-egl.so:libwayland-egl.so.1 \
	libvulkan.so:libvulkan.so.1 \
	libEGL.so:libEGL.so.1 \
	libGLESv2.so:libGLESv2.so.2 \
	libGL.so:libGL.so.1

GPU0_LINUX_SHARED_PROGS := \
	egltest \
	glescompute \
	mview \
	vkquad \
	vkcompute

GPU0_LINUX_SHARED_ALL := \
	$(GPU0_LINUX_SHARED_LIBWAYLAND) \
	$(GPU0_LINUX_SHARED_LIBWAYLAND_LINK) \
	$(GPU0_LINUX_SHARED_LIBWAYLAND_EGL) \
	$(GPU0_LINUX_SHARED_LIBWAYLAND_EGL_LINK) \
	$(GPU0_LINUX_SHARED_LIBVULKAN) \
	$(GPU0_LINUX_SHARED_LIBVULKAN_LINK) \
	$(GPU0_LINUX_SHARED_LIBEGL) \
	$(GPU0_LINUX_SHARED_LIBEGL_LINK) \
	$(GPU0_LINUX_SHARED_LIBGLESV2) \
	$(GPU0_LINUX_SHARED_LIBGLESV2_LINK) \
	$(GPU0_LINUX_SHARED_LIBGL) \
	$(GPU0_LINUX_SHARED_LIBGL_LINK) \
	$(GPU0_LINUX_SHARED_EGLTEST) \
	$(GPU0_LINUX_SHARED_GLESCOMPUTE) \
	$(GPU0_LINUX_SHARED_MVIEW) \
	$(GPU0_LINUX_SHARED_VKQUAD) \
	$(GPU0_LINUX_SHARED_VKCOMPUTE)

GPU0_LINUX_INSTALL_SHARED_DEPS := shared
GPU0_LINUX_INSTALL_SHARED_DATA :=

# Include mview model data in install-shared only when explicitly requested.
ifeq ($(GPU0_LINUX_INSTALL_MVIEW_DATA),y)
GPU0_LINUX_INSTALL_SHARED_DEPS += $(GPU0_LINUX_MVIEW_DATA)
GPU0_LINUX_INSTALL_SHARED_DATA += $(GPU0_LINUX_MVIEW_DATA_REL)
endif

.PHONY: shared install-shared

shared: $(GPU0_LINUX_SHARED_ALL)

$(GPU0_LINUX_BUILD)/include/EGL/%: include/libc/EGL/%
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/include/GLES2/%: include/libc/GLES2/%
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/include/GLES3/%: include/libc/GLES3/%
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/include/GL/%: include/libc/GL/%
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/include/KHR/%: include/libc/KHR/%
	@mkdir -p $(dir $@)
	cp $< $@

$(GPU0_LINUX_BUILD)/obj-shared/%.o: %.c | $(GPU0_LINUX_SHARED_HEADER_COPIES)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) $(GPU0_LINUX_SHARED_CFLAGS) $(GPU0_LINUX_CPPFLAGS) -MMD -MP -c $< -o $@

$(GPU0_LINUX_SHARED_LIBWAYLAND): $(GPU0_LINUX_SHARED_LIBWAYLAND_OBJS) userland/desktop/libwayland/exports.map
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) -shared -Wl,-soname,libwayland-client.so.0 -Wl,-z,defs \
		-Wl,--version-script=userland/desktop/libwayland/exports.map \
		$(GPU0_LINUX_SHARED_LINK_FLAGS) $(GPU0_LINUX_SHARED_LIBWAYLAND_OBJS) -o $@

$(GPU0_LINUX_SHARED_LIBWAYLAND_LINK): $(GPU0_LINUX_SHARED_LIBWAYLAND)
	ln -sfn $(notdir $<) $@

$(GPU0_LINUX_SHARED_LIBWAYLAND_EGL): $(GPU0_LINUX_SHARED_LIBWAYLAND_EGL_OBJS) userland/desktop/libwayland-egl/exports.map
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) -shared -Wl,-soname,libwayland-egl.so.1 -Wl,-z,defs \
		-Wl,--version-script=userland/desktop/libwayland-egl/exports.map \
		$(GPU0_LINUX_SHARED_LINK_FLAGS) $(GPU0_LINUX_SHARED_LIBWAYLAND_EGL_OBJS) -o $@

$(GPU0_LINUX_SHARED_LIBWAYLAND_EGL_LINK): $(GPU0_LINUX_SHARED_LIBWAYLAND_EGL)
	ln -sfn $(notdir $<) $@

$(GPU0_LINUX_SHARED_LIBVULKAN): $(GPU0_LINUX_SHARED_LIBVULKAN_OBJS) $(GPU0_LINUX_SHARED_LIBWAYLAND) userland/desktop/libvulkan/exports.map
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) -shared -Wl,-soname,libvulkan.so.1 -Wl,-z,defs \
		-Wl,--version-script=userland/desktop/libvulkan/exports.map \
		$(GPU0_LINUX_SHARED_LINK_FLAGS) $(GPU0_LINUX_SHARED_LIBVULKAN_OBJS) \
		-l:libwayland-client.so.0 -lm -lpthread -o $@

$(GPU0_LINUX_SHARED_LIBVULKAN_LINK): $(GPU0_LINUX_SHARED_LIBVULKAN)
	ln -sfn $(notdir $<) $@

$(GPU0_LINUX_SHARED_LIBEGL): $(GPU0_LINUX_SHARED_LIBEGL_OBJS) $(GPU0_LINUX_SHARED_LIBVULKAN) $(GPU0_LINUX_SHARED_LIBWAYLAND) $(GPU0_LINUX_SHARED_LIBWAYLAND_EGL) userland/desktop/libegl/exports.map
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) -shared -Wl,-soname,libEGL.so.1 -Wl,-z,defs \
		-Wl,--version-script=userland/desktop/libegl/exports.map \
		$(GPU0_LINUX_SHARED_LINK_FLAGS) $(GPU0_LINUX_SHARED_LIBEGL_OBJS) \
		-l:libvulkan.so.1 -l:libwayland-client.so.0 -l:libwayland-egl.so.1 -ldl -lpthread -o $@

$(GPU0_LINUX_SHARED_LIBEGL_LINK): $(GPU0_LINUX_SHARED_LIBEGL)
	ln -sfn $(notdir $<) $@

# libGLESv2 calls Vulkan directly in addition to libEGL.
$(GPU0_LINUX_SHARED_LIBGLESV2): $(GPU0_LINUX_SHARED_LIBGLESV2_OBJS) $(GPU0_LINUX_SHARED_LIBEGL) $(GPU0_LINUX_SHARED_LIBVULKAN) userland/desktop/libglesv2/exports.map
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) -shared -Wl,-soname,libGLESv2.so.2 -Wl,-z,defs \
		-Wl,--version-script=userland/desktop/libglesv2/exports.map \
		$(GPU0_LINUX_SHARED_LINK_FLAGS) $(GPU0_LINUX_SHARED_LIBGLESV2_OBJS) \
		-l:libEGL.so.1 -l:libvulkan.so.1 -lm -o $@

$(GPU0_LINUX_SHARED_LIBGLESV2_LINK): $(GPU0_LINUX_SHARED_LIBGLESV2)
	ln -sfn $(notdir $<) $@

# libGL calls Vulkan directly in addition to libEGL.
$(GPU0_LINUX_SHARED_LIBGL): $(GPU0_LINUX_SHARED_LIBGL_OBJS) $(GPU0_LINUX_SHARED_LIBEGL) $(GPU0_LINUX_SHARED_LIBVULKAN) userland/desktop/libGL/exports.map
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) -shared -Wl,-soname,libGL.so.1 -Wl,-z,defs \
		-Wl,--version-script=userland/desktop/libGL/exports.map \
		$(GPU0_LINUX_SHARED_LINK_FLAGS) $(GPU0_LINUX_SHARED_LIBGL_OBJS) \
		-l:libEGL.so.1 -l:libvulkan.so.1 -lm -o $@

$(GPU0_LINUX_SHARED_LIBGL_LINK): $(GPU0_LINUX_SHARED_LIBGL)
	ln -sfn $(notdir $<) $@

$(GPU0_LINUX_SHARED_EGLTEST): $(GPU0_LINUX_SHARED_EGLTEST_OBJS) $(GPU0_LINUX_SHARED_LIBEGL) $(GPU0_LINUX_SHARED_LIBGLESV2) $(GPU0_LINUX_SHARED_LIBWAYLAND_EGL) $(GPU0_LINUX_SHARED_LIBWAYLAND)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) $(GPU0_LINUX_PROGRAM_LDFLAGS) $(GPU0_LINUX_SHARED_LINK_FLAGS) \
		$(GPU0_LINUX_SHARED_EGLTEST_OBJS) \
		-l:libEGL.so.1 -l:libGLESv2.so.2 -l:libwayland-egl.so.1 -l:libwayland-client.so.0 -lm -o $@

$(GPU0_LINUX_SHARED_GLESCOMPUTE): $(GPU0_LINUX_SHARED_GLESCOMPUTE_OBJS) $(GPU0_LINUX_SHARED_LIBEGL) $(GPU0_LINUX_SHARED_LIBGLESV2)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) $(GPU0_LINUX_PROGRAM_LDFLAGS) $(GPU0_LINUX_SHARED_LINK_FLAGS) \
		$(GPU0_LINUX_SHARED_GLESCOMPUTE_OBJS) \
		-l:libEGL.so.1 -l:libGLESv2.so.2 -lm -o $@

$(GPU0_LINUX_SHARED_MVIEW): $(GPU0_LINUX_SHARED_MVIEW_OBJS) $(GPU0_LINUX_SHARED_LIBVULKAN) $(GPU0_LINUX_SHARED_LIBWAYLAND)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) $(GPU0_LINUX_PROGRAM_LDFLAGS) $(GPU0_LINUX_SHARED_LINK_FLAGS) \
		$(GPU0_LINUX_SHARED_MVIEW_OBJS) \
		-l:libvulkan.so.1 -l:libwayland-client.so.0 -lm -o $@

$(GPU0_LINUX_SHARED_VKQUAD): $(GPU0_LINUX_SHARED_VKQUAD_OBJS) $(GPU0_LINUX_SHARED_LIBVULKAN)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) $(GPU0_LINUX_PROGRAM_LDFLAGS) $(GPU0_LINUX_SHARED_LINK_FLAGS) \
		$(GPU0_LINUX_SHARED_VKQUAD_OBJS) \
		-l:libvulkan.so.1 -lm -o $@

$(GPU0_LINUX_SHARED_VKCOMPUTE): $(GPU0_LINUX_SHARED_VKCOMPUTE_OBJS) $(GPU0_LINUX_SHARED_LIBVULKAN)
	@mkdir -p $(dir $@)
	$(GPU0_LINUX_CC) $(GPU0_LINUX_PROGRAM_LDFLAGS) $(GPU0_LINUX_SHARED_LINK_FLAGS) \
		$(GPU0_LINUX_SHARED_VKCOMPUTE_OBJS) \
		-l:libvulkan.so.1 -lm -o $@

install-shared: $(GPU0_LINUX_INSTALL_SHARED_DEPS)
	@set -e; for f in $(GPU0_LINUX_SHARED_LIBS); do \
		install -D -m 0755 $(GPU0_LINUX_BUILD)/lib/$$f $(DESTDIR)$(PREFIX)/lib/$$f; \
	done
	@set -e; for pair in $(GPU0_LINUX_SHARED_LIB_LINKS); do \
		link=$${pair%%:*}; target=$${pair#*:}; \
		ln -sfn $$target $(DESTDIR)$(PREFIX)/lib/$$link; \
	done
	@set -e; for p in $(GPU0_LINUX_SHARED_PROGS); do \
		install -D -m 0755 $(GPU0_LINUX_BUILD)/bin-shared/$$p $(DESTDIR)$(PREFIX)/bin/$$p; \
	done
	@set -e; if [ -n "$(GPU0_LINUX_INSTALL_SHARED_DATA)" ]; then \
		for f in $(GPU0_LINUX_INSTALL_SHARED_DATA); do \
			install -D -m 0644 $(GPU0_LINUX_BUILD)/$$f $(DESTDIR)$(PREFIX)/$$f; \
		done; \
	fi

-include $(GPU0_LINUX_ALL_SHARED_OBJS:.o=.d)

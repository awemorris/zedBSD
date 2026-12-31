# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The build rules and macros of the Linux build, shared by every Makefile that
# builds with the host's compiler into a directory of its own.  The including
# Makefile is run from the repository root and has set KEILAND_LINUX_BUILD,
# KEILAND_PREFIX and KEILAND_LINUX_OPT (and may set KEILAND_LINUX_EXTRA_CPPFLAGS)
# before it includes this file; it then lists its packages and defines the
# default goal.

KEILAND_LINUX_CPPFLAGS := -D_GNU_SOURCE \
	-DKEILAND_BINDIR='"$(KEILAND_PREFIX)/bin"' -DKEILAND_LIBEXECDIR='"$(KEILAND_PREFIX)/libexec"' \
	-DKEILAND_DATADIR='"$(KEILAND_PREFIX)/share"' -DKEILAND_SYSCONFDIR='"$(KEILAND_PREFIX)/etc"' \
	$(KEILAND_LINUX_EXTRA_CPPFLAGS) -I. -Iapps/keiland/include -I$(KEILAND_LINUX_BUILD)/include
# -Wno-format-truncation: gcc's guess that a display string may be cut short (the strings are cut on purpose).
KEILAND_LINUX_CFLAGS := $(KEILAND_LINUX_OPT) -std=gnu17 -Wall -Wextra -Werror -Wno-format-truncation -fPIC
KEILAND_LINUX_LDFLAGS := -Wl,-rpath,$(KEILAND_PREFIX)/lib -Wl,--enable-new-dtags \
	-Wl,-rpath-link,$(KEILAND_LINUX_BUILD)/lib -L$(KEILAND_LINUX_BUILD)/lib

# The headers the Linux build takes from zedBSD's C library side: copies, never -Iinclude/libc (it would hide glibc's).
KEILAND_LINUX_HEADERS := $(shell find include/libc/crypto include/libc/ssl include/libc/png include/libc/zlib include/libc/zstd include/libc/webp include/libc/brotli include/libc/woff -type f -name '*.h') \
	include/libc/jpeglib.h include/libc/gif_lib.h \
	include/libc/pdf.h include/libc/sha2.h include/libc/md5.h include/libc/sha1.h
KEILAND_LINUX_HEADER_COPIES := $(patsubst include/libc/%,$(KEILAND_LINUX_BUILD)/include/%,$(KEILAND_LINUX_HEADERS))

$(KEILAND_LINUX_BUILD)/include/%: include/libc/%
	@mkdir -p $(dir $@)
	cp $< $@

# An object's dependency file names it both relative to the repository root and absolute, so that a build directory
# made under the one name keeps its header dependencies under the other.
KEILAND_LINUX_DEP_TARGETS = $(addprefix -MT ,$(sort $@ $(abspath $@) $(patsubst $(CURDIR)/%,%,$(abspath $@))))

$(KEILAND_LINUX_BUILD)/obj/%.o: %.c | $(KEILAND_LINUX_HEADER_COPIES)
	@mkdir -p $(dir $@)
	$(CC) $(KEILAND_LINUX_CFLAGS) $(KEILAND_LINUX_CPPFLAGS) $(KEILAND_LINUX_CPPFLAGS_$(subst /,_,$(dir $<))) -MMD -MP $(KEILAND_LINUX_DEP_TARGETS) -c $< -o $@

KEILAND_LINUX_SOURCES :=
KEILAND_LINUX_ALL :=
KEILAND_LINUX_INSTALL :=

# $(1) name, $(2) SONAME, $(3) sources, $(4) our libraries it links (SONAMEs or a .a), $(5) system libraries,
# $(6) the version script or empty, $(7) more link flags
define KEILAND_LINUX_LIBRARY
KEILAND_LINUX_SOURCES += $(3)
KEILAND_LINUX_LIBRARY_OBJS_$(1) := $$(patsubst %.c,$(KEILAND_LINUX_BUILD)/obj/%.o,$(3))
-include $$(KEILAND_LINUX_LIBRARY_OBJS_$(1):.o=.d)
$(KEILAND_LINUX_BUILD)/lib/$(2): $$(KEILAND_LINUX_LIBRARY_OBJS_$(1)) $$(addprefix $(KEILAND_LINUX_BUILD)/lib/,$(4)) $(6)
	@mkdir -p $$(dir $$@)
	$$(CC) -shared -Wl,-soname,$(2) -Wl,-z,defs $$(if $(6),-Wl$$(comma)--version-script=$(6)) $(7) $$(KEILAND_LINUX_LDFLAGS) \
		$$(KEILAND_LINUX_LIBRARY_OBJS_$(1)) $$(addprefix -l:,$(4)) $(5) -o $$@
KEILAND_LINUX_ALL += $(KEILAND_LINUX_BUILD)/lib/$(2)
KEILAND_LINUX_INSTALL += lib/$(2)
endef

# $(1) name, $(2) bin or libexec, $(3) sources, $(4) our libraries it links, $(5) system libraries
define KEILAND_LINUX_PROGRAM
KEILAND_LINUX_SOURCES += $(3)
KEILAND_LINUX_PROGRAM_OBJS_$(1) := $$(patsubst %.c,$(KEILAND_LINUX_BUILD)/obj/%.o,$(3))
-include $$(KEILAND_LINUX_PROGRAM_OBJS_$(1):.o=.d)
$(KEILAND_LINUX_BUILD)/$(2)/$(1): $$(KEILAND_LINUX_PROGRAM_OBJS_$(1)) $$(addprefix $(KEILAND_LINUX_BUILD)/lib/,$(4))
	@mkdir -p $$(dir $$@)
	$$(CC) -pie $$(KEILAND_LINUX_LDFLAGS) $$(KEILAND_LINUX_PROGRAM_OBJS_$(1)) $$(addprefix -l:,$(4)) $(5) -o $$@
KEILAND_LINUX_ALL += $(KEILAND_LINUX_BUILD)/$(2)/$(1)
KEILAND_LINUX_INSTALL += $(2)/$(1)
endef

# $(1) the path under the prefix, $(2) the source file
define KEILAND_LINUX_DATA
$(KEILAND_LINUX_BUILD)/$(1): $(2)
	@mkdir -p $$(dir $$@)
	cp $$< $$@
KEILAND_LINUX_ALL += $(KEILAND_LINUX_BUILD)/$(1)
KEILAND_LINUX_INSTALL += $(1)
endef

# $(1) name, $(2) the archive's file name, $(3) sources
define KEILAND_LINUX_STATIC
KEILAND_LINUX_SOURCES += $(3)
KEILAND_LINUX_STATIC_OBJS_$(1) := $$(patsubst %.c,$(KEILAND_LINUX_BUILD)/obj/%.o,$(3))
-include $$(KEILAND_LINUX_STATIC_OBJS_$(1):.o=.d)
$(KEILAND_LINUX_BUILD)/lib/$(2): $$(KEILAND_LINUX_STATIC_OBJS_$(1))
	@mkdir -p $$(dir $$@)
	rm -f $$@
	$$(AR) rcs $$@ $$(KEILAND_LINUX_STATIC_OBJS_$(1))
KEILAND_LINUX_ALL += $(KEILAND_LINUX_BUILD)/lib/$(2)
endef

comma := ,

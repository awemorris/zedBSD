# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Userland Build Rules
#

include mk/config.mk
include mk/platform-$(PLATFORM)/defaults.mk
include $(ZEDBSD_CONFIGMK)

# The commands that build the programs.  They are the target's toolchain
# unless USERLAND_TOOLCHAIN chooses another (see toolchain-zcc/zcc.mk).
USERLAND_CC      ?= $(CC)
USERLAND_AS      ?= $(AS)
USERLAND_LD      ?= $(LD)
USERLAND_AR      ?= $(AR)
USERLAND_RANLIB  ?= $(RANLIB)
USERLAND_NM      ?= $(NM)
USERLAND_OBJCOPY ?= $(OBJCOPY)
USERLAND_OBJDUMP ?= $(OBJDUMP)
USERLAND_READELF ?= $(READELF)
USERLAND_STRIP   ?= $(STRIP)

# Import KERN_MANPAGES and KERN_REQ_FIRMWARE
include mk/kernel.mk

CONFIG_USERLAND_PROGRAMS += $(KERN_REQ_FIRMWARE)

# The programs every image has.  networkd runs ifconfig, route and dhcpc
# to configure an interface, so they come with it.
override CONFIG_USERLAND_PROGRAMS := $(sort $(CONFIG_USERLAND_PROGRAMS) sh init cron getty syslogd networkd mount fsck sysctl net ifconfig route dhcpc)

# The packages whose programs are linked into the single program are
# selected as well, and the package that links it comes with them.
ifneq ($(strip $(CONFIG_USERLAND_SINGLEBINARY)),)
override CONFIG_USERLAND_PROGRAMS := $(sort $(CONFIG_USERLAND_PROGRAMS) $(CONFIG_USERLAND_SINGLEBINARY) crunch)
endif

ALL_PROGRAM_MAKEFILES := $(sort \
	$(wildcard userland/firmware/*/Makefile) \
	$(wildcard userland/base/*/Makefile) \
	$(wildcard userland/base/*/*/Makefile) \
	$(wildcard userland/desktop/*/Makefile) \
	$(wildcard userland/desktop/*/*/Makefile) \
	$(wildcard userland/x11/*/Makefile) \
	$(wildcard userland/tests/*/Makefile))
ALL_PROGRAM_MAKEFILES := $(filter-out %/build-%/Makefile,$(ALL_PROGRAM_MAKEFILES))

pkg_aliases = $(strip $(1) \
	$(1)-firmware $(1)-test)

SELECTED_PROGRAM_MAKEFILES := $(foreach mf, $(ALL_PROGRAM_MAKEFILES), \
	$(if $(filter $(call pkg_aliases,$(notdir $(patsubst %/,%,$(dir $(mf))))), $(CONFIG_USERLAND_PROGRAMS)), \
		$(mf)))

PROGRAM_DIRS := $(dir $(SELECTED_PROGRAM_MAKEFILES))
ALL_PROGRAM_DIRS := $(dir $(ALL_PROGRAM_MAKEFILES))

PROGRAM_STAMPS := $(foreach d,$(PROGRAM_DIRS),$(BUILD)/packages/$(notdir $(patsubst %/,%,$(d)))/.stamp)

# What every nested make is told, so that it reads the same configuration
# file and builds for the same platform as this one (a platform entered at
# the prompt or a CONFIGMK= given on the command line would not reach it),
# and puts what it makes in the same build directory.  The directory is
# absolute: a nested make runs in its package's directory, where a BUILD=
# given on the command line as a relative path would name a directory in
# the source tree.
SUBMAKE_CONFIG := \
	PLATFORM="$(PLATFORM)" \
	STANDALONE_CONFIG="$(ZEDBSD_CONFIGMK)" \
	BUILD="$(abspath $(BUILD))" \
	STANDALONE_STATIC="$(CONFIG_USERLAND_STATIC)" \
	STANDALONE_SINGLEBINARY="$(strip $(CONFIG_USERLAND_SINGLEBINARY))" \
	KERN_MANPAGES="$(KERN_MANPAGES)"

# "yes | make firmware-licenses" settles the license of every selected
# firmware package before a build (CI and scripts).  Each package asks in its
# own make, one after another, so the answers on the standard input reach it.
FIRMWARE_PROGRAM_DIRS := $(filter userland/firmware/%,$(PROGRAM_DIRS))

.PHONY: firmware-licenses
firmware-licenses:
	@for d in $(FIRMWARE_PROGRAM_DIRS); do \
		t=$$(sed -n 's/^\([a-z0-9-]*-license\):.*/\1/p' "$$d/Makefile" | head -n 1); \
		test -n "$$t" || continue; \
		$(MAKE) -C "$$d" $(SUBMAKE_CONFIG) "$$t" || exit 1; \
	done

# The configuration the packages were made with: the configuration file and
# the variables given on the command line, and what the platform's makefiles
# make of them for the packages.  A package reads the configuration
# itself (a value such as ZEDBSD_TEST_SCREEN_CAPTURE chooses its sources),
# so a change of it runs every package's make again, which then makes
# again only what the change touches.  The stamp is written every time and
# replaced only when the configuration changes.
PACKAGE_CONFIG_STAMP := $(BUILD)/.package-config

# The stamp's name while it is not in place yet, this make's own (its process
# number): two makes of the same build directory may write it at the same time.
PACKAGE_CONFIG_TMP := $(PACKAGE_CONFIG_STAMP).tmp.$(shell echo $$PPID)

.PHONY: FORCE_PACKAGE_CONFIG
FORCE_PACKAGE_CONFIG:
$(PACKAGE_CONFIG_STAMP): FORCE_PACKAGE_CONFIG
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(subst ','\'',$(MAKEOVERRIDES))' '$(subst ','\'',$(SUBMAKE_CONFIG) $(USER_CPPFLAGS) $(USER_CFLAGS))' > $(PACKAGE_CONFIG_TMP)
	@$(if $(ZEDBSD_CONFIGMK),cat "$(ZEDBSD_CONFIGMK)" >> $(PACKAGE_CONFIG_TMP))
	@if cmp -s $(PACKAGE_CONFIG_TMP) $@; then rm -f $(PACKAGE_CONFIG_TMP); else mv -f $(PACKAGE_CONFIG_TMP) $@; fi

# A package's make runs again when a file of its directory changes, and also
# when one is added or taken away: taking one away leaves nothing newer than
# the stamp, so the list of the files is kept beside it (sources).  The files
# its make read, in other directories too, are in the package's own record
# (inputs, which package.mk writes), and it runs again for those.  The names
# of the packages made before it are kept as well (needs): the root takes a
# package together with those (mk/rootfs.mk).  The rules between the stamps
# below decide them, so a change of this file runs every package's make again.
# The stamp comes last, after a make that ran to its end.
.PHONY: FORCE_PACKAGE_SOURCES
FORCE_PACKAGE_SOURCES:

# Whether make only shows its commands (-n), and so may write nothing.
PACKAGE_DRY_RUN := $(findstring n,$(firstword -$(MAKEFLAGS)))

# The list's name while it is not in place yet, this make's own (its process number).
PACKAGE_SOURCES_TMP := sources.tmp.$(shell echo $$PPID)

define PROGRAM_RULE
_CHILD_DIRS_$(1) := $$(filter $(1)%/,$$(filter-out $(1),$$(ALL_PROGRAM_DIRS)))
_CHILD_SRCS_$(1) := $$(foreach c,$$(_CHILD_DIRS_$(1)),$$(wildcard $$(c)* $$(c)*/* $$(c)*/*/*) $$(patsubst %/,%,$$(c)))
_ALL_SRCS_$(1) := $$(wildcard $(1)* $(1)*/* $(1)*/*/*)
_DIR_NAMES_$(1) := $$(patsubst %/.,%,$$(wildcard $$(addsuffix /.,$$(_ALL_SRCS_$(1)))))
_PKG_SRCS_$(1) := $$(filter-out $$(_CHILD_SRCS_$(1)) $$(_DIR_NAMES_$(1)),$$(_ALL_SRCS_$(1)))

_PKG_DIR_$(1) := $$(BUILD)/packages/$(notdir $(patsubst %/,%,$(1)))

# What the package's make last read, wherever it is (package.mk writes the list), and those that are there.
_PKG_READ_$(1) := $$(strip $$(file <$$(_PKG_DIR_$(1))/inputs))
_PKG_INPUTS_$(1) := $$(wildcard $$(_PKG_READ_$(1)))

# The package's files are not the ones its make last ran with, one it read is gone, or the record of them is.
ifneq ($$(file <$$(_PKG_DIR_$(1))/sources)$$(filter-out $$(_PKG_INPUTS_$(1)),$$(_PKG_READ_$(1)))$$(if $$(_PKG_READ_$(1)),,no-record),$$(_PKG_SRCS_$(1)))
$$(_PKG_DIR_$(1))/.stamp: FORCE_PACKAGE_SOURCES
endif

$$(_PKG_DIR_$(1)):
	@mkdir -p $$@

$$(_PKG_DIR_$(1))/.stamp: $$(_PKG_SRCS_$(1)) $$(_PKG_INPUTS_$(1)) userland/base/package.mk mk/userland.mk $$(PACKAGE_CONFIG_STAMP) | $$(_PKG_DIR_$(1))
	$$(if $$(PACKAGE_DRY_RUN),,$$(file >$$(@D)/$$(PACKAGE_SOURCES_TMP),$$(_PKG_SRCS_$(1))))
	@$$(MAKE) -C $(1) $$(SUBMAKE_CONFIG) CC="$$(USERLAND_CC)" CPPFLAGS="$$(USER_CPPFLAGS)" CFLAGS="$$(USER_CFLAGS)" AS="$$(USERLAND_AS)" LD="$$(USERLAND_LD)" RANLIB="$$(USERLAND_RANLIB)" NM="$$(USERLAND_NM)" OBJCOPY="$$(USERLAND_OBJCOPY)" OBJDUMP="$$(USERLAND_OBJDUMP)" READELF="$$(USERLAND_READELF)" STRIP="$$(USERLAND_STRIP)" $$(USERLAND_AR_ARG)
	@printf '%s\n' '$$(sort $$(patsubst $$(BUILD)/packages/%/.stamp,%,$$(filter $$(BUILD)/packages/%/.stamp,$$^)))' > $$(@D)/needs
	@mv -f $$(@D)/$$(PACKAGE_SOURCES_TMP) $$(@D)/sources && touch $$@

.PHONY: $(1) $(patsubst %/,%,$(1))
$(1) $(patsubst %/,%,$(1)): $$(BUILD)/packages/$(notdir $(patsubst %/,%,$(1)))/.stamp
	@$$(MAKE) -C $(1) $$(SUBMAKE_CONFIG) CC="$$(USERLAND_CC)" CPPFLAGS="$$(USER_CPPFLAGS)" CFLAGS="$$(USER_CFLAGS)" AS="$$(USERLAND_AS)" LD="$$(USERLAND_LD)" RANLIB="$$(USERLAND_RANLIB)" NM="$$(USERLAND_NM)" OBJCOPY="$$(USERLAND_OBJCOPY)" OBJDUMP="$$(USERLAND_OBJDUMP)" READELF="$$(USERLAND_READELF)" STRIP="$$(USERLAND_STRIP)" $$(USERLAND_AR_ARG)
endef

$(foreach d,$(ALL_PROGRAM_DIRS),$(eval $(call PROGRAM_RULE,$(d))))

.PHONY: packages

programs: $(PROGRAM_STAMPS)


#
# Special Dependency Rules
#

# The single program is linked after every package that puts a program in it.
$(BUILD)/packages/crunch/.stamp: $(filter $(foreach p,$(CONFIG_USERLAND_SINGLEBINARY),$(BUILD)/packages/$(p)/.stamp),$(PROGRAM_STAMPS))

# Base dependencies
$(BUILD)/packages/sh/.stamp $(BUILD)/packages/net/.stamp: $(BUILD)/packages/libedit/.stamp
$(BUILD)/packages/curses/.stamp $(BUILD)/packages/vi/.stamp $(BUILD)/packages/terminfo-extra/.stamp: $(BUILD)/packages/terminfo/.stamp
$(BUILD)/packages/fidoctl/.stamp $(BUILD)/packages/ssh/.stamp $(BUILD)/packages/libssl/.stamp: $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/passkey-fido2/.stamp: $(BUILD)/packages/passkey/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/passkey-tpm/.stamp: $(BUILD)/packages/passkey/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/fetch/.stamp: $(BUILD)/packages/libssl/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/noct/.stamp: $(BUILD)/packages/libegl/.stamp $(BUILD)/packages/libglesv2/.stamp

# Library dependencies
$(BUILD)/packages/libvulkan/.stamp: $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/libopencl/.stamp: $(BUILD)/packages/libvulkan/.stamp
$(BUILD)/packages/libpng/.stamp: $(BUILD)/packages/libz/.stamp
$(BUILD)/packages/libpdf/.stamp: $(BUILD)/packages/libz/.stamp $(BUILD)/packages/libjpeg/.stamp $(BUILD)/packages/libtruetype/.stamp
$(BUILD)/packages/libkeiland/.stamp: $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libtruetype/.stamp $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libpng/.stamp $(BUILD)/packages/libz/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/libegl/.stamp: $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libwayland-egl/.stamp
$(BUILD)/packages/libglesv2/.stamp: $(BUILD)/packages/libegl/.stamp
$(BUILD)/packages/libGL/.stamp: $(BUILD)/packages/libegl/.stamp $(BUILD)/packages/libglesv2/.stamp
$(BUILD)/packages/libwoff/.stamp: $(BUILD)/packages/libbrotli/.stamp
$(BUILD)/packages/libbrowser/.stamp: $(BUILD)/packages/libbrotli/.stamp $(BUILD)/packages/libzstd/.stamp $(BUILD)/packages/libwoff/.stamp $(BUILD)/packages/libtruetype/.stamp $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libmedia/.stamp $(BUILD)/packages/libjpeg/.stamp $(BUILD)/packages/libpng/.stamp $(BUILD)/packages/libz/.stamp $(BUILD)/packages/libgif/.stamp $(BUILD)/packages/libwebp/.stamp $(BUILD)/packages/libssl/.stamp $(BUILD)/packages/libcrypto/.stamp $(BUILD)/packages/libegl/.stamp $(BUILD)/packages/libglesv2/.stamp
$(BUILD)/packages/libGLX/.stamp: $(BUILD)/packages/libGL/.stamp $(BUILD)/packages/libegl/.stamp

# Desktop app dependencies
KEILAND_COMMON_DEPS := $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/libtruetype/.stamp
$(BUILD)/packages/settings/.stamp:    $(KEILAND_COMMON_DEPS) $(BUILD)/packages/preview/.stamp
$(BUILD)/packages/terminal/.stamp:    $(KEILAND_COMMON_DEPS)
$(BUILD)/packages/displayctl/.stamp:  $(BUILD)/packages/libkeiland/.stamp
$(BUILD)/packages/files/.stamp:       $(KEILAND_COMMON_DEPS) $(BUILD)/packages/preview/.stamp
$(BUILD)/packages/browser/.stamp:     $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libbrowser/.stamp $(BUILD)/packages/libz/.stamp
$(BUILD)/packages/browser/.stamp:     $(BUILD)/packages/pdfhelper/.stamp
$(BUILD)/packages/pdfviewer/.stamp:   $(BUILD)/packages/pdfhelper/.stamp
$(BUILD)/packages/imageview/.stamp:   $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libz/.stamp $(BUILD)/packages/preview/.stamp
$(BUILD)/packages/textedit/.stamp:    $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libpng/.stamp $(BUILD)/packages/libz/.stamp
$(BUILD)/packages/pdfviewer/.stamp:   $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libpdf/.stamp $(BUILD)/packages/libz/.stamp
$(BUILD)/packages/notes/.stamp:       $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libpdf/.stamp $(BUILD)/packages/libz/.stamp $(BUILD)/packages/libpng/.stamp $(BUILD)/packages/libjpeg/.stamp $(BUILD)/packages/libgif/.stamp
$(BUILD)/packages/photos/.stamp:      $(KEILAND_COMMON_DEPS) $(BUILD)/packages/mediastorage/.stamp $(BUILD)/packages/preview/.stamp $(BUILD)/packages/libz/.stamp
$(BUILD)/packages/music/.stamp:       $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libmedia/.stamp $(BUILD)/packages/libz/.stamp $(BUILD)/packages/libpng/.stamp $(BUILD)/packages/libjpeg/.stamp $(BUILD)/packages/libgif/.stamp
$(BUILD)/packages/videoplayer/.stamp: $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libmedia/.stamp
$(BUILD)/packages/recorder/.stamp: $(BUILD)/packages/libmedia/.stamp
$(BUILD)/packages/libstrato/.stamp:   $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libpng/.stamp $(BUILD)/packages/libz/.stamp $(BUILD)/packages/libjpeg/.stamp $(BUILD)/packages/libwebp/.stamp
$(BUILD)/packages/libplayfield/.stamp: $(BUILD)/packages/libstrato/.stamp
$(BUILD)/packages/playfield/.stamp:    $(BUILD)/packages/libplayfield/.stamp $(BUILD)/packages/libstrato/.stamp
$(BUILD)/packages/suika3/.stamp:       $(BUILD)/packages/libplayfield/.stamp $(BUILD)/packages/libstrato/.stamp
$(BUILD)/packages/dispsink/.stamp:    $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libmedia/.stamp $(BUILD)/packages/libssl/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/calculator/.stamp: $(KEILAND_COMMON_DEPS)
$(BUILD)/packages/calendar/.stamp:    $(KEILAND_COMMON_DEPS)
$(BUILD)/packages/calendarsync/.stamp: $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/libssl/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/cloudsync/.stamp:    $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/libssl/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/remotefilesd/.stamp: $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/remotefiles/.stamp:  $(KEILAND_COMMON_DEPS)
$(BUILD)/packages/mailer/.stamp:      $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libssl/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/mailsync/.stamp:    $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/libssl/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/monitor/.stamp:     $(KEILAND_COMMON_DEPS)
$(BUILD)/packages/phone/.stamp:       $(KEILAND_COMMON_DEPS) $(BUILD)/packages/preview/.stamp $(BUILD)/packages/libz/.stamp
$(BUILD)/packages/mediastorage/.stamp: $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/preview/.stamp
$(BUILD)/packages/ime/.stamp:         $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libkeiland/.stamp
$(BUILD)/packages/sessiond/.stamp:    $(BUILD)/packages/passkey/.stamp
$(BUILD)/packages/xserver/.stamp:     $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libGL/.stamp
$(BUILD)/packages/zgears/.stamp $(BUILD)/packages/glxtest/.stamp: $(BUILD)/packages/libGL/.stamp $(BUILD)/packages/libGLX/.stamp
$(BUILD)/packages/wayland/.stamp:     $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libtruetype/.stamp $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/sessiond/.stamp $(BUILD)/packages/mediastorage/.stamp $(BUILD)/packages/libmedia/.stamp $(BUILD)/packages/libpng/.stamp $(BUILD)/packages/libz/.stamp $(BUILD)/packages/libjpeg/.stamp
$(BUILD)/packages/rdpd/.stamp:        $(BUILD)/packages/libssl/.stamp $(BUILD)/packages/libcrypto/.stamp $(BUILD)/packages/passkey/.stamp $(BUILD)/packages/wayland/.stamp

# Test dependencies
$(BUILD)/packages/kuidemo/.stamp:       $(KEILAND_COMMON_DEPS)
$(BUILD)/packages/wltest/.stamp:        $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/mview/.stamp:         $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/wlshm/.stamp:         $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libkeiland/.stamp
$(BUILD)/packages/printtest/.stamp:     $(BUILD)/packages/libwayland/.stamp $(BUILD)/packages/libkeiland/.stamp
$(BUILD)/packages/egltest/.stamp:       $(BUILD)/packages/libegl/.stamp $(BUILD)/packages/libglesv2/.stamp $(BUILD)/packages/libwayland-egl/.stamp $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/gpudemo/.stamp:       $(BUILD)/packages/libegl/.stamp $(BUILD)/packages/libglesv2/.stamp
$(BUILD)/packages/glescompute/.stamp:   $(BUILD)/packages/libegl/.stamp $(BUILD)/packages/libglesv2/.stamp
$(BUILD)/packages/vkdemo/.stamp:        $(BUILD)/packages/libvulkan/.stamp
$(BUILD)/packages/vkcompute/.stamp:     $(BUILD)/packages/libvulkan/.stamp
$(BUILD)/packages/clvadd/.stamp:        $(BUILD)/packages/libopencl/.stamp
$(BUILD)/packages/vkimage/.stamp:       $(BUILD)/packages/libvulkan/.stamp
$(BUILD)/packages/nv12-cached-probe/.stamp: $(BUILD)/packages/libvulkan/.stamp
$(BUILD)/packages/vkstage/.stamp:       $(BUILD)/packages/libvulkan/.stamp
$(BUILD)/packages/vkmatrix/.stamp:      $(BUILD)/packages/libvulkan/.stamp
$(BUILD)/packages/vkreset/.stamp:       $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/vkcompute/.stamp
$(BUILD)/packages/gpu-fence/.stamp:     $(BUILD)/packages/libvulkan/.stamp
$(BUILD)/packages/acquire-fence/.stamp: $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libwayland/.stamp

# The libraries the other packages' Makefiles require, so that a library is
# made once before them and never by two of their makes at the same time.
$(BUILD)/packages/installer/.stamp:        $(KEILAND_COMMON_DEPS)
$(BUILD)/packages/terminal/.stamp:         $(BUILD)/packages/libcrypto/.stamp $(BUILD)/packages/libpng/.stamp $(BUILD)/packages/libz/.stamp
$(BUILD)/packages/rdp/.stamp:              $(KEILAND_COMMON_DEPS) $(BUILD)/packages/libmedia/.stamp $(BUILD)/packages/libssl/.stamp $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/displayctl/.stamp:       $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/wayland/.stamp:          $(BUILD)/packages/libcrypto/.stamp
$(BUILD)/packages/keiland-notify/.stamp $(BUILD)/packages/keiland-settings/.stamp $(BUILD)/packages/keiland-system/.stamp: $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/menu-probe/.stamp $(BUILD)/packages/popup-probe/.stamp $(BUILD)/packages/titlebar-probe/.stamp: $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/data-probe/.stamp $(BUILD)/packages/extras-probe/.stamp $(BUILD)/packages/gpu-share/.stamp $(BUILD)/packages/ime-probe/.stamp: $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/seat-probe/.stamp $(BUILD)/packages/subsurface-probe/.stamp $(BUILD)/packages/tablet-probe/.stamp: $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/camvk/.stamp $(BUILD)/packages/display-events/.stamp $(BUILD)/packages/vkcoherency/.stamp $(BUILD)/packages/vkquad/.stamp $(BUILD)/packages/vkvideo-probe/.stamp: $(BUILD)/packages/libvulkan/.stamp
$(BUILD)/packages/gpu-forge/.stamp:        $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/browser-probe/.stamp:    $(BUILD)/packages/libbrowser/.stamp
$(BUILD)/packages/media-probe/.stamp:      $(BUILD)/packages/libmedia/.stamp
$(BUILD)/packages/vkvideo-enc-probe/.stamp: $(BUILD)/packages/libmedia/.stamp
$(BUILD)/packages/gpu-selftest/.stamp:     $(BUILD)/packages/vkcompute/.stamp $(BUILD)/packages/vkdemo/.stamp $(BUILD)/packages/vkimage/.stamp $(BUILD)/packages/vkstage/.stamp
$(BUILD)/packages/glxtest/.stamp $(BUILD)/packages/zgears/.stamp: $(BUILD)/packages/xserver/.stamp
$(BUILD)/packages/sandboxtest/.stamp:      $(BUILD)/packages/sandbox-child/.stamp
$(BUILD)/packages/pdfhelpertest/.stamp:    $(BUILD)/packages/pdfhelper/.stamp
$(BUILD)/packages/klsudo/.stamp:           $(BUILD)/packages/libkeiland/.stamp $(BUILD)/packages/libwayland/.stamp
$(BUILD)/packages/gzip/.stamp $(BUILD)/packages/gunzip/.stamp $(BUILD)/packages/zcat/.stamp $(BUILD)/packages/unzip/.stamp: $(BUILD)/packages/libz/.stamp
$(BUILD)/packages/overlay-probe/.stamp:    $(BUILD)/packages/libvulkan/.stamp $(BUILD)/packages/libmedia/.stamp $(BUILD)/packages/libwayland/.stamp

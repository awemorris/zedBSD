# zedBSD userland package: GNU Emacs (terminal-only).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# GNU Emacs is GPLv3+ and stays outside the source tree: only this Makefile,
# the recorded archive identity, and patches live here.  Built in terminal-only
# mode (--without-x --without-all) without GUI/GTK/X11 toolkits.

EMACS_MAKEFILE := $(lastword $(MAKEFILE_LIST))
EMACS_DIR      := $(patsubst %/,%,$(dir $(EMACS_MAKEFILE)))

include $(EMACS_DIR)/../../base/package.mk
include $(EMACS_DIR)/../external.mk

EXT_emacs_VERSION     := 30.2
EXT_emacs_ROOT        := emacs-30.2
EXT_emacs_ARCHIVE     := emacs-30.2.tar.xz
EXT_emacs_URL         := https://ftp.gnu.org/gnu/emacs/emacs-30.2.tar.xz
EXT_emacs_SIZE        := 55320324
EXT_emacs_SHA256      := b3f36f18a6dd2715713370166257de2fae01f9d38cfe878ced9b1e6ded5befd9
EXT_emacs_PATCH_LEVEL := zedbsd1
EXT_emacs_PATCHES     := $(sort $(wildcard $(abspath $(EMACS_DIR))/patches/*.patch))

$(eval $(call EXTERNAL_SOURCE,emacs))

EMACS_HOST_DIR         := $(EXT_emacs_WORKDIR)/host-build
EMACS_HOST_STAMP       := $(EMACS_HOST_DIR)/.zedbsd-host-emacs
EMACS_HOST_BIN         := $(EMACS_HOST_DIR)/src/emacs
EMACS_HOST_DOCFILE     := $(EMACS_HOST_DIR)/lib-src/make-docfile
EMACS_HOST_FINGERPRINT := $(EMACS_HOST_DIR)/lib-src/make-fingerprint

EMACS_CONFIGURED := $(EXT_emacs_BUILDDIR)/.zedbsd-configured
EMACS_STAGED     := $(EXT_emacs_STAGEDIR)/.zedbsd-staged
EMACS_LICENSE    := $(EXT_emacs_SRCDIR)/COPYING

EMACS_COMMON_OPTIONS := \
	--without-all \
	--without-x \
	--with-x-toolkit=no \
	--without-gnutls \
	--without-xml2 \
	--without-zlib \
	--without-sqlite3 \
	--without-lcms2 \
	--without-webp \
	--without-modules \
	--without-native-compilation \
	--without-compress-install

EMACS_CACHE := \
	ac_cv_func_malloc_0_nonnull=yes \
	ac_cv_func_realloc_0_nonnull=yes \
	ac_cv_func_calloc_0_nonnull=yes \
	gl_cv_func_working_mktime=yes \
	gl_cv_func_working_strerror=yes \
	gl_cv_func_strerror_0_works=yes \
	gl_cv_func_working_utimes=yes \
	gl_cv_func_fstatat_zero_flag=yes \
	gl_cv_func_gettimeofday_clobber=no \
	gl_cv_func_tzset_clobber=no

EMACS_MAKE_FLAGS := \
	LIBS_TERMCAP=-lcurses \
	LDFLAGS="-L$(EXTERNAL_BUILD_DIR)/lib -Wl,--allow-multiple-definition"

EMACS_SUBMAKE := env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES $(MAKE)

# Build host make-docfile, make-fingerprint, and dumped emacs for Lisp
# byte-compilation during the cross build.
$(EMACS_HOST_STAMP): $(EXT_emacs_SRCSTAMP) $(EMACS_MAKEFILE)
	@rm -rf '$(EMACS_HOST_DIR)'
	@mkdir -p '$(EMACS_HOST_DIR)'
	cd '$(EMACS_HOST_DIR)' && \
		'$(EXT_emacs_SRCDIR)/configure' $(EMACS_COMMON_OPTIONS)
	$(EMACS_SUBMAKE) -C '$(EMACS_HOST_DIR)' -j$(BUILD_JOBS)
	@touch '$@'

$(EMACS_CONFIGURED): $(EXT_emacs_SRCSTAMP) $(EXTERNAL_CROSS_STAMP) \
	$(EMACS_HOST_STAMP) $(EMACS_MAKEFILE)
	@rm -rf '$(EXT_emacs_BUILDDIR)'
	@mkdir -p '$(EXT_emacs_BUILDDIR)'
	cd '$(EXT_emacs_BUILDDIR)' && \
		. '$(EXTERNAL_CROSS_ENV)' && \
		PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR= \
		CONFIG_SITE="$$CROSS_AUTOCONF_CACHE" \
		'$(EXT_emacs_SRCDIR)/configure' \
			--host="$$CROSS_TRIPLE" \
			--build="$$('$(EXT_emacs_SRCDIR)/build-aux/config.guess')" \
			--prefix=/usr \
			$(EMACS_COMMON_OPTIONS) \
			--with-dumping=none \
			$(EMACS_CACHE) \
			CC="$$CC" AR="$$AR" RANLIB="$$RANLIB" \
			LDFLAGS="-L$(EXTERNAL_BUILD_DIR)/lib"
	@touch '$@'

$(EMACS_STAGED): $(EMACS_CONFIGURED)
	@rm -rf '$(EXT_emacs_STAGEDIR)'
	$(EMACS_SUBMAKE) -C '$(EXT_emacs_BUILDDIR)' -j$(BUILD_JOBS) lib lib-src
	cp -f '$(EMACS_HOST_DOCFILE)' '$(EXT_emacs_BUILDDIR)/lib-src/make-docfile'
	cp -f '$(EMACS_HOST_FINGERPRINT)' '$(EXT_emacs_BUILDDIR)/lib-src/make-fingerprint'
	$(EMACS_SUBMAKE) -C '$(EXT_emacs_BUILDDIR)' -j$(BUILD_JOBS) actual-all \
		$(EMACS_MAKE_FLAGS) EMACS='$(EMACS_HOST_BIN)'
	$(EMACS_SUBMAKE) -C '$(EXT_emacs_BUILDDIR)' install-arch-indep \
		DESTDIR='$(EXT_emacs_STAGEDIR)' \
		$(EMACS_MAKE_FLAGS) EMACS='$(EMACS_HOST_BIN)'
	$(EMACS_SUBMAKE) -C '$(EXT_emacs_BUILDDIR)/lib-src' install \
		DESTDIR='$(EXT_emacs_STAGEDIR)' \
		$(EMACS_MAKE_FLAGS)
	for bin in '$(EXT_emacs_STAGEDIR)'/usr/libexec/emacs/30.2/*/hexl \
	           '$(EXT_emacs_STAGEDIR)'/usr/libexec/emacs/30.2/*/movemail; do \
		test ! -f "$$bin" || '$(EXTERNAL_LLVM_BIN)/llvm-strip' --strip-unneeded "$$bin"; \
	done
	mkdir -p '$(EXT_emacs_STAGEDIR)/usr/bin'
	cp -f '$(EXT_emacs_BUILDDIR)/src/emacs' '$(EXT_emacs_STAGEDIR)/usr/bin/emacs-30.2'
	ln -sf emacs-30.2 '$(EXT_emacs_STAGEDIR)/usr/bin/emacs'
	'$(EXTERNAL_LLVM_BIN)/llvm-strip' --strip-unneeded \
		'$(EXT_emacs_STAGEDIR)/usr/bin/emacs-30.2'
	@$(PYTHON) '$(EXTERNAL_CHECK_DYNAMIC_ELF)' \
		--machine $(ARCHITECTURE) --role application \
		--needed libutil.so --needed libc.so \
		'$(EXT_emacs_STAGEDIR)/usr/bin/emacs-30.2'
	@touch '$@'

$(EMACS_LICENSE): $(EXT_emacs_SRCSTAMP)
	@test -f '$@'

.PHONY: emacs
emacs: $(EMACS_STAGED) $(EMACS_LICENSE)
	@:

build: emacs

$(eval $(call USERLAND_PACKAGE,emacs,GNU Emacs (terminal-only),*,n,package,,y,\
	packages,emacs,base/curses))

PACKAGE_INPUTS += $(if $(filter emacs,$(USER_PROGRAMS)),\
	$(EMACS_STAGED) $(EMACS_LICENSE))
PACKAGE_FILES += $(if $(filter emacs,$(USER_PROGRAMS)),\
	--file $(PACKAGE_BINDIR)/emacs=$(EXT_emacs_STAGEDIR)/usr/bin/emacs-30.2 \
	--mode $(PACKAGE_BINDIR)/emacs=0755 \
	--subtree /usr/share/emacs=$(EXT_emacs_STAGEDIR)/usr/share/emacs \
	--subtree /usr/libexec/emacs=$(EXT_emacs_STAGEDIR)/usr/libexec/emacs \
	--file /usr/share/licenses/emacs/COPYING=$(EMACS_LICENSE))

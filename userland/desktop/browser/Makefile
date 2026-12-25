# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The Web browser app is the shell over the libbrowser library.  This
# package is /usr/bin/browser: main.c (the command line and the headless
# modes) and shell/ (the compositor window, its titlebar and the
# input), which use the engine through <browser/browser.h>.

# The pages the browser brings: a start page that works without the
# network (opened by giving its path; without an argument the browser
# opens its home page, as App Home starts it) and the pages it links
# to.

KEILAND_BROWSER_DATA := \
	/usr/share/browser/start.html=$(KEILAND_BROWSER_DIR)/data/start.html \
	/usr/share/browser/about.html=$(KEILAND_BROWSER_DIR)/data/about.html \
	/usr/share/browser/text.html=$(KEILAND_BROWSER_DIR)/data/text.html

$(eval $(call USERLAND_PACKAGE,browser,browser - Web browser,x86_64,n,basic,$(KEILAND_BROWSER_SOURCES),y,desktop,desktop/browser,desktop/libbrowser desktop/libvulkan desktop/libwayland desktop/libkeiland base/libz,0755,program,$(KEILAND_BROWSER_DATA),,usr/bin))

# The commit the About card says (shell/about.c).  Only about.o takes it, and
# it is compiled again when the commit changes.
ifndef TOPLEVEL_BUILD
BROWSER_BUILD_COMMIT := $(or $(ZEDBSD_GIT_COMMIT),$(shell git -C "$(REPO_ROOT)" rev-parse --short=10 HEAD 2>/dev/null),unknown)
BROWSER_COMMIT_STAMP = $(STANDALONE_WORK_DIR_browser)/build-commit
BROWSER_ABOUT_OBJECT = $(STANDALONE_OBJ_DIR_browser)/$(KEILAND_BROWSER_DIR)/shell/about.o

$(BROWSER_COMMIT_STAMP): FORCE
	$(Q)mkdir -p "$(@D)"
	$(Q)printf '%s\n' '$(BROWSER_BUILD_COMMIT)' > $@.tmp
	$(Q)if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

$(BROWSER_ABOUT_OBJECT): $(BROWSER_COMMIT_STAMP)
$(BROWSER_ABOUT_OBJECT): private STANDALONE_CFLAGS_browser += -DSHELL_BUILD_COMMIT=\"$(BROWSER_BUILD_COMMIT)\"
endif

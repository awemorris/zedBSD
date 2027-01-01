#
# Browser
#

WIN32_ARCH ?= x86_64
ifeq ($(WIN32_ARCH),x86_64)
WIN32_NAME := win64
WIN32_TRIPLE := x86_64-w64-mingw32
else ifeq ($(WIN32_ARCH),aarch64)
WIN32_NAME := winarm64
WIN32_TRIPLE := aarch64-w64-mingw32
else ifeq ($(WIN32_ARCH),i386)
WIN32_NAME := win32
# The toolchains name the 32-bit x86 Windows target i686.
WIN32_TRIPLE := i686-w64-mingw32
else
$(error WIN32_ARCH must be x86_64, aarch64, or i386, not '$(WIN32_ARCH)')
endif
MIKUSCAPE_WIN32_BUILD ?= build/mikuscape-$(WIN32_NAME)

# The compiler and the binutils prefix that goes with it.
ifeq ($(strip $(WIN32_CC)),)
ifneq ($(strip $(LLVM_MINGW)),)
WIN32_CC := $(LLVM_MINGW)/bin/$(WIN32_TRIPLE)-clang
else ifneq ($(shell command -v $(WIN32_TRIPLE)-clang 2>/dev/null),)
WIN32_CC := $(WIN32_TRIPLE)-clang
else ifeq ($(WIN32_ARCH),x86_64)
ifneq ($(shell command -v x86_64-w64-mingw32-gcc 2>/dev/null),)
WIN32_CC := x86_64-w64-mingw32-gcc
endif
endif
endif
ifeq ($(strip $(WIN32_CC)),)
$(error no Windows compiler for $(WIN32_ARCH): install llvm-mingw and pass LLVM_MINGW=<its root> (for example LLVM_MINGW=$$HOME/opt/llvm-mingw), or WIN32_CC=<compiler>)
endif
WIN32_TOOL_PREFIX ?= $(patsubst %ucrt-gcc,%-,$(patsubst %-clang,%-,$(patsubst %-gcc,%-,$(WIN32_CC))))
WIN32_AR ?= $(WIN32_TOOL_PREFIX)ar
WIN32_DLLTOOL ?= $(WIN32_TOOL_PREFIX)dlltool
WIN32_PYTHON ?= /usr/bin/python3
ifeq ($(WIN32_ARCH),x86_64)
WIN32_DLLTOOL_MACHINE := i386:x86-64
else ifeq ($(WIN32_ARCH),i386)
WIN32_DLLTOOL_MACHINE := i386
else
WIN32_DLLTOOL_MACHINE := arm64
endif

MIKUSCAPE_WIN32_OBJ := $(MIKUSCAPE_WIN32_BUILD)/obj
# The directory of the zip's contents (what a user runs).
MIKUSCAPE_WIN32_DIST := $(MIKUSCAPE_WIN32_BUILD)/Mikuscape
# Where the fetched tarballs are kept (fetch).
MIKUSCAPE_WIN32_SOURCES ?= $(MIKUSCAPE_WIN32_BUILD)/sources

WIN32_COMMON_CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -MMD -MP \
	-D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DUNICODE -D_UNICODE \
	-I. -Iapps/keiland/include -Iuserland/desktop/libbrowser -Iuserland/desktop/libmedia \
	-I$(MIKUSCAPE_WIN32_OBJ)/include
# LIBBROWSER_HEAP=old builds the engine with the heap of vm/heap.c; new, which it is without it, with the one of vm/cell.h.
ifneq ($(LIBBROWSER_HEAP),old)
WIN32_COMMON_CFLAGS += -DVM_HEAP_NEW=1
endif
WIN32_CFLAGS := $(WIN32_COMMON_CFLAGS) -Wno-unknown-warning-option -Wno-maybe-uninitialized -Werror
WIN32_COMPAT_CFLAGS := $(WIN32_COMMON_CFLAGS)

WIN32_VULKAN_LDFLAGS := -L$(MIKUSCAPE_WIN32_OBJ) -lvulkan-1
WIN32_SYSTEM_LDFLAGS := -lws2_32 -liphlpapi -lbcrypt -lcrypt32 -ldwmapi -lshcore -limm32 -lshell32 -lole32 -luuid \
	-lgdi32 -luser32 -ladvapi32
# The stack a program reserves for its main thread (and for each thread started without a size of its own), in
# bytes: as much as the engine's script threads have, which its bounds on recursion count on.  The linker's own
# default is 1 MiB.
WIN32_STACK_RESERVE := 8388608
ifeq ($(WIN32_ARCH),i386)
WIN32_STACK_RESERVE := 2097152
endif
WIN32_STACK_LDFLAGS := -Wl,--stack,$(WIN32_STACK_RESERVE)
WIN32_PROGRAM_LDFLAGS := -static $(WIN32_STACK_LDFLAGS) $(WIN32_VULKAN_LDFLAGS) $(WIN32_SYSTEM_LDFLAGS)

# The operating-system layers: the Windows files and the files every system shares.
MIKUSCAPE_WIN32_LAYER_SOURCES := \
	userland/desktop/libbrowser/base/os-win32.c \
	userland/desktop/libbrowser/base/os-system-win32.c \
	userland/desktop/libbrowser/base/os-file-win32.c \
	userland/desktop/libbrowser/base/os-net-win32.c \
	userland/desktop/libbrowser/base/os-time-win32.c \
	userland/desktop/libbrowser/base/os-child-win32.c \
	userland/desktop/libbrowser/base/os-zones.c \
	userland/desktop/libbrowser/gpu/share-fd-win32.c \
	userland/desktop/libbrowser/storage/records.c \
	userland/desktop/libbrowser/storage/files.c \
	userland/desktop/libbrowser/storage/queue.c \
	userland/desktop/libbrowser/storage/indexed-key.c \
	userland/desktop/libbrowser/storage/indexed-value.c \
	userland/desktop/libbrowser/storage/indexed-disk.c \
	userland/desktop/libbrowser/storage/indexed-room.c \
	userland/desktop/libbrowser/storage/indexed-ledger.c \
	userland/desktop/libbrowser/storage/indexed-upgrade.c \
	userland/desktop/libbrowser/storage/indexed-site.c \
	userland/desktop/libbrowser/storage/indexed-repair.c \
	userland/desktop/libbrowser/storage/indexed-session.c \
	userland/desktop/libbrowser/storage/indexed-door.c \
	userland/desktop/libbrowser/storage/indexed-door-change.c \
	userland/desktop/libbrowser/storage/indexed-read.c \
	userland/desktop/libbrowser/storage/indexed-message.c \
	userland/desktop/libbrowser/storage/indexed-engine.c \
	userland/desktop/libbrowser/storage/indexed-request.c \
	userland/desktop/libbrowser/storage/indexed-io.c \
	userland/desktop/libbrowser/storage/indexed-tree.c \
	userland/desktop/libbrowser/storage/indexed-database.c \
	userland/desktop/libbrowser/storage/indexed-transaction.c \
	userland/desktop/libbrowser/storage/indexed-commit.c \
	userland/desktop/libbrowser/storage/indexed-checkpoint.c \
	userland/desktop/libbrowser/storage/indexed-catalogue.c \
	userland/desktop/libbrowser/storage/indexed-manifest.c \
	userland/desktop/libbrowser/storage/indexed-log.c \
	userland/desktop/libbrowser/storage/indexed-table.c \
	userland/desktop/libbrowser/storage/indexed-name.c \
	userland/desktop/libbrowser/storage/indexed-back.c \
	userland/desktop/libbrowser/storage/indexed-bytes.c \
	userland/desktop/libmedia/media-os-win32.c \
	userland/desktop/libkeiland/platform/platform-win32.c \
	userland/desktop/libkeiland/platform/thread-win32.c \
	userland/desktop/libkeiland/platform/socket-win32.c \
	apps/libkeiland/win32/keys-table.c \
	apps/libkeiland/win32/frame.c \
	apps/libkeiland/win32/wide.c \
	apps/libkeiland/win32/input.c \
	apps/libkeiland/win32/cf-html.c

MIKUSCAPE_WIN32_LAYER_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(MIKUSCAPE_WIN32_LAYER_SOURCES))

include userland/desktop/libbrowser/sources.mk
LIBBROWSER_CORE_EXCLUDED := $(LIBBROWSER_OS_SOURCES) \
	$(LIBBROWSER_OS_NET_SOURCES)
LIBBROWSER_CORE_SOURCES := $(filter-out $(LIBBROWSER_CORE_EXCLUDED),$(LIBBROWSER_SOURCES)) $(LIBBROWSER_WEBGL_NONE_SOURCES)
LIBBROWSER_CORE_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(LIBBROWSER_CORE_SOURCES))

LIBBROWSER_SCRIPT_WIN32_LAYER := $(LIBBROWSER_DIR)/base/os-win32.c \
	$(LIBBROWSER_DIR)/base/os-system-win32.c \
	$(LIBBROWSER_DIR)/base/os-file-win32.c \
	$(LIBBROWSER_DIR)/base/os-time-win32.c \
	$(LIBBROWSER_DIR)/base/os-zones.c
WIN32_SOURCES_browser-script := $(filter-out $(LIBBROWSER_OS_SOURCES),$(LIBBROWSER_SCRIPT_SOURCES)) \
	$(LIBBROWSER_SCRIPT_WIN32_LAYER)
LIBBROWSER_SCRIPT_ARCHIVE := $(MIKUSCAPE_WIN32_OBJ)/libbrowser-script.a
SCRIPT_CORE_SOURCES := apps/browser/win32/tools/script-core-main.c
SCRIPT_CORE_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(SCRIPT_CORE_SOURCES))
SCRIPT_CORE_PROGRAM := $(MIKUSCAPE_WIN32_BUILD)/tests/script-core.exe
JIT_UNWIND_TEST_SOURCES := tests/browser-jit-unwind-win32-test.c
JIT_UNWIND_TEST_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(JIT_UNWIND_TEST_SOURCES))
JIT_UNWIND_TEST_PROGRAM := $(MIKUSCAPE_WIN32_BUILD)/tests/jit-unwind-test.exe

include userland/desktop/libmedia/sources.mk
LIBMEDIA_CORE_SOURCES := $(filter-out $(LIBMEDIA_OS_SOURCES),$(LIBMEDIA_SOURCES))
LIBMEDIA_CORE_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(LIBMEDIA_CORE_SOURCES))

LIBKEILAND_WIN32_COMMON_SOURCES := \
	userland/desktop/libkeiland/version.c \
	userland/desktop/libkeiland/motion.c \
	userland/desktop/libkeiland/scroll.c \
	userland/desktop/libkeiland/scroll-pad.c \
	userland/desktop/libkeiland/gesture.c \
	userland/desktop/libkeiland/settings-cache.c \
	userland/desktop/settings-keys/settings-keys.c \
	userland/desktop/libkeiland/translate-follow.c \
	userland/desktop/libkeiland/system/system-monitor-rate.c \
	userland/desktop/libkeiland/security-key/security-key-rules.c \
	userland/desktop/libkeiland/ui/canvas.c \
	userland/desktop/libkeiland/ui/drop-look.c \
	userland/desktop/libkeiland/ui/icons.c \
	userland/desktop/libkeiland/ui/icons-line.c \
	userland/desktop/libkeiland/ui/theme.c \
	userland/desktop/libkeiland/ui/input.c \
	userland/desktop/libkeiland/ui/scroll.c \
	userland/desktop/libkeiland/ui/scroll-bar.c \
	userland/desktop/libkeiland/ui/text-touch.c \
	userland/desktop/libkeiland/ui/text-bar.c \
	userland/desktop/libkeiland/ui/text-select.c \
	userland/desktop/libkeiland/ui/ui.c \
	userland/desktop/libkeiland/launch.c \
	userland/desktop/libkeiland/ui/declare.c \
	userland/desktop/libkeiland/ui/present-copy.c \
	userland/desktop/libkeiland/ui/present-damage.c \
	userland/desktop/libkeiland/ui/text-area.c \
	userland/desktop/libkeiland/ui/widgets.c \
	userland/desktop/libkeiland/ui/field.c \
	userland/desktop/libkeiland/ui/list.c \
	userland/desktop/libkeiland/ui/views.c \
	userland/desktop/libkeiland/ui/cards.c \
	userland/desktop/libkeiland/ui/chooser-view.c \
	userland/desktop/libkeiland/ui/picker-view.c \
	userland/desktop/picture/color-glyph.c

# The last file is the client data's parser, the same as the compositor's.
LIBKEILAND_WIN32_OWN_SOURCES := \
	apps/libkeiland/win32/app.c \
	apps/libkeiland/win32/window.c \
	apps/libkeiland/win32/present.c \
	apps/libkeiland/win32/places.c \
	apps/libkeiland/win32/theme.c \
	apps/libkeiland/win32/titlebar.c \
	apps/libkeiland/win32/ime.c \
	apps/libkeiland/win32/clipboard.c \
	apps/libkeiland/win32/pointer.c \
	apps/libkeiland/win32/drag.c \
	apps/libkeiland/win32/drop.c \
	apps/libkeiland/win32/dialog.c \
	apps/libkeiland/win32/audio-stream.c \
	apps/libkeiland/win32/audio-pump.c \
	apps/libkeiland/win32/audio-wasapi.c \
	apps/libkeiland/win32/audio-clock.c \
	apps/libkeiland/win32/audio-math.c \
	apps/libkeiland/win32/security-key.c \
	apps/libkeiland/win32/security-key-call.c \
	userland/desktop/wayland/key-client-data.c

LIBKEILAND_WIN32_CRT_SOURCES := userland/desktop/libkeiland/ui/text.c
LIBKEILAND_WIN32_STUB_SOURCES := apps/libkeiland/win32/unsupported.c
LIBKEILAND_WIN32_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(LIBKEILAND_WIN32_COMMON_SOURCES) \
	$(LIBKEILAND_WIN32_CRT_SOURCES) $(LIBKEILAND_WIN32_OWN_SOURCES))

include userland/desktop/browser/sources.mk

BROWSER_UI_SOURCES := $(filter-out $(KEILAND_BROWSER_DIR)/main-posix.c $(KEILAND_BROWSER_DIR)/shell/library-file.c,$(KEILAND_BROWSER_SOURCES)) \
	apps/browser/win32/protect.c \
	apps/browser/win32/library-file.c
BROWSER_UI_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(BROWSER_UI_SOURCES))
WIN32_SOURCES_browser-ui := $(BROWSER_UI_SOURCES)
$(BROWSER_UI_OBJECTS): WIN32_CFLAGS += -I$(KEILAND_BROWSER_DIR) -DSHELL_APPLICATION_ID=\"Mikuscape\"

include apps/browser/win32/version.mk

# --version and the About card say Mikuscape's version, and the About card the commit it was built from; only these
# objects take them, and they are compiled again when a value changes.
MIKUSCAPE_COMMIT := $(or $(ZEDBSD_GIT_COMMIT),$(shell git rev-parse --short=10 HEAD 2>/dev/null),unknown)
MIKUSCAPE_ABOUT_OBJECT := $(MIKUSCAPE_WIN32_OBJ)/$(KEILAND_BROWSER_DIR)/shell/about.o
MIKUSCAPE_VERSION_OBJECTS := $(MIKUSCAPE_WIN32_OBJ)/$(KEILAND_BROWSER_DIR)/main.o $(MIKUSCAPE_ABOUT_OBJECT)
$(MIKUSCAPE_VERSION_OBJECTS): WIN32_CFLAGS += -DSHELL_VERSION=\"$(MIKUSCAPE_VERSION)\"
$(MIKUSCAPE_ABOUT_OBJECT): WIN32_CFLAGS += -DSHELL_BUILD_COMMIT=\"$(MIKUSCAPE_COMMIT)\"
MIKUSCAPE_SOURCES := apps/browser/win32/main.c apps/browser/win32/single.c
MIKUSCAPE_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(MIKUSCAPE_SOURCES)) \
	$(MIKUSCAPE_WIN32_OBJ)/apps/browser/win32/resources/Mikuscape.res.o
MIKUSCAPE_PROGRAM := $(MIKUSCAPE_WIN32_BUILD)/Mikuscape.exe

MIKUSCAPE_FULL := $(MIKUSCAPE_WIN32_OBJ)/Mikuscape-full.exe
MIKUSCAPE_DEBUG := $(MIKUSCAPE_WIN32_BUILD)/Mikuscape.dbg
WIN32_OBJCOPY ?= $(WIN32_TOOL_PREFIX)objcopy
MIKUSCAPE_VERSION_WORDS := $(subst ., ,$(MIKUSCAPE_VERSION))
WIN32_WINDRES ?= $(WIN32_TOOL_PREFIX)windres
MIKUSCAPE_SHARE := \
	fonts/keiland.ttf=userland/desktop/fonts/mahora/Mahora-Regular.ttf \
	fonts/keiland-bold.ttf=userland/desktop/fonts/mahora/Mahora-Bold.ttf \
	fonts/keiland-mono.ttf=userland/desktop/fonts/mahora/Mahora-Mono.ttf \
	fonts/keiland-fallback-mono.ttf=userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf \
	fonts/keiland-fallback.ttf=userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf \
	fonts/keiland-fallback-ja.ttf=userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf \
	fonts/keiland-emoji.ttf=userland/desktop/fonts/noto-color-emoji/NotoColorEmoji-2.047.ttf \
	fonts/keiland-arabic.ttf=userland/desktop/fonts/noto-sans-arabic/NotoSansArabic-Regular.ttf \
	fonts/keiland-hebrew.ttf=userland/desktop/fonts/noto-sans-hebrew/NotoSansHebrew-Regular.ttf \
	fonts/keiland-thai.ttf=userland/desktop/fonts/noto-sans-thai/NotoSansThai-Regular.ttf \
	fonts/keiland-hangul.ttf=userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf \
	fonts/keiland-symbols2.ttf=userland/desktop/fonts/noto-sans-symbols2/NotoSansSymbols2-Regular.ttf \
	fonts/keiland-symbols.ttf=userland/desktop/fonts/noto-sans-symbols/NotoSansSymbols-Regular.ttf \
	fonts/keiland-math.ttf=userland/desktop/fonts/noto-sans-math/NotoSansMath-Regular.ttf \
	fonts/keiland-latin.ttf=userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf \
	fonts/keiland-yi.ttf=userland/desktop/fonts/noto-sans-yi/NotoSansYi-Regular.ttf \
	fonts/keiland-devanagari.ttf=userland/desktop/fonts/noto-sans-devanagari/NotoSansDevanagari-Regular.ttf \
	fonts/keiland-bengali.ttf=userland/desktop/fonts/noto-sans-bengali/NotoSansBengali-Regular.ttf \
	fonts/keiland-kannada.ttf=userland/desktop/fonts/noto-sans-kannada/NotoSansKannada-Regular.ttf \
	fonts/keiland-canadian.ttf=userland/desktop/fonts/noto-sans-canadian-aboriginal/NotoSansCanadianAboriginal-Regular.ttf \
	fonts/keiland-tibetan.ttf=userland/desktop/fonts/noto-serif-tibetan/NotoSerifTibetan-Regular.ttf \
	fonts/keiland-armenian.ttf=userland/desktop/fonts/noto-sans-armenian/NotoSansArmenian-Regular.ttf \
	fonts/keiland-georgian.ttf=userland/desktop/fonts/noto-sans-georgian/NotoSansGeorgian-Regular.ttf \
	fonts/keiland-ethiopic.ttf=userland/desktop/fonts/noto-sans-ethiopic/NotoSansEthiopic-Regular.ttf \
	fonts/keiland-lao.ttf=userland/desktop/fonts/noto-sans-lao/NotoSansLao-Regular.ttf \
	fonts/keiland-thaana.ttf=userland/desktop/fonts/noto-sans-thaana/NotoSansThaana-Regular.ttf \
	fonts/keiland-cham.ttf=userland/desktop/fonts/noto-sans-cham/NotoSansCham-Regular.ttf \
	fonts/keiland-batak.ttf=userland/desktop/fonts/noto-sans-batak/NotoSansBatak-Regular.ttf \
	fonts/keiland-tai-viet.ttf=userland/desktop/fonts/noto-sans-tai-viet/NotoSansTaiViet-Regular.ttf \
	fonts/keiland-tai-le.ttf=userland/desktop/fonts/noto-sans-tai-le/NotoSansTaiLe-Regular.ttf \
	fonts/keiland-vai.ttf=userland/desktop/fonts/noto-sans-vai/NotoSansVai-Regular.ttf \
	fonts/keiland-linear-a.ttf=userland/desktop/fonts/noto-sans-linear-a/NotoSansLinearA-Regular.ttf \
	fonts/keiland-tagbanwa.ttf=userland/desktop/fonts/noto-sans-tagbanwa/NotoSansTagbanwa-Regular.ttf \
	fonts/keiland-lepcha.ttf=userland/desktop/fonts/noto-sans-lepcha/NotoSansLepcha-Regular.ttf \
	fonts/keiland-pahlavi.ttf=userland/desktop/fonts/noto-sans-inscriptional-pahlavi/NotoSansInscriptionalPahlavi-Regular.ttf \
	fonts/keiland-balinese.ttf=userland/desktop/fonts/noto-sans-balinese/NotoSansBalinese-Regular.ttf \
	fonts/keiland-egyptian.ttf=userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/NotoSansEgyptianHieroglyphs-Regular.ttf \
	fonts/keiland-tamil.ttf=userland/desktop/fonts/noto-sans-tamil/NotoSansTamil-Regular.ttf \
	fonts/keiland-telugu.ttf=userland/desktop/fonts/noto-sans-telugu/NotoSansTelugu-Regular.ttf \
	fonts/keiland-gujarati.ttf=userland/desktop/fonts/noto-sans-gujarati/NotoSansGujarati-Regular.ttf \
	fonts/keiland-gurmukhi.ttf=userland/desktop/fonts/noto-sans-gurmukhi/NotoSansGurmukhi-Regular.ttf \
	fonts/keiland-malayalam.ttf=userland/desktop/fonts/noto-sans-malayalam/NotoSansMalayalam-Regular.ttf \
	fonts/keiland-sinhala.ttf=userland/desktop/fonts/noto-sans-sinhala/NotoSansSinhala-Regular.ttf \
	fonts/keiland-oriya.ttf=userland/desktop/fonts/noto-sans-oriya/NotoSansOriya-Regular.ttf \
	browser/start.html=$(KEILAND_BROWSER_DIR)/data/start.html \
	browser/about.html=$(KEILAND_BROWSER_DIR)/data/about.html \
	browser/text.html=$(KEILAND_BROWSER_DIR)/data/text.html
MIKUSCAPE_SHARE_COPIES := $(foreach pair,$(MIKUSCAPE_SHARE),$(MIKUSCAPE_WIN32_DIST)/share/$(word 1,$(subst =, ,$(pair))))

HOST_CC ?= cc
MIKUSCAPE_ICON := $(MIKUSCAPE_WIN32_OBJ)/Mikuscape.ico
MAKE_ICO := $(MIKUSCAPE_WIN32_OBJ)/host/make-ico
MAKE_ICO_SOURCES = apps/browser/win32/tools/make-ico.c apps/browser/win32/tools/ico.c \
	userland/desktop/wayland/icons.c userland/desktop/picture/png-write.c $(LIBZ_SOURCES)

CA_CERTIFICATES_PACKAGE := userland/base/ca-certificates/Makefile
CA_CERTIFICATES_ARCHIVE := $(shell sed -n 's/^CA_CERTIFICATES_ARCHIVE := //p' $(CA_CERTIFICATES_PACKAGE))
CA_CERTIFICATES_URL := $(shell sed -n 's/^CA_CERTIFICATES_URL := //p' $(CA_CERTIFICATES_PACKAGE))
CA_CERTIFICATES_SHA256 := $(shell sed -n 's/^CA_CERTIFICATES_SHA256 := //p' $(CA_CERTIFICATES_PACKAGE))
ifeq ($(strip $(CA_CERTIFICATES_ARCHIVE)),)
$(error CA_CERTIFICATES_ARCHIVE is not defined in $(CA_CERTIFICATES_PACKAGE))
endif
CA_CERTIFICATES_FILE := $(MIKUSCAPE_WIN32_SOURCES)/$(CA_CERTIFICATES_ARCHIVE)

WIN32_TOOLCHAIN_ROOT := $(abspath $(dir $(shell command -v $(WIN32_CC) 2>/dev/null || echo $(WIN32_CC)))..)
WIN32_MINGW_LICENSES := $(WIN32_TOOLCHAIN_ROOT)/$(WIN32_TRIPLE)/share/mingw32
# The arm64 build (llvm-mingw's clang) compiles the H.264 decoder's NEON code with its <arm_neon.h>, whose permission
# notice goes with it.
MIKUSCAPE_LICENSES = \
	README.txt=apps/browser/win32/resources/licenses-README.txt \
	zedBSD-LICENSE.txt=LICENSE \
	Mahora-LICENSE.txt=userland/desktop/fonts/mahora/LICENSE.txt \
	JetBrainsMono-OFL.txt=userland/desktop/fonts/jetbrains-mono/LICENSE.txt \
	DroidSansFallback-LICENSE.txt=userland/desktop/fonts/droid-sans-fallback/LICENSE.txt \
	VL-Gothic-LICENSE.txt=userland/desktop/fonts/vl-gothic/LICENSE.txt \
	NotoColorEmoji-OFL.txt=userland/desktop/fonts/noto-color-emoji/LICENSE.txt \
	NotoSansArabic-OFL.txt=userland/desktop/fonts/noto-sans-arabic/LICENSE.txt \
	NotoSansHebrew-OFL.txt=userland/desktop/fonts/noto-sans-hebrew/LICENSE.txt \
	NotoSansThai-OFL.txt=userland/desktop/fonts/noto-sans-thai/LICENSE.txt \
	GothicA1-OFL.txt=userland/desktop/fonts/gothic-a1/LICENSE.txt \
	NotoSansSymbols2-OFL.txt=userland/desktop/fonts/noto-sans-symbols2/LICENSE.txt \
	NotoSansSymbols-OFL.txt=userland/desktop/fonts/noto-sans-symbols/LICENSE.txt \
	NotoSansMath-OFL.txt=userland/desktop/fonts/noto-sans-math/LICENSE.txt \
	NotoSans-OFL.txt=userland/desktop/fonts/noto-sans/LICENSE.txt \
	NotoSansYi-OFL.txt=userland/desktop/fonts/noto-sans-yi/LICENSE.txt \
	NotoSansDevanagari-OFL.txt=userland/desktop/fonts/noto-sans-devanagari/LICENSE.txt \
	NotoSansBengali-OFL.txt=userland/desktop/fonts/noto-sans-bengali/LICENSE.txt \
	NotoSansKannada-OFL.txt=userland/desktop/fonts/noto-sans-kannada/LICENSE.txt \
	NotoSansCanadianAboriginal-OFL.txt=userland/desktop/fonts/noto-sans-canadian-aboriginal/LICENSE.txt \
	NotoSerifTibetan-OFL.txt=userland/desktop/fonts/noto-serif-tibetan/LICENSE.txt \
	NotoSansArmenian-OFL.txt=userland/desktop/fonts/noto-sans-armenian/LICENSE.txt \
	NotoSansGeorgian-OFL.txt=userland/desktop/fonts/noto-sans-georgian/LICENSE.txt \
	NotoSansEthiopic-OFL.txt=userland/desktop/fonts/noto-sans-ethiopic/LICENSE.txt \
	NotoSansLao-OFL.txt=userland/desktop/fonts/noto-sans-lao/LICENSE.txt \
	NotoSansThaana-OFL.txt=userland/desktop/fonts/noto-sans-thaana/LICENSE.txt \
	NotoSansCham-OFL.txt=userland/desktop/fonts/noto-sans-cham/LICENSE.txt \
	NotoSansBatak-OFL.txt=userland/desktop/fonts/noto-sans-batak/LICENSE.txt \
	NotoSansTaiViet-OFL.txt=userland/desktop/fonts/noto-sans-tai-viet/LICENSE.txt \
	NotoSansTaiLe-OFL.txt=userland/desktop/fonts/noto-sans-tai-le/LICENSE.txt \
	NotoSansVai-OFL.txt=userland/desktop/fonts/noto-sans-vai/LICENSE.txt \
	NotoSansLinearA-OFL.txt=userland/desktop/fonts/noto-sans-linear-a/LICENSE.txt \
	NotoSansTagbanwa-OFL.txt=userland/desktop/fonts/noto-sans-tagbanwa/LICENSE.txt \
	NotoSansLepcha-OFL.txt=userland/desktop/fonts/noto-sans-lepcha/LICENSE.txt \
	NotoSansInscriptionalPahlavi-OFL.txt=userland/desktop/fonts/noto-sans-inscriptional-pahlavi/LICENSE.txt \
	NotoSansBalinese-OFL.txt=userland/desktop/fonts/noto-sans-balinese/LICENSE.txt \
	NotoSansEgyptianHieroglyphs-OFL.txt=userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/LICENSE.txt \
	NotoSansTamil-OFL.txt=userland/desktop/fonts/noto-sans-tamil/LICENSE.txt \
	NotoSansTelugu-OFL.txt=userland/desktop/fonts/noto-sans-telugu/LICENSE.txt \
	NotoSansGujarati-OFL.txt=userland/desktop/fonts/noto-sans-gujarati/LICENSE.txt \
	NotoSansGurmukhi-OFL.txt=userland/desktop/fonts/noto-sans-gurmukhi/LICENSE.txt \
	NotoSansMalayalam-OFL.txt=userland/desktop/fonts/noto-sans-malayalam/LICENSE.txt \
	NotoSansSinhala-OFL.txt=userland/desktop/fonts/noto-sans-sinhala/LICENSE.txt \
	NotoSansOriya-OFL.txt=userland/desktop/fonts/noto-sans-oriya/LICENSE.txt \
	WHATWG-entities.txt=userland/base/licenses/browser/WHATWG-entities \
	WHATWG-encoding.txt=userland/base/licenses/browser/WHATWG-encoding \
	W3C-MathML-Core.txt=userland/base/licenses/browser/W3C-MathML-Core \
	Unicode-License-V3.txt=userland/base/licenses/browser/Unicode-License-V3 \
	ca-certificates-MPL-2.0.txt=userland/base/ca-certificates/MPL-2.0.txt \
	Public-Suffix-List-MPL-2.0.txt=userland/base/licenses/browser/Public-Suffix-List-MPL-2.0 \
	RFC7932-BSD-2-Clause.txt=userland/desktop/libbrotli/RFC7932-BSD-2-Clause \
	RFC8878-BSD-2-Clause.txt=userland/base/libzstd/RFC8878-BSD-2-Clause \
	$(if $(filter aarch64,$(WIN32_ARCH)),arm_neon-LICENSE.txt=userland/desktop/libmedia/arm_neon-LICENSE)
MIKUSCAPE_LICENSE_COPIES := $(foreach pair,$(MIKUSCAPE_LICENSES),$(MIKUSCAPE_WIN32_DIST)/share/licenses/$(word 1,$(subst =, ,$(pair))))

# What an earlier build of the directory left in share/licenses that the list no longer has (dist removes it).
MIKUSCAPE_LICENSE_STRAYS = $(filter-out $(MIKUSCAPE_LICENSE_COPIES),$(wildcard $(MIKUSCAPE_WIN32_DIST)/share/licenses/*))

MIKUSCAPE_ZIP := $(MIKUSCAPE_WIN32_BUILD)/Mikuscape-$(MIKUSCAPE_VERSION)-$(WIN32_NAME).zip

WIN32_SOURCES_browser := $(LIBBROWSER_CORE_SOURCES) \
	$(filter-out $(LIBBROWSER_CORE_SOURCES),$(filter userland/desktop/libbrowser/%,$(MIKUSCAPE_WIN32_LAYER_SOURCES)))
WIN32_SOURCES_media := $(LIBMEDIA_CORE_SOURCES) $(filter userland/desktop/libmedia/%,$(MIKUSCAPE_WIN32_LAYER_SOURCES))
WIN32_SOURCES_keiland := $(LIBKEILAND_WIN32_COMMON_SOURCES) $(filter userland/desktop/libkeiland/% apps/libkeiland/%,$(MIKUSCAPE_WIN32_LAYER_SOURCES)) \
	$(LIBKEILAND_WIN32_CRT_SOURCES) $(LIBKEILAND_WIN32_OWN_SOURCES) $(LIBKEILAND_WIN32_STUB_SOURCES)
WIN32_TREE_LIBRARIES := browser-ui browser media keiland

include userland/desktop/libtruetype/sources.mk
include userland/desktop/libpng/sources.mk
include userland/desktop/libjpeg/sources.mk
include userland/desktop/libgif/sources.mk
include userland/desktop/libwebp/sources.mk
include userland/desktop/libwoff/sources.mk
include userland/desktop/libbrotli/sources.mk
include userland/base/libzstd/sources.mk
include userland/base/libz/sources.mk
WIN32_COMPAT_LIBRARIES := truetype png jpeg gif webp woff brotli zstd z
WIN32_SOURCES_truetype := $(LIBTRUETYPE_SOURCES)
WIN32_SOURCES_png := $(LIBPNG_SOURCES)
WIN32_SOURCES_jpeg := $(LIBJPEG_SOURCES)
WIN32_SOURCES_gif := $(LIBGIF_SOURCES)
WIN32_SOURCES_webp := $(LIBWEBP_SOURCES)
WIN32_SOURCES_woff := $(LIBWOFF_SOURCES)
WIN32_SOURCES_brotli := $(LIBBROTLI_SOURCES)
WIN32_SOURCES_zstd := $(LIBZSTD_SOURCES)
WIN32_SOURCES_z := $(LIBZ_SOURCES)
WIN32_COMPAT_SOURCES := $(foreach library,$(WIN32_COMPAT_LIBRARIES),$(WIN32_SOURCES_$(library)))
WIN32_COMPAT_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(WIN32_COMPAT_SOURCES))
WIN32_COMPAT_ARCHIVES := $(foreach library,$(WIN32_COMPAT_LIBRARIES),$(MIKUSCAPE_WIN32_OBJ)/lib$(library).a)
WIN32_TREE_ARCHIVES := $(foreach library,$(WIN32_TREE_LIBRARIES),$(MIKUSCAPE_WIN32_OBJ)/lib$(library).a)

include userland/base/libcrypto/sources.mk
include userland/base/libssl/sources.mk
WIN32_TLS_LIBRARIES := ssl crypto
WIN32_SOURCES_ssl := $(LIBSSL_SOURCES)
WIN32_SOURCES_crypto := $(LIBCRYPTO_SOURCES) $(LIBCRYPTO_WIN32_SOURCES)
WIN32_TLS_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(WIN32_SOURCES_ssl) $(WIN32_SOURCES_crypto))
WIN32_TLS_ARCHIVES := $(foreach library,$(WIN32_TLS_LIBRARIES),$(MIKUSCAPE_WIN32_OBJ)/lib$(library).a)

WIN32_PROGRAM_ARCHIVES := $(WIN32_TREE_ARCHIVES) $(WIN32_COMPAT_ARCHIVES) $(WIN32_TLS_ARCHIVES)

MIKUSCAPE_WIN32_TESTS := $(MIKUSCAPE_WIN32_BUILD)/tests
TEST_PROGRAM_OBJECTS := $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(TEST_PROGRAM_SOURCES))

# The compat headers (<zlib/zlib.h> and the others), copied from zedBSD's C library side.
WIN32_COMPAT_HEADERS := $(wildcard $(addprefix include/libc/,crypto/*.h ssl/*.h png/*.h zlib/*.h webp/*.h brotli/*.h zstd/*.h woff/*.h)) \
	include/libc/jpeglib.h include/libc/gif_lib.h
WIN32_COMPAT_HEADER_COPIES := $(patsubst include/libc/%,$(MIKUSCAPE_WIN32_OBJ)/include/%,$(WIN32_COMPAT_HEADERS))

# <uapi/gpu.h> and <vulkan/vulkan_zedbsd.h>, which libmedia's picture and Vulkan video code reads.
WIN32_UAPI_HEADERS := $(wildcard include/uapi/*.h)
WIN32_MEDIA_HEADER_COPIES := $(patsubst include/uapi/%,$(MIKUSCAPE_WIN32_OBJ)/include/uapi/%,$(WIN32_UAPI_HEADERS)) \
	$(MIKUSCAPE_WIN32_OBJ)/include/vulkan/vulkan_zedbsd.h

VULKAN_SDK_TAG := vulkan-sdk-1.4.309.0
VULKAN_HEADERS_TARBALL := $(MIKUSCAPE_WIN32_SOURCES)/Vulkan-Headers-$(VULKAN_SDK_TAG).tar.gz
VULKAN_HEADERS_URL := https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/$(VULKAN_SDK_TAG).tar.gz
VULKAN_HEADERS_SHA256 := 2bc1b4127950badc80212abf1edfa5c3b5032f3425edf37255863ba7592c1969
VULKAN_LOADER_TARBALL := $(MIKUSCAPE_WIN32_SOURCES)/Vulkan-Loader-$(VULKAN_SDK_TAG).tar.gz
VULKAN_LOADER_URL := https://github.com/KhronosGroup/Vulkan-Loader/archive/refs/tags/$(VULKAN_SDK_TAG).tar.gz
VULKAN_LOADER_SHA256 := ddfeca84a868899fbb2c7f28b7c8fd1006e34b2b13ce653a63bddfb65cbc8d13
WIN32_VULKAN_HEADERS := $(MIKUSCAPE_WIN32_OBJ)/include/vulkan/vulkan.h
WIN32_VULKAN_LIBRARY := $(MIKUSCAPE_WIN32_OBJ)/libvulkan-1.a

.PHONY: zip icon program dist keiland-objects all layers libbrowser-core libbrowser-script script-core jit-unwind-test libraries vulkan headers tls fetch flags clean test-program
all: layers libbrowser-core libraries vulkan $(MIKUSCAPE_WIN32_OBJ)/toolchain.txt program dist
program: $(MIKUSCAPE_PROGRAM) $(MIKUSCAPE_DEBUG)
dist: $(MIKUSCAPE_WIN32_DIST)/Mikuscape.exe $(MIKUSCAPE_SHARE_COPIES) $(MIKUSCAPE_LICENSE_COPIES) \
	$(MIKUSCAPE_WIN32_DIST)/share/certs/ca-certificates.pem
	$(if $(MIKUSCAPE_LICENSE_STRAYS),rm -f $(MIKUSCAPE_LICENSE_STRAYS))
zip: $(MIKUSCAPE_ZIP)
icon: $(MIKUSCAPE_ICON)

layers: $(MIKUSCAPE_WIN32_LAYER_OBJECTS)
libbrowser-core: $(LIBBROWSER_CORE_OBJECTS)
libraries: $(WIN32_PROGRAM_ARCHIVES)
vulkan: $(WIN32_VULKAN_HEADERS) $(WIN32_VULKAN_LIBRARY)
tls: $(WIN32_TLS_ARCHIVES)
headers: $(WIN32_VULKAN_HEADERS) $(WIN32_COMPAT_HEADER_COPIES) $(WIN32_MEDIA_HEADER_COPIES)
# libkeiland's objects but the stubs (what the stubs' generator reads).
keiland-objects: $(LIBKEILAND_WIN32_OBJECTS) $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(filter userland/desktop/libkeiland/% apps/libkeiland/%,$(MIKUSCAPE_WIN32_LAYER_SOURCES)))
libbrowser-script: $(LIBBROWSER_SCRIPT_ARCHIVE)
script-core: $(SCRIPT_CORE_PROGRAM)
jit-unwind-test: $(JIT_UNWIND_TEST_PROGRAM)
fetch: $(VULKAN_HEADERS_TARBALL) $(VULKAN_LOADER_TARBALL)

test-program:
	@if [ -z '$(TEST_PROGRAM)' ] || [ -z '$(TEST_PROGRAM_SOURCES)' ]; then echo 'test-program needs TEST_PROGRAM=<name> TEST_PROGRAM_SOURCES="<file>.c ..."'; exit 1; fi
	@$(MAKE) --no-print-directory -f $(firstword $(MAKEFILE_LIST)) $(MIKUSCAPE_WIN32_TESTS)/$(TEST_PROGRAM).exe

$(MIKUSCAPE_WIN32_OBJ)/%.o: %.c
	@mkdir -p $(dir $@)
	$(WIN32_CC) $(WIN32_CFLAGS) -c $< -o $@

$(LIBBROWSER_CORE_OBJECTS) $(BROWSER_UI_OBJECTS) $(MIKUSCAPE_OBJECTS): | $(WIN32_COMPAT_HEADER_COPIES) $(WIN32_VULKAN_HEADERS)
$(LIBMEDIA_CORE_OBJECTS): | $(WIN32_VULKAN_HEADERS) $(WIN32_MEDIA_HEADER_COPIES)
# Windows has no <sys/ioctl.h>, so the uapi headers use their own ioctl macros.
$(LIBMEDIA_CORE_OBJECTS): WIN32_CFLAGS += -DKERN_UAPI_NATIVE

$(WIN32_TLS_OBJECTS): | $(WIN32_COMPAT_HEADER_COPIES)

$(LIBKEILAND_WIN32_OBJECTS) $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(LIBKEILAND_WIN32_STUB_SOURCES)): | \
	$(WIN32_COMPAT_HEADER_COPIES) $(WIN32_VULKAN_HEADERS)
$(SCRIPT_CORE_OBJECTS): | $(WIN32_VULKAN_HEADERS)
# The test handles structured exceptions (__try), which clang takes with the Microsoft extensions and GCC does not.
$(JIT_UNWIND_TEST_OBJECTS): WIN32_CFLAGS += -fms-extensions

$(WIN32_COMPAT_OBJECTS): $(MIKUSCAPE_WIN32_OBJ)/%.o: %.c | $(WIN32_COMPAT_HEADER_COPIES)
	@mkdir -p $(dir $@)
	$(WIN32_CC) $(WIN32_COMPAT_CFLAGS) -c $< -o $@ 2> $@.log || { cat $@.log; exit 1; }

$(WIN32_COMPAT_HEADER_COPIES): $(MIKUSCAPE_WIN32_OBJ)/include/%: include/libc/%
	@mkdir -p $(dir $@)
	cp $< $@

$(MIKUSCAPE_WIN32_OBJ)/include/uapi/%.h: include/uapi/%.h
	@mkdir -p $(dir $@)
	cp $< $@

$(MIKUSCAPE_WIN32_OBJ)/include/vulkan/vulkan_zedbsd.h: include/libc/vulkan/vulkan_zedbsd.h | $(WIN32_VULKAN_HEADERS)
	@mkdir -p $(dir $@)
	cp $< $@

define WIN32_STATIC_LIBRARY
$(MIKUSCAPE_WIN32_OBJ)/lib$(1).a: $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(WIN32_SOURCES_$(1)))
	@mkdir -p $$(dir $$@)
	rm -f $$@.new
	$(WIN32_AR) qcs $$@.new $$^
	mv -f $$@.new $$@
endef
$(foreach library,$(WIN32_TREE_LIBRARIES) $(WIN32_COMPAT_LIBRARIES) $(WIN32_TLS_LIBRARIES) browser-script,$(eval $(call WIN32_STATIC_LIBRARY,$(library))))

define WIN32_PROGRAM
$(1): $(2) $(WIN32_PROGRAM_ARCHIVES) $(WIN32_VULKAN_LIBRARY)
	@mkdir -p $$(dir $$@)
	$(WIN32_CC) $(3) -o $$@.new $(2) $(WIN32_PROGRAM_ARCHIVES) $(WIN32_PROGRAM_LDFLAGS)
	mv -f $$@.new $$@
endef
ifneq ($(strip $(TEST_PROGRAM)),)
$(eval $(call WIN32_PROGRAM,$(MIKUSCAPE_WIN32_TESTS)/$(TEST_PROGRAM).exe,$(TEST_PROGRAM_OBJECTS),-mconsole $(TEST_PROGRAM_LDFLAGS)))
$(TEST_PROGRAM_OBJECTS): | $(WIN32_COMPAT_HEADER_COPIES) $(WIN32_VULKAN_HEADERS)
endif

# Mikuscape.exe (wWinMain: -municode).
$(eval $(call WIN32_PROGRAM,$(MIKUSCAPE_FULL),$(MIKUSCAPE_OBJECTS),-mwindows -municode))

# The split: the debug information to its own file, the .exe without it and with the link to that file
# (the symbol table stays, so a stack still has names without the .dbg).
$(MIKUSCAPE_PROGRAM): $(MIKUSCAPE_FULL)
	@mkdir -p $(dir $@)
	$(WIN32_OBJCOPY) --only-keep-debug $< $(MIKUSCAPE_DEBUG)
	$(WIN32_OBJCOPY) --strip-debug --add-gnu-debuglink=$(MIKUSCAPE_DEBUG) $< $@.new
	mv -f $@.new $@
$(MIKUSCAPE_DEBUG): $(MIKUSCAPE_PROGRAM) ;

# The resources, compiled with the version's numbers and the icon.
$(MIKUSCAPE_WIN32_OBJ)/apps/browser/win32/resources/Mikuscape.res.o: apps/browser/win32/resources/Mikuscape.rc \
	apps/browser/win32/resources/Mikuscape.manifest apps/browser/win32/version.mk $(MIKUSCAPE_ICON)
	@mkdir -p $(dir $@)
	$(WIN32_WINDRES) -I apps/browser/win32/resources -I $(MIKUSCAPE_WIN32_OBJ) \
		-DMIKUSCAPE_VERSION_MAJOR=$(word 1,$(MIKUSCAPE_VERSION_WORDS)) \
		-DMIKUSCAPE_VERSION_MINOR=$(word 2,$(MIKUSCAPE_VERSION_WORDS)) \
		-DMIKUSCAPE_VERSION_PATCH=$(word 3,$(MIKUSCAPE_VERSION_WORDS)) \
		'-DMIKUSCAPE_VERSION_TEXT=\"$(MIKUSCAPE_VERSION)\"' -i $< -o $@

# The directory a user runs the program from.
$(MIKUSCAPE_WIN32_DIST)/Mikuscape.exe: $(MIKUSCAPE_PROGRAM)
	@mkdir -p $(dir $@)
	cp $< $@
define WIN32_SHARE_COPY
$(MIKUSCAPE_WIN32_DIST)/share/$(word 1,$(subst =, ,$(1))): $(word 2,$(subst =, ,$(1)))
	@mkdir -p $$(dir $$@)
	cp $$< $$@
endef
$(foreach pair,$(MIKUSCAPE_SHARE),$(eval $(call WIN32_SHARE_COPY,$(pair))))
define WIN32_LICENSE_COPY
$(MIKUSCAPE_WIN32_DIST)/share/licenses/$(word 1,$(subst =, ,$(1))): $(word 2,$(subst =, ,$(1)))
	@mkdir -p $$(dir $$@)
	cp $$< $$@
endef
$(foreach pair,$(MIKUSCAPE_LICENSES),$(eval $(call WIN32_LICENSE_COPY,$(pair))))
$(MIKUSCAPE_WIN32_DIST)/share/certs/ca-certificates.pem: $(CA_CERTIFICATES_FILE)
	@mkdir -p $(dir $@)
	cp $< $@

# The roots' file: the shared downloads' copy when it is there (read only), else fetched; checked either way.
$(CA_CERTIFICATES_FILE):
	@mkdir -p $(dir $@)
	@if [ -f build/distfiles/$(CA_CERTIFICATES_ARCHIVE) ]; then cp build/distfiles/$(CA_CERTIFICATES_ARCHIVE) $@.part; \
	else curl -fsSL --retry 3 -o $@.part '$(CA_CERTIFICATES_URL)'; fi
	@echo '$(CA_CERTIFICATES_SHA256)  $@.part' | sha256sum -c --quiet - || { echo '$@: the SHA-256 is not $(CA_CERTIFICATES_SHA256)'; exit 1; }
	mv -f $@.part $@

# The icon's host tool and the icon.  The host tool includes the compat zlib header (the Windows build's copy).
$(MAKE_ICO): $(MAKE_ICO_SOURCES) | $(WIN32_COMPAT_HEADER_COPIES)
	@mkdir -p $(dir $@)
	$(HOST_CC) -std=gnu11 -O2 -Wall -Wextra -Werror -I. -I$(MIKUSCAPE_WIN32_OBJ)/include -Iuserland/base/libz \
		-o $@ $(MAKE_ICO_SOURCES) -lm
$(MIKUSCAPE_ICON): $(MAKE_ICO)
	@mkdir -p $(dir $@)
	$(MAKE_ICO) $@.new
	mv -f $@.new $@

# The zip of the directory (made afresh whenever a file of it is newer).
$(MIKUSCAPE_ZIP): dist apps/browser/win32/tools/make-zip.py
	$(WIN32_PYTHON) -I apps/browser/win32/tools/make-zip.py $(MIKUSCAPE_WIN32_DIST) $@

# script-core.exe: the script core's library alone, with the system's libraries, no thread library (the
# core's Windows layer starts no thread) and no Vulkan.
$(SCRIPT_CORE_PROGRAM): $(SCRIPT_CORE_OBJECTS) $(LIBBROWSER_SCRIPT_ARCHIVE)
	@mkdir -p $(dir $@)
	$(WIN32_CC) -mconsole -o $@.new $(SCRIPT_CORE_OBJECTS) $(LIBBROWSER_SCRIPT_ARCHIVE) -static $(WIN32_STACK_LDFLAGS) $(WIN32_SYSTEM_LDFLAGS)
	mv -f $@.new $@

# jit-unwind-test.exe: the same library with the test of the system's unwinding through machine code (x86_64, clang).
$(JIT_UNWIND_TEST_PROGRAM): $(JIT_UNWIND_TEST_OBJECTS) $(LIBBROWSER_SCRIPT_ARCHIVE)
	@mkdir -p $(dir $@)
	$(WIN32_CC) -mconsole -o $@.new $(JIT_UNWIND_TEST_OBJECTS) $(LIBBROWSER_SCRIPT_ARCHIVE) -static $(WIN32_STACK_LDFLAGS) $(WIN32_SYSTEM_LDFLAGS)
	mv -f $@.new $@

# A tarball, fetched once and checked against its SHA-256.
define WIN32_FETCH
$(1):
	@mkdir -p $$(dir $$@)
	curl -fsSL --retry 3 -o $$@.part '$(2)'
	@echo '$(3)  $$@.part' | sha256sum -c --quiet - || { echo '$$@: the SHA-256 is not $(3)'; exit 1; }
	mv -f $$@.part $$@
endef
$(eval $(call WIN32_FETCH,$(VULKAN_HEADERS_TARBALL),$(VULKAN_HEADERS_URL),$(VULKAN_HEADERS_SHA256)))
$(eval $(call WIN32_FETCH,$(VULKAN_LOADER_TARBALL),$(VULKAN_LOADER_URL),$(VULKAN_LOADER_SHA256)))

# include/vulkan and include/vk_video of the headers' tarball.
$(WIN32_VULKAN_HEADERS): $(VULKAN_HEADERS_TARBALL)
	@mkdir -p $(MIKUSCAPE_WIN32_OBJ)/vulkan-headers $(MIKUSCAPE_WIN32_OBJ)/include
	tar -xzmf $< -C $(MIKUSCAPE_WIN32_OBJ)/vulkan-headers --strip-components=1 Vulkan-Headers-$(VULKAN_SDK_TAG)/include
	cp -R $(MIKUSCAPE_WIN32_OBJ)/vulkan-headers/include/vulkan $(MIKUSCAPE_WIN32_OBJ)/vulkan-headers/include/vk_video \
		$(MIKUSCAPE_WIN32_OBJ)/include/
	touch $@

# The loader's import library, from the export list in its tarball (loader/vulkan-1.def).
$(MIKUSCAPE_WIN32_OBJ)/vulkan-1.def: $(VULKAN_LOADER_TARBALL)
	@mkdir -p $(MIKUSCAPE_WIN32_OBJ)/vulkan-loader
	tar -xzmf $< -C $(MIKUSCAPE_WIN32_OBJ)/vulkan-loader --strip-components=2 Vulkan-Loader-$(VULKAN_SDK_TAG)/loader/vulkan-1.def
	cp $(MIKUSCAPE_WIN32_OBJ)/vulkan-loader/vulkan-1.def $@

$(WIN32_VULKAN_LIBRARY): $(MIKUSCAPE_WIN32_OBJ)/vulkan-1.def
	$(WIN32_DLLTOOL) -m $(WIN32_DLLTOOL_MACHINE) -d $< -D vulkan-1.dll -l $@

# What compiled this build, for the record of a test, and how many warnings libtruetype and the compat
# libraries have with it.
$(MIKUSCAPE_WIN32_OBJ)/toolchain.txt: $(WIN32_COMPAT_OBJECTS) FORCE
	@mkdir -p $(dir $@)
	@{ echo "arch: $(WIN32_ARCH)"; echo "compiler: $(WIN32_CC)"; $(WIN32_CC) --version | head -1; \
		echo "compat and libtruetype warnings: $$(cat $(addsuffix .log,$(WIN32_COMPAT_OBJECTS)) | grep -c ': warning: ')"; } > $@.new
	@if cmp -s $@.new $@; then rm -f $@.new; else mv $@.new $@; fi

# The flags a program or a test outside this file builds with, one NAME=value a line.
flags:
	@echo 'WIN32_CC=$(WIN32_CC)'
	@echo 'WIN32_TOOL_PREFIX=$(WIN32_TOOL_PREFIX)'
	@echo 'WIN32_CFLAGS=$(WIN32_CFLAGS)'
	@echo 'WIN32_VULKAN_LDFLAGS=$(WIN32_VULKAN_LDFLAGS)'
	@echo 'WIN32_PROGRAM_LDFLAGS=$(WIN32_PROGRAM_LDFLAGS)'
	@echo 'WIN32_PROGRAM_ARCHIVES=$(WIN32_PROGRAM_ARCHIVES)'
	@echo 'LIBBROWSER_CORE_OBJECTS=$(LIBBROWSER_CORE_OBJECTS)'
	@echo 'LIBKEILAND_WIN32_COMMON_SOURCES=$(LIBKEILAND_WIN32_COMMON_SOURCES)'
	@echo 'LIBKEILAND_WIN32_OBJECTS=$(LIBKEILAND_WIN32_OBJECTS) $(patsubst %.c,$(MIKUSCAPE_WIN32_OBJ)/%.o,$(filter userland/desktop/libkeiland/% apps/libkeiland/%,$(MIKUSCAPE_WIN32_LAYER_SOURCES)))'

# Removes this build's output only; refuses an output directory that is empty, the root or build itself.
clean:
	@case "$(MIKUSCAPE_WIN32_BUILD)" in ""|/|.|build|build/|./build) echo "refusing to clean '$(MIKUSCAPE_WIN32_BUILD)'"; exit 1;; esac
	rm -rf -- "$(MIKUSCAPE_WIN32_BUILD)"

.PHONY: FORCE
FORCE:

# What says the version and the commit is compiled again when they change (here, after the default goal).
$(MIKUSCAPE_VERSION_OBJECTS): apps/browser/win32/version.mk
$(MIKUSCAPE_ABOUT_OBJECT): $(MIKUSCAPE_WIN32_OBJ)/build-commit

# The commit last built, replaced only when it changes.
$(MIKUSCAPE_WIN32_OBJ)/build-commit: FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(MIKUSCAPE_COMMIT)' > $@.new
	@if cmp -s $@.new $@; then rm -f $@.new; else mv $@.new $@; fi

# The heap the engine's objects were built with (LIBBROWSER_HEAP): all of them are built again for the other one, for their structures differ.
$(LIBBROWSER_CORE_OBJECTS) $(JIT_UNWIND_TEST_OBJECTS): $(MIKUSCAPE_WIN32_OBJ)/engine-heap
$(MIKUSCAPE_WIN32_OBJ)/engine-heap: FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(if $(filter old,$(LIBBROWSER_HEAP)),old,new)' > $@.new
	@if cmp -s $@.new $@; then rm -f $@.new; else mv $@.new $@; fi

-include $(MIKUSCAPE_WIN32_LAYER_OBJECTS:.o=.d) $(LIBBROWSER_CORE_OBJECTS:.o=.d) $(LIBMEDIA_CORE_OBJECTS:.o=.d) \
	$(LIBKEILAND_WIN32_OBJECTS:.o=.d) $(BROWSER_UI_OBJECTS:.o=.d) $(MIKUSCAPE_OBJECTS:.o=.d) \
	$(WIN32_COMPAT_OBJECTS:.o=.d) $(WIN32_TLS_OBJECTS:.o=.d) \
	$(TEST_PROGRAM_OBJECTS:.o=.d) $(SCRIPT_CORE_OBJECTS:.o=.d) $(JIT_UNWIND_TEST_OBJECTS:.o=.d)

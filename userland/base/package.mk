# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The standalone package interface of the userland.
#
# A package's Makefile declares what it builds and includes this file:
#
#   PROG := cat                         one program
#   SRCS := main.c
#   include ../package.mk
#
#   PROGS := ssh sshd                   several programs; each one's
#   ssh_SRCS := ...                     variables carry its name
#   sshd_SRCS := ...
#   include ../package.mk
#
#   SHLIB := libz                a shared library (SO_NAME names
#   LIB := curses                       the file), a static library
#
# The other variables of a declaration are CLASS, REQUIRE, MODE, DATA,
# HEADERS and INSTALL_DIR (name_CLASS and so on under PROGS).  SRCS are
# relative to the package's directory.
#
# INSTALL_DIR is where a program goes: bin (the default) and sbin hold what
# the boot and a rescue shell need, usr/bin and usr/sbin everything else,
# usr/libexec what other programs start.  For a shared library it is lib (the
# default: /lib, which the programs of /bin and /sbin need) or usr/lib.
#
# The older USERLAND_PACKAGE call with its fifteen arguments makes the same
# rules, so that the packages move to the declarations one at a time.
#
# Each source is compiled to its own object, which follows its headers
# (-MMD -MP) and the compile flags (a stamp), and only what changed is
# compiled again.  What is linked follows its objects, its link flags and the
# start file and libraries it is linked with.  V=1 shows every command.
#
# What a package makes for the root goes in the build directory, and the
# package's record (root-files) lists it.  The root takes what the records of
# its packages list and nothing else, so a file an earlier build left in the
# build directory stays out of it.  The declarations fill the record in.  A
# Makefile that makes a file of the root with a rule of its own must add the
# file to STANDALONE_ROOT_FILES itself, as PATH:MODE:SOURCE with the source
# relative to the build directory:
#
#   STANDALONE_ROOT_FILES += /usr/lib/name/table:0644:usr/lib/name/table
#
# Nothing notices a file that is made and not added: the build succeeds, and
# the root does not have the file.
#

# The top-level build reads a package's Makefile from the repository root
# and sets TOPLEVEL_BUILD.  A make that hands its whole environment down
# hands that variable to the packages' own makes as well, which run in the
# packages' directories: there it does not hold.
ifneq ($(CURDIR),$(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../..))
override TOPLEVEL_BUILD :=
endif

# The package's own make only: the top-level build reads none of this.
ifndef TOPLEVEL_BUILD

.DEFAULT_GOAL := all

################################################
# Output
################################################

# V=1 shows every command; otherwise each step writes one short line.
ifeq ($(V),1)
Q :=
standalone_log =
else
Q := @
standalone_log = @printf '  %-7s %s\n' '$(1)' '$(2)'
endif

################################################
# Environment
################################################

BASE_PACKAGE_MK := $(lastword $(MAKEFILE_LIST))
REPO_ROOT := $(abspath $(dir $(BASE_PACKAGE_MK))/../..)
ZEDBSD_REPO_ROOT := $(REPO_ROOT)
PREFIX ?= /usr/local
DESTDIR ?=
INSTALL ?= install
STANDALONE_CONFIG ?= $(REPO_ROOT)/config.mk
comma := ,
standalone_nothing :=
standalone_space := $(standalone_nothing) $(standalone_nothing)

# make's own default compiler is not the target's: the tree's clang takes its place.
ifeq ($(origin CC),default)
CC := $(REPO_ROOT)/build/llvm/bin/clang
endif

# A caller that passed an empty CC gets the tree's clang too.
ifeq ($(strip $(CC)),)
CC := $(REPO_ROOT)/build/llvm/bin/clang
endif

# make's own default nm is not the target's: the tree's llvm-nm takes its place.
ifeq ($(origin NM),default)
NM := $(REPO_ROOT)/build/llvm/bin/llvm-nm
endif

# A caller that passed an empty NM gets the tree's llvm-nm too.
ifeq ($(strip $(NM)),)
NM := $(REPO_ROOT)/build/llvm/bin/llvm-nm
endif

AR ?= $(REPO_ROOT)/build/llvm/bin/llvm-ar

# A caller that names no objcopy gets the tree's llvm-objcopy.
ifeq ($(strip $(OBJCOPY)),)
OBJCOPY := $(REPO_ROOT)/build/llvm/bin/llvm-objcopy
endif

# Acquisition and patch preparation must also work in a freshly cloned source
# tree, before menuconfig has produced config.mk.  Compilation and installation
# retain the existing configured-target requirement: a make without goals
# builds and needs the configuration, a make that only downloads or patches
# goes on without one, and any other goal needs it.
ifeq ($(strip $(MAKECMDGOALS)),)
include $(STANDALONE_CONFIG)
else ifeq ($(strip $(filter-out download patch,$(MAKECMDGOALS))),)
-include $(STANDALONE_CONFIG)
else
include $(STANDALONE_CONFIG)
endif

# A configuration file that names no architecture (the empty one a build
# with the platform's defaults alone passes) leaves it to the platform's
# defaults, the same value the top-level build reads.
ifeq ($(strip $(ARCHITECTURE)),)
ifneq ($(strip $(PLATFORM)),)
ARCHITECTURE := $(strip $(shell sed -n 's/^override ARCHITECTURE *:= *//p' \
	'$(REPO_ROOT)/mk/platform-$(PLATFORM)/defaults.mk' 2>/dev/null))
endif
endif

USERLAND_PACKAGE_LIFECYCLE := 1
include $(dir $(BASE_PACKAGE_MK))../download.mk

################################################
# Platform
################################################

STANDALONE_PLATFORM_DIR = $(strip \
	$(if $(filter sun4u,$(PLATFORM)),sparcv9,\
	$(PLATFORM)))
STANDALONE_TARGET_TRIPLE = $(strip \
	$(if $(filter rpi4 rpi5 arm64,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),aarch64-unknown-zedbsd,\
	$(if $(filter vf2 mp1 riscv64,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),riscv64-unknown-zedbsd,\
	$(if $(filter i386 pc9821 pc9801ns,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),i386-unknown-zedbsd,\
	$(if $(filter sun4u sparcv9,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),sparc64-unknown-zedbsd,\
	$(if $(filter macppc32 ppc32,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),powerpc-unknown-zedbsd,\
	$(if $(filter macppc64 ppc64,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),powerpc64-unknown-zedbsd,\
	x86_64-unknown-zedbsd)))))))
STANDALONE_ARCH_CFLAGS = $(strip \
	$(if $(filter rpi4 rpi5 arm64,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),-march=armv8-a -mno-outline-atomics -DHAL_ARCH_ARM64 -DKERN_USER_ABI_AARCH64 -DKERN_USER_ABI_LP64,\
	$(if $(filter mp1,$(PLATFORM)),-march=rv64g -mabi=lp64d -mno-relax -ffp-contract=off -DHAL_ARCH_RISCV64 -DKERN_USER_ABI_RISCV64 -DKERN_USER_ABI_LP64,\
	$(if $(filter vf2 riscv64,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),-march=rv64gc -mabi=lp64d -mno-relax -DHAL_ARCH_RISCV64 -DKERN_USER_ABI_RISCV64 -DKERN_USER_ABI_LP64,\
	$(if $(filter i386 pc9801ns,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),-m32 -march=i386 -msoft-float -DHAL_ARCH_I386 -DKERN_USER_ABI_ILP32,\
	$(if $(filter pc9821,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),-m32 -march=i486 -DHAL_ARCH_I386 -DKERN_USER_ABI_ILP32,\
	$(if $(filter macppc32 ppc32,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),-mcpu=ppc -DHAL_ARCH_PPC32 -DKERN_USER_ABI_PPC32,\
	$(if $(filter macppc64 ppc64,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),-mcpu=970 -mno-altivec -DHAL_ARCH_PPC64 -DKERN_USER_ABI_PPC64 -DKERN_USER_ABI_LP64,\
	-m64 -march=x86-64 -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64))))))))

# The optimization of the packages' code: size first on the platforms whose
# machines are slow and short of memory, speed first elsewhere.
STANDALONE_OPT_CFLAGS = $(strip \
	$(if $(filter pc9801ns,$(PLATFORM) $(STANDALONE_PLATFORM_DIR)),-Os,\
	-O2))

# Where the platform's build puts what the packages make: the top-level
# build's directory (BUILD), or build/PLATFORM for a package made on its own.
STANDALONE_BUILD_DIR = $(if $(BUILD),$(abspath $(BUILD)),$(REPO_ROOT)/build/$(STANDALONE_PLATFORM_DIR))
STANDALONE_SYSROOT = $(STANDALONE_BUILD_DIR)/sysroot
STANDALONE_DYNAMIC_DIR = $(STANDALONE_BUILD_DIR)/dynamic
STANDALONE_LIB_DIR = $(STANDALONE_BUILD_DIR)/lib

# Where install puts a program (INSTALL_DIR under PREFIX, or at the root when PREFIX is /).
standalone_bindir = $(strip $(if $(filter /,$(PREFIX)),\
	/$(1),$(patsubst %/,%,$(PREFIX))/$(1)))
STANDALONE_INSTALL_LIBDIR = $(if $(filter /,$(PREFIX)),/lib,$(patsubst %/,%,$(PREFIX))/lib)
# Where install puts a shared library: usr/lib when INSTALL_DIR says so, otherwise the libraries' directory.
standalone_libdir = $(if $(filter usr/lib,$(1)),$(call standalone_bindir,usr/lib),$(STANDALONE_INSTALL_LIBDIR))
STANDALONE_INSTALL_INCLUDEDIR = $(if $(filter /,$(PREFIX)),/include,$(patsubst %/,%,$(PREFIX))/include)
STANDALONE_TERMINFO_DIR = $(strip $(if $(filter /,$(PREFIX)),\
	/share/terminfo,$(patsubst %/,%,$(PREFIX))/share/terminfo))

################################################
# Compile and link flags
################################################

# Whether the programs are linked statically (the configuration's
# CONFIG_USERLAND_STATIC, which the top-level build passes).
STANDALONE_STATIC ?= n

# The packages whose programs are made into one program, the single
# program of userland/base/crunch (the configuration's
# CONFIG_USERLAND_SINGLEBINARY, which the top-level build passes), and
# whether this package is one of them.
STANDALONE_SINGLEBINARY ?=
STANDALONE_SINGLE_PACKAGE := $(if $(filter $(notdir $(CURDIR)),$(STANDALONE_SINGLEBINARY)),y,n)

# The programs of this package that go into the single program, which the declarations collect.
STANDALONE_SINGLE_PROGRAMS :=

# The files this package puts in the root (PATH:MODE:SOURCE), and the packages
# that make the libraries it requires, which the declarations collect.
STANDALONE_ROOT_FILES :=
STANDALONE_ROOT_NEEDS :=

# The files the package is made from, and the header lists of its objects,
# which the declarations collect for the record of its inputs.  A Makefile
# whose own rule reads a file outside its directory, or one more than three
# directories below it, adds the file to STANDALONE_INPUTS (as a path from
# the top of the tree, or an absolute one).
STANDALONE_INPUTS :=
STANDALONE_HEADER_LISTS :=

#
# Whether a program goes into the single program: (1) type, (2) mode.  A
# program of a package named there goes in when it runs with its caller's
# rights (0755): the single program's file has one mode for all of its
# commands, so a set-user-ID program stays a program of its own.
#
standalone_in_single = $(if $(filter program,$(1)),$(if $(filter y,$(STANDALONE_SINGLE_PACKAGE)),$(if $(filter 0755,$(2)),y)))

# The name a program's main takes in the single program.
standalone_single_entry = crunch_main_$(subst -,_,$(subst .,_,$(1)))

#
# A program in the single program is compiled with a section for each
# function and datum, so that the link keeps only what is reached and
# folds the copies of the sources several programs compile (the shared
# command and pager code, the ssh modules) into one.
#
STANDALONE_SINGLE_CFLAGS = -ffunction-sections -fdata-sections

# A program: freestanding, against the sysroot; position-independent
# unless it is linked statically.
STANDALONE_PROGRAM_CFLAGS = \
	--target=$(STANDALONE_TARGET_TRIPLE) --sysroot="$(STANDALONE_SYSROOT)" \
	$(STANDALONE_ARCH_CFLAGS) \
	-nostdinc -isystem "$(STANDALONE_SYSROOT)/usr/include" \
	-I"$(REPO_ROOT)/include" -I"$(REPO_ROOT)/src" -I"$(REPO_ROOT)" -I. \
	-ffreestanding -fno-stack-protector $(STANDALONE_OPT_CFLAGS) \
	-Wall -Wextra -Werror

# A statically linked program: position-dependent, started by crt0.o, and
# linked with the C library's archives; no run-time loader.
STANDALONE_STATIC_PROGRAM_PIC = -fno-pic -fno-pie
STANDALONE_STATIC_PROGRAM_LDFLAGS = \
	--target=$(STANDALONE_TARGET_TRIPLE) --sysroot="$(STANDALONE_SYSROOT)" \
	$(STANDALONE_ARCH_CFLAGS) \
	-nostdlib -static -Wl,--gc-sections \
	-Wl,-z,separate-code,-z,stack-size=0x100000
STANDALONE_STATIC_PROGRAM_CRT = $(STANDALONE_SYSROOT)/usr/lib/crt0.o
# The compiler runtime archive: the platform's own.
STANDALONE_BUILTINS_LIB = libzedbsd-builtins.a
STANDALONE_STATIC_PROGRAM_LIBS = \
	-L"$(STANDALONE_LIB_DIR)" -L"$(STANDALONE_SYSROOT)/usr/lib" -Wl,--start-group \
	-l:libm.a -l:libc.a -l:libzedbsd-compiler-rt.a -l:$(STANDALONE_BUILTINS_LIB) \
	-Wl,--end-group

# A dynamically linked program: a PIE that loads /lib/libc.so through /lib/ld.so.
STANDALONE_DYNAMIC_PROGRAM_PIC = -fPIC
STANDALONE_DYNAMIC_PROGRAM_LDFLAGS = \
	--target=$(STANDALONE_TARGET_TRIPLE) --sysroot="$(STANDALONE_SYSROOT)" \
	$(STANDALONE_ARCH_CFLAGS) \
	-nostdlib -pie -Wl,--no-relax -Wl,--gc-sections \
	-Wl,--hash-style=gnu,-z,now,-z,relro,-z,separate-code \
	-Wl,-z,stack-size=0x100000,--allow-shlib-undefined \
	-Wl,--dynamic-linker=/lib/ld.so
STANDALONE_DYNAMIC_PROGRAM_CRT = $(STANDALONE_SYSROOT)/usr/lib/crt1.o
STANDALONE_DYNAMIC_PROGRAM_LIBS = -l:libc.so

#
# The files those links take besides the package's own objects and the
# libraries it requires, each found where the link finds it.  An output is
# made again when one of them is newer.  The rules name only the files that
# are there: one that is missing is the link's own error.
#
STANDALONE_STATIC_PROGRAM_INPUTS = $(STANDALONE_STATIC_PROGRAM_CRT) $(addprefix $(STANDALONE_SYSROOT)/usr/lib/,\
	libm.a libc.a libzedbsd-compiler-rt.a $(STANDALONE_BUILTINS_LIB))
STANDALONE_DYNAMIC_PROGRAM_INPUTS = $(STANDALONE_DYNAMIC_PROGRAM_CRT) $(STANDALONE_DYNAMIC_DIR)/libc.so

# A shared library's objects.
STANDALONE_SHLIB_CFLAGS = \
	--target=$(STANDALONE_TARGET_TRIPLE) --sysroot="$(STANDALONE_SYSROOT)" \
	$(STANDALONE_ARCH_CFLAGS) \
	-fPIC \
	-nostdinc -isystem "$(STANDALONE_SYSROOT)/usr/include" \
	-I"$(REPO_ROOT)/include" -I"$(REPO_ROOT)/src" -I"$(REPO_ROOT)" -I. \
	$(STANDALONE_OPT_CFLAGS) -Wall -Wextra -Werror

# A shared library's link.
STANDALONE_SHLIB_LDFLAGS = \
	--target=$(STANDALONE_TARGET_TRIPLE) --sysroot="$(STANDALONE_SYSROOT)" \
	$(STANDALONE_ARCH_CFLAGS) \
	-fPIC -shared \
	-Wl,--hash-style=both -Bsymbolic-functions \
	-Wl,-z,now,-z,relro,-z,separate-code,-z,stack-size=0x100000

#
# A static library's objects take the caller's flags (the top-level build's).
# Its -Iinclude and -Isrc name the tree's directories, but the package is
# compiled in its own directory, so they are taken from the top of the tree
# instead (-I. stays the package's directory, as for the other types).
#
standalone_caller_cppflags = $(patsubst -Iinclude,-I"$(REPO_ROOT)/include",$(patsubst -Isrc,-I"$(REPO_ROOT)/src",$(CPPFLAGS)))
STANDALONE_LIB_CFLAGS = \
	$(standalone_caller_cppflags) $(CFLAGS) -std=c11 -D_DEFAULT_SOURCE $(STANDALONE_OPT_CFLAGS) -Wall -Wextra -Werror \
	-I"$(REPO_ROOT)"

################################################
# Package-specific additions
################################################

#
# These belong in the packages' own declarations and move there as the
# packages are converted: the shared sources of the basic and network
# programs, the line editor, and the shared library names that differ from
# their packages' directories.
#

# The files among the arguments that exist, as paths from the top of the tree.
standalone_existing = $(patsubst $(REPO_ROOT)/%,%,$(wildcard $(addprefix $(REPO_ROOT)/,$(1))))

# A program's extra sources: (1) name, (2) class, (3) requirements.
standalone_extra_sources = $(strip \
	$(if $(filter basic,$(2)),$(call standalone_existing,userland/base/common/command.c userland/base/common/pager.c)) \
	$(if $(filter network,$(2)),$(if $(call standalone_existing,userland/base/net/netutil.c),userland/base/net/netutil.c userland/base/net/dhcp.c)) \
	$(if $(or $(filter sh,$(1)),$(filter base/libedit,$(3))),$(call standalone_existing,userland/base/libedit/readline.c)))

# A program's extra compile flags: (1) name, (3) requirements.
standalone_extra_cflags = $(if $(or $(filter sh,$(1)),$(filter base/libedit,$(3))),-I$(REPO_ROOT)/userland/base/libedit)

# The shared library a requirement links, or nothing.
standalone_required_so = $(strip \
	$(if $(filter base/libedit,$(1)),,\
	$(if $(filter desktop/xserver,$(1)),libGLX.so,\
	$(if $(findstring lib,$(1)),\
	$(if $(filter desktop/libwayland desktop/libwayland-client,$(1)),libwayland-client.so,\
	$(if $(filter desktop/libegl,$(1)),libEGL.so,\
	$(if $(filter desktop/libglesv2,$(1)),libGLESv2.so,\
	$(if $(filter desktop/libGL,$(1)),libGL.so,\
	$(if $(filter desktop/libopencl,$(1)),libOpenCL.so,\
	$(notdir $(1)).so)))))))))

# The package directory that makes a requirement's shared library.
standalone_required_dir = $(if $(filter desktop/xserver,$(1)),desktop/xserver/libGLX,$(1))

# The required shared libraries whose packages are in the tree: (1) requirements.
standalone_makeable_so = $(strip $(foreach req,$(1),$(if $(call standalone_required_so,$(req)),\
	$(if $(wildcard $(REPO_ROOT)/userland/$(call standalone_required_dir,$(req))/Makefile),\
	$(call standalone_required_so,$(req))))))

#
# A required shared library missing from the build, or without the record
# of its package, which the root needs, is made by its package, once per
# make: (1) library, (2) package directory.  The top-level build
# normally made it first (mk/userland.mk orders the packages); this rule
# covers a package made on its own.  The libraries are made one after
# another (each waits for the one before, order-only): a library's own
# make also makes the libraries it requires, so two at once would make
# the same library in the same BUILD at the same time.  A requirement
# whose library is still missing at the link is left out of it, as before.
#
STANDALONE_REQUIRED_LAST :=
define STANDALONE_REQUIRED_RULE
# The first program that requires the library defines its rule.
ifndef STANDALONE_REQUIRED_RULE_$(1)
STANDALONE_REQUIRED_RULE_$(1) := 1
$$(STANDALONE_DYNAMIC_DIR)/$(1): | $$(STANDALONE_REQUIRED_LAST)
	$$(call standalone_log,MAKE,userland/$(2))
	$$(Q)$$(MAKE) -C "$$(REPO_ROOT)/userland/$(2)"
# The library is there and the record of its package is not.
ifeq ($$(wildcard $$(STANDALONE_BUILD_DIR)/packages/$(notdir $(2))/root-files),)
$$(STANDALONE_DYNAMIC_DIR)/$(1): FORCE
endif
STANDALONE_REQUIRED_LAST := $$(STANDALONE_DYNAMIC_DIR)/$(1)
endif

endef

# The link options of the required libraries that exist (a command for the recipe's shell).
standalone_required_libs = $$$$(for so in $(1); do test -f "$(STANDALONE_DYNAMIC_DIR)/$$$$so" && printf ' -l:%s' "$$$$so"; done)

# The same for a statically linked program: the libraries' archives.
standalone_required_archives = $$$$(for so in $(1); do a=$$$${so%.so}.a; test -f "$(STANDALONE_LIB_DIR)/$$$$a" && printf ' -l:%s' "$$$$a"; done)

# The required libraries of a program: archives when it is linked statically.
ifeq ($(STANDALONE_STATIC),y)
standalone_program_required_libs = $(call standalone_required_archives,$(1))
else
standalone_program_required_libs = $(call standalone_required_libs,$(1))
endif

################################################
# The rules of one package
################################################

#
# One program, library or data set: (1) name, (2) shared library name,
# (3) class, (4) sources from the top of the tree, (5) requirements,
# (6) mode, (7) type (program, shared-library, library, data, package or
# custom), (8) data (DESTINATION=SOURCE), (9) headers, (10) install
# directory.  Everything it defines carries the name, so a Makefile may
# make several.
#
define STANDALONE_RULES
STANDALONE_WORK_DIR_$(1) = $$(STANDALONE_BUILD_DIR)/packages/$(1)
STANDALONE_OBJ_DIR_$(1) = $$(STANDALONE_WORK_DIR_$(1))/obj
STANDALONE_FLAGS_STAMP_$(1) = $$(STANDALONE_WORK_DIR_$(1))/.flags
STANDALONE_SOURCES_$(1) := $(4) $(if $(filter program,$(7)),$(call standalone_extra_sources,$(1),$(3),$(5)))
STANDALONE_OBJECTS_$(1) = $$(foreach src,$$(STANDALONE_SOURCES_$(1)),$$(STANDALONE_OBJ_DIR_$(1))/$$(if $$(filter /%,$$(src)),_abs)$$(src:.c=.o))
STANDALONE_INPUTS += $$(STANDALONE_SOURCES_$(1))
STANDALONE_HEADER_LISTS += $$(STANDALONE_OBJECTS_$(1):.o=.d)
STANDALONE_SO_LIST_$(1) := $(foreach req,$(5),$(call standalone_required_so,$(req)))

# The object compile and link settings of the type (a static class program is
# linked statically even in a dynamic userland build).
STANDALONE_IS_STATIC_$(1) := $(if $(or $(filter y,$(STANDALONE_STATIC)),$(filter static,$(3))),y)
ifeq ($(7),program)
ifeq ($$(STANDALONE_IS_STATIC_$(1)),y)
STANDALONE_PIC_$(1) = $$(STANDALONE_STATIC_PROGRAM_PIC)
STANDALONE_LDFLAGS_$(1) = $$(STANDALONE_STATIC_PROGRAM_LDFLAGS)
STANDALONE_CRT_$(1) = $$(STANDALONE_STATIC_PROGRAM_CRT)
STANDALONE_LIBS_$(1) = $$(STANDALONE_STATIC_PROGRAM_LIBS)
STANDALONE_REQ_LIBS_$(1) = $(call standalone_required_archives,$$(STANDALONE_SO_LIST_$(1)))
STANDALONE_LINK_INPUTS_$(1) = $$(STANDALONE_STATIC_PROGRAM_INPUTS) $$(patsubst %.so,$$(STANDALONE_LIB_DIR)/%.a,$$(STANDALONE_SO_LIST_$(1)))
else
STANDALONE_PIC_$(1) = $$(STANDALONE_DYNAMIC_PROGRAM_PIC)
STANDALONE_LDFLAGS_$(1) = $$(STANDALONE_DYNAMIC_PROGRAM_LDFLAGS)
STANDALONE_CRT_$(1) = $$(STANDALONE_DYNAMIC_PROGRAM_CRT)
STANDALONE_LIBS_$(1) = $$(STANDALONE_DYNAMIC_PROGRAM_LIBS)
STANDALONE_REQ_LIBS_$(1) = $(call standalone_required_libs,$$(STANDALONE_SO_LIST_$(1)))
STANDALONE_LINK_INPUTS_$(1) = $$(STANDALONE_DYNAMIC_PROGRAM_INPUTS) $$(addprefix $$(STANDALONE_DYNAMIC_DIR)/,$$(STANDALONE_SO_LIST_$(1)))
endif
STANDALONE_LINK_$(1) = $$(STANDALONE_LDFLAGS_$(1)) $$(STANDALONE_LINK_FLAGS_$(1)) $$(STANDALONE_SO_LIST_$(1)) $$(STANDALONE_LIBS_$(1))
STANDALONE_CFLAGS_$(1) = $$(STANDALONE_PROGRAM_CFLAGS) $$(STANDALONE_PIC_$(1)) $(call standalone_extra_cflags,$(1),,$(5))$(if $(call standalone_in_single,$(7),$(6)), $$(STANDALONE_SINGLE_CFLAGS))
else ifeq ($(7),shared-library)
STANDALONE_CFLAGS_$(1) = $$(STANDALONE_SHLIB_CFLAGS)
STANDALONE_LINK_INPUTS_$(1) = $$(addprefix $$(STANDALONE_DYNAMIC_DIR)/,libc.so $$(STANDALONE_SO_LIST_$(1)))
STANDALONE_LINK_$(1) = $$(STANDALONE_SHLIB_LDFLAGS) $(2) $$(STANDALONE_SO_LIST_$(1))
else
STANDALONE_CFLAGS_$(1) = $$(STANDALONE_LIB_CFLAGS)
endif

# The packages of those libraries, which come to the root with this one.
STANDALONE_ROOT_NEEDS += $(foreach req,$(5),$(if $(call standalone_makeable_so,$(req)),$(notdir $(call standalone_required_dir,$(req)))))

# The required shared libraries whose packages are in the tree, each made once if missing.
$(foreach req,$(5),$(if $(call standalone_makeable_so,$(req)),$(call STANDALONE_REQUIRED_RULE,$(call standalone_required_so,$(req)),$(call standalone_required_dir,$(req)))))

# Each source to its own object, following its headers (the system ones from the sysroot too) and the flags; the sources are prepared first.
$$(STANDALONE_OBJ_DIR_$(1))/%.o: $$(REPO_ROOT)/%.c $$(STANDALONE_FLAGS_STAMP_$(1)) | patch
	$$(call standalone_log,CC,$$*.c)
	$$(Q)mkdir -p "$$(@D)"
	$$(Q)$$(CC) $$(STANDALONE_CFLAGS_$(1)) -MD -MP -c $$< -o $$@

# A source given by its absolute path (one made outside the tree).
$$(STANDALONE_OBJ_DIR_$(1))/_abs/%.o: /%.c $$(STANDALONE_FLAGS_STAMP_$(1)) | patch
	$$(call standalone_log,CC,/$$*.c)
	$$(Q)mkdir -p "$$(@D)"
	$$(Q)$$(CC) $$(STANDALONE_CFLAGS_$(1)) -MD -MP -c $$< -o $$@

# The flags the objects were compiled with, replaced only when they change.
$$(STANDALONE_FLAGS_STAMP_$(1)): FORCE
	$$(Q)mkdir -p "$$(@D)"
	$$(Q)printf '%s\n' '$$(CC) $$(STANDALONE_CFLAGS_$(1))' > $$@.tmp
	$$(Q)if cmp -s $$@.tmp $$@; then rm -f $$@.tmp; else mv -f $$@.tmp $$@; fi

-include $$(STANDALONE_OBJECTS_$(1):.o=.d)

# An object whose header list is gone is compiled again, which writes the
# list: without it nothing tells which headers the object follows.
$$(foreach object,$$(STANDALONE_OBJECTS_$(1)),$$(if $$(wildcard $$(object:.o=.d)),,$$(object))): FORCE

# The objects the output is made of and how they are linked (the flags and
# the libraries), replaced only when they change: a source the configuration
# takes in or leaves out makes the output again even when every object is
# older than it.
STANDALONE_OBJECTS_STAMP_$(1) = $$(STANDALONE_WORK_DIR_$(1))/.objects
$$(STANDALONE_OBJECTS_STAMP_$(1)): FORCE
	$$(Q)mkdir -p "$$(@D)"
	$$(Q)printf '%s\n' '$$(STANDALONE_OBJECTS_$(1))' '$$(STANDALONE_LINK_$(1))' > $$@.tmp
	$$(Q)if cmp -s $$@.tmp $$@; then rm -f $$@.tmp; else mv -f $$@.tmp $$@; fi

# A program: linked against the C library (libc.so, or its archives when
# static), and put in the root with its mode.  A package's Makefile may
# give one of its programs more objects and link options (the single
# program's), in STANDALONE_LINK_OBJECTS_name and STANDALONE_LINK_FLAGS_name
# before the declaration.
ifeq ($(7)$(call standalone_in_single,$(7),$(6)),program)
STANDALONE_OUTPUT_$(1) = $$(STANDALONE_BUILD_DIR)/$(10)/$(1)
STANDALONE_ROOT_FILES += /$(10)/$(1):$(6):$(10)/$(1)
$$(STANDALONE_OUTPUT_$(1)): $$(STANDALONE_OBJECTS_$(1)) $$(STANDALONE_OBJECTS_STAMP_$(1)) $$(STANDALONE_LINK_OBJECTS_$(1)) $$(wildcard $$(STANDALONE_LINK_INPUTS_$(1))) | $$(addprefix $$(STANDALONE_DYNAMIC_DIR)/,$(call standalone_makeable_so,$(5)))
	$$(call standalone_log,LD,$(10)/$(1))
	$$(Q)mkdir -p "$$(@D)" "$$(STANDALONE_WORK_DIR_$(1))"
	$$(Q)$$(CC) $$(STANDALONE_LDFLAGS_$(1)) $$(STANDALONE_LINK_FLAGS_$(1)) "$$(STANDALONE_CRT_$(1))" $$(STANDALONE_OBJECTS_$(1)) $$(STANDALONE_LINK_OBJECTS_$(1)) -L"$$(STANDALONE_DYNAMIC_DIR)" -Wl,-rpath-link,"$$(STANDALONE_DYNAMIC_DIR)" $$(STANDALONE_REQ_LIBS_$(1)) $$(STANDALONE_LIBS_$(1)) -o $$@
endif

#
# A program in the single program: its objects, with every global they
# define renamed to carry the program's name and main renamed to the entry
# the single program's table calls, in an archive.  What two programs name
# alike stays each one's own, and each object keeps its own sections (and
# the record of which ones have their address taken), so that the single
# program's link can keep only what is reached and fold what is alike.  An
# object's name in the archive is its path with the slashes made dashes,
# since two sources may have the same file name (vi's command.c and the
# shared one).  The
# program's own file, left by a build that made it on its own, is removed.
# The package's record names it to the single program.
#
ifeq ($(call standalone_in_single,$(7),$(6)),y)
STANDALONE_OUTPUT_$(1) = $$(STANDALONE_WORK_DIR_$(1))/single.a
STANDALONE_SINGLE_PROGRAMS += $(1)
STANDALONE_SINGLE_RECORD_$(1) := $$(subst $$(standalone_space),:,$$(strip $(1) $(10) $(5)))
$$(STANDALONE_OUTPUT_$(1)): $$(STANDALONE_OBJECTS_$(1)) $$(STANDALONE_OBJECTS_STAMP_$(1))
	$$(call standalone_log,AR,$(1) (single))
	$$(Q)rm -rf "$$(STANDALONE_WORK_DIR_$(1))/single" "$$(STANDALONE_BUILD_DIR)/$(10)/$(1)" "$$(STANDALONE_WORK_DIR_$(1))/mode" $$@
	$$(Q)mkdir -p "$$(STANDALONE_WORK_DIR_$(1))/single"
	$$(Q)$$(NM) -g --defined-only $$(STANDALONE_OBJECTS_$(1)) | \
		awk 'NF == 3 { print $$$$3 }' | sort -u | \
		awk '{ if ($$$$1 == "main") print "main $(call standalone_single_entry,$(1))"; else print $$$$1 " $(call standalone_single_entry,$(1))__" $$$$1 }' \
		> "$$(STANDALONE_WORK_DIR_$(1))/single/names"
	$$(Q)set -e; for object in $$(STANDALONE_OBJECTS_$(1)); do \
		renamed="$$(STANDALONE_WORK_DIR_$(1))/single/$$$$(printf '%s' "$$$${object#$$(STANDALONE_OBJ_DIR_$(1))/}" | tr / -)"; \
		$$(OBJCOPY) --redefine-syms="$$(STANDALONE_WORK_DIR_$(1))/single/names" "$$$$object" "$$$$renamed"; \
		$$(AR) rc $$@ "$$$$renamed"; \
	done
	$$(Q)$$(AR) s $$@
endif

# A shared library: in the dynamic directory, and a copy among the libraries.
ifeq ($(7),shared-library)
STANDALONE_OUTPUT_$(1) = $$(STANDALONE_DYNAMIC_DIR)/$(2).so
STANDALONE_ROOT_FILES += $(if $(filter usr/lib,$(10)),/usr/lib,/lib)/$(2).so:0755:dynamic/$(2).so
$$(STANDALONE_OUTPUT_$(1)): $$(STANDALONE_OBJECTS_$(1)) $$(STANDALONE_OBJECTS_STAMP_$(1)) $$(wildcard exports.map $$(STANDALONE_LINK_INPUTS_$(1))) | $$(addprefix $$(STANDALONE_DYNAMIC_DIR)/,$(call standalone_makeable_so,$(5)))
	$$(call standalone_log,SHLIB,$(2).so)
	$$(Q)mkdir -p "$$(@D)" "$$(STANDALONE_LIB_DIR)"
	$$(Q)$$(CC) $$(STANDALONE_SHLIB_LDFLAGS) $$(STANDALONE_OBJECTS_$(1)) -Wl,-soname,"$(2).so" $$(if $$(wildcard exports.map),-Wl$$(comma)--version-script=exports.map) -L"$$(STANDALONE_DYNAMIC_DIR)" -L"$$(STANDALONE_SYSROOT)/usr/lib" $(call standalone_required_libs,$$(STANDALONE_SO_LIST_$(1))) -l:libc.so -o $$@
	$$(Q)cp -f $$@ "$$(STANDALONE_LIB_DIR)/$(2).so"
ifeq ($(10),usr/lib)
	$$(Q)mkdir -p "$$(STANDALONE_BUILD_DIR)/usr/lib"
	$$(Q)cp -f $$@ "$$(STANDALONE_BUILD_DIR)/usr/lib/$(2).so"
endif
endif

# A shared library's archive of the same objects, which a statically linked program takes.
ifeq ($(7)$(STANDALONE_STATIC),shared-libraryy)
STANDALONE_ARCHIVE_$(1) = $$(STANDALONE_LIB_DIR)/$(2).a
$$(STANDALONE_ARCHIVE_$(1)): $$(STANDALONE_OBJECTS_$(1)) $$(STANDALONE_OBJECTS_STAMP_$(1))
	$$(call standalone_log,AR,$(2).a)
	$$(Q)mkdir -p "$$(@D)"
	$$(Q)rm -f $$@
	$$(Q)$$(AR) rcs $$@ $$(STANDALONE_OBJECTS_$(1))
standalone-build-$(1): $$(STANDALONE_ARCHIVE_$(1))
endif

# A static library, when it has sources.
ifeq ($(7)$(if $(strip $(4)),y),libraryy)
STANDALONE_OUTPUT_$(1) = $$(STANDALONE_LIB_DIR)/lib$(1).a
$$(STANDALONE_OUTPUT_$(1)): $$(STANDALONE_OBJECTS_$(1)) $$(STANDALONE_OBJECTS_STAMP_$(1))
	$$(call standalone_log,AR,lib$(1).a)
	$$(Q)mkdir -p "$$(@D)"
	$$(Q)rm -f $$@
	$$(Q)$$(AR) rcs $$@ $$(STANDALONE_OBJECTS_$(1))
endif

# The data files, each copied when its source changes.
STANDALONE_DATA_OUTPUTS_$(1) :=
$(foreach entry,$(8),$(call STANDALONE_DATA_RULE,$(1),$(patsubst /lib/terminfo/%,/share/terminfo/%,$(firstword $(subst =, ,$(entry)))),$(word 2,$(subst =, ,$(entry)))))

# What the declaration makes is built.
.PHONY: standalone-build-$(1)
standalone-build-$(1): $$(STANDALONE_OUTPUT_$(1)) $$(STANDALONE_DATA_OUTPUTS_$(1))
build: standalone-build-$(1)

# A package or custom type's own target, which its Makefile defines, is built
# too, and before the stamp: a target that fails leaves the package to be
# made again.
ifneq ($(filter package custom,$(7)),)
build: $(1)
standalone-build-$(1): $(1)
endif

# Installation under DESTDIR and PREFIX.
.PHONY: standalone-install-$(1)
standalone-install-$(1): standalone-build-$(1)

# A program goes to its directory with its mode (one in the single program goes with it).
ifeq ($(7)$(call standalone_in_single,$(7),$(6)),program)
	$$(Q)$$(INSTALL) -d "$$(DESTDIR)$$(call standalone_bindir,$(10))"
	$$(Q)$$(INSTALL) -m "$(6)" "$$(STANDALONE_OUTPUT_$(1))" "$$(DESTDIR)$$(call standalone_bindir,$(10))/$(1)"
endif

# A shared library goes among the libraries.
ifeq ($(7),shared-library)
	$$(Q)$$(INSTALL) -d "$$(DESTDIR)$$(call standalone_libdir,$(10))"
	$$(Q)$$(INSTALL) -m 0644 "$$(STANDALONE_OUTPUT_$(1))" "$$(DESTDIR)$$(call standalone_libdir,$(10))/$(2).so"
endif

# A static library with sources goes among the libraries.
ifeq ($(7)$(if $(strip $(4)),y),libraryy)
	$$(Q)$$(INSTALL) -d "$$(DESTDIR)$$(STANDALONE_INSTALL_LIBDIR)"
	$$(Q)$$(INSTALL) -m 0644 "$$(STANDALONE_OUTPUT_$(1))" "$$(DESTDIR)$$(STANDALONE_INSTALL_LIBDIR)/lib$(1).a"
endif

# The headers, then the data files (terminfo under PREFIX).
	$$(Q)set -e; for header in $(9); do \
		$$(INSTALL) -d "$$(DESTDIR)$$(STANDALONE_INSTALL_INCLUDEDIR)"; \
		$$(INSTALL) -m 0644 "$$(REPO_ROOT)/$$$$header" "$$(DESTDIR)$$(STANDALONE_INSTALL_INCLUDEDIR)/$$$${header##*/}"; \
	done
	$$(Q)set -e; for entry in $(8); do \
		destination=$$$${entry%%=*}; source=$$$${entry#*=}; \
		case "$$$$destination" in \
		/lib/terminfo/*) destination="$$(STANDALONE_TERMINFO_DIR)/$$$${destination##*/}" ;; \
		esac; \
		case "$$$$source" in \
		/*) ;; \
		*) source="$$(REPO_ROOT)/$$$$source" ;; \
		esac; \
		$$(INSTALL) -d "$$(DESTDIR)$$$${destination%/*}"; \
		$$(INSTALL) -m 0644 "$$$$source" "$$(DESTDIR)$$$$destination"; \
	done
install: standalone-install-$(1)

# Removal of what the package made.
.PHONY: standalone-clean-$(1)
standalone-clean-$(1):
	$$(Q)rm -rf "$$(STANDALONE_OBJ_DIR_$(1))" "$$(STANDALONE_FLAGS_STAMP_$(1))" "$$(STANDALONE_WORK_DIR_$(1))/.stamp" \
		"$$(STANDALONE_BUILD_DIR)/packages/$$(notdir $$(CURDIR))/.stamp"
clean: standalone-clean-$(1)
endef

# A data file's mode in the root: a script in a directory of programs runs.
standalone_data_mode = $(if $(filter /bin/% /sbin/% /usr/bin/% /usr/sbin/% /usr/libexec/%,$(1)),0755,0644)

# A data file's source for the record, one name however it is written: from the top of the tree, or absolute outside it.
standalone_data_origin = $(patsubst $(REPO_ROOT)/%,%,$(abspath $(if $(filter /%,$(1)),$(1),$(REPO_ROOT)/$(1))))

#
# One data file: (1) package, (2) destination, (3) source from the top of
# the tree or absolute.  It is copied into the build when its source, or the
# Makefile that names the source, changes, readable by everyone as install
# makes it (a fetched source keeps the fetcher's private mode), and the root
# takes it from there.  The copy is made under a name of its own and moved
# into place, so that two packages that name the same destination (at and
# batch, /etc/at.deny) may make it at the same time.  They must copy the same
# source: the record names it, and the root is not made from two that differ.
#
define STANDALONE_DATA_RULE
STANDALONE_DATA_OUTPUTS_$(1) += $$(STANDALONE_BUILD_DIR)$(2)
STANDALONE_ROOT_FILES += $(2):$(call standalone_data_mode,$(2)):$(patsubst /%,%,$(2)):$(call standalone_data_origin,$(3))
STANDALONE_INPUTS += $(call standalone_data_origin,$(3))
$$(STANDALONE_BUILD_DIR)$(2): $(if $(filter /%,$(3)),$(3),$$(REPO_ROOT)/$(3)) Makefile
	$$(call standalone_log,DATA,$(2))
	$$(Q)mkdir -p "$$(@D)"
	$$(Q)cp -f $$< $$@.$$$$$$$$.tmp && chmod 0644 $$@.$$$$$$$$.tmp && mv -f $$@.$$$$$$$$.tmp $$@ || { rm -f $$@.$$$$$$$$.tmp; exit 1; }

endef

################################################
# The declarations
################################################

# The type a USERLAND_PACKAGE call names, or the one its class implies.
standalone_type = $(strip $(if $(strip $(2)),$(2),$(if $(filter library,$(1)),library,$(if $(filter package,$(1)),package,program))))

#
# The older call: (1) name, (2) shared library name, (5) class, (6) sources,
# (10) requirements, (11) mode, (12) type, (13) data, (14) headers, (15)
# install directory.  The other arguments are not read.
#
define USERLAND_PACKAGE
$(call STANDALONE_RULES,$(strip $(1)),$(strip $(if $(filter shared-library,$(strip $(12))),$(if $(strip $(2)),$(2),$(1)),$(1))),$(strip $(5)),$(strip $(6)),$(strip $(10)),$(strip $(if $(strip $(11)),$(11),0755)),$(call standalone_type,$(5),$(12)),$(strip $(13)),$(strip $(14)),$(strip $(if $(strip $(15)),$(15),bin)))
endef

# A declared source, relative to the package's directory, as a path from the top of the tree.
standalone_declared_sources = $(patsubst $(REPO_ROOT)/%,%,$(abspath $(1)))

# PROG, SHLIB or LIB: one declaration.
ifneq ($(strip $(PROG)$(SHLIB)$(LIB)),)
STANDALONE_DECLARED := $(firstword $(PROG) $(SHLIB) $(LIB))
STANDALONE_DECLARED_TYPE := $(if $(PROG),program,$(if $(SHLIB),shared-library,library))
$(eval $(call STANDALONE_RULES,$(STANDALONE_DECLARED),$(if $(SO_NAME),$(SO_NAME),$(STANDALONE_DECLARED)),$(CLASS),$(call standalone_declared_sources,$(SRCS)),$(REQUIRE),$(if $(MODE),$(MODE),0755),$(STANDALONE_DECLARED_TYPE),$(DATA),$(HEADERS),$(if $(INSTALL_DIR),$(INSTALL_DIR),bin)))
endif

# PROGS: several programs, each one's variables prefixed with its name.
$(foreach prog,$(PROGS),$(eval $(call STANDALONE_RULES,$(prog),$(prog),$($(prog)_CLASS),$(call standalone_declared_sources,$($(prog)_SRCS)),$($(prog)_REQUIRE),$(if $($(prog)_MODE),$($(prog)_MODE),0755),program,$($(prog)_DATA),$($(prog)_HEADERS),$(if $($(prog)_INSTALL_DIR),$($(prog)_INSTALL_DIR),bin))))

################################################
# The goals
################################################

.PHONY: all build install clean FORCE
FORCE:

all: build standalone-package-record standalone-input-record

# The sources are prepared before anything a declaration adds to build.
build: patch

################################################
# The manual pages
################################################

#
# A package's manual pages are the files of its directory named
# NAME.SECTION, a section from 1 to 9 (cat.1, ifconfig.8).  The build copies
# each to usr/share/man/manSECTION/ under BUILD, which the root takes with
# the rest of usr/share, and install puts them in the prefix's share/man.  A
# package that keeps its pages in directories of their own names the
# directories in MAN_DIRS (MAN_DIRS := man2 man3), and the pages of each
# directory are taken the same way.  A page is copied only when it differs
# from the copy in the build.
#
# The pages of man4/ describe drivers, and a driver is in the kernel only
# when the configuration takes it in: the top-level build passes the names
# of the ones it takes in KERN_MANPAGES (mk/kernel.mk), and only the pages
# man4/NAME.4 with such a NAME are taken (none at all when the list is
# empty).  A package made on its own is told nothing of the kernel
# (KERN_MANPAGES is undefined), and takes every page of man4/.
#
MAN_DIRS ?=
STANDALONE_MAN_DRIVER_PAGES = $(addprefix man4/,$(addsuffix .4,$(KERN_MANPAGES)))
STANDALONE_MAN_DROPPED = $(if $(filter undefined,$(origin KERN_MANPAGES)),,\
	$(filter-out $(STANDALONE_MAN_DRIVER_PAGES),$(wildcard man4/*.4)))
STANDALONE_MAN_PAGES = $(filter-out $(STANDALONE_MAN_DROPPED),\
	$(sort $(wildcard *.[1-9] $(addsuffix /*.[1-9],$(MAN_DIRS)))))
STANDALONE_MAN_ROOT = $(STANDALONE_BUILD_DIR)/usr/share/man
STANDALONE_INSTALL_MANDIR = $(if $(filter /,$(PREFIX)),/usr/share/man,$(patsubst %/,%,$(PREFIX))/share/man)

.PHONY: standalone-manpages standalone-install-manpages
standalone-manpages:
	$(Q)set -e; for page in $(STANDALONE_MAN_PAGES); do \
		name=$${page##*/}; section=$${name##*.}; \
		dest="$(STANDALONE_MAN_ROOT)/man$$section/$$name"; \
		if cmp -s "$$page" "$$dest"; then continue; fi; \
		mkdir -p "$${dest%/*}"; \
		cp -f "$$page" "$$dest"; \
		chmod 0644 "$$dest"; \
		printf '  %-7s %s\n' MAN "/usr/share/man/man$$section/$$name"; \
	done
build: standalone-manpages

standalone-install-manpages: standalone-manpages
	$(Q)set -e; for page in $(STANDALONE_MAN_PAGES); do \
		name=$${page##*/}; section=$${name##*.}; \
		$(INSTALL) -d "$(DESTDIR)$(STANDALONE_INSTALL_MANDIR)/man$$section"; \
		$(INSTALL) -m 0644 "$$page" "$(DESTDIR)$(STANDALONE_INSTALL_MANDIR)/man$$section/$$name"; \
	done
install: standalone-install-manpages

################################################
# The records
################################################

# This package's directory among the packages' (a program's own carries the program's name).
STANDALONE_PACKAGE_DIR := $(STANDALONE_BUILD_DIR)/packages/$(notdir $(CURDIR))

$(STANDALONE_PACKAGE_DIR):
	$(Q)mkdir -p "$@"

# The end of a line of the record.
define standalone_newline


endef

# The manual pages, at the same place in the root as in the build directory.
standalone_man_path = usr/share/man/man$(patsubst .%,%,$(suffix $(1)))/$(notdir $(1))
STANDALONE_ROOT_PAGES = $(foreach page,$(STANDALONE_MAN_PAGES),/$(call standalone_man_path,$(page)):0644:$(call standalone_man_path,$(page)))

# Whether make only shows its commands (-n), and so may write nothing.
STANDALONE_DRY_RUN := $(findstring n,$(firstword -$(MAKEFLAGS)))

#
# The record of what this package puts in the root: a line "file
# PATH:MODE:SOURCE" for each file (a data file's ends with ":" and what it is
# a copy of), and a line "need PACKAGE" for each package that makes a library
# it requires (mk/tools/rootfs-packages.py reads it).
# make writes it itself, since the list may be longer than a command's
# argument may be.  It comes after everything the package makes, and is
# replaced as a whole.  The package's stamp is the top-level build's to touch
# (mk/userland.mk), after this make has run to its end.
#
standalone_record_lines = $(subst $(standalone_newline)$(standalone_space),$(standalone_newline),$(foreach entry,$(2),$(1) $(entry)$(standalone_newline)))
STANDALONE_ROOT_RECORD = $(call standalone_record_lines,file,$(STANDALONE_ROOT_FILES) $(STANDALONE_ROOT_PAGES))$(call standalone_record_lines,need,$(sort $(STANDALONE_ROOT_NEEDS)))

# The record while it is not in place yet, under a name of this make's own (its process number).
STANDALONE_ROOT_RECORD_TMP := $(STANDALONE_PACKAGE_DIR)/root-files.tmp.$(shell echo $$PPID)

.PHONY: standalone-package-record
standalone-package-record: build | $(STANDALONE_PACKAGE_DIR)
	$(if $(STANDALONE_DRY_RUN),,$(file >$(STANDALONE_ROOT_RECORD_TMP),$(STANDALONE_ROOT_RECORD)))
	$(Q)mv -f "$(STANDALONE_ROOT_RECORD_TMP)" "$(STANDALONE_PACKAGE_DIR)/root-files"

#
# The record of the files this package is made from (inputs), a path from the
# top of the tree on each line: its sources and data, the headers its objects
# include (the compiler's lists end the name of each with a colon) and the
# makefiles read.  The top-level build runs this make again when one of them
# changes or is gone (mk/userland.mk), wherever it is.  What is made in the
# build directory, and what is outside the tree, is left out.  The two lists
# it is made from stay beside it.
#
STANDALONE_INPUT_RECORD := $(STANDALONE_PACKAGE_DIR)/inputs
STANDALONE_INPUT_MAKE := $(shell echo $$PPID)
STANDALONE_INPUT_MAKEFILES = $(filter-out $(abspath $(STANDALONE_CONFIG)),$(abspath $(filter %.mk %Makefile,$(MAKEFILE_LIST))))

.PHONY: standalone-input-record
standalone-input-record: build | $(STANDALONE_PACKAGE_DIR)
	$(if $(STANDALONE_DRY_RUN),,$(file >$(STANDALONE_INPUT_RECORD).names.$(STANDALONE_INPUT_MAKE),$(STANDALONE_INPUTS) $(STANDALONE_INPUT_MAKEFILES)))
	$(if $(STANDALONE_DRY_RUN),,$(file >$(STANDALONE_INPUT_RECORD).lists.$(STANDALONE_INPUT_MAKE),$(STANDALONE_HEADER_LISTS)))
	$(Q)mv -f "$(STANDALONE_INPUT_RECORD).names.$(STANDALONE_INPUT_MAKE)" "$(STANDALONE_INPUT_RECORD).names"
	$(Q)mv -f "$(STANDALONE_INPUT_RECORD).lists.$(STANDALONE_INPUT_MAKE)" "$(STANDALONE_INPUT_RECORD).lists"
	$(Q){ tr ' ' '\n' < "$(STANDALONE_INPUT_RECORD).names"; \
		xargs cat /dev/null < "$(STANDALONE_INPUT_RECORD).lists" | sed -n -e '/^\//!s,^,$(CURDIR)/,' -e 's/:$$//p'; } | \
		awk -v top="$(REPO_ROOT)/" -v made="$(STANDALONE_BUILD_DIR)/" ' \
			$$0 == "" || index($$0, made) == 1 { next } \
			index($$0, top) == 1 { $$0 = substr($$0, length(top) + 1) } \
			index($$0, "/") != 1 && index($$0, "build/") != 1 { print }' | \
		LC_ALL=C sort -u > "$(STANDALONE_INPUT_RECORD).tmp.$(STANDALONE_INPUT_MAKE)"
	$(Q)mv -f "$(STANDALONE_INPUT_RECORD).tmp.$(STANDALONE_INPUT_MAKE)" "$(STANDALONE_INPUT_RECORD)"

#
# The record of the programs this package puts in the single program,
# which its make (userland/base/crunch) reads: a word for each program,
# its name, its directory and its requirements joined by colons.  It is
# written every time and replaced only when it changes, from what the
# declarations collect.
#
STANDALONE_SINGLE_RECORD := $(STANDALONE_BUILD_DIR)/packages/$(notdir $(CURDIR))/single-programs

# A package named for the single program writes its record.
ifeq ($(STANDALONE_SINGLE_PACKAGE),y)
build: $(STANDALONE_SINGLE_RECORD)
$(STANDALONE_SINGLE_RECORD): FORCE
	$(Q)mkdir -p "$(@D)"
	$(Q)printf '%s\n' $(foreach program,$(STANDALONE_SINGLE_PROGRAMS),'$(STANDALONE_SINGLE_RECORD_$(program))') > $@.tmp
	$(Q)if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi
endif

endif

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Builds noct without CMake, with the system's make and cc (or another cc
# given as CC).  Makefile builds the image's package with CMake, or with this
# file on a system without it (NOCT_BUILDER), and gives it the package's
# compile flags then.  Both build the same program with the same options: the
# source lists and the definitions below follow CMakeLists.txt for the
# -D options that Makefile passes to cmake, and must be kept in step with them
# when the noct tree is updated.
#
# usage: make -f userland/base/noct/native.mk [-j4] [CC=cc] [O=dir]
#        make -f userland/base/noct/native.mk [-j4] check [SUITES="syntax ..."]
#
# The program is $(O)/noct, next to libnoct.a and libnoctapi.a (the tests that
# link a C program take the libraries from that directory).
#

NOCT_NATIVE_DIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
include $(NOCT_NATIVE_DIR)/version.mk
NOCT_SRC ?= $(NOCT_NATIVE_DIR)/noct
O ?= $(abspath $(NOCT_NATIVE_DIR)/../../..)/build/noct-native

CC ?= cc
AR ?= ar
NOCT_OPT ?= -Os
NOCT_VERSION ?= $(ZEDBSD_NOCT_VERSION)

S := $(NOCT_SRC)

# The definitions CMakeLists.txt gives libnoct and libnoctapi for the options of
# Makefile (STATIC JIT OPTIMIZER MULTITHREAD ACCEL CLI REPL, the four backends,
# I18N with I18N_LIBINTL, API with every API, TARGET_ZEDBSD).  Makefile gives
# CMake the C library's default directory of message catalogs as LOCALEDIR.
NOCT_DEFS := \
	-DHAVE_STDINT_H=1 -DHAVE_INTTYPES_H=1 -DHAVE_SYS_TYPES_H=1 \
	-DLOCALEDIR=\"/usr/share/locale\" \
	-DNOCT_USE_MULTITHREAD -DNOCT_USE_JIT \
	-DNOCT_USE_TRANSLATION -DNOCT_USE_LIBINTL \
	-DNOCT_ACCEL_BACKEND_DEFINITIONS -DNOCT_ACCEL_BACKEND_OPENGLES \
	-DNOCT_USE_OPTIMIZER -DNOCT_USE_ACCEL \
	-DNOCT_USE_SYSTEM -DNOCT_USE_CONSOLE -DNOCT_USE_FILE -DNOCT_USE_HTTPSERVER \
	-DNOCT_USE_TERM -DNOCT_USE_BEUI -DNOCT_USE_PROCESS
# The if(NOCT_TARGET_ZEDBSD) block of CMakeLists.txt.  Its -nostdinc is for the
# cross build, which gives the sysroot's include directory again; a native cc
# already searches /usr/include, so it is left out here.
NOCT_ZEDBSD_DEFS := -DNOCT_GC_TENURE_SIZE=67108864 -DNOCT_FORCE_SOFT_FMAF
NOCT_ZEDBSD_OPTS := -U__linux__ -U__linux -Ulinux
# The noctcli executable adds these.
NOCT_CLI_DEFS := -DNOCT_USE_CBACKEND -DNOCT_USE_BCBACKEND -DNOCT_USE_ELBACKEND \
	-DNOCT_USE_SCMBACKEND -DNOCT_USE_REPL -DNOCT_VERSION=\"$(NOCT_VERSION)\"

NOCT_LIB_INCS := -I$(S)/include -I$(S)/include/noct -I$(S)/src/core -I$(S)/src/optimizer
NOCT_CLI_INCS := -I$(S)/include -I$(S)/src/core -I$(S)/src/backend -I$(S)/src/cli \
	-I$(S)/src/optimizer -I$(S)/src/accel -I$(S)/include/noct

NOCT_LIB_CFLAGS = $(NOCT_OPT) $(NOCT_DEFS) $(NOCT_ZEDBSD_DEFS) $(NOCT_LIB_INCS) $(NOCT_ZEDBSD_OPTS) $(CFLAGS)
NOCT_CLI_CFLAGS = $(NOCT_OPT) $(NOCT_DEFS) $(NOCT_ZEDBSD_DEFS) $(NOCT_CLI_DEFS) $(NOCT_CLI_INCS) $(NOCT_ZEDBSD_OPTS) $(CFLAGS)

# libnoct: NOCT_BASE_SOURCE, objectmodel-mt, the optimizer, the four backends,
# i18n.c (I18N_LIBINTL leaves translation.c out), the REPL engine, accel and
# its OpenGL ES backend.
NOCT_LIB_SRCS := \
	src/core/lexer.yy.c src/core/parser.tab.c src/core/ast.c src/core/hir.c \
	src/core/lir.c src/core/execution.c src/core/interpreter.c src/core/jit.c \
	src/core/gc.c src/core/runtime.c src/core/noct.c src/core/intrinsics.c \
	src/core/objectmodel-mt.c \
	src/optimizer/fast.c src/optimizer/hir_fast_checked.c \
	src/optimizer/hir_opt_analysis.c src/optimizer/hir_fast_func.c \
	src/optimizer/hir_opt_abce.c src/optimizer/hir_opt_inline.c \
	src/optimizer/hir_opt_simd.c src/optimizer/hir_opt_unroll.c \
	src/optimizer/hir_opt_loop.c src/optimizer/hir_opt_doall.c \
	src/optimizer/hir_opt_dosum.c src/optimizer/hir_opt_cse.c \
	src/optimizer/hir_opt_typed.c \
	src/backend/cback.c src/backend/bcback.c src/backend/bcback_file.c \
	src/backend/elback.c src/backend/scmback.c \
	src/i18n/i18n.c src/cli/repl.c \
	src/accel/accel_ir.c src/accel/accel_program.c src/accel/accel_residency.c \
	src/accel/accel_compile.c src/accel/accel_context.c src/accel/accel_mutex.c \
	src/accel/accel_rewrite.c src/accel/accel_lir_budget.c \
	src/accel/accel_callback.c src/accel/accel_device.c \
	src/accel/accel_runtime.c src/accel/accel_shader_source.c src/accel/accel.c \
	src/accel/accel_opengles.c
# libnoctapi
NOCT_API_SRCS := \
	src/api/api-regex.c src/api/api-system.c src/api/api-console.c \
	src/api/api-file.c src/api/api-thread.c src/api/api-process.c \
	src/api/api-term-ansi.c src/api/api-httpserver.c src/api/api-beui-zedbsd.c
# noctcli (output name noct); it compiles ast.c and the parser again with its own definitions.
NOCT_CLI_SRCS := \
	src/cli/cli-main.c src/cli/cli-run.c src/cli/cli-cfunc.c src/cli/module.c \
	src/cli/bytecode_file.c src/core/ast.c src/core/lexer.yy.c \
	src/core/parser.tab.c src/cli/cli-compile.c src/cli/app_file.c \
	src/cli/cli-ctrans.c src/cli/cli-eltrans.c src/cli/cli-scmtrans.c \
	src/cli/cli-repl.c
NOCT_LIBS := -lm -lutil -lEGL -lGLESv2

NOCT_LIB_OBJS := $(patsubst %.c,$(O)/lib/%.o,$(NOCT_LIB_SRCS))
NOCT_API_OBJS := $(patsubst %.c,$(O)/api/%.o,$(NOCT_API_SRCS))
NOCT_CLI_OBJS := $(patsubst %.c,$(O)/cli/%.o,$(NOCT_CLI_SRCS))

# The suites check runs: those that need neither CMake nor a GPU nor the network.
SUITES ?= syntax cli typing typedop abce packed-loop cse simd fast class scoping \
	require bytecode-require thread process parallel-analysis

all: $(O)/noct

$(O)/lib/%.o: $(S)/%.c
	@mkdir -p $(@D)
	$(CC) $(NOCT_LIB_CFLAGS) -MD -MP -c $< -o $@

$(O)/api/%.o: $(S)/%.c
	@mkdir -p $(@D)
	$(CC) $(NOCT_LIB_CFLAGS) -MD -MP -c $< -o $@

$(O)/cli/%.o: $(S)/%.c
	@mkdir -p $(@D)
	$(CC) $(NOCT_CLI_CFLAGS) -MD -MP -c $< -o $@

$(O)/libnoct.a: $(NOCT_LIB_OBJS)
	rm -f $@
	$(AR) rcs $@ $(NOCT_LIB_OBJS)

$(O)/libnoctapi.a: $(NOCT_API_OBJS)
	rm -f $@
	$(AR) rcs $@ $(NOCT_API_OBJS)

$(O)/noct: $(NOCT_CLI_OBJS) $(O)/libnoct.a $(O)/libnoctapi.a
	$(CC) $(LDFLAGS) -o $@ $(NOCT_CLI_OBJS) $(O)/libnoct.a $(O)/libnoctapi.a $(NOCT_LIBS)

# Runs each suite of tests/test.sh with the program; every suite runs, and the
# exit status is 1 when any of them failed.  Each suite is a target of its own,
# so make -j runs them in parallel: every suite works in its own directory and
# in its own temporary directory under test-tmp.
NOCT_CHECK_RESULTS := $(patsubst %,$(O)/test-%.result,$(SUITES))

check: $(NOCT_CHECK_RESULTS)
	@failed=; for s in $(SUITES); do \
		if [ "`cat $(O)/test-$$s.result`" != PASS ]; then failed="$$failed $$s"; fi; \
	done; \
	if [ -n "$$failed" ]; then echo "check: FAIL$$failed"; exit 1; fi; \
	echo "check: PASS"

# Leaves PASS or FAIL in test-SUITE.result instead of failing, so that one
# failed suite does not stop the others; every check runs the suites again.
$(O)/test-%.result: $(O)/noct check-force | $(O)/test-tmp
	@if (cd $(S)/tests && NOCT=$(O)/noct CC="$(CC)" TMPDIR=$(O)/test-tmp \
		sh ./test.sh $* $(O)) > $(O)/test-$*.log 2>&1 < /dev/null; then \
		echo PASS > $(O)/test-$*.result; echo "PASS $*"; \
	else \
		echo FAIL > $(O)/test-$*.result; echo "FAIL $* ($(O)/test-$*.log)"; \
	fi

$(O)/test-tmp:
	@mkdir -p $@

check-force:

clean:
	rm -rf $(O)

-include $(NOCT_LIB_OBJS:.o=.d) $(NOCT_API_OBJS:.o=.d) $(NOCT_CLI_OBJS:.o=.d)

.PHONY: all check check-force clean

# The source list of libplayfield, read by its Makefile and userland/desktop/suika3/Makefile.linux.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
LIBPLAYFIELD_DIR := userland/desktop/playfield/playfield
LIBPLAYFIELD_NOCT_DIR := userland/base/noct/noct

LIBPLAYFIELD_PF_SOURCES := \
	$(LIBPLAYFIELD_DIR)/src/api.c \
	$(LIBPLAYFIELD_DIR)/src/common.c \
	$(LIBPLAYFIELD_DIR)/src/i18n.c \
	$(LIBPLAYFIELD_DIR)/src/mainloop.c \
	$(LIBPLAYFIELD_DIR)/src/vm.c \
	$(LIBPLAYFIELD_DIR)/src/translation.c

LIBPLAYFIELD_NOCT_SOURCES := \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/lexer.yy.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/parser.tab.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/ast.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/hir.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/lir.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/execution.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/interpreter.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/jit.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/gc.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/runtime.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/noct.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/intrinsics.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/core/objectmodel-st.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/fast.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_fast_checked.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_analysis.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_fast_func.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_abce.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_inline.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_simd.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_unroll.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_loop.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_doall.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_dosum.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_cse.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer/hir_opt_typed.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/backend/cback.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/backend/bcback.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/backend/bcback_file.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/backend/elback.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/backend/scmback.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/i18n/i18n.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/i18n/translation.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/cli/repl.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/cli/module.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/cli/bytecode_file.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/api/api-system.c \
	$(LIBPLAYFIELD_NOCT_DIR)/src/api/api-file.c

LIBPLAYFIELD_SOURCES := $(LIBPLAYFIELD_PF_SOURCES) $(LIBPLAYFIELD_NOCT_SOURCES)

LIBPLAYFIELD_DEFINES := \
	-DNOCT_USE_JIT \
	-DNOCT_USE_OPTIMIZER \
	-DNOCT_USE_TRANSLATION \
	-DNOCT_USE_SYSTEM \
	-DNOCT_USE_FILE \
	-DNOCT_GC_TENURE_SIZE=67108864 \
	-DHAVE_STDINT_H=1 \
	-DHAVE_INTTYPES_H=1 \
	-DHAVE_SYS_TYPES_H=1 \
	-DPF_USE_JIT \
	-DPF_USE_TRANSLATION \
	-DPF_USE_UNSAFE \
	-DPF_SYSTEM_API_OPT_IN

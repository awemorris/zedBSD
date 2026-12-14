# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The C compiler tools: cc and c89 (the driver, with the preprocessor,
# the compiler, the assembler and the linker as libraries in one process),
# and cpp, as and ld as programs of their own.  Every program is built from
# the same sources; each lists the parts it needs.  The tools are written
# in C89 and build with any C89 compiler, the tree's own included.
#

PROGS := cc c89 c99 c17 cpp as ld

cc_SRCS := \
	driver/ccd_main.c \
	lib/zc_diag.c \
	lib/zc_elfr.c \
	lib/zc_elfw.c \
	lib/zc_file.c \
	lib/zc_float.c \
	lib/zc_hash.c \
	lib/zc_mem.c \
	lib/zc_num.c \
	lib/zc_obj.c \
	lib/zc_str.c \
	lib/zc_target.c \
	lib/zc_vec.c \
	cpp/pp_dir.c \
	cpp/pp_expr.c \
	cpp/pp_lex.c \
	cpp/pp_macro.c \
	cpp/pp_out.c \
	fe/fe_builtin.c \
	fe/fe_const.c \
	fe/fe_decl.c \
	fe/fe_expr.c \
	fe/fe_init.c \
	fe/fe_irgen.c \
	fe/fe_main.c \
	fe/fe_scope.c \
	fe/fe_sema.c \
	fe/fe_stmt.c \
	fe/fe_tok.c \
	fe/fe_type.c \
	ir/ir_core.c \
	ir/ir_interp.c \
	ir/ir_lower.c \
	ir/ir_opt.c \
	ir/ir_parse.c \
	ir/ir_print.c \
	ir/ir_verify.c \
	cg/cg_emit.c \
	cg/cg_frame.c \
	cg/cg_live.c \
	cg/cg_main.c \
	cg/cg_mir.c \
	cg/cg_pair.c \
	cg/cg_ra.c \
	x86_64/x64_abi.c \
	x86_64/x64_emit.c \
	x86_64/x64_enc.c \
	x86_64/x64_fp.c \
	x86_64/x64_isel.c \
	x86_64/x64_reloc.c \
	arm64/a64_abi.c \
	arm64/a64_bits.c \
	arm64/a64_emit.c \
	arm64/a64_enc.c \
	arm64/a64_fp.c \
	arm64/a64_isel.c \
	arm64/a64_reloc.c \
	riscv64/rv_abi.c \
	riscv64/rv_emit.c \
	riscv64/rv_enc.c \
	riscv64/rv_fp.c \
	riscv64/rv_isel.c \
	riscv64/rv_reloc.c \
	i386/i386_abi.c \
	i386/i386_emit.c \
	i386/i386_enc.c \
	i386/i386_isel.c \
	i386/i386_pair.c \
	i386/i386_reloc.c \
	i386/i386_x87.c \
	ppc/p32_abi.c \
	ppc/p32_fp.c \
	ppc/p32_isel.c \
	ppc/p32_reloc.c \
	ppc/p64_abi.c \
	ppc/p64_fp.c \
	ppc/p64_isel.c \
	ppc/p64_reloc.c \
	ppc/ppc_bits.c \
	ppc/ppc_emit.c \
	ppc/ppc_enc.c \
	ppc/ppc_isel.c \
	m68k/m68k_abi.c \
	m68k/m68k_emit.c \
	m68k/m68k_enc.c \
	m68k/m68k_fp.c \
	m68k/m68k_isel.c \
	m68k/m68k_reloc.c \
	as/as_dir.c \
	as/as_lex.c \
	as/as_parse.c \
	as/as_sym.c \
	ld/ld_archive.c \
	ld/ld_dyn.c \
	ld/ld_input.c \
	ld/ld_layout.c \
	ld/ld_link.c \
	ld/ld_out.c \
	ld/ld_reloc.c \
	ld/ld_sym.c \
	ld/ld_tls.c \
	driver/ccd_opt.c \
	driver/ccd_run.c \
	driver/ccd_target.c

c89_SRCS := \
	driver/ccd_c89.c \
	lib/zc_diag.c \
	lib/zc_elfr.c \
	lib/zc_elfw.c \
	lib/zc_file.c \
	lib/zc_float.c \
	lib/zc_hash.c \
	lib/zc_mem.c \
	lib/zc_num.c \
	lib/zc_obj.c \
	lib/zc_str.c \
	lib/zc_target.c \
	lib/zc_vec.c \
	cpp/pp_dir.c \
	cpp/pp_expr.c \
	cpp/pp_lex.c \
	cpp/pp_macro.c \
	cpp/pp_out.c \
	fe/fe_builtin.c \
	fe/fe_const.c \
	fe/fe_decl.c \
	fe/fe_expr.c \
	fe/fe_init.c \
	fe/fe_irgen.c \
	fe/fe_main.c \
	fe/fe_scope.c \
	fe/fe_sema.c \
	fe/fe_stmt.c \
	fe/fe_tok.c \
	fe/fe_type.c \
	ir/ir_core.c \
	ir/ir_interp.c \
	ir/ir_lower.c \
	ir/ir_opt.c \
	ir/ir_parse.c \
	ir/ir_print.c \
	ir/ir_verify.c \
	cg/cg_emit.c \
	cg/cg_frame.c \
	cg/cg_live.c \
	cg/cg_main.c \
	cg/cg_mir.c \
	cg/cg_pair.c \
	cg/cg_ra.c \
	x86_64/x64_abi.c \
	x86_64/x64_emit.c \
	x86_64/x64_enc.c \
	x86_64/x64_fp.c \
	x86_64/x64_isel.c \
	x86_64/x64_reloc.c \
	arm64/a64_abi.c \
	arm64/a64_bits.c \
	arm64/a64_emit.c \
	arm64/a64_enc.c \
	arm64/a64_fp.c \
	arm64/a64_isel.c \
	arm64/a64_reloc.c \
	riscv64/rv_abi.c \
	riscv64/rv_emit.c \
	riscv64/rv_enc.c \
	riscv64/rv_fp.c \
	riscv64/rv_isel.c \
	riscv64/rv_reloc.c \
	i386/i386_abi.c \
	i386/i386_emit.c \
	i386/i386_enc.c \
	i386/i386_isel.c \
	i386/i386_pair.c \
	i386/i386_reloc.c \
	i386/i386_x87.c \
	ppc/p32_abi.c \
	ppc/p32_fp.c \
	ppc/p32_isel.c \
	ppc/p32_reloc.c \
	ppc/p64_abi.c \
	ppc/p64_fp.c \
	ppc/p64_isel.c \
	ppc/p64_reloc.c \
	ppc/ppc_bits.c \
	ppc/ppc_emit.c \
	ppc/ppc_enc.c \
	ppc/ppc_isel.c \
	m68k/m68k_abi.c \
	m68k/m68k_emit.c \
	m68k/m68k_enc.c \
	m68k/m68k_fp.c \
	m68k/m68k_isel.c \
	m68k/m68k_reloc.c \
	as/as_dir.c \
	as/as_lex.c \
	as/as_parse.c \
	as/as_sym.c \
	ld/ld_archive.c \
	ld/ld_dyn.c \
	ld/ld_input.c \
	ld/ld_layout.c \
	ld/ld_link.c \
	ld/ld_out.c \
	ld/ld_reloc.c \
	ld/ld_sym.c \
	ld/ld_tls.c \
	driver/ccd_opt.c \
	driver/ccd_run.c \
	driver/ccd_target.c

c99_SRCS := \
	driver/ccd_c99.c \
	lib/zc_diag.c \
	lib/zc_elfr.c \
	lib/zc_elfw.c \
	lib/zc_file.c \
	lib/zc_float.c \
	lib/zc_hash.c \
	lib/zc_mem.c \
	lib/zc_num.c \
	lib/zc_obj.c \
	lib/zc_str.c \
	lib/zc_target.c \
	lib/zc_vec.c \
	cpp/pp_dir.c \
	cpp/pp_expr.c \
	cpp/pp_lex.c \
	cpp/pp_macro.c \
	cpp/pp_out.c \
	fe/fe_builtin.c \
	fe/fe_const.c \
	fe/fe_decl.c \
	fe/fe_expr.c \
	fe/fe_init.c \
	fe/fe_irgen.c \
	fe/fe_main.c \
	fe/fe_scope.c \
	fe/fe_sema.c \
	fe/fe_stmt.c \
	fe/fe_tok.c \
	fe/fe_type.c \
	ir/ir_core.c \
	ir/ir_interp.c \
	ir/ir_lower.c \
	ir/ir_opt.c \
	ir/ir_parse.c \
	ir/ir_print.c \
	ir/ir_verify.c \
	cg/cg_emit.c \
	cg/cg_frame.c \
	cg/cg_live.c \
	cg/cg_main.c \
	cg/cg_mir.c \
	cg/cg_pair.c \
	cg/cg_ra.c \
	x86_64/x64_abi.c \
	x86_64/x64_emit.c \
	x86_64/x64_enc.c \
	x86_64/x64_fp.c \
	x86_64/x64_isel.c \
	x86_64/x64_reloc.c \
	arm64/a64_abi.c \
	arm64/a64_bits.c \
	arm64/a64_emit.c \
	arm64/a64_enc.c \
	arm64/a64_fp.c \
	arm64/a64_isel.c \
	arm64/a64_reloc.c \
	riscv64/rv_abi.c \
	riscv64/rv_emit.c \
	riscv64/rv_enc.c \
	riscv64/rv_fp.c \
	riscv64/rv_isel.c \
	riscv64/rv_reloc.c \
	i386/i386_abi.c \
	i386/i386_emit.c \
	i386/i386_enc.c \
	i386/i386_isel.c \
	i386/i386_pair.c \
	i386/i386_reloc.c \
	i386/i386_x87.c \
	ppc/p32_abi.c \
	ppc/p32_fp.c \
	ppc/p32_isel.c \
	ppc/p32_reloc.c \
	ppc/p64_abi.c \
	ppc/p64_fp.c \
	ppc/p64_isel.c \
	ppc/p64_reloc.c \
	ppc/ppc_bits.c \
	ppc/ppc_emit.c \
	ppc/ppc_enc.c \
	ppc/ppc_isel.c \
	m68k/m68k_abi.c \
	m68k/m68k_emit.c \
	m68k/m68k_enc.c \
	m68k/m68k_fp.c \
	m68k/m68k_isel.c \
	m68k/m68k_reloc.c \
	as/as_dir.c \
	as/as_lex.c \
	as/as_parse.c \
	as/as_sym.c \
	ld/ld_archive.c \
	ld/ld_dyn.c \
	ld/ld_input.c \
	ld/ld_layout.c \
	ld/ld_link.c \
	ld/ld_out.c \
	ld/ld_reloc.c \
	ld/ld_sym.c \
	ld/ld_tls.c \
	driver/ccd_opt.c \
	driver/ccd_run.c \
	driver/ccd_target.c

c17_SRCS := \
	driver/ccd_c17.c \
	lib/zc_diag.c \
	lib/zc_elfr.c \
	lib/zc_elfw.c \
	lib/zc_file.c \
	lib/zc_float.c \
	lib/zc_hash.c \
	lib/zc_mem.c \
	lib/zc_num.c \
	lib/zc_obj.c \
	lib/zc_str.c \
	lib/zc_target.c \
	lib/zc_vec.c \
	cpp/pp_dir.c \
	cpp/pp_expr.c \
	cpp/pp_lex.c \
	cpp/pp_macro.c \
	cpp/pp_out.c \
	fe/fe_builtin.c \
	fe/fe_const.c \
	fe/fe_decl.c \
	fe/fe_expr.c \
	fe/fe_init.c \
	fe/fe_irgen.c \
	fe/fe_main.c \
	fe/fe_scope.c \
	fe/fe_sema.c \
	fe/fe_stmt.c \
	fe/fe_tok.c \
	fe/fe_type.c \
	ir/ir_core.c \
	ir/ir_interp.c \
	ir/ir_lower.c \
	ir/ir_opt.c \
	ir/ir_parse.c \
	ir/ir_print.c \
	ir/ir_verify.c \
	cg/cg_emit.c \
	cg/cg_frame.c \
	cg/cg_live.c \
	cg/cg_main.c \
	cg/cg_mir.c \
	cg/cg_pair.c \
	cg/cg_ra.c \
	x86_64/x64_abi.c \
	x86_64/x64_emit.c \
	x86_64/x64_enc.c \
	x86_64/x64_fp.c \
	x86_64/x64_isel.c \
	x86_64/x64_reloc.c \
	arm64/a64_abi.c \
	arm64/a64_bits.c \
	arm64/a64_emit.c \
	arm64/a64_enc.c \
	arm64/a64_fp.c \
	arm64/a64_isel.c \
	arm64/a64_reloc.c \
	riscv64/rv_abi.c \
	riscv64/rv_emit.c \
	riscv64/rv_enc.c \
	riscv64/rv_fp.c \
	riscv64/rv_isel.c \
	riscv64/rv_reloc.c \
	i386/i386_abi.c \
	i386/i386_emit.c \
	i386/i386_enc.c \
	i386/i386_isel.c \
	i386/i386_pair.c \
	i386/i386_reloc.c \
	i386/i386_x87.c \
	ppc/p32_abi.c \
	ppc/p32_fp.c \
	ppc/p32_isel.c \
	ppc/p32_reloc.c \
	ppc/p64_abi.c \
	ppc/p64_fp.c \
	ppc/p64_isel.c \
	ppc/p64_reloc.c \
	ppc/ppc_bits.c \
	ppc/ppc_emit.c \
	ppc/ppc_enc.c \
	ppc/ppc_isel.c \
	m68k/m68k_abi.c \
	m68k/m68k_emit.c \
	m68k/m68k_enc.c \
	m68k/m68k_fp.c \
	m68k/m68k_isel.c \
	m68k/m68k_reloc.c \
	as/as_dir.c \
	as/as_lex.c \
	as/as_parse.c \
	as/as_sym.c \
	ld/ld_archive.c \
	ld/ld_dyn.c \
	ld/ld_input.c \
	ld/ld_layout.c \
	ld/ld_link.c \
	ld/ld_out.c \
	ld/ld_reloc.c \
	ld/ld_sym.c \
	ld/ld_tls.c \
	driver/ccd_opt.c \
	driver/ccd_run.c \
	driver/ccd_target.c

cpp_SRCS := \
	lib/zc_diag.c \
	lib/zc_elfr.c \
	lib/zc_elfw.c \
	lib/zc_file.c \
	lib/zc_float.c \
	lib/zc_hash.c \
	lib/zc_mem.c \
	lib/zc_num.c \
	lib/zc_obj.c \
	lib/zc_str.c \
	lib/zc_target.c \
	lib/zc_vec.c \
	cpp/pp_dir.c \
	cpp/pp_expr.c \
	cpp/pp_lex.c \
	cpp/pp_macro.c \
	cpp/pp_out.c \
	cpp/pp_main.c

as_SRCS := \
	lib/zc_diag.c \
	lib/zc_elfr.c \
	lib/zc_elfw.c \
	lib/zc_file.c \
	lib/zc_float.c \
	lib/zc_hash.c \
	lib/zc_mem.c \
	lib/zc_num.c \
	lib/zc_obj.c \
	lib/zc_str.c \
	lib/zc_target.c \
	lib/zc_vec.c \
	as/as_dir.c \
	as/as_lex.c \
	as/as_parse.c \
	as/as_sym.c \
	as/as_main.c \
	x86_64/x64_enc.c \
	arm64/a64_enc.c \
	riscv64/rv_enc.c \
	i386/i386_enc.c \
	ppc/ppc_bits.c \
	ppc/ppc_enc.c \
	m68k/m68k_enc.c \
	arm64/a64_bits.c

ld_SRCS := \
	lib/zc_diag.c \
	lib/zc_elfr.c \
	lib/zc_elfw.c \
	lib/zc_file.c \
	lib/zc_float.c \
	lib/zc_hash.c \
	lib/zc_mem.c \
	lib/zc_num.c \
	lib/zc_obj.c \
	lib/zc_str.c \
	lib/zc_target.c \
	lib/zc_vec.c \
	ld/ld_archive.c \
	ld/ld_dyn.c \
	ld/ld_input.c \
	ld/ld_layout.c \
	ld/ld_link.c \
	ld/ld_out.c \
	ld/ld_reloc.c \
	ld/ld_sym.c \
	ld/ld_tls.c \
	ld/ld_main.c \
	x86_64/x64_reloc.c \
	arm64/a64_reloc.c \
	riscv64/rv_reloc.c \
	i386/i386_reloc.c \
	ppc/p32_reloc.c \
	ppc/p64_reloc.c \
	ppc/ppc_bits.c \
	m68k/m68k_reloc.c \
	arm64/a64_bits.c

cc_INSTALL_DIR := usr/bin
c89_INSTALL_DIR := usr/bin
c99_INSTALL_DIR := usr/bin
c17_INSTALL_DIR := usr/bin
cpp_INSTALL_DIR := usr/bin
as_INSTALL_DIR := usr/bin
ld_INSTALL_DIR := usr/bin

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

#
# The platform's own target options: the platform's defaults.mk names them in
# ZCC_DEFAULT_TARGET_FLAGS (the target, the CPU level and the floating point
# its programs are built with), and the driver reads them before the command
# line, so that a cc built for a platform makes that platform's code unless
# told otherwise.  A platform that names none builds the driver with no
# default options.
#
ZCC_DEFAULT_TARGET_FLAGS = $(strip $(shell sed -n 's/^ZCC_DEFAULT_TARGET_FLAGS *:= *//p' \
	'$(REPO_ROOT)/mk/platform-$(PLATFORM)/defaults.mk' 2>/dev/null))
ifneq ($(ZCC_DEFAULT_TARGET_FLAGS),)
STANDALONE_PROGRAM_CFLAGS += -DCCD_DEFAULT_MACHINE_FLAGS="\"$(ZCC_DEFAULT_TARGET_FLAGS)\""
endif

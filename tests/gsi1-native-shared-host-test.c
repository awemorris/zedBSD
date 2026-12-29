/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host checks for GSI1 native compute lowering:
 *  - dynamic local memory detection (shared_bytes == 0 with SPACE_SHARED
 *    raw instructions) and agreement with GPU_NATIVE_PROGRAM_SHARED;
 *  - padded barrier-in-loop global raw loads and atomics masking off
 *    surplus lanes while preserving shared-space and non-loop-barrier code;
 *  - rejection of unsupported native ABI versions and invalid raw atomics.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/compiler/ir.h"
#include "drivers/gpu/ghci/compiler/gsi1-abi.h"
#include "drivers/gpu/ghci/compiler/gsi1-compile.h"
#include "drivers/gpu/ghci/compiler/gsi1_isa.h"
#include "userland/desktop/libopencl/front/ocl-front.h"
#include "userland/desktop/libopencl/native/ocl-native.h"
#include <uapi/errno.h>
#include <uapi/gpu-native.h>

/* Count of checks run and failed. */
static int g_checks;
static int g_failures;

static void check_cond(const char *name, int ok);
static uint32_t inst_opcode(uint32_t w0);
static uint32_t inst_funct3(uint32_t w0);
static uint32_t inst_rs1(uint32_t w0, uint32_t w1);
static uint32_t inst_rs2(uint32_t w0, uint32_t w1);
static uint32_t inst_sub(uint32_t w1);
static void fill_gsi1_props(struct gpu_native_properties *props);
static void fill_gsi1_options(struct ghci_gsi1_options *opt);
static void scan_padding_operands(const struct ghci_gsi1_program *prog, int *uses_c2, int *uses_c3, int *uses_raw_lidx);
static void test_dynamic_shared_detection(void);
static void test_padded_loop_global_raw_masking(void);
static void test_non_loop_barrier_unchanged(void);
static void test_native_abi_and_atomic_validation(void);

/* Records one assertion outcome. */
static void
check_cond(
	const char *name,
	int ok)
{
	g_checks++;

	/* Prints failures immediately so logs pinpoint what broke. */
	if (!ok) {
		printf("FAIL %s\n", name);
		g_failures++;
	} else {
		printf("PASS %s\n", name);
	}
}

/* Extracts the 7-bit major opcode from GSI1 word0. */
static uint32_t
inst_opcode(
	uint32_t w0)
{
	return w0 & 0x7fU;
}

/* Extracts the 3-bit funct3 field from GSI1 word0. */
static uint32_t
inst_funct3(
	uint32_t w0)
{
	return (w0 >> GSI1_W0_FUNCT3_SHIFT) & 0x7U;
}

/* Extracts the 7-bit rs1 operand number from GSI1 word0 and word1. */
static uint32_t
inst_rs1(
	uint32_t w0,
	uint32_t w1)
{
	uint32_t low;
	uint32_t high;

	low = (w0 >> GSI1_W0_RS1_SHIFT) & 0x1fU;
	high = (w1 >> GSI1_W1_RS1_SHIFT) & 0x3U;
	return low | (high << 5);
}

/* Extracts the 7-bit rs2 operand number from GSI1 word0 and word1. */
static uint32_t
inst_rs2(
	uint32_t w0,
	uint32_t w1)
{
	uint32_t low;
	uint32_t high;

	low = (w0 >> GSI1_W0_RS2_SHIFT) & 0x1fU;
	high = (w1 >> GSI1_W1_RS2_SHIFT) & 0x3U;
	return low | (high << 5);
}

/* Extracts the 5-bit sub-operation field from GSI1 word1. */
static uint32_t
inst_sub(
	uint32_t w1)
{
	return (w1 >> GSI1_W1_SUB_SHIFT) & 0x1fU;
}

/* Fills a standard 32-bit GSI1 native properties record. */
static void
fill_gsi1_props(
	struct gpu_native_properties *props)
{
	memset(props, 0, sizeof(*props));
	props->version = GPU_NATIVE_VERSION;
	props->isa_family = GPU_NATIVE_ISA_GSI1;
	props->isa_version = 1U;
	props->abi_version = 1U;
	props->address_bits = 32U;
	props->max_registers = 63U;
	props->lane_widths = 32U;
	props->hardware_lanes = 64U;
	props->max_local_invocations = 64U;
	props->max_local_size[0] = 64U;
	props->max_local_size[1] = 64U;
	props->max_local_size[2] = 64U;
	props->max_group_count[0] = 65535U;
	props->max_group_count[1] = 65535U;
	props->max_group_count[2] = 65535U;
	props->max_shared_bytes = 16384U;
	props->max_push_bytes = 1024U;
	props->max_code_bytes = 65536U;
	props->max_scratch_bytes = 65536U;
	props->watchdog_ms = 10000U;
}

/* Fills default GSI1 compiler options for a 64-lane unit. */
static void
fill_gsi1_options(
	struct ghci_gsi1_options *opt)
{
	memset(opt, 0, sizeof(*opt));
	opt->registers = 63U;
	opt->unit_lanes = 64U;
}

/* Scans compiled GSI1 instructions for c2, c3 and raw lidx operand uses. */
static void
scan_padding_operands(
	const struct ghci_gsi1_program *prog,
	int *uses_c2,
	int *uses_c3,
	int *uses_raw_lidx)
{
	uint32_t idx;
	uint32_t count;
	uint32_t w0;
	uint32_t w1;
	uint32_t op;
	uint32_t rs1;
	uint32_t rs2;
	uint32_t c2_op;
	uint32_t c3_op;

	*uses_c2 = 0;
	*uses_c3 = 0;
	*uses_raw_lidx = 0;
	c2_op = GSI1_C(GSI1_ABI_NATIVE_LOCAL_XY);
	c3_op = GSI1_C(GSI1_ABI_NATIVE_LOCAL_ZN);
	count = prog->word_count / 2U;

	/* Checks rs1 and rs2 of every instruction that carries register operands. */
	for (idx = 0U; idx < count; idx++) {
		w0 = prog->words[idx * 2U];
		w1 = prog->words[idx * 2U + 1U];
		op = inst_opcode(w0);
		if (op == GSI1_OP_LUI)
			continue;
		rs1 = inst_rs1(w0, w1);
		rs2 = inst_rs2(w0, w1);
		if (rs1 == c2_op || (op == GSI1_OP_OP && rs2 == c2_op))
			*uses_c2 = 1;
		if (rs1 == c3_op || (op == GSI1_OP_OP && rs2 == c3_op))
			*uses_c3 = 1;
		if (rs1 == GSI1_LIDX || ((op == GSI1_OP_OP || op == GSI1_OP_STORE || op == GSI1_OP_CUSTOM0) && rs2 == GSI1_LIDX))
			*uses_raw_lidx = 1;
	}
}

/* Verifies dynamic local memory triggers GSI1 padding and GPU_NATIVE_PROGRAM_SHARED. */
static void
test_dynamic_shared_detection(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_inst insts[16];
	struct ghci_gsi1_options opt;
	struct ghci_gsi1_program *prog;
	struct ghci_gsi1_diagnostic diag;
	struct gpu_native_properties props;
	struct ocl_front_kernel_info info;
	const struct gpu_native_program *hdr;
	uint8_t *blob;
	size_t blob_bytes;
	char errbuf[256];
	uint32_t n;
	int uses_c2;
	int uses_c3;
	int uses_lidx;
	int rc;

	/* Builds a native kernel with shared_bytes == 0 and SPACE_SHARED raw ops. */
	memset(&ir, 0, sizeof(ir));
	memset(insts, 0, sizeof(insts));
	n = 0U;
	ir.stage = DRV_GPU_STAGE_COMPUTE;
	ir.native_abi = 1U;
	ir.push_bytes = 64U;
	ir.shared_bytes = 0U;
	ir.uses_barrier = 0U;

	insts[n].op = DRV_GPU_IR_LOAD_SYSTEM;
	insts[n].component = DRV_GPU_IR_SYSTEM_LOCAL_ID_X;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].immediate = 4U;
	insts[n].dst = 1U;
	n++;
	insts[n].op = DRV_GPU_IR_IMUL;
	insts[n].src[0] = 0U;
	insts[n].src[1] = 1U;
	insts[n].dst = 2U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].immediate = 0U;
	insts[n].dst = 3U;
	n++;
	insts[n].op = DRV_GPU_IR_STORE_RAW;
	insts[n].immediate = 4U;
	insts[n].location = DRV_GPU_IR_SPACE_SHARED;
	insts[n].src[0] = 2U;
	insts[n].src[1] = 3U;
	insts[n].src[2] = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_RAW;
	insts[n].immediate = 4U;
	insts[n].location = DRV_GPU_IR_SPACE_SHARED;
	insts[n].src[0] = 2U;
	insts[n].src[1] = 3U;
	insts[n].dst = 4U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_PUSH;
	insts[n].immediate = 48U;
	insts[n].dst = 5U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].src[0] = 5U;
	insts[n].src[1] = 2U;
	insts[n].dst = 6U;
	n++;
	insts[n].op = DRV_GPU_IR_STORE_RAW;
	insts[n].immediate = 4U;
	insts[n].location = DRV_GPU_IR_SPACE_GLOBAL;
	insts[n].src[0] = 6U;
	insts[n].src[1] = 3U;
	insts[n].src[2] = 4U;
	n++;

	ir.instructions = insts;
	ir.instruction_count = n;
	ir.value_count = 7U;

	/* Compiles directly with GSI1 and checks c2/c3 padding prologue and local ID derivation. */
	fill_gsi1_options(&opt);
	prog = NULL;
	memset(&diag, 0, sizeof(diag));
	rc = ghci_gsi1_compile_ir(&ir, &opt, &prog, &diag);
	check_cond("dyn_shared_compile_ok", rc == 0 && prog != NULL);
	if (prog != NULL) {
		scan_padding_operands(prog, &uses_c2, &uses_c3, &uses_lidx);
		check_cond("dyn_shared_reads_c2_local_xy", uses_c2 != 0);
		check_cond("dyn_shared_reads_c3_invocations", uses_c3 != 0);
		check_cond("dyn_shared_avoids_raw_lidx", uses_lidx == 0);
		ghci_gsi1_program_free(prog);
	}

	/* Packs via ocl_native_build_blob and verifies GPU_NATIVE_PROGRAM_SHARED agrees. */
	fill_gsi1_props(&props);
	memset(&info, 0, sizeof(info));
	info.push_bytes = 64U;
	info.shared_bytes = 0U;
	blob = NULL;
	blob_bytes = 0U;
	rc = ocl_native_build_blob(&ir, &info, &props, &blob, &blob_bytes, errbuf, sizeof(errbuf));
	check_cond("dyn_shared_blob_ok", rc == 0 && blob != NULL);
	if (blob != NULL) {
		hdr = (const struct gpu_native_program *)(const void *)blob;
		check_cond("dyn_shared_sets_program_shared_flag", (hdr->flags & GPU_NATIVE_PROGRAM_SHARED) != 0U);
		free(blob);
	}

	/* Verifies a native kernel with no shared memory sets neither padding nor the shared flag. */
	memset(insts, 0, sizeof(insts));
	n = 0U;
	insts[n].op = DRV_GPU_IR_LOAD_SYSTEM;
	insts[n].component = DRV_GPU_IR_SYSTEM_LOCAL_ID_X;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].immediate = 4U;
	insts[n].dst = 1U;
	n++;
	insts[n].op = DRV_GPU_IR_IMUL;
	insts[n].src[0] = 0U;
	insts[n].src[1] = 1U;
	insts[n].dst = 2U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].immediate = 0U;
	insts[n].dst = 3U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_PUSH;
	insts[n].immediate = 48U;
	insts[n].dst = 4U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].src[0] = 4U;
	insts[n].src[1] = 2U;
	insts[n].dst = 5U;
	n++;
	insts[n].op = DRV_GPU_IR_STORE_RAW;
	insts[n].immediate = 4U;
	insts[n].location = DRV_GPU_IR_SPACE_GLOBAL;
	insts[n].src[0] = 5U;
	insts[n].src[1] = 3U;
	insts[n].src[2] = 0U;
	n++;
	ir.instruction_count = n;
	ir.value_count = 6U;

	prog = NULL;
	memset(&diag, 0, sizeof(diag));
	rc = ghci_gsi1_compile_ir(&ir, &opt, &prog, &diag);
	check_cond("no_shared_compile_ok", rc == 0 && prog != NULL);
	if (prog != NULL) {
		scan_padding_operands(prog, &uses_c2, &uses_c3, &uses_lidx);
		check_cond("no_shared_omits_c2_c3", uses_c2 == 0 && uses_c3 == 0);
		check_cond("no_shared_uses_raw_lidx", uses_lidx != 0);
		ghci_gsi1_program_free(prog);
	}

	blob = NULL;
	blob_bytes = 0U;
	rc = ocl_native_build_blob(&ir, &info, &props, &blob, &blob_bytes, errbuf, sizeof(errbuf));
	check_cond("no_shared_blob_ok", rc == 0 && blob != NULL);
	if (blob != NULL) {
		hdr = (const struct gpu_native_program *)(const void *)blob;
		check_cond("no_shared_clears_program_shared_flag", (hdr->flags & GPU_NATIVE_PROGRAM_SHARED) == 0U);
		free(blob);
	}
}

/* Verifies padded barrier-in-loop global raw load and atomic mask off surplus lanes. */
static void
test_padded_loop_global_raw_masking(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_inst insts[32];
	struct ghci_gsi1_options opt;
	struct ghci_gsi1_program *prog;
	struct ghci_gsi1_diagnostic diag;
	uint32_t n;
	uint32_t idx;
	uint32_t count;
	uint32_t w0;
	uint32_t w1;
	uint32_t op;
	uint32_t f3;
	uint32_t sub;
	int narrowed;
	int global_lw_count;
	int unmasked_global_lw;
	int shared_lds_count;
	int unmasked_shared_lds;
	int global_atom_count;
	int unmasked_global_atom;
	int shared_atom_count;
	int shared_atom_has_preread;
	int saw_lds_since_bar;
	int rc;

	/* Builds a padded barrier-in-loop IR with global LOAD_RAW, global ATOMIC_RAW, and shared LOAD_RAW/ATOMIC_RAW. */
	memset(&ir, 0, sizeof(ir));
	memset(insts, 0, sizeof(insts));
	n = 0U;
	ir.stage = DRV_GPU_STAGE_COMPUTE;
	ir.native_abi = 1U;
	ir.push_bytes = 64U;
	ir.shared_bytes = 64U;
	ir.uses_barrier = 1U;

	insts[n].op = DRV_GPU_IR_LOAD_SYSTEM;
	insts[n].component = DRV_GPU_IR_SYSTEM_LOCAL_ID_X;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_PUSH;
	insts[n].immediate = 48U;
	insts[n].dst = 1U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].immediate = 0U;
	insts[n].dst = 2U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].immediate = 4U;
	insts[n].dst = 3U;
	n++;
	insts[n].op = DRV_GPU_IR_BOOL;
	insts[n].immediate = 0U;
	insts[n].dst = 4U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].immediate = 1U;
	insts[n].dst = 5U;
	n++;
	insts[n].op = DRV_GPU_IR_LOOP_BEGIN;
	n++;
	insts[n].op = DRV_GPU_IR_BARRIER;
	insts[n].immediate = DRV_GPU_IR_FENCE_SHARED;
	n++;
	insts[n].op = DRV_GPU_IR_IMUL;
	insts[n].src[0] = 0U;
	insts[n].src[1] = 3U;
	insts[n].dst = 6U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].src[0] = 1U;
	insts[n].src[1] = 6U;
	insts[n].dst = 7U;
	n++;
	/* Global LOAD_RAW inside loop. */
	insts[n].op = DRV_GPU_IR_LOAD_RAW;
	insts[n].immediate = 4U;
	insts[n].location = DRV_GPU_IR_SPACE_GLOBAL;
	insts[n].src[0] = 7U;
	insts[n].src[1] = 2U;
	insts[n].dst = 8U;
	n++;
	/* Global ATOMIC_RAW whose result is used. */
	insts[n].op = DRV_GPU_IR_ATOMIC_RAW;
	insts[n].immediate = DRV_GPU_IR_ATOMIC_ADD;
	insts[n].location = DRV_GPU_IR_SPACE_GLOBAL;
	insts[n].src[0] = 7U;
	insts[n].src[1] = 2U;
	insts[n].src[2] = 5U;
	insts[n].dst = 9U;
	n++;
	/* Shared LOAD_RAW and ATOMIC_RAW (must retain existing shared-space behavior). */
	insts[n].op = DRV_GPU_IR_LOAD_RAW;
	insts[n].immediate = 4U;
	insts[n].location = DRV_GPU_IR_SPACE_SHARED;
	insts[n].src[0] = 6U;
	insts[n].src[1] = 2U;
	insts[n].dst = 10U;
	n++;
	insts[n].op = DRV_GPU_IR_ATOMIC_RAW;
	insts[n].immediate = DRV_GPU_IR_ATOMIC_ADD;
	insts[n].location = DRV_GPU_IR_SPACE_SHARED;
	insts[n].src[0] = 6U;
	insts[n].src[1] = 2U;
	insts[n].src[2] = 5U;
	insts[n].dst = 11U;
	n++;
	/* Combines all four loaded values and writes to global output. */
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].src[0] = 8U;
	insts[n].src[1] = 9U;
	insts[n].dst = 12U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].src[0] = 10U;
	insts[n].src[1] = 11U;
	insts[n].dst = 13U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].src[0] = 12U;
	insts[n].src[1] = 13U;
	insts[n].dst = 14U;
	n++;
	insts[n].op = DRV_GPU_IR_STORE_RAW;
	insts[n].immediate = 4U;
	insts[n].location = DRV_GPU_IR_SPACE_GLOBAL;
	insts[n].src[0] = 7U;
	insts[n].src[1] = 2U;
	insts[n].src[2] = 14U;
	n++;
	insts[n].op = DRV_GPU_IR_LOOP_END;
	insts[n].src[0] = 4U;
	n++;

	ir.instructions = insts;
	ir.instruction_count = n;
	ir.value_count = 15U;

	/* Compiles and walks EXEC narrowing across lw, lds and atom instructions. */
	fill_gsi1_options(&opt);
	prog = NULL;
	memset(&diag, 0, sizeof(diag));
	rc = ghci_gsi1_compile_ir(&ir, &opt, &prog, &diag);
	check_cond("padded_loop_compile_ok", rc == 0 && prog != NULL);
	if (prog == NULL)
		return;

	narrowed = 0;
	global_lw_count = 0;
	unmasked_global_lw = 0;
	shared_lds_count = 0;
	unmasked_shared_lds = 0;
	global_atom_count = 0;
	unmasked_global_atom = 0;
	shared_atom_count = 0;
	shared_atom_has_preread = 0;
	saw_lds_since_bar = 0;
	count = prog->word_count / 2U;

	/* Tracks EXEC save/and/set around every global and shared memory instruction. */
	for (idx = 0U; idx < count; idx++) {
		w0 = prog->words[idx * 2U];
		w1 = prog->words[idx * 2U + 1U];
		op = inst_opcode(w0);
		f3 = inst_funct3(w0);
		sub = inst_sub(w1);

		if (op == GSI1_OP_CUSTOM3 && f3 == GSI1_F3_EXEC) {
			if (sub == GSI1_EXEC_AND)
				narrowed = 1;
			else if (sub == GSI1_EXEC_SET)
				narrowed = 0;
		} else if (op == GSI1_OP_CUSTOM0 && f3 == GSI1_F3_BAR) {
			saw_lds_since_bar = 0;
		} else if (op == GSI1_OP_LOAD && f3 == GSI1_F3_LW) {
			global_lw_count++;
			if (narrowed == 0)
				unmasked_global_lw++;
		} else if (op == GSI1_OP_CUSTOM0 && f3 == GSI1_F3_LDS) {
			shared_lds_count++;
			saw_lds_since_bar++;
			if (narrowed == 0)
				unmasked_shared_lds++;
		} else if (op == GSI1_OP_CUSTOM0 && f3 == GSI1_F3_ATOM) {
			if ((sub & GSI1_ATOM_SHARED) != 0U) {
				shared_atom_count++;
				if (saw_lds_since_bar >= 2)
					shared_atom_has_preread = 1;
			} else {
				global_atom_count++;
				if (narrowed == 0)
					unmasked_global_atom++;
			}
		}
	}

	/* Exactly one global lw (from LOAD_RAW, not from ATOMIC_RAW pre-read) and zero unmasked global reads. */
	check_cond("padded_loop_no_atomic_global_preread", global_lw_count == 1);
	check_cond("padded_loop_global_lw_masked", unmasked_global_lw == 0);
	check_cond("padded_loop_global_atom_masked", global_atom_count == 1 && unmasked_global_atom == 0);
	/* Shared side preserves unmasked lds (for LOAD_RAW and ATOMIC_RAW pre-read). */
	check_cond("padded_loop_shared_lds_unchanged", shared_lds_count == 2 && unmasked_shared_lds == 2);
	check_cond("padded_loop_shared_atom_preread_unchanged", shared_atom_count == 1 && shared_atom_has_preread == 1);

	ghci_gsi1_program_free(prog);
}

/* Verifies a padded kernel without a barrier in a loop masks only once in its prologue. */
static void
test_non_loop_barrier_unchanged(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_inst insts[16];
	struct ghci_gsi1_options opt;
	struct ghci_gsi1_program *prog;
	struct ghci_gsi1_diagnostic diag;
	uint32_t n;
	uint32_t idx;
	uint32_t count;
	uint32_t w0;
	uint32_t w1;
	int exec_and_count;
	int exec_save_count;
	int rc;

	/* Builds a shared-memory native kernel with a top-level barrier outside any loop. */
	memset(&ir, 0, sizeof(ir));
	memset(insts, 0, sizeof(insts));
	n = 0U;
	ir.stage = DRV_GPU_STAGE_COMPUTE;
	ir.native_abi = 1U;
	ir.push_bytes = 64U;
	ir.shared_bytes = 64U;
	ir.uses_barrier = 1U;

	insts[n].op = DRV_GPU_IR_LOAD_SYSTEM;
	insts[n].component = DRV_GPU_IR_SYSTEM_LOCAL_ID_X;
	insts[n].dst = 0U;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_PUSH;
	insts[n].immediate = 48U;
	insts[n].dst = 1U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].immediate = 0U;
	insts[n].dst = 2U;
	n++;
	insts[n].op = DRV_GPU_IR_ICONST;
	insts[n].immediate = 4U;
	insts[n].dst = 3U;
	n++;
	insts[n].op = DRV_GPU_IR_IMUL;
	insts[n].src[0] = 0U;
	insts[n].src[1] = 3U;
	insts[n].dst = 4U;
	n++;
	insts[n].op = DRV_GPU_IR_IADD;
	insts[n].src[0] = 1U;
	insts[n].src[1] = 4U;
	insts[n].dst = 5U;
	n++;
	insts[n].op = DRV_GPU_IR_BARRIER;
	insts[n].immediate = DRV_GPU_IR_FENCE_SHARED;
	n++;
	insts[n].op = DRV_GPU_IR_LOAD_RAW;
	insts[n].immediate = 4U;
	insts[n].location = DRV_GPU_IR_SPACE_GLOBAL;
	insts[n].src[0] = 5U;
	insts[n].src[1] = 2U;
	insts[n].dst = 6U;
	n++;
	insts[n].op = DRV_GPU_IR_STORE_RAW;
	insts[n].immediate = 4U;
	insts[n].location = DRV_GPU_IR_SPACE_GLOBAL;
	insts[n].src[0] = 5U;
	insts[n].src[1] = 2U;
	insts[n].src[2] = 6U;
	n++;

	ir.instructions = insts;
	ir.instruction_count = n;
	ir.value_count = 7U;

	/* Expects one prologue exec.and and zero per-access exec.save. */
	fill_gsi1_options(&opt);
	prog = NULL;
	memset(&diag, 0, sizeof(diag));
	rc = ghci_gsi1_compile_ir(&ir, &opt, &prog, &diag);
	check_cond("non_loop_barrier_compile_ok", rc == 0 && prog != NULL);
	if (prog == NULL)
		return;

	exec_and_count = 0;
	exec_save_count = 0;
	count = prog->word_count / 2U;
	for (idx = 0U; idx < count; idx++) {
		w0 = prog->words[idx * 2U];
		w1 = prog->words[idx * 2U + 1U];
		if (inst_opcode(w0) == GSI1_OP_CUSTOM3 && inst_funct3(w0) == GSI1_F3_EXEC) {
			if (inst_sub(w1) == GSI1_EXEC_AND)
				exec_and_count++;
			else if (inst_sub(w1) == GSI1_EXEC_SAVE)
				exec_save_count++;
		}
	}
	check_cond("non_loop_barrier_single_prologue_exec_and", exec_and_count == 1 && exec_save_count == 0);
	ghci_gsi1_program_free(prog);
}

/* Verifies unsupported native_abi versions and invalid ATOMIC_RAW immediates are refused. */
static void
test_native_abi_and_atomic_validation(void)
{
	struct drv_gpu_shader_ir ir;
	struct drv_gpu_shader_ir_inst insts[8];
	struct ghci_gsi1_options opt;
	struct ghci_gsi1_program *prog;
	struct ghci_gsi1_diagnostic diag;
	int rc;

	/* Unknown native_abi version 2 must be refused with ENOTSUP. */
	memset(&ir, 0, sizeof(ir));
	memset(insts, 0, sizeof(insts));
	ir.stage = DRV_GPU_STAGE_COMPUTE;
	ir.native_abi = 2U;
	ir.push_bytes = 48U;
	ir.instructions = insts;
	ir.instruction_count = 0U;
	ir.value_count = 0U;

	fill_gsi1_options(&opt);
	prog = NULL;
	memset(&diag, 0, sizeof(diag));
	rc = ghci_gsi1_compile_ir(&ir, &opt, &prog, &diag);
	check_cond("unsupported_native_abi_refused", rc == ENOTSUP && prog == NULL);
	if (prog != NULL)
		ghci_gsi1_program_free(prog);

	/* Invalid ATOMIC_RAW immediate must be refused with EINVAL during instruction checking. */
	memset(&ir, 0, sizeof(ir));
	memset(insts, 0, sizeof(insts));
	ir.stage = DRV_GPU_STAGE_COMPUTE;
	ir.native_abi = 1U;
	ir.push_bytes = 64U;
	insts[0].op = DRV_GPU_IR_LOAD_PUSH;
	insts[0].immediate = 48U;
	insts[0].dst = 0U;
	insts[1].op = DRV_GPU_IR_ICONST;
	insts[1].immediate = 0U;
	insts[1].dst = 1U;
	insts[2].op = DRV_GPU_IR_ICONST;
	insts[2].immediate = 1U;
	insts[2].dst = 2U;
	insts[3].op = DRV_GPU_IR_ATOMIC_RAW;
	insts[3].immediate = 99U;
	insts[3].location = DRV_GPU_IR_SPACE_GLOBAL;
	insts[3].src[0] = 0U;
	insts[3].src[1] = 1U;
	insts[3].src[2] = 2U;
	insts[3].dst = 3U;
	ir.instructions = insts;
	ir.instruction_count = 4U;
	ir.value_count = 4U;

	prog = NULL;
	memset(&diag, 0, sizeof(diag));
	rc = ghci_gsi1_compile_ir(&ir, &opt, &prog, &diag);
	check_cond("invalid_atomic_raw_immediate_refused", rc == EINVAL && prog == NULL);
	if (prog != NULL)
		ghci_gsi1_program_free(prog);
}

/* Runs every GSI1 native compute compiler check and reports summary counts. */
int
main(void)
{
	test_dynamic_shared_detection();
	test_padded_loop_global_raw_masking();
	test_non_loop_barrier_unchanged();
	test_native_abi_and_atomic_validation();

	printf("gsi1-native-shared-host-test: %d passed, %d failed\n", g_checks - g_failures, g_failures);
	if (g_failures != 0)
		return 1;
	return 0;
}

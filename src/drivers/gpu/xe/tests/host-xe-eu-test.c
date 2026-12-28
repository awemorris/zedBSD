/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the xe driver's EU encoder (compiler/eu.c): every emitter
 * encodes into one kernel, which is written out for a disassembler, and the
 * operands the layout cannot say are refused.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=gnu99 -Wall -Wextra -Werror -I include -DHAL_ARCH_AMD64 \
 *       src/drivers/gpu/xe/tests/host-xe-eu-test.c -o build/tmp/host-xe-eu-test
 *   build/tmp/host-xe-eu-test
 *   build/tmp/host-xe-eu-test OUT.bin
 *   build/tmp/host-xe-eu-test -gen125 OUT.bin
 *
 * Without an argument both targets' kernels are encoded and every refusal is
 * checked, and nothing is written.  OUT.bin is the kernel, sixteen bytes to an instruction; read it with a
 * disassembler of the target and compare the listing with the one the
 * test's cases mean.  Without an option the target is Xe2 and the cases are
 * in emit_kernel(), in order.  With -gen125 the target is Gen12.5 and the
 * cases are in emit_alu_kernel() and then emit_message_kernel(), in order:
 * the arithmetic and control instructions of the Xe2 kernel, and after them
 * its math, message and sync cases in the same order, in the scoreboard
 * forms of this target.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The kernel's allocator, on the host. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

void
kern_free(
	void *pointer)
{
	free(pointer);
}

#include "../compiler/eu.c"

/* A one-dword message descriptor: one payload register, one reply register. */
#define TEST_DESC_ONE_ONE	((1U << XE_EU_DESC_MLEN_SHIFT) | (1U << XE_EU_DESC_RLEN_SHIFT))

/* A message descriptor with two payload registers and no reply. */
#define TEST_DESC_TWO_NONE	(2U << XE_EU_DESC_MLEN_SHIFT)

/* An extended descriptor whose second payload is two registers long. */
#define TEST_EX_DESC_TWO	(2U << 6)

/* A shared function number a SEND can address (the largest one). */
#define TEST_SFID		0x0eU

/* The float 1.0 and 2.0, as bits. */
#define TEST_FLOAT_ONE		0x3f800000U
#define TEST_FLOAT_TWO		0x40000000U

/* How many checks failed. */
static unsigned failures;

static void check(int condition, const char *what);
static void emit_kernel(struct xe_eu_buf *buffer);
static void emit_alu_kernel(struct xe_eu_buf *buffer);
static void emit_message_kernel(struct xe_eu_buf *buffer);
static void check_refusals(void);
static int refused(int which);
static void check_refusals_gen125(void);
static int gen125_case(int which, int *expected);
static void check_no_layout_target(void);
static int run_target(int gen125, const char *path);

/* Encodes the kernels, writes one out when asked and checks the refusals. */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* Without an argument both targets are checked and nothing is written. */
	if (argc == 1) {
		error = run_target(0, NULL);
		if (error != 0)
			return error;
		return run_target(1, NULL);
	}

	/* The target is Xe2, or Gen12.5 when -gen125 comes first; the output file is the last argument. */
	if (argc == 2)
		return run_target(0, argv[1]);
	if (argc == 3 && strcmp(argv[1], "-gen125") == 0)
		return run_target(1, argv[2]);

	fprintf(stderr, "usage: host-xe-eu-test [[-gen125] OUT.bin]\n");
	return 2;
}

/*
 * Encodes every case of one target's kernel, writes it to `path` unless it
 * is NULL, checks the target's refusals and reports the result: 0, or 1.
 */
static int
run_target(
	int gen125,
	const char *path)
{
	struct xe_eu_buf buffer;
	const uint32_t *words;
	size_t bytes;
	size_t written;
	FILE *out;

	/* Encodes every case of the target's kernel into one kernel. */
	if (gen125 != 0) {
		drv_xe_eu_init(&buffer, &xe_eu_target_gen125);
		emit_alu_kernel(&buffer);
		emit_message_kernel(&buffer);
	} else {
		drv_xe_eu_init(&buffer, &xe_eu_target_xe2);
		emit_kernel(&buffer);
	}
	check(buffer.error == 0, "every case of the kernel encodes");
	words = drv_xe_eu_data(&buffer, &bytes);
	check(bytes != 0U && bytes % 16U == 0U, "the kernel is whole instructions");

	/* Writes the kernel for the disassembler. */
	if (path != NULL) {
		out = fopen(path, "wb");
		if (out == NULL) {
			perror(path);
			return 1;
		}
		written = fwrite(words, 1U, bytes, out);
		check(written == bytes, "the kernel is written");
		fclose(out);
	}
	drv_xe_eu_free(&buffer);

	/* The operands the layout cannot say. */
	if (gen125 != 0) {
		check_refusals_gen125();
		check_no_layout_target();
	} else {
		check_refusals();
	}

	/* Reports the result. */
	if (failures != 0U) {
		printf("host-xe-eu-test: FAIL (%u)\n", failures);
		return 1;
	}
	printf("host-xe-eu-test: PASS, %zu instructions\n", bytes / 16U);
	return 0;
}

/* Counts and reports one failed check. */
static void
check(
	int condition,
	const char *what)
{
	/* A failed check is printed and counted. */
	if (condition == 0) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

/*
 * Encodes one or more cases of every emitter, in the order the expected
 * listing has them.
 */
static void
emit_kernel(
	struct xe_eu_buf *buffer)
{
	struct xe_eu_reg scalar;
	struct xe_eu_lsc lsc;
	uint32_t descriptor;
	uint32_t loop;
	uint32_t if_position;
	uint32_t endif_position;
	uint32_t while_position;

	/* Moves: whole registers, all channels outside the mask, one odd byte. */
	drv_xe_eu_mov(buffer, drv_xe_eu_grf(10), drv_xe_eu_grf(2));
	drv_xe_eu_mov(buffer, drv_xe_eu_grf_ud(11), drv_xe_eu_imm_ud(0x12345678U));
	drv_xe_eu_mov_all(buffer, drv_xe_eu_grf_ud(12), drv_xe_eu_imm_ud(0U));
	drv_xe_eu_mov_scalar(buffer,
			     drv_xe_eu_grf_region(13, 3, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_1),
			     drv_xe_eu_grf_region(14, 61, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0));
	drv_xe_eu_mov(buffer,
		      drv_xe_eu_grf_region(15, 0, XE_EU_TYPE_UW, XE_EU_VSTRIDE_16, XE_EU_WIDTH_16, XE_EU_HSTRIDE_1),
		      drv_xe_eu_imm_v(0x11001010U));

	/* Two sources: arithmetic, logic, shifts, modifiers and an immediate. */
	drv_xe_eu_alu2(buffer, XE_EU_ADD, drv_xe_eu_grf(16), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	drv_xe_eu_alu2(buffer, XE_EU_ADD, drv_xe_eu_grf(16), drv_xe_eu_negate(drv_xe_eu_grf(2)), drv_xe_eu_abs(drv_xe_eu_grf(4)));
	drv_xe_eu_alu2(buffer, XE_EU_MUL, drv_xe_eu_grf(17), drv_xe_eu_grf(3), drv_xe_eu_imm_f(TEST_FLOAT_TWO));
	drv_xe_eu_alu2(buffer, XE_EU_AND, drv_xe_eu_grf_ud(18), drv_xe_eu_grf_ud(5), drv_xe_eu_grf_ud(6));
	drv_xe_eu_alu2(buffer, XE_EU_OR, drv_xe_eu_grf_ud(18), drv_xe_eu_grf_ud(5), drv_xe_eu_imm_ud(0xffU));
	drv_xe_eu_alu2(buffer, XE_EU_XOR, drv_xe_eu_grf_ud(18), drv_xe_eu_grf_ud(5), drv_xe_eu_grf_ud(6));
	drv_xe_eu_alu2(buffer, XE_EU_SHL, drv_xe_eu_grf_ud(19), drv_xe_eu_grf_ud(5), drv_xe_eu_imm_ud(4U));
	drv_xe_eu_alu2(buffer, XE_EU_SHR, drv_xe_eu_grf_ud(19), drv_xe_eu_grf_ud(5), drv_xe_eu_imm_ud(4U));
	drv_xe_eu_alu2(buffer, XE_EU_ASR, drv_xe_eu_grf_d(19), drv_xe_eu_grf_d(5), drv_xe_eu_imm_d(4U));
	drv_xe_eu_alu2(buffer, XE_EU_MUL, drv_xe_eu_grf_d(20), drv_xe_eu_grf_d(5), drv_xe_eu_grf_uw_half(6, 1));
	drv_xe_eu_alu2_masked(buffer, XE_EU_FLAG_F1_1, XE_EU_ADD, drv_xe_eu_grf_ud(21), drv_xe_eu_grf_ud(21), drv_xe_eu_imm_ud(1U));
	drv_xe_eu_alu2_scalar(buffer,
			      XE_EU_AND,
			      drv_xe_eu_grf_region(22, 8, XE_EU_TYPE_UD, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_1),
			      drv_xe_eu_grf_region(0, 12, XE_EU_TYPE_UD, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0),
			      drv_xe_eu_imm_ud(0xfU));
	drv_xe_eu_alu2_four(buffer,
			    XE_EU_ADD,
			    drv_xe_eu_grf_region(23, 16, XE_EU_TYPE_F, XE_EU_VSTRIDE_4, XE_EU_WIDTH_4, XE_EU_HSTRIDE_1),
			    drv_xe_eu_grf_region(2, 16, XE_EU_TYPE_F, XE_EU_VSTRIDE_4, XE_EU_WIDTH_4, XE_EU_HSTRIDE_1),
			    drv_xe_eu_negate(drv_xe_eu_grf_region(3, 16, XE_EU_TYPE_F, XE_EU_VSTRIDE_4, XE_EU_WIDTH_4, XE_EU_HSTRIDE_1)));

	/* One source. */
	drv_xe_eu_alu1(buffer, XE_EU_NOT, drv_xe_eu_grf_ud(24), drv_xe_eu_grf_ud(5));
	drv_xe_eu_alu1(buffer, XE_EU_RNDD, drv_xe_eu_grf(24), drv_xe_eu_grf(2));
	drv_xe_eu_alu1(buffer, XE_EU_FRC, drv_xe_eu_grf(24), drv_xe_eu_grf(2));
	drv_xe_eu_alu1(buffer, XE_EU_RNDZ, drv_xe_eu_grf(24), drv_xe_eu_grf(2));
	drv_xe_eu_alu1(buffer, XE_EU_RNDE, drv_xe_eu_grf(24), drv_xe_eu_grf(2));

	/* Comparisons, selections and flags. */
	drv_xe_eu_cmp(buffer, XE_EU_COND_LT, XE_EU_FLAG_F1_0, 0, drv_xe_eu_null(), drv_xe_eu_grf(2), drv_xe_eu_imm_f(TEST_FLOAT_ONE));
	drv_xe_eu_cmp(buffer, XE_EU_COND_NE, XE_EU_FLAG_F0_0, 1, drv_xe_eu_grf_d(25), drv_xe_eu_grf_d(5), drv_xe_eu_grf_d(6));
	drv_xe_eu_minmax(buffer, XE_EU_COND_LT, drv_xe_eu_grf(26), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	drv_xe_eu_minmax(buffer, XE_EU_COND_GE, drv_xe_eu_grf(26), drv_xe_eu_grf(2), drv_xe_eu_imm_f(0U));
	drv_xe_eu_select(buffer, XE_EU_FLAG_F1_0, drv_xe_eu_grf(27), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	drv_xe_eu_flag_load(buffer, XE_EU_FLAG_F0_1, 1, 14);
	drv_xe_eu_flag_clear(buffer, XE_EU_FLAG_F1_1);
	drv_xe_eu_flag_store(buffer, XE_EU_FLAG_F1_0, 28, 4);

	/* Multiply-add: whole registers, a negated addend, a replicated factor. */
	scalar = drv_xe_eu_grf_scalar(1, 4);
	drv_xe_eu_mad(buffer, drv_xe_eu_grf(29), drv_xe_eu_negate(drv_xe_eu_grf(2)), drv_xe_eu_grf(3), scalar);
	drv_xe_eu_mad(buffer, drv_xe_eu_grf(29), drv_xe_eu_grf(2), scalar, drv_xe_eu_abs(drv_xe_eu_grf(4)));

	/* Math, in order on Xe2. */
	drv_xe_eu_math(buffer, XE_EU_MATH_INV, drv_xe_eu_grf(30), drv_xe_eu_grf(2), drv_xe_eu_null());
	drv_xe_eu_math(buffer, XE_EU_MATH_SQRT, drv_xe_eu_grf(30), drv_xe_eu_abs(drv_xe_eu_grf(2)), drv_xe_eu_null());
	drv_xe_eu_math(buffer, XE_EU_MATH_INT_QUOTIENT, drv_xe_eu_grf_d(31), drv_xe_eu_grf_d(5), drv_xe_eu_grf_d(6));

	/* Messages: each form, and the token's wait after it. */
	drv_xe_eu_send(buffer, drv_xe_eu_grf_ud(40), drv_xe_eu_grf_ud(50), drv_xe_eu_null(), TEST_SFID, TEST_DESC_ONE_ONE, 0U, 0, 0);
	drv_xe_eu_send(buffer, drv_xe_eu_null(), drv_xe_eu_grf_ud(50), drv_xe_eu_grf_ud(52), TEST_SFID, TEST_DESC_TWO_NONE, TEST_EX_DESC_TWO, 0, 0);
	drv_xe_eu_send_masked(buffer, XE_EU_FLAG_F0_1, drv_xe_eu_null(), drv_xe_eu_grf_ud(50), drv_xe_eu_null(), TEST_SFID, TEST_DESC_TWO_NONE, 0U, 1, 0);
	drv_xe_eu_send_all(buffer, drv_xe_eu_grf_ud(41), drv_xe_eu_grf_ud(50), drv_xe_eu_null(), TEST_SFID, TEST_DESC_ONE_ONE, 0U);
	drv_xe_eu_send_scalar(buffer, drv_xe_eu_grf_ud(42), drv_xe_eu_grf_ud(50), TEST_SFID, TEST_DESC_ONE_ONE);

	/* LSC messages: an A64 gather, a vec4 store to a binding table entry, a shared-memory atomic, a block load and a fence. */
	lsc.opcode = XE_EU_LSC_OP_LOAD;
	lsc.addr_type = XE_EU_LSC_ADDR_FLAT;
	lsc.addr_size = XE_EU_LSC_ADDR_A64;
	lsc.data_size = XE_EU_LSC_DATA_D32;
	lsc.vector = 1U;
	lsc.transpose = 0U;
	lsc.cache = XE2_EU_LSC_CACHE_DEFAULT;
	lsc.payload = 2U;
	lsc.reply = 1U;
	descriptor = drv_xe_eu_lsc_desc(buffer, &lsc);
	drv_xe_eu_send(buffer, drv_xe_eu_grf_ud(43), drv_xe_eu_grf_ud(50), drv_xe_eu_null(), XE_EU_SFID_UGM, descriptor, 0U, 0, 0);
	lsc.opcode = XE_EU_LSC_OP_STORE;
	lsc.addr_type = XE_EU_LSC_ADDR_BTI;
	lsc.addr_size = XE_EU_LSC_ADDR_A32;
	lsc.vector = 4U;
	lsc.cache = XE2_EU_LSC_STORE_L1UC_L3WB;
	lsc.payload = 1U;
	lsc.reply = 0U;
	descriptor = drv_xe_eu_lsc_desc(buffer, &lsc);
	drv_xe_eu_send(buffer,
		       drv_xe_eu_null(),
		       drv_xe_eu_grf_ud(50),
		       drv_xe_eu_grf_ud(52),
		       XE_EU_SFID_UGM,
		       descriptor,
		       (5U << XE_EU_LSC_EX_DESC_BTI_SHIFT) | (4U << XE_EU_EX_DESC_SRC1_LEN_SHIFT),
		       0,
		       0);
	lsc.opcode = XE_EU_LSC_OP_ATOMIC_ADD;
	lsc.addr_type = XE_EU_LSC_ADDR_FLAT;
	lsc.vector = 1U;
	lsc.cache = XE2_EU_LSC_CACHE_DEFAULT;
	lsc.reply = 1U;
	descriptor = drv_xe_eu_lsc_desc(buffer, &lsc);
	drv_xe_eu_send(buffer,
		       drv_xe_eu_grf_ud(44),
		       drv_xe_eu_grf_ud(50),
		       drv_xe_eu_grf_ud(52),
		       XE_EU_SFID_SLM,
		       descriptor,
		       1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
		       0,
		       0);
	lsc.opcode = XE_EU_LSC_OP_LOAD;
	lsc.vector = 8U;
	lsc.transpose = 1U;
	lsc.cache = XE2_EU_LSC_LOAD_L1C_L3C;
	descriptor = drv_xe_eu_lsc_desc(buffer, &lsc);
	drv_xe_eu_send_scalar(buffer, drv_xe_eu_grf_ud(45), drv_xe_eu_grf_ud(50), XE_EU_SFID_UGM, descriptor);
	descriptor = drv_xe_eu_lsc_fence_desc(buffer, XE_EU_LSC_FENCE_GPU, XE_EU_LSC_FLUSH_NONE, 1U, 1U);
	drv_xe_eu_send_scalar(buffer, drv_xe_eu_grf_ud(46), drv_xe_eu_grf_ud(0), XE_EU_SFID_UGM, descriptor);

	/* Syncs and a no-op. */
	drv_xe_eu_sync_function(buffer, XE_EU_SYNC_BAR);
	drv_xe_eu_sync_function(buffer, XE_EU_SYNC_ALLWR);
	drv_xe_eu_nop(buffer);

	/* A loop holding an IF without an ELSE whose ENDIF jumps to the WHILE. */
	loop = drv_xe_eu_position(buffer);
	drv_xe_eu_cmp(buffer, XE_EU_COND_GT, XE_EU_FLAG_F0_0, 0, drv_xe_eu_null(), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	if_position = drv_xe_eu_if(buffer, XE_EU_FLAG_F0_0);
	drv_xe_eu_alu2(buffer, XE_EU_ADD, drv_xe_eu_grf(2), drv_xe_eu_grf(2), drv_xe_eu_imm_f(TEST_FLOAT_ONE));
	endif_position = drv_xe_eu_endif(buffer);
	drv_xe_eu_patch_if(buffer, if_position, endif_position);
	drv_xe_eu_cmp(buffer, XE_EU_COND_LE, XE_EU_FLAG_F1_0, 0, drv_xe_eu_null(), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	while_position = drv_xe_eu_position(buffer);
	drv_xe_eu_while(buffer, XE_EU_FLAG_F1_0, loop);
	drv_xe_eu_patch_endif(buffer, endif_position, while_position);

	/* The thread's end. */
	drv_xe_eu_send_all_end(buffer, drv_xe_eu_grf_ud(127), TEST_SFID, 1U << XE_EU_DESC_MLEN_SHIFT);
}

/*
 * Encodes the cases of the Gen12.5 kernel, in the order the expected
 * listing has them: the arithmetic, comparison, flag, multiply-add and
 * branch cases of emit_kernel() with their subregisters within a 32-byte
 * register.  The math, the messages and the syncs follow in
 * emit_message_kernel().
 */
static void
emit_alu_kernel(
	struct xe_eu_buf *buffer)
{
	struct xe_eu_reg scalar;
	uint32_t loop;
	uint32_t if_position;
	uint32_t endif_position;
	uint32_t while_position;

	/* Moves: whole registers, all channels outside the mask, one odd byte, one quad. */
	drv_xe_eu_mov(buffer, drv_xe_eu_grf(10), drv_xe_eu_grf(2));
	drv_xe_eu_mov(buffer, drv_xe_eu_grf_ud(11), drv_xe_eu_imm_ud(0x12345678U));
	drv_xe_eu_mov_all(buffer, drv_xe_eu_grf_ud(12), drv_xe_eu_imm_ud(0U));
	drv_xe_eu_mov_scalar(buffer,
			     drv_xe_eu_grf_region(13, 3, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_1),
			     drv_xe_eu_grf_region(14, 29, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0));
	drv_xe_eu_mov_four(buffer,
			   drv_xe_eu_grf_region(13, 16, XE_EU_TYPE_F, XE_EU_VSTRIDE_4, XE_EU_WIDTH_4, XE_EU_HSTRIDE_1),
			   drv_xe_eu_grf_region(14, 16, XE_EU_TYPE_F, XE_EU_VSTRIDE_4, XE_EU_WIDTH_4, XE_EU_HSTRIDE_1));
	drv_xe_eu_mov(buffer,
		      drv_xe_eu_grf_region(15, 0, XE_EU_TYPE_UW, XE_EU_VSTRIDE_16, XE_EU_WIDTH_16, XE_EU_HSTRIDE_1),
		      drv_xe_eu_imm_v(0x11001010U));

	/* Two sources: arithmetic, logic, shifts, modifiers and an immediate. */
	drv_xe_eu_alu2(buffer, XE_EU_ADD, drv_xe_eu_grf(16), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	drv_xe_eu_alu2(buffer, XE_EU_ADD, drv_xe_eu_grf(16), drv_xe_eu_negate(drv_xe_eu_grf(2)), drv_xe_eu_abs(drv_xe_eu_grf(4)));
	drv_xe_eu_alu2(buffer, XE_EU_MUL, drv_xe_eu_grf(17), drv_xe_eu_grf(3), drv_xe_eu_imm_f(TEST_FLOAT_TWO));
	drv_xe_eu_alu2(buffer, XE_EU_AND, drv_xe_eu_grf_ud(18), drv_xe_eu_grf_ud(5), drv_xe_eu_grf_ud(6));
	drv_xe_eu_alu2(buffer, XE_EU_OR, drv_xe_eu_grf_ud(18), drv_xe_eu_grf_ud(5), drv_xe_eu_imm_ud(0xffU));
	drv_xe_eu_alu2(buffer, XE_EU_XOR, drv_xe_eu_grf_ud(18), drv_xe_eu_grf_ud(5), drv_xe_eu_grf_ud(6));
	drv_xe_eu_alu2(buffer, XE_EU_SHL, drv_xe_eu_grf_ud(19), drv_xe_eu_grf_ud(5), drv_xe_eu_imm_ud(4U));
	drv_xe_eu_alu2(buffer, XE_EU_SHR, drv_xe_eu_grf_ud(19), drv_xe_eu_grf_ud(5), drv_xe_eu_imm_ud(4U));
	drv_xe_eu_alu2(buffer, XE_EU_ASR, drv_xe_eu_grf_d(19), drv_xe_eu_grf_d(5), drv_xe_eu_imm_d(4U));
	drv_xe_eu_alu2(buffer, XE_EU_MUL, drv_xe_eu_grf_d(20), drv_xe_eu_grf_d(5), drv_xe_eu_grf_uw_half(6, 1));
	drv_xe_eu_alu2_masked(buffer, XE_EU_FLAG_F1_1, XE_EU_ADD, drv_xe_eu_grf_ud(21), drv_xe_eu_grf_ud(21), drv_xe_eu_imm_ud(1U));
	drv_xe_eu_alu2_scalar(buffer,
			      XE_EU_AND,
			      drv_xe_eu_grf_region(22, 8, XE_EU_TYPE_UD, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_1),
			      drv_xe_eu_grf_region(0, 12, XE_EU_TYPE_UD, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0),
			      drv_xe_eu_imm_ud(0xfU));
	drv_xe_eu_alu2_four(buffer,
			    XE_EU_ADD,
			    drv_xe_eu_grf_region(23, 16, XE_EU_TYPE_F, XE_EU_VSTRIDE_4, XE_EU_WIDTH_4, XE_EU_HSTRIDE_1),
			    drv_xe_eu_grf_region(2, 16, XE_EU_TYPE_F, XE_EU_VSTRIDE_4, XE_EU_WIDTH_4, XE_EU_HSTRIDE_1),
			    drv_xe_eu_negate(drv_xe_eu_grf_region(3, 16, XE_EU_TYPE_F, XE_EU_VSTRIDE_4, XE_EU_WIDTH_4, XE_EU_HSTRIDE_1)));

	/* One source. */
	drv_xe_eu_alu1(buffer, XE_EU_NOT, drv_xe_eu_grf_ud(24), drv_xe_eu_grf_ud(5));
	drv_xe_eu_alu1(buffer, XE_EU_RNDD, drv_xe_eu_grf(24), drv_xe_eu_grf(2));
	drv_xe_eu_alu1(buffer, XE_EU_FRC, drv_xe_eu_grf(24), drv_xe_eu_grf(2));
	drv_xe_eu_alu1(buffer, XE_EU_RNDZ, drv_xe_eu_grf(24), drv_xe_eu_grf(2));
	drv_xe_eu_alu1(buffer, XE_EU_RNDE, drv_xe_eu_grf(24), drv_xe_eu_grf(2));

	/* Comparisons, selections and flags. */
	drv_xe_eu_cmp(buffer, XE_EU_COND_LT, XE_EU_FLAG_F1_0, 0, drv_xe_eu_null(), drv_xe_eu_grf(2), drv_xe_eu_imm_f(TEST_FLOAT_ONE));
	drv_xe_eu_cmp(buffer, XE_EU_COND_NE, XE_EU_FLAG_F0_0, 1, drv_xe_eu_grf_d(25), drv_xe_eu_grf_d(5), drv_xe_eu_grf_d(6));
	drv_xe_eu_minmax(buffer, XE_EU_COND_LT, drv_xe_eu_grf(26), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	drv_xe_eu_minmax(buffer, XE_EU_COND_GE, drv_xe_eu_grf(26), drv_xe_eu_grf(2), drv_xe_eu_imm_f(0U));
	drv_xe_eu_select(buffer, XE_EU_FLAG_F1_0, drv_xe_eu_grf(27), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	drv_xe_eu_flag_load(buffer, XE_EU_FLAG_F0_1, 1, 14);
	drv_xe_eu_flag_clear(buffer, XE_EU_FLAG_F1_1);
	drv_xe_eu_flag_store(buffer, XE_EU_FLAG_F1_0, 28, 4);

	/* Multiply-add: whole registers, a negated addend, a replicated factor, a replicated addend. */
	scalar = drv_xe_eu_grf_scalar(1, 4);
	drv_xe_eu_mad(buffer, drv_xe_eu_grf(29), drv_xe_eu_negate(drv_xe_eu_grf(2)), drv_xe_eu_grf(3), scalar);
	drv_xe_eu_mad(buffer, drv_xe_eu_grf(29), drv_xe_eu_grf(2), scalar, drv_xe_eu_abs(drv_xe_eu_grf(4)));
	drv_xe_eu_mad(buffer, drv_xe_eu_grf(29), drv_xe_eu_grf_scalar(1, 12), drv_xe_eu_grf(3), drv_xe_eu_grf(4));

	/* A no-op. */
	drv_xe_eu_nop(buffer);

	/* A loop holding an IF without an ELSE whose ENDIF jumps to the WHILE. */
	loop = drv_xe_eu_position(buffer);
	drv_xe_eu_cmp(buffer, XE_EU_COND_GT, XE_EU_FLAG_F0_0, 0, drv_xe_eu_null(), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	if_position = drv_xe_eu_if(buffer, XE_EU_FLAG_F0_0);
	drv_xe_eu_alu2(buffer, XE_EU_ADD, drv_xe_eu_grf(2), drv_xe_eu_grf(2), drv_xe_eu_imm_f(TEST_FLOAT_ONE));
	endif_position = drv_xe_eu_endif(buffer);
	drv_xe_eu_patch_if(buffer, if_position, endif_position);
	drv_xe_eu_cmp(buffer, XE_EU_COND_LE, XE_EU_FLAG_F1_0, 0, drv_xe_eu_null(), drv_xe_eu_grf(2), drv_xe_eu_grf(4));
	while_position = drv_xe_eu_position(buffer);
	drv_xe_eu_while(buffer, XE_EU_FLAG_F1_0, loop);
	drv_xe_eu_patch_endif(buffer, endif_position, while_position);
}

/*
 * Encodes the math, message and sync cases of emit_kernel() for Gen12.5, in
 * the same order, after the arithmetic kernel: the integer division is not
 * here (this target refuses it), the cache controls are Gen12.5's, and a
 * short run at the end puts a write, a sync of all writes and a message
 * that reads the written register in a row.
 */
static void
emit_message_kernel(
	struct xe_eu_buf *buffer)
{
	struct xe_eu_lsc lsc;
	uint32_t descriptor;

	/* Math, out of order on this target; the add after it reads a result and needs no wait of its own. */
	drv_xe_eu_math(buffer, XE_EU_MATH_INV, drv_xe_eu_grf(30), drv_xe_eu_grf(2), drv_xe_eu_null());
	drv_xe_eu_math(buffer, XE_EU_MATH_SQRT, drv_xe_eu_grf(30), drv_xe_eu_abs(drv_xe_eu_grf(2)), drv_xe_eu_null());
	drv_xe_eu_alu2(buffer, XE_EU_ADD, drv_xe_eu_grf(32), drv_xe_eu_grf(30), drv_xe_eu_grf(2));

	/* Messages: each form, and the token's wait after it. */
	drv_xe_eu_send(buffer, drv_xe_eu_grf_ud(40), drv_xe_eu_grf_ud(50), drv_xe_eu_null(), TEST_SFID, TEST_DESC_ONE_ONE, 0U, 0, 0);
	drv_xe_eu_send(buffer, drv_xe_eu_null(), drv_xe_eu_grf_ud(50), drv_xe_eu_grf_ud(52), TEST_SFID, TEST_DESC_TWO_NONE, TEST_EX_DESC_TWO, 0, 0);
	drv_xe_eu_send_masked(buffer, XE_EU_FLAG_F0_1, drv_xe_eu_null(), drv_xe_eu_grf_ud(50), drv_xe_eu_null(), TEST_SFID, TEST_DESC_TWO_NONE, 0U, 1, 0);
	drv_xe_eu_send_all(buffer, drv_xe_eu_grf_ud(41), drv_xe_eu_grf_ud(50), drv_xe_eu_null(), TEST_SFID, TEST_DESC_ONE_ONE, 0U);
	drv_xe_eu_send_scalar(buffer, drv_xe_eu_grf_ud(42), drv_xe_eu_grf_ud(50), TEST_SFID, TEST_DESC_ONE_ONE);

	/* LSC messages: an A64 gather, a vec4 store to a binding table entry, a shared-memory atomic, a block load and a fence. */
	lsc.opcode = XE_EU_LSC_OP_LOAD;
	lsc.addr_type = XE_EU_LSC_ADDR_FLAT;
	lsc.addr_size = XE_EU_LSC_ADDR_A64;
	lsc.data_size = XE_EU_LSC_DATA_D32;
	lsc.vector = 1U;
	lsc.transpose = 0U;
	lsc.cache = GEN125_EU_LSC_CACHE_DEFAULT;
	lsc.payload = 2U;
	lsc.reply = 1U;
	descriptor = drv_xe_eu_lsc_desc(buffer, &lsc);
	drv_xe_eu_send(buffer, drv_xe_eu_grf_ud(43), drv_xe_eu_grf_ud(50), drv_xe_eu_null(), XE_EU_SFID_UGM, descriptor, 0U, 0, 0);
	lsc.opcode = XE_EU_LSC_OP_STORE;
	lsc.addr_type = XE_EU_LSC_ADDR_BTI;
	lsc.addr_size = XE_EU_LSC_ADDR_A32;
	lsc.vector = 4U;
	lsc.cache = GEN125_EU_LSC_STORE_L1UC_L3WB;
	lsc.payload = 1U;
	lsc.reply = 0U;
	descriptor = drv_xe_eu_lsc_desc(buffer, &lsc);
	drv_xe_eu_send(buffer,
		       drv_xe_eu_null(),
		       drv_xe_eu_grf_ud(50),
		       drv_xe_eu_grf_ud(52),
		       XE_EU_SFID_UGM,
		       descriptor,
		       (5U << XE_EU_LSC_EX_DESC_BTI_SHIFT) | (4U << XE_EU_EX_DESC_SRC1_LEN_SHIFT),
		       0,
		       0);
	lsc.opcode = XE_EU_LSC_OP_ATOMIC_ADD;
	lsc.addr_type = XE_EU_LSC_ADDR_FLAT;
	lsc.vector = 1U;
	lsc.cache = GEN125_EU_LSC_CACHE_DEFAULT;
	lsc.reply = 1U;
	descriptor = drv_xe_eu_lsc_desc(buffer, &lsc);
	drv_xe_eu_send(buffer,
		       drv_xe_eu_grf_ud(44),
		       drv_xe_eu_grf_ud(50),
		       drv_xe_eu_grf_ud(52),
		       XE_EU_SFID_SLM,
		       descriptor,
		       1U << XE_EU_EX_DESC_SRC1_LEN_SHIFT,
		       0,
		       0);
	lsc.opcode = XE_EU_LSC_OP_LOAD;
	lsc.vector = 8U;
	lsc.transpose = 1U;
	lsc.cache = GEN125_EU_LSC_LOAD_L1C_L3C;
	descriptor = drv_xe_eu_lsc_desc(buffer, &lsc);
	drv_xe_eu_send_scalar(buffer, drv_xe_eu_grf_ud(45), drv_xe_eu_grf_ud(50), XE_EU_SFID_UGM, descriptor);
	descriptor = drv_xe_eu_lsc_fence_desc(buffer, XE_EU_LSC_FENCE_GPU, XE_EU_LSC_FLUSH_NONE, 1U, 1U);
	drv_xe_eu_send_scalar(buffer, drv_xe_eu_grf_ud(46), drv_xe_eu_grf_ud(0), XE_EU_SFID_UGM, descriptor);

	/* Syncs. */
	drv_xe_eu_sync_function(buffer, XE_EU_SYNC_BAR);
	drv_xe_eu_sync_function(buffer, XE_EU_SYNC_ALLWR);

	/* A write, the wait for all writes, then a message that reads the written register: the message still waits for the write. */
	drv_xe_eu_alu2(buffer, XE_EU_ADD, drv_xe_eu_grf_ud(60), drv_xe_eu_grf_ud(5), drv_xe_eu_grf_ud(6));
	drv_xe_eu_sync_function(buffer, XE_EU_SYNC_ALLWR);
	drv_xe_eu_send(buffer, drv_xe_eu_grf_ud(61), drv_xe_eu_grf_ud(60), drv_xe_eu_null(), TEST_SFID, TEST_DESC_ONE_ONE, 0U, 0, 0);

	/* The thread's end. */
	drv_xe_eu_send_all_end(buffer, drv_xe_eu_grf_ud(127), TEST_SFID, 1U << XE_EU_DESC_MLEN_SHIFT);
}

/* Checks that every operand the layout cannot say poisons its buffer. */
static void
check_refusals(
	void)
{
	int which;
	int result;

	/* Each refusal case, numbered from zero until refused() runs out of them. */
	for (which = 0; ; which++) {
		result = refused(which);
		if (result < 0)
			break;

		check(result == 1, "an operand the layout cannot say is refused");
	}

	/* Every case ran. */
	check(which == 17, "all seventeen refusal cases ran");
}

/*
 * Encodes refusal case `which` into a buffer of its own: returns 1 when the
 * buffer was poisoned, 0 when it was not, -1 past the last case.
 */
static int
refused(
	int which)
{
	struct xe_eu_buf buffer;
	struct xe_eu_reg odd;
	struct xe_eu_lsc lsc;
	int poisoned;

	/* A source 1 at an odd byte: its subregister has no bit 0. */
	odd = drv_xe_eu_grf_region(3, 1, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0);

	/* A valid LSC load, which each LSC case spoils in one field. */
	lsc.opcode = XE_EU_LSC_OP_LOAD;
	lsc.addr_type = XE_EU_LSC_ADDR_FLAT;
	lsc.addr_size = XE_EU_LSC_ADDR_A64;
	lsc.data_size = XE_EU_LSC_DATA_D32;
	lsc.vector = 1U;
	lsc.transpose = 0U;
	lsc.cache = XE2_EU_LSC_CACHE_DEFAULT;
	lsc.payload = 2U;
	lsc.reply = 1U;

	/* Encodes the case into a fresh buffer. */
	drv_xe_eu_init(&buffer, &xe_eu_target_xe2);
	switch (which) {
	case 0:
		drv_xe_eu_alu2(&buffer, XE_EU_ADD, drv_xe_eu_grf_ud(2), drv_xe_eu_grf_ud(2), odd);
		break;
	case 1:
		drv_xe_eu_mov(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf_region(3, 64, XE_EU_TYPE_F, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0));
		break;
	case 2:
		drv_xe_eu_mov(&buffer, drv_xe_eu_grf(256), drv_xe_eu_grf(2));
		break;
	case 3:
		drv_xe_eu_alu2(&buffer, XE_EU_SUB, drv_xe_eu_grf(2), drv_xe_eu_grf(2), drv_xe_eu_grf(3));
		break;
	case 4:
		drv_xe_eu_alu2(&buffer, XE_EU_ADD, drv_xe_eu_grf(2), drv_xe_eu_imm_f(TEST_FLOAT_ONE), drv_xe_eu_grf(3));
		break;
	case 5:
		drv_xe_eu_send(&buffer, drv_xe_eu_null(), drv_xe_eu_grf(2), drv_xe_eu_null(), TEST_SFID, TEST_DESC_TWO_NONE, 1U, 0, 0);
		break;
	case 6:
		drv_xe_eu_send(&buffer, drv_xe_eu_null(), drv_xe_eu_grf(2), drv_xe_eu_null(), 16U, TEST_DESC_TWO_NONE, 0U, 0, 0);
		break;
	case 7:
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf_uw_half(3, 0), drv_xe_eu_grf(4), drv_xe_eu_grf(5));
		break;
	case 8:
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf(3), drv_xe_eu_grf_scalar(4, 2), drv_xe_eu_grf_scalar(5, 3));
		break;
	case 9:
		drv_xe_eu_sync_function(&buffer, XE_EU_SYNC_NOP);
		break;
	case 10:
		drv_xe_eu_math(&buffer, XE_EU_MATH_INT_REMAINDER, drv_xe_eu_grf_d(2), drv_xe_eu_negate(drv_xe_eu_grf_d(3)), drv_xe_eu_grf_d(4));
		break;
	case 11:
		drv_xe_eu_while(&buffer, XE_EU_FLAG_F0_0, 0U);
		break;
	case 12:
		lsc.vector = 5U;
		drv_xe_eu_lsc_desc(&buffer, &lsc);
		break;
	case 13:
		lsc.opcode = XE_EU_LSC_OP_ATOMIC_ADD;
		lsc.transpose = 1U;
		drv_xe_eu_lsc_desc(&buffer, &lsc);
		break;
	case 14:
		lsc.cache = XE2_EU_LSC_CACHE_MAX + 1U;
		drv_xe_eu_lsc_desc(&buffer, &lsc);
		break;
	case 15:
		lsc.payload = XE_EU_DESC_MLEN_MAX + 1U;
		drv_xe_eu_lsc_desc(&buffer, &lsc);
		break;
	case 16:
		drv_xe_eu_lsc_fence_desc(&buffer, XE_EU_LSC_FENCE_SCOPE_MAX + 1U, XE_EU_LSC_FLUSH_NONE, 1U, 1U);
		break;
	default:
		drv_xe_eu_free(&buffer);
		return -1;
	}

	/* Reports whether the buffer was poisoned. */
	poisoned = buffer.error != 0;
	drv_xe_eu_free(&buffer);
	return poisoned;
}

/* Checks the Gen12.5 operands at the edge of their fields: those that fit are taken and those past it refused. */
static void
check_refusals_gen125(
	void)
{
	int which;
	int expected;
	int result;

	/* Each case, numbered from zero until gen125_case() runs out of them. */
	for (which = 0; ; which++) {
		result = gen125_case(which, &expected);
		if (result < 0)
			break;

		check(result == expected, "a Gen12.5 operand at the edge of its field is taken or refused as its width says");
	}

	/* Every case ran. */
	check(which == 26, "all twenty-six Gen12.5 edge cases ran");
}

/*
 * Encodes Gen12.5 case `which` into a buffer of its own: returns 1 when the
 * buffer was poisoned, 0 when it was not, -1 past the last case; `expected`
 * is what the field widths of the layout (five bits of byte offset for a
 * subregister, eight bits of register number) make of it.
 */
static int
gen125_case(
	int which,
	int *expected)
{
	struct xe_eu_buf buffer;
	struct xe_eu_lsc lsc;
	int poisoned;

	/* Every case but the refused ones is taken. */
	*expected = 0;

	/* A valid LSC load, which each LSC case spoils in one field. */
	lsc.opcode = XE_EU_LSC_OP_LOAD;
	lsc.addr_type = XE_EU_LSC_ADDR_FLAT;
	lsc.addr_size = XE_EU_LSC_ADDR_A64;
	lsc.data_size = XE_EU_LSC_DATA_D32;
	lsc.vector = 1U;
	lsc.transpose = 0U;
	lsc.cache = GEN125_EU_LSC_CACHE_DEFAULT;
	lsc.payload = 2U;
	lsc.reply = 1U;

	/* Encodes the case into a fresh buffer. */
	drv_xe_eu_init(&buffer, &xe_eu_target_gen125);
	switch (which) {
	case 0:
		/* A source 0 at the last byte of the register. */
		drv_xe_eu_mov_scalar(&buffer, drv_xe_eu_grf_ud(2), drv_xe_eu_grf_region(3, 31, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0));
		break;
	case 1:
		/* A source 0 one byte past the register. */
		*expected = 1;
		drv_xe_eu_mov_scalar(&buffer, drv_xe_eu_grf_ud(2), drv_xe_eu_grf_region(3, 32, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0));
		break;
	case 2:
		/* A destination at the last byte of the register. */
		drv_xe_eu_mov_scalar(&buffer, drv_xe_eu_grf_region(2, 31, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_1), drv_xe_eu_grf_ud(3));
		break;
	case 3:
		/* A destination one byte past the register. */
		*expected = 1;
		drv_xe_eu_mov_scalar(&buffer, drv_xe_eu_grf_region(2, 32, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_1), drv_xe_eu_grf_ud(3));
		break;
	case 4:
		/* A source 1 at an odd byte, which Xe2 cannot say and this layout can. */
		drv_xe_eu_alu2(&buffer, XE_EU_ADD, drv_xe_eu_grf_ud(2), drv_xe_eu_grf_ud(2), drv_xe_eu_grf_region(3, 1, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0));
		break;
	case 5:
		/* A source 1 at the last byte of the register. */
		drv_xe_eu_alu2(&buffer, XE_EU_ADD, drv_xe_eu_grf_ud(2), drv_xe_eu_grf_ud(2), drv_xe_eu_grf_region(3, 31, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0));
		break;
	case 6:
		/* A source 1 one byte past the register. */
		*expected = 1;
		drv_xe_eu_alu2(&buffer, XE_EU_ADD, drv_xe_eu_grf_ud(2), drv_xe_eu_grf_ud(2), drv_xe_eu_grf_region(3, 32, XE_EU_TYPE_UB, XE_EU_VSTRIDE_0, XE_EU_WIDTH_1, XE_EU_HSTRIDE_0));
		break;
	case 7:
		/* A multiply-add whose addend is read at an odd byte. */
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf_scalar(3, 5), drv_xe_eu_grf(4), drv_xe_eu_grf(5));
		break;
	case 8:
		/* A multiply-add whose first factor is read at the last byte. */
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf(3), drv_xe_eu_grf_scalar(4, 31), drv_xe_eu_grf(5));
		break;
	case 9:
		/* A multiply-add whose second factor is read at an odd byte. */
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf(3), drv_xe_eu_grf(4), drv_xe_eu_grf_scalar(5, 7));
		break;
	case 10:
		/* A multiply-add whose addend is one byte past the register. */
		*expected = 1;
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf_scalar(3, 32), drv_xe_eu_grf(4), drv_xe_eu_grf(5));
		break;
	case 11:
		/* A multiply-add whose first factor is one byte past the register. */
		*expected = 1;
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf(3), drv_xe_eu_grf_scalar(4, 32), drv_xe_eu_grf(5));
		break;
	case 12:
		/* A multiply-add whose second factor is one byte past the register. */
		*expected = 1;
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf(3), drv_xe_eu_grf(4), drv_xe_eu_grf_scalar(5, 32));
		break;
	case 13:
		/* The last general register. */
		drv_xe_eu_mov(&buffer, drv_xe_eu_grf(255), drv_xe_eu_grf(2));
		break;
	case 14:
		/* One register past the last. */
		*expected = 1;
		drv_xe_eu_mov(&buffer, drv_xe_eu_grf(256), drv_xe_eu_grf(2));
		break;
	case 15:
		/* A source 0 one register past the last. */
		*expected = 1;
		drv_xe_eu_mov(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf(256));
		break;
	case 16:
		/* A subtraction, which the hardware has no instruction for. */
		*expected = 1;
		drv_xe_eu_alu2(&buffer, XE_EU_SUB, drv_xe_eu_grf(2), drv_xe_eu_grf(2), drv_xe_eu_grf(3));
		break;
	case 17:
		/* A multiply-add of a half-float source, which the three-source layout cannot say. */
		*expected = 1;
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf_uw_half(3, 0), drv_xe_eu_grf(4), drv_xe_eu_grf(5));
		break;
	case 18:
		/* A predicate on the second flag register's second subregister: no refusal. */
		drv_xe_eu_alu2_masked(&buffer, XE_EU_FLAG_F1_1, XE_EU_ADD, drv_xe_eu_grf_ud(2), drv_xe_eu_grf_ud(2), drv_xe_eu_imm_ud(1U));
		break;
	case 19:
		/* A flag outside the two flag registers. */
		*expected = 1;
		drv_xe_eu_flag_clear(&buffer, XE_EU_FLAG_COUNT);
		break;
	case 20:
		/* A loop that jumps forward. */
		*expected = 1;
		drv_xe_eu_while(&buffer, XE_EU_FLAG_F0_0, 0U);
		break;
	case 21:
		/* A multiply-add whose destination is not a whole register. */
		*expected = 1;
		drv_xe_eu_mad(&buffer, drv_xe_eu_grf_scalar(2, 4), drv_xe_eu_grf(3), drv_xe_eu_grf(4), drv_xe_eu_grf(5));
		break;
	case 22:
		/* A cache control of the last of the three bits: no refusal. */
		lsc.cache = xe_eu_target_gen125.lsc_cache_max;
		drv_xe_eu_lsc_desc(&buffer, &lsc);
		break;
	case 23:
		/* A cache control that needs a fourth bit, which only Xe2 has. */
		*expected = 1;
		lsc.cache = xe_eu_target_gen125.lsc_cache_max + 1U;
		drv_xe_eu_lsc_desc(&buffer, &lsc);
		break;
	case 24:
		/* An integer quotient, which this target has no hardware instruction for. */
		*expected = 1;
		drv_xe_eu_math(&buffer, XE_EU_MATH_INT_QUOTIENT, drv_xe_eu_grf_d(2), drv_xe_eu_grf_d(3), drv_xe_eu_grf_d(4));
		break;
	case 25:
		/* An integer remainder, likewise. */
		*expected = 1;
		drv_xe_eu_math(&buffer, XE_EU_MATH_INT_REMAINDER, drv_xe_eu_grf_ud(2), drv_xe_eu_grf_ud(3), drv_xe_eu_grf_ud(4));
		break;
	default:
		drv_xe_eu_free(&buffer);
		return -1;
	}

	/* Reports whether the buffer was poisoned. */
	poisoned = buffer.error != 0;
	drv_xe_eu_free(&buffer);
	return poisoned;
}

/* Checks that a target without a layout encodes nothing and says so. */
static void
check_no_layout_target(
	void)
{
	struct xe_eu_target bare;
	struct xe_eu_buf buffer;

	/* A copy of the Gen12.5 target whose layout is taken away. */
	bare = xe_eu_target_gen125;
	bare.format = NULL;

	/* Prepares a buffer for it and asks for an instruction. */
	drv_xe_eu_init(&buffer, &bare);
	check(buffer.error == 1, "a target without a layout starts its buffer failed");
	drv_xe_eu_mov(&buffer, drv_xe_eu_grf(2), drv_xe_eu_grf(3));
	check(buffer.count == 0U, "a target without a layout encodes no instruction");
	drv_xe_eu_free(&buffer);
}

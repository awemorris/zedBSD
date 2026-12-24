/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the frame helpers.
 */

#include <stdio.h>
#include <stdint.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "tests/unit/cg_fake.h"

/* Checks frame assign order. */
static void
test_frame_assign_order(void)
{
	struct zc_arena arena;
	struct cg_func func;
	unsigned max_align;
	uint64_t end;
	uint32_t first;
	uint32_t second;
	uint32_t third;
	uint32_t fourth;
	uint32_t fifth;
	uint32_t sixth;

	/* Slots of alignment 1, 8, 4 and 16: the largest alignment goes first, so 16 at 0, 8 at 16, 4 at 24, 1 at 28 and the end is 31. */
	zc_arena_init(&arena, 0);
	cg_func_init(&func, &arena, "f");
	first = cg_slot_new(&func, 3, 1);
	second = cg_slot_new(&func, 8, 8);
	third = cg_slot_new(&func, 4, 4);
	fourth = cg_slot_new(&func, 16, 16);
	max_align = 0;
	end = cg_frame_assign(&func, 0, &max_align);
	CHECK_I64(cg_slot_at(&func, fourth)->offset, 0);
	CHECK_I64(cg_slot_at(&func, second)->offset, 16);
	CHECK_I64(cg_slot_at(&func, third)->offset, 24);
	CHECK_I64(cg_slot_at(&func, first)->offset, 28);
	CHECK_U64(end, 31);
	CHECK_U64(max_align, 16);

	/* A start that is not aligned is rounded up for each slot: from 4 the 16-byte slot goes to 16 and the others follow it. */
	end = cg_frame_assign(&func, 4, &max_align);
	CHECK_I64(cg_slot_at(&func, fourth)->offset, 16);
	CHECK_I64(cg_slot_at(&func, second)->offset, 32);
	CHECK_I64(cg_slot_at(&func, third)->offset, 40);
	CHECK_I64(cg_slot_at(&func, first)->offset, 44);
	CHECK_U64(end, 47);
	cg_func_free(&func);

	/* Slots of one alignment go in slot number order, and a slot of size zero is left where it is. */
	cg_func_init(&func, &arena, "g");
	first = cg_slot_new(&func, 8, 8);
	second = cg_slot_new(&func, 0, 8);
	third = cg_slot_new(&func, 8, 8);
	fourth = cg_slot_new(&func, 4, 4);
	fifth = cg_slot_new(&func, 8, 8);
	sixth = cg_slot_new(&func, 4, 4);
	cg_slot_at(&func, second)->offset = 77;
	end = cg_frame_assign(&func, 0, NULL);
	CHECK_I64(cg_slot_at(&func, first)->offset, 0);
	CHECK_I64(cg_slot_at(&func, third)->offset, 8);
	CHECK_I64(cg_slot_at(&func, fifth)->offset, 16);
	CHECK_I64(cg_slot_at(&func, fourth)->offset, 24);
	CHECK_I64(cg_slot_at(&func, sixth)->offset, 28);
	CHECK_I64(cg_slot_at(&func, second)->offset, 77);
	CHECK_U64(end, 32);
	cg_func_free(&func);

	/* A function without slots has an empty frame of alignment 1. */
	cg_func_init(&func, &arena, "h");
	max_align = 0;
	end = cg_frame_assign(&func, 12, &max_align);
	CHECK_U64(end, 12);
	CHECK_U64(max_align, 1);
	cg_func_free(&func);
	zc_arena_free(&arena);
}

/* Checks that slots of scopes not inside each other share bytes. */
static void
test_frame_assign_scopes(void)
{
	static const uint32_t parents[] = { 0, 0, 1, 1 };
	static const uint32_t slot_scopes[] = { 0, 1, 2, 3, 0 };
	struct zc_arena arena;
	struct zc_vec scopes;
	struct cg_func func;
	unsigned max_align;
	uint64_t end;
	uint32_t slots[5];
	uint32_t index;
	uint32_t *parent;

	/* Scope 1 is inside the root, scopes 2 and 3 are both inside scope 1. */
	zc_arena_init(&arena, 0);
	zc_vec_init(&scopes, sizeof(uint32_t));
	for (index = 0; index < 4; index++) {
		parent = zc_vec_push(&scopes);
		*parent = parents[index];
	}

	cg_func_init(&func, &arena, "s");
	slots[0] = cg_slot_new(&func, 8, 8);
	slots[1] = cg_slot_new(&func, 4, 4);
	slots[2] = cg_slot_new(&func, 16, 16);
	slots[3] = cg_slot_new(&func, 8, 8);
	slots[4] = cg_slot_new(&func, 4, 4);
	for (index = 0; index < 5; index++)
		cg_slot_at(&func, slots[index])->scope = slot_scopes[index];

	/* The root takes 0..12, scope 1 is above it, and the two inner scopes both start above scope 1. */
	func.scopes = &scopes;
	end = cg_frame_assign(&func, 0, &max_align);
	CHECK_I64(cg_slot_at(&func, slots[0])->offset, 0);
	CHECK_I64(cg_slot_at(&func, slots[4])->offset, 8);
	CHECK_I64(cg_slot_at(&func, slots[1])->offset, 12);
	CHECK_I64(cg_slot_at(&func, slots[2])->offset, 16);
	CHECK_I64(cg_slot_at(&func, slots[3])->offset, 16);
	CHECK_U64(end, 32);
	CHECK_U64(max_align, 16);

	/* From a start of 4 each scope still begins above the end of its parent. */
	end = cg_frame_assign(&func, 4, &max_align);
	CHECK_I64(cg_slot_at(&func, slots[0])->offset, 8);
	CHECK_I64(cg_slot_at(&func, slots[4])->offset, 16);
	CHECK_I64(cg_slot_at(&func, slots[1])->offset, 20);
	CHECK_I64(cg_slot_at(&func, slots[2])->offset, 32);
	CHECK_I64(cg_slot_at(&func, slots[3])->offset, 24);
	CHECK_U64(end, 48);

	/* Without the tree every slot has bytes of its own: 16 at 0, the 8s at 16 and 24, the 4s at 32 and 36. */
	func.scopes = NULL;
	end = cg_frame_assign(&func, 0, &max_align);
	CHECK_I64(cg_slot_at(&func, slots[2])->offset, 0);
	CHECK_I64(cg_slot_at(&func, slots[0])->offset, 16);
	CHECK_I64(cg_slot_at(&func, slots[3])->offset, 24);
	CHECK_I64(cg_slot_at(&func, slots[1])->offset, 32);
	CHECK_I64(cg_slot_at(&func, slots[4])->offset, 36);
	CHECK_U64(end, 40);
	cg_func_free(&func);
	zc_vec_free(&scopes);
	zc_arena_free(&arena);
}

/* Checks frame resolve. */
static void
test_frame_resolve(void)
{
	struct zc_arena arena;
	struct cg_func func;
	struct cg_block *block;
	struct cg_inst *load;
	struct cg_inst *plain;
	struct cg_inst *store;
	uint32_t first;
	uint32_t second;

	/* Two slots with offsets set by the frame layout. */
	zc_arena_init(&arena, 0);
	cg_func_init(&func, &arena, "f");
	first = cg_slot_new(&func, 8, 8);
	second = cg_slot_new(&func, 16, 8);
	cg_slot_at(&func, first)->offset = 16;
	cg_slot_at(&func, second)->offset = 32;

	/* A load of the first slot, a load through a register and a store to the second slot. */
	block = cg_block_new(&func);
	load = cg_append(block, FAKE_LD, 2, NULL);
	load->op[0] = cg_opd_reg(1, 8);
	load->op[1] = cg_opd_slot(first, 4, 8);
	plain = cg_append(block, FAKE_LD, 2, NULL);
	plain->op[0] = cg_opd_reg(2, 8);
	plain->op[1] = cg_opd_mem(3, CG_REG_NONE, 1, 12, 8);
	store = cg_append(block, FAKE_ST, 2, NULL);
	store->op[0] = cg_opd_slot(second, -8, 8);
	store->op[1] = cg_opd_reg(1, 8);

	/* Resolving against register 7 with a bias of 8 adds the slot's offset, the bias and the displacement. */
	cg_frame_resolve_slots(&func, 7, 8);
	load = cg_inst_at(block, 0);
	plain = cg_inst_at(block, 1);
	store = cg_inst_at(block, 2);
	CHECK_U64(load->op[1].u.mem.base, 7);
	CHECK_I64(load->op[1].u.mem.disp, 28);
	CHECK_I64(load->op[1].u.mem.slot, -1);
	CHECK_U64(store->op[0].u.mem.base, 7);
	CHECK_I64(store->op[0].u.mem.disp, 32);
	CHECK_I64(store->op[0].u.mem.slot, -1);

	/* A memory operand that names no slot is left alone. */
	CHECK_U64(plain->op[1].u.mem.base, 3);
	CHECK_I64(plain->op[1].u.mem.disp, 12);
	CHECK_I64(plain->op[1].u.mem.slot, -1);
	CHECK_U64(load->op[0].u.reg, 1);
	CHECK_U64(store->op[1].u.reg, 1);

	/* A second pass changes nothing, since no slot operand is left. */
	cg_frame_resolve_slots(&func, 7, 8);
	CHECK_I64(cg_inst_at(block, 0)->op[1].u.mem.disp, 28);
	cg_func_free(&func);
	zc_arena_free(&arena);

	/* Rounding up to a power of two. */
	CHECK_U64(cg_align_up(0, 8), 0);
	CHECK_U64(cg_align_up(1, 8), 8);
	CHECK_U64(cg_align_up(8, 8), 8);
	CHECK_U64(cg_align_up(9, 16), 16);
	CHECK_U64(cg_align_up(17, 16), 32);
	CHECK_U64(cg_align_up(5, 1), 5);
	CHECK_U64(cg_align_up(4095, 4096), 4096);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_frame_assign_order();
	test_frame_assign_scopes();
	test_frame_resolve();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_frame");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

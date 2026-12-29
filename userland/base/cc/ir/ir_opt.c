/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The -O1 passes: control-flow simplification, promotion of scalar slots to
 * registers without SSA, constant folding, copy propagation and dead code
 * removal, plus the removal of repeated computations and repeated loads
 * along chains of blocks.
 *
 * Liveness is the classic backward data-flow over blocks with bit sets
 * (Procedure referenced: [DRAGON] 10.6, live-variable analysis).  Folding
 * never removes an operation that would trap at run time, so the
 * interpreter sees the same traps at -O0 and -O1.
 *
 * Procedure referenced: the control-flow cleanups are the standard basic
 * block and flow graph reductions ([DRAGON] 9.4); the algebraic identities
 * and constant folding are [DRAGON] 9.9 and 10.2; copy propagation is the
 * local form of [DRAGON] 10.7.  Promotion of slots to registers is the
 * generic idea of keeping a local in a register ([DRAGON] 9.6), done here
 * without SSA because a register of this IR may be assigned any number of
 * times.
 *
 * The passes work on one function at a time, visiting blocks and
 * instructions in numeric order, so the output is deterministic.  The rules
 * that keep a program's meaning:
 *
 * - a slot is promoted only when every access to it is a whole, non-volatile
 *   load or store of one type through an address that is used for nothing
 *   else;
 * - a division, a shift or a float-to-integer conversion that would trap is
 *   not folded, and a division that could trap is removed as dead only when
 *   its divisor is a constant that cannot trap;
 * - an operation with an effect (store, call, atomic, fence, stack save or
 *   restore, variable-argument operation, volatile load, allocation) is
 *   never removed, moved or folded;
 * - a floating-point result is folded only when it is the exact value the
 *   interpreter and the target compute (no NaN in or out, no invalid
 *   operation), so the value does not depend on a NaN's payload or sign;
 * - a copy of a symbol address is propagated only into another copy, so the
 *   address of a thread-local symbol never reaches an operand that cannot
 *   hold a thread-local access;
 * - every register that is read keeps at least one instruction that
 *   assigns it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "ir/ir.h"

/* The most rounds of the whole pipeline over one function. */
#define OPT_MAX_ROUNDS 8

/* The number of bits in one word of a bit set. */
#define OPT_WORD_BITS 32U

/* The number of operands every instruction has inline (a[0] to a[2]). */
#define OPT_INLINE_OPERANDS 3U

/* The most entries of the list of known memory values that one lookup or one store looks at; older entries are given up. */
#define CSE_MEMORY_WINDOW 64U

/* "No entry" in the table of known computations, and "no block" in the chains of the block tree. */
#define CSE_NONE 0xffffffffU

/* Offsets farther from zero than this are not compared, which keeps the range arithmetic far from overflow. */
#define CSE_OFFSET_LIMIT ((int64_t)1 << 40)

/* A register that holds the addresses of more than one slot. */
#define SLOT_OWNER_SHARED 0xffffffffU

/*
 * A set of registers or blocks as a bit array: the words and the number of
 * bits.  Freed by bitset_free.
 */
struct opt_bitset {
	uint32_t *words;
	size_t bits;
	size_t word_count;
};

/*
 * What constant folding knows about the registers while it walks one block.
 *
 * A register is known when an earlier instruction of the same block set it
 * to a constant and nothing has assigned it since.  Integer constants are
 * kept at the register's width, zero-extended; floating constants as the
 * format-independent value of the interpreter's arithmetic.  The touched
 * list names every register made known, so the state is cleared in time
 * proportional to what was set.
 */
struct fold_state {
	uint64_t *known;
	unsigned char *is_known;
	struct zc_fp *fp_known;
	unsigned char *is_fp_known;
	struct zc_vec touched;		/* ir_vreg, with repeats */
	int stores_bits;		/* a store of a floating constant becomes one of an integer */
};

/*
 * What copy propagation knows about the registers while it walks one block.
 *
 * The register v is a copy of source[v] while its epoch is the block being
 * walked and neither v nor the source register has been assigned since the
 * copy; the assignment counts (versions) of the two registers when the copy
 * was made are kept to tell.
 */
struct copy_state {
	struct ir_operand *source;
	unsigned *epoch;
	unsigned *version;
	unsigned *dest_version;
	unsigned *source_version;
	unsigned current_epoch;
};

/*
 * What a step of the walk over the block tree must take back when the walk
 * leaves the block.
 */
enum cse_undo_kind {
	CSE_UNDO_VERSION,		/* a register was given a new version: value is the old one */
	CSE_UNDO_EXPR,			/* a computation was entered in a bucket: index is the bucket */
	CSE_UNDO_KILL			/* a known memory value was given up: index is its place in the list */
};

/*
 * One step to take back, kept on a stack so that leaving a block restores
 * exactly the state that held on entering it.
 */
struct cse_undo {
	enum cse_undo_kind kind;
	uint32_t index;
	unsigned value;
};

/*
 * One computation known to be available: the operation and operands that
 * name it, the register that holds its value and the versions of every
 * register involved, which tell whether the entry still holds.
 */
struct cse_expr {
	enum ir_op op;
	enum ir_type type;
	enum ir_type from_type;
	enum ir_cond cond;
	uint32_t slot;
	struct ir_operand operand[OPT_INLINE_OPERANDS];
	unsigned operand_version[OPT_INLINE_OPERANDS];
	ir_vreg result;
	unsigned result_version;
	uint32_t next;			/* the next entry of the same bucket, CSE_NONE at the end */
};

/*
 * What an address is measured from: a register (as it is at one version), a
 * symbol, or a frame slot (the register holds the address SLOTADDR made, so
 * two registers made from one slot name the same base).
 */
enum cse_base_kind {
	CSE_BASE_REGISTER,
	CSE_BASE_SYMBOL,
	CSE_BASE_SLOT
};

/*
 * One value known to be in memory: the address as a base and an offset, the
 * type and size of the access, and the register that holds the value (the
 * register a load set, or the one a store wrote).
 */
struct cse_memory {
	enum cse_base_kind base;
	ir_vreg vreg;			/* CSE_BASE_REGISTER: the register and the version it had */
	unsigned base_version;
	uint32_t symbol;		/* CSE_BASE_SYMBOL */
	uint32_t slot;			/* CSE_BASE_SLOT */
	int64_t offset;
	uint64_t size;
	enum ir_type type;
	ir_vreg value;
	unsigned value_version;
	int dead;			/* 1 once something may have changed the memory */
};

/*
 * The address of one access as the walk sees it: whether it is known, and
 * the base register (with its version) or symbol and the offset from it.
 */
struct cse_address {
	int known;
	enum cse_base_kind base;
	ir_vreg vreg;
	unsigned version;
	uint32_t symbol;
	uint32_t slot;
	int64_t offset;
	uint64_t size;
};

/*
 * What the walk over one function's block tree keeps: a version per
 * register (every assignment makes a new one, so an entry that names an old
 * version is stale), the table of available computations, the list of known
 * memory values and the stack of steps to take back.
 *
 * A block whose only predecessor is another block inherits everything known
 * at the end of that block; the state is rolled back when the walk leaves a
 * block so that its siblings see what the parent knew.
 *
 * slot_of and slot_version are not rolled back: versions are never reused,
 * so a stale pair no longer matches the register's version and the address
 * is then measured from a plain register, which is the safe side.
 */
struct cse_state {
	unsigned *version;
	uint32_t *slot_of;		/* per register: 1 + the slot of the SLOTADDR that set it, 0 for any other */
	unsigned *slot_version;		/* per register: the version it had when slot_of was written; slot_of holds only while it is still the current one */
	unsigned next_version;		/* the version the next assignment gets; never reused */
	uint32_t *buckets;
	uint32_t bucket_count;		/* a power of two */
	struct zc_vec exprs;		/* struct cse_expr */
	struct zc_vec memory;		/* struct cse_memory; entries below floor are given up */
	size_t floor;
	struct zc_vec undo;		/* struct cse_undo */
};

/*
 * The size of the state when the walk entered a block, to roll back to.
 */
struct cse_scope {
	size_t undo_count;
	size_t memory_count;
	size_t floor;
};

/*
 * One block on the stack of the walk: the block, the next child to visit
 * and the state to roll back to on leaving it.
 */
struct cse_frame {
	uint32_t block;
	uint32_t child;
	struct cse_scope scope;
};

/*
 * What one look over a function finds about each of its slots: whether some
 * instruction takes the slot's address, whether some use keeps the slot in
 * memory, and the one type of its loads and stores (IR_VOID before the
 * first).
 */
struct slot_use {
	enum ir_type type;
	unsigned char addressed;
	unsigned char rejected;
};

static void optimize_function(struct ir_func *func, const struct ir_module *module);
static void assign_passes(struct ir_module *module);
static int last_constant_before_terminator(const struct ir_block *block, ir_vreg vreg, uint64_t *value);
static int module_has_omp_regions(const struct ir_module *module);
static void avoid_float_registers(const struct ir_module *module, struct ir_func *func);
static int uses_float(const struct ir_func *func);
static unsigned type_width(enum ir_type type);
static enum zc_fp_format type_format(enum ir_type type);
static unsigned terminator_target_count(const struct ir_inst *inst);
static uint32_t *terminator_target_at(const struct ir_inst *inst, unsigned index);
static int position_allows(const struct ir_inst *inst, unsigned index, enum ir_operand_kind kind);
static void rewrite_as_const(struct ir_inst *inst, enum ir_type type, uint64_t low, uint64_t high);
static void rewrite_as_copy(struct ir_inst *inst, const struct ir_operand *source);
static void rewrite_as_branch(struct ir_inst *inst, uint32_t target);
static void insert_inst(struct ir_block *block, uint32_t index, const struct ir_inst *inst);
static unsigned block_max_operands(const struct ir_block *block);
static void bitset_init(struct opt_bitset *set, size_t bits);
static void bitset_free(struct opt_bitset *set);
static int bitset_union_into(struct opt_bitset *target, const struct opt_bitset *source);
static int bitset_transfer(struct opt_bitset *entry, const struct opt_bitset *use, const struct opt_bitset *exit, const struct opt_bitset *def);
static int bitset_test(const struct opt_bitset *set, size_t bit);
static void bitset_set(struct opt_bitset *set, size_t bit);
static void bitset_clear(struct opt_bitset *set, size_t bit);
static void bitset_copy(struct opt_bitset *target, const struct opt_bitset *source);
static void compute_liveness(const struct ir_func *func, struct opt_bitset *live_out);
static void collect_use_def(const struct ir_block *block, struct opt_bitset *use, struct opt_bitset *def);
static void inst_uses(const struct ir_inst *inst, ir_vreg *uses, unsigned *count);
static int inst_has_side_effect(const struct ir_inst *inst);
static unsigned sweep_dead_code(struct ir_func *func);
static unsigned remove_unreachable(struct ir_func *func);
static unsigned drop_blocks(struct ir_func *func, const unsigned char *keep);
static unsigned simplify_branches(struct ir_func *func);
static unsigned thread_empty_blocks(struct ir_func *func);
static unsigned merge_straight_blocks(struct ir_func *func);
static unsigned mark_slot_addresses(const struct ir_func *func, uint32_t slot, unsigned char *mark);
static int slot_promotable(const struct ir_func *func, uint32_t slot, enum ir_type *type);
static void find_slot_uses(const struct ir_func *func, struct slot_use *uses);
static void promote_slot(struct ir_func *func, uint32_t slot, enum ir_type type);
static int operand_constant(const struct ir_operand *operand, enum ir_type type, const uint64_t *known, const unsigned char *is_known, uint64_t *value);
static int int_binary_value(enum ir_op op, enum ir_type type, uint64_t left, uint64_t right, uint64_t *value);
static int int_compare_value(enum ir_cond cond, enum ir_type type, uint64_t left, uint64_t right);
static int fold_inst(const struct ir_module *module, struct ir_inst *inst, const uint64_t *known, const unsigned char *is_known);
static int fold_float_inst(struct ir_inst *inst, const struct fold_state *state);
static unsigned fold_function(const struct ir_module *module, struct ir_func *func, int stores_bits);
static unsigned store_float_bits(struct ir_inst *inst, const struct fold_state *state);
static int fp_operand(const struct ir_operand *operand, const struct fold_state *state, struct zc_fp *value);
static void rewrite_as_float_const(struct ir_inst *inst, enum ir_type type, const struct zc_fp *value);
static int simplify_identity(struct ir_inst *inst, const uint64_t *known, const unsigned char *is_known);
static unsigned fold_one(const struct ir_module *module, struct ir_inst *inst, struct fold_state *state);
static unsigned substitute_constants(struct ir_inst *inst, const struct fold_state *state);
static unsigned canonicalize_commutative(struct ir_inst *inst);
static void record_definition(const struct ir_inst *inst, struct fold_state *state);
static void forget_known(struct fold_state *state);
static void remove_unused_slots(struct ir_func *func);
static void delete_inst(struct ir_block *block, uint32_t index);
static void cse_build_forest(const struct ir_func *func, uint32_t *first_child, uint32_t *next_sibling, unsigned char *is_child);
static unsigned cse_walk_tree(struct cse_state *state, struct ir_func *func, uint32_t root, const uint32_t *first_child, const uint32_t *next_sibling, unsigned char *visited, struct cse_frame *stack);
static void cse_save_scope(const struct cse_state *state, struct cse_scope *scope);
static void cse_restore_scope(struct cse_state *state, const struct cse_scope *scope);
static unsigned cse_walk_block(struct cse_state *state, struct ir_func *func, struct ir_block *block);
static void cse_define(struct cse_state *state, ir_vreg vreg);
static int cse_changes_memory(const struct ir_inst *inst);
static void cse_forget_memory(struct cse_state *state);
static uint32_t cse_mix(uint32_t hash, uint64_t value);
static unsigned cse_operand_version(const struct cse_state *state, const struct ir_operand *operand);
static int cse_operand_equal(const struct ir_operand *left, const struct ir_operand *right);
static uint32_t cse_hash(const struct cse_state *state, const struct ir_inst *inst);
static int cse_expr_matches(const struct cse_state *state, const struct ir_func *func, const struct cse_expr *expr, const struct ir_inst *inst);
static void cse_rewrite_as_copy(const struct ir_func *func, struct ir_inst *inst, ir_vreg source);
static unsigned cse_value_inst(struct cse_state *state, const struct ir_func *func, struct ir_inst *inst);
static void cse_address_of(const struct cse_state *state, const struct ir_inst *inst, struct cse_address *address);
static int cse_same_base(const struct cse_memory *memory, const struct cse_address *address);
static int cse_cannot_overlap(const struct cse_memory *memory, const struct cse_address *address);
static int cse_ranges_disjoint(int64_t first_offset, uint64_t first_size, int64_t second_offset, uint64_t second_size);
static void cse_add_memory(struct cse_state *state, const struct cse_address *address, enum ir_type type, ir_vreg value);
static unsigned cse_load_inst(struct cse_state *state, const struct ir_func *func, struct ir_inst *inst);
static void cse_store_inst(struct cse_state *state, const struct ir_func *func, const struct ir_inst *inst);

/*
 * The name the command line gives each pass.  Kept in the order of the bits
 * of ir_pass; tests/opt-bisect.sh lists the same names.
 */
static const struct {
	const char *name;
	uint32_t pass;
} pass_names[] = {
	{ "short-branch", IR_PASS_SHORT_BRANCH },
	{ "push-saves", IR_PASS_PUSH_SAVES },
	{ "size-inline", IR_PASS_SIZE_INLINE },
	{ "no-function-align", IR_PASS_NO_FUNCTION_ALIGN },
	{ "slot-share", IR_PASS_SLOT_SHARE },
	{ "const-arith", IR_PASS_CONST_ARITH },
	{ "copy-target", IR_PASS_COPY_TARGET },
	{ "wide-copy", IR_PASS_WIDE_COPY },
	{ "drop-extend", IR_PASS_DROP_EXTEND },
	{ "place", IR_PASS_PLACE },
	{ "address", IR_PASS_ADDRESS },
	{ "fold-load", IR_PASS_FOLD_LOAD },
	{ "loop-test", IR_PASS_LOOP_TEST },
	{ "schedule", IR_PASS_SCHEDULE },
	{ "place-order", IR_PASS_PLACE_ORDER },
	{ "test-branch", IR_PASS_TEST_BRANCH }
};

/*
 * Returns the set of passes a level of optimization runs.  -Os (size) leaves
 * out the pass that makes the code larger and adds the passes that only make
 * it smaller.
 */
uint32_t
ir_passes_for(
	int level,
	int size)
{
	uint32_t passes;

	/* -O0 and -O1 run no pass of their own. */
	if (level < 2)
		return 0;

	/* The passes both -O2 and -Os run. */
	passes = IR_PASS_SHORT_BRANCH | IR_PASS_PUSH_SAVES | IR_PASS_SLOT_SHARE | IR_PASS_CONST_ARITH | IR_PASS_WIDE_COPY | IR_PASS_DROP_EXTEND | IR_PASS_PLACE | IR_PASS_ADDRESS | IR_PASS_FOLD_LOAD | IR_PASS_SCHEDULE | IR_PASS_PLACE_ORDER | IR_PASS_TEST_BRANCH;

	/* A copy of a loop's test makes the code larger, so only -O2 runs it. */
	if (size == 0)
		passes |= IR_PASS_LOOP_TEST;

	/* -Os also copies less and leaves out the padding before a function. */
	if (size != 0)
		passes |= IR_PASS_SIZE_INLINE | IR_PASS_NO_FUNCTION_ALIGN;

	return passes;
}

/*
 * Returns the bit of the pass named name, or 0 for a name of no pass.
 */
uint32_t
ir_pass_by_name(
	const char *name)
{
	size_t index;
	int comparison;

	/* Looks the name up in the table. */
	for (index = 0; index < ZC_COUNTOF(pass_names); index++) {
		comparison = strcmp(name, pass_names[index].name);
		if (comparison == 0)
			return pass_names[index].pass;
	}

	/* No pass has that name. */
	return 0;
}

/*
 * Optimizes every function of the module at level.
 */
void
ir_opt_run(
	struct ir_module *module,
	int level)
{
	struct ir_symbol *symbol;
	uint32_t symbol_count;
	uint32_t symbol_number;
	unsigned divide_changes;
	unsigned cleanup_changes;
	unsigned cleanup_round;
	unsigned copied_tests;
	int optimizes;

	/* A function with a region must have been outlined first; stopping here is better than making serial code. */
	if (module_has_omp_regions(module))
		zc_internal_error(__FILE__, __LINE__, "a function with an OpenMP region reached ir_opt_run before outlining");

	/* Every function learns its set of passes first, so that the passes, the inliner and the back end read one place. */
	assign_passes(module);

	/* Level 0 keeps the program as the front end made it. */
	optimizes = 0;
	if (level >= 1)
		optimizes = 1;

	/* The inliner optimizes each function, callees first, and copies the small ones into their callers. */
	if (optimizes != 0 && module->no_inline == 0) {
		ir_inline_run(module);
		optimizes = 0;
	}

	/* Optimizes each body the inliner did not, then keeps the constants out of the floating-point registers where those are not to be used; this comes last, since a store of an integer no longer matches the floating loads the passes pair it with. */
	symbol_count = ir_symbol_count(module);
	for (symbol_number = 0;
	     symbol_number < symbol_count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);
		if (symbol->func == NULL)
			continue;

		if (optimizes != 0)
			optimize_function(symbol->func, module);

		if ((symbol->func->passes & IR_PASS_CONST_ARITH) != 0) {
			divide_changes = ir_divide_function(module, symbol->func);
			if (divide_changes != 0) {
				/* Collapses shared quotient chains (such as x / d alongside x % d). */
				for (cleanup_round = 0; cleanup_round < 8U; cleanup_round++) {
					cleanup_changes = ir_opt_cse(symbol->func);
					cleanup_changes += ir_opt_copy_propagate(symbol->func);
					cleanup_changes += ir_opt_dead_code(symbol->func);
					if (cleanup_changes == 0)
						break;
				}
			}
		}

		/* Copies the tests of the loops only now, since a second way into a body would stop the sharing of values along a single chain of blocks. */
		copied_tests = ir_copy_loop_tests(symbol->func);
		if (copied_tests != 0) {
			/* A test now reached only from the entry of its loop joins the block before it. */
			ir_opt_simplify_cfg(symbol->func);
		}

		/* Folds constant address additions into loads, stores, and chained adds before block placement. */
		(void)ir_fold_offsets(module, symbol->func);

		if ((module->features & ZC_FEAT_GENERAL_REGS_ONLY) != 0)
			avoid_float_registers(module, symbol->func);

		/* Orders the blocks after all passes that add, remove, or split blocks have finished. */
		(void)ir_place_blocks(symbol->func);
	}
}

/*
 * Gives every function with a body the module's set of passes, or none when
 * its number (counted from 1 in symbol order) is outside the module's range,
 * and writes the number and name of each when the module asks for the list.
 */
static void
assign_passes(
	struct ir_module *module)
{
	struct ir_symbol *symbol;
	uint32_t symbol_count;
	uint32_t symbol_number;
	uint32_t function_number;
	int in_range;

	/* Numbers the functions that have a body, in the order of the symbols. */
	function_number = 0;
	symbol_count = ir_symbol_count(module);
	for (symbol_number = 0;
	     symbol_number < symbol_count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);
		if (symbol->func == NULL)
			continue;

		function_number++;

		/* A function outside the range is compiled as -O1 compiles it. */
		in_range = 1;
		if (function_number < module->opt_first)
			in_range = 0;
		else if (function_number > module->opt_last)
			in_range = 0;

		symbol->func->passes = 0;
		if (in_range)
			symbol->func->passes = module->passes;

		/* The list lets a range be chosen by name. */
		if (module->opt_list != 0)
			fprintf(stderr, "%lu %s\n", (unsigned long)function_number, symbol->name);
	}
}

/* Tells whether a defined function of the module still holds an OpenMP region. */
static int
module_has_omp_regions(
	const struct ir_module *module)
{
	const struct ir_symbol *symbol;
	uint32_t symbol_count;
	uint32_t symbol_number;

	/* Looks at the body of each defined function. */
	symbol_count = ir_symbol_count(module);
	for (symbol_number = 0;
	     symbol_number < symbol_count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);
		if (symbol->func != NULL && symbol->func->omp_regions.count != 0)
			return 1;
	}

	/* No function has a region. */
	return 0;
}

/*
 * Rewrites what a function does with floating constants so that it needs no
 * floating-point register, as far as the constants of one block allow.
 *
 * Arithmetic, conversions and comparisons of constants are folded, and a
 * float or double constant is stored as the integer of its bytes, which is
 * how an initializer sets a floating member.  A function with no floating
 * value is left as it is, at every level.
 */
static void
avoid_float_registers(
	const struct ir_module *module,
	struct ir_func *func)
{
	int has_float;

	/* Only a function that the back end would refuse is changed. */
	has_float = uses_float(func);
	if (has_float == 0)
		return;

	/* Folds the constants and stores their bytes; the constants themselves then have no use left and are removed. */
	(void)fold_function(module, func, 1);
	(void)ir_opt_dead_code(func);
}

/* Tells whether an instruction of the function has a floating type: 1 or 0. */
static int
uses_float(
	const struct ir_func *func)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	int is_float;

	/* Looks at the type of every instruction. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			is_float = ir_type_is_float(inst->type);
			if (is_float != 0)
				return 1;
		}
	}

	/* No instruction has a floating type. */
	return 0;
}

/*
 * Removes unreachable blocks, folds constant branches, threads empty blocks and merges straight-line blocks; returns the change count.
 */
unsigned
ir_opt_simplify_cfg(
	struct ir_func *func)
{
	unsigned total;
	unsigned changes;

	total = 0;

	/* Repeats the four steps until none finds anything, since each can leave work for the others. */
	changes = 1;
	while (changes != 0) {
		changes = remove_unreachable(func);
		changes += simplify_branches(func);
		changes += thread_empty_blocks(func);
		changes += merge_straight_blocks(func);
		total += changes;
	}

	/* Reports how many changes the cleanup made. */
	return total;
}

/*
 * Folds operations on known constants, keeping operations that would trap; returns the change count.
 */
unsigned
ir_opt_fold(
	const struct ir_module *module,
	struct ir_func *func)
{
	unsigned changes;

	/* A store keeps its type here, which the other passes pair with the type of the loads of the same place. */
	changes = fold_function(module, func, 0);

	/* Reports how many instructions and operands changed. */
	return changes;
}

/*
 * Promotes scalar slots whose address does not escape to registers; returns the change count.
 */
unsigned
ir_opt_promote(
	struct ir_func *func)
{
	enum ir_type type;
	uint32_t slot_count;
	uint32_t slot_number;
	unsigned promoted;
	int promotable;

	promoted = 0;
	slot_count = (uint32_t)func->slots.count;

	/* Promotes each slot that qualifies, in slot order. */
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		promotable = slot_promotable(func, slot_number, &type);
		if (!promotable)
			continue;

		promote_slot(func, slot_number, type);
		promoted++;
	}

	/* Reports how many slots became registers. */
	return promoted;
}

/*
 * Propagates copies within each block; returns the change count.
 */
unsigned
ir_opt_copy_propagate(
	struct ir_func *func)
{
	struct copy_state state;
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_operand *operand;
	struct ir_operand *replacement;
	ir_vreg vreg;
	ir_vreg result;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned operand_count;
	unsigned operand_number;
	unsigned changes;
	int valid;
	int allowed;
	size_t register_count;

	changes = 0;
	register_count = (size_t)func->vreg_count + 1;

	/* Makes the state: no register is a copy of anything at the start. */
	state.source = zc_xcalloc(register_count, sizeof(struct ir_operand));
	state.epoch = zc_xcalloc(register_count, sizeof(unsigned));
	state.version = zc_xcalloc(register_count, sizeof(unsigned));
	state.dest_version = zc_xcalloc(register_count, sizeof(unsigned));
	state.source_version = zc_xcalloc(register_count, sizeof(unsigned));
	state.current_epoch = 0;

	/* Walks every block; a new epoch forgets every copy of the previous block at once. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		state.current_epoch++;
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);

			/* Replaces each register operand that is still a copy of something its position can hold. */
			operand_count = ir_inst_operand_count(inst);
			for (operand_number = 0;
			     operand_number < operand_count;
			     operand_number++) {
				operand = ir_inst_operand_at(inst, operand_number);
				if (operand->kind != IR_OPD_VREG)
					continue;

				vreg = operand->u.vreg;
				if (state.epoch[vreg] != state.current_epoch)
					continue;

				/* The copy holds while neither the copy nor its source register was assigned again. */
				replacement = &state.source[vreg];
				valid = 1;
				if (state.version[vreg] != state.dest_version[vreg])
					valid = 0;

				if (replacement->kind == IR_OPD_VREG) {
					if (state.version[replacement->u.vreg] != state.source_version[vreg])
						valid = 0;
				}

				if (!valid)
					continue;

				allowed = position_allows(inst, operand_number, replacement->kind);
				if (!allowed)
					continue;

				*operand = *replacement;
				changes++;
			}

			/* The instruction's own assignment ends the copies that involved the register it sets. */
			result = inst->result;
			if (result == 0)
				continue;

			state.version[result]++;
			state.epoch[result] = 0;

			/* A copy of a register, a constant or a symbol address starts a new copy of the register. */
			if (inst->op != IR_COPY)
				continue;

			if (inst->a[0].kind == IR_OPD_NONE || inst->a[0].kind == IR_OPD_BLOCK)
				continue;

			if (inst->a[0].kind == IR_OPD_VREG && inst->a[0].u.vreg == result)
				continue;

			state.source[result] = inst->a[0];
			state.epoch[result] = state.current_epoch;
			state.dest_version[result] = state.version[result];
			state.source_version[result] = 0;
			if (inst->a[0].kind == IR_OPD_VREG)
				state.source_version[result] = state.version[inst->a[0].u.vreg];
		}
	}

	/* Releases the state. */
	free(state.source);
	free(state.epoch);
	free(state.version);
	free(state.dest_version);
	free(state.source_version);

	/* Reports how many operands were replaced. */
	return changes;
}

/*
 * Removes repeated computations and repeated loads along chains of blocks; returns the change count.
 *
 * A block whose only predecessor is another block runs right after the end
 * of that block, so everything known there is known at its start.  The
 * blocks form a forest by that rule (a join point or a loop header starts a
 * new tree), and each tree is walked from its root with what is known so
 * far; the walk takes back what a block added before it goes to its
 * sibling.  A register may be assigned many times, so every assignment gives
 * the register a new version and an entry is used only while the versions it
 * was made with are the current ones.
 *
 * A pure computation that is available in an earlier register becomes a
 * copy of that register.  A load becomes a copy of the register that holds
 * the value known to be at its address: the register an earlier load of the
 * same address set, or the one a store of the same type wrote there.  Calls,
 * atomics, fences, assembly, block copies and volatile accesses forget every
 * memory value; a store forgets the values it may overlap, which are all of
 * them except those at the same base register and a disjoint range.  The
 * copies are left for copy propagation and dead code removal.
 */
unsigned
ir_opt_cse(
	struct ir_func *func)
{
	struct cse_state state;
	struct cse_frame *stack;
	struct ir_block *block;
	uint32_t *first_child;
	uint32_t *next_sibling;
	unsigned char *is_child;
	unsigned char *visited;
	uint32_t block_count;
	uint32_t block_number;
	size_t inst_total;
	size_t register_count;
	unsigned changes;

	changes = 0;
	block_count = ir_block_count(func);
	register_count = (size_t)func->vreg_count + 1;

	/* Counts the instructions, which sizes the table of computations. */
	inst_total = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_total += ir_inst_count(block);
	}

	/* Makes the state: no register has been assigned and nothing is known. */
	state.version = zc_xcalloc(register_count, sizeof(unsigned));
	state.slot_of = zc_xcalloc(register_count, sizeof(uint32_t));
	state.slot_version = zc_xcalloc(register_count, sizeof(unsigned));
	state.next_version = 1;
	state.bucket_count = 16;
	while (state.bucket_count < inst_total)
		state.bucket_count *= 2;

	state.buckets = zc_xmalloc((size_t)state.bucket_count * sizeof(uint32_t));
	memset(state.buckets, 0xff, (size_t)state.bucket_count * sizeof(uint32_t));
	zc_vec_init(&state.exprs, sizeof(struct cse_expr));
	zc_vec_init(&state.memory, sizeof(struct cse_memory));
	zc_vec_init(&state.undo, sizeof(struct cse_undo));
	state.floor = 0;

	/* Makes the forest of blocks and the stack the walk uses. */
	first_child = zc_xmalloc((size_t)block_count * sizeof(uint32_t));
	next_sibling = zc_xmalloc((size_t)block_count * sizeof(uint32_t));
	is_child = zc_xcalloc(block_count, 1);
	visited = zc_xcalloc(block_count, 1);
	stack = zc_xmalloc((size_t)block_count * sizeof(struct cse_frame));
	cse_build_forest(func, first_child, next_sibling, is_child);

	/* Walks the tree under each root, in block order. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		if (is_child[block_number])
			continue;

		changes += cse_walk_tree(&state, func, block_number, first_child, next_sibling, visited, stack);
	}

	/* A block no root reaches is in a cycle that nothing enters; it is walked on its own with nothing known. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		if (visited[block_number])
			continue;

		changes += cse_walk_tree(&state, func, block_number, first_child, next_sibling, visited, stack);
	}

	/* Releases the state. */
	free(stack);
	free(visited);
	free(is_child);
	free(next_sibling);
	free(first_child);
	zc_vec_free(&state.undo);
	zc_vec_free(&state.memory);
	zc_vec_free(&state.exprs);
	free(state.buckets);
	free(state.slot_version);
	free(state.slot_of);
	free(state.version);

	/* Reports how many instructions became copies. */
	return changes;
}

/*
 * Removes computations whose results are never used and that have no side effect; returns the change count.
 */
unsigned
ir_opt_dead_code(
	struct ir_func *func)
{
	size_t slots_before;
	size_t slots_after;
	unsigned removed;
	unsigned total;

	total = 0;

	/* Sweeps until nothing more dies: removing a use can make the definition of its operand dead. */
	removed = sweep_dead_code(func);
	while (removed != 0) {
		total += removed;
		removed = sweep_dead_code(func);
	}

	/* Drops the slots no instruction refers to any more. */
	slots_before = func->slots.count;
	remove_unused_slots(func);
	slots_after = func->slots.count;
	total += (unsigned)(slots_before - slots_after);

	/* Reports how many instructions and slots were removed. */
	return total;
}

/*
 * Replaces a register that is a copy of another register, or of an integer constant, by its source in every use, including uses in other blocks; returns the number of operands replaced.
 *
 * Copy propagation stops at the end of a block.  This pass looks at the whole function instead: a register that is assigned once, by a copy, can be replaced by the copy's source in every use when the source holds the same value wherever the copy is read.  That holds when the source is never assigned again (a parameter nobody assigns, a register that no instruction sets, or one set once to an address or a constant), or when the source is set once, earlier in the very block that makes the copy.  In the second case a loop is the danger: in the part of the block between the source's assignment and the copy the register still holds the previous iteration's value, so a use there is left as it is.
 *
 * A register that is set once to an integer constant is replaced by the constant wherever the position takes an immediate.  A function that calls setjmp is left alone, because a register may be read again after a second return.
 */
unsigned
ir_opt_single_copies(
	struct ir_func *func)
{
	const struct ir_param *param;
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_operand *operand;
	enum ir_op *def_op;
	enum ir_type source_type;
	uint64_t *imm;
	uint32_t *def_block;
	uint32_t *def_index;
	ir_vreg *source;
	ir_vreg dest;
	ir_vreg root;
	ir_vreg from;
	unsigned char *defs;
	unsigned char *is_imm;
	unsigned char *copies_imm;
	unsigned char *stable;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	size_t param_count;
	size_t param_number;
	size_t register_count;
	unsigned operand_count;
	unsigned operand_number;
	unsigned steps;
	unsigned changes;
	int allowed;
	int candidate;

	/* A second return from setjmp would see values this pass assumed were settled. */
	if (func->calls_returns_twice)
		return 0;

	changes = 0;
	register_count = (size_t)func->vreg_count + 1;
	block_count = ir_block_count(func);

	/* Makes the tables: how often each register is assigned, and where. */
	def_op = zc_xcalloc(register_count, sizeof(enum ir_op));
	imm = zc_xcalloc(register_count, sizeof(uint64_t));
	def_block = zc_xcalloc(register_count, sizeof(uint32_t));
	def_index = zc_xcalloc(register_count, sizeof(uint32_t));
	source = zc_xcalloc(register_count, sizeof(ir_vreg));
	defs = zc_xcalloc(register_count, 1);
	is_imm = zc_xcalloc(register_count, 1);
	copies_imm = zc_xcalloc(register_count, 1);
	stable = zc_xcalloc(register_count, 1);

	/* First walk: records every assignment; the count stops at 2, which means "more than once". */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			dest = inst->result;
			if (dest == 0)
				continue;

			if (defs[dest] < 2)
				defs[dest]++;

			def_op[dest] = inst->op;
			def_block[dest] = block_number;
			def_index[dest] = inst_number;
			source[dest] = 0;
			is_imm[dest] = 0;
			copies_imm[dest] = 0;

			/* A copy of a register is a candidate; a copy of a constant or an integer constant is a known value. */
			if (inst->op == IR_COPY && inst->a[0].kind == IR_OPD_VREG)
				source[dest] = inst->a[0].u.vreg;

			if (inst->op == IR_COPY && inst->a[0].kind == IR_OPD_IMM) {
				copies_imm[dest] = 1;
				if (ir_type_is_int(inst->type)) {
					is_imm[dest] = 1;
					imm[dest] = inst->a[0].u.imm;
				}
			}

			if (inst->op == IR_CONST && ir_type_is_int(inst->type)) {
				is_imm[dest] = 1;
				imm[dest] = inst->imm_low;
			}
		}
	}

	/* A scalar parameter already holds one value when the function is entered, so one more assignment makes it two. */
	param_count = func->params.count;
	for (param_number = 0;
	     param_number < param_count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type == IR_BLK)
			continue;

		if (defs[param->vreg] >= 1)
			defs[param->vreg] = 2;
	}

	/* A stable register has one value however often the code runs: never assigned, or assigned once to an address or a constant. */
	for (dest = 1; dest < register_count; dest++) {
		if (defs[dest] == 0) {
			stable[dest] = 1;
			continue;
		}

		if (defs[dest] != 1)
			continue;

		if (def_op[dest] == IR_SLOTADDR || def_op[dest] == IR_GLOBALADDR || def_op[dest] == IR_CONST)
			stable[dest] = 1;

		if (def_op[dest] == IR_COPY && copies_imm[dest])
			stable[dest] = 1;
	}

	/* Keeps the sources that are safe to read in place of the copy. */
	for (dest = 1; dest < register_count; dest++) {
		from = source[dest];
		if (from == 0)
			continue;

		candidate = 0;
		if (defs[dest] == 1 && def_op[dest] == IR_COPY && from != dest) {
			source_type = ir_vreg_type(func, from);
			if (source_type == ir_vreg_type(func, dest)) {
				/* The source never changes. */
				if (stable[from])
					candidate = 1;

				/* The source is set once, earlier in the block that makes the copy. */
				if (defs[from] == 1 && def_block[from] == def_block[dest] && def_index[from] < def_index[dest])
					candidate = 1;
			}
		}

		if (!candidate)
			source[dest] = 0;
	}

	/* Second walk: replaces the operands. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			operand_count = ir_inst_operand_count(inst);
			for (operand_number = 0;
			     operand_number < operand_count;
			     operand_number++) {
				operand = ir_inst_operand_at(inst, operand_number);
				if (operand->kind != IR_OPD_VREG || operand->u.vreg == 0)
					continue;

				dest = operand->u.vreg;

				/* Follows the chain of copies to the register that holds the value (a bounded number of steps). */
				root = dest;
				for (steps = 0; steps < 64 && source[root] != 0; steps++)
					root = source[root];

				/* A register set once to an integer constant gives the constant, where the position takes one. */
				if (is_imm[root] && defs[root] == 1) {
					allowed = position_allows(inst, operand_number, IR_OPD_IMM);
					if (allowed) {
						*operand = ir_opd_imm(imm[root]);
						changes++;
						continue;
					}
				}

				if (root == dest)
					continue;

				/* Between the source's assignment and the copy, the copy holds the previous iteration's value. */
				if (!stable[root] && block_number == def_block[root]) {
					if (def_index[root] <= inst_number && inst_number < def_index[dest])
						continue;
				}

				operand->u.vreg = root;
				changes++;
			}
		}
	}

	/* Releases the tables. */
	free(stable);
	free(copies_imm);
	free(is_imm);
	free(defs);
	free(source);
	free(def_index);
	free(def_block);
	free(imm);
	free(def_op);

	/* Reports how many operands were replaced. */
	return changes;
}

/*
 * Finds the last assignment of vreg before the terminator of a block; stores the integer constant it sets and returns 1, or returns 0 when there is none or it sets something else.
 */
static int
last_constant_before_terminator(
	const struct ir_block *block,
	ir_vreg vreg,
	uint64_t *value)
{
	const struct ir_inst *inst;
	uint32_t inst_count;
	uint32_t inst_number;

	/* Looks backwards from the instruction before the terminator; the first assignment found is the one that reaches the end. */
	inst_count = ir_inst_count(block);
	for (inst_number = inst_count - 1; inst_number > 0; inst_number--) {
		inst = ir_inst_at(block, inst_number - 1);
		if (inst->result != vreg)
			continue;

		if (!ir_type_is_int(inst->type))
			return 0;

		if (inst->op == IR_CONST) {
			*value = inst->imm_low;
			return 1;
		}

		if (inst->op == IR_COPY && inst->a[0].kind == IR_OPD_IMM) {
			*value = inst->a[0].u.imm;
			return 1;
		}

		return 0;
	}

	/* No assignment in the block. */
	return 0;
}

/*
 * Sends a branch whose target only tests a value the branching block has just set to a constant straight to the side of the test that the constant selects; returns the number of branches redirected.
 *
 * Two forms of the target are known.  One is a comparison of a register with an immediate followed by a conditional branch on the comparison; the comparison's result is then set to its constant in the branching block, since another block may read it.  The other is a conditional branch on the register itself.  The target block is left in place: when nothing else reaches it, the cleanup of the flow graph removes it.  A function that calls setjmp is left alone.
 */
unsigned
ir_opt_thread_constant(
	struct ir_func *func)
{
	struct ir_block *block;
	struct ir_block *target_block;
	struct ir_inst *terminator;
	struct ir_inst *test;
	struct ir_inst *branch;
	struct ir_inst constant;
	enum ir_type test_type;
	uint64_t value;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t target_number;
	uint32_t destination;
	ir_vreg tested;
	ir_vreg flag;
	unsigned changes;
	int truth;
	int has_test;

	/* A second return from setjmp could arrive by a path this pass removed. */
	if (func->calls_returns_twice)
		return 0;

	changes = 0;
	block_count = ir_block_count(func);

	/* Looks at every block that ends in a plain branch. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		if (ir_inst_count(block) == 0)
			continue;

		terminator = ir_block_terminator(block);
		if (terminator == NULL || terminator->op != IR_BR)
			continue;

		target_number = terminator->a[0].u.block;
		if (target_number == block_number || target_number == 0)
			continue;

		/* The target is either "compare, then branch" or "branch". */
		target_block = ir_block_at(func, target_number);
		has_test = 0;
		flag = 0;
		tested = 0;
		test_type = IR_VOID;
		if (ir_inst_count(target_block) == 2) {
			test = ir_inst_at(target_block, 0);
			branch = ir_inst_at(target_block, 1);
			if (test->op != IR_ICMP || branch->op != IR_CBR)
				continue;

			if (test->a[0].kind != IR_OPD_VREG || test->a[1].kind != IR_OPD_IMM)
				continue;

			flag = test->result;
			tested = test->a[0].u.vreg;
			if (flag == 0 || flag == tested)
				continue;

			if (branch->a[0].kind != IR_OPD_VREG || branch->a[0].u.vreg != flag)
				continue;

			has_test = 1;
			test_type = test->type;
		} else if (ir_inst_count(target_block) == 1) {
			test = NULL;
			branch = ir_inst_at(target_block, 0);
			if (branch->op != IR_CBR || branch->a[0].kind != IR_OPD_VREG)
				continue;

			tested = branch->a[0].u.vreg;
			if (!ir_type_is_int(ir_vreg_type(func, tested)))
				continue;
		} else {
			continue;
		}

		/* The branching block has to set the tested register to a constant last. */
		if (!last_constant_before_terminator(block, tested, &value))
			continue;

		/* Decides the test at the width the register has; the branch reads the register at its own width. */
		if (has_test) {
			truth = int_compare_value(test->cond, test_type, value, test->a[1].u.imm);
		} else {
			truth = 0;
			if (zc_int_wrap(value, type_width(ir_vreg_type(func, tested)), 0) != 0)
				truth = 1;
		}

		destination = branch->a[2].u.block;
		if (truth)
			destination = branch->a[1].u.block;

		if (destination == target_number)
			continue;

		/* Keeps the comparison's result, which a later block may read, as the constant it would have been. */
		if (has_test) {
			memset(&constant, 0, sizeof(constant));
			constant.op = IR_CONST;
			constant.type = ir_vreg_type(func, flag);
			constant.result = flag;
			constant.imm_low = (uint64_t)truth;
			constant.loc = terminator->loc;
			insert_inst(block, ir_inst_count(block) - 1, &constant);
			terminator = ir_block_terminator(block);
		}

		terminator->a[0] = ir_opd_block(destination);
		changes++;
	}

	/* Reports how many branches were redirected. */
	return changes;
}

/*
 * Clears the address_taken mark of every slot that promotion could take once the mark is gone; returns the number of slots released.
 *
 * The front end marks a slot when its address is written with &, and a copy of a function body into its caller brings such marks along even when the address went nowhere.  The rules of promotion (every use of the address is a whole, non-volatile load or store of one type) are checked for every slot in one look over the function; a marked slot that passes loses its mark, and the next promotion turns it into a register.  A slot whose address is passed to a call, accessed in part, or accessed with a volatile or atomic operation fails the check and keeps its mark.  A function that calls setjmp is left alone.
 */
unsigned
ir_opt_release_slots(
	struct ir_func *func)
{
	struct ir_slot *slot;
	struct slot_use *uses;
	uint32_t slot_count;
	uint32_t slot_number;
	unsigned released;

	/* A slot kept in memory is what lets a value survive the second return from setjmp. */
	if (func->calls_returns_twice)
		return 0;

	released = 0;
	slot_count = (uint32_t)func->slots.count;
	uses = zc_xcalloc((size_t)slot_count + 1, sizeof(*uses));
	find_slot_uses(func, uses);

	/* Each marked slot that is loaded or stored, and only so, loses its mark. */
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		slot = ir_slot_at(func, slot_number);
		if (!slot->address_taken)
			continue;

		if (!uses[slot_number].addressed || uses[slot_number].rejected || uses[slot_number].type == IR_VOID)
			continue;

		slot->address_taken = 0;
		released++;
	}

	free(uses);

	/* Reports how many slots may now be promoted. */
	return released;
}

/*
 * Runs the whole optimization pipeline on one function.
 */
void
ir_opt_function(
	const struct ir_module *module,
	struct ir_func *func)
{
	optimize_function(func, module);
}

/*
 * Updates every block's index and every terminator target after blocks are
 * removed or reordered.
 */
void
ir_renumber_blocks(
	struct ir_func *func,
	const uint32_t *new_index)
{
	struct ir_block *block;
	struct ir_inst *terminator;
	uint32_t *target;
	uint32_t block_count;
	uint32_t block_number;
	unsigned target_count;
	unsigned target_index;

	/* Each block takes its place in the list as its number, and each terminator's targets the number their blocks now have. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		block->index = block_number;
		terminator = ir_block_terminator(block);
		if (terminator == NULL)
			continue;

		target_count = terminator_target_count(terminator);
		for (target_index = 0;
		     target_index < target_count;
		     target_index++) {
			target = terminator_target_at(terminator, target_index);
			if (new_index[*target] == IR_NONE)
				zc_internal_error(__FILE__, __LINE__, "a branch to a removed block");

			*target = new_index[*target];
		}
	}
}

/*
 * Runs the passes over one function until a round changes nothing, at most OPT_MAX_ROUNDS rounds.
 */
static void
optimize_function(
	struct ir_func *func,
	const struct ir_module *module)
{
	unsigned round;
	unsigned changes;

	/* Each round is the cleanup, the promotion (the first round only), folding, sharing of repeated values, propagation and removal. */
	for (round = 0;
	     round < OPT_MAX_ROUNDS;
	     round++) {
		changes = ir_opt_simplify_cfg(func);
		if (round == 0)
			changes += ir_opt_promote(func);

		changes += ir_opt_fold(module, func);
		changes += ir_opt_cse(func);
		changes += ir_opt_copy_propagate(func);
		changes += ir_opt_single_copies(func);
		changes += ir_opt_thread_constant(func);
		changes += ir_opt_dead_code(func);

		/* A round that changed nothing is the fixed point. */
		if (changes == 0)
			break;
	}
}

/*
 * Returns the width in bits of an integer type; any other type is held as 64 bits.
 */
static unsigned
type_width(
	enum ir_type type)
{
	/* The integer types carry their width. */
	switch (type) {
	case IR_I8:
		return 8;

	case IR_I16:
		return 16;

	case IR_I32:
		return 32;

	default:
		break;
	}

	/* I64, and the types that are not integers. */
	return 64;
}

/*
 * Returns the floating format of a floating type.
 */
static enum zc_fp_format
type_format(
	enum ir_type type)
{
	/* F80 is the x87 extended format, F128 is binary128. */
	switch (type) {
	case IR_F32:
		return ZC_FP_BINARY32;

	case IR_F80:
		return ZC_FP_X87_80;

	case IR_F128:
		return ZC_FP_BINARY128;

	default:
		break;
	}

	/* F64, and anything that is not floating. */
	return ZC_FP_BINARY64;
}

/*
 * Returns how many blocks a terminator can jump to.
 */
static unsigned
terminator_target_count(
	const struct ir_inst *inst)
{
	/* Each terminator names its blocks in its own way. */
	switch (inst->op) {
	case IR_BR:
		return 1;

	case IR_CBR:
		return 2;

	case IR_SWITCH:
		if (inst->switch_table == NULL)
			return 0;

		return inst->switch_table->case_count + 1;

	default:
		break;
	}

	/* A return or an unreachable marker leaves the function. */
	return 0;
}

/*
 * Returns where a terminator keeps its index-th target block (the default of a switch is the last).
 */
static uint32_t *
terminator_target_at(
	const struct ir_inst *inst,
	unsigned index)
{
	/* A branch has one target, in a[0]; a conditional branch has the true and false blocks in a[1] and a[2]. */
	if (inst->op == IR_BR)
		return (uint32_t *)&inst->a[0].u.block;

	if (inst->op == IR_CBR)
		return (uint32_t *)&inst->a[1 + index].u.block;

	/* A switch has its cases, then its default. */
	if (index < inst->switch_table->case_count)
		return &inst->switch_table->cases[index].block;

	return &inst->switch_table->default_block;
}

/*
 * Tells whether the operand at index of an instruction may be replaced by an operand of kind: 1 or 0.
 *
 * A register may replace a register anywhere.  A constant is accepted only
 * where the instruction takes an integer value (never in an address, a
 * size, a return value or an atomic or variable-argument operand).  A
 * symbol address is accepted only as the source of a copy.
 */
static int
position_allows(
	const struct ir_inst *inst,
	unsigned index,
	enum ir_operand_kind kind)
{
	const struct ir_call_arg *arg;
	unsigned first_argument;

	/* A register for a register: the type is the same by the rules of the IR. */
	if (kind == IR_OPD_VREG)
		return 1;

	/*
	 * A symbol address goes only into the source of a copy of an address.
	 * The register being replaced was itself set by a copy of a symbol
	 * address, so in a verified module its type, and the type of this copy,
	 * is the target's pointer type (I32 or I64), the only widths an
	 * address can have.
	 */
	if (kind == IR_OPD_GLOBAL) {
		if (inst->op == IR_COPY && index == 0 && (inst->type == IR_I64 || inst->type == IR_I32))
			return 1;

		return 0;
	}

	/* Nothing else is a value that can replace a register. */
	if (kind != IR_OPD_IMM)
		return 0;

	/* An integer immediate goes into the value operands of integer operations. */
	switch (inst->op) {
	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_MULHU:
	case IR_MULHS:
	case IR_ICMP:
		return index < 2;

	case IR_NEG:
	case IR_NOT:
	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		return index == 0;

	case IR_COPY:
		if (index != 0)
			return 0;

		return ir_type_is_int(inst->type);

	case IR_STORE:
		if (index != 1)
			return 0;

		return ir_type_is_int(inst->type);

	case IR_CBR:
	case IR_SWITCH:
		return index == 0;

	case IR_CALL:
		/* Only an integer argument takes an immediate; the callee, the address of an aggregate and a floating argument do not. */
		first_argument = OPT_INLINE_OPERANDS + 1;
		if (index < first_argument)
			return 0;

		if (index - first_argument >= inst->call->arg_count)
			return 0;

		arg = &inst->call->args[index - first_argument];
		return ir_type_is_int(arg->type);

	default:
		break;
	}

	/* Any other position needs a register. */
	return 0;
}

/*
 * Rewrites an instruction in place as the constant low (and high for the wide floating formats) of type, keeping its result and location.
 */
static void
rewrite_as_const(
	struct ir_inst *inst,
	enum ir_type type,
	uint64_t low,
	uint64_t high)
{
	struct zc_loc loc;
	ir_vreg result;

	/* Keeps what identifies the instruction: where it came from and the register it sets. */
	loc = inst->loc;
	result = inst->result;

	/* Starts from an empty instruction so no stale operand or field remains. */
	memset(inst, 0, sizeof(*inst));
	inst->op = IR_CONST;
	inst->type = type;
	inst->result = result;
	inst->imm_low = low;
	inst->imm_high = high;
	inst->loc = loc;
}

/*
 * Rewrites an instruction in place as a copy of source of the same type, keeping its result and location.
 */
static void
rewrite_as_copy(
	struct ir_inst *inst,
	const struct ir_operand *source)
{
	struct ir_operand saved;
	struct zc_loc loc;
	enum ir_type type;
	ir_vreg result;

	/* Keeps what identifies the instruction and the operand that stays. */
	saved = *source;
	loc = inst->loc;
	result = inst->result;
	type = inst->type;

	/* Starts from an empty instruction so no stale operand or field remains. */
	memset(inst, 0, sizeof(*inst));
	inst->op = IR_COPY;
	inst->type = type;
	inst->result = result;
	inst->a[0] = saved;
	inst->loc = loc;
}

/*
 * Rewrites a terminator in place as a branch to target, keeping its location.
 */
static void
rewrite_as_branch(
	struct ir_inst *inst,
	uint32_t target)
{
	struct zc_loc loc;

	/* Keeps where the terminator came from. */
	loc = inst->loc;

	/* Starts from an empty instruction so the old condition or table does not remain. */
	memset(inst, 0, sizeof(*inst));
	inst->op = IR_BR;
	inst->a[0] = ir_opd_block(target);
	inst->loc = loc;
}

/*
 * Inserts a copy of inst into the block so that it has the number index.
 */
static void
insert_inst(
	struct ir_block *block,
	uint32_t index,
	const struct ir_inst *inst)
{
	struct ir_inst *items;
	size_t count;

	/* Adds room at the end, which may move the items. */
	count = block->insts.count;
	zc_vec_push(&block->insts);

	/* Moves the instructions from index on up by one, then stores the new one. */
	items = block->insts.items;
	memmove(&items[index + 1], &items[index], (count - index) * sizeof(struct ir_inst));
	items[index] = *inst;
}

/*
 * Returns the largest number of operands of any instruction of a block.
 */
static unsigned
block_max_operands(
	const struct ir_block *block)
{
	const struct ir_inst *inst;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned operand_count;
	unsigned most;

	most = OPT_INLINE_OPERANDS;

	/* Looks at every instruction; only calls exceed the inline operands. */
	inst_count = ir_inst_count(block);
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);
		operand_count = ir_inst_operand_count(inst);
		if (operand_count > most)
			most = operand_count;
	}

	/* The size a use list for any instruction of the block needs. */
	return most;
}

/* Initializes an empty bit set of bits bits. */
static void
bitset_init(
	struct opt_bitset *set,
	size_t bits)
{
	size_t words;

	/* The number of words, at least one so the allocation is never empty. */
	words = (bits + OPT_WORD_BITS - 1) / OPT_WORD_BITS;
	if (words == 0)
		words = 1;

	/* All bits start clear. */
	set->bits = bits;
	set->word_count = words;
	set->words = zc_xcalloc(words, sizeof(uint32_t));
}

/* Frees a bit set's words. */
static void
bitset_free(
	struct opt_bitset *set)
{
	/* Releases the words; the set is empty afterwards. */
	free(set->words);
	set->words = NULL;
	set->bits = 0;
	set->word_count = 0;
}

/* Returns changed. */
static int
bitset_union_into(
	struct opt_bitset *target,
	const struct opt_bitset *source)
{
	size_t index;
	uint32_t merged;
	int changed;

	changed = 0;

	/* Adds every bit of the source to the target, noticing whether the target grew. */
	for (index = 0;
	     index < target->word_count;
	     index++) {
		merged = target->words[index] | source->words[index];
		if (merged != target->words[index])
			changed = 1;

		target->words[index] = merged;
	}

	/* Whether the target gained a bit. */
	return changed;
}

/*
 * Grows entry to use + (exit - def), the live-in set of a block; returns whether it grew.
 */
static int
bitset_transfer(
	struct opt_bitset *entry,
	const struct opt_bitset *use,
	const struct opt_bitset *exit,
	const struct opt_bitset *def)
{
	size_t index;
	uint32_t merged;
	int changed;

	changed = 0;

	/* A register is live on entry when the block reads it before writing it, or it is live on exit and the block does not write it. */
	for (index = 0;
	     index < entry->word_count;
	     index++) {
		merged = entry->words[index] | use->words[index] | (exit->words[index] & ~def->words[index]);
		if (merged != entry->words[index])
			changed = 1;

		entry->words[index] = merged;
	}

	/* Whether the set gained a bit. */
	return changed;
}

/* Tells whether a bit is set: 1 or 0. */
static int
bitset_test(
	const struct opt_bitset *set,
	size_t bit)
{
	uint32_t word;

	/* Reads the word that holds the bit. */
	word = set->words[bit / OPT_WORD_BITS];
	if ((word & ((uint32_t)1 << (bit % OPT_WORD_BITS))) != 0)
		return 1;

	return 0;
}

/* Sets a bit. */
static void
bitset_set(
	struct opt_bitset *set,
	size_t bit)
{
	/* Turns the bit on in its word. */
	set->words[bit / OPT_WORD_BITS] |= (uint32_t)1 << (bit % OPT_WORD_BITS);
}

/* Clears a bit. */
static void
bitset_clear(
	struct opt_bitset *set,
	size_t bit)
{
	/* Turns the bit off in its word. */
	set->words[bit / OPT_WORD_BITS] &= ~((uint32_t)1 << (bit % OPT_WORD_BITS));
}

/* Makes target a copy of source; both have the same size. */
static void
bitset_copy(
	struct opt_bitset *target,
	const struct opt_bitset *source)
{
	/* Copies the words. */
	memcpy(target->words, source->words, target->word_count * sizeof(uint32_t));
}

/*
 * Computes, for every block, the registers live when it ends.
 *
 * live_out is an array of one bit set per block that this function
 * initializes (each of vreg_count + 1 bits); the caller frees every set.
 * A register is live at a point when a path from there reads it before any
 * assignment.  The sets are the least solution of the backward equations
 * in = use + (out - def) and out = the union of the successors' in, found by
 * visiting the blocks last to first until nothing changes.
 */
static void
compute_liveness(
	const struct ir_func *func,
	struct opt_bitset *live_out)
{
	struct opt_bitset *use;
	struct opt_bitset *def;
	struct opt_bitset *live_in;
	const struct ir_block *block;
	const struct ir_inst *terminator;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t target;
	unsigned target_count;
	unsigned target_index;
	size_t bits;
	int changed;
	int grew;

	block_count = ir_block_count(func);
	bits = (size_t)func->vreg_count + 1;

	/* Makes the four sets of every block. */
	use = zc_xcalloc(block_count, sizeof(struct opt_bitset));
	def = zc_xcalloc(block_count, sizeof(struct opt_bitset));
	live_in = zc_xcalloc(block_count, sizeof(struct opt_bitset));
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		bitset_init(&use[block_number], bits);
		bitset_init(&def[block_number], bits);
		bitset_init(&live_in[block_number], bits);
		bitset_init(&live_out[block_number], bits);
		block = ir_block_at(func, block_number);
		collect_use_def(block, &use[block_number], &def[block_number]);
	}

	/* Visits the blocks from the last to the first until no set grows; sets only grow, so this ends. */
	changed = 1;
	while (changed) {
		changed = 0;
		for (block_number = block_count;
		     block_number > 0;
		     block_number--) {
			block = ir_block_at(func, block_number - 1);

			/* What is live when the block ends is what is live on entry to any block it can jump to. */
			terminator = ir_block_terminator(block);
			target_count = 0;
			if (terminator != NULL)
				target_count = terminator_target_count(terminator);

			for (target_index = 0;
			     target_index < target_count;
			     target_index++) {
				target = *terminator_target_at(terminator, target_index);
				grew = bitset_union_into(&live_out[block_number - 1], &live_in[target]);
				if (grew)
					changed = 1;
			}

			/* What is live on entry follows from the block's own reads and writes. */
			grew = bitset_transfer(&live_in[block_number - 1], &use[block_number - 1], &live_out[block_number - 1], &def[block_number - 1]);
			if (grew)
				changed = 1;
		}
	}

	/* Releases the working sets; the live-out sets are the caller's. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		bitset_free(&use[block_number]);
		bitset_free(&def[block_number]);
		bitset_free(&live_in[block_number]);
	}

	free(use);
	free(def);
	free(live_in);
}

/* Collects the registers a block reads before writing and the ones it writes. */
static void
collect_use_def(
	const struct ir_block *block,
	struct opt_bitset *use,
	struct opt_bitset *def)
{
	const struct ir_inst *inst;
	ir_vreg *uses;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned room;
	unsigned use_count;
	unsigned use_number;
	int written;

	/* Room for the register operands of the busiest instruction of the block. */
	room = block_max_operands(block);
	uses = zc_xmalloc(room * sizeof(ir_vreg));

	/* Walks the block in order: an instruction reads before it writes. */
	inst_count = ir_inst_count(block);
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);
		inst_uses(inst, uses, &use_count);

		/* A register read before the block writes it comes from outside the block. */
		for (use_number = 0;
		     use_number < use_count;
		     use_number++) {
			written = bitset_test(def, uses[use_number]);
			if (!written)
				bitset_set(use, uses[use_number]);
		}

		if (inst->result != 0)
			bitset_set(def, inst->result);
	}

	free(uses);
}

/*
 * Lists the registers an instruction reads.
 *
 * uses must have room for ir_inst_operand_count(inst) registers.  The callee,
 * the arguments and the result address of a call are read too.
 */
static void
inst_uses(
	const struct ir_inst *inst,
	ir_vreg *uses,
	unsigned *count)
{
	const struct ir_operand *operand;
	unsigned operand_count;
	unsigned operand_number;
	unsigned found;

	found = 0;

	/* Takes every operand that names a register. */
	operand_count = ir_inst_operand_count(inst);
	for (operand_number = 0;
	     operand_number < operand_count;
	     operand_number++) {
		/* Reads the operand only; it is not changed. */
		operand = ir_inst_operand_at((struct ir_inst *)inst, operand_number);
		if (operand->kind != IR_OPD_VREG)
			continue;

		uses[found] = operand->u.vreg;
		found++;
	}

	*count = found;
}

/*
 * Tells whether an instruction must be kept even when its result is unused: 1 or 0.
 *
 * Stores, calls, allocation, the stack and variable-argument operations,
 * atomics and fences, volatile loads and terminators have effects.  A
 * division is kept unless its divisor is a constant that cannot trap, so a
 * division by zero or of the smallest value by -1 still traps.
 */
static int
inst_has_side_effect(
	const struct ir_inst *inst)
{
	uint64_t divisor;
	uint64_t all_ones;
	unsigned width;

	/* Each operation is judged by what it does. */
	switch (inst->op) {
	case IR_COPY:
	case IR_CONST:
	case IR_SLOTADDR:
	case IR_GLOBALADDR:
	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_NEG:
	case IR_NOT:
	case IR_MULHU:
	case IR_MULHS:
	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
	case IR_FNEG:
	case IR_ICMP:
	case IR_FCMP:
	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
	case IR_SITOFP:
	case IR_UITOFP:
	case IR_FPTOSI:
	case IR_FPTOUI:
	case IR_FPEXT:
	case IR_FPTRUNC:
		return 0;

	case IR_LOAD:
		/* A volatile load is an observable access. */
		if ((inst->flags & IR_FLAG_VOLATILE) != 0)
			return 1;

		return 0;

	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
		/* Only a constant divisor that is not zero (and, for signed, not -1) rules out a trap. */
		if (inst->a[1].kind != IR_OPD_IMM)
			return 1;

		width = type_width(inst->type);
		divisor = zc_int_wrap(inst->a[1].u.imm, width, 0);
		if (divisor == 0)
			return 1;

		all_ones = zc_int_wrap(~(uint64_t)0, width, 0);
		if ((inst->op == IR_SDIV || inst->op == IR_SREM) && divisor == all_ones)
			return 1;

		return 0;

	default:
		break;
	}

	/* Everything else changes memory, the stack, the control flow or the outside world. */
	return 1;
}

/*
 * Removes the instructions whose results are dead once, and returns how many.
 *
 * An instruction goes when it has no effect and the register it sets is not
 * read before its next assignment on any path.  The only instruction that
 * assigns a register that is still read somewhere stays, so every register
 * that is read keeps a definition; a parameter counts as an assignment.  A
 * copy of a register to itself changes nothing and goes under the same
 * condition.
 */
static unsigned
sweep_dead_code(
	struct ir_func *func)
{
	struct opt_bitset *live_out;
	struct opt_bitset live;
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_inst *items;
	struct ir_param *param;
	ir_vreg *uses;
	unsigned *definitions;
	unsigned *reads;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	uint32_t kept;
	unsigned room;
	unsigned use_count;
	unsigned use_number;
	unsigned removed;
	size_t register_count;
	size_t count;
	size_t param_count;
	size_t param_number;
	int effect;
	int is_live;
	int self_copy;

	block_count = ir_block_count(func);
	if (block_count == 0)
		return 0;

	removed = 0;
	register_count = (size_t)func->vreg_count + 1;

	/* Computes what is live at the end of each block. */
	live_out = zc_xcalloc(block_count, sizeof(struct opt_bitset));
	compute_liveness(func, live_out);

	/* Counts the assignments and the reads of each register, the parameters counting as one assignment. */
	definitions = zc_xcalloc(register_count, sizeof(unsigned));
	reads = zc_xcalloc(register_count, sizeof(unsigned));
	param_count = func->params.count;
	for (param_number = 0;
	     param_number < param_count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type != IR_BLK)
			definitions[param->vreg]++;
	}

	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		room = block_max_operands(block);
		uses = zc_xmalloc(room * sizeof(ir_vreg));
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->result != 0)
				definitions[inst->result]++;

			inst_uses(inst, uses, &use_count);
			for (use_number = 0;
			     use_number < use_count;
			     use_number++)
				reads[uses[use_number]]++;
		}

		free(uses);
	}

	/* Walks each block backwards with the set of registers live after the instruction. */
	bitset_init(&live, register_count);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		bitset_copy(&live, &live_out[block_number]);
		room = block_max_operands(block);
		uses = zc_xmalloc(room * sizeof(ir_vreg));

		/* The instructions kept are packed at the end of the block, so that removing one moves no other. */
		items = block->insts.items;
		kept = ir_inst_count(block);
		for (inst_number = ir_inst_count(block);
		     inst_number > 0;
		     inst_number--) {
			inst = ir_inst_at(block, inst_number - 1);

			/* An instruction with no effect whose result nothing reads is removed, unless it is the only definition of a register that is read. */
			if (inst->result != 0) {
				effect = inst_has_side_effect(inst);
				is_live = bitset_test(&live, inst->result);
				self_copy = 0;
				if (inst->op == IR_COPY && inst->a[0].kind == IR_OPD_VREG && inst->a[0].u.vreg == inst->result)
					self_copy = 1;

				if (!effect && (!is_live || self_copy)) {
					if (reads[inst->result] == 0 || definitions[inst->result] > 1) {
						definitions[inst->result]--;
						removed++;
						continue;
					}
				}

				bitset_clear(&live, inst->result);
			}

			/* What the instruction reads is live before it. */
			inst_uses(inst, uses, &use_count);
			for (use_number = 0;
			     use_number < use_count;
			     use_number++)
				bitset_set(&live, uses[use_number]);

			/* Keeps the instruction, in the last place still free. */
			kept--;
			if (kept != inst_number - 1)
				items[kept] = *inst;
		}

		/* Closes the gap the removed instructions left at the front. */
		if (kept != 0) {
			count = block->insts.count;
			memmove(items, &items[kept], (count - kept) * sizeof(struct ir_inst));
			zc_vec_truncate(&block->insts, count - kept);
		}

		free(uses);
	}

	/* Releases the sets and the counts. */
	bitset_free(&live);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++)
		bitset_free(&live_out[block_number]);

	free(live_out);
	free(definitions);
	free(reads);

	/* Reports how many instructions were removed. */
	return removed;
}

/* Removes blocks no path from the entry reaches. */
static unsigned
remove_unreachable(
	struct ir_func *func)
{
	struct ir_block *block;
	struct ir_inst *terminator;
	unsigned char *reached;
	uint32_t *stack;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t target;
	uint32_t top;
	unsigned target_count;
	unsigned target_index;
	unsigned removed;

	block_count = ir_block_count(func);
	if (block_count == 0)
		return 0;

	/* The marks and an explicit stack for the depth-first walk; each block is pushed at most once. */
	reached = zc_xcalloc(block_count, 1);
	stack = zc_xmalloc(block_count * sizeof(uint32_t));

	/* Starts from the entry block. */
	reached[0] = 1;
	stack[0] = 0;
	top = 1;

	/* Follows the terminators' targets until no new block turns up. */
	while (top > 0) {
		top--;
		block_number = stack[top];
		block = ir_block_at(func, block_number);
		terminator = ir_block_terminator(block);
		target_count = 0;
		if (terminator != NULL)
			target_count = terminator_target_count(terminator);

		for (target_index = 0;
		     target_index < target_count;
		     target_index++) {
			target = *terminator_target_at(terminator, target_index);
			if (target >= block_count)
				zc_internal_error(__FILE__, __LINE__, "block out of range");

			if (reached[target])
				continue;

			reached[target] = 1;
			stack[top] = target;
			top++;
		}
	}

	/* Drops the blocks that were not reached. */
	removed = drop_blocks(func, reached);

	free(reached);
	free(stack);

	/* Reports how many blocks were removed. */
	return removed;
}

/*
 * Removes the blocks whose entry in keep is 0, keeps the others in order and renumbers; returns how many were removed.
 *
 * The entry block must be kept.
 */
static unsigned
drop_blocks(
	struct ir_func *func,
	const unsigned char *keep)
{
	struct ir_block *block;
	struct ir_block **place;
	uint32_t *new_index;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t kept;

	block_count = ir_block_count(func);

	/* Numbers the blocks that stay. */
	new_index = zc_xmalloc(block_count * sizeof(uint32_t));
	kept = 0;
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		if (keep[block_number]) {
			new_index[block_number] = kept;
			kept++;
		} else {
			new_index[block_number] = IR_NONE;
		}
	}

	/* Nothing to remove. */
	if (kept == block_count) {
		free(new_index);
		return 0;
	}

	/* Frees the blocks that go and moves the others down; a block never moves up, so no unread pointer is overwritten. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		if (!keep[block_number]) {
			zc_vec_free(&block->insts);
			free(block);
			continue;
		}

		place = zc_vec_at(&func->blocks, new_index[block_number]);
		*place = block;
	}

	zc_vec_truncate(&func->blocks, kept);

	/* Gives the blocks their new numbers and points every branch at them. */
	ir_renumber_blocks(func, new_index);

	free(new_index);

	/* Reports how many blocks went. */
	return block_count - kept;
}

/*
 * Turns a conditional branch with a constant or equal-target condition, and a switch on a constant, into a branch; returns how many.
 */
static unsigned
simplify_branches(
	struct ir_func *func)
{
	struct ir_block *block;
	struct ir_inst *terminator;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t target;
	unsigned case_number;
	unsigned changes;
	uint64_t value;

	changes = 0;

	/* Looks at the terminator of every block. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		terminator = ir_block_terminator(block);
		if (terminator == NULL)
			continue;

		if (terminator->op == IR_CBR) {
			/* Both ways lead to the same block, whatever the condition. */
			if (terminator->a[1].u.block == terminator->a[2].u.block) {
				target = terminator->a[1].u.block;
				rewrite_as_branch(terminator, target);
				changes++;
				continue;
			}

			/* A constant condition picks the way: nonzero is the true block. */
			if (terminator->a[0].kind == IR_OPD_IMM) {
				value = zc_int_wrap(terminator->a[0].u.imm, 32, 0);
				target = terminator->a[2].u.block;
				if (value != 0)
					target = terminator->a[1].u.block;

				rewrite_as_branch(terminator, target);
				changes++;
			}

			continue;
		}

		if (terminator->op != IR_SWITCH || terminator->switch_table == NULL)
			continue;

		if (terminator->a[0].kind != IR_OPD_IMM)
			continue;

		/* A constant value picks the case that matches its low bits, or the default. */
		value = zc_int_wrap(terminator->a[0].u.imm, type_width(terminator->type), 0);
		target = terminator->switch_table->default_block;
		for (case_number = 0;
		     case_number < terminator->switch_table->case_count;
		     case_number++) {
			if (terminator->switch_table->cases[case_number].value == value)
				target = terminator->switch_table->cases[case_number].block;
		}

		rewrite_as_branch(terminator, target);
		changes++;
	}

	/* Reports how many terminators became plain branches. */
	return changes;
}

/* Redirects branches through blocks that only branch. */
static unsigned
thread_empty_blocks(
	struct ir_func *func)
{
	struct ir_block *block;
	struct ir_inst *terminator;
	struct ir_inst *only;
	unsigned char *trampoline;
	uint32_t *target;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t final;
	uint32_t steps;
	unsigned target_count;
	unsigned target_index;
	unsigned changes;

	block_count = ir_block_count(func);
	if (block_count == 0)
		return 0;

	changes = 0;

	/* Marks the blocks, other than the entry, that hold only a branch to some other block. */
	trampoline = zc_xcalloc(block_count, 1);
	for (block_number = 1;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		if (inst_count != 1)
			continue;

		only = ir_inst_at(block, 0);
		if (only->op != IR_BR)
			continue;

		if (only->a[0].u.block == block_number)
			continue;

		trampoline[block_number] = 1;
	}

	/* Points every branch past the trampolines it reaches; a ring of trampolines is left as it is. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		terminator = ir_block_terminator(block);
		target_count = 0;
		if (terminator != NULL)
			target_count = terminator_target_count(terminator);

		for (target_index = 0;
		     target_index < target_count;
		     target_index++) {
			target = terminator_target_at(terminator, target_index);
			final = *target;
			steps = 0;
			while (trampoline[final] && steps <= block_count) {
				block = ir_block_at(func, final);
				only = ir_inst_at(block, 0);
				final = only->a[0].u.block;
				steps++;
			}

			/* The walk went round a ring of trampolines without finding a real block. */
			if (steps > block_count)
				continue;

			if (final == *target)
				continue;

			*target = final;
			changes++;
		}
	}

	free(trampoline);

	/* Reports how many branch targets were redirected. */
	return changes;
}

/* Merges a block into its only predecessor when that one only branches to it. */
static unsigned
merge_straight_blocks(
	struct ir_func *func)
{
	struct ir_block *first;
	struct ir_block *second;
	struct ir_inst *terminator;
	struct ir_inst *moved;
	struct ir_inst *added;
	unsigned *predecessors;
	unsigned char *keep;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t second_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned target_count;
	unsigned target_index;
	unsigned merged;
	int merging;

	block_count = ir_block_count(func);
	if (block_count == 0)
		return 0;

	merged = 0;

	/* Counts the branches that lead to each block, a block that two arms of one branch reach counting twice. */
	predecessors = zc_xcalloc(block_count, sizeof(unsigned));
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		first = ir_block_at(func, block_number);
		terminator = ir_block_terminator(first);
		target_count = 0;
		if (terminator != NULL)
			target_count = terminator_target_count(terminator);

		for (target_index = 0;
		     target_index < target_count;
		     target_index++) {
			second_number = *terminator_target_at(terminator, target_index);
			predecessors[second_number]++;
		}
	}

	/* Takes each block's successor into it while the block ends in a branch to a block nothing else reaches. */
	keep = zc_xmalloc(block_count);
	memset(keep, 1, block_count);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		if (!keep[block_number])
			continue;

		first = ir_block_at(func, block_number);
		merging = 1;
		while (merging) {
			terminator = ir_block_terminator(first);
			if (terminator == NULL || terminator->op != IR_BR) {
				merging = 0;
				continue;
			}

			/* The entry block, the block itself and a block with other ways in stay where they are. */
			second_number = terminator->a[0].u.block;
			if (second_number == block_number || second_number == 0) {
				merging = 0;
				continue;
			}

			if (predecessors[second_number] != 1 || !keep[second_number]) {
				merging = 0;
				continue;
			}

			/* Replaces the branch by the second block's instructions, which end in its terminator. */
			second = ir_block_at(func, second_number);
			inst_count = ir_inst_count(first);
			delete_inst(first, inst_count - 1);
			inst_count = ir_inst_count(second);
			for (inst_number = 0;
			     inst_number < inst_count;
			     inst_number++) {
				moved = ir_inst_at(second, inst_number);
				added = zc_vec_push(&first->insts);
				*added = *moved;
			}

			zc_vec_truncate(&second->insts, 0);
			keep[second_number] = 0;
			merged++;
		}
	}

	/* Removes the emptied blocks. */
	if (merged != 0)
		drop_blocks(func, keep);

	free(predecessors);
	free(keep);

	/* Reports how many blocks were merged. */
	return merged;
}

/*
 * Marks the registers that hold the address of a slot (the results of its slotaddr instructions); returns how many there are.
 */
static unsigned
mark_slot_addresses(
	const struct ir_func *func,
	uint32_t slot,
	unsigned char *mark)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned found;

	found = 0;

	/* Looks at every instruction for the address of this slot. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op != IR_SLOTADDR || inst->slot != slot || inst->result == 0)
				continue;

			mark[inst->result] = 1;
			found++;
		}
	}

	/* How many addresses of the slot were taken. */
	return found;
}

/*
 * Looks over a function once and judges every slot by the rules of
 * slot_promotable, without the mark of its address: uses, one zeroed entry
 * per slot, gets what each slot's address is used for.  A register that holds
 * the addresses of two slots rejects both.
 */
static void
find_slot_uses(
	const struct ir_func *func,
	struct slot_use *uses)
{
	const struct ir_param *param;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_operand *operand;
	struct slot_use *use;
	uint32_t *owner;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned operand_count;
	unsigned operand_number;
	size_t param_number;

	/* owner[v] is one more than the slot whose address register v holds, 0 for none. */
	owner = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(*owner));
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op != IR_SLOTADDR || inst->result == 0)
				continue;

			uses[inst->slot].addressed = 1;
			if (owner[inst->result] == 0) {
				owner[inst->result] = inst->slot + 1;
			} else if (owner[inst->result] != inst->slot + 1) {
				uses[inst->slot].rejected = 1;
				if (owner[inst->result] != SLOT_OWNER_SHARED)
					uses[owner[inst->result] - 1].rejected = 1;

				owner[inst->result] = SLOT_OWNER_SHARED;
			}
		}
	}

	/* The back end fills the slot of an aggregate parameter, and a parameter register that holds an address would be assigned by the ABI too. */
	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type == IR_BLK)
			uses[param->slot].rejected = 1;
		else if (owner[param->vreg] != 0 && owner[param->vreg] != SLOT_OWNER_SHARED)
			uses[owner[param->vreg] - 1].rejected = 1;
	}

	/* An address register may be assigned only by slotaddr and read only as the address of a whole, non-volatile load or store of one type. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->result != 0 && inst->op != IR_SLOTADDR && owner[inst->result] != 0 && owner[inst->result] != SLOT_OWNER_SHARED)
				uses[owner[inst->result] - 1].rejected = 1;

			operand_count = ir_inst_operand_count(inst);
			for (operand_number = 0;
			     operand_number < operand_count;
			     operand_number++) {
				/* Reads the operand only; it is not changed. */
				operand = ir_inst_operand_at((struct ir_inst *)inst, operand_number);
				if (operand->kind != IR_OPD_VREG || owner[operand->u.vreg] == 0 || owner[operand->u.vreg] == SLOT_OWNER_SHARED)
					continue;

				use = &uses[owner[operand->u.vreg] - 1];
				if (operand_number != 0 || (inst->op != IR_LOAD && inst->op != IR_STORE) ||
				    inst->offset != 0 || (inst->flags & IR_FLAG_VOLATILE) != 0 ||
				    inst->type == IR_VOID || inst->type == IR_BLK ||
				    (use->type != IR_VOID && inst->type != use->type)) {
					use->rejected = 1;
					continue;
				}

				use->type = inst->type;
			}
		}
	}

	free(owner);
}

/* Tells whether a slot is accessed only by whole loads and stores of one type. */
static int
slot_promotable(
	const struct ir_func *func,
	uint32_t slot,
	enum ir_type *type)
{
	const struct ir_slot *slot_info;
	const struct ir_param *param;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_operand *operand;
	unsigned char *mark;
	enum ir_type access_type;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned address_count;
	unsigned operand_count;
	unsigned operand_number;
	unsigned accesses;
	size_t param_count;
	size_t param_number;
	int rejected;

	/* A slot whose address the front end marked as escaping is never promoted. */
	slot_info = ir_slot_at(func, slot);
	if (slot_info->address_taken)
		return 0;

	/* The slot of an aggregate parameter is filled by the back end, not by instructions. */
	param_count = func->params.count;
	for (param_number = 0;
	     param_number < param_count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type == IR_BLK && param->slot == slot)
			return 0;
	}

	/* Finds the registers that hold the slot's address; a slot nobody takes the address of has nothing to promote. */
	mark = zc_xcalloc((size_t)func->vreg_count + 1, 1);
	address_count = mark_slot_addresses(func, slot, mark);
	if (address_count == 0) {
		free(mark);
		return 0;
	}

	rejected = 0;
	accesses = 0;
	access_type = IR_VOID;

	/* A parameter register that also holds the address would be assigned by the ABI too. */
	for (param_number = 0;
	     param_number < param_count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type != IR_BLK && mark[param->vreg])
			rejected = 1;
	}

	/* Checks every instruction: the address registers may be assigned only by the slot's slotaddr and read only as the address of a plain load or store of one type. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count && !rejected;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count && !rejected;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->result != 0 && mark[inst->result]) {
				if (inst->op != IR_SLOTADDR || inst->slot != slot)
					rejected = 1;
			}

			operand_count = ir_inst_operand_count(inst);
			for (operand_number = 0;
			     operand_number < operand_count && !rejected;
			     operand_number++) {
				/* Reads the operand only; it is not changed. */
				operand = ir_inst_operand_at((struct ir_inst *)inst, operand_number);
				if (operand->kind != IR_OPD_VREG || !mark[operand->u.vreg])
					continue;

				/* Only the address operand of a whole, non-volatile load or store at offset 0 is allowed; any other use lets the address escape. */
				if (operand_number != 0 || (inst->op != IR_LOAD && inst->op != IR_STORE)) {
					rejected = 1;
					continue;
				}

				if (inst->offset != 0 || (inst->flags & IR_FLAG_VOLATILE) != 0) {
					rejected = 1;
					continue;
				}

				if (inst->type == IR_VOID || inst->type == IR_BLK) {
					rejected = 1;
					continue;
				}

				/* Every access has to use the same type. */
				if (accesses != 0 && inst->type != access_type) {
					rejected = 1;
					continue;
				}

				access_type = inst->type;
				accesses++;
			}
		}
	}

	free(mark);

	/* A slot that is never loaded or stored needs no register. */
	if (rejected || accesses == 0)
		return 0;

	/* Succeeded: the slot is promotable and every access has this type. */
	*type = access_type;
	return 1;
}

/*
 * Rewrites a slot that slot_promotable accepted: its loads become copies from a new register, its stores copies into it.
 */
static void
promote_slot(
	struct ir_func *func,
	uint32_t slot,
	enum ir_type type)
{
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_inst init;
	struct ir_operand value;
	struct zc_loc loc;
	unsigned char *mark;
	ir_vreg promoted;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;

	/* The register that stands for the slot's contents. */
	promoted = ir_vreg_new(func, type);

	/* Finds the registers that hold the slot's address. */
	mark = zc_xcalloc((size_t)func->vreg_count + 1, 1);
	mark_slot_addresses(func, slot, mark);

	/* Turns each access through those registers into a copy. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op != IR_LOAD && inst->op != IR_STORE)
				continue;

			if (inst->a[0].kind != IR_OPD_VREG || !mark[inst->a[0].u.vreg])
				continue;

			if (inst->op == IR_LOAD) {
				/* The loaded value is the register's value. */
				value = ir_opd_vreg(promoted);
				rewrite_as_copy(inst, &value);
				continue;
			}

			/* The stored value becomes the register's value. */
			value = inst->a[1];
			rewrite_as_copy(inst, &value);
			inst->result = promoted;
		}
	}

	free(mark);

	/* Gives the register a value at the entry, so a read before any store is defined (it reads 0). */
	block = ir_block_at(func, 0);
	memset(&loc, 0, sizeof(loc));
	inst_count = ir_inst_count(block);
	if (inst_count != 0) {
		inst = ir_inst_at(block, 0);
		loc = inst->loc;
	}

	memset(&init, 0, sizeof(init));
	init.op = IR_CONST;
	init.type = type;
	init.result = promoted;
	init.loc = loc;
	insert_inst(block, 0, &init);
}

/*
 * Reads an integer operand as a constant of type when it is an immediate or a register known to hold one: 1 and the value, or 0.
 */
static int
operand_constant(
	const struct ir_operand *operand,
	enum ir_type type,
	const uint64_t *known,
	const unsigned char *is_known,
	uint64_t *value)
{
	/* An immediate is read at the instruction's width. */
	if (operand->kind == IR_OPD_IMM) {
		*value = zc_int_wrap(operand->u.imm, type_width(type), 0);
		return 1;
	}

	/* A register is known when an earlier instruction of the block set it to a constant. */
	if (operand->kind == IR_OPD_VREG && is_known[operand->u.vreg]) {
		*value = known[operand->u.vreg];
		return 1;
	}

	/* Anything else is not a constant. */
	return 0;
}

/*
 * Computes an integer binary operation with the interpreter's rules; returns 0 when the operation would trap (a zero divisor, the smallest value divided by -1, a shift count of the width or more), so it is left to the run.
 */
static int
int_binary_value(
	enum ir_op op,
	enum ir_type type,
	uint64_t left,
	uint64_t right,
	uint64_t *value)
{
	enum zc_int_op operation;
	enum zc_int_status status;
	uint64_t minimum;
	uint64_t result;
	unsigned width;
	int is_signed;
	int divides;

	/* Computes the upper 64 bits of a 64x64->128 product. */
	if (op == IR_MULHU || op == IR_MULHS) {
		if (type != IR_I64)
			return 0;

		is_signed = 0;
		if (op == IR_MULHS)
			is_signed = 1;

		result = ir_mulh64(left, right, is_signed);
		*value = result;
		return 1;
	}

	/* Chooses the arithmetic operation and whether the operands are read as signed. */
	is_signed = 0;
	divides = 0;
	switch (op) {
	case IR_ADD:
		operation = ZC_INT_ADD;
		break;

	case IR_SUB:
		operation = ZC_INT_SUB;
		break;

	case IR_MUL:
		operation = ZC_INT_MUL;
		break;

	case IR_SDIV:
		operation = ZC_INT_DIV;
		is_signed = 1;
		divides = 1;
		break;

	case IR_UDIV:
		operation = ZC_INT_DIV;
		divides = 1;
		break;

	case IR_SREM:
		operation = ZC_INT_REM;
		is_signed = 1;
		divides = 1;
		break;

	case IR_UREM:
		operation = ZC_INT_REM;
		divides = 1;
		break;

	case IR_AND:
		operation = ZC_INT_AND;
		break;

	case IR_OR:
		operation = ZC_INT_OR;
		break;

	case IR_XOR:
		operation = ZC_INT_XOR;
		break;

	case IR_SHL:
		operation = ZC_INT_SHL;
		break;

	case IR_LSHR:
		operation = ZC_INT_SHR;
		break;

	case IR_ASHR:
		operation = ZC_INT_SHR;
		is_signed = 1;
		break;

	default:
		/* Not an integer binary operation. */
		return 0;
	}

	/* Reads the operands at the type's width, sign-extended for a signed operation. */
	width = type_width(type);
	left = zc_int_wrap(left, width, is_signed);
	right = zc_int_wrap(right, width, is_signed);

	/* A zero divisor, and the smallest signed value divided by -1, trap at run time. */
	if (divides && right == 0)
		return 0;

	minimum = zc_int_wrap((uint64_t)1 << (width - 1), width, 1);
	if (divides && is_signed && left == minimum && right == (uint64_t)-1)
		return 0;

	/* A shift count of the width or more is undefined. */
	status = zc_int_binary(operation, left, right, width, is_signed, &result);
	if (status == ZC_INT_DIVIDE_BY_ZERO || status == ZC_INT_BAD_SHIFT)
		return 0;

	if (status == ZC_INT_OVERFLOW && divides)
		return 0;

	/* Succeeded: the result wrapped to the width. */
	*value = zc_int_wrap(result, width, 0);
	return 1;
}

/*
 * Evaluates an integer comparison of two values read at the width of type: 1 when it holds, else 0.
 */
static int
int_compare_value(
	enum ir_cond cond,
	enum ir_type type,
	uint64_t left,
	uint64_t right)
{
	unsigned width;
	int is_signed;
	int order;

	/* The signed conditions read the operands as signed, the others as unsigned. */
	is_signed = 0;
	switch (cond) {
	case IR_SLT:
	case IR_SLE:
	case IR_SGT:
	case IR_SGE:
		is_signed = 1;
		break;

	default:
		break;
	}

	width = type_width(type);
	left = zc_int_wrap(left, width, is_signed);
	right = zc_int_wrap(right, width, is_signed);
	order = zc_int_compare(left, right, is_signed);

	/* Turns the order into the condition's truth. */
	switch (cond) {
	case IR_EQ:
		if (order == 0)
			return 1;

		return 0;

	case IR_NE:
		if (order != 0)
			return 1;

		return 0;

	case IR_SLT:
	case IR_ULT:
		if (order < 0)
			return 1;

		return 0;

	case IR_SLE:
	case IR_ULE:
		if (order <= 0)
			return 1;

		return 0;

	case IR_SGT:
	case IR_UGT:
		if (order > 0)
			return 1;

		return 0;

	default:
		break;
	}

	/* IR_SGE and IR_UGE. */
	if (order >= 0)
		return 1;

	return 0;
}

/* Folds one instruction whose operands are known constants. */
static int
fold_inst(
	const struct ir_module *module,
	struct ir_inst *inst,
	const uint64_t *known,
	const unsigned char *is_known)
{
	uint64_t left;
	uint64_t right;
	uint64_t value;
	unsigned width;
	int have_left;
	int have_right;
	int folded;
	int truth;

	ZC_UNUSED_PARAMETER(module);

	/* Each operation folds by its own rule; the floating ones are the business of fold_float_inst. */
	switch (inst->op) {
	case IR_COPY:
		/* A copy of a constant is a constant (an address or a floating value is left alone). */
		if (!ir_type_is_int(inst->type))
			return 0;

		have_left = operand_constant(&inst->a[0], inst->type, known, is_known, &value);
		if (!have_left)
			return 0;

		rewrite_as_const(inst, inst->type, value, 0);
		return 1;

	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_SDIV:
	case IR_UDIV:
	case IR_SREM:
	case IR_UREM:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
	case IR_MULHU:
	case IR_MULHS:
		have_left = operand_constant(&inst->a[0], inst->type, known, is_known, &left);
		have_right = operand_constant(&inst->a[1], inst->type, known, is_known, &right);
		if (!have_left || !have_right)
			return 0;

		/* An operation that would trap is left for the run. */
		folded = int_binary_value(inst->op, inst->type, left, right, &value);
		if (!folded)
			return 0;

		rewrite_as_const(inst, inst->type, value, 0);
		return 1;

	case IR_NEG:
	case IR_NOT:
		have_left = operand_constant(&inst->a[0], inst->type, known, is_known, &left);
		if (!have_left)
			return 0;

		/* Negation is 0 - value, the complement flips every bit; both wrap at the width. */
		width = type_width(inst->type);
		if (inst->op == IR_NEG)
			value = zc_int_wrap((uint64_t)0 - left, width, 0);
		else
			value = zc_int_wrap(~left, width, 0);

		rewrite_as_const(inst, inst->type, value, 0);
		return 1;

	case IR_ICMP:
		have_left = operand_constant(&inst->a[0], inst->type, known, is_known, &left);
		have_right = operand_constant(&inst->a[1], inst->type, known, is_known, &right);
		if (!have_left || !have_right)
			return 0;

		truth = int_compare_value(inst->cond, inst->type, left, right);
		rewrite_as_const(inst, IR_I32, (uint64_t)truth, 0);
		return 1;

	case IR_SEXT:
	case IR_ZEXT:
	case IR_TRUNC:
		have_left = operand_constant(&inst->a[0], inst->from_type, known, is_known, &left);
		if (!have_left)
			return 0;

		/* Sign extension reads the source as signed at its own width; the others keep its low bits. */
		if (inst->op == IR_SEXT)
			value = zc_int_wrap(left, type_width(inst->from_type), 1);
		else
			value = zc_int_wrap(left, type_width(inst->from_type), 0);

		value = zc_int_wrap(value, type_width(inst->type), 0);
		rewrite_as_const(inst, inst->type, value, 0);
		return 1;

	default:
		break;
	}

	/* Nothing to fold. */
	return 0;
}

/*
 * Folds one floating-point instruction whose operands are known constants; returns 1 when it did.
 *
 * Nothing is folded when a NaN is read or would be made, or when the
 * operation is invalid (0/0, infinity minus infinity): the bits of such a
 * result are not the same on every machine.  Rounding, overflow to
 * infinity and division by zero are exact IEEE 754 results and are folded.
 */
static int
fold_float_inst(
	struct ir_inst *inst,
	const struct fold_state *state)
{
	struct zc_fp left;
	struct zc_fp right;
	struct zc_fp value;
	uint64_t bits;
	uint64_t source;
	unsigned status;
	int have_left;
	int have_right;
	int order;
	int truth;
	int is_signed;

	/* Each operation folds by its own rule. */
	switch (inst->op) {
	case IR_COPY:
		if (!ir_type_is_float(inst->type))
			return 0;

		have_left = fp_operand(&inst->a[0], state, &value);
		if (!have_left)
			return 0;

		if (value.kind == ZC_FP_NAN)
			return 0;

		rewrite_as_float_const(inst, inst->type, &value);
		return 1;

	case IR_FADD:
	case IR_FSUB:
	case IR_FMUL:
	case IR_FDIV:
		have_left = fp_operand(&inst->a[0], state, &left);
		have_right = fp_operand(&inst->a[1], state, &right);
		if (!have_left || !have_right)
			return 0;

		if (left.kind == ZC_FP_NAN || right.kind == ZC_FP_NAN)
			return 0;

		/* Computes in the type's format, which rounds the exact result. */
		if (inst->op == IR_FADD)
			status = zc_fp_add(&left, &right, type_format(inst->type), &value);
		else if (inst->op == IR_FSUB)
			status = zc_fp_sub(&left, &right, type_format(inst->type), &value);
		else if (inst->op == IR_FMUL)
			status = zc_fp_mul(&left, &right, type_format(inst->type), &value);
		else
			status = zc_fp_div(&left, &right, type_format(inst->type), &value);

		if ((status & ZC_FP_INVALID) != 0 || value.kind == ZC_FP_NAN)
			return 0;

		rewrite_as_float_const(inst, inst->type, &value);
		return 1;

	case IR_FNEG:
		have_left = fp_operand(&inst->a[0], state, &value);
		if (!have_left)
			return 0;

		if (value.kind == ZC_FP_NAN)
			return 0;

		/* Negation flips the sign bit, zero included. */
		value.negative = !value.negative;
		rewrite_as_float_const(inst, inst->type, &value);
		return 1;

	case IR_FCMP:
		have_left = fp_operand(&inst->a[0], state, &left);
		have_right = fp_operand(&inst->a[1], state, &right);
		if (!have_left || !have_right)
			return 0;

		/* The comparison orders the two values; 2 means unordered (a NaN), where only "not equal" holds. */
		order = zc_fp_compare(&left, &right);
		truth = 0;
		switch (inst->cond) {
		case IR_FEQ:
			if (order == 0)
				truth = 1;

			break;

		case IR_FNE:
			if (order != 0)
				truth = 1;

			break;

		case IR_FLT:
			if (order == -1)
				truth = 1;

			break;

		case IR_FLE:
			if (order == -1 || order == 0)
				truth = 1;

			break;

		case IR_FGT:
			if (order == 1)
				truth = 1;

			break;

		default:
			/* IR_FGE. */
			if (order == 1 || order == 0)
				truth = 1;

			break;
		}

		rewrite_as_const(inst, IR_I32, (uint64_t)truth, 0);
		return 1;

	case IR_SITOFP:
	case IR_UITOFP:
		have_left = operand_constant(&inst->a[0], inst->from_type, state->known, state->is_known, &source);
		if (!have_left)
			return 0;

		/* The integer converts to the nearest value of the floating format. */
		is_signed = 0;
		if (inst->op == IR_SITOFP)
			is_signed = 1;

		source = zc_int_wrap(source, type_width(inst->from_type), is_signed);
		zc_fp_from_int(source, is_signed, type_format(inst->type), &value);
		rewrite_as_float_const(inst, inst->type, &value);
		return 1;

	case IR_FPTOSI:
	case IR_FPTOUI:
		have_left = fp_operand(&inst->a[0], state, &left);
		if (!have_left)
			return 0;

		/* A value outside the range or a NaN is undefined, so it is left for the run. */
		is_signed = 0;
		if (inst->op == IR_FPTOSI)
			is_signed = 1;

		status = zc_fp_to_int(&left, type_width(inst->type), is_signed, &bits);
		if ((status & ZC_FP_INVALID) != 0)
			return 0;

		rewrite_as_const(inst, inst->type, zc_int_wrap(bits, type_width(inst->type), 0), 0);
		return 1;

	case IR_FPEXT:
	case IR_FPTRUNC:
		have_left = fp_operand(&inst->a[0], state, &value);
		if (!have_left)
			return 0;

		if (value.kind == ZC_FP_NAN)
			return 0;

		/* Converts the value to the result's format. */
		status = zc_fp_convert(&value, type_format(inst->from_type), type_format(inst->type));
		if ((status & ZC_FP_INVALID) != 0 || value.kind == ZC_FP_NAN)
			return 0;

		rewrite_as_float_const(inst, inst->type, &value);
		return 1;

	default:
		break;
	}

	/* Nothing to fold. */
	return 0;
}

/*
 * Reads a floating operand when it is a register known to hold a constant: 1 and the value, or 0.
 */
static int
fp_operand(
	const struct ir_operand *operand,
	const struct fold_state *state,
	struct zc_fp *value)
{
	/* Only a register can hold a floating value. */
	if (operand->kind != IR_OPD_VREG)
		return 0;

	if (!state->is_fp_known[operand->u.vreg])
		return 0;

	*value = state->fp_known[operand->u.vreg];

	/* The register's constant. */
	return 1;
}

/*
 * Rewrites an instruction in place as the floating constant value of type, as the object bytes of the format.
 */
static void
rewrite_as_float_const(
	struct ir_inst *inst,
	enum ir_type type,
	const struct zc_fp *value)
{
	unsigned char object[16];
	uint64_t low;
	uint64_t high;

	/* The constant is the bytes of the object, the low then the high 8 bytes, little endian. */
	memset(object, 0, sizeof(object));
	zc_fp_encode(value, type_format(type), object);
	low = zc_get_le(object, 8);
	high = zc_get_le(object + 8, 8);
	rewrite_as_const(inst, type, low, high);
}

/* Replaces an operation with an identity operand by a copy. */
static int
simplify_identity(
	struct ir_inst *inst,
	const uint64_t *known,
	const unsigned char *is_known)
{
	uint64_t left;
	uint64_t right;
	struct ir_operand keep;
	int have_left;
	int have_right;
	int left_zero;
	int right_zero;

	/* Only integer operations have identities; floating-point values have -0 and NaN to keep. */
	switch (inst->op) {
	case IR_ADD:
	case IR_SUB:
	case IR_MUL:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
	case IR_SHL:
	case IR_LSHR:
	case IR_ASHR:
		break;

	default:
		return 0;
	}

	have_left = operand_constant(&inst->a[0], inst->type, known, is_known, &left);
	have_right = operand_constant(&inst->a[1], inst->type, known, is_known, &right);
	left_zero = 0;
	right_zero = 0;
	if (have_left && left == 0)
		left_zero = 1;

	if (have_right && right == 0)
		right_zero = 1;

	/* A product or a conjunction with a zero is the constant zero. */
	if ((inst->op == IR_MUL || inst->op == IR_AND) && (left_zero || right_zero)) {
		rewrite_as_const(inst, inst->type, 0, 0);
		return 1;
	}

	/* A zero on the right that changes nothing: x + 0, x - 0, x | 0, x ^ 0 and the shifts by 0. */
	if (right_zero && inst->op != IR_MUL && inst->op != IR_AND) {
		keep = inst->a[0];
		rewrite_as_copy(inst, &keep);
		return 1;
	}

	/* A zero on the left that changes nothing: 0 + x, 0 | x, 0 ^ x. */
	if (left_zero && (inst->op == IR_ADD || inst->op == IR_OR || inst->op == IR_XOR)) {
		keep = inst->a[1];
		rewrite_as_copy(inst, &keep);
		return 1;
	}

	/* A one on either side of a product. */
	if (inst->op == IR_MUL && have_right && right == 1) {
		keep = inst->a[0];
		rewrite_as_copy(inst, &keep);
		return 1;
	}

	if (inst->op == IR_MUL && have_left && left == 1) {
		keep = inst->a[1];
		rewrite_as_copy(inst, &keep);
		return 1;
	}

	/* No identity applies. */
	return 0;
}

/* Folds the operations of a function on known constants, as ir_opt_fold describes; stores_bits also turns a store of a float or double constant into one of an integer. */
static unsigned
fold_function(
	const struct ir_module *module,
	struct ir_func *func,
	int stores_bits)
{
	struct fold_state state;
	struct ir_block *block;
	struct ir_inst *inst;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	size_t register_count;
	unsigned changes;

	changes = 0;
	register_count = (size_t)func->vreg_count + 1;

	/* Makes the state: nothing is known at the start. */
	state.known = zc_xcalloc(register_count, sizeof(uint64_t));
	state.is_known = zc_xcalloc(register_count, 1);
	state.fp_known = zc_xcalloc(register_count, sizeof(struct zc_fp));
	state.is_fp_known = zc_xcalloc(register_count, 1);
	zc_vec_init(&state.touched, sizeof(ir_vreg));
	state.stores_bits = stores_bits;

	/* Walks every block; constants are only followed inside one block, so the state is cleared at its end. */
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			changes += fold_one(module, inst, &state);
		}

		forget_known(&state);
	}

	/* Releases the state. */
	zc_vec_free(&state.touched);
	free(state.known);
	free(state.is_known);
	free(state.fp_known);
	free(state.is_fp_known);

	/* Reports how many instructions and operands changed. */
	return changes;
}

/*
 * Folds one instruction, replaces its known register operands by constants where that is allowed, and records what it sets; returns the number of changes.
 */
static unsigned
fold_one(
	const struct ir_module *module,
	struct ir_inst *inst,
	struct fold_state *state)
{
	unsigned changes;
	int folded;

	changes = 0;

	/* Tries the integer fold, then the floating fold, then the identities. */
	folded = fold_inst(module, inst, state->known, state->is_known);
	if (!folded)
		folded = fold_float_inst(inst, state);

	if (!folded)
		folded = simplify_identity(inst, state->known, state->is_known);

	if (folded)
		changes++;

	/* Puts constants into the operands that take them and constants on the right of the commutative operations. */
	changes += substitute_constants(inst, state);
	changes += canonicalize_commutative(inst);

	/* Where the floating-point registers are not used, stores a floating constant as an integer. */
	if (state->stores_bits != 0)
		changes += store_float_bits(inst, state);

	/* Remembers what the instruction set. */
	record_definition(inst, state);

	/* How many things changed. */
	return changes;
}

/*
 * Replaces each register operand that is known to hold an integer constant by that constant where the position takes one; returns how many.
 */
static unsigned
substitute_constants(
	struct ir_inst *inst,
	const struct fold_state *state)
{
	struct ir_operand *operand;
	unsigned operand_count;
	unsigned operand_number;
	unsigned changes;
	int allowed;

	changes = 0;

	/* Looks at every operand. */
	operand_count = ir_inst_operand_count(inst);
	for (operand_number = 0;
	     operand_number < operand_count;
	     operand_number++) {
		operand = ir_inst_operand_at(inst, operand_number);
		if (operand->kind != IR_OPD_VREG)
			continue;

		if (!state->is_known[operand->u.vreg])
			continue;

		allowed = position_allows(inst, operand_number, IR_OPD_IMM);
		if (!allowed)
			continue;

		*operand = ir_opd_imm(state->known[operand->u.vreg]);
		changes++;
	}

	/* How many operands became constants. */
	return changes;
}

/*
 * Turns a store of a known float or double constant into a store of the integer with the same bytes; returns 1 when it did.
 */
static unsigned
store_float_bits(
	struct ir_inst *inst,
	const struct fold_state *state)
{
	unsigned char object[16];
	struct zc_fp value;
	uint64_t bits;
	int is_known;

	/* Only the two formats that fill an integer exactly are stored so. */
	if (inst->op != IR_STORE)
		return 0;
	if (inst->type != IR_F32 && inst->type != IR_F64)
		return 0;

	is_known = fp_operand(&inst->a[1], state, &value);
	if (is_known == 0)
		return 0;

	/* Encodes the object bytes of the value and reads them back as the integer of the same size. */
	memset(object, 0, sizeof(object));
	zc_fp_encode(&value, type_format(inst->type), object);
	bits = zc_get_le(object, 8);

	/* Stores that integer instead, with the same address and width. */
	inst->a[1] = ir_opd_imm(bits);
	if (inst->type == IR_F32)
		inst->type = IR_I32;
	else
		inst->type = IR_I64;

	/* One store changed. */
	return 1;
}

/*
 * Moves an immediate of a commutative operation to the right operand; returns 1 when it swapped.
 */
static unsigned
canonicalize_commutative(
	struct ir_inst *inst)
{
	struct ir_operand saved;
	int commutative;

	/* Addition, multiplication and the bitwise operations commute, and so do equality and inequality. */
	commutative = 0;
	switch (inst->op) {
	case IR_ADD:
	case IR_MUL:
	case IR_MULHU:
	case IR_MULHS:
	case IR_AND:
	case IR_OR:
	case IR_XOR:
		commutative = 1;
		break;

	case IR_ICMP:
		if (inst->cond == IR_EQ || inst->cond == IR_NE)
			commutative = 1;

		break;

	default:
		break;
	}

	if (!commutative)
		return 0;

	/* An immediate on the left and something else on the right is swapped. */
	if (inst->a[0].kind != IR_OPD_IMM || inst->a[1].kind == IR_OPD_IMM)
		return 0;

	saved = inst->a[0];
	inst->a[0] = inst->a[1];
	inst->a[1] = saved;

	/* One swap. */
	return 1;
}

/*
 * Records what an instruction made known about the register it sets: a constant, or nothing.
 */
static void
record_definition(
	const struct ir_inst *inst,
	struct fold_state *state)
{
	unsigned char object[16];
	ir_vreg *touched;
	ir_vreg result;
	int newly_known;

	result = inst->result;
	if (result == 0)
		return;

	/* An assignment that is not a constant makes the register unknown. */
	if (inst->op != IR_CONST) {
		state->is_known[result] = 0;
		state->is_fp_known[result] = 0;
		return;
	}

	/* An integer constant is kept at the register's width. */
	newly_known = 0;
	if (ir_type_is_int(inst->type)) {
		if (!state->is_known[result])
			newly_known = 1;

		state->is_fp_known[result] = 0;
		state->known[result] = zc_int_wrap(inst->imm_low, type_width(inst->type), 0);
		state->is_known[result] = 1;
	} else {
		/* A floating constant is decoded from its object bytes. */
		if (!state->is_fp_known[result])
			newly_known = 1;

		state->is_known[result] = 0;
		memset(object, 0, sizeof(object));
		zc_put_le(object, inst->imm_low, 8);
		zc_put_le(object + 8, inst->imm_high, 8);
		zc_fp_decode(object, type_format(inst->type), &state->fp_known[result]);
		state->is_fp_known[result] = 1;
	}

	/* A register made known now is listed so the end of the block can forget it. */
	if (newly_known) {
		touched = zc_vec_push(&state->touched);
		*touched = result;
	}
}

/*
 * Forgets every constant, at the end of a block.
 */
static void
forget_known(
	struct fold_state *state)
{
	ir_vreg *touched;
	size_t count;
	size_t index;

	/* Clears the registers that were made known since the last forget. */
	count = state->touched.count;
	for (index = 0;
	     index < count;
	     index++) {
		touched = zc_vec_at(&state->touched, index);
		state->is_known[*touched] = 0;
		state->is_fp_known[*touched] = 0;
	}

	zc_vec_truncate(&state->touched, 0);
}

/* Drops slots no instruction refers to. */
static void
remove_unused_slots(
	struct ir_func *func)
{
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_param *param;
	struct ir_slot *from;
	struct ir_slot *to;
	unsigned char *used;
	uint32_t *new_number;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	uint32_t slot_count;
	uint32_t slot_number;
	uint32_t kept;
	size_t param_count;
	size_t param_number;

	slot_count = (uint32_t)func->slots.count;
	if (slot_count == 0)
		return;

	/* A slot is used when a slotaddr names it or an aggregate parameter lives in it. */
	used = zc_xcalloc(slot_count, 1);
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == IR_SLOTADDR && inst->slot < slot_count)
				used[inst->slot] = 1;
		}
	}

	param_count = func->params.count;
	for (param_number = 0;
	     param_number < param_count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type == IR_BLK && param->slot < slot_count)
			used[param->slot] = 1;
	}

	/* Packs the slots that stay to the front, in order, and remembers their new numbers. */
	new_number = zc_xmalloc(slot_count * sizeof(uint32_t));
	kept = 0;
	for (slot_number = 0;
	     slot_number < slot_count;
	     slot_number++) {
		if (!used[slot_number]) {
			new_number[slot_number] = IR_NONE;
			continue;
		}

		new_number[slot_number] = kept;
		from = ir_slot_at(func, slot_number);
		to = ir_slot_at(func, kept);
		*to = *from;
		kept++;
	}

	/* Nothing was removed. */
	if (kept == slot_count) {
		free(used);
		free(new_number);
		return;
	}

	zc_vec_truncate(&func->slots, kept);

	/* Points every slotaddr and aggregate parameter at the new numbers. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == IR_SLOTADDR && inst->slot < slot_count)
				inst->slot = new_number[inst->slot];
		}
	}

	for (param_number = 0;
	     param_number < param_count;
	     param_number++) {
		param = ir_param_at(func, (uint32_t)param_number);
		if (param->type == IR_BLK && param->slot < slot_count)
			param->slot = new_number[param->slot];
	}

	free(used);
	free(new_number);
}

/* Removes one instruction from a block. */
static void
delete_inst(
	struct ir_block *block,
	uint32_t index)
{
	struct ir_inst *items;
	size_t count;

	/* Closes the gap by moving the later instructions down. */
	count = block->insts.count;
	items = block->insts.items;
	memmove(&items[index], &items[index + 1], (count - index - 1) * sizeof(struct ir_inst));
	zc_vec_truncate(&block->insts, count - 1);
}

/*
 * Makes the forest of blocks for the walk: a block is a child of the block it
 * is entered from when that is its only entering edge.
 */
static void
cse_build_forest(
	const struct ir_func *func,
	uint32_t *first_child,
	uint32_t *next_sibling,
	unsigned char *is_child)
{
	const struct ir_block *block;
	const struct ir_inst *terminator;
	uint32_t *edge_count;
	uint32_t *source;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t target;
	unsigned target_count;
	unsigned target_number;

	block_count = ir_block_count(func);
	edge_count = zc_xcalloc(block_count, sizeof(uint32_t));
	source = zc_xcalloc(block_count, sizeof(uint32_t));

	/* Counts the edges that enter each block and remembers where the last one came from. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		if (inst_count == 0)
			continue;

		terminator = ir_inst_at(block, inst_count - 1);
		target_count = terminator_target_count(terminator);
		for (target_number = 0;
		     target_number < target_count;
		     target_number++) {
			target = *terminator_target_at(terminator, target_number);
			if (target >= block_count)
				continue;

			edge_count[target]++;
			source[target] = block_number;
		}
	}

	/* Starts with no children and every block a root. */
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		first_child[block_number] = CSE_NONE;
		next_sibling[block_number] = CSE_NONE;
		is_child[block_number] = 0;
	}

	/* Links each block with a single entering edge from another block under that block; the entry block is always a root. */
	for (block_number = block_count;
	     block_number > 1;
	     block_number--) {
		target = block_number - 1;
		if (edge_count[target] != 1)
			continue;

		if (source[target] == target)
			continue;

		is_child[target] = 1;
		next_sibling[target] = first_child[source[target]];
		first_child[source[target]] = target;
	}

	free(edge_count);
	free(source);
}

/*
 * Walks the tree of blocks under root with an empty state; returns the change count.
 *
 * The walk is iterative, since a chain of blocks can be long: a block is
 * entered, its children are walked one after the other, and what the block
 * added is taken back when it is left.
 */
static unsigned
cse_walk_tree(
	struct cse_state *state,
	struct ir_func *func,
	uint32_t root,
	const uint32_t *first_child,
	const uint32_t *next_sibling,
	unsigned char *visited,
	struct cse_frame *stack)
{
	struct cse_frame *frame;
	uint32_t child;
	size_t depth;
	unsigned changes;

	changes = 0;

	/* Enters the root. */
	visited[root] = 1;
	depth = 1;
	stack[0].block = root;
	stack[0].child = first_child[root];
	cse_save_scope(state, &stack[0].scope);
	changes += cse_walk_block(state, func, ir_block_at(func, root));

	/* Goes down to the next child that has not been walked, or up when there is none. */
	while (depth > 0) {
		frame = &stack[depth - 1];
		child = frame->child;
		while (child != CSE_NONE && visited[child])
			child = next_sibling[child];

		if (child == CSE_NONE) {
			cse_restore_scope(state, &frame->scope);
			depth--;
			continue;
		}

		frame->child = next_sibling[child];
		visited[child] = 1;
		stack[depth].block = child;
		stack[depth].child = first_child[child];
		cse_save_scope(state, &stack[depth].scope);
		depth++;
		changes += cse_walk_block(state, func, ir_block_at(func, child));
	}

	/* Reports how many instructions the walk rewrote. */
	return changes;
}

/* Records the size of the state, so that it can be taken back to this point. */
static void
cse_save_scope(
	const struct cse_state *state,
	struct cse_scope *scope)
{
	scope->undo_count = state->undo.count;
	scope->memory_count = state->memory.count;
	scope->floor = state->floor;
}

/* Takes back every step made since scope was recorded. */
static void
cse_restore_scope(
	struct cse_state *state,
	const struct cse_scope *scope)
{
	struct cse_undo undo;
	struct cse_expr *expr;
	struct cse_memory *memory;

	/* Takes back the steps in the reverse of the order they were made in. */
	while (state->undo.count > scope->undo_count) {
		undo = *(struct cse_undo *)zc_vec_at(&state->undo, state->undo.count - 1);
		zc_vec_truncate(&state->undo, state->undo.count - 1);

		switch (undo.kind) {
		case CSE_UNDO_VERSION:
			state->version[undo.index] = undo.value;
			break;

		case CSE_UNDO_EXPR:
			expr = zc_vec_at(&state->exprs, state->exprs.count - 1);
			state->buckets[undo.index] = expr->next;
			zc_vec_truncate(&state->exprs, state->exprs.count - 1);
			break;

		case CSE_UNDO_KILL:
			memory = zc_vec_at(&state->memory, undo.index);
			memory->dead = 0;
			break;
		}
	}

	/* The values the block added to the list go, and the window is what it was. */
	zc_vec_truncate(&state->memory, scope->memory_count);
	state->floor = scope->floor;
}

/*
 * Walks the instructions of one block in order, rewriting those whose value is already known; returns the change count.
 */
static unsigned
cse_walk_block(
	struct cse_state *state,
	struct ir_func *func,
	struct ir_block *block)
{
	struct ir_inst *inst;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned changes;
	int pure;

	changes = 0;
	inst_count = ir_inst_count(block);

	/* Each instruction is a computation, a load, a store, something that changes memory, or none of those. */
	for (inst_number = 0;
	     inst_number < inst_count;
	     inst_number++) {
		inst = ir_inst_at(block, inst_number);

		/* A computation of its operands alone may repeat one already made. */
		pure = ir_inst_is_pure(inst);
		if (pure != 0) {
			changes += cse_value_inst(state, func, inst);
		} else if (inst->op == IR_LOAD) {
			changes += cse_load_inst(state, func, inst);
		} else if (inst->op == IR_STORE) {
			cse_store_inst(state, func, inst);
		} else {
			if (cse_changes_memory(inst))
				cse_forget_memory(state);

			cse_define(state, inst->result);

			/* The register that now holds a frame slot's address names that slot as a base, however many registers do. */
			if (inst->op == IR_SLOTADDR) {
				state->slot_of[inst->result] = inst->slot + 1;
				state->slot_version[inst->result] = state->version[inst->result];
			}
		}
	}

	/* Reports how many instructions were rewritten. */
	return changes;
}

/*
 * Gives a register a new version, so that every entry made with the old one is stale.
 */
static void
cse_define(
	struct cse_state *state,
	ir_vreg vreg)
{
	struct cse_undo *undo;

	/* An instruction with no result assigns nothing. */
	if (vreg == 0)
		return;

	/* Keeps the old version for the walk to put back, then takes a version no one has had. */
	undo = zc_vec_push(&state->undo);
	undo->kind = CSE_UNDO_VERSION;
	undo->index = vreg;
	undo->value = state->version[vreg];
	state->version[vreg] = state->next_version;
	state->next_version++;
}

/*
 * Tells whether an instruction may change memory in a way the walk cannot describe: 1 or 0.
 */
static int
cse_changes_memory(
	const struct ir_inst *inst)
{
	/* Calls, atomics, fences, assembly, block operations and the variable-argument and stack operations. */
	switch (inst->op) {
	case IR_MEMCPY:
	case IR_MEMSET:
	case IR_ALLOCA:
	case IR_STACKRESTORE:
	case IR_ATOMIC_LOAD:
	case IR_ATOMIC_STORE:
	case IR_ATOMIC_RMW:
	case IR_CMPXCHG:
	case IR_FENCE:
	case IR_CALL:
	case IR_VASTART:
	case IR_VAARG:
	case IR_VACOPY:
	case IR_VAEND:
	case IR_ASM:
		return 1;

	default:
		break;
	}

	/* The rest only read memory, or do not touch it. */
	return 0;
}

/*
 * Gives up every known memory value.
 */
static void
cse_forget_memory(
	struct cse_state *state)
{
	/* The values below the floor are not looked at, so raising the floor to the end forgets them all at once. */
	state->floor = state->memory.count;
}

/* Mixes one value into a hash. */
static uint32_t
cse_mix(
	uint32_t hash,
	uint64_t value)
{
	hash ^= (uint32_t)(value & 0xffffffffU);
	hash *= 16777619U;
	hash ^= (uint32_t)(value >> 32);
	hash *= 16777619U;
	return hash;
}

/* Returns the version of the register an operand names; 0 for any other operand. */
static unsigned
cse_operand_version(
	const struct cse_state *state,
	const struct ir_operand *operand)
{
	if (operand->kind != IR_OPD_VREG)
		return 0;

	return state->version[operand->u.vreg];
}

/* Tells whether two operands are the same register, constant, symbol address or block: 1 or 0. */
static int
cse_operand_equal(
	const struct ir_operand *left,
	const struct ir_operand *right)
{
	/* The kinds must agree first; each kind then compares what it holds. */
	if (left->kind != right->kind)
		return 0;

	switch (left->kind) {
	case IR_OPD_VREG:
		return left->u.vreg == right->u.vreg;

	case IR_OPD_IMM:
		return left->u.imm == right->u.imm;

	case IR_OPD_GLOBAL:
		return left->u.global.symbol == right->u.global.symbol && left->u.global.offset == right->u.global.offset;

	case IR_OPD_BLOCK:
		return left->u.block == right->u.block;

	default:
		break;
	}

	/* Two empty operands are the same. */
	return 1;
}

/*
 * Returns the hash of the computation an instruction makes, with the versions its operands have now.
 */
static uint32_t
cse_hash(
	const struct cse_state *state,
	const struct ir_inst *inst)
{
	const struct ir_operand *operand;
	uint32_t hash;
	unsigned index;

	/* The operation and its types, condition and slot. */
	hash = 2166136261U;
	hash = cse_mix(hash, (uint64_t)inst->op);
	hash = cse_mix(hash, (uint64_t)inst->type);
	hash = cse_mix(hash, (uint64_t)inst->from_type);
	hash = cse_mix(hash, (uint64_t)inst->cond);
	hash = cse_mix(hash, (uint64_t)inst->slot);

	/* Each operand: what it is and, for a register, the version it has. */
	for (index = 0;
	     index < OPT_INLINE_OPERANDS;
	     index++) {
		operand = &inst->a[index];
		hash = cse_mix(hash, (uint64_t)operand->kind);
		if (operand->kind == IR_OPD_VREG)
			hash = cse_mix(hash, (uint64_t)operand->u.vreg);
		else if (operand->kind == IR_OPD_IMM)
			hash = cse_mix(hash, operand->u.imm);
		else if (operand->kind == IR_OPD_GLOBAL)
			hash = cse_mix(hash, ((uint64_t)operand->u.global.symbol << 32) ^ (uint64_t)operand->u.global.offset);

		hash = cse_mix(hash, (uint64_t)cse_operand_version(state, operand));
	}

	return hash;
}

/*
 * Tells whether an entry holds the value an instruction computes, now: 1 or 0.
 */
static int
cse_expr_matches(
	const struct cse_state *state,
	const struct ir_func *func,
	const struct cse_expr *expr,
	const struct ir_inst *inst)
{
	unsigned operand_number;

	/* The same operation on the same types, condition and slot. */
	if (expr->op != inst->op || expr->type != inst->type || expr->from_type != inst->from_type)
		return 0;

	if (expr->cond != inst->cond || expr->slot != inst->slot)
		return 0;

	/* The same operands, each register at the version it had when the entry was made. */
	for (operand_number = 0;
	     operand_number < OPT_INLINE_OPERANDS;
	     operand_number++) {
		if (!cse_operand_equal(&expr->operand[operand_number], &inst->a[operand_number]))
			return 0;

		if (expr->operand_version[operand_number] != cse_operand_version(state, &inst->a[operand_number]))
			return 0;
	}

	/* The register that holds the value must not have been assigned since, and must have the type of the result. */
	if (state->version[expr->result] != expr->result_version)
		return 0;

	if (ir_vreg_type(func, expr->result) != ir_vreg_type(func, inst->result))
		return 0;

	/* The entry holds the value. */
	return 1;
}

/*
 * Rewrites an instruction as a copy of a register, which has the type of the instruction's result.
 */
static void
cse_rewrite_as_copy(
	const struct ir_func *func,
	struct ir_inst *inst,
	ir_vreg source)
{
	struct ir_operand operand;

	/* The copy takes the register, and the type of the result (a comparison's own type is the type of its operands). */
	memset(&operand, 0, sizeof(operand));
	operand.kind = IR_OPD_VREG;
	operand.u.vreg = source;
	rewrite_as_copy(inst, &operand);
	inst->type = ir_vreg_type(func, inst->result);
}

/*
 * Handles a pure computation: it becomes a copy when the value is already in a register, and is entered otherwise; returns 1 for a rewrite.
 */
static unsigned
cse_value_inst(
	struct cse_state *state,
	const struct ir_func *func,
	struct ir_inst *inst)
{
	struct cse_expr *expr;
	struct cse_undo *undo;
	const struct cse_expr *found;
	uint32_t bucket;
	uint32_t index;
	unsigned operand_number;
	int reads_result;

	/* Looks for the value among the computations known so far. */
	bucket = cse_hash(state, inst) & (state->bucket_count - 1);
	index = state->buckets[bucket];
	while (index != CSE_NONE) {
		found = zc_vec_at(&state->exprs, index);
		if (cse_expr_matches(state, func, found, inst))
			break;

		index = found->next;
	}

	/* A value that is known becomes a copy; the result gets a new version unless the instruction already set that register to this value. */
	if (index != CSE_NONE) {
		found = zc_vec_at(&state->exprs, index);
		if (found->result != inst->result)
			cse_define(state, inst->result);

		cse_rewrite_as_copy(func, inst, found->result);
		return 1;
	}

	/* A value that is not known: the instruction assigns its result, which then holds the value. */
	reads_result = 0;
	for (operand_number = 0;
	     operand_number < OPT_INLINE_OPERANDS;
	     operand_number++) {
		if (inst->a[operand_number].kind == IR_OPD_VREG && inst->a[operand_number].u.vreg == inst->result)
			reads_result = 1;
	}

	cse_define(state, inst->result);

	/* An instruction that reads the register it sets cannot be found again, since its operand has a new version. */
	if (reads_result)
		return 0;

	/* Enters the computation at the head of its bucket. */
	expr = zc_vec_push(&state->exprs);
	expr->op = inst->op;
	expr->type = inst->type;
	expr->from_type = inst->from_type;
	expr->cond = inst->cond;
	expr->slot = inst->slot;
	for (operand_number = 0;
	     operand_number < OPT_INLINE_OPERANDS;
	     operand_number++) {
		expr->operand[operand_number] = inst->a[operand_number];
		expr->operand_version[operand_number] = cse_operand_version(state, &inst->a[operand_number]);
	}

	expr->result = inst->result;
	expr->result_version = state->version[inst->result];
	expr->next = state->buckets[bucket];
	state->buckets[bucket] = (uint32_t)(state->exprs.count - 1);

	/* The entry is taken back when the block is left. */
	undo = zc_vec_push(&state->undo);
	undo->kind = CSE_UNDO_EXPR;
	undo->index = bucket;
	undo->value = 0;

	/* The instruction is unchanged. */
	return 0;
}

/*
 * Describes the address of a load or a store: the base register or symbol, the offset and the size of the access.
 */
static void
cse_address_of(
	const struct cse_state *state,
	const struct ir_inst *inst,
	struct cse_address *address)
{
	const struct ir_operand *base;

	memset(address, 0, sizeof(*address));
	address->size = ir_type_size(inst->type);

	/* A register and an offset, or a symbol and an offset; anything else is not described. */
	base = &inst->a[0];
	if (base->kind == IR_OPD_VREG) {
		address->known = 1;
		address->base = CSE_BASE_REGISTER;
		address->vreg = base->u.vreg;
		address->version = state->version[base->u.vreg];
		address->offset = inst->offset;

		/* A register that holds the address of a frame slot is that slot. */
		if (state->slot_of[base->u.vreg] != 0 && state->slot_version[base->u.vreg] == address->version) {
			address->base = CSE_BASE_SLOT;
			address->slot = state->slot_of[base->u.vreg] - 1;
		}
	} else if (base->kind == IR_OPD_GLOBAL) {
		/* Each part is bounded before they are added, so that the sum cannot overflow. */
		if (base->u.global.offset <= CSE_OFFSET_LIMIT && base->u.global.offset >= -CSE_OFFSET_LIMIT &&
		    inst->offset <= CSE_OFFSET_LIMIT && inst->offset >= -CSE_OFFSET_LIMIT) {
			address->known = 1;
			address->base = CSE_BASE_SYMBOL;
			address->symbol = base->u.global.symbol;
			address->offset = base->u.global.offset + inst->offset;
		}
	}

	/* An offset too far from zero, or an access of no size, is not worked with. */
	if (address->offset > CSE_OFFSET_LIMIT || address->offset < -CSE_OFFSET_LIMIT || address->size == 0)
		address->known = 0;
}

/*
 * Tells whether a known memory value is addressed from the same base as an access, the register having the same value: 1 or 0.
 */
static int
cse_same_base(
	const struct cse_memory *memory,
	const struct cse_address *address)
{
	/* The same kind of base first. */
	if (memory->base != address->base)
		return 0;

	/* A register is the same base only at the version the access sees now, so that it holds the same address. */
	if (address->base == CSE_BASE_REGISTER)
		return memory->vreg == address->vreg && memory->base_version == address->version;

	if (address->base == CSE_BASE_SLOT)
		return memory->slot == address->slot;

	return memory->symbol == address->symbol;
}

/*
 * Tells whether an access cannot touch a byte of a known memory value: 1 or 0.
 *
 * That holds when both are measured from the same base at disjoint ranges,
 * and when they are in different frame slots.
 */
static int
cse_cannot_overlap(
	const struct cse_memory *memory,
	const struct cse_address *address)
{
	/* Two different frame slots are different objects. */
	if (memory->base == CSE_BASE_SLOT && address->base == CSE_BASE_SLOT && memory->slot != address->slot)
		return 1;

	/* The same base, and ranges that share no byte. */
	if (cse_same_base(memory, address))
		return cse_ranges_disjoint(memory->offset, memory->size, address->offset, address->size);

	return 0;
}

/*
 * Tells whether two byte ranges, given by offset and size, share no byte: 1 or 0.
 */
static int
cse_ranges_disjoint(
	int64_t first_offset,
	uint64_t first_size,
	int64_t second_offset,
	uint64_t second_size)
{
	if (first_offset + (int64_t)first_size <= second_offset)
		return 1;

	if (second_offset + (int64_t)second_size <= first_offset)
		return 1;

	return 0;
}

/*
 * Enters a value known to be in memory at an address, the register that holds it being value.
 */
static void
cse_add_memory(
	struct cse_state *state,
	const struct cse_address *address,
	enum ir_type type,
	ir_vreg value)
{
	struct cse_memory *memory;

	/* When the window is full the oldest value is given up. */
	if (state->memory.count - state->floor >= CSE_MEMORY_WINDOW)
		state->floor++;

	memory = zc_vec_push(&state->memory);
	memory->base = address->base;
	memory->vreg = address->vreg;
	memory->base_version = address->version;
	memory->symbol = address->symbol;
	memory->slot = address->slot;
	memory->offset = address->offset;
	memory->size = address->size;
	memory->type = type;
	memory->value = value;
	memory->value_version = state->version[value];
	memory->dead = 0;
}

/*
 * Handles a load: it becomes a copy when the value at its address is in a register, and is entered otherwise; returns 1 for a rewrite.
 */
static unsigned
cse_load_inst(
	struct cse_state *state,
	const struct ir_func *func,
	struct ir_inst *inst)
{
	struct cse_address address;
	const struct cse_memory *memory;
	size_t index;
	ir_vreg source;

	/* A volatile access is an observable event: it is kept, and nothing is known across it. */
	if ((inst->flags & IR_FLAG_VOLATILE) != 0) {
		cse_forget_memory(state);
		cse_define(state, inst->result);
		return 0;
	}

	/* Only scalar loads at an address the walk can describe are followed. */
	cse_address_of(state, inst, &address);
	if (!address.known || (!ir_type_is_int(inst->type) && !ir_type_is_float(inst->type))) {
		cse_define(state, inst->result);
		return 0;
	}

	/* Looks for the value among the known memory values, the newest first. */
	for (index = state->memory.count;
	     index > state->floor;
	     index--) {
		memory = zc_vec_at(&state->memory, index - 1);
		if (memory->dead || memory->type != inst->type || memory->offset != address.offset)
			continue;

		if (!cse_same_base(memory, &address))
			continue;

		/* The register that holds the value must not have been assigned since, and must have the type of the load. */
		if (state->version[memory->value] != memory->value_version)
			continue;

		if (ir_vreg_type(func, memory->value) != inst->type)
			continue;

		/* The value is in a register: the load becomes a copy of it. */
		source = memory->value;
		if (source != inst->result)
			cse_define(state, inst->result);

		cse_rewrite_as_copy(func, inst, source);
		return 1;
	}

	/* Not known: the load sets its result, which then holds the value, unless the load overwrote its own base register. */
	cse_define(state, inst->result);
	if (address.base == CSE_BASE_REGISTER && address.vreg == inst->result)
		return 0;

	cse_add_memory(state, &address, inst->type, inst->result);
	return 0;
}

/*
 * Handles a store: it gives up every known value it may overlap and, when it writes a register, enters that register as the value at its address.
 */
static void
cse_store_inst(
	struct cse_state *state,
	const struct ir_func *func,
	const struct ir_inst *inst)
{
	struct cse_address address;
	struct cse_memory *memory;
	struct cse_undo *undo;
	size_t index;

	/* A volatile store is an observable event; one at an address the walk cannot describe may change anything. */
	cse_address_of(state, inst, &address);
	if ((inst->flags & IR_FLAG_VOLATILE) != 0 || !address.known) {
		cse_forget_memory(state);
		return;
	}

	/* Every known value stays unless it is at the same base and a disjoint range: another base may be the same memory. */
	for (index = state->floor;
	     index < state->memory.count;
	     index++) {
		memory = zc_vec_at(&state->memory, index);
		if (memory->dead)
			continue;

		if (cse_cannot_overlap(memory, &address))
			continue;

		memory->dead = 1;
		undo = zc_vec_push(&state->undo);
		undo->kind = CSE_UNDO_KILL;
		undo->index = (uint32_t)index;
		undo->value = 0;
	}

	/* A scalar register of the type of the store is the value at the address now. */
	if (inst->a[1].kind != IR_OPD_VREG)
		return;

	if (!ir_type_is_int(inst->type) && !ir_type_is_float(inst->type))
		return;

	if (ir_vreg_type(func, inst->a[1].u.vreg) != inst->type)
		return;

	cse_add_memory(state, &address, inst->type, inst->a[1].u.vreg);
}

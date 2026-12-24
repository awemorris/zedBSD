/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inliner: copies the body of a function into the calls that name it.
 *
 * Functions are optimized callees first (a depth-first order of the strongly
 * connected components of the direct-call graph), so the cost of a callee is
 * its cost after its own optimization and its own copies.  A call is copied
 * when the callee is declared always_inline, when the callee is small, or
 * when the callee is internal and this is its only call, as long as such
 * copies do not nest too deep (a chain of functions that each call the next
 * once would otherwise be copied into one another to the end, and the body
 * of each would be optimized again at every step).  Four more limits keep
 * the code and the work from growing without bound: a callee that is not
 * tiny is not copied when its cost times the number of calls in the module
 * is large, a caller may grow to a multiple of its own cost (and to a fixed
 * floor), no caller grows past a hard ceiling, and the frame of a caller
 * grows only to a multiple of its own size (and to a fixed floor), so that a
 * copied callee's large local arrays do not sit in a recursive caller's
 * frame.  Calls inside one strongly connected component (recursion) are
 * never copied, and neither are calls of a function that another module may
 * replace.
 *
 * A copy puts the callee's registers, slots and blocks after the caller's,
 * turns the parameters into copies of the arguments and each return into a
 * copy of the result followed by a branch to the rest of the caller's block.
 * The copies of one callee in one caller share one set of slots.  A caller
 * that shares its slots by scope (IR_PASS_SLOT_SHARE) gives each copy slots
 * of its own instead, in a copy of the callee's scopes under the scope of
 * the call, and the copies share bytes because none of their scopes is
 * inside another's.  An internal callee whose last call was copied and whose
 * address is not taken is dropped from the module at once, so the memory
 * held stays near that of the biggest function rather than growing with
 * every body copied.
 *
 * Like the inliners of other compilers, a chain of always_inline functions
 * in which each calls the next more than once grows exponentially, since
 * such calls are copied whatever their size.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "ir/ir.h"

/* The cost of a callee that is copied wherever it is called. */
#define INLINE_SMALL	40

/* The same for a function declared inline. */
#define INLINE_HINTED	80

/* The same two limits for a caller compiled with the size-inline pass, which keeps copies from growing the code. */
#define INLINE_SIZE_SMALL	8
#define INLINE_SIZE_HINTED	40

/* A callee this small is copied however often it is called. */
#define INLINE_TINY	12

/* Above this, the cost of a callee times the number of calls in the module stops the copying. */
#define INLINE_SPREAD	12000

/* A caller may always grow to this cost. */
#define INLINE_FLOOR	2000

/* Or to this many times its own cost. */
#define INLINE_GROWTH	2

/* And never above this cost. */
#define INLINE_MAX	20000

/* A callee copied because its call is its only one may itself hold copies of that kind this many deep. */
#define INLINE_SINGLE_DEPTH	8

/* A caller's frame may always grow to this many bytes. */
#define INLINE_FRAME	256

/* Or by this many times its own size. */
#define INLINE_FRAME_GROWTH	10

/* What callee_inlinable remembers per symbol. */
#define INLINABLE_UNKNOWN	0
#define INLINABLE_YES		1
#define INLINABLE_NO		2

/*
 * Why a call is copied; the order is the order in which calls are accepted.
 */
enum inline_kind {
	INLINE_KIND_ALWAYS,
	INLINE_KIND_SMALL,
	INLINE_KIND_SINGLE
};

/*
 * One call of the function being worked on that may be copied.
 */
struct inline_site {
	uint32_t block;		/* the block of the call, before the expansion */
	uint32_t inst;		/* the call's position in the block */
	uint32_t callee;	/* the symbol; IR_NONE once dropped */
	unsigned cost;
	enum inline_kind kind;
};

/*
 * What the pass knows about the module while it runs; it lives for one call
 * of ir_inline_run.
 */
struct inline_state {
	struct ir_module *module;
	uint32_t symbol_count;
	unsigned *cost;			/* per symbol: the cost of the body once it is done */
	uint64_t *frame;		/* per symbol: the bytes of the slots of the body once it is done */
	unsigned *calls;		/* per symbol: direct calls in the module, kept up to date */
	unsigned char *address_used;	/* per symbol: referenced other than as a direct callee */
	uint32_t *scc;			/* per symbol: its strongly connected component */
	unsigned char *done;		/* per symbol: optimized and its own calls expanded */
	unsigned *depth;		/* per symbol: how deep the copies of single calls in its body nest */
	unsigned char *inlinable;	/* per symbol: what callee_inlinable found, once a done body was asked about */
	unsigned char *taken;		/* per symbol: 1 while the caller being worked on has accepted a call of it */
	uint32_t *slot_base;		/* per symbol: the first slot of its copies in the caller being expanded, or IR_NONE */
};

static unsigned inst_cost(const struct ir_inst *inst);
static unsigned func_cost(const struct ir_func *func);
static uint64_t func_frame(const struct ir_func *func);
static int direct_callee(const struct ir_module *module, const struct ir_inst *inst, uint32_t *symbol);
static void count_references(struct inline_state *state);
static uint32_t *number_sccs(struct inline_state *state, uint32_t *count);
static int callee_inlinable(struct inline_state *state, uint32_t symbol);
static int body_inlinable(const struct inline_state *state, uint32_t symbol);
static int site_matches(const struct ir_inst *inst, const struct ir_func *callee);
static int site_compare(const void *left, const void *right);
static int site_position_compare(const void *left, const void *right);
static unsigned inline_calls(struct inline_state *state, struct ir_func *func);
static void expand_sites(struct inline_state *state, struct ir_func *func, const struct inline_site *sites, unsigned count);
static uint32_t copy_parent(const struct ir_func *func, const struct ir_inst *call, int nested);
static uint32_t copy_scopes(struct ir_func *func, const struct ir_func *callee, uint32_t parent);
static uint32_t copy_slots(struct ir_func *func, const struct ir_func *callee, uint32_t scope_base);
static void expand_site(struct inline_state *state, struct ir_func *func, struct ir_block *piece, const struct ir_inst *call, const struct ir_func *callee, uint32_t slot_base, uint32_t scope_base, struct zc_vec *order, struct zc_vec *final);
static void drop_body(struct inline_state *state, uint32_t symbol);
static int is_runtime_name(const struct ir_module *module, const char *name);
static void compact_vregs(struct ir_func *func);
static void compact_scopes(struct ir_func *func);

/*
 * Optimizes every function, callees first, copying callees into callers.
 */
void
ir_inline_run(
	struct ir_module *module)
{
	struct inline_state state;
	struct ir_func *func;
	uint32_t *order;
	uint32_t order_count;
	uint32_t index;
	uint32_t symbol;
	unsigned expanded;

	/* The per-symbol tables; one more than the symbols so an empty module still gets a table. */
	memset(&state, 0, sizeof(state));
	state.module = module;
	state.symbol_count = ir_symbol_count(module);
	state.cost = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.cost));
	state.frame = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.frame));
	state.calls = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.calls));
	state.address_used = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.address_used));
	state.scc = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.scc));
	state.done = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.done));
	state.depth = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.depth));
	state.inlinable = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.inlinable));
	state.taken = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.taken));
	state.slot_base = zc_xcalloc((size_t)state.symbol_count + 1, sizeof(*state.slot_base));
	for (index = 0;
	     index <= state.symbol_count;
	     index++)
		state.slot_base[index] = IR_NONE;

	/* How each symbol is used, and the order in which the functions are worked on. */
	count_references(&state);
	order = number_sccs(&state, &order_count);

	/* Each function is optimized, then the calls it can take are copied in, then the result is optimized again. */
	for (index = 0;
	     index < order_count;
	     index++) {
		symbol = order[index];
		func = ir_symbol_at(module, symbol)->func;
		ir_opt_function(module, func);
		expanded = inline_calls(&state, func);

		/* A copy leaves registers nobody uses and slots whose address went nowhere; the passes clean them up. */
		if (expanded != 0) {
			compact_vregs(func);
			ir_opt_function(module, func);
			if (ir_opt_release_slots(func) != 0)
				ir_opt_function(module, func);

			compact_vregs(func);
		}

		/* The scopes nothing names any more would be copied again into every caller. */
		compact_scopes(func);

		/* The cost and the frame callers see are those of the finished body. */
		state.cost[symbol] = func_cost(func);
		state.frame[symbol] = func_frame(func);
		state.done[symbol] = 1;
	}

	/* The tables are no longer needed. */
	free(order);
	free(state.cost);
	free(state.frame);
	free(state.calls);
	free(state.address_used);
	free(state.scc);
	free(state.done);
	free(state.depth);
	free(state.inlinable);
	free(state.taken);
	free(state.slot_base);
}

/*
 * Returns what one instruction adds to the cost of a body.
 */
static unsigned
inst_cost(
	const struct ir_inst *inst)
{
	/* Copies and branches are free; a call costs its arguments; a switch costs its cases. */
	switch (inst->op) {
	case IR_BR:
	case IR_COPY:
	case IR_UNREACHABLE:
		return 0;

	case IR_CALL:
		if (inst->call == NULL)
			return 1;

		return 1 + inst->call->arg_count;

	case IR_SWITCH:
		if (inst->switch_table == NULL)
			return 1;

		return 1 + inst->switch_table->case_count;

	default:
		break;
	}

	/* Every other instruction costs one. */
	return 1;
}

/*
 * Returns the cost of a body: the sum over all its instructions.
 */
static unsigned
func_cost(
	const struct ir_func *func)
{
	const struct ir_block *block;
	uint32_t block_count;
	uint32_t block_number;
	uint32_t inst_count;
	uint32_t inst_number;
	unsigned total;

	total = 0;
	block_count = ir_block_count(func);
	for (block_number = 0;
	     block_number < block_count;
	     block_number++) {
		block = ir_block_at(func, block_number);
		inst_count = ir_inst_count(block);
		for (inst_number = 0;
		     inst_number < inst_count;
		     inst_number++)
			total += inst_cost(ir_inst_at(block, inst_number));
	}

	return total;
}

/*
 * Returns the bytes the slots of a body take in its frame: where the slots of
 * different scopes share bytes (IR_PASS_SLOT_SHARE), the end of the frame as
 * ir_frame_place lays it out, and otherwise their sizes, each rounded up to
 * its alignment.
 */
static uint64_t
func_frame(
	const struct ir_func *func)
{
	const struct ir_slot *slot;
	struct ir_frame_object *objects;
	uint64_t total;
	uint64_t align;
	uint32_t slot_number;
	unsigned largest_align;

	if ((func->passes & IR_PASS_SLOT_SHARE) != 0) {
		objects = zc_xcalloc((size_t)func->slots.count + 1, sizeof(*objects));
		for (slot_number = 0;
		     slot_number < func->slots.count;
		     slot_number++) {
			slot = ir_slot_at(func, slot_number);
			objects[slot_number].size = slot->size;
			objects[slot_number].align = slot->align == 0 ? 1 : slot->align;
			objects[slot_number].scope = slot->scope;
		}

		total = ir_frame_place(objects, (uint32_t)func->slots.count, func->scopes.items, (uint32_t)func->scopes.count, 0, &largest_align);
		free(objects);

		/* Succeeded: the frame with its shared bytes counted once. */
		return total;
	}

	total = 0;
	for (slot_number = 0;
	     slot_number < func->slots.count;
	     slot_number++) {
		slot = ir_slot_at(func, slot_number);
		align = slot->align == 0 ? 1 : slot->align;
		total = (total + align - 1) / align * align;
		total += slot->size;
	}

	return total;
}

/*
 * Tells whether an instruction is a call of a function symbol by name, and which symbol.
 */
static int
direct_callee(
	const struct ir_module *module,
	const struct ir_inst *inst,
	uint32_t *symbol)
{
	const struct ir_symbol *callee;

	/* A call through a register, or one with no description, is not direct. */
	if (inst->op != IR_CALL)
		return 0;

	if (inst->call == NULL)
		return 0;

	if (inst->call->callee.kind != IR_OPD_GLOBAL)
		return 0;

	/* The call goes to the symbol itself, not to a place beyond it. */
	if (inst->call->callee.u.global.offset != 0)
		return 0;

	callee = ir_symbol_at(module, inst->call->callee.u.global.symbol);
	if (callee->kind != IR_SYM_FUNCTION)
		return 0;

	*symbol = inst->call->callee.u.global.symbol;
	return 1;
}

/*
 * Counts the direct calls of every function and marks every symbol that is referenced in another way.
 */
static void
count_references(
	struct inline_state *state)
{
	const struct ir_module *module;
	struct ir_symbol *symbol;
	struct ir_func *func;
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_operand *operand;
	const struct ir_data_reloc *reloc;
	uint32_t symbol_number;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t callee;
	unsigned operand_count;
	unsigned operand_number;
	size_t reloc_number;
	int is_direct;

	module = state->module;
	for (symbol_number = 0;
	     symbol_number < state->symbol_count;
	     symbol_number++) {
		symbol = ir_symbol_at(module, symbol_number);

		/* An address stored in data is a reference by address. */
		if (symbol->data != NULL) {
			for (reloc_number = 0;
			     reloc_number < symbol->data->relocs.count;
			     reloc_number++) {
				reloc = zc_vec_at(&symbol->data->relocs, reloc_number);
				state->address_used[reloc->symbol] = 1;
			}
		}

		func = symbol->func;
		if (func == NULL)
			continue;

		for (block_number = 0;
		     block_number < ir_block_count(func);
		     block_number++) {
			block = ir_block_at(func, block_number);
			for (inst_number = 0;
			     inst_number < ir_inst_count(block);
			     inst_number++) {
				inst = ir_inst_at(block, inst_number);
				is_direct = direct_callee(module, inst, &callee);

				/* Every symbol operand but the callee of a direct call takes the symbol's address. */
				operand_count = ir_inst_operand_count(inst);
				for (operand_number = 0;
				     operand_number < operand_count;
				     operand_number++) {
					operand = ir_inst_operand_at(inst, operand_number);
					if (operand->kind != IR_OPD_GLOBAL)
						continue;

					/* The callee is the first position after a[0] to a[2]. */
					if (is_direct && operand_number == 3)
						continue;

					state->address_used[operand->u.global.symbol] = 1;
				}

				if (is_direct)
					state->calls[callee]++;
			}
		}
	}
}

/*
 * Numbers the strongly connected components of the direct-call graph and returns the defined functions in the order the components finish, which puts a callee before its callers; count receives their number.
 *
 * The depth-first search is Tarjan's, kept on explicit stacks so that a long chain of calls does not use the C stack.
 */
static uint32_t *
number_sccs(
	struct inline_state *state,
	uint32_t *count)
{
	const struct ir_module *module;
	struct ir_func *func;
	struct ir_block *block;
	struct ir_inst *inst;
	uint32_t *index;
	uint32_t *low;
	unsigned char *on_stack;
	uint32_t *stack;
	uint32_t *order;
	uint32_t *walk_symbol;
	uint32_t *walk_block;
	uint32_t *walk_inst;
	uint32_t symbol_count;
	uint32_t stack_top;
	uint32_t walk_top;
	uint32_t counter;
	uint32_t order_count;
	uint32_t scc_count;
	uint32_t root;
	uint32_t node;
	uint32_t other;
	uint32_t parent;
	int descended;

	module = state->module;
	symbol_count = state->symbol_count;
	index = zc_xcalloc((size_t)symbol_count + 1, sizeof(*index));
	low = zc_xcalloc((size_t)symbol_count + 1, sizeof(*low));
	on_stack = zc_xcalloc((size_t)symbol_count + 1, sizeof(*on_stack));
	stack = zc_xcalloc((size_t)symbol_count + 1, sizeof(*stack));
	order = zc_xcalloc((size_t)symbol_count + 1, sizeof(*order));
	walk_symbol = zc_xcalloc((size_t)symbol_count + 1, sizeof(*walk_symbol));
	walk_block = zc_xcalloc((size_t)symbol_count + 1, sizeof(*walk_block));
	walk_inst = zc_xcalloc((size_t)symbol_count + 1, sizeof(*walk_inst));
	stack_top = 0;
	counter = 1;
	order_count = 0;
	scc_count = 0;

	for (root = 0;
	     root < symbol_count;
	     root++) {
		if (ir_symbol_at(module, root)->func == NULL)
			continue;

		if (index[root] != 0)
			continue;

		/* Starts a search at a function nobody reached yet. */
		walk_top = 0;
		walk_symbol[walk_top] = root;
		walk_block[walk_top] = 0;
		walk_inst[walk_top] = 0;
		walk_top++;
		index[root] = counter;
		low[root] = counter;
		counter++;
		stack[stack_top++] = root;
		on_stack[root] = 1;

		while (walk_top > 0) {
			node = walk_symbol[walk_top - 1];
			func = ir_symbol_at(module, node)->func;
			descended = 0;

			/* Resumes the scan of the function's calls where it stopped. */
			while (walk_block[walk_top - 1] < ir_block_count(func)) {
				block = ir_block_at(func, walk_block[walk_top - 1]);
				if (walk_inst[walk_top - 1] >= ir_inst_count(block)) {
					walk_block[walk_top - 1]++;
					walk_inst[walk_top - 1] = 0;
					continue;
				}

				inst = ir_inst_at(block, walk_inst[walk_top - 1]);
				walk_inst[walk_top - 1]++;
				if (!direct_callee(module, inst, &other))
					continue;

				if (ir_symbol_at(module, other)->func == NULL)
					continue;

				/* A callee not seen yet is searched next. */
				if (index[other] == 0) {
					index[other] = counter;
					low[other] = counter;
					counter++;
					stack[stack_top++] = other;
					on_stack[other] = 1;
					walk_symbol[walk_top] = other;
					walk_block[walk_top] = 0;
					walk_inst[walk_top] = 0;
					walk_top++;
					descended = 1;
					break;
				}

				/* A callee still on the stack is in the same component as this function or one below it. */
				if (on_stack[other] && index[other] < low[node])
					low[node] = index[other];
			}

			if (descended)
				continue;

			/* The function's calls are all seen; if it is the root of a component, the component is complete. */
			if (low[node] == index[node]) {
				do {
					other = stack[--stack_top];
					on_stack[other] = 0;
					state->scc[other] = scc_count;
					order[order_count++] = other;
				} while (other != node);

				scc_count++;
			}

			/* The parent's low link takes the child's. */
			walk_top--;
			if (walk_top > 0) {
				parent = walk_symbol[walk_top - 1];
				if (low[node] < low[parent])
					low[parent] = low[node];
			}
		}
	}

	free(index);
	free(low);
	free(on_stack);
	free(stack);
	free(walk_symbol);
	free(walk_block);
	free(walk_inst);
	*count = order_count;
	return order;
}

/*
 * Tells whether the body of a function may be copied into another function; the answer is kept, since a body that is done no longer changes.
 */
static int
callee_inlinable(
	struct inline_state *state,
	uint32_t symbol)
{
	/* Each body is looked at once, however many calls name it. */
	if (state->inlinable[symbol] == INLINABLE_UNKNOWN)
		state->inlinable[symbol] = body_inlinable(state, symbol) ? INLINABLE_YES : INLINABLE_NO;

	return state->inlinable[symbol] == INLINABLE_YES;
}

/*
 * Works out whether the body of a function may be copied into another function.
 */
static int
body_inlinable(
	const struct inline_state *state,
	uint32_t symbol)
{
	const struct ir_module *module;
	const struct ir_symbol *callee;
	const struct ir_func *func;
	const struct ir_block *block;
	uint32_t param_number;
	uint32_t block_number;
	uint32_t inst_number;

	module = state->module;
	callee = ir_symbol_at(module, symbol);
	func = callee->func;
	if (func == NULL)
		return 0;

	/* The function's own wishes, and what the linker may do to it. */
	if (func->inline_mode == IR_INLINE_NEVER)
		return 0;

	if (callee->weak)
		return 0;

	if (callee->section != NULL)
		return 0;

	/* In an object that may be shared, another module may replace an exported default-visibility function. */
	if (module->may_be_shared != 0 &&
	    callee->linkage != IR_LINK_INTERNAL &&
	    callee->visibility == ZC_STV_DEFAULT &&
	    func->inline_mode != IR_INLINE_ALWAYS)
		return 0;

	/* Bodies that depend on their own frame or on how they were called. */
	if (func->variadic)
		return 0;

	if (func->calls_alloca)
		return 0;

	if (func->saves_all_callee_saved)
		return 0;

	if (func->calls_returns_twice)
		return 0;

	if (func->omp_regions.count != 0)
		return 0;

	/* A value of an aggregate type is passed in memory; not handled yet. */
	if (func->ret_type == IR_BLK)
		return 0;

	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		if (ir_param_at(func, param_number)->type == IR_BLK)
			return 0;
	}

	/* Operations that name the frame of the function they are in. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			switch (ir_inst_at(block, inst_number)->op) {
			case IR_VASTART:
			case IR_ALLOCA:
			case IR_STACKSAVE:
			case IR_STACKRESTORE:
			case IR_FRAMEADDR:
			case IR_RETADDR:
				return 0;

			default:
				break;
			}
		}
	}

	return 1;
}

/*
 * Tells whether a call passes what the callee takes and expects what it returns.
 */
static int
site_matches(
	const struct ir_inst *inst,
	const struct ir_func *callee)
{
	const struct ir_call *call;
	unsigned arg_number;

	call = inst->call;
	if (call->unprototyped || call->variadic)
		return 0;

	if (call->fixed_count != call->arg_count)
		return 0;

	if (call->arg_count != callee->params.count)
		return 0;

	if (call->ret_type != callee->ret_type)
		return 0;

	/* A result with nothing to hold it. */
	if (inst->result != 0 && call->ret_type == IR_VOID)
		return 0;

	for (arg_number = 0;
	     arg_number < call->arg_count;
	     arg_number++) {
		if (call->args[arg_number].type != ir_param_at(callee, arg_number)->type)
			return 0;

		if (call->args[arg_number].type == IR_BLK)
			return 0;
	}

	return 1;
}

/*
 * Orders sites by kind, then by cost, then by position.
 */
static int
site_compare(
	const void *left,
	const void *right)
{
	const struct inline_site *first;
	const struct inline_site *second;

	first = left;
	second = right;
	if (first->kind != second->kind)
		return first->kind < second->kind ? -1 : 1;

	if (first->cost != second->cost)
		return first->cost < second->cost ? -1 : 1;

	return site_position_compare(left, right);
}

/*
 * Orders sites by position in the function.
 */
static int
site_position_compare(
	const void *left,
	const void *right)
{
	const struct inline_site *first;
	const struct inline_site *second;

	first = left;
	second = right;
	if (first->block != second->block)
		return first->block < second->block ? -1 : 1;

	if (first->inst != second->inst)
		return first->inst < second->inst ? -1 : 1;

	return 0;
}

/*
 * Chooses the calls of one function that are copied and copies them; returns how many.
 *
 * Calls declared always_inline are taken first, then the small callees by cost, then the callees called only once, each as long as the caller's cost and frame stay within their limits.
 */
static unsigned
inline_calls(
	struct inline_state *state,
	struct ir_func *func)
{
	const struct ir_module *module;
	const struct ir_symbol *callee;
	struct ir_block *block;
	struct ir_inst *inst;
	struct inline_site *site;
	struct inline_site *items;
	struct zc_vec sites;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t symbol;
	uint64_t frame_limit;
	uint64_t frame_total;
	uint64_t frame_extra;
	unsigned nesting;
	unsigned before;
	unsigned budget;
	unsigned total;
	unsigned limit;
	unsigned kept;
	unsigned site_number;
	int found;

	module = state->module;

	/* A function that calls setjmp keeps its frame as it is. */
	if (func->calls_returns_twice)
		return 0;

	/* The most this function may cost once the copies are in. */
	before = func_cost(func);
	budget = before * INLINE_GROWTH;
	if (budget < INLINE_FLOOR)
		budget = INLINE_FLOOR;

	if (budget > INLINE_MAX)
		budget = INLINE_MAX;

	/*
	 * The most its frame may take.  The copies of different callees are
	 * counted as not sharing bytes, although where the slots of different
	 * scopes share (IR_PASS_SLOT_SHARE) they can, and a recursive caller
	 * holds its frame once per level.  The caller's own frame is counted as
	 * its passes place it.  The limits are those GCC calls
	 * large-stack-frame (256 bytes) and large-stack-frame-growth (1000
	 * percent).
	 */
	frame_total = func_frame(func);
	frame_limit = frame_total + frame_total * INLINE_FRAME_GROWTH;
	if (frame_limit < INLINE_FRAME)
		frame_limit = INLINE_FRAME;

	/* Collects the calls that may be copied and why. */
	zc_vec_init(&sites, sizeof(struct inline_site));
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (!direct_callee(module, inst, &symbol))
				continue;

			callee = ir_symbol_at(module, symbol);
			if (callee->func == NULL)
				continue;

			if (!state->done[symbol])
				continue;

			if (state->scc[symbol] == state->scc[func->symbol])
				continue;

			if (!callee_inlinable(state, symbol))
				continue;

			if (!site_matches(inst, callee->func))
				continue;

			/* The kind: the first reason that applies. */
			found = 1;
			limit = callee->func->inline_mode == IR_INLINE_HINT ? INLINE_HINTED : INLINE_SMALL;
			if ((func->passes & IR_PASS_SIZE_INLINE) != 0)
				limit = callee->func->inline_mode == IR_INLINE_HINT ? INLINE_SIZE_HINTED : INLINE_SIZE_SMALL;

			site = zc_vec_push(&sites);
			if (callee->func->inline_mode == IR_INLINE_ALWAYS) {
				site->kind = INLINE_KIND_ALWAYS;
			} else if (callee->linkage == IR_LINK_INTERNAL &&
				   !callee->keep &&
				   state->calls[symbol] == 1 &&
				   !state->address_used[symbol] &&
				   state->depth[symbol] < INLINE_SINGLE_DEPTH) {
				site->kind = INLINE_KIND_SINGLE;
			} else if (state->cost[symbol] <= limit &&
				   (state->cost[symbol] <= INLINE_TINY ||
				    state->cost[symbol] * state->calls[symbol] <= INLINE_SPREAD)) {
				site->kind = INLINE_KIND_SMALL;
			} else {
				found = 0;
			}

			if (!found) {
				zc_vec_truncate(&sites, sites.count - 1);
				continue;
			}

			site->block = block_number;
			site->inst = inst_number;
			site->callee = symbol;
			site->cost = state->cost[symbol];
		}
	}

	if (sites.count == 0) {
		zc_vec_free(&sites);
		return 0;
	}

	/* Accepts the sites in order of kind and cost while the caller stays within its limits; the copies of one callee share their slots, or their bytes where slots are shared by scope, so its frame counts once. */
	items = sites.items;
	qsort(items, sites.count, sizeof(*items), site_compare);
	total = before;
	for (site_number = 0;
	     site_number < sites.count;
	     site_number++) {
		site = &items[site_number];
		if (site->kind == INLINE_KIND_SMALL && total + site->cost > budget) {
			site->callee = IR_NONE;
			continue;
		}

		if (site->kind == INLINE_KIND_SINGLE && total + site->cost > INLINE_MAX) {
			site->callee = IR_NONE;
			continue;
		}

		frame_extra = state->taken[site->callee] ? 0 : state->frame[site->callee];
		if (site->kind != INLINE_KIND_ALWAYS && frame_extra != 0 && frame_total + frame_extra > frame_limit) {
			site->callee = IR_NONE;
			continue;
		}

		total += site->cost;
		frame_total += frame_extra;
		state->taken[site->callee] = 1;
	}

	/* The marks are for this caller only. */
	for (site_number = 0;
	     site_number < sites.count;
	     site_number++) {
		if (items[site_number].callee != IR_NONE)
			state->taken[items[site_number].callee] = 0;
	}

	/* Keeps the accepted sites, back in the order they stand in the function. */
	kept = 0;
	for (site_number = 0;
	     site_number < sites.count;
	     site_number++) {
		if (items[site_number].callee == IR_NONE)
			continue;

		items[kept] = items[site_number];
		kept++;
	}

	if (kept == 0) {
		zc_vec_free(&sites);
		return 0;
	}

	qsort(items, kept, sizeof(*items), site_position_compare);
	expand_sites(state, func, items, kept);

	/* A copy brings the nesting of the copies in its body; a copy of a single call nests one deeper. */
	for (site_number = 0;
	     site_number < kept;
	     site_number++) {
		symbol = items[site_number].callee;
		nesting = state->depth[symbol];
		if (items[site_number].kind == INLINE_KIND_SINGLE)
			nesting++;

		if (state->depth[func->symbol] < nesting)
			state->depth[func->symbol] = nesting;
	}

	/* An internal function nothing refers to any more need not be written; one with no call left is dropped now. */
	for (site_number = 0;
	     site_number < kept;
	     site_number++) {
		symbol = items[site_number].callee;
		callee = ir_symbol_at(module, symbol);
		if (callee->linkage != IR_LINK_INTERNAL ||
		    callee->keep ||
		    state->address_used[symbol])
			continue;

		/* A back end may still call a function of the target's runtime by name, and must find this definition. */
		if (is_runtime_name(module, callee->name))
			continue;

		ir_symbol_at(module, symbol)->discardable = 1;
		if (state->calls[symbol] == 0 && callee->func != NULL)
			drop_body(state, symbol);
	}

	zc_vec_free(&sites);
	return kept;
}

/*
 * Rebuilds a function with the chosen calls copied in; sites are in the order they stand in the function.
 *
 * Each block that holds a call is cut at the call: the part before it gets the argument copies and a branch into the callee's blocks, and the part after it becomes a new block.
 */
static void
expand_sites(
	struct inline_state *state,
	struct ir_func *func,
	const struct inline_site *sites,
	unsigned count)
{
	const struct ir_module *module;
	struct ir_block **old;
	struct ir_block *piece;
	struct ir_block *next_piece;
	struct ir_block *block;
	struct ir_block **entry;
	struct ir_inst *inst;
	struct ir_inst *terminator;
	struct zc_vec insts;
	struct zc_vec order;
	struct zc_vec final;
	unsigned char *flag;
	uint32_t *head;
	uint32_t old_count;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t case_number;
	uint32_t callee_symbol;
	uint32_t slot_base;
	uint32_t scope_base;
	uint32_t parent;
	const struct ir_func *callee;
	unsigned next_site;
	int share;
	int nested;

	module = state->module;

	/* Whether each copy gets slots and scopes of its own, and whether the caller had scopes before the copies added any. */
	share = (func->passes & IR_PASS_SLOT_SHARE) != 0;
	nested = func->scopes.count > 1;

	/* The blocks as they were, and the new number of the first piece of each. */
	old_count = ir_block_count(func);
	old = zc_xcalloc((size_t)old_count + 1, sizeof(*old));
	head = zc_xcalloc((size_t)old_count + 1, sizeof(*head));
	for (block_number = 0;
	     block_number < old_count;
	     block_number++)
		old[block_number] = ir_block_at(func, block_number);

	/* The new order of the blocks, and for each whether its terminator already names new blocks. */
	zc_vec_init(&order, sizeof(struct ir_block *));
	zc_vec_init(&final, sizeof(unsigned char));
	next_site = 0;

	for (block_number = 0;
	     block_number < old_count;
	     block_number++) {
		/* Takes the instructions out of the block and starts it again empty. */
		piece = old[block_number];
		insts = piece->insts;
		zc_vec_init(&piece->insts, sizeof(struct ir_inst));
		head[block_number] = (uint32_t)order.count;
		entry = zc_vec_push(&order);
		*entry = piece;
		flag = zc_vec_push(&final);
		*flag = 0;

		for (inst_number = 0;
		     inst_number < insts.count;
		     inst_number++) {
			inst = zc_vec_at(&insts, inst_number);
			if (next_site < count &&
			    sites[next_site].block == block_number &&
			    sites[next_site].inst == inst_number) {
				callee_symbol = sites[next_site].callee;
				callee = ir_symbol_at(module, callee_symbol)->func;
				scope_base = IR_NONE;
				if (share != 0) {
					/* Each copy has slots of its own, in the callee's scopes hung under the call's. */
					parent = copy_parent(func, inst, nested);
					if (parent != IR_NONE)
						scope_base = copy_scopes(func, callee, parent);

					slot_base = copy_slots(func, callee, scope_base);
				} else {
					/*
					 * The copies of one callee share one set of slots.  Their
					 * lives do not overlap: each copy is entered from its own
					 * call and left for the rest of that call's block, the
					 * callee is in another strongly connected component, so no
					 * copy contains a call that this round copies, and the
					 * calls a copy keeps get frames of their own.  A copy that
					 * reads a slot before writing it reads a value the C program
					 * could not rely on either.
					 */
					if (state->slot_base[callee_symbol] == IR_NONE)
						state->slot_base[callee_symbol] = copy_slots(func, callee, IR_NONE);

					slot_base = state->slot_base[callee_symbol];
				}

				/* The part before the call ends in a branch into the copy. */
				flag = zc_vec_at(&final, final.count - 1);
				*flag = 1;
				expand_site(state, func, piece, inst, callee, slot_base, scope_base, &order, &final);
				state->calls[callee_symbol]--;

				/* The rest of the block goes in a block after the copy. */
				next_piece = ir_block_new(func);
				entry = zc_vec_push(&order);
				*entry = next_piece;
				flag = zc_vec_push(&final);
				*flag = 0;
				piece = next_piece;
				next_site++;
				continue;
			}

			/* Any other instruction stays where it was. */
			*(struct ir_inst *)zc_vec_push(&piece->insts) = *inst;
		}

		zc_vec_free(&insts);
	}

	/* Installs the new order, and the new number of every block. */
	zc_vec_truncate(&func->blocks, 0);
	for (block_number = 0;
	     block_number < order.count;
	     block_number++) {
		entry = zc_vec_at(&order, block_number);
		block = *entry;
		entry = zc_vec_push(&func->blocks);
		*entry = block;
		block->index = block_number;
	}

	/* A terminator that came from the original function still names the original blocks; they now start at head. */
	for (block_number = 0;
	     block_number < order.count;
	     block_number++) {
		flag = zc_vec_at(&final, block_number);
		if (*flag)
			continue;

		terminator = ir_block_terminator(ir_block_at(func, block_number));
		if (terminator == NULL)
			continue;

		if (terminator->op == IR_BR) {
			terminator->a[0].u.block = head[terminator->a[0].u.block];
		} else if (terminator->op == IR_CBR) {
			terminator->a[1].u.block = head[terminator->a[1].u.block];
			terminator->a[2].u.block = head[terminator->a[2].u.block];
		} else if (terminator->op == IR_SWITCH && terminator->switch_table != NULL) {
			for (case_number = 0;
			     case_number < terminator->switch_table->case_count;
			     case_number++)
				terminator->switch_table->cases[case_number].block = head[terminator->switch_table->cases[case_number].block];

			terminator->switch_table->default_block = head[terminator->switch_table->default_block];
		}
	}

	/* The shared slots are for this caller only. */
	for (next_site = 0;
	     next_site < count;
	     next_site++)
		state->slot_base[sites[next_site].callee] = IR_NONE;

	zc_vec_free(&order);
	zc_vec_free(&final);
	free(old);
	free(head);
}

/*
 * Returns the scope of a caller under which the scopes of the callee's copy
 * made at one call go, or IR_NONE when the copy's objects go to the root and
 * share their bytes with no other.  nested says whether the caller had
 * scopes of its own before any copy.
 */
static uint32_t
copy_parent(
	const struct ir_func *func,
	const struct ir_inst *call,
	int nested)
{
	/* A function that may return twice keeps every object in bytes of its own. */
	if (func->calls_returns_twice != 0)
		return IR_NONE;

	/* A call whose scope is not known, in a function of nested scopes, could stand in any of them. */
	if (call->call->scope == 0 && nested != 0)
		return IR_NONE;

	/* Succeeded: the scope of the call. */
	return call->call->scope;
}

/*
 * Gives a function a copy of the callee's scopes, the callee's root as a new
 * scope under parent; returns that scope, to which a scope number of the
 * callee is added to name its copy.
 */
static uint32_t
copy_scopes(
	struct ir_func *func,
	const struct ir_func *callee,
	uint32_t parent)
{
	const uint32_t *callee_parents;
	uint32_t scope_base;
	uint32_t scope_number;

	/* The callee's root becomes a child of the given scope. */
	scope_base = ir_scope_new(func, parent);

	/* The others follow in their order, so each parent is made before its children. */
	callee_parents = callee->scopes.items;
	for (scope_number = 1;
	     scope_number < callee->scopes.count;
	     scope_number++)
		ir_scope_new(func, scope_base + callee_parents[scope_number]);

	/* Succeeded: the copy of the callee's root. */
	return scope_base;
}

/*
 * Gives a function a copy of each slot of a callee, in order; returns the
 * number of the first.  Each copy lives in the copy of its scope that
 * scope_base names, or in the root when scope_base is IR_NONE.
 */
static uint32_t
copy_slots(
	struct ir_func *func,
	const struct ir_func *callee,
	uint32_t scope_base)
{
	const struct ir_slot *from_slot;
	struct ir_slot *to_slot;
	uint32_t slot_base;
	uint32_t made_slot;
	uint32_t slot_number;

	/* The copies follow the caller's own slots. */
	slot_base = (uint32_t)func->slots.count;
	for (slot_number = 0;
	     slot_number < callee->slots.count;
	     slot_number++) {
		from_slot = ir_slot_at(callee, slot_number);
		made_slot = ir_slot_new(func, from_slot->size, from_slot->align, from_slot->name);
		to_slot = ir_slot_at(func, made_slot);
		to_slot->address_taken = from_slot->address_taken;
		if (scope_base != IR_NONE)
			to_slot->scope = scope_base + from_slot->scope;
	}

	return slot_base;
}

/*
 * Copies one callee into a function at one call.
 *
 * The call ended piece; piece gets the argument copies and a branch to the callee's first block.  The callee's slot k is slot_base + k of the function, and its scope k is scope_base + k when the copy has scopes (scope_base is IR_NONE when it has not).  The callee's blocks are added to order (final is 1 for each: their terminators already name new blocks); the block after the last of them is the one the caller puts after the call.
 */
static void
expand_site(
	struct inline_state *state,
	struct ir_func *func,
	struct ir_block *piece,
	const struct ir_inst *call,
	const struct ir_func *callee,
	uint32_t slot_base,
	uint32_t scope_base,
	struct zc_vec *order,
	struct zc_vec *final)
{
	struct ir_module *module;
	const struct ir_param *param;
	const struct ir_inst *source;
	const struct ir_block *from;
	struct ir_block *to;
	struct ir_block **entry;
	struct ir_inst *copy;
	struct ir_operand *operand;
	unsigned char *flag;
	uint32_t block_base;
	uint32_t block_total;
	uint32_t continue_block;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t case_number;
	uint32_t callee_symbol;
	unsigned operand_count;
	unsigned operand_number;
	unsigned param_number;
	ir_vreg vreg_base;
	ir_vreg vreg;

	module = state->module;

	/* The callee's registers follow the caller's, so a callee register k is vreg_base + k. */
	vreg_base = func->vreg_count;
	for (vreg = 1;
	     vreg <= callee->vreg_count;
	     vreg++)
		ir_vreg_new(func, ir_vreg_type(callee, vreg));

	/* Each parameter takes the value of its argument. */
	for (param_number = 0;
	     param_number < callee->params.count;
	     param_number++) {
		param = ir_param_at(callee, param_number);
		copy = zc_vec_push(&piece->insts);
		copy->op = IR_COPY;
		copy->type = param->type;
		copy->result = vreg_base + param->vreg;
		copy->a[0] = call->call->args[param_number].value;
		copy->loc = call->loc;
	}

	/* Then the part before the call goes on into the callee's first block. */
	block_base = (uint32_t)order->count;
	block_total = ir_block_count(callee);
	continue_block = block_base + block_total;
	copy = zc_vec_push(&piece->insts);
	copy->op = IR_BR;
	copy->a[0] = ir_opd_block(block_base);
	copy->loc = call->loc;

	/* The callee's blocks, one for one. */
	for (block_number = 0;
	     block_number < block_total;
	     block_number++) {
		from = ir_block_at(callee, block_number);
		to = ir_block_new(func);
		entry = zc_vec_push(order);
		*entry = to;
		flag = zc_vec_push(final);
		*flag = 1;

		for (inst_number = 0;
		     inst_number < ir_inst_count(from);
		     inst_number++) {
			source = ir_inst_at(from, inst_number);

			/* A return gives the call its result and goes on after the call. */
			if (source->op == IR_RET) {
				if (call->result != 0) {
					copy = zc_vec_push(&to->insts);
					copy->type = call->call->ret_type;
					copy->result = call->result;
					copy->loc = source->loc;
					if (source->a[0].kind == IR_OPD_NONE) {
						copy->op = IR_CONST;
					} else {
						copy->op = IR_COPY;
						copy->a[0] = source->a[0];
						if (copy->a[0].kind == IR_OPD_VREG)
							copy->a[0].u.vreg += vreg_base;
					}
				}

				copy = zc_vec_push(&to->insts);
				copy->op = IR_BR;
				copy->a[0] = ir_opd_block(continue_block);
				copy->loc = source->loc;
				continue;
			}

			/* Any other instruction is copied with the callee's registers, slots and blocks moved. */
			copy = zc_vec_push(&to->insts);
			ir_inst_copy(module, copy, source);
			if (copy->result != 0)
				copy->result += vreg_base;

			operand_count = ir_inst_operand_count(copy);
			for (operand_number = 0;
			     operand_number < operand_count;
			     operand_number++) {
				operand = ir_inst_operand_at(copy, operand_number);
				if (operand->kind == IR_OPD_VREG && operand->u.vreg != 0)
					operand->u.vreg += vreg_base;
				else if (operand->kind == IR_OPD_BLOCK)
					operand->u.block += block_base;
			}

			if (copy->op == IR_SWITCH && copy->switch_table != NULL) {
				for (case_number = 0;
				     case_number < copy->switch_table->case_count;
				     case_number++)
					copy->switch_table->cases[case_number].block += block_base;

				copy->switch_table->default_block += block_base;
			}

			if (copy->op == IR_SLOTADDR)
				copy->slot += slot_base;

			/* A call inside the copy is made in the copy of its scope; without scopes it is unknown. */
			if (copy->op == IR_CALL) {
				if (scope_base == IR_NONE)
					copy->call->scope = 0;
				else
					copy->call->scope += scope_base;
			}

			/* A call inside the copy is one more call of its callee. */
			if (direct_callee(module, copy, &callee_symbol))
				state->calls[callee_symbol]++;
		}
	}
}

/*
 * Drops the body of an internal function that nothing calls or refers to any more: the calls it makes stop counting, its blocks and lists are freed, and the symbol becomes a declaration, which the code generator does not write.
 */
static void
drop_body(
	struct inline_state *state,
	uint32_t symbol)
{
	struct ir_symbol *entry;
	struct ir_func *func;
	struct ir_block *block;
	uint32_t block_number;
	uint32_t inst_number;
	uint32_t callee_symbol;

	entry = ir_symbol_at(state->module, symbol);
	func = entry->func;

	/* The calls in the body no longer happen. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			if (!direct_callee(state->module, ir_inst_at(block, inst_number), &callee_symbol))
				continue;

			/* Every call is counted, so one that is still in a body has a count. */
			if (state->calls[callee_symbol] == 0)
				zc_internal_error(__FILE__, __LINE__, "a call in a dropped body was not counted");

			state->calls[callee_symbol]--;
		}
	}

	/* Frees what the body holds outside the module's arena, as ir_module_free would. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		zc_vec_free(&block->insts);
		free(block);
	}

	zc_vec_free(&func->blocks);
	zc_vec_free(&func->params);
	zc_vec_free(&func->slots);
	zc_vec_free(&func->scopes);
	zc_vec_free(&func->vreg_types);
	zc_vec_free(&func->omp_regions);
	entry->func = NULL;
	entry->defined = 0;
}

/*
 * Tells whether a name is one of the functions of the target's runtime, which a back end may call by name (memcpy, memset; the binary128 helpers).
 */
static int
is_runtime_name(
	const struct ir_module *module,
	const char *name)
{
	const char *const *runtime;

	/* The target's list ends with NULL. */
	runtime = module->target->runtime_functions;
	while (runtime != NULL && *runtime != NULL) {
		if (strcmp(*runtime, name) == 0)
			return 1;

		runtime++;
	}

	return 0;
}

/*
 * Drops the scopes of a function that no slot and no call names, and hangs the
 * children of a dropped scope under the nearest scope kept above it.  The
 * frame is placed the same, since a dropped scope held no object and so its
 * children started where its parent ends.  Without this the copies of copies
 * grow the tree at every level of inlining, though nothing is left in it.
 */
static void
compact_scopes(
	struct ir_func *func)
{
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_slot *slot;
	const uint32_t *parents;
	uint32_t *kept_parents;
	uint32_t *number;
	unsigned char *named;
	uint32_t scope_count;
	uint32_t kept;
	uint32_t scope;
	uint32_t slot_number;
	uint32_t block_number;
	uint32_t inst_number;

	/* A tree of the root alone has nothing to drop. */
	scope_count = (uint32_t)func->scopes.count;
	if (scope_count <= 1)
		return;

	/* Marks the scopes a slot or a call names. */
	named = zc_xcalloc(scope_count, sizeof(*named));
	for (slot_number = 0;
	     slot_number < func->slots.count;
	     slot_number++) {
		slot = ir_slot_at(func, slot_number);
		named[slot->scope] = 1;
	}

	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == IR_CALL && inst->call != NULL)
				named[inst->call->scope] = 1;
		}
	}

	/*
	 * Numbers the kept scopes in their order, so that a parent still comes
	 * before its children.  number[s] is the new number of scope s, or for
	 * a dropped s that of the nearest kept scope above it; the root, 0, is
	 * always kept and is its own parent.
	 */
	number = zc_xcalloc(scope_count, sizeof(*number));
	kept_parents = zc_xcalloc(scope_count, sizeof(*kept_parents));
	parents = func->scopes.items;
	kept = 1;
	for (scope = 1;
	     scope < scope_count;
	     scope++) {
		if (named[scope]) {
			kept_parents[kept] = number[parents[scope]];
			number[scope] = kept;
			kept++;
		} else {
			number[scope] = number[parents[scope]];
		}
	}

	/* The slots and calls take the new numbers. */
	for (slot_number = 0;
	     slot_number < func->slots.count;
	     slot_number++) {
		slot = ir_slot_at(func, slot_number);
		slot->scope = number[slot->scope];
	}

	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->op == IR_CALL && inst->call != NULL)
				inst->call->scope = number[inst->call->scope];
		}
	}

	memcpy(func->scopes.items, kept_parents, (size_t)kept * sizeof(*kept_parents));
	zc_vec_truncate(&func->scopes, kept);

	free(named);
	free(number);
	free(kept_parents);
}

/*
 * Numbers the registers of a function again so that only those in use have numbers: the parameters first, then the registers in the order the instructions mention them.
 *
 * A copy leaves the callee's registers that the passes then removed; without this the tables that the passes size by the register count stay large.  Nothing is done when no number would change.
 */
static void
compact_vregs(
	struct ir_func *func)
{
	struct ir_param *param;
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_operand *operand;
	enum ir_type *types;
	enum ir_type *stored;
	ir_vreg *map;
	ir_vreg next;
	ir_vreg vreg;
	uint32_t block_number;
	uint32_t inst_number;
	unsigned operand_count;
	unsigned operand_number;
	unsigned param_number;
	size_t table_size;

	table_size = (size_t)func->vreg_count + 1;
	map = zc_xcalloc(table_size, sizeof(*map));
	types = zc_xcalloc(table_size, sizeof(*types));
	next = 0;

	/* The parameters come first. */
	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		param = ir_param_at(func, param_number);
		if (param->type == IR_BLK)
			continue;

		if (map[param->vreg] == 0) {
			next++;
			map[param->vreg] = next;
		}
	}

	/* Then each register as an instruction first writes or reads it. */
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->result != 0 && map[inst->result] == 0) {
				next++;
				map[inst->result] = next;
			}

			operand_count = ir_inst_operand_count(inst);
			for (operand_number = 0;
			     operand_number < operand_count;
			     operand_number++) {
				operand = ir_inst_operand_at(inst, operand_number);
				if (operand->kind != IR_OPD_VREG || operand->u.vreg == 0)
					continue;

				if (map[operand->u.vreg] == 0) {
					next++;
					map[operand->u.vreg] = next;
				}
			}
		}
	}

	/* Every register is in use already. */
	if (next == func->vreg_count) {
		free(map);
		free(types);
		return;
	}

	/* The types move with the registers. */
	for (vreg = 1;
	     vreg <= func->vreg_count;
	     vreg++) {
		if (map[vreg] != 0)
			types[map[vreg]] = ir_vreg_type(func, vreg);
	}

	for (param_number = 0;
	     param_number < func->params.count;
	     param_number++) {
		param = ir_param_at(func, param_number);
		if (param->type != IR_BLK)
			param->vreg = map[param->vreg];
	}

	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (inst_number = 0;
		     inst_number < ir_inst_count(block);
		     inst_number++) {
			inst = ir_inst_at(block, inst_number);
			if (inst->result != 0)
				inst->result = map[inst->result];

			operand_count = ir_inst_operand_count(inst);
			for (operand_number = 0;
			     operand_number < operand_count;
			     operand_number++) {
				operand = ir_inst_operand_at(inst, operand_number);
				if (operand->kind == IR_OPD_VREG && operand->u.vreg != 0)
					operand->u.vreg = map[operand->u.vreg];
			}
		}
	}

	zc_vec_truncate(&func->vreg_types, (size_t)next + 1);
	for (vreg = 1;
	     vreg <= next;
	     vreg++) {
		stored = zc_vec_at(&func->vreg_types, vreg);
		*stored = types[vreg];
	}

	func->vreg_count = next;
	free(map);
	free(types);
}

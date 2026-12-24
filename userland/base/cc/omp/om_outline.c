/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The outlining pass: every OpenMP region becomes a function of its own
 * that the runtime runs on each thread of the team.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/* The register of a child function that holds the context pointer, and the one that holds the thread number. */
#define OUTLINE_CONTEXT_VREG 1
#define OUTLINE_THREAD_VREG 2

/* The first register of a child function that is not a parameter. */
#define OUTLINE_FIRST_VREG 3

/*
 * What the whole pass keeps while it walks the module.
 */
struct outline_state {
	struct ir_module *m;
	struct om_outline_report *r;
	unsigned next_number;			/* the number of the next child's name */
	uint32_t thread_num_symbol;		/* the symbol of __zomp_thread_num, or IR_NONE */
};

/*
 * One field of a region's context.
 */
struct outline_field {
	int by_address;			/* 1 for a slot's address, 0 for a register's value */
	uint32_t slot;			/* the enclosing function's slot (by_address) */
	ir_vreg vreg;			/* the enclosing function's register (a value) */
	enum ir_type type;		/* the type of the field */
	unsigned size;			/* the size and the alignment of the field */
	uint64_t offset;		/* the place of the field in the context */
	ir_vreg child_vreg;		/* the register of the child that holds what the entry loads from the field */
};

/*
 * The fields of a region's context in the order of their first use, with
 * the tables that find a field from a slot or a register.
 */
struct outline_fields {
	struct zc_vec items;		/* struct outline_field */
	uint32_t *slot_field;		/* by slot: the field number + 1, 0 for none */
	uint32_t *vreg_field;		/* by register: the field number + 1, 0 for none */
	uint64_t total_size;		/* the size of the context */
	unsigned total_align;		/* the alignment of the context */
};

/*
 * The regions inside the region being outlined, and the blocks they cover.
 */
struct outline_inner {
	size_t count;			/* the number of regions inside */
	uint32_t *list;			/* their numbers in the function, in the order of the function's list */
	uint32_t *map;			/* by number in the function: the number in the child, IR_NONE for a region that is not inside */
	unsigned char *covered;		/* by block of the function: 1 for a block that an inner region's range holds */
};

/*
 * The numbers a region's moved code is renumbered by.
 */
struct outline_map {
	const struct outline_fields *fields;
	ir_vreg vreg_begin;
	ir_vreg vreg_end;
	uint32_t block_begin;
	uint32_t block_end;
	uint32_t slot_begin;
	uint32_t slot_end;
};

/* Static functions. */
static void outline_function(struct outline_state *state, uint32_t symbol);
static void outline_region(struct outline_state *state, uint32_t symbol, uint32_t index, unsigned char *dead_blocks, unsigned char *moved_slots);
static void outline_inner_find(const struct ir_func *func, uint32_t index, struct outline_inner *inner);
static void outline_inner_free(struct outline_inner *inner);
static void outline_collect_fields(const struct ir_module *m, const struct ir_func *func, const struct ir_omp_region *region, const struct outline_inner *inner, struct outline_fields *fields);
static void outline_field_vreg(const struct ir_func *func, const struct ir_omp_region *region, struct outline_fields *fields, ir_vreg vreg);
static void outline_compact(struct ir_func *func, const unsigned char *dead_blocks, const unsigned char *moved_slots, size_t slot_count);
static void outline_fields_free(struct outline_fields *fields);
static uint32_t outline_make_child(struct outline_state *state, uint32_t parent_symbol);
static void outline_build_child(struct outline_state *state, struct ir_func *func, const struct ir_omp_region *region, const struct outline_inner *inner, struct outline_fields *fields, uint32_t child_symbol);
static void outline_move_inner(struct ir_func *func, struct ir_func *child, const struct ir_omp_region *region, const struct outline_inner *inner, const struct outline_map *map);
static void outline_map_clause(const struct outline_map *map, const struct ir_operand *operand, struct ir_operand *out);
static void outline_copy_block(struct outline_state *state, const struct ir_func *func, struct ir_func *child, const struct outline_map *map, uint32_t block, int direct);
static ir_vreg outline_map_vreg(const struct outline_map *map, ir_vreg vreg);
static uint32_t outline_map_block(const struct outline_map *map, uint32_t block);
static void outline_rewrite_parent(struct outline_state *state, struct ir_func *func, const struct ir_omp_region *region, const struct outline_fields *fields, uint32_t child_symbol, unsigned char *dead_blocks, unsigned char *moved_slots);
static void outline_report_region(struct outline_state *state, const struct ir_func *func, const struct outline_fields *fields, uint32_t child_symbol);

/*
 * Outlines every region of the module.
 */
int
om_outline_run(
	struct ir_module *m,
	struct om_outline_report *r)
{
	struct outline_state state;
	const struct ir_symbol *symbol;
	uint32_t i;

	/* The state of the walk. */
	state.m = m;
	state.r = r;
	state.next_number = 0;
	state.thread_num_symbol = ir_symbol_find(m, "__zomp_thread_num");

	/* Every function that holds a region, the children that the walk makes included (they come last). */
	for (i = 0;
	     i < ir_symbol_count(m);
	     i++) {
		symbol = ir_symbol_at(m, i);
		if (symbol->func != NULL && symbol->func->omp_regions.count > 0)
			outline_function(&state, i);
	}

	/* A program that uses the runtime must not link with a runtime of another version. */
	if (m->omp_runtime_used)
		om_rt_abi_mark(m);

	/* Succeeded. */
	return 0;
}

/*
 * Initializes an empty report.
 */
void
om_outline_report_init(
	struct om_outline_report *r)
{
	zc_vec_init(&r->regions, sizeof(struct om_outline_region));
}

/*
 * Frees a report.
 */
void
om_outline_report_free(
	struct om_outline_report *r)
{
	struct om_outline_region *region;
	size_t i;

	/* Each region's fields, then the regions; the names belong to the module. */
	for (i = 0;
	     i < r->regions.count;
	     i++) {
		region = zc_vec_at(&r->regions, i);
		zc_vec_free(&region->fields);
	}

	zc_vec_free(&r->regions);
}

/*
 * Outlines every outermost region of one function.
 */
static void
outline_function(
	struct outline_state *state,
	uint32_t symbol)
{
	struct ir_omp_region *region;
	struct ir_func *func;
	unsigned char *dead_blocks;
	unsigned char *moved_slots;
	uint32_t *order;
	size_t count;
	size_t outer;
	size_t slot_count;
	size_t i;
	size_t j;
	uint32_t held;

	func = ir_symbol_at(state->m, symbol)->func;

	/* A broken region description is the front end's bug. */
	if (ir_verify_func(state->m, func, state->m->diag) != 0)
		zc_internal_error(__FILE__, __LINE__, "a function with a broken OpenMP region reached outlining");

	/* The outermost regions, in the order of their first block. */
	count = func->omp_regions.count;
	order = zc_xcalloc(count, sizeof(*order));
	outer = 0;
	for (i = 0;
	     i < count;
	     i++) {
		region = zc_vec_at(&func->omp_regions, i);
		if (region->parent == IR_NONE) {
			j = outer++;
			order[j] = (uint32_t)i;
			while (j > 0 && ((const struct ir_omp_region *)zc_vec_at(&func->omp_regions, order[j - 1]))->block_begin > region->block_begin) {
				held = order[j - 1];
				order[j - 1] = order[j];
				order[j] = held;
				j--;
			}
		}
	}

	/* The marks of the blocks that die and the slots that move. */
	slot_count = func->slots.count;
	dead_blocks = zc_xcalloc(ir_block_count(func), 1);
	moved_slots = zc_xcalloc(slot_count, 1);

	/* Each outermost region in turn. */
	for (i = 0;
	     i < outer;
	     i++)
		outline_region(state, symbol, order[i], dead_blocks, moved_slots);

	/* The dead blocks and the moved slots are closed up once. */
	func = ir_symbol_at(state->m, symbol)->func;
	outline_compact(func, dead_blocks, moved_slots, slot_count);

	/* The descriptions are gone once every region is outlined. */
	for (i = 0;
	     i < func->omp_regions.count;
	     i++) {
		region = zc_vec_at(&func->omp_regions, i);
		zc_vec_free(&region->copies);
	}

	zc_vec_truncate(&func->omp_regions, 0);

	/* The children reach the parent's objects through their contexts, so the parent keeps every object in bytes of its own. */
	ir_func_clear_scopes(func);

	free(dead_blocks);
	free(moved_slots);
	free(order);
}

/*
 * Outlines one outermost region: finds what the child needs from the
 * parent, makes the child and rewrites the parent.
 */
static void
outline_region(
	struct outline_state *state,
	uint32_t symbol,
	uint32_t index,
	unsigned char *dead_blocks,
	unsigned char *moved_slots)
{
	struct outline_fields fields;
	struct outline_inner inner;
	struct ir_omp_region region;
	struct ir_func *func;
	uint32_t child_symbol;

	/* The description is copied: it is read only while the region is moved. */
	func = ir_symbol_at(state->m, symbol)->func;
	region = *(struct ir_omp_region *)zc_vec_at(&func->omp_regions, index);

	/* The regions inside it travel with it. */
	outline_inner_find(func, index, &inner);

	/* What the region takes from the function around it, and the layout of the context. */
	outline_collect_fields(state->m, func, &region, &inner, &fields);

	/* The child, then the parent's side of the call. */
	child_symbol = outline_make_child(state, symbol);
	outline_build_child(state, func, &region, &inner, &fields, child_symbol);
	outline_rewrite_parent(state, func, &region, &fields, child_symbol, dead_blocks, moved_slots);

	/* The report names the fields as the parent had them. */
	if (state->r != NULL)
		outline_report_region(state, func, &fields, child_symbol);

	outline_fields_free(&fields);
	outline_inner_free(&inner);
}

/*
 * Finds the regions inside the region numbered index (the ones whose
 * enclosing regions lead to it) and the blocks their ranges hold.
 */
static void
outline_inner_find(
	const struct ir_func *func,
	uint32_t index,
	struct outline_inner *inner)
{
	const struct ir_omp_region *other;
	size_t count;
	size_t i;
	uint32_t up;
	uint32_t b;

	/* The tables are as big as the function's lists. */
	count = func->omp_regions.count;
	inner->count = 0;
	inner->list = zc_xcalloc(count + 1, sizeof(uint32_t));
	inner->map = zc_xcalloc(count + 1, sizeof(uint32_t));
	inner->covered = zc_xcalloc(ir_block_count(func), 1);

	/* A region is inside when walking up from it reaches the region. */
	for (i = 0;
	     i < count;
	     i++) {
		inner->map[i] = IR_NONE;
		other = zc_vec_at(&func->omp_regions, i);
		up = other->parent;
		while (up != IR_NONE && up != index)
			up = ((const struct ir_omp_region *)zc_vec_at(&func->omp_regions, up))->parent;

		if (up != index)
			continue;

		/* The numbers in the child follow the order of the function's list. */
		inner->map[i] = (uint32_t)inner->count;
		inner->list[inner->count++] = (uint32_t)i;
		for (b = other->block_begin;
		     b < other->block_end;
		     b++)
			inner->covered[b] = 1;
	}
}

/*
 * Frees the tables of the regions inside a region.
 */
static void
outline_inner_free(
	struct outline_inner *inner)
{
	free(inner->list);
	free(inner->map);
	free(inner->covered);
}

/*
 * Finds the fields of a region's context: the outer slots whose address
 * the region takes and the outer registers it reads, in the order of the
 * first use, and lays them out.
 *
 * Procedure referenced: [OMP52] 10.1 (parallel: the structured block runs
 * as the implicit task of each thread; the context carries the variables
 * of the enclosing code to them).
 */
static void
outline_collect_fields(
	const struct ir_module *m,
	const struct ir_func *func,
	const struct ir_omp_region *region,
	const struct outline_inner *inner,
	struct outline_fields *fields)
{
	struct ir_inst *inst;
	struct ir_block *block;
	struct outline_field *field;
	const struct ir_omp_region *other;
	struct ir_operand *operand;
	unsigned operands;
	unsigned k;
	uint32_t b;
	uint32_t n;
	uint64_t position;
	unsigned align;
	size_t i;

	/* The tables start empty. */
	zc_vec_init(&fields->items, sizeof(struct outline_field));
	fields->slot_field = zc_xcalloc(func->slots.count, sizeof(uint32_t));
	fields->vreg_field = zc_xcalloc((size_t)func->vreg_count + 1, sizeof(uint32_t));
	fields->total_size = 0;
	fields->total_align = 1;

	/* The blocks in order, the instructions in order, the operands in order. */
	for (b = region->block_begin;
	     b < region->block_end;
	     b++) {
		block = ir_block_at(func, b);
		for (n = 0;
		     n < ir_inst_count(block);
		     n++) {
			inst = ir_inst_at(block, n);

			/* The address of a slot outside the region goes by address. */
			if (inst->op == IR_SLOTADDR && (inst->slot < region->slot_begin || inst->slot >= region->slot_end)) {
				if (fields->slot_field[inst->slot] == 0) {
					field = zc_vec_push(&fields->items);
					field->by_address = 1;
					field->slot = inst->slot;
					field->type = ir_pointer_type(m);
					field->size = ir_type_size(field->type);
					fields->slot_field[inst->slot] = (uint32_t)fields->items.count;
				}
			}

			/* A register made outside the region goes by value. */
			operands = ir_inst_operand_count(inst);
			for (k = 0;
			     k < operands;
			     k++) {
				operand = ir_inst_operand_at(inst, k);
				if (operand->kind == IR_OPD_VREG && operand->u.vreg != 0)
					outline_field_vreg(func, region, fields, operand->u.vreg);
			}
		}
	}

	/* The clauses of the regions inside are no instruction's operands; they become arguments of the fork the child makes. */
	for (i = 0;
	     i < inner->count;
	     i++) {
		other = zc_vec_at(&func->omp_regions, inner->list[i]);
		if (other->num_threads.kind == IR_OPD_VREG && other->num_threads.u.vreg != 0)
			outline_field_vreg(func, region, fields, other->num_threads.u.vreg);

		if (other->if_value.kind == IR_OPD_VREG && other->if_value.u.vreg != 0)
			outline_field_vreg(func, region, fields, other->if_value.u.vreg);
	}

	/* Each field is aligned to its own size; the context to the largest. */
	position = 0;
	for (n = 0;
	     n < fields->items.count;
	     n++) {
		field = zc_vec_at(&fields->items, n);
		align = field->size;
		position = (position + align - 1) / align * align;
		field->offset = position;
		position += field->size;
		if (align > fields->total_align)
			fields->total_align = align;
	}

	fields->total_size = (position + fields->total_align - 1) / fields->total_align * fields->total_align;
}

/*
 * Makes a field of the register when it was made outside the region and
 * has none yet.
 */
static void
outline_field_vreg(
	const struct ir_func *func,
	const struct ir_omp_region *region,
	struct outline_fields *fields,
	ir_vreg vreg)
{
	struct outline_field *field;

	/* A register of the region stays inside. */
	if (vreg >= region->vreg_begin && vreg < region->vreg_end)
		return;

	/* One field serves every use. */
	if (fields->vreg_field[vreg] != 0)
		return;

	field = zc_vec_push(&fields->items);
	field->by_address = 0;
	field->vreg = vreg;
	field->type = ir_vreg_type(func, vreg);
	field->size = ir_type_size(field->type);
	fields->vreg_field[vreg] = (uint32_t)fields->items.count;
}

/*
 * Frees the tables of a region's fields.
 */
static void
outline_fields_free(
	struct outline_fields *fields)
{
	zc_vec_free(&fields->items);
	free(fields->slot_field);
	free(fields->vreg_field);
}

/*
 * Makes the symbol of a child function named "<parent>.region<n>" and
 * returns its number.  A name that is already taken (by a label an
 * assembly source made, say) moves n on.
 */
static uint32_t
outline_make_child(
	struct outline_state *state,
	uint32_t parent_symbol)
{
	struct zc_buf name;
	struct ir_symbol *symbol;
	const struct ir_symbol *parent;
	const char *parent_name;
	uint32_t number;

	/* The parent's name is kept in the module, so it stays valid when the symbols grow. */
	parent_name = ir_symbol_at(state->m, parent_symbol)->name;
	zc_buf_init(&name);

	/* The first number whose name is free. */
	for (;;) {
		zc_buf_reset(&name);
		zc_buf_printf(&name, "%s.region%u", parent_name, state->next_number);
		zc_buf_putc(&name, '\0');
		state->next_number++;
		if (ir_symbol_find(state->m, (const char *)name.data) == IR_NONE)
			break;
	}

	/* The new symbol is internal to the translation unit; it is placed and dropped as its parent is, and is never kept alone. */
	number = ir_symbol_get(state->m, (const char *)name.data, IR_SYM_FUNCTION);
	symbol = ir_symbol_at(state->m, number);
	parent = ir_symbol_at(state->m, parent_symbol);
	symbol->linkage = IR_LINK_INTERNAL;
	symbol->keep = 0;
	symbol->section = parent->section;
	symbol->discardable = parent->discardable;

	zc_buf_free(&name);

	/* Succeeded: the child's symbol. */
	return number;
}

/*
 * Makes the child function for a region: its parameters, registers, slots
 * and blocks, the entry that reads the context and the moved code.
 *
 * Procedure referenced: [OMP52] 10.1 (parallel: the structured block runs
 * as the implicit task of each thread).
 */
static void
outline_build_child(
	struct outline_state *state,
	struct ir_func *func,
	const struct ir_omp_region *region,
	const struct outline_inner *inner,
	struct outline_fields *fields,
	uint32_t child_symbol)
{
	struct outline_map map;
	struct outline_field *field;
	struct ir_func *child;
	struct ir_builder builder;
	const struct ir_slot *slot;
	struct ir_slot *made;
	struct ir_block *entry_block;
	struct ir_block *exit_block;
	struct zc_loc loc;
	uint32_t i;
	uint32_t made_slot;
	uint32_t blocks;
	ir_vreg v;

	/* The child returns nothing and takes the context and the thread number. */
	child = ir_func_new(state->m, child_symbol, IR_VOID, NULL, 0);
	child->saves_all_callee_saved = func->saves_all_callee_saved;
	child->calls_returns_twice = func->calls_returns_twice;
	ir_param_add(child, ir_pointer_type(state->m), NULL);
	ir_param_add(child, IR_I32, NULL);

	/* The registers the region made, one after another (the numbers move by a constant). */
	for (v = region->vreg_begin;
	     v < region->vreg_end;
	     v++)
		ir_vreg_new(child, ir_vreg_type(func, v));

	/* The slots the region made are private to each thread; they keep whether their address escapes. */
	for (i = region->slot_begin;
	     i < region->slot_end;
	     i++) {
		slot = ir_slot_at(func, i);
		made_slot = ir_slot_new(child, slot->size, slot->align, slot->name);
		made = ir_slot_at(child, made_slot);
		made->address_taken = slot->address_taken;
	}

	/* The new entry, the region's blocks in order, and the exit. */
	blocks = region->block_end - region->block_begin;
	entry_block = ir_block_new(child);
	for (i = 0;
	     i < blocks;
	     i++)
		ir_block_new(child);

	exit_block = ir_block_new(child);

	/* The entry reads every field of the context once, then enters the region. */
	loc = ir_inst_at(ir_block_at(func, region->block_begin), 0)->loc;
	ir_builder_init(&builder, state->m, child);
	builder.loc = loc;
	ir_builder_set_block(&builder, entry_block);
	for (i = 0;
	     i < fields->items.count;
	     i++) {
		field = zc_vec_at(&fields->items, i);
		field->child_vreg = ir_emit_load(&builder, field->type, ir_opd_vreg(OUTLINE_CONTEXT_VREG), (int64_t)field->offset, field->size, 0);
	}

	ir_emit_br(&builder, ir_block_at(child, 1));

	/* The moved code. */
	map.fields = fields;
	map.vreg_begin = region->vreg_begin;
	map.vreg_end = region->vreg_end;
	map.block_begin = region->block_begin;
	map.block_end = region->block_end;
	map.slot_begin = region->slot_begin;
	map.slot_end = region->slot_end;
	for (i = region->block_begin;
	     i < region->block_end;
	     i++)
		outline_copy_block(state, func, child, &map, i, !inner->covered[i]);

	/* The region's exit returns. */
	ir_builder_set_block(&builder, exit_block);
	ir_emit_ret(&builder, ir_opd_none());

	/* The regions inside become the child's own. */
	outline_move_inner(func, child, region, inner, &map);

	/* The copied calls name scopes of the parent, which the child does not have. */
	ir_func_clear_scopes(child);
}

/*
 * Moves the descriptions of the regions inside a region into the child,
 * renumbered like the code they describe.
 */
static void
outline_move_inner(
	struct ir_func *func,
	struct ir_func *child,
	const struct ir_omp_region *region,
	const struct outline_inner *inner,
	const struct outline_map *map)
{
	struct ir_omp_region *from;
	struct ir_omp_region *to;
	size_t i;

	/* Each in the order of the function's list. */
	for (i = 0;
	     i < inner->count;
	     i++) {
		from = zc_vec_at(&func->omp_regions, inner->list[i]);
		if (from->copies.count != 0)
			zc_internal_error(__FILE__, __LINE__, "OpenMP task copies are not outlined yet");

		/* The exit of a region inside is a block of the region (the exit of the region itself is not). */
		if (from->block_end >= region->block_end)
			zc_internal_error(__FILE__, __LINE__, "outlining met a reference that leaves the region");

		to = zc_vec_push(&child->omp_regions);
		*to = *from;
		to->parent = inner->map[from->parent];
		to->block_begin = from->block_begin - region->block_begin + 1;
		to->block_end = from->block_end - region->block_begin + 1;
		to->slot_begin = from->slot_begin - region->slot_begin;
		to->slot_end = from->slot_end - region->slot_begin;
		to->vreg_begin = from->vreg_begin - region->vreg_begin + OUTLINE_FIRST_VREG;
		to->vreg_end = from->vreg_end - region->vreg_begin + OUTLINE_FIRST_VREG;
		outline_map_clause(map, &from->num_threads, &to->num_threads);
		outline_map_clause(map, &from->if_value, &to->if_value);
	}
}

/*
 * Writes into out the child's operand for a clause operand of a region
 * inside: a register is renumbered like any other, a number or a missing
 * clause is as it was.
 */
static void
outline_map_clause(
	const struct outline_map *map,
	const struct ir_operand *operand,
	struct ir_operand *out)
{
	/* The clause is an operand of its own, so it is copied and a register is renumbered. */
	*out = *operand;
	if (operand->kind == IR_OPD_VREG && operand->u.vreg != 0)
		out->u.vreg = outline_map_vreg(map, operand->u.vreg);
}

/*
 * Returns the child's register for a register of the parent: the region's
 * own registers move by a constant, the others are the registers the
 * entry loaded.
 */
static ir_vreg
outline_map_vreg(
	const struct outline_map *map,
	ir_vreg vreg)
{
	uint32_t at;

	/* A register of the region. */
	if (vreg >= map->vreg_begin && vreg < map->vreg_end)
		return vreg - map->vreg_begin + OUTLINE_FIRST_VREG;

	/* A register of the function around it, which must have been found as a field. */
	at = map->fields->vreg_field[vreg];
	if (at == 0)
		zc_internal_error(__FILE__, __LINE__, "outlining met a reference that leaves the region");

	return ((const struct outline_field *)zc_vec_at(&map->fields->items, at - 1))->child_vreg;
}

/*
 * Returns the child's block for a block of the parent: the region's
 * blocks follow the child's entry, and the exit (the parent's block_end)
 * is the child's last block.
 */
static uint32_t
outline_map_block(
	const struct outline_map *map,
	uint32_t block)
{
	/* The block range and the exit are one run of numbers. */
	if (block < map->block_begin || block > map->block_end)
		zc_internal_error(__FILE__, __LINE__, "outlining met a reference that leaves the region");

	return block - map->block_begin + 1;
}

/*
 * Copies one block of the region into the child and renumbers it.  A
 * block of the region's own code (direct) has the thread number calls
 * replaced; a block that belongs to a region inside keeps them, for that
 * region's child.
 *
 * Procedure referenced: [OMP52] 18.2.4 (omp_get_thread_num: inside the
 * region's own code it is the thread number the child was started with).
 */
static void
outline_copy_block(
	struct outline_state *state,
	const struct ir_func *func,
	struct ir_func *child,
	const struct outline_map *map,
	uint32_t block,
	int direct)
{
	const struct ir_block *from;
	const struct ir_inst *src;
	struct ir_block *to;
	struct ir_inst *dst;
	struct ir_operand *operand;
	struct ir_switch *table;
	const struct outline_field *field;
	struct zc_loc loc;
	unsigned operands;
	unsigned k;
	uint32_t n;
	uint32_t slot;
	ir_vreg result;

	from = ir_block_at(func, block);
	to = ir_block_at(child, block - map->block_begin + 1);
	for (n = 0;
	     n < ir_inst_count(from);
	     n++) {
		src = ir_inst_at(from, n);
		dst = zc_vec_push(&to->insts);
		ir_inst_copy(state->m, dst, src);

		/* The result is a register of the region. */
		if (dst->result != 0) {
			if (dst->result < map->vreg_begin || dst->result >= map->vreg_end)
				zc_internal_error(__FILE__, __LINE__, "outlining met a reference that leaves the region");

			dst->result = outline_map_vreg(map, dst->result);
		}

		/* Every register and block the instruction names. */
		operands = ir_inst_operand_count(dst);
		for (k = 0;
		     k < operands;
		     k++) {
			operand = ir_inst_operand_at(dst, k);
			if (operand->kind == IR_OPD_VREG && operand->u.vreg != 0)
				operand->u.vreg = outline_map_vreg(map, operand->u.vreg);
			else if (operand->kind == IR_OPD_BLOCK)
				operand->u.block = outline_map_block(map, operand->u.block);
		}

		/* The cases of a switch. */
		if (dst->op == IR_SWITCH) {
			table = dst->switch_table;
			for (k = 0;
			     k < table->case_count;
			     k++)
				table->cases[k].block = outline_map_block(map, table->cases[k].block);

			table->default_block = outline_map_block(map, table->default_block);
		}

		/* A slot of the region is moved by a constant; any other slot's address comes from the context. */
		if (dst->op == IR_SLOTADDR) {
			slot = dst->slot;
			if (slot >= map->slot_begin && slot < map->slot_end) {
				dst->slot = slot - map->slot_begin;
			} else {
				field = zc_vec_at(&map->fields->items, map->fields->slot_field[slot] - 1);
				dst->op = IR_COPY;
				dst->slot = 0;
				dst->a[0] = ir_opd_vreg(field->child_vreg);
			}
		}

		/* A function that has any of these needs the frame of a function that allocates. */
		if (dst->op == IR_ALLOCA || dst->op == IR_STACKSAVE || dst->op == IR_STACKRESTORE)
			child->calls_alloca = 1;

		/* The thread number the region asks the runtime for is the argument the child was started with. */
		if (direct && dst->op == IR_CALL && state->thread_num_symbol != IR_NONE && dst->result != 0 && dst->call != NULL
		    && dst->call->callee.kind == IR_OPD_GLOBAL && dst->call->callee.u.global.symbol == state->thread_num_symbol
		    && dst->call->callee.u.global.offset == 0) {
			loc = dst->loc;
			result = dst->result;
			memset(dst, 0, sizeof(*dst));
			dst->op = IR_COPY;
			dst->type = IR_I32;
			dst->result = result;
			dst->a[0] = ir_opd_vreg(OUTLINE_THREAD_VREG);
			dst->loc = loc;
		}
	}
}

/*
 * Rewrites the parent: its entry block of the region sets up the context
 * and calls the runtime, and the rest of the region's blocks die.
 *
 * Procedure referenced: [OMP52] 10.1 (parallel: the structured block runs
 * as the implicit task of each thread) and 10.1.1 (an if clause that
 * evaluates to false makes a team of one thread; the num_threads clause).
 */
static void
outline_rewrite_parent(
	struct outline_state *state,
	struct ir_func *func,
	const struct ir_omp_region *region,
	const struct outline_fields *fields,
	uint32_t child_symbol,
	unsigned char *dead_blocks,
	unsigned char *moved_slots)
{
	struct ir_builder builder;
	struct ir_block *block;
	const struct outline_field *field;
	struct ir_operand args[4];
	struct zc_loc loc;
	unsigned base;
	ir_vreg context;
	ir_vreg address;
	ir_vreg function;
	ir_vreg zero;
	ir_vreg flags;
	uint32_t context_slot;
	uint32_t i;

	/* The entry block is emptied and written again, with the location of what it had. */
	block = ir_block_at(func, region->block_begin);
	loc = ir_inst_at(block, 0)->loc;
	zc_vec_truncate(&block->insts, 0);
	ir_builder_init(&builder, state->m, func);
	builder.loc = loc;
	ir_builder_set_block(&builder, block);

	/* The context: the address of each outer slot and the value of each outer register. */
	context = 0;
	if (fields->items.count > 0) {
		context_slot = ir_slot_new(func, fields->total_size, fields->total_align, NULL);
		context = ir_emit_slotaddr(&builder, context_slot);
		for (i = 0;
		     i < fields->items.count;
		     i++) {
			field = zc_vec_at(&fields->items, i);
			if (field->by_address) {
				ir_slot_at(func, field->slot)->address_taken = 1;
				address = ir_emit_slotaddr(&builder, field->slot);
				ir_emit_store(&builder, field->type, ir_opd_vreg(context), (int64_t)field->offset, ir_opd_vreg(address), field->size, 0);
			} else {
				ir_emit_store(&builder, field->type, ir_opd_vreg(context), (int64_t)field->offset, ir_opd_vreg(field->vreg), field->size, 0);
			}
		}
	}

	/* The flags: the proc_bind bits, and the serial bit when the if clause is false. */
	base = region->flags & IR_OMP_F_PROC_BIND_MASK;
	if (region->if_value.kind == IR_OPD_NONE) {
		args[3] = ir_opd_imm(base);
	} else if (region->if_value.kind == IR_OPD_IMM) {
		args[3] = ir_opd_imm(base | ((uint32_t)region->if_value.u.imm == 0 ? OM_FORK_SERIAL : 0));
	} else {
		zero = ir_emit_compare(&builder, IR_ICMP, IR_EQ, IR_I32, region->if_value, ir_opd_imm(0));
		flags = ir_emit_binary(&builder, IR_OR, IR_I32, ir_opd_vreg(zero), ir_opd_imm(base));
		args[3] = ir_opd_vreg(flags);
	}

	/* The call of the runtime: the child, the context, the number of threads and the flags. */
	function = ir_emit_globaladdr(&builder, child_symbol, 0);
	args[0] = ir_opd_vreg(function);
	args[1] = fields->items.count > 0 ? ir_opd_vreg(context) : ir_opd_imm(0);
	args[2] = region->num_threads.kind == IR_OPD_NONE ? ir_opd_imm(0) : region->num_threads;
	om_rt_call(&builder, OM_RT_FORK, args, 4);

	/* Past the region. */
	ir_emit_br(&builder, ir_block_at(func, region->block_end));

	/* The other blocks of the region are dead; their slots moved to the child. */
	for (i = region->block_begin + 1;
	     i < region->block_end;
	     i++) {
		block = ir_block_at(func, i);
		zc_vec_truncate(&block->insts, 0);
		ir_builder_set_block(&builder, block);
		ir_emit_unreachable(&builder);
		dead_blocks[i] = 1;
	}

	for (i = region->slot_begin;
	     i < region->slot_end;
	     i++)
		moved_slots[i] = 1;
}

/*
 * Closes up the function's blocks and slots once every region is moved:
 * the blocks that died and the slots that went to the children are
 * removed, and the numbers that remain are changed in the instructions
 * and the parameters.  The registers are not closed up.
 */
static void
outline_compact(
	struct ir_func *func,
	const unsigned char *dead_blocks,
	const unsigned char *moved_slots,
	size_t slot_count)
{
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_operand *operand;
	struct ir_param *param;
	struct ir_switch *table;
	uint32_t *block_map;
	uint32_t *slot_map;
	size_t block_count;
	size_t live;
	size_t i;
	unsigned operands;
	unsigned k;
	uint32_t n;

	/* The new number of each block that lives, and of each slot that stays (a slot the regions made is last and stays). */
	block_count = func->blocks.count;
	block_map = zc_xcalloc(block_count + 1, sizeof(uint32_t));
	live = 0;
	for (i = 0;
	     i < block_count;
	     i++)
		block_map[i] = dead_blocks[i] ? IR_NONE : (uint32_t)live++;

	slot_map = zc_xcalloc(func->slots.count + 1, sizeof(uint32_t));
	n = 0;
	for (i = 0;
	     i < func->slots.count;
	     i++)
		slot_map[i] = i < slot_count && moved_slots[i] ? IR_NONE : n++;

	/* Nothing died and nothing moved. */
	if (live == block_count && n == func->slots.count) {
		free(block_map);
		free(slot_map);
		return;
	}

	/* Every block and slot a living instruction names gets its new number. */
	for (i = 0;
	     i < block_count;
	     i++) {
		if (dead_blocks[i])
			continue;

		block = ir_block_at(func, (uint32_t)i);
		for (n = 0;
		     n < ir_inst_count(block);
		     n++) {
			inst = ir_inst_at(block, n);
			operands = ir_inst_operand_count(inst);
			for (k = 0;
			     k < operands;
			     k++) {
				operand = ir_inst_operand_at(inst, k);
				if (operand->kind != IR_OPD_BLOCK)
					continue;

				if (block_map[operand->u.block] == IR_NONE)
					zc_internal_error(__FILE__, __LINE__, "outlining left a reference to a moved block or slot");

				operand->u.block = block_map[operand->u.block];
			}

			if (inst->op == IR_SWITCH) {
				table = inst->switch_table;
				for (k = 0;
				     k < table->case_count;
				     k++) {
					if (block_map[table->cases[k].block] == IR_NONE)
						zc_internal_error(__FILE__, __LINE__, "outlining left a reference to a moved block or slot");

					table->cases[k].block = block_map[table->cases[k].block];
				}

				if (block_map[table->default_block] == IR_NONE)
					zc_internal_error(__FILE__, __LINE__, "outlining left a reference to a moved block or slot");

				table->default_block = block_map[table->default_block];
			}

			if (inst->op == IR_SLOTADDR) {
				if (slot_map[inst->slot] == IR_NONE)
					zc_internal_error(__FILE__, __LINE__, "outlining left a reference to a moved block or slot");

				inst->slot = slot_map[inst->slot];
			}
		}
	}

	/* The slot a parameter that is an aggregate is filled into. */
	for (i = 0;
	     i < func->params.count;
	     i++) {
		param = zc_vec_at(&func->params, i);
		if (param->type != IR_BLK)
			continue;

		if (slot_map[param->slot] == IR_NONE)
			zc_internal_error(__FILE__, __LINE__, "outlining left a reference to a moved block or slot");

		param->slot = slot_map[param->slot];
	}

	/* The blocks that live move to the front; the dead ones are released. */
	live = 0;
	for (i = 0;
	     i < block_count;
	     i++) {
		block = ir_block_at(func, (uint32_t)i);
		if (dead_blocks[i]) {
			zc_vec_free(&block->insts);
			free(block);
			continue;
		}

		block->index = (uint32_t)live;
		*(struct ir_block **)zc_vec_at(&func->blocks, live) = block;
		live++;
	}

	zc_vec_truncate(&func->blocks, live);

	/* The slots that stay move to the front. */
	live = 0;
	for (i = 0;
	     i < func->slots.count;
	     i++) {
		if (slot_map[i] == IR_NONE)
			continue;

		*(struct ir_slot *)zc_vec_at(&func->slots, live) = *(const struct ir_slot *)zc_vec_at(&func->slots, i);
		live++;
	}

	zc_vec_truncate(&func->slots, live);

	free(block_map);
	free(slot_map);
}

/*
 * Records a region in the report: the child's name and the fields as the
 * parent had them.
 */
static void
outline_report_region(
	struct outline_state *state,
	const struct ir_func *func,
	const struct outline_fields *fields,
	uint32_t child_symbol)
{
	struct om_outline_region *entry;
	struct om_outline_field *out;
	const struct outline_field *field;
	size_t index;
	size_t i;

	/* The region first, then each of its fields. */
	entry = zc_vec_push(&state->r->regions);
	index = state->r->regions.count - 1;
	entry->child_name = ir_symbol_at(state->m, child_symbol)->name;
	zc_vec_init(&entry->fields, sizeof(struct om_outline_field));
	for (i = 0;
	     i < fields->items.count;
	     i++) {
		field = zc_vec_at(&fields->items, i);
		entry = zc_vec_at(&state->r->regions, index);
		out = zc_vec_push(&entry->fields);
		if (field->by_address) {
			out->slot_name = ir_slot_at(func, field->slot)->name;
			out->vreg = 0;
			out->by_address = 1;
			out->slot = field->slot;
		} else {
			out->slot_name = NULL;
			out->vreg = field->vreg;
			out->by_address = 0;
			out->slot = IR_NONE;
		}
	}
}

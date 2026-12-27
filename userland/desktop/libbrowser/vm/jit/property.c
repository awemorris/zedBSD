/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The named properties and globals of the machine code: the short functions
 * its templates call (property.h).
 *
 * A read or a write the instruction's inline cache answers is finished here,
 * with the same checks as access.c's own hit paths.  A hit allocates nothing,
 * collects nothing, throws nothing and runs no script (the only call of it is
 * the write barrier, which marks a card), so the pointers to the objects are
 * held only on the way of a hit.  Every other case reads the values again
 * from the frame and runs the instruction's cached read or write, which may
 * do all of those.
 */

#include "vm/jit/property.h"
#include "vm/bytecode.h"
#include "vm/internal.h"
#include "vm/interpreter-run.h"
#include "vm/jit/baseline.h"
#include "userland/desktop/portable.h"

#include <stddef.h>
#include <stdint.h>

static PORTABLE_ALWAYS_INLINE int property_is_object(const struct vm_cell *cell);
static PORTABLE_ALWAYS_INLINE int property_read(const struct interpreter *run, vm_value value, const struct vm_inline_cache *cache, vm_value *result);
static PORTABLE_NOINLINE int property_read_miss(struct interpreter *run, vm_value *regs);
static PORTABLE_NOINLINE int property_write_miss(struct interpreter *run, const vm_value *regs);
static PORTABLE_NOINLINE int property_global_read_miss(struct interpreter *run, vm_value *regs);
static PORTABLE_NOINLINE int property_global_write_miss(struct interpreter *run, const vm_value *regs);

/*
 * Reads a property for a get_prop instruction of machine code: from the
 * object the entry names when it answers, else by the cached read.
 */
int VM_JIT_ABI
vm_jit_get_prop(
	struct interpreter *run,
	vm_value *regs,
	const struct vm_inline_cache *cache,
	uint32_t operands)
{
	uint32_t destination;
	uint32_t base;
	int hit;
	int status;

	/* The register the value goes to and the one the object is in. */
	destination = operands & VM_JIT_PROPERTY_REGISTER_MAX;
	base = operands >> VM_JIT_PROPERTY_REGISTER_BITS;

	/* The entry's answer. */
	hit = property_read(run, regs[base], cache, &regs[destination]);
	if (hit)
		return 0;

	/* What the entry does not answer the instruction's read does. */
	status = property_read_miss(run, regs);
	return status;
}

/*
 * Reads "length" for a get_prop instruction of machine code: a string's at
 * once, else as vm_jit_get_prop does.
 */
int VM_JIT_ABI
vm_jit_get_length(
	struct interpreter *run,
	vm_value *regs,
	const struct vm_inline_cache *cache,
	uint32_t operands)
{
	const struct vm_cell *cell;
	const struct vm_string *string;
	vm_value value;
	uint32_t destination;
	uint32_t base;
	int is_cell;
	int hit;
	int status;

	/* The register the value goes to and the one the string or object is in. */
	destination = operands & VM_JIT_PROPERTY_REGISTER_MAX;
	base = operands >> VM_JIT_PROPERTY_REGISTER_BITS;
	value = regs[base];

	/* A string's length is its own. */
	is_cell = vm_value_is_cell(value);
	if (is_cell) {
		cell = vm_value_as_cell(value);
		if (cell->type == &vm_string_type) {
			string = (const struct vm_string *)cell;
			regs[destination] = vm_value_int32((int32_t)string->length);
			return 0;
		}
	}

	/* The entry's answer. */
	hit = property_read(run, value, cache, &regs[destination]);
	if (hit)
		return 0;

	/* What the entry does not answer the instruction's read does. */
	status = property_read_miss(run, regs);
	return status;
}

/*
 * Writes a property for a put_prop instruction of machine code: into the
 * slot the entry names when it answers, else by the cached write.
 */
int VM_JIT_ABI
vm_jit_put_prop(
	struct interpreter *run,
	vm_value *regs,
	const struct vm_inline_cache *cache,
	uint32_t operands)
{
	struct vm_cell *cell;
	struct vm_object *object;
	vm_value value;
	uint32_t base;
	uint32_t source;
	int is_cell;
	int is_object;
	int plain;
	int status;

	/* The register the object is in and the one with the value. */
	base = operands & VM_JIT_PROPERTY_REGISTER_MAX;
	source = operands >> VM_JIT_PROPERTY_REGISTER_BITS;
	value = regs[base];

	/* Only an object of the shape the entry was made for, whose own slot takes the value (vm_set_cached's hit). */
	is_cell = vm_value_is_cell(value);
	if (is_cell) {
		cell = vm_value_as_cell(value);
		object = (struct vm_object *)cell;
		if (cache->tag == run->pc + 1U && object->shape == cache->shapes[0]) {
			is_object = property_is_object(cell);
			if (is_object) {
				/* An array's length and a typed array's elements have rules of their own. */
				plain = vm_cache_plain(object);
				if (plain && object->kind != VM_KIND_TYPED_ARRAY && (object->flags & VM_OBJECT_ARRAY) == 0U) {
					value = regs[source];
					*vm_cache_slot(object, cache) = value;
					vm_heap_barrier_value(run->realm->heap, &object->cell, value);
					return 0;
				}
			}
		}
	}

	/* What the entry does not answer the instruction's write does. */
	status = property_write_miss(run, regs);
	return status;
}

/*
 * Reads a global for a get_global or get_global_typeof instruction of machine
 * code: from the lexical binding or the global object's data property the
 * entry names when it answers, else by the cached read.
 */
int VM_JIT_ABI
vm_jit_get_global(
	struct interpreter *run,
	vm_value *regs,
	const struct vm_inline_cache *cache,
	uint32_t operands)
{
	const struct vm_object *lexicals;
	const struct vm_object *global;
	vm_value value;
	int lazy;
	int plain;
	int status;

	/* The entry made for this instruction, while the lexicals have not changed (vm_get_global_cached's hits). */
	lexicals = run->realm->lexicals;
	global = run->realm->global;
	if (cache->tag == run->pc + 1U && lexicals->shape == cache->shapes[0]) {
		if (cache->depth == 1U) {
			/* A binding not yet declared is the general path's error. */
			value = *vm_cache_slot(lexicals, cache);
			if (value != VM_VALUE_EMPTY) {
				regs[operands] = value;
				return 0;
			}
		} else if (cache->depth == 0U && global->shape == cache->shapes[1]) {
			/* A value made later is made by the general read; an accessor's entry calls its getter there. */
			plain = vm_cache_global_plain(global);
			if (plain) {
				value = *vm_cache_slot(global, cache);
				lazy = vm_value_is_lazy(value);
				if (!lazy) {
					regs[operands] = value;
					return 0;
				}
			}
		}
	}

	/* What the entry does not answer the instruction's read does. */
	status = property_global_read_miss(run, regs);
	return status;
}

/*
 * Writes a global for a put_global instruction of machine code: into the
 * lexical binding or the global object's data property the entry names when it
 * answers, else by the cached write.
 */
int VM_JIT_ABI
vm_jit_put_global(
	struct interpreter *run,
	vm_value *regs,
	const struct vm_inline_cache *cache,
	uint32_t operands)
{
	struct vm_object *lexicals;
	struct vm_object *global;
	vm_value *place;
	vm_value value;
	int plain;
	int status;

	/* The entry made for this instruction, while the lexicals have not changed (vm_put_global_cached's hits). */
	lexicals = run->realm->lexicals;
	global = run->realm->global;
	if (cache->tag == run->pc + 1U && lexicals->shape == cache->shapes[0]) {
		if (cache->depth == 1U) {
			/* A binding not yet declared is the general path's error. */
			place = vm_cache_slot(lexicals, cache);
			if (*place != VM_VALUE_EMPTY) {
				value = regs[operands];
				*place = value;
				vm_heap_barrier_value(run->realm->heap, &lexicals->cell, value);
				return 0;
			}
		} else if (cache->depth == 0U && global->shape == cache->shapes[1]) {
			plain = vm_cache_global_plain(global);
			if (plain) {
				value = regs[operands];
				*vm_cache_slot(global, cache) = value;
				vm_heap_barrier_value(run->realm->heap, &global->cell, value);
				return 0;
			}
		}
	}

	/* What the entry does not answer the instruction's write does. */
	status = property_global_write_miss(run, regs);
	return status;
}

/* Tells whether a cell is an object a property entry may answer for; a Proxy is never plain. */
static PORTABLE_ALWAYS_INLINE int
property_is_object(
	const struct vm_cell *cell)
{
	const struct vm_cell_type *type;

	/* The plain object, which most are, first. */
	type = cell->type;
	if (type == &vm_object_type)
		return 1;
	if (type == &vm_array_type)
		return 1;
	if (type == &vm_function_type)
		return 1;
	if (type == &vm_promise_type)
		return 1;

	/* A string, a symbol or another cell. */
	return 0;
}

/*
 * Tells whether the entry answers a read of value by the instruction at
 * run->pc, and gives the value.  The shape is compared before the cell's
 * type: a string or a bigint has other words where an object has its shape,
 * and no other cell reaches the types that pass.
 */
static PORTABLE_ALWAYS_INLINE int
property_read(
	const struct interpreter *run,
	vm_value value,
	const struct vm_inline_cache *cache,
	vm_value *result)
{
	const struct vm_cell *cell;
	const struct vm_object *object;
	const struct vm_object *holder;
	uint32_t level;
	int is_cell;
	int is_object;
	int plain;

	/* A number or a constant has no shape. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return 0;

	/* The receiver of the shape the entry was made for. */
	cell = vm_value_as_cell(value);
	object = (const struct vm_object *)cell;
	if (cache->tag != run->pc + 1U || object->shape != cache->shapes[0])
		return 0;

	/* An object that keeps its properties itself. */
	is_object = property_is_object(cell);
	if (!is_object)
		return 0;
	plain = vm_cache_plain(object);
	if (!plain)
		return 0;

	/* Each prototype up to the one with the property is the cached one, of the cached shape (a global's own entry is deeper than a chain goes). */
	if (cache->depth > VM_INLINE_CACHE_DEPTH_MAX)
		return 0;
	holder = object;
	for (level = 0; level < cache->depth; level++) {
		holder = holder->prototype;
		if (holder != cache->objects[level] || holder->shape != cache->shapes[level + 1U])
			return 0;
		plain = vm_cache_plain(holder);
		if (!plain)
			return 0;
	}

	/* Succeeded: the value in its slot. */
	*result = *vm_cache_slot(holder, cache);
	return 1;
}

/*
 * Reads for the instruction at run->pc by its cached read, which the entry
 * did not answer: the operands are read from the words and the frame, and the
 * value reaches its register only when the read succeeds.
 */
static PORTABLE_NOINLINE int
property_read_miss(
	struct interpreter *run,
	vm_value *regs)
{
	struct vm_code *code;
	const uint32_t *words;
	vm_value value;
	int status;

	/* The tests' count of the instructions whose own work runs inside the code. */
	if (run->realm->heap->jit.config.step_hist != 0U)
		vm_jit_observe_inside(run);

	/* The read through the instruction's cache, which may call a getter. */
	code = run->code;
	words = &code->words[run->pc];
	status = vm_get_cached(run->realm, code, run->pc, regs[words[2]], code->constants[words[3]], &run->slots[0]);

	/* The value leaves the run's slot, which keeps nothing alive afterwards. */
	value = run->slots[0];
	run->slots[0] = VM_VALUE_UNDEFINED;
	if (status != 0)
		return status;

	/* Succeeded: the value is in its register. */
	regs[words[1]] = value;
	return 0;
}

/*
 * Writes for the instruction at run->pc by its cached write, which the entry
 * did not answer: the operands are read from the words and the frame.
 */
static PORTABLE_NOINLINE int
property_write_miss(
	struct interpreter *run,
	const vm_value *regs)
{
	struct vm_code *code;
	const uint32_t *words;
	int strict;
	int status;

	/* The tests' count of the instructions whose own work runs inside the code. */
	if (run->realm->heap->jit.config.step_hist != 0U)
		vm_jit_observe_inside(run);

	/* The instruction and whether its code is strict. */
	code = run->code;
	words = &code->words[run->pc];
	strict = 0;
	if ((code->flags & VM_CODE_STRICT) != 0U)
		strict = 1;

	/* The write through the instruction's cache, which may call a setter. */
	status = vm_set_cached(run->realm, code, run->pc, regs[words[1]], code->constants[words[2]], regs[words[3]], strict);
	return status;
}

/* Runs a get_global or get_global_typeof the entry did not answer, through the cached read, into its register. */
static PORTABLE_NOINLINE int
property_global_read_miss(
	struct interpreter *run,
	vm_value *regs)
{
	struct vm_code *code;
	const uint32_t *words;
	vm_value value;
	int for_typeof;
	int status;

	/* The tests' count of the instructions whose own work runs inside the code. */
	if (run->realm->heap->jit.config.step_hist != 0U)
		vm_jit_observe_inside(run);

	/* The instruction, and whether a missing name is undefined to it. */
	code = run->code;
	words = &code->words[run->pc];
	for_typeof = 0;
	if (words[0] == VM_OP_GET_GLOBAL_TYPEOF)
		for_typeof = 1;

	/* The read through the instruction's cache, which may call a getter. */
	status = vm_get_global_cached(run->realm, code, run->pc, code->constants[words[2]], for_typeof, &run->slots[0]);

	/* The value leaves the run's slot, which keeps nothing alive afterwards. */
	value = run->slots[0];
	run->slots[0] = VM_VALUE_UNDEFINED;
	if (status != 0)
		return status;

	/* Succeeded: the value is in its register. */
	regs[words[1]] = value;
	return 0;
}

/* Runs a put_global the entry did not answer, through the cached write. */
static PORTABLE_NOINLINE int
property_global_write_miss(
	struct interpreter *run,
	const vm_value *regs)
{
	struct vm_code *code;
	const uint32_t *words;
	int strict;
	int status;

	/* The tests' count of the instructions whose own work runs inside the code. */
	if (run->realm->heap->jit.config.step_hist != 0U)
		vm_jit_observe_inside(run);

	/* The instruction and whether its code is strict. */
	code = run->code;
	words = &code->words[run->pc];
	strict = 0;
	if ((code->flags & VM_CODE_STRICT) != 0U)
		strict = 1;

	/* The write through the instruction's cache, which may call a setter. */
	status = vm_put_global_cached(run->realm, code, run->pc, code->constants[words[1]], regs[words[2]], strict);
	return status;
}

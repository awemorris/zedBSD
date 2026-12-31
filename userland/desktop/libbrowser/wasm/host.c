/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the virtual machine asks of an instance while its code runs
 * (struct vm_raw_host): the errors of its traps, the making and compiling of
 * its functions, the instructions that change what it shares (a memory's
 * size, tables, global references and segments), and those that throw, test
 * and take apart exceptions.  Also the functions of the
 * embedder's that a module imports, which are functions of WebAssembly's of
 * two instructions: the call of the host and the return.
 *
 * The bytes a module names (segments) were checked when the module was read,
 * and the numbers of the instructions against the instance when the function
 * got its code; only what the running values decide is checked here.
 */

#include "vm/internal.h"
#include "wasm/compile.h"
#include "wasm/instance.h"
#include "wasm/reader.h"
#include "wasm/store.h"

#include <errno.h>
#include <string.h>

static int host_trap(struct vm_realm *realm, enum vm_raw_trap reason);
static int host_function(struct vm_realm *realm, struct vm_raw_instance *instance, uint32_t index);
static int host_ready(struct vm_realm *realm, const vm_value *function);
static int host_operation(struct vm_realm *realm, struct vm_raw_instance *instance, const struct vm_code *code, const uint32_t *words, uint64_t *registers);
static int host_memory_init(struct vm_realm *realm, struct wasm_instance *instance, const uint32_t *words, const uint64_t *registers);
static int host_table(struct vm_realm *realm, struct wasm_instance *instance, const uint32_t *words, uint64_t *registers);
static int host_table_init(struct vm_realm *realm, struct wasm_instance *instance, const uint32_t *words, const uint64_t *registers);
static int host_throw(struct vm_realm *realm, struct wasm_instance *instance, const uint32_t *words, const uint64_t *registers);
static int host_throw_ref(struct vm_realm *realm, vm_value value);
static void host_tag_test(const struct wasm_instance *instance, const uint32_t *words, uint64_t *registers);
static int host_tag_take(const struct wasm_instance *instance, const uint32_t *words, uint64_t *registers);
static int host_call(struct vm_realm *realm, struct wasm_instance *instance, const struct vm_code *code, uint64_t *registers);
static void host_note_results(struct wasm_instance *body, const struct wasm_function_type *type);

/* The operations the virtual machine asks of the instances of this part. */
const struct vm_raw_host wasm_instance_host = { host_trap, host_function, host_ready, host_operation };

/*
 * Makes a function of the embedder's of the function type of number, whose
 * shape is the type's (wasm_signature_shape), to be imported by a module.
 *
 * call is what a call of it does, and callee is given to it each time.  The
 * function is stored in result, a slot the caller has pinned or one that is
 * read before anything collects.  Returns 0, EINVAL for a number of no type,
 * or an errno value.  It may collect.
 */
int
wasm_host_function_new(
	struct vm_realm *realm,
	uint32_t type_number,
	uint64_t shape,
	wasm_host_call call,
	vm_value callee,
	vm_value *result)
{
	struct vm_heap *heap;
	struct wasm_instance *body;
	struct wasm_function_type type;
	vm_value self;
	vm_value made;
	size_t mark;
	int status;

	/* The type of the number, which says which results may be any value. */
	status = wasm_type_of(type_number, &type);
	if (status != 0)
		return status;

	/* The body and the function, held while each is made. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &callee);
	vm_pin_local(heap, &self);
	vm_pin_local(heap, &made);

	/* A body with no module, which holds what the call does. */
	status = wasm_instance_body_new(heap, &self);
	if (status != 0) {
		vm_pin_leave(heap, mark);
		return status;
	}

	body = (struct wasm_instance *)(void *)vm_value_as_cell(self);
	body->call = call;
	body->type_number = type_number;
	body->shape = shape;
	vm_native_write(heap, &body->raw.native, &body->callee, callee);
	host_note_results(body, &type);

	/* The function, whose code is a stub until it is first called. */
	status = vm_raw_function_new(realm, &self, type_number, 0U, &made);
	if (status == 0)
		*result = made;
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the function. */
	return 0;
}

/*
 * Fills functions[index] of an instance with its function, a stub of its
 * type, when it is not there yet; the functions a module imports are put
 * there when the instance is made.
 *
 * Returns 0, EINVAL for no such function, or an errno value.  It may collect.
 */
int
wasm_instance_function(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	uint32_t index)
{
	struct vm_heap *heap;
	const struct wasm_module *module;
	uint32_t type;
	vm_value self;
	vm_value made;
	size_t mark;
	int status;

	/* The instance has the function. */
	if (index >= instance->raw.function_count)
		return EINVAL;
	if (instance->raw.functions[index] != VM_VALUE_EMPTY)
		return 0;
	if (instance->shared == NULL)
		return EINVAL;

	/* A function the module defines, whose code is made at its first call. */
	module = instance->shared->module;
	type = module->functions[index].type;
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &self);
	vm_pin_local(heap, &made);
	self = vm_value_cell(&instance->raw.native);
	status = vm_raw_function_new(realm, &self, instance->shared->type_numbers[type], index, &made);
	if (status == 0)
		vm_native_write(heap, &instance->raw.native, &instance->raw.functions[index], made);
	vm_pin_leave(heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the function is there. */
	return 0;
}

/* Throws the RuntimeError of a trap, with the text browsers give it. */
static int
host_trap(
	struct vm_realm *realm,
	enum vm_raw_trap reason)
{
	const char *message;
	int status;

	/* The text of each reason. */
	switch (reason) {
	case VM_RAW_TRAP_UNREACHABLE:
		message = "unreachable";
		break;
	case VM_RAW_TRAP_MEMORY:
		message = "memory access out of bounds";
		break;
	case VM_RAW_TRAP_DIVIDE:
		message = "divide by zero";
		break;
	case VM_RAW_TRAP_OVERFLOW:
		message = "divide result unrepresentable";
		break;
	case VM_RAW_TRAP_TABLE:
		message = "table index is out of bounds";
		break;
	case VM_RAW_TRAP_SIGNATURE:
		message = "function signature mismatch";
		break;
	case VM_RAW_TRAP_CONVERSION:
		message = "float unrepresentable in integer range";
		break;
	case VM_RAW_TRAP_REMAINDER:
		message = "remainder by zero";
		break;
	case VM_RAW_TRAP_NULL:
		message = "null function";
		break;
	case VM_RAW_TRAP_RETHROW_NULL:
		message = "rethrowing null value";
		break;
	default:
		return EINVAL;
	}

	/* Thrown. */
	status = wasm_throw(realm, WASM_ERROR_RUNTIME, message);
	if (status != VM_THROWN)
		return status;

	/* WebAssembly's code never catches a trap. */
	vm_throw_uncatchable(realm);

	/* Reports the throw. */
	return status;
}

/* Fills an empty entry of the functions of an instance. */
static int
host_function(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	uint32_t index)
{
	int status;

	/* The loop asks only for one of the instance's. */
	status = wasm_instance_function(realm, (struct wasm_instance *)(void *)instance, index);
	if (status != 0)
		return status;

	/* Succeeded: it is there. */
	return 0;
}

/*
 * Compiles the stub of a function, at its first call.  A function with more
 * registers or code than the loop takes throws a RangeError; without memory
 * the stub stays, and the next call tries again.
 */
static int
host_ready(
	struct vm_realm *realm,
	const vm_value *function)
{
	const struct vm_code *stub;
	const struct vm_function *made;
	const struct wasm_instance *instance;
	struct vm_code model;
	uint32_t bad;
	int status;

	/* The function's body says what its code comes from. */
	stub = vm_function_fixed_part(*function)->code;
	made = vm_function_of(*function);
	instance = (const struct wasm_instance *)(const void *)vm_value_as_cell(made->data);
	if (instance->shared == NULL) {
		status = wasm_host_call_compile(instance->shape, instance->type_number, 0U, &model);
	} else {
		status = wasm_function_compile(instance->shared->module, stub->lazy_state, instance->shared->type_numbers, &model);
	}

	/* A frame or code too large for the loop. */
	if (status == E2BIG) {
		status = vm_throw_stack_overflow(realm);
		return status;
	}
	if (status != 0)
		return status;

	/* The stub takes the model, checked against the instance. */
	bad = 0U;
	status = vm_raw_function_fill(realm->heap, *function, &model, &bad);
	wasm_compiled_free(&model);
	if (status != 0)
		return status;

	/* Succeeded: the function has its code. */
	return 0;
}

/* Runs one instruction of the host's of a running function (vm/raw-ops.inc). */
static int
host_operation(
	struct vm_realm *realm,
	struct vm_raw_instance *instance,
	const struct vm_code *code,
	const uint32_t *words,
	uint64_t *registers)
{
	struct wasm_instance *own;
	struct wasm_memory *memory;
	struct wasm_variable *variable;
	uint32_t a;
	uint32_t pages;
	int64_t before;
	int status;

	/* The register in the first word, and the instance the function is of. */
	own = (struct wasm_instance *)(void *)instance;
	a = words[0] >> 16;
	status = 0;

	/* Each of the host's instructions. */
	switch (words[0] & 0xFFFFU) {
	case VM_RAW_MEMORY_GROW:
		/* The old size in pages, or -1 in all 32 bits. */
		pages = (uint32_t)registers[words[1] & 0xFFFFU];
		memory = wasm_memory_of(own->memory);
		before = wasm_memory_grow(realm->heap, memory, pages);
		registers[a] = (uint32_t)before;
		break;
	case VM_RAW_GLOBAL_GET_REF:
		variable = wasm_variable_of(own->global_values[words[1]]);
		registers[a] = variable->reference;
		break;
	case VM_RAW_GLOBAL_SET_REF:
		variable = wasm_variable_of(own->global_values[words[1]]);
		vm_native_write(realm->heap, &variable->native, &variable->reference, registers[a]);
		break;
	case VM_RAW_MEMORY_INIT:
		status = host_memory_init(realm, own, words, registers);
		break;
	case VM_RAW_DATA_DROP:
		own->data_dropped[words[1]] = 1U;
		break;
	case VM_RAW_ELEM_DROP:
		own->elements[words[1]].count = 0U;
		break;
	case VM_RAW_TABLE_SET:
	case VM_RAW_TABLE_GROW:
	case VM_RAW_TABLE_FILL:
	case VM_RAW_TABLE_COPY:
		status = host_table(realm, own, words, registers);
		break;
	case VM_RAW_TABLE_INIT:
		status = host_table_init(realm, own, words, registers);
		break;
	case VM_RAW_CALL_HOST:
		status = host_call(realm, own, code, registers);
		break;
	case VM_RAW_THROW:
		status = host_throw(realm, own, words, registers);
		break;
	case VM_RAW_THROW_REF:
		status = host_throw_ref(realm, registers[a]);
		break;
	case VM_RAW_TAG_TEST:
		host_tag_test(own, words, registers);
		break;
	case VM_RAW_TAG_TAKE:
		status = host_tag_take(own, words, registers);
		break;
	default:
		return EINVAL;
	}
	if (status != 0)
		return status;

	/* Succeeded: the code goes on. */
	return 0;
}

/* memory.init: bytes of a segment of the module's into the memory, both ranges checked before anything is written. */
static int
host_memory_init(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	const uint32_t *words,
	const uint64_t *registers)
{
	const struct wasm_module *module;
	const struct wasm_data *data;
	uint64_t to;
	uint64_t from;
	uint64_t count;
	uint64_t length;
	int status;

	/* Where to, where from in the segment, and how many. */
	to = (uint32_t)registers[words[0] >> 16];
	from = (uint32_t)registers[words[1] & 0xFFFFU];
	count = (uint32_t)registers[words[1] >> 16];
	module = instance->shared->module;
	data = &module->data[words[2]];

	/* A segment that was dropped has no bytes. */
	length = data->bytes.length;
	if (instance->data_dropped[words[2]] != 0U)
		length = 0U;

	/* Both ranges are inside. */
	if (from + count > length || to + count > instance->raw.memory->size) {
		status = host_trap(realm, VM_RAW_TRAP_MEMORY);
		return status;
	}

	/* The bytes; a memory of no page has none to copy to. */
	if (count != 0U)
		memcpy(instance->raw.memory->bytes + to, module->bytes + data->bytes.offset + from, (size_t)count);

	/* Succeeded. */
	return 0;
}

/* table.set, table.grow, table.fill and table.copy, each trapping on a range past a table's end. */
static int
host_table(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	const uint32_t *words,
	uint64_t *registers)
{
	struct wasm_table *table;
	const struct wasm_table *source;
	uint32_t a;
	uint32_t low;
	uint32_t high;
	int64_t before;
	int status;

	/* The table the instruction writes and the two registers of its second word. */
	table = wasm_table_of(instance->table_values[words[2]]);
	a = words[0] >> 16;
	low = words[1] & 0xFFFFU;
	high = words[1] >> 16;

	/* Each takes the module's operands in the order vm/raw-ops.inc gives them. */
	switch (words[0] & 0xFFFFU) {
	case VM_RAW_TABLE_SET:
		status = wasm_table_set(realm->heap, table, (uint32_t)registers[low], registers[high]);
		break;
	case VM_RAW_TABLE_GROW:
		/* The count and the value are read before a, which may be one of them. */
		before = wasm_table_grow(realm->heap, table, (uint32_t)registers[low], registers[high]);
		registers[a] = (uint32_t)before;
		status = 0;
		break;
	case VM_RAW_TABLE_FILL:
		status = wasm_table_fill(realm->heap, table, (uint32_t)registers[a], (uint32_t)registers[low], registers[high]);
		break;
	default:
		/* table.copy: where to, where from and how many, then the source table. */
		source = wasm_table_of(instance->table_values[words[3]]);
		status = wasm_table_copy(realm->heap, table, (uint32_t)registers[a], source, (uint32_t)registers[low], (uint32_t)registers[high]);
		break;
	}

	/* A range past the end writes nothing and traps. */
	if (status != 0) {
		status = host_trap(realm, VM_RAW_TRAP_TABLE);
		return status;
	}

	/* Succeeded. */
	return 0;
}

/* table.init: references of a segment of elements into a table, both ranges checked before anything is written. */
static int
host_table_init(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	const uint32_t *words,
	const uint64_t *registers)
{
	const struct wasm_segment *segment;
	struct wasm_table *table;
	const vm_value *values;
	uint64_t from;
	uint64_t count;
	uint32_t to;
	int status;

	/* Where to, where from in the segment, and how many. */
	to = (uint32_t)registers[words[0] >> 16];
	from = (uint32_t)registers[words[1] & 0xFFFFU];
	count = (uint32_t)registers[words[1] >> 16];
	table = wasm_table_of(instance->table_values[words[2]]);
	segment = &instance->elements[words[3]];

	/* The source range is inside the segment, which has nothing once it was dropped. */
	if (from + count > segment->count) {
		status = host_trap(realm, VM_RAW_TRAP_TABLE);
		return status;
	}

	/* The references, none for a count of 0 (of a segment that may have no items at all). */
	values = NULL;
	if (count != 0U)
		values = segment->items + from;
	status = wasm_table_init(realm->heap, table, to, values, (uint32_t)count);
	if (status != 0) {
		status = host_trap(realm, VM_RAW_TRAP_TABLE);
		return status;
	}

	/* Succeeded. */
	return 0;
}

/*
 * THROW: the exception of a tag that carries what the registers hold, thrown;
 * a script's tag throws the value itself.  Every allocation comes before the
 * first register is read, for each may collect and move what a reference
 * register refers to.  Returns VM_THROWN or an errno value.
 */
static int
host_throw(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	const uint32_t *words,
	const uint64_t *registers)
{
	struct vm_heap *heap;
	const struct wasm_tag_body *tag;
	struct wasm_exception *exception;
	struct vm_object *prototype;
	const vm_value *references;
	vm_value *carried;
	uint64_t *numbers;
	vm_value tag_value;
	vm_value prototype_value;
	vm_value made;
	uint32_t first;
	uint32_t index;
	size_t mark;
	int status;

	/* The tag, whose counts the instruction's must be. */
	tag_value = instance->tag_values[words[3]];
	tag = wasm_tag_of(tag_value);
	if (tag == NULL || (words[1] & 0xFFFFU) != tag->numbers || (words[1] >> 16) != tag->references)
		return EINVAL;
	references = (const vm_value *)(const void *)registers + words[2];

	/* A script's tag carries the value to be thrown, which is thrown as it is. */
	if (tag->script != 0U) {
		status = vm_throw(realm, references[0]);
		return status;
	}

	/* The prototype of the realm's exceptions, or an object's where it has none. */
	prototype = realm->intrinsics[VM_INTRINSIC_WASM_EXCEPTION_PROTOTYPE];
	if (prototype == NULL)
		prototype = realm->object_prototype;

	/* The exception, its tag and prototype held while it is made. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	prototype_value = vm_value_cell(prototype);
	vm_pin_argument(heap, &tag_value);
	vm_pin_argument(heap, &prototype_value);
	vm_pin_local(heap, &made);
	status = wasm_exception_new(realm, &tag_value, &prototype_value, &made);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* What it carries, now that nothing more is allocated. */
	exception = wasm_exception_of_object(made);
	numbers = wasm_exception_numbers(exception);
	first = words[0] >> 16;
	for (index = 0U; index < exception->numbers; index++)
		numbers[index] = registers[first + index];
	carried = wasm_exception_references(exception);
	for (index = 0U; index < exception->references; index++)
		vm_native_write(heap, &exception->native, &carried[index], references[index]);

	/* Thrown. */
	status = vm_throw(realm, made);
	return vm_pin_return(heap, mark, status);
}

/*
 * THROW_REF: the exception in a reference register, thrown again.  A null is
 * no exception and traps; a null a script threw and the code caught is
 * VM_VALUE_EMPTY in the register, and is thrown as null.  Returns VM_THROWN or
 * an errno value.
 */
static int
host_throw_ref(
	struct vm_realm *realm,
	vm_value value)
{
	int status;

	/* A null trapped. */
	if (value == VM_VALUE_NULL) {
		status = host_trap(realm, VM_RAW_TRAP_RETHROW_NULL);
		return status;
	}

	/* The caught null is the script's again. */
	if (value == VM_VALUE_EMPTY)
		value = VM_VALUE_NULL;

	/* Thrown. */
	status = vm_throw(realm, value);
	return status;
}

/*
 * TAG_TEST: 1 when the exception is of the tag.  A script's tag is that of
 * every value that is not an exception of a tag.
 */
static void
host_tag_test(
	const struct wasm_instance *instance,
	const uint32_t *words,
	uint64_t *registers)
{
	const struct wasm_tag_body *tag;
	const struct wasm_exception *exception;
	vm_value tag_value;
	uint64_t answer;

	/* The exception the value is, if any, and the tag asked about. */
	exception = wasm_exception_of_object(registers[words[1] & 0xFFFFU]);
	tag_value = instance->tag_values[words[2]];
	tag = wasm_tag_of(tag_value);

	/* One cell is one tag, which never moves. */
	answer = 0U;
	if (tag->script != 0U) {
		if (exception == NULL)
			answer = 1U;
	} else if (exception != NULL && exception->tag == tag_value) {
		answer = 1U;
	}

	registers[words[0] >> 16] = answer;
}

/*
 * TAG_TAKE: what an exception of the tag carries, into the registers; a
 * script's tag takes the value itself.  The exception is read before anything
 * is written, for the first reference may land in its register, and nothing
 * allocates.  Returns 0, or EINVAL for what is not of the tag.
 */
static int
host_tag_take(
	const struct wasm_instance *instance,
	const uint32_t *words,
	uint64_t *registers)
{
	const struct wasm_tag_body *tag;
	struct wasm_exception *exception;
	const uint64_t *numbers;
	const vm_value *carried;
	vm_value tag_value;
	vm_value value;
	uint32_t first;
	uint32_t first_reference;
	uint32_t index;

	/* The tag, whose counts the instruction's must be. */
	tag_value = instance->tag_values[words[3]];
	tag = wasm_tag_of(tag_value);
	if (tag == NULL || (words[1] & 0xFFFFU) != tag->numbers || (words[1] >> 16) != tag->references)
		return EINVAL;
	value = registers[words[2] >> 16];
	first_reference = words[2] & 0xFFFFU;

	/* A script's tag carries the value, a caught null as null. */
	if (tag->script != 0U) {
		if (value == VM_VALUE_EMPTY)
			value = VM_VALUE_NULL;
		registers[first_reference] = value;
		return 0;
	}

	/* The exception, which is of the tag. */
	exception = wasm_exception_of_object(value);
	if (exception == NULL || exception->tag != tag_value)
		return EINVAL;

	/* The numbers, then the references. */
	numbers = wasm_exception_numbers(exception);
	first = words[0] >> 16;
	for (index = 0U; index < exception->numbers; index++)
		registers[first + index] = numbers[index];
	carried = wasm_exception_references(exception);
	for (index = 0U; index < exception->references; index++)
		registers[first_reference + index] = carried[index];

	/* Succeeded: the registers hold what it carried. */
	return 0;
}

/*
 * CALL_HOST: the function of the embedder's takes the arguments from the
 * running frame's registers, numbers from 0 and references from raw_numbers,
 * and writes its results to the same places.  A reference result of type
 * funcref is a function of WebAssembly's or null, or a TypeError is thrown.
 */
static int
host_call(
	struct vm_realm *realm,
	struct wasm_instance *instance,
	const struct vm_code *code,
	uint64_t *registers)
{
	struct vm_raw_values values;
	uint32_t results;
	uint32_t index;
	vm_value given;
	int may_be_any;
	int is_function;
	int status;

	/* Only a function of the embedder's has this instruction. */
	if (instance->call == NULL)
		return EINVAL;

	/* The arguments and the results are in the same registers. */
	values.numbers = registers;
	values.references = (vm_value *)(registers + code->raw_numbers);
	status = instance->call(realm, instance->callee, values, values);
	if (status != 0)
		return status;

	/* The references it gave are what their types say. */
	results = (uint32_t)(code->raw_shape >> 48) & 0xFFFFU;
	for (index = 0U; index < results; index++) {
		may_be_any = (instance->any_results[index / 32U] >> (index % 32U)) & 1U;
		if (may_be_any != 0)
			continue;
		given = values.references[index];
		if (given == VM_VALUE_NULL)
			continue;
		is_function = wasm_value_is_function(given);
		if (is_function == 0) {
			status = vm_throw_type_error(realm, "type incompatibility when transforming from/to JS");
			return status;
		}
	}

	/* Succeeded: the results are in the registers. */
	return 0;
}

/*
 * Sets a bit for each reference result of a function of the embedder's that
 * may be any value: those of type externref.  The others are checked to be
 * functions or null after each call.
 */
static void
host_note_results(
	struct wasm_instance *body,
	const struct wasm_function_type *type)
{
	uint32_t index;
	uint32_t reference;
	uint8_t result_type;
	int is_reference;

	/* A bit for each reference result, in the order of the results. */
	reference = 0U;
	for (index = 0U; index < type->results; index++) {
		result_type = type->types[type->parameters + index];
		is_reference = wasm_type_is_reference(result_type);
		if (is_reference == 0)
			continue;
		if (result_type == WASM_TYPE_EXTERNREF)
			body->any_results[reference / 32U] |= (uint32_t)1U << (reference % 32U);
		reference++;
	}
}

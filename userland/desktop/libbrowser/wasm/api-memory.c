/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly.Memory (wasm/api.h): the constructor, grow and buffer, and the
 * reading of counts and limits that a descriptor of a script's gives.
 *
 * The body of a memory (wasm/memory.c) keeps the ArrayBuffer over its block
 * that scripts were given; it is the same object until the memory grows.
 * Scripts cannot transfer it (js_typed_buffer_hold), so that only a growth
 * detaches it.  The buffer is a user of the block of its own, so the bytes
 * stay while either the memory or the buffer lives.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "wasm/store.h"
#include "base/base.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The room of the text of an error with a number or two in it. */
#define API_MEMORY_TEXT_ROOM		160U

/* The bytes of an address type's name that an error quotes. */
#define API_MEMORY_ADDRESS_QUOTED	32U

/* The largest count a script may give: that of an unsigned 32-bit number. */
#define API_MEMORY_COUNT_MOST		4294967295.0

/* What heads the messages of the constructor, of grow and of buffer. */
static const char memory_who[] = "WebAssembly.Memory()";
static const char memory_grow_who[] = "WebAssembly.Memory.grow()";
static const char memory_buffer_who[] = "WebAssembly.Memory.buffer";

static int memory_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int memory_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int memory_grow(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int memory_buffer_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void memory_buffer_done(void *context);
static int memory_address(struct vm_realm *realm, const vm_value *descriptor);
static int memory_address_refused(struct vm_realm *realm, vm_value name);
static int memory_shared(struct vm_realm *realm, const vm_value *descriptor, const struct wasm_limits *limits);
static int memory_create(struct vm_realm *realm, struct wasm_limits limits, vm_value *body);
static int memory_member(struct vm_realm *realm, const vm_value *descriptor, const char *name, vm_value *value);
static int memory_bound(struct vm_realm *realm, const char *who, const char *name, uint32_t given, const char *what, uint32_t bound);

/*
 * Puts Memory, with its prototype's grow and buffer, on the namespace object,
 * a slot the collector knows.  The prototype is the intrinsic made before, so
 * the objects instances export are of this class.  Returns 0, or an errno
 * value.
 */
int
wasm_api_install_memory(
	struct vm_realm *realm,
	const vm_value *space)
{
	struct vm_function *constructor;
	struct vm_object *intrinsic;
	vm_value prototype;
	size_t mark;
	int status;

	/* The prototype of the objects of memories' bodies is made already. */
	intrinsic = realm->intrinsics[VM_INTRINSIC_WASM_MEMORY_PROTOTYPE];
	if (intrinsic == NULL)
		return EINVAL;

	/* Keeps in a slot the prototype while the calls may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);
	prototype = vm_value_cell(intrinsic);

	/* The constructor, on the namespace. */
	status = js_builtin_constructor_on(realm, vm_object_of(*space), "Memory", 1, memory_call, memory_construct,
	    vm_object_of(prototype), &constructor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* grow. */
	status = wasm_api_add_function(realm, &prototype, "grow", 1, memory_grow);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* buffer, an accessor scripts enumerate. */
	status = js_builtin_accessor_flags(realm, vm_object_of(prototype), "buffer", memory_buffer_get, NULL,
	    VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the namespace has Memory. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads a count a script gave, as an unsigned long with its range enforced:
 * converted to a number (which may run a script), rounded towards zero, and
 * from 0 to 4294967295.  who heads the messages and name says which count.
 *
 * Returns 0 with the count, VM_THROWN with a TypeError or what the conversion
 * threw, or an errno value.
 */
int
wasm_api_count(
	struct vm_realm *realm,
	const char *who,
	const char *name,
	vm_value value,
	uint32_t *count)
{
	char text[API_MEMORY_TEXT_ROOM];
	const char *refused;
	double number;
	int is_nan;
	int is_infinite;
	int status;

	/* The number the value stands for. */
	status = vm_to_number(realm, value, &number);
	if (status != 0)
		return status;

	/* What a count cannot be: not a number, negative, or too large. */
	refused = NULL;
	is_nan = isnan(number);
	is_infinite = isinf(number);
	if (is_nan || is_infinite) {
		refused = "must be convertible to a valid number";
	} else {
		number = trunc(number);
		if (number < 0.0)
			refused = "must be non-negative";
		else if (number > API_MEMORY_COUNT_MOST)
			refused = "must be in the unsigned long range";
	}
	if (refused != NULL) {
		snprintf(text, sizeof(text), "%s %s", name, refused);
		status = wasm_api_throw(realm, VM_ERROR_TYPE, who, text);
		return status;
	}

	/* Succeeded: the count. */
	*count = (uint32_t)number;
	return 0;
}

/*
 * Reads initial, which must be given, and maximum, which need not be, of a
 * descriptor, a slot the collector knows: initial at most most_initial, and
 * maximum at most most_maximum and not below initial.  Each is read and
 * converted in that order, which may run a script.  who heads the messages.
 *
 * Returns 0 with limits (maximum WASM_NONE when none was given), VM_THROWN, or
 * an errno value.
 */
int
wasm_api_limits(
	struct vm_realm *realm,
	const char *who,
	const vm_value *descriptor,
	uint32_t most_initial,
	uint32_t most_maximum,
	struct wasm_limits *limits)
{
	vm_value value;
	size_t mark;
	int status;

	/* Keeps in a slot each member while it is converted. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The initial size, which a descriptor must have. */
	status = memory_member(realm, descriptor, "initial", &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (value == VM_VALUE_UNDEFINED) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, who, "Property 'initial' is required");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = wasm_api_count(realm, who, "Property 'initial'", value, &limits->minimum);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (limits->minimum > most_initial) {
		status = memory_bound(realm, who, "Property 'initial'", limits->minimum, "above the upper", most_initial);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The maximum size, which may be left out. */
	limits->maximum = WASM_NONE;
	status = memory_member(realm, descriptor, "maximum", &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (value == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);
	status = wasm_api_count(realm, who, "Property 'maximum'", value, &limits->maximum);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (limits->maximum > most_maximum) {
		status = memory_bound(realm, who, "Property 'maximum'", limits->maximum, "above the upper", most_maximum);
		return vm_pin_return(realm->heap, mark, status);
	}
	if (limits->maximum < limits->minimum) {
		status = memory_bound(realm, who, "Property 'maximum'", limits->maximum, "below the lower", limits->minimum);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: both limits are read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* WebAssembly.Memory() without new, which is a TypeError. */
static int
memory_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(result);

	/* The class is only constructed. */
	status = wasm_api_throw(realm, VM_ERROR_TYPE, memory_who, "WebAssembly.Memory must be invoked with 'new'");

	/* Reports the throw. */
	return status;
}

/* new WebAssembly.Memory(descriptor): a memory of the descriptor's size, and the object that shows it. */
static int
memory_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_limits limits;
	struct vm_object *prototype;
	struct wasm_memory *memory;
	const vm_value *descriptor;
	vm_value new_target;
	vm_value prototype_value;
	vm_value body;
	vm_value made;
	size_t mark;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &body);
	vm_pin_local(realm->heap, &made);
	new_target = realm->new_target;

	/* The descriptor is an object or a function. */
	descriptor = &vm_undefined_slot;
	if (count > 0U)
		descriptor = &args[0];
	is_object = vm_value_is_object(*descriptor);
	if (!is_object) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, memory_who, "Argument 0 must be a memory descriptor");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Its members, read in the order scripts see: address, initial, maximum, shared. */
	status = memory_address(realm, descriptor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_limits(realm, memory_who, descriptor, WASM_MAX_PAGES, WASM_MAX_PAGES, &limits);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = memory_shared(realm, descriptor, &limits);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The prototype of the class constructed, which reading may run a script. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_WASM_MEMORY_PROTOTYPE], &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	prototype_value = vm_value_cell(prototype);

	/* The body of the memory, then the object that shows it. */
	status = memory_create(realm, limits, &body);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_object_new(realm->heap, vm_object_of(prototype_value), &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	memory = wasm_memory_of(body);
	vm_native_tie(realm->heap, &memory->native, &vm_object_of(made)->cell);
	*result = made;

	/* Succeeded: the result is the Memory. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Memory.prototype.grow(delta): grows by delta pages and answers the number of pages before. */
static int
memory_grow(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_memory *memory;
	uint32_t delta;
	uint32_t most;
	uint32_t pages;
	int64_t before;
	size_t mark;
	int status;

	/* Only a Memory grows, before its argument is touched. */
	memory = wasm_memory_of_object(this_value);
	if (memory == NULL) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, memory_grow_who, "Receiver is not a WebAssembly.Memory");
		return status;
	}

	/* Keeps the object while the conversion may run a script. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	status = wasm_api_count(realm, memory_grow_who, "Argument 0", js_argument(args, count, 0), &delta);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The size and the bound are read now: the conversion may have grown the memory. */
	memory = wasm_memory_of_object(this_value);
	pages = memory->block->pages;
	most = WASM_MAX_PAGES;
	if (memory->maximum != WASM_NONE)
		most = memory->maximum;
	if ((uint64_t)pages + (uint64_t)delta > (uint64_t)most) {
		status = wasm_api_throw(realm, VM_ERROR_RANGE, memory_grow_who, "Maximum memory size exceeded");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Grows, which detaches the old buffer; a refusal changes nothing. */
	before = wasm_memory_grow(realm->heap, memory, delta);
	if (before < 0) {
		status = wasm_api_throw(realm, VM_ERROR_RANGE, memory_grow_who, "Unable to grow instance memory");
		return vm_pin_return(realm->heap, mark, status);
	}
	*result = vm_value_int32((int32_t)before);

	/* Succeeded: the pages before. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* get Memory.prototype.buffer: the ArrayBuffer of all the bytes, the same one until the memory grows. */
static int
memory_buffer_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct wasm_memory *memory;
	struct wasm_memory_block *block;
	vm_value made;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a Memory has one. */
	memory = wasm_memory_of_object(this_value);
	if (memory == NULL) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, memory_buffer_who, "Receiver is not a WebAssembly.Memory");
		return status;
	}

	/* The buffer made since the last growth. */
	if (memory->buffer != VM_VALUE_EMPTY) {
		*result = vm_value_newest(memory->buffer);
		return 0;
	}

	/* A new one over the block, which it uses on its own: making it may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &made);
	block = memory->block;
	wasm_memory_block_keep(block);
	status = js_typed_buffer_lend(realm, block->raw.bytes, (size_t)block->raw.size, memory_buffer_done, block, &made);
	if (status != 0) {
		wasm_memory_block_release(block);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Scripts cannot take it away, and the body keeps it for the next read. */
	js_typed_buffer_hold(made);
	memory = wasm_memory_of_object(this_value);
	vm_native_write(realm->heap, &memory->native, &memory->buffer, made);
	*result = made;

	/* Succeeded: the buffer. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives up the use a dead ArrayBuffer had of its block; it may run inside a collection, and takes no heap. */
static void
memory_buffer_done(
	void *context)
{
	wasm_memory_block_release(context);
}

/* Reads address of a descriptor: undefined or "i32", for a memory of 64-bit addresses is not supported. */
static int
memory_address(
	struct vm_realm *realm,
	const vm_value *descriptor)
{
	const struct vm_string *string;
	vm_value value;
	vm_value name;
	size_t mark;
	int is_i32;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &name);

	/* The member, which may be left out. */
	status = memory_member(realm, descriptor, "address", &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (value == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, 0);

	/* Its name as a string, which must be i32. */
	status = vm_value_to_string(realm, value, &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	string = (const struct vm_string *)(const void *)vm_value_as_cell(name);
	is_i32 = vm_string_equal_ascii(string, "i32");
	if (!is_i32) {
		status = memory_address_refused(realm, name);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the address type is the one there is. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Throws the TypeError of an address type that is not supported, quoting the start of its name; VM_THROWN or an errno value. */
static int
memory_address_refused(
	struct vm_realm *realm,
	vm_value name)
{
	const struct vm_string *string;
	struct wb_buffer bytes;
	char quoted[API_MEMORY_ADDRESS_QUOTED + 1U];
	char text[API_MEMORY_TEXT_ROOM];
	size_t length;
	size_t index;
	int status;

	/* The bytes of the name. */
	wb_buffer_init(&bytes);
	string = (const struct vm_string *)(const void *)vm_value_as_cell(name);
	status = vm_string_to_utf8(string, &bytes);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return status;
	}

	/* Its first bytes, each that is not ASCII shown as a question mark so that no character is cut. */
	length = bytes.length;
	if (length > API_MEMORY_ADDRESS_QUOTED)
		length = API_MEMORY_ADDRESS_QUOTED;
	for (index = 0U; index < length; index++) {
		quoted[index] = (char)bytes.data[index];
		if (bytes.data[index] >= 0x80U)
			quoted[index] = '?';
	}
	quoted[length] = '\0';
	wb_buffer_release(&bytes);

	/* The error. */
	snprintf(text, sizeof(text), "Unknown address type '%s'; pass 'i32'", quoted);
	status = wasm_api_throw(realm, VM_ERROR_TYPE, memory_who, text);

	/* Reports the throw. */
	return status;
}

/* Reads shared of a descriptor, which is refused when true: there are no shared memories. */
static int
memory_shared(
	struct vm_realm *realm,
	const vm_value *descriptor,
	const struct wasm_limits *limits)
{
	vm_value value;
	size_t mark;
	int shared;
	int status;

	/* Keeps in a slot the member. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	status = memory_member(realm, descriptor, "shared", &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	shared = vm_to_boolean(value);
	if (!shared)
		return vm_pin_return(realm->heap, mark, 0);

	/* A shared memory needs a maximum; with one it is still not supported. */
	if (limits->maximum == WASM_NONE) {
		status = wasm_api_throw(realm, VM_ERROR_TYPE, memory_who, "If shared is true, maximum property should be defined.");
		return vm_pin_return(realm->heap, mark, status);
	}
	status = wasm_api_throw(realm, VM_ERROR_TYPE, memory_who, "shared memories are not supported");

	/* Reports the throw. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Makes the body of a memory into body, a pinned slot, collecting once and
 * trying again when there is no room for it: 0, VM_THROWN with a RangeError,
 * or an errno value.
 */
static int
memory_create(
	struct vm_realm *realm,
	struct wasm_limits limits,
	vm_value *body)
{
	int status;

	/* A memory that starts larger than one can be is refused without collecting. */
	status = ENOMEM;
	if (limits.minimum <= WASM_MEMORY_MAX_PAGES) {
		status = wasm_memory_new(realm->heap, limits, body);
		if (status == ENOMEM) {
			/* Dead memories give back their addresses, then it is tried once more. */
			vm_heap_collect(realm->heap);
			status = wasm_memory_new(realm->heap, limits, body);
		}
	}
	if (status == ENOMEM) {
		status = wasm_api_throw(realm, VM_ERROR_RANGE, memory_who, "could not allocate memory");
		return status;
	}
	if (status != 0)
		return status;

	/* Succeeded: the body is made. */
	return 0;
}

/* Reads a member of a descriptor, a slot, into value, a pinned slot. */
static int
memory_member(
	struct vm_realm *realm,
	const vm_value *descriptor,
	const char *name,
	vm_value *value)
{
	vm_key key;
	int status;

	/* The key is an atom, which the collector never takes. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;

	/* The member, which a getter may answer. */
	status = vm_get(realm, *descriptor, key, value);

	/* Reports the reading. */
	return status;
}

/* Throws the RangeError of a size outside its bounds. */
static int
memory_bound(
	struct vm_realm *realm,
	const char *who,
	const char *name,
	uint32_t given,
	const char *what,
	uint32_t bound)
{
	char text[API_MEMORY_TEXT_ROOM];
	int status;

	/* The size, and the bound it is past. */
	snprintf(text, sizeof(text), "%s: value %u is %s bound %u", name, (unsigned)given, what, (unsigned)bound);
	status = wasm_api_throw(realm, VM_ERROR_RANGE, who, text);

	/* Reports the throw. */
	return status;
}

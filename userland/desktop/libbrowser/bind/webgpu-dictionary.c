/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The conversion of a script's value by a table (bind/webgpu-dictionary.h).
 *
 * Every conversion that calls the page's code (a getter, valueOf, toString,
 * an iterator or a Proxy's trap) holds what it still needs in pinned slots,
 * and writes only into the caller's struct and into the reading's arena,
 * neither of which the page reaches.  A struct being read is zeroed first,
 * so a reading that fails leaves no pointer the reading does not own.
 */

#include "bind/webgpu-dictionary.h"

#include "vm/core.h"
#include "vm/gc.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The elements a sequence has room for when it is first grown. */
#define GPU_SEQUENCE_FIRST	8U

/* The room of a TypeError's text. */
#define GPU_MESSAGE_MAX		256

/* The largest whole number a double holds exactly, the most a u64 takes (2^53 - 1). */
#define GPU_SAFE_INTEGER	9007199254740991.0

/* The least magnitude a float rounds to infinity from: 2^128 - 2^103, halfway between the largest float and 2^128. */
#define GPU_FLOAT_OVERFLOW	340282356779733661637539395458142568448.0

static int gpu_read_dictionary(struct gpu_reading *reading, const struct gpu_dictionary *dictionary, vm_value value, unsigned char *place);
static int gpu_read_members(struct gpu_reading *reading, const struct gpu_dictionary *dictionary, vm_value value, unsigned char *place);
static int gpu_read_member(struct gpu_reading *reading, const struct gpu_member *member, vm_value value, unsigned char *base);
static int gpu_read_element(struct gpu_reading *reading, const struct gpu_member *element, vm_value value, unsigned char *place);
static int gpu_read_sequence(struct gpu_reading *reading, const struct gpu_member *element, vm_value value, struct gpu_sequence *sequence);
static int gpu_read_record(struct gpu_reading *reading, const struct gpu_member *element, vm_value value, struct gpu_sequence *record);
static int gpu_read_entry(struct gpu_reading *reading, const struct gpu_member *element, vm_value value, vm_value key, struct gpu_entry *entry);
static int gpu_convert(struct gpu_reading *reading, const struct gpu_member *member, vm_value value, unsigned char *slot);
static int gpu_convert_number(struct gpu_reading *reading, vm_value value, double *number);
static int gpu_convert_whole(struct gpu_reading *reading, vm_value value, double least, double most, double *whole);
static int gpu_convert_float(struct gpu_reading *reading, vm_value value, float *real);
static int gpu_convert_enum(struct gpu_reading *reading, const struct gpu_name *names, vm_value value, uint32_t *named);
static int gpu_convert_text(struct gpu_reading *reading, vm_value value, struct gpu_text *text);
static int gpu_grow(struct gpu_reading *reading, unsigned char **items, uint32_t count, uint32_t *room, size_t size);
static void gpu_default(const struct gpu_member *member, unsigned char *slot);
static void gpu_defaults(const struct gpu_dictionary *dictionary, unsigned char *place);
static size_t gpu_element_size(const struct gpu_member *element);
static void gpu_reading_visit(struct vm_visitor *visitor, void *context);

/*
 * Begins a reading for a function of the script's API.
 */
void
gpu_reading_begin(
	struct gpu_reading *reading,
	struct vm_realm *realm,
	const char *function)
{
	/* Nothing is allocated or kept yet, and no member is being read. */
	memset(reading, 0, sizeof(*reading));
	reading->realm = realm;
	reading->function = function;
	wb_arena_init(&reading->memory, 0U);
	wb_vector_init(&reading->kept, sizeof(vm_value));
}

/*
 * Reads a value as a dictionary into a struct of its table.
 */
int
gpu_reading_dictionary(
	struct gpu_reading *reading,
	const struct gpu_dictionary *dictionary,
	vm_value value,
	void *place)
{
	const char *outer_dictionary;
	const char *outer_member;
	int is_object;
	int status;

	/* A dictionary is made of an object, undefined or null. */
	is_object = vm_value_is_object(value);
	if (!is_object && value != VM_VALUE_UNDEFINED && value != VM_VALUE_NULL) {
		outer_dictionary = reading->dictionary;
		outer_member = reading->member;
		reading->dictionary = dictionary->name;
		reading->member = NULL;
		status = gpu_reading_refuse(reading, "is not an object");
		reading->dictionary = outer_dictionary;
		reading->member = outer_member;
		return status;
	}

	/* Every member of the table, in its order. */
	status = gpu_read_dictionary(reading, dictionary, value, place);
	if (status != 0)
		return status;

	/* Succeeded: the struct holds the dictionary. */
	return 0;
}

/*
 * Reads one value, as an argument of a native, by a row.
 */
int
gpu_reading_value(
	struct gpu_reading *reading,
	const struct gpu_member *member,
	vm_value value,
	void *place)
{
	const char *outer_dictionary;
	const char *outer_member;
	int status;

	/* The messages name the row alone, outside any dictionary. */
	outer_dictionary = reading->dictionary;
	outer_member = reading->member;
	reading->dictionary = NULL;
	reading->member = member->name;

	/* The value as a member of the row would be read. */
	status = gpu_read_member(reading, member, value, place);
	reading->dictionary = outer_dictionary;
	reading->member = outer_member;
	if (status != 0)
		return status;

	/* Succeeded: the place holds the value. */
	return 0;
}

/*
 * Gives zeroed memory that is freed with the reading.
 */
void *
gpu_reading_memory(
	struct gpu_reading *reading,
	size_t size)
{
	void *memory;

	/* A piece of the reading's arena. */
	memory = wb_arena_zalloc(&reading->memory, size);

	/* Succeeded, or NULL without memory. */
	return memory;
}

/*
 * Keeps a value alive until the reading ends and gives its number.
 */
int
gpu_reading_keep(
	struct gpu_reading *reading,
	vm_value value,
	uint32_t *number)
{
	int error;

	/* The first kept value makes the list a root of the heap. */
	if (!reading->rooted) {
		error = vm_root_add(reading->realm->heap, gpu_reading_visit, reading, 0U);
		if (error != 0)
			return error;
		reading->rooted = 1;
	}

	/* A number past what a uint32_t holds is not given. */
	if (reading->kept.count >= UINT32_MAX - 1U)
		return ENOMEM;

	/* The value joins the list, which the collector reads anew each time. */
	error = wb_vector_push(&reading->kept, &value);
	if (error != 0)
		return error;

	/* Succeeded: the numbers count from 1, so 0 in a zeroed place names nothing. */
	*number = (uint32_t)reading->kept.count;
	return 0;
}

/*
 * Reports a kept value by its number.
 */
vm_value
gpu_reading_kept(
	const struct gpu_reading *reading,
	uint32_t number)
{
	const vm_value *kept;

	/* A number nothing was given, 0 among them. */
	if (number == 0U || (size_t)number > reading->kept.count)
		return VM_VALUE_UNDEFINED;

	/* Succeeded: the value, as the collector last left it. */
	kept = wb_vector_at(&reading->kept, number - 1U);
	return *kept;
}

/*
 * Throws the TypeError of a refused value.
 */
int
gpu_reading_refuse(
	struct gpu_reading *reading,
	const char *problem)
{
	char text[GPU_MESSAGE_MAX];
	int status;

	/* The function, the dictionary and member being read, and what is wrong. */
	if (reading->dictionary != NULL && reading->member != NULL) {
		snprintf(text, sizeof(text), "%s: %s.%s %s.", reading->function, reading->dictionary, reading->member, problem);
	} else if (reading->dictionary != NULL) {
		snprintf(text, sizeof(text), "%s: %s %s.", reading->function, reading->dictionary, problem);
	} else if (reading->member != NULL) {
		snprintf(text, sizeof(text), "%s: %s %s.", reading->function, reading->member, problem);
	} else {
		snprintf(text, sizeof(text), "%s: the value %s.", reading->function, problem);
	}

	/* The TypeError is thrown in the reading's realm. */
	status = vm_throw_type_error(reading->realm, text);
	return status;
}

/*
 * Frees what the reading allocated and lets go of what it kept.
 */
void
gpu_reading_end(
	struct gpu_reading *reading)
{
	/* The kept values are the heap's alone again. */
	if (reading->rooted) {
		vm_root_remove(reading->realm->heap, gpu_reading_visit, reading);
		reading->rooted = 0;
	}

	/* The list and every copy that was read. */
	wb_vector_release(&reading->kept);
	wb_arena_release(&reading->memory);
}

/* Reads an object, undefined or null as a dictionary into its zeroed struct; the messages name it meanwhile. */
static int
gpu_read_dictionary(
	struct gpu_reading *reading,
	const struct gpu_dictionary *dictionary,
	vm_value value,
	unsigned char *place)
{
	const char *outer_dictionary;
	const char *outer_member;
	size_t mark;
	int status;

	/* Keeps the object in a slot over every getter of its members. */
	mark = vm_pin_enter(reading->realm->heap);
	vm_pin_argument(reading->realm->heap, &value);

	/* The struct holds nothing but what is read from here on. */
	memset(place, 0, dictionary->size);
	outer_dictionary = reading->dictionary;
	outer_member = reading->member;
	reading->dictionary = dictionary->name;

	/* The members of the table and of the one it inherits from. */
	status = gpu_read_members(reading, dictionary, value, place);
	reading->dictionary = outer_dictionary;
	reading->member = outer_member;
	if (status != 0)
		return vm_pin_return(reading->realm->heap, mark, status);

	/* Succeeded: every member is read. */
	return vm_pin_return(reading->realm->heap, mark, 0);
}

/* Reads the members of a table from a value the caller holds, those of the inherited dictionary first. */
static int
gpu_read_members(
	struct gpu_reading *reading,
	const struct gpu_dictionary *dictionary,
	vm_value value,
	unsigned char *place)
{
	const struct gpu_member *member;
	vm_value object;
	vm_value got;
	vm_value key;
	size_t index;
	size_t mark;
	int is_object;
	int order;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(reading->realm->heap);
	vm_pin_local(reading->realm->heap, &object);
	vm_pin_local(reading->realm->heap, &got);
	object = value;

	/* The inherited dictionary's members come before its own. */
	if (dictionary->inherited != NULL) {
		status = gpu_read_members(reading, dictionary->inherited, object, place);
		if (status != 0)
			return vm_pin_return(reading->realm->heap, mark, status);
	}

	/* Each member is read from the object, if there is one. */
	is_object = vm_value_is_object(object);

	/* Each member in the table's order: read from the object, converted and placed. */
	status = 0;
	for (index = 0U; dictionary->members[index].name != NULL; index++) {
		member = &dictionary->members[index];

		/* A table is written in the order WebIDL reads it: by the code units of the names. */
		if (index > 0U) {
			order = strcmp(dictionary->members[index - 1U].name, member->name);
			assert(order < 0);
			(void)order;
		}

		/* The member's value, undefined where there is no object to read. */
		reading->member = member->name;
		got = VM_VALUE_UNDEFINED;
		if (is_object) {
			key = vm_key_from_ascii(reading->realm->heap, member->name);
			if (key == VM_VALUE_EMPTY) {
				status = ENOMEM;
				break;
			}
			status = vm_get(reading->realm, object, key, &got);
			if (status != 0)
				break;
		}

		/* Converted into its place before the next member is read. */
		status = gpu_read_member(reading, member, got, place);
		if (status != 0)
			break;
	}
	if (status != 0)
		return vm_pin_return(reading->realm->heap, mark, status);

	/* Succeeded: the members are read. */
	return vm_pin_return(reading->realm->heap, mark, 0);
}

/* Places one member or argument: its default when it is left out, else its conversion. */
static int
gpu_read_member(
	struct gpu_reading *reading,
	const struct gpu_member *member,
	vm_value value,
	unsigned char *base)
{
	unsigned char *slot;
	int left_out;
	int status;

	/* Undefined leaves a member out, and so does null where the row takes it for nothing. */
	left_out = 0;
	if (value == VM_VALUE_UNDEFINED) {
		left_out = 1;
	} else if (value == VM_VALUE_NULL && member->nullable) {
		left_out = 1;
	}

	/* A left out member holds its default; a required one has none. */
	slot = base + member->place;
	if (left_out) {
		if (member->required) {
			status = gpu_reading_refuse(reading, "is required");
			return status;
		}
		gpu_default(member, slot);
		return 0;
	}

	/* The value as the row's type. */
	status = gpu_convert(reading, member, value, slot);
	if (status != 0)
		return status;

	/* The page gave the member; said after the conversion, which zeroes a dictionary's struct. */
	if (member->present != 0U)
		base[member->present] = 1;

	/* Succeeded: the place holds the value. */
	return 0;
}

/* Places one element of a sequence or value of a record into its zeroed memory. */
static int
gpu_read_element(
	struct gpu_reading *reading,
	const struct gpu_member *element,
	vm_value value,
	unsigned char *place)
{
	int none;
	int status;

	/* Null and undefined of a nullable element are no element; of another row they convert as they are. */
	none = 0;
	if (value == VM_VALUE_UNDEFINED) {
		none = 1;
	} else if (value == VM_VALUE_NULL) {
		none = 1;
	}
	if (none && element->nullable) {
		gpu_default(element, place + element->place);
		return 0;
	}

	/* The value as the row's type. */
	status = gpu_convert(reading, element, value, place + element->place);
	if (status != 0)
		return status;

	/* The element is one the page gave; said after the conversion, which zeroes a dictionary's struct. */
	if (element->present != 0U)
		place[element->present] = 1;

	/* Succeeded: the element is read. */
	return 0;
}

/* Copies what an object's iterator gives, each element converted as it comes. */
static int
gpu_read_sequence(
	struct gpu_reading *reading,
	const struct gpu_member *element,
	vm_value value,
	struct gpu_sequence *sequence)
{
	struct vm_realm *realm;
	unsigned char *items;
	vm_value method;
	vm_value iterator;
	vm_value item;
	size_t size;
	uint32_t count;
	uint32_t room;
	size_t mark;
	int is_object;
	int done;
	int status;

	/* A sequence is made of an object alone, though a string could be iterated. */
	realm = reading->realm;
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = gpu_reading_refuse(reading, "is not an object");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &method);
	vm_pin_local(realm->heap, &iterator);
	vm_pin_local(realm->heap, &item);

	/* The object's iterator method, read once. */
	status = vm_get_method(realm, value, vm_symbol_key(realm, VM_SYMBOL_ITERATOR), &method);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (method == VM_VALUE_UNDEFINED) {
		status = gpu_reading_refuse(reading, "is not iterable");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The iterator it makes. */
	status = vm_iter_start_method(realm, value, method, &iterator);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/*
	 * Each element in turn, into memory that grows as they come.  As WebIDL
	 * has it, an element that does not convert throws without closing the
	 * iteration.
	 */
	size = gpu_element_size(element);
	items = NULL;
	count = 0U;
	room = 0U;
	for (;;) {
		item = VM_VALUE_UNDEFINED;
		status = vm_iter_next(realm, iterator, &item, &done);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (done)
			break;

		/* A sequence that does not end stops at the most a page may give, and its iteration is closed. */
		if (count >= GPU_SEQUENCE_MOST) {
			status = gpu_reading_refuse(reading, "has more than 65536 elements");
			(void)vm_iter_close(realm, iterator, 1);
			return vm_pin_return(realm->heap, mark, status);
		}

		/* Room for the element, then its conversion. */
		status = gpu_grow(reading, &items, count, &room, size);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = gpu_read_element(reading, element, item, items + (size_t)count * size);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		count++;
	}

	/* The elements the reading holds. */
	sequence->items = items;
	sequence->count = count;

	/* Succeeded: every element is read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Copies the own enumerable keys of an object, with their values converted, in the order of [[OwnPropertyKeys]]. */
static int
gpu_read_record(
	struct gpu_reading *reading,
	const struct gpu_member *element,
	vm_value value,
	struct gpu_sequence *record)
{
	struct vm_realm *realm;
	struct wb_vector keys;
	struct gpu_entry *entry;
	unsigned char *items;
	vm_value key;
	uint32_t attributes;
	uint32_t count;
	uint32_t room;
	size_t index;
	size_t mark;
	int is_object;
	int is_string;
	int is_index;
	int found;
	int status;

	/* A record is made of an object alone. */
	realm = reading->realm;
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = gpu_reading_refuse(reading, "is not an object");
		return status;
	}

	/* Keeps the object and its keys in slots over every trap and getter. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	wb_vector_init(&keys, sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &keys);

	/* Every own key, strings, indices and symbols. */
	status = vm_own_property_keys(realm, vm_object_of(value), &keys);

	/* Each enumerable key, looked at again as it is reached. */
	items = NULL;
	count = 0U;
	room = 0U;
	for (index = 0U; status == 0 && index < keys.count; index++) {
		key = *(const vm_value *)wb_vector_at(&keys, index);

		/* A key that is gone, or is not enumerable, gives no entry. */
		status = vm_get_own_attributes(realm, vm_object_of(value), key, &attributes, &found);
		if (status != 0)
			break;
		if (!found || (attributes & VM_PROPERTY_ENUMERABLE) == 0U)
			continue;

		/* A symbol is no string: WebIDL refuses it as a key. */
		is_string = vm_value_is_string(key);
		is_index = vm_value_is_int32(key);
		if (!is_string && !is_index) {
			status = gpu_reading_refuse(reading, "has a symbol key");
			break;
		}

		/* A record holds no more entries than a sequence. */
		if (count >= GPU_SEQUENCE_MOST) {
			status = gpu_reading_refuse(reading, "has more than 65536 entries");
			break;
		}

		/* Room for one more, then the key and its value. */
		status = gpu_grow(reading, &items, count, &room, sizeof(struct gpu_entry));
		if (status != 0)
			break;
		entry = (struct gpu_entry *)(void *)items + count;
		status = gpu_read_entry(reading, element, value, key, entry);
		if (status == 0)
			count++;
	}

	/* The keys are needed no more; their pin goes before their memory does. */
	vm_pin_leave(realm->heap, mark);
	wb_vector_release(&keys);
	if (status != 0)
		return status;

	/* The entries the reading holds. */
	record->items = items;
	record->count = count;

	/* Succeeded: every entry is read. */
	return 0;
}

/* Reads one entry of a record, the caller holding the object and the key: the key's text, then the value. */
static int
gpu_read_entry(
	struct gpu_reading *reading,
	const struct gpu_member *element,
	vm_value value,
	vm_value key,
	struct gpu_entry *entry)
{
	struct vm_realm *realm;
	vm_value got;
	unsigned char *memory;
	size_t size;
	size_t mark;
	int none;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	realm = reading->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);
	vm_pin_local(realm->heap, &got);

	/* The key as text, an index as its numeral, whose string is a new cell. */
	status = gpu_convert_text(reading, key, &entry->key);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The value of the key, by a getter or a trap. */
	status = vm_get(realm, value, key, &got);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A nullable value that is null or undefined is an entry without one. */
	none = 0;
	if (got == VM_VALUE_UNDEFINED) {
		none = 1;
	} else if (got == VM_VALUE_NULL) {
		none = 1;
	}
	if (none && element->nullable)
		return vm_pin_return(realm->heap, mark, 0);

	/* The value's memory, of the element's size. */
	size = gpu_element_size(element);
	memory = gpu_reading_memory(reading, size);
	if (memory == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The value converted as an element is. */
	status = gpu_read_element(reading, element, got, memory);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the entry has its key and value. */
	entry->value = memory;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Converts a value that is not left out to a row's type, into its zeroed slot. */
static int
gpu_convert(
	struct gpu_reading *reading,
	const struct gpu_member *member,
	vm_value value,
	unsigned char *slot)
{
	double whole;
	size_t mark;
	int truth;
	int is_object;
	int status;

	/* Keeps the value in a slot while it is converted. */
	mark = vm_pin_enter(reading->realm->heap);
	vm_pin_argument(reading->realm->heap, &value);

	/* Each type has its conversion. */
	status = 0;
	switch (member->type) {
	case GPU_MEMBER_BOOLEAN:
		/* ToBoolean never throws. */
		truth = vm_to_boolean(value);
		*(uint8_t *)slot = (uint8_t)truth;
		break;
	case GPU_MEMBER_U32:
		status = gpu_convert_whole(reading, value, 0.0, 4294967295.0, &whole);
		if (status == 0)
			*(uint32_t *)(void *)slot = (uint32_t)whole;
		break;
	case GPU_MEMBER_I32:
		status = gpu_convert_whole(reading, value, -2147483648.0, 2147483647.0, &whole);
		if (status == 0)
			*(int32_t *)(void *)slot = (int32_t)whole;
		break;
	case GPU_MEMBER_U64:
		status = gpu_convert_whole(reading, value, 0.0, GPU_SAFE_INTEGER, &whole);
		if (status == 0)
			*(uint64_t *)(void *)slot = (uint64_t)whole;
		break;
	case GPU_MEMBER_FLOAT:
		status = gpu_convert_float(reading, value, (float *)(void *)slot);
		break;
	case GPU_MEMBER_DOUBLE:
		status = gpu_convert_number(reading, value, (double *)(void *)slot);
		break;
	case GPU_MEMBER_ENUM:
		status = gpu_convert_enum(reading, member->names, value, (uint32_t *)(void *)slot);
		break;
	case GPU_MEMBER_TEXT:
		status = gpu_convert_text(reading, value, (struct gpu_text *)(void *)slot);
		break;
	case GPU_MEMBER_DICTIONARY:
		/* The message of a value that is no dictionary names the member that holds it. */
		is_object = vm_value_is_object(value);
		if (!is_object && value != VM_VALUE_UNDEFINED && value != VM_VALUE_NULL) {
			status = gpu_reading_refuse(reading, "is not an object");
			break;
		}
		status = gpu_read_dictionary(reading, member->inner, value, slot);
		break;
	case GPU_MEMBER_SEQUENCE:
		status = gpu_read_sequence(reading, member->element, value, (struct gpu_sequence *)(void *)slot);
		break;
	case GPU_MEMBER_RECORD:
		status = gpu_read_record(reading, member->element, value, (struct gpu_sequence *)(void *)slot);
		break;
	case GPU_MEMBER_CUSTOM:
		status = member->custom(reading, value, slot);
		break;
	default:
		/* A table names no other type. */
		status = EINVAL;
		break;
	}
	if (status != 0)
		return vm_pin_return(reading->realm->heap, mark, status);

	/* Succeeded: the slot holds the value. */
	return vm_pin_return(reading->realm->heap, mark, 0);
}

/* Converts a value to a finite double. */
static int
gpu_convert_number(
	struct gpu_reading *reading,
	vm_value value,
	double *number)
{
	double converted;
	int finite;
	int status;

	/* ToNumber, which calls the page's valueOf. */
	status = vm_to_number(reading->realm, value, &converted);
	if (status != 0)
		return status;

	/* NaN and the infinities are refused. */
	finite = isfinite(converted);
	if (!finite) {
		status = gpu_reading_refuse(reading, "is not a finite number");
		return status;
	}

	/* Succeeded: the finite number. */
	*number = converted;
	return 0;
}

/* Converts a value to a whole number of [EnforceRange]: truncated toward zero, and refused outside least to most. */
static int
gpu_convert_whole(
	struct gpu_reading *reading,
	vm_value value,
	double least,
	double most,
	double *whole)
{
	double number;
	int status;

	/* A finite number first. */
	status = gpu_convert_number(reading, value, &number);
	if (status != 0)
		return status;

	/* The fraction is dropped toward zero, so -0.5 is 0. */
	number = trunc(number);

	/* A number outside the type is not wrapped into it. */
	if (number < least || number > most) {
		status = gpu_reading_refuse(reading, "is out of range");
		return status;
	}

	/* Succeeded: the whole number. */
	*whole = number;
	return 0;
}

/* Converts a value to a float: finite, and finite still once rounded. */
static int
gpu_convert_float(
	struct gpu_reading *reading,
	vm_value value,
	float *real)
{
	double number;
	double magnitude;
	int status;

	/* A finite number first. */
	status = gpu_convert_number(reading, value, &number);
	if (status != 0)
		return status;

	/* One that rounds to an infinity is refused. */
	magnitude = fabs(number);
	if (magnitude >= GPU_FLOAT_OVERFLOW) {
		status = gpu_reading_refuse(reading, "is out of the range of a float");
		return status;
	}

	/* Succeeded: the nearest float. */
	*real = (float)number;
	return 0;
}

/* Converts a value to the number of the enumeration's name it spells. */
static int
gpu_convert_enum(
	struct gpu_reading *reading,
	const struct gpu_name *names,
	vm_value value,
	uint32_t *named)
{
	struct vm_string *string;
	size_t index;
	int equal;
	int status;

	/* ToString, after which the string is used before anything else is made. */
	status = vm_to_string(reading->realm, value, &string);
	if (status != 0)
		return status;

	/* The names are compared exactly, case and all. */
	for (index = 0U; names[index].name != NULL; index++) {
		equal = vm_string_equal_ascii(string, names[index].name);
		if (equal) {
			*named = names[index].value;
			return 0;
		}
	}

	/* A text no name spells. */
	status = gpu_reading_refuse(reading, "is not one of its values");
	return status;
}

/* Copies a value's text as UTF-8, each lone surrogate as U+FFFD, into the reading's memory. */
static int
gpu_convert_text(
	struct gpu_reading *reading,
	vm_value value,
	struct gpu_text *text)
{
	struct vm_string *string;
	struct wb_buffer bytes;
	char *copy;
	int status;

	/* ToString, after which the string is encoded before anything else is made. */
	status = vm_to_string(reading->realm, value, &string);
	if (status != 0)
		return status;

	/* The encoding, which keeps a NUL inside the text. */
	wb_buffer_init(&bytes);
	status = vm_string_to_utf8(string, &bytes);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return status;
	}

	/* The copy, with a NUL past its length. */
	copy = gpu_reading_memory(reading, bytes.length + 1U);
	if (copy == NULL) {
		wb_buffer_release(&bytes);
		return ENOMEM;
	}
	if (bytes.length != 0U)
		memcpy(copy, bytes.data, bytes.length);
	text->bytes = copy;
	text->length = bytes.length;
	wb_buffer_release(&bytes);

	/* Succeeded: the reading holds the text. */
	return 0;
}

/* Makes room for one more item: twice the room, the items copied; the old memory stays until the reading ends. */
static int
gpu_grow(
	struct gpu_reading *reading,
	unsigned char **items,
	uint32_t count,
	uint32_t *room,
	size_t size)
{
	unsigned char *grown;
	uint32_t wanted;

	/* There is room already. */
	if (count < *room)
		return 0;

	/* Twice as much, up to the most a sequence holds. */
	wanted = *room * 2U;
	if (wanted == 0U)
		wanted = GPU_SEQUENCE_FIRST;
	if (wanted > GPU_SEQUENCE_MOST)
		wanted = GPU_SEQUENCE_MOST;

	/* A size whose product leaves a size_t is refused as memory there is none of. */
	if (size != 0U && wanted > SIZE_MAX / size)
		return ENOMEM;

	/* The new memory with the items in it. */
	grown = gpu_reading_memory(reading, (size_t)wanted * size);
	if (grown == NULL)
		return ENOMEM;
	if (count != 0U)
		memcpy(grown, *items, (size_t)count * size);
	*items = grown;
	*room = wanted;

	/* Succeeded: the next item has its place. */
	return 0;
}

/* Writes a row's value when it is left out; the slot is zero already, which is the default of text and lists. */
static void
gpu_default(
	const struct gpu_member *member,
	unsigned char *slot)
{
	/* The default of the types that have one of their own. */
	switch (member->type) {
	case GPU_MEMBER_BOOLEAN:
		*(uint8_t *)slot = (uint8_t)member->otherwise;
		break;
	case GPU_MEMBER_U32:
	case GPU_MEMBER_ENUM:
		*(uint32_t *)(void *)slot = (uint32_t)member->otherwise;
		break;
	case GPU_MEMBER_I32:
		*(int32_t *)(void *)slot = (int32_t)member->otherwise;
		break;
	case GPU_MEMBER_U64:
		*(uint64_t *)(void *)slot = member->otherwise;
		break;
	case GPU_MEMBER_FLOAT:
		*(float *)(void *)slot = (float)member->otherwise;
		break;
	case GPU_MEMBER_DOUBLE:
		*(double *)(void *)slot = (double)member->otherwise;
		break;
	case GPU_MEMBER_DICTIONARY:
		/* The nested dictionary's own defaults, for a member that says "= {}". */
		gpu_defaults(member->inner, slot);
		break;
	default:
		/* Text, a list and a custom value stay empty. */
		break;
	}
}

/* Writes the defaults of every member of a dictionary into its zeroed struct. */
static void
gpu_defaults(
	const struct gpu_dictionary *dictionary,
	unsigned char *place)
{
	size_t index;

	/* The inherited dictionary's defaults first. */
	if (dictionary->inherited != NULL)
		gpu_defaults(dictionary->inherited, place);

	/* Each member's own. */
	for (index = 0U; dictionary->members[index].name != NULL; index++)
		gpu_default(&dictionary->members[index], place + dictionary->members[index].place);
}

/* Reports the bytes one element of a row takes. */
static size_t
gpu_element_size(
	const struct gpu_member *element)
{
	/* The size of what the row's type writes. */
	switch (element->type) {
	case GPU_MEMBER_BOOLEAN:
		return sizeof(uint8_t);
	case GPU_MEMBER_U32:
	case GPU_MEMBER_I32:
	case GPU_MEMBER_ENUM:
		return sizeof(uint32_t);
	case GPU_MEMBER_U64:
		return sizeof(uint64_t);
	case GPU_MEMBER_FLOAT:
		return sizeof(float);
	case GPU_MEMBER_DOUBLE:
		return sizeof(double);
	case GPU_MEMBER_TEXT:
		return sizeof(struct gpu_text);
	case GPU_MEMBER_DICTIONARY:
		return element->inner->size;
	case GPU_MEMBER_SEQUENCE:
	case GPU_MEMBER_RECORD:
		return sizeof(struct gpu_sequence);
	case GPU_MEMBER_CUSTOM:
	default:
		break;
	}

	/* A custom element says its size by inner, and is a pointer without it. */
	if (element->inner != NULL)
		return element->inner->size;
	return sizeof(void *);
}

/* Visits the kept values of a reading, a root while it keeps any. */
static void
gpu_reading_visit(
	struct vm_visitor *visitor,
	void *context)
{
	struct gpu_reading *reading;

	/* The list is read anew: a push may have moved it. */
	reading = context;
	vm_visit_values(visitor, reading->kept.items, reading->kept.count);
}

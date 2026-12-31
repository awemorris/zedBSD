/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * WebAssembly.Tag and WebAssembly.JSTag (wasm/api.h), and the reading of an
 * array-like object's length that Exception shares with Tag.
 *
 * The object of a tag shows a tag's body (wasm/tag.c), which tells
 * exceptions apart: two tags of one list of types are two tags.  JSTag is one
 * tag of a realm, of one externref, that whatever a script throws is an
 * exception of.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "wasm/store.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>

/* What heads the messages of the constructor. */
static const char tag_who[] = "WebAssembly.Tag()";

/* The greatest array index, one less than the greatest length. */
#define API_ARRAY_INDEX_MOST	4294967294.0

/* A name a tag type gives a type of value by. */
struct tag_type_name {
	const char *name;
	uint8_t type;
};

/* The types a script may give a tag's parameters, by the names it gives them. */
static const struct tag_type_name tag_type_names[] = {
	{ "i32", WASM_TYPE_I32 },
	{ "i64", WASM_TYPE_I64 },
	{ "f32", WASM_TYPE_F32 },
	{ "f64", WASM_TYPE_F64 },
	{ "externref", WASM_TYPE_EXTERNREF },
	{ "anyfunc", WASM_TYPE_FUNCREF },
	{ "exnref", WASM_TYPE_EXNREF },
	{ "v128", WASM_TYPE_V128 }
};

static int tag_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tag_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int tag_types(struct vm_realm *realm, const vm_value *parameters, uint8_t *types, uint32_t length);
static int tag_type(struct vm_realm *realm, uint32_t index, const vm_value *value, uint8_t *type);
static int tag_object(struct vm_realm *realm, const vm_value *prototype, uint32_t type_number, int script, vm_value *result);
static int tag_member(struct vm_realm *realm, const vm_value *object, const char *name, vm_value *value);
static int tag_refused(struct vm_realm *realm, const char *text);

/*
 * Puts Tag and JSTag on the namespace object, a slot the collector knows.
 * The prototype is the intrinsic made before, so the objects instances export
 * are of this class.  Returns 0, or an errno value.
 */
int
wasm_api_install_tag(
	struct vm_realm *realm,
	const vm_value *space)
{
	struct vm_function *constructor;
	struct vm_object *intrinsic;
	vm_value prototype;
	vm_value made;
	uint32_t number;
	uint8_t types[1];
	size_t mark;
	int status;

	/* The prototype of the objects of tags' bodies is made already. */
	intrinsic = realm->intrinsics[VM_INTRINSIC_WASM_TAG_PROTOTYPE];
	if (intrinsic == NULL)
		return EINVAL;

	/* Keeps in slots what the calls may move. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &made);
	prototype = vm_value_cell(intrinsic);

	/* The constructor, on the namespace. */
	status = js_builtin_constructor_on(realm, vm_object_of(*space), "Tag", 1, tag_call, tag_construct,
	    vm_object_of(prototype), &constructor);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The type of JSTag: one externref, the value thrown. */
	types[0] = WASM_TYPE_EXTERNREF;
	status = wasm_type_number(types, 1U, 0U, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = tag_object(realm, &prototype, number, 1, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* JSTag, which scripts can neither write nor list. */
	status = js_builtin_value(realm, vm_object_of(*space), "JSTag", made, VM_PROPERTY_CONFIGURABLE);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the namespace has Tag and JSTag. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads the length of an array-like object, a slot the collector knows: the
 * text of its length must be an array index, 0 to 4294967294, which is how
 * Chromium reads it.  Any other length throws a TypeError of who with a text.
 * It may run a script.  Returns 0 with the length, VM_THROWN or an errno
 * value.
 */
int
wasm_api_array_length(
	struct vm_realm *realm,
	const char *who,
	const char *text,
	const vm_value *object,
	uint32_t *length)
{
	vm_value value;
	vm_value name;
	double number;
	double whole;
	size_t mark;
	int canonical;
	int negative;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	vm_pin_local(realm->heap, &name);

	/* The member, and its text. */
	status = tag_member(realm, object, "length", &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_value_to_string(realm, value, &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The number the text spells, when it is a number's own spelling. */
	status = vm_canonical_numeric_index(name, &number, &canonical);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* An array index is a whole number in range and no -0. */
	if (canonical && number >= 0.0 && number <= API_ARRAY_INDEX_MOST) {
		whole = floor(number);
		negative = signbit(number) != 0;
		if (whole == number && !negative) {
			*length = (uint32_t)number;
			return vm_pin_return(realm->heap, mark, 0);
		}
	}

	/* Any other value has no length. */
	status = wasm_api_throw(realm, VM_ERROR_TYPE, who, text);
	return vm_pin_return(realm->heap, mark, status);
}

/* WebAssembly.Tag() without new, which is a TypeError. */
static int
tag_call(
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
	status = tag_refused(realm, "WebAssembly.Tag must be invoked with 'new'");

	/* Reports the throw. */
	return status;
}

/* new WebAssembly.Tag({ parameters }): a tag of the parameters' types, and the object that shows it. */
static int
tag_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_object *prototype;
	const vm_value *descriptor;
	vm_value new_target;
	vm_value parameters;
	vm_value prototype_value;
	vm_value made;
	uint32_t length;
	uint32_t number;
	uint8_t types[WASM_MAX_PARAMETERS];
	size_t mark;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &new_target);
	vm_pin_local(realm->heap, &parameters);
	vm_pin_local(realm->heap, &prototype_value);
	vm_pin_local(realm->heap, &made);
	new_target = realm->new_target;

	/* The tag type is an object or a function. */
	descriptor = &vm_undefined_slot;
	if (count > 0U)
		descriptor = &args[0];
	is_object = vm_value_is_object(*descriptor);
	if (!is_object) {
		status = tag_refused(realm, "Argument 0 must be a tag type");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Its parameters, a list. */
	status = tag_member(realm, descriptor, "parameters", &parameters);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	is_object = vm_value_is_object(parameters);
	if (!is_object) {
		status = tag_refused(realm, "Argument 0 must be a tag type with 'parameters'");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* How many there are, at most as many as a function type takes. */
	status = wasm_api_array_length(realm, tag_who, "Argument 0 contains parameters without 'length'", &parameters, &length);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (length > WASM_MAX_PARAMETERS) {
		status = tag_refused(realm, "Argument 0 contains too many parameters");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Each one's type, read in order. */
	status = tag_types(realm, &parameters, types, length);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The prototype of the class constructed, which reading may run a script. */
	status = vm_construct_prototype(realm, new_target, realm->intrinsics[VM_INTRINSIC_WASM_TAG_PROTOTYPE], &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	prototype_value = vm_value_cell(prototype);

	/* The body of the tag, and the object that shows it. */
	status = wasm_type_number(types, length, 0U, &number);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = tag_object(realm, &prototype_value, number, 0, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*result = made;

	/* Succeeded: the result is the Tag. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads the types of the parameters of a list, a slot, one for each of its length. */
static int
tag_types(
	struct vm_realm *realm,
	const vm_value *parameters,
	uint8_t *types,
	uint32_t length)
{
	vm_value item;
	uint32_t index;
	size_t mark;
	int status;

	/* Keeps in a slot each name while it is read. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &item);

	/* In the order of the list, whose reading may run a script. */
	for (index = 0U; index < length; index++) {
		status = vm_get(realm, *parameters, vm_value_int32((int32_t)index), &item);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		status = tag_type(realm, index, &item, &types[index]);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the types are read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* The type a value, a slot, names as the parameter of an index, or a TypeError. */
static int
tag_type(
	struct vm_realm *realm,
	uint32_t index,
	const vm_value *value,
	uint8_t *type)
{
	const struct vm_string *string;
	vm_value name;
	char text[96];
	size_t entry;
	size_t mark;
	int equal;
	int status;

	/* Keeps in a slot the name while the types are compared. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &name);

	/* The value as a string, which may run a script. */
	status = vm_value_to_string(realm, *value, &name);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	string = (const struct vm_string *)(const void *)vm_value_as_cell(name);

	/* The type of the name. */
	for (entry = 0U; entry < sizeof(tag_type_names) / sizeof(tag_type_names[0]); entry++) {
		equal = vm_string_equal_ascii(string, tag_type_names[entry].name);
		if (equal) {
			*type = tag_type_names[entry].type;
			return vm_pin_return(realm->heap, mark, 0);
		}
	}

	/* Any other name is no type. */
	snprintf(text, sizeof(text), "Argument 0 parameter type at index #%u must be a value type", (unsigned)index);
	status = tag_refused(realm, text);
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes a tag of a type and the object of a prototype, a slot, that shows it, into result, a pinned slot. */
static int
tag_object(
	struct vm_realm *realm,
	const vm_value *prototype,
	uint32_t type_number,
	int script,
	vm_value *result)
{
	struct wasm_tag_body *tag;
	vm_value body;
	size_t mark;
	int status;

	/* Keeps in a slot the body while the object is made. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &body);

	/* The body, then the object that shows it. */
	status = wasm_tag_new(realm->heap, type_number, script, &body);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_object_new(realm->heap, vm_object_of(*prototype), result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	tag = wasm_tag_of(body);
	vm_native_tie(realm->heap, &tag->native, &vm_object_of(*result)->cell);

	/* Succeeded: the object shows the tag. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads a member of an object, a slot, into value, a pinned slot. */
static int
tag_member(
	struct vm_realm *realm,
	const vm_value *object,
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
	status = vm_get(realm, *object, key, value);

	/* Reports the reading. */
	return status;
}

/* Throws the TypeError of the constructor with a text; VM_THROWN or an errno value. */
static int
tag_refused(
	struct vm_realm *realm,
	const char *text)
{
	int status;

	/* The error. */
	status = wasm_api_throw(realm, VM_ERROR_TYPE, tag_who, text);

	/* Reports the throw. */
	return status;
}

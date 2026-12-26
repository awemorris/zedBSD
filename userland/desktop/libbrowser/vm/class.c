/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Classes (ws074-p080): making a class's constructor and prototype from
 * its heritage, defining its methods and accessors, and reading a
 * property through super.
 *
 * A method's home object (the prototype, or the constructor for a static
 * one) is kept in its function's data: super.x reads x from the home
 * object's prototype with the method's this as the receiver.
 */

#include "vm/bytecode.h"
#include "vm/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static int class_private_find(struct vm_realm *realm, vm_value object, vm_value key, struct vm_property *property, int *found);

/*
 * Initializes a class constructor and its instance prototype chain.
 *
 * The prototype inherits the parent's prototype, Object.prototype without
 * heritage, or null for extends null. Reciprocal constructor properties
 * link both objects; a derived constructor inherits the parent constructor.
 * The empty parent value denotes absent heritage.
 */
int
vm_class_setup(
	struct vm_realm *realm,
	vm_value constructor,
	vm_value parent,
	vm_value *prototype)
{
	struct vm_function *function;
	vm_value made;
	struct vm_object *proto_parent;
	vm_value constructor_parent;
	vm_value parent_prototype;
	vm_value key;
	int is_constructor;
	int is_object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &constructor);
	vm_pin_local(realm->heap, &constructor_parent);
	vm_pin_local(realm->heap, &made);
	vm_pin_argument(realm->heap, &parent);
	vm_pin_local(realm->heap, &parent_prototype);

	/* Without a heritage: Object.prototype and Function.prototype. */
	proto_parent = realm->object_prototype;
	constructor_parent = vm_value_cell(realm->function_prototype);

	/* extends null: a prototype with no prototype, and an ordinary constructor. */
	if (parent == VM_VALUE_NULL)
		proto_parent = NULL;

	/* extends a constructor: its prototype property (an object or null) and itself. */
	if (parent != VM_VALUE_EMPTY && parent != VM_VALUE_NULL) {
		is_constructor = vm_value_is_constructor(parent);
		if (!is_constructor) {
			status = vm_throw_type_error(realm, "A class can extend a constructor or null, and this value is not a constructor");
			if (status != 0) {
				vm_pin_leave(realm->heap, mark);
				return status;
			}

			/* Succeeded: the native class refusal follows its existing throw contract. */
			vm_pin_leave(realm->heap, mark);
			return 0;
		}

		/* Its prototype property, an object or null. */
		key = vm_key_from_ascii(realm->heap, "prototype");
		if (key == VM_VALUE_EMPTY) {
			vm_pin_leave(realm->heap, mark);
			return ENOMEM;
		}

		/* Reads the actual parent's prototype before classifying its returned value. */
		status = vm_get(realm, parent, key, &parent_prototype);
		if (status != 0) {
			vm_pin_leave(realm->heap, mark);
			return status;
		}

		/* Only an object or null can enter the instance prototype chain. */
		is_object = vm_value_is_object(parent_prototype);
		if (!is_object && parent_prototype != VM_VALUE_NULL) {
			status = vm_throw_type_error(realm, "The prototype of the extended constructor is neither an object nor null");
			if (status != 0) {
				vm_pin_leave(realm->heap, mark);
				return status;
			}

			/* Succeeded: the native class refusal follows its existing throw contract. */
			vm_pin_leave(realm->heap, mark);
			return 0;
		}

		/* The chains. */
		proto_parent = NULL;
		if (is_object)
			proto_parent = (struct vm_object *)vm_value_as_cell(parent_prototype);
		constructor_parent = parent;
	}

	/* The prototype object, the constructor's home object too (for super in it). */
	made = vm_value_cell(vm_object_create(realm->heap, proto_parent));
	if (made == VM_VALUE_EMPTY) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}

	/* Retains the new home object through the constructor's native data edge. */
	function = (struct vm_function *)vm_value_as_cell(constructor);
	function->object.prototype = vm_object_of(constructor_parent);
	function->data = made;
	vm_heap_barrier(realm->heap, &function->object.cell, vm_object_of(constructor_parent));
	vm_heap_barrier(realm->heap, &function->object.cell, vm_object_of(made));

	/* constructor.prototype, fixed. */
	key = vm_key_from_ascii(realm->heap, "prototype");
	if (key == VM_VALUE_EMPTY) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}

	/* Defines the constructor's fixed prototype after its native key is available. */
	status = vm_object_define(realm->heap, &function->object, key, made, 0);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* prototype.constructor, not enumerable. */
	key = vm_key_from_ascii(realm->heap, "constructor");
	if (key == VM_VALUE_EMPTY) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}

	/* Gives the completed prototype its reciprocal non-enumerable constructor. */
	status = vm_object_define(realm->heap, vm_object_of(made), key, constructor, VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Publishes the completed instance prototype after both reciprocal properties exist. */
	*prototype = made;

	/* Succeeded: the class's native constructor and prototype chains are installed. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * Defines a class method or accessor on its native home object.
 *
 * Kinds zero, one and two select a method, getter and setter respectively.
 * The non-enumerable function retains that object as its native home.
 */
int
vm_define_method(
	struct vm_realm *realm,
	vm_value home,
	vm_value key,
	vm_value function,
	uint32_t kind)
{
	struct vm_function *method;
	vm_value object;
	struct vm_property property;
	struct vm_accessor *accessor;
	vm_value getter;
	vm_value setter;
	int found;
	size_t mark;
	int status;

	/* The function remembers where it lives (a bytecode method's data is its home object). */
	method = (struct vm_function *)vm_value_as_cell(function);
	if (method->code != NULL) {
		method->data = home;
		vm_heap_barrier_value(realm->heap, &method->object.cell, home);
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &function);
	vm_pin_argument(realm->heap, &key);
	vm_pin_local(realm->heap, &object);

	/* A method: a writable, configurable data property. */
	object = home;
	if (kind == 0U) {
		status = vm_object_define(realm->heap, vm_object_of(object), key, function, VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
		if (status != 0) {
			vm_pin_leave(realm->heap, mark);
			return status;
		}

		/* Succeeded: the native method has its class home and ordinary descriptor. */
		vm_pin_leave(realm->heap, mark);
		return 0;
	}

	/* An accessor's half joins the other half already there. */
	getter = VM_VALUE_UNDEFINED;
	setter = VM_VALUE_UNDEFINED;
	found = vm_object_get_own(realm->heap, vm_object_of(object), key, &property);
	if (found < 0) {
		status = vm_lookup_status(found);
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Present descriptors retain their ordinary accessor and attribute rules. */
	if (found && (property.attributes & VM_PROPERTY_ACCESSOR) != 0U) {
		accessor = (struct vm_accessor *)vm_value_as_cell(*property.value);
		getter = accessor->getter;
		setter = accessor->setter;
	}

	/* The new half replaces its own. */
	if (kind == 1U) {
		getter = function;
	} else {
		setter = function;
	}

	/* The accessor property, configurable and not enumerable. */
	accessor = vm_accessor_create(realm->heap, getter, setter);
	if (accessor == NULL) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}

	/* Publishes the completed accessor pair under the class's ordinary method key. */
	status = vm_object_define(realm->heap, vm_object_of(object), key, vm_value_cell(accessor), VM_PROPERTY_ACCESSOR | VM_PROPERTY_CONFIGURABLE);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the accessor is defined. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * Names a function after the key it is defined under (SetFunctionName):
 * a string key is the name, an index its numeral, a symbol its
 * description in brackets (or "" when it has none), a private name its
 * description as it is; prefix 1 puts "get " before it and 2 "set ".
 *
 * Only a bytecode function whose own name is still the one its code gave
 * is renamed, so a class's static name member stays.
 */
int
vm_set_function_name(
	struct vm_realm *realm,
	vm_value function,
	vm_value key,
	uint32_t prefix)
{
	const struct vm_cell_type *type;
	struct vm_property property;
	struct vm_symbol *symbol;
	struct vm_code *code;
	struct vm_string *name;
	struct vm_string *head;
	struct vm_cell *roots[2];
	vm_value object;
	vm_value name_key;
	vm_value original;
	unsigned registered;
	int is_object;
	int is_cell;
	int is_int32;
	int found;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &key);
	vm_pin_local(realm->heap, &object);

	/* Only a bytecode function is named. */
	is_object = vm_value_is_object(function);
	if (!is_object) {
		vm_pin_leave(realm->heap, mark);
		return 0;
	}
	object = function;
	if (vm_object_of(object)->kind != VM_KIND_FUNCTION) {
		vm_pin_leave(realm->heap, mark);
		return 0;
	}
	code = ((struct vm_function *)vm_object_of(object))->code;
	if (code == NULL) {
		vm_pin_leave(realm->heap, mark);
		return 0;
	}

	/* Its own name must still be the one its code gave (a class's static name member stays). */
	name_key = vm_key_from_ascii(realm->heap, "name");
	if (name_key == VM_VALUE_EMPTY) {
		vm_pin_leave(realm->heap, mark);
		return ENOMEM;
	}
	found = vm_object_get_own(realm->heap, vm_object_of(object), name_key, &property);
	if (found < 0) {
		status = vm_lookup_status(found);
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	if (!found || (property.attributes & VM_PROPERTY_ACCESSOR) != 0U) {
		vm_pin_leave(realm->heap, mark);
		return 0;
	}
	original = VM_VALUE_EMPTY;
	if (code->name != NULL)
		original = vm_value_cell(code->name);
	if (*property.value != original) {
		vm_pin_leave(realm->heap, mark);
		return 0;
	}

	/* The key's kind: an index, a string, a symbol or a private name. */
	is_int32 = vm_value_is_int32(key);
	is_cell = vm_value_is_cell(key);
	type = NULL;
	if (is_cell)
		type = vm_value_as_cell(key)->type;
	symbol = NULL;
	if (type == &vm_symbol_type)
		symbol = (struct vm_symbol *)vm_value_as_cell(key);
	if (!is_int32 && type != &vm_string_type && symbol == NULL) {
		vm_pin_leave(realm->heap, mark);
		return 0;
	}

	/* The parts being joined stay alive while the next one is allocated. */
	roots[0] = NULL;
	roots[1] = NULL;
	registered = 0;
	while (registered < 2U) {
		status = vm_heap_add_root_fast(realm->heap, &roots[registered]);
		if (status != 0)
			goto cleanup;
		registered++;
	}

	/* The base name: an index's numeral, a string, a private name's description, or a symbol's in brackets ("" without one). */
	name = NULL;
	status = 0;
	if (is_int32) {
		status = vm_to_string(realm, key, &name);
	} else if (symbol == NULL) {
		name = (struct vm_string *)vm_value_as_cell(key);
	} else if (symbol->description == VM_VALUE_UNDEFINED) {
		name = vm_string_from_utf8(realm->heap, "", 0);
	} else if (symbol->private_name) {
		name = (struct vm_string *)vm_value_as_cell(symbol->description);
	} else {
		head = vm_string_from_utf8(realm->heap, "[", 1);
		if (head == NULL) {
			status = ENOMEM;
		} else {
			roots[0] = &head->cell;
			status = vm_concat(realm, head, (struct vm_string *)vm_value_as_cell(symbol->description), &head);
		}
		if (status == 0) {
			roots[0] = &head->cell;
			name = vm_string_from_utf8(realm->heap, "]", 1);
			if (name == NULL)
				status = ENOMEM;
		}
		if (status == 0)
			status = vm_concat(realm, head, name, &name);
	}
	if (status != 0)
		goto cleanup;
	if (name == NULL) {
		status = ENOMEM;
		goto cleanup;
	}

	/* An accessor's half: "get " or "set " before it. */
	if (prefix != 0U) {
		head = name;
		roots[0] = &head->cell;
		name = vm_string_from_utf8(realm->heap, prefix == 1U ? "get " : "set ", 4);
		if (name == NULL)
			status = ENOMEM;
		else
			status = vm_concat(realm, name, head, &name);
		if (status != 0)
			goto cleanup;
	}

	/* The name, configurable and neither writable nor enumerable. */
	roots[1] = &name->cell;
	status = vm_object_define(realm->heap, vm_object_of(object), name_key, vm_value_cell(name), VM_PROPERTY_CONFIGURABLE);

cleanup:
	/* The parts are owned by the function's name, or no longer needed. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root_fast(realm->heap, &roots[registered]);
	}
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the function has the key's name. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/* Reads the super base: the home object's prototype, or null. */
int
vm_super_base(
	struct vm_realm *realm,
	vm_value home,
	vm_value *result)
{
	struct vm_object *object;

	*result = VM_VALUE_NULL;
	if (!vm_value_is_object(home))
		return vm_throw_error(realm, VM_ERROR_SYNTAX, "'super' has no meaning here");
	object = ((struct vm_object *)vm_value_as_cell(home))->prototype;
	if (object != NULL)
		*result = vm_value_cell(object);
	return 0;
}

/* Reads super[key]; the key register keeps the converted key. */
int
vm_get_super(
	struct vm_realm *realm,
	vm_value base,
	vm_value *key,
	vm_value this_value,
	vm_value *result)
{
	vm_value converted;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &base);
	vm_pin_local(realm->heap, &converted);
	vm_pin_argument(realm->heap, &this_value);

	*result = VM_VALUE_UNDEFINED;
	if (!vm_value_is_object(base)) {
		status = vm_throw_type_error(realm, "Cannot read properties of null");
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	status = vm_to_key(realm, *key, &converted);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	*key = converted;
	status = vm_get_receiver(realm, base, converted, this_value, result);

	/* Gives the answer back. */
	vm_pin_leave(realm->heap, mark);
	return status;
}

/* Writes super[key] = value. */
int
vm_put_super(
	struct vm_realm *realm,
	vm_value base,
	vm_value key,
	vm_value value,
	vm_value this_value,
	int strict)
{
	vm_value converted;
	int done;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &base);
	vm_pin_local(realm->heap, &converted);
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_argument(realm->heap, &value);

	if (!vm_value_is_object(base)) {
		status = vm_throw_type_error(realm, "Cannot set properties of null");
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	status = vm_to_key(realm, key, &converted);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	status = vm_set_receiver(realm, (struct vm_object *)vm_value_as_cell(base), converted, value, this_value, &done);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	if (!done && strict) {
		status = vm_throw_type_error(realm, "Cannot assign to read only property");
		vm_pin_leave(realm->heap, mark);
		return status;
	}
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * Throws a TypeError naming the class constructor invoked without new.
 */
int
vm_throw_class_call(
	struct vm_realm *realm,
	struct vm_function *function)
{
	struct wb_buffer name;
	char text[200];
	int printed;
	int status;

	/* The class's name as UTF-8 (a constructor's code is named after its class). */
	wb_buffer_init(&name);
	if (function->code->name != NULL) {
		status = vm_string_to_utf8(function->code->name, &name);
		if (status != 0) {
			wb_buffer_release(&name);
			return status;
		}
	}

	/* The message, as Chromium words it. */
	printed = snprintf(text, sizeof(text), "The class %.120s can be called only with 'new'", wb_buffer_string(&name));
	if (printed < 0) {
		wb_buffer_release(&name);
		return EIO;
	}

	/* Releases the converted name before constructing the already formatted native exception. */
	wb_buffer_release(&name);
	status = vm_throw_type_error(realm, text);
	if (status != 0)
		return status;

	/* Succeeded: the class-call refusal follows the existing native throw contract. */
	return 0;
}

/*
 * Reads an object's own private field or accessor.
 *
 * A private getter receives the actual object; an absent own brand throws
 * a TypeError because that object's class did not declare the member.
 */
int
vm_private_get(
	struct vm_realm *realm,
	vm_value object,
	vm_value key,
	vm_value *result)
{
	struct vm_property property;
	struct vm_accessor *accessor;
	int found;
	int status;

	/* The object's own member. */
	*result = VM_VALUE_UNDEFINED;
	status = class_private_find(realm, object, key, &property, &found);
	if (status != 0)
		return status;

	/* An absent private brand cannot supply a field or accessor result. */
	if (!found) {
		status = vm_throw_type_error(realm, "This object has no such private member to read, as its class did not declare it");
		if (status != 0)
			return status;

		/* Succeeded: the native class refusal follows its existing throw contract. */
		return 0;
	}

	/* A field's or a method's value. */
	if ((property.attributes & VM_PROPERTY_ACCESSOR) == 0U) {
		*result = *property.value;
		return 0;
	}

	/* An accessor without a getter cannot be read. */
	accessor = (struct vm_accessor *)vm_value_as_cell(*property.value);
	if (accessor->getter == VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "The private accessor has no getter, so it cannot be read");
		if (status != 0)
			return status;

		/* Succeeded: the native class refusal follows its existing throw contract. */
		return 0;
	}

	/* The getter's value. */
	status = vm_call(realm, accessor->getter, object, NULL, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the member's value. */
	return 0;
}

/*
 * Writes an object's own private field or invokes its private setter.
 *
 * A method, missing setter or absent own brand remains a TypeError.
 */
int
vm_private_set(
	struct vm_realm *realm,
	vm_value object,
	vm_value key,
	vm_value value)
{
	struct vm_property property;
	struct vm_accessor *accessor;
	vm_value ignored;
	int found;
	size_t mark;
	int status;

	/* The object's own member. */
	status = class_private_find(realm, object, key, &property, &found);
	if (status != 0)
		return status;

	/* An absent private brand cannot receive a field write or setter call. */
	if (!found) {
		status = vm_throw_type_error(realm, "This object has no such private member to write, as its class did not declare it");
		if (status != 0)
			return status;

		/* Succeeded: the native class refusal follows its existing throw contract. */
		return 0;
	}

	/* A field takes the value; a method cannot be assigned. */
	if ((property.attributes & VM_PROPERTY_ACCESSOR) == 0U) {
		if ((property.attributes & VM_PROPERTY_WRITABLE) == 0U) {
			status = vm_throw_type_error(realm, "Private method is not writable");
			if (status != 0)
				return status;

			/* Succeeded: the native class refusal follows its existing throw contract. */
			return 0;
		}

		/* A field takes the value. */
		*property.value = value;
		vm_heap_barrier_value(realm->heap, &property.holder->cell, value);

		/* Succeeded: the ordinary writable private field holds the new value. */
		return 0;
	}

	/* An accessor without a setter cannot be written. */
	accessor = (struct vm_accessor *)vm_value_as_cell(*property.value);
	if (accessor->setter == VM_VALUE_UNDEFINED) {
		status = vm_throw_type_error(realm, "The private accessor has no setter, so it cannot be written");
		if (status != 0)
			return status;

		/* Succeeded: the native class refusal follows its existing throw contract. */
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &ignored);
	vm_pin_argument(realm->heap, &value);

	/* The setter. */
	status = vm_call(realm, accessor->setter, object, &value, 1, &ignored);
	if (status != 0) {
		vm_pin_leave(realm->heap, mark);
		return status;
	}

	/* Succeeded: the member is written. */
	vm_pin_leave(realm->heap, mark);
	return 0;
}

/*
 * Adds a private field from its class initializer to an unbranded object.
 */
int
vm_private_define(
	struct vm_realm *realm,
	vm_value object,
	vm_value key,
	vm_value value)
{
	struct vm_property property;
	int found;
	int status;

	/* An object that has it already. */
	status = class_private_find(realm, object, key, &property, &found);
	if (status != 0)
		return status;

	/* Repeated private field initialization on the same object remains illegal. */
	if (found) {
		status = vm_throw_type_error(realm, "The object has this private field already, and cannot be given it again");
		if (status != 0)
			return status;

		/* Succeeded: the native class refusal follows its existing throw contract. */
		return 0;
	}

	/* A writable member, never enumerable. */
	status = vm_object_define(realm->heap, (struct vm_object *)vm_value_as_cell(object), key, value, VM_PROPERTY_WRITABLE);
	if (status != 0)
		return status;

	/* Succeeded: the field is added. */
	return 0;
}

/*
 * Copies a class's private method or accessor brand onto an instance.
 *
 * The source prototype's attributes are retained; an existing own brand
 * rejects repeated construction with a TypeError.
 */
int
vm_private_copy(
	struct vm_realm *realm,
	vm_value target,
	vm_value source,
	vm_value key)
{
	struct vm_property property;
	struct vm_object *holder;
	int found;
	int status;

	/* An instance that has it already (constructed twice). */
	status = class_private_find(realm, target, key, &property, &found);
	if (status != 0)
		return status;

	/* A constructed instance cannot acquire the same private method brand twice. */
	if (found) {
		status = vm_throw_type_error(realm, "The object has the private methods of this class already");
		if (status != 0)
			return status;

		/* Succeeded: the native class refusal follows its existing throw contract. */
		return 0;
	}

	/* The prototype's member. */
	holder = (struct vm_object *)vm_value_as_cell(source);
	found = vm_object_get_own_ordinary(holder, key, &property);
	if (!found)
		return EINVAL;

	/* The same value (a method, or the accessor pair) and attributes on the instance. */
	status = vm_object_define(realm->heap, (struct vm_object *)vm_value_as_cell(target), key, *property.value, property.attributes);
	if (status != 0)
		return status;

	/* Succeeded: the instance has the member. */
	return 0;
}

/*
 * Tests an actual object's own private member brand for the in operator.
 */
int
vm_private_in(
	struct vm_realm *realm,
	vm_value key,
	vm_value object,
	vm_value *result)
{
	struct vm_property property;
	int is_object;
	int found;
	int status;

	/* Only an object can be asked. */
	is_object = vm_value_is_object(object);
	if (!is_object) {
		status = vm_throw_type_error(realm, "'#name in' looks only into an object, and this value is not an object");
		if (status != 0)
			return status;

		/* Succeeded: the native class refusal follows its existing throw contract. */
		return 0;
	}

	/* Its own member. */
	found = vm_object_get_own_ordinary((struct vm_object *)vm_value_as_cell(object), key, &property);

	/* Publishes ordinary brand presence without searching any prototype. */
	*result = VM_VALUE_FALSE;
	if (found)
		*result = VM_VALUE_TRUE;

	/* Succeeded: whether it has it. */
	return 0;
}

/* Finds an object's own private member; a value that is not an object has none. */
static int
class_private_find(
	struct vm_realm *realm,
	vm_value object,
	vm_value key,
	struct vm_property *property,
	int *found)
{
	int is_object;

	UNUSED_PARAMETER(realm);

	/* A primitive has no private members. */
	*found = 0;
	is_object = vm_value_is_object(object);
	if (!is_object)
		return 0;

	/* Only the object's own (never its prototypes'). */
	*found = vm_object_get_own_ordinary((struct vm_object *)vm_value_as_cell(object), key, property);

	/* Succeeded: whether it has it. */
	return 0;
}

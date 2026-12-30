/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The errors of WebAssembly: a module that does not compile, one that does not
 * link and code that traps.  In a realm whose WebAssembly object was made each
 * is of that object's class of the kind; in another (a program that runs the
 * engine without the built-ins of the script's object) it is an Error object
 * whose own name property says which it is.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "wasm/instance.h"

#include <errno.h>
#include <string.h>

/*
 * Throws the error of a kind, with the message.
 *
 * Returns VM_THROWN, the error being the realm's exception, or ENOMEM (or
 * what making it reported) when it cannot be made; nothing is thrown then.
 */
int
wasm_throw(
	struct vm_realm *realm,
	enum wasm_error_kind kind,
	const char *message)
{
	static const char *const names[] = { "CompileError", "LinkError", "RuntimeError" };
	struct vm_heap *heap;
	vm_value error_value;
	vm_value name;
	vm_key key;
	size_t mark;
	int status;

	/* The realm's class of the kind, when it has one. */
	if (realm->intrinsics[VM_INTRINSIC_ERROR_PROTOTYPE + VM_ERROR_WASM_COMPILE + (int)kind] != NULL) {
		status = vm_throw_error(realm, VM_ERROR_WASM_COMPILE + (int)kind, message);
		return status;
	}

	/* The object and the string of its name. */
	heap = realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &error_value);
	vm_pin_local(heap, &name);

	/* An Error with the message. */
	status = vm_error_create(realm, VM_ERROR_PLAIN, message, &error_value);
	if (status != 0) {
		vm_pin_leave(heap, mark);
		return status;
	}

	/* The name of the kind, which shadows the prototype's. */
	status = vm_string_new_utf8(heap, names[kind], strlen(names[kind]), &name);
	if (status != 0) {
		vm_pin_leave(heap, mark);
		return status;
	}

	key = vm_key_from_ascii(heap, "name");
	if (key == VM_VALUE_EMPTY) {
		vm_pin_leave(heap, mark);
		return ENOMEM;
	}

	/* Writable and configurable, as the message is. */
	status = vm_property_put_own(heap, &error_value, key, &name, VM_PROPERTY_WRITABLE | VM_PROPERTY_CONFIGURABLE);
	if (status != 0) {
		vm_pin_leave(heap, mark);
		return status;
	}

	/* The error becomes the realm's exception. */
	status = vm_throw(realm, error_value);
	vm_pin_leave(heap, mark);

	/* Succeeded: it is thrown. */
	return status;
}

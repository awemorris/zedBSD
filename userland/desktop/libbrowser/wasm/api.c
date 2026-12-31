/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebAssembly object of a realm (wasm/api.h): whether a program shows it,
 * the making of it at the first read of its name, and the errors its
 * functions throw.
 *
 * Its names are built-ins of the script core, so a worker and the script tool
 * have them as a window does.  The object and what it holds live as long as
 * the realm, so they are made old, and the prototypes are kept among the
 * realm's intrinsics.
 */

#include "vm/internal.h"
#include "vm/core.h"
#include "js/builtin.h"
#include "wasm/api.h"
#include "wasm/store.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * Whether scripts see the object: -1 until it is first asked, then 0 or 1
 * for the life of the program.  Any thread may be the first to ask, so it is
 * read and written through portable_atomic.
 */
static int api_wanted = -1;

static int api_make_space(struct vm_realm *realm, vm_value *value);
static int api_store_prototype(struct vm_realm *realm, int which, const char *tag);

/*
 * Tells whether scripts see the WebAssembly object: they do, unless the
 * environment variable BROWSER_WASM is 0.  The environment is read at the
 * first call.
 */
int
wasm_api_wanted(
	void)
{
	const char *text;
	int wanted;
	int differs;

	/* Read once. */
	wanted = portable_atomic_load(&api_wanted, PORTABLE_RELAXED);
	if (wanted >= 0)
		return wanted;

	/* Only the value 0 hides it. */
	wanted = 1;
	text = getenv("BROWSER_WASM");
	if (text != NULL) {
		/* Compares the value with the one that hides the object. */
		differs = strcmp(text, "0");
		if (differs == 0)
			wanted = 0;
	}

	/* Keeps the answer. */
	portable_atomic_store(&api_wanted, wanted, PORTABLE_RELAXED);

	/* Reports whether the object is shown. */
	return wanted;
}

/*
 * Makes the WebAssembly object of a realm, for the first read of its name.
 *
 * Returns 0 with the object, or an errno value; EINVAL when the realm has
 * made it already, which the value made at first read keeps from happening.
 */
int
wasm_api_make(
	struct vm_realm *realm,
	vm_value *value)
{
	int status;

	/* The object and its parts live as long as the realm, so they are made old. */
	vm_heap_pretenure_begin(realm->heap);
	status = api_make_space(realm, value);
	vm_heap_pretenure_end(realm->heap);
	if (status != 0)
		return status;

	/* Succeeded: the object is the name's value. */
	return 0;
}

/*
 * Makes the prototype an intrinsic of a realm names, when it is one of
 * WebAssembly's that the realm has not made yet, for a construct whose
 * new.target belongs to that realm.
 *
 * The realm's global's own WebAssembly property is looked up first, which
 * makes a value still to be made, so that the object a script reads later is
 * the one that has the prototypes.  A property a script removed or replaced
 * leaves an object made here, of which only the intrinsics are kept.  No
 * getter runs.
 *
 * Returns 0, also for an intrinsic of another kind, which stays as it is, or
 * an errno value, VM_THROWN or VM_TERMINATED.
 */
int
wasm_api_intrinsic(
	struct vm_realm *realm,
	unsigned which)
{
	struct vm_property property;
	struct vm_string *name;
	vm_value global;
	vm_value space;
	size_t mark;
	int found;
	int status;

	/* Only the parts of WebAssembly are made here. */
	switch (which) {
	case VM_INTRINSIC_WASM_COMPILE_ERROR_PROTOTYPE:
	case VM_INTRINSIC_WASM_LINK_ERROR_PROTOTYPE:
	case VM_INTRINSIC_WASM_RUNTIME_ERROR_PROTOTYPE:
	case VM_INTRINSIC_WASM_MODULE_PROTOTYPE:
	case VM_INTRINSIC_WASM_INSTANCE_PROTOTYPE:
	case VM_INTRINSIC_WASM_MEMORY_PROTOTYPE:
	case VM_INTRINSIC_WASM_TABLE_PROTOTYPE:
	case VM_INTRINSIC_WASM_GLOBAL_PROTOTYPE:
	case VM_INTRINSIC_WASM_TAG_PROTOTYPE:
	case VM_INTRINSIC_WASM_EXCEPTION_PROTOTYPE:
		break;
	default:
		return 0;
	}

	/* One the realm has stays. */
	if (realm->intrinsics[which] != NULL)
		return 0;

	/* Keeps in slots what the calls below may move. */
	global = vm_value_cell(realm->global);
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &global);
	vm_pin_local(realm->heap, &space);

	/* The name of the global's own property. */
	name = vm_atom_from_ascii(realm->heap, "WebAssembly");
	if (name == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The lookup makes a value still to be made, and gives an accessor as it is, running no getter. */
	found = vm_property_find_own(&global, vm_value_cell(name), &property);
	if (found == VM_THROWN || found == VM_TERMINATED)
		return vm_pin_return(realm->heap, mark, found);

	/* A read of the object while it is being made is a loop, and the caller's prototype stands then. */
	if (found == -ELOOP)
		return vm_pin_return(realm->heap, mark, 0);
	if (found < 0)
		return vm_pin_return(realm->heap, mark, -found);

	/* A property that was removed or replaced before its first read left the object unmade. */
	status = 0;
	if (realm->intrinsics[which] == NULL)
		status = wasm_api_make(realm, &space);

	/* A realm that has begun the object already (EINVAL) has what it will have of it. */
	if (status == EINVAL || status == ELOOP)
		return vm_pin_return(realm->heap, mark, 0);

	/* Reports why the object could not be made. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the realm has the prototype, or the caller's stands for it. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Gives the name of the interface of an object of WebAssembly's, told by the
 * body inside it, or NULL for any other value.  No script runs, and nothing a
 * page wrote on the object (its prototype or Symbol.toStringTag) is read.
 */
const char *
wasm_api_kind(
	vm_value value)
{
	struct wasm_shared_module *module;
	struct wasm_memory *memory;
	struct wasm_table *table;
	struct wasm_variable *variable;
	struct wasm_tag_body *tag;
	struct wasm_exception *exception;
	struct wasm_instance *instance;
	int is_object;

	/* Only an object shows a body. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;

	/* A Module keeps the module it was made of. */
	module = wasm_api_module_of(value);
	if (module != NULL)
		return "Module";

	/* An Instance. */
	instance = wasm_instance_of_object(value);
	if (instance != NULL)
		return "Instance";

	/* A Memory. */
	memory = wasm_memory_of_object(value);
	if (memory != NULL)
		return "Memory";

	/* A Table. */
	table = wasm_table_of_object(value);
	if (table != NULL)
		return "Table";

	/* A Global. */
	variable = wasm_variable_of_object(value);
	if (variable != NULL)
		return "Global";

	/* A Tag, JSTag among them. */
	tag = wasm_tag_of_object(value);
	if (tag != NULL)
		return "Tag";

	/* An Exception. */
	exception = wasm_exception_of_object(value);
	if (exception != NULL)
		return "Exception";

	/* Succeeded: the value is none of WebAssembly's. */
	return NULL;
}

/*
 * Throws an error of a kind of the engine's with the message "<who>: <text>".
 *
 * Returns VM_THROWN, or ENOMEM when the message cannot be made; nothing is
 * thrown then.
 */
int
wasm_api_throw(
	struct vm_realm *realm,
	int kind,
	const char *who,
	const char *text)
{
	struct wb_buffer message;
	int status;

	/* The message of the two parts. */
	wb_buffer_init(&message);
	status = wb_buffer_printf(&message, "%s: %s", who, text);

	/* The error, thrown with it. */
	if (status == 0)
		status = vm_throw_error(realm, kind, wb_buffer_string(&message));
	wb_buffer_release(&message);

	/* Reports the throw, or why there is none. */
	return status;
}

/*
 * Reports why a value a script gives is no exception's reference: scripts see
 * none, so every value is refused, a null as a nullable type.
 */
const char *
wasm_api_exception_refusal(
	vm_value value)
{
	/* A null is told apart. */
	if (value == VM_VALUE_NULL)
		return "invalid type (ref null exn)";

	/* Succeeded: the reason for any other value. */
	return "invalid type (ref exn)";
}

/*
 * Asks the host whether the realm may compile a module from bytes, as a
 * Content-Security-Policy may forbid.  who heads the message of the refusal.
 * It may collect.  Returns 0, VM_THROWN with the CompileError the host threw,
 * or an errno value.
 */
int
wasm_api_allowed(
	struct vm_realm *realm,
	const char *who)
{
	int status;

	/* A host that checks nothing lets any bytes be compiled. */
	if (realm->compile_wasm == NULL)
		return 0;

	/* The host's answer. */
	status = realm->compile_wasm(realm, who);

	/* Reports whether the bytes may be compiled. */
	return status;
}

/*
 * Puts an enumerable function of a name on an object, a slot the collector
 * knows.  Returns 0, or an errno value.
 */
int
wasm_api_add_function(
	struct vm_realm *realm,
	const vm_value *holder,
	const char *name,
	unsigned length,
	vm_native native)
{
	struct vm_function *function;
	int status;

	/* The function, then its property. */
	status = js_builtin_function(realm, name, length, native, NULL, &function);
	if (status != 0)
		return status;
	status = js_builtin_value(realm, vm_object_of(*holder), name, vm_value_cell(function), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* Succeeded: the object has the function. */
	return 0;
}

/* Makes the namespace object with its tag, its functions, its classes (Module to Exception), JSTag and its error classes. */
static int
api_make_space(
	struct vm_realm *realm,
	vm_value *value)
{
	vm_value space;
	size_t mark;
	int status;

	/* A realm makes it once. */
	if (realm->intrinsics[VM_INTRINSIC_WASM_MODULE_PROTOTYPE] != NULL)
		return EINVAL;

	/* Keeps the object in a slot while it is filled. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &space);

	/* The object, a plain one. */
	status = vm_object_new(realm->heap, realm->object_prototype, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Its Symbol.toStringTag. */
	status = js_builtin_tag(realm, vm_object_of(space), "WebAssembly");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* compile, validate and instantiate, the first names scripts see. */
	status = wasm_api_install_async(realm, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Module. */
	status = wasm_api_install_module(realm, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Instance. */
	status = wasm_api_install_instance(realm, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The prototypes of what an instance exports beside functions. */
	status = api_store_prototype(realm, VM_INTRINSIC_WASM_MEMORY_PROTOTYPE, "WebAssembly.Memory");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = api_store_prototype(realm, VM_INTRINSIC_WASM_TABLE_PROTOTYPE, "WebAssembly.Table");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = api_store_prototype(realm, VM_INTRINSIC_WASM_GLOBAL_PROTOTYPE, "WebAssembly.Global");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = api_store_prototype(realm, VM_INTRINSIC_WASM_TAG_PROTOTYPE, "WebAssembly.Tag");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = api_store_prototype(realm, VM_INTRINSIC_WASM_EXCEPTION_PROTOTYPE, "WebAssembly.Exception");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Table, Memory, Global, Tag with JSTag and Exception, whose prototypes are those just made. */
	status = wasm_api_install_table(realm, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_install_memory(realm, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_install_global(realm, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_install_tag(realm, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = wasm_api_install_exception(realm, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* CompileError, LinkError and RuntimeError. */
	status = js_builtin_install_wasm_errors(realm, vm_object_of(space));
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* compileStreaming and instantiateStreaming, the last names, where the realm reads responses. */
	status = wasm_api_install_streaming(realm, &space);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The name's value. */
	*value = space;

	/* Succeeded: the object is whole. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Makes the prototype of the objects of one kind of body, with its Symbol.toStringTag, among the intrinsics. */
static int
api_store_prototype(
	struct vm_realm *realm,
	int which,
	const char *tag)
{
	vm_value prototype;
	size_t mark;
	int status;

	/* Keeps in a slot the prototype while its tag is put. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &prototype);

	/* The object, then its tag, then the realm keeps it. */
	status = vm_object_new(realm->heap, realm->object_prototype, &prototype);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_tag(realm, vm_object_of(prototype), tag);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	realm->intrinsics[which] = vm_object_of(prototype);

	/* Succeeded: the realm has the prototype. */
	return vm_pin_return(realm->heap, mark, 0);
}

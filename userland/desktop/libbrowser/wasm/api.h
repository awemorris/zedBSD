/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebAssembly object of scripts: its names, the Module, Instance, Table,
 * Memory, Global, Tag and Exception classes and JSTag, WebAssembly.validate,
 * compile and instantiate, compileStreaming and instantiateStreaming.
 * api.c makes the object at the first read of its name and throws its errors;
 * api-module.c is the Module class and the reading of a module a script gives;
 * api-instance.c is the Instance class, the reading of its imports and its
 * exports; api-table.c, api-memory.c and api-global.c are the Table, Memory
 * and Global classes; api-tag.c is the Tag class and JSTag, and
 * api-exception.c the Exception class; api-async.c is compile and instantiate
 * and their streaming forms, which answer with promises; api-function.c
 * converts values and makes the functions that cross between scripts and
 * WebAssembly.
 *
 * Scripts see the object unless the environment variable BROWSER_WASM is 0.
 */

#ifndef KEILAND_BROWSER_WASM_API_H
#define KEILAND_BROWSER_WASM_API_H

#include "wasm/compile-job.h"
#include "wasm/instance.h"

/* The most bytes a module of a script's may have: what is compiled where it is asked for stops the page for that long. */
#define WASM_API_MAX_BYTES	(64U * 1024U * 1024U)

/*
 * The fewest bytes that are compiled away from the page's thread: fewer take
 * less than the way there and back.
 */
#define WASM_API_LATER_BYTES	(16U * 1024U)

/* Tells whether scripts see the WebAssembly object, which BROWSER_WASM=0 hides; read once, any thread (api.c). */
int wasm_api_wanted(void);

/* Makes the WebAssembly object of a realm, for the first read of its name: 0, or an errno value (api.c). */
int wasm_api_make(struct vm_realm *realm, vm_value *value);

/* The name of the interface of an object of WebAssembly's ("Memory"), by the body inside, or NULL; no script runs (api.c). */
const char *wasm_api_kind(vm_value value);

/*
 * Makes the prototype an intrinsic of a realm names, when it is one of WebAssembly's that the realm has not made yet:
 * 0 (also for an intrinsic of another kind, which stays as it is), or an errno value, VM_THROWN or VM_TERMINATED.  It
 * runs no script (api.c).
 */
int wasm_api_intrinsic(struct vm_realm *realm, unsigned which);

/* Puts an enumerable function of a name on an object, a slot the collector knows: 0, or an errno value (api.c). */
int wasm_api_add_function(struct vm_realm *realm, const vm_value *holder, const char *name, unsigned length, vm_native native);

/* Puts Memory on the namespace object, a slot the collector knows: 0, or an errno value (api-memory.c). */
int wasm_api_install_memory(struct vm_realm *realm, const vm_value *space);

/* A count a script gives, 0 to 4294967295; name begins what is told of it ("Argument 0"); may run a script (api-memory.c). */
int wasm_api_count(struct vm_realm *realm, const char *who, const char *name, vm_value value, uint32_t *count);

/* Reads initial and maximum of a descriptor, a slot, each at most its bound; may run a script (api-memory.c). */
int wasm_api_limits(struct vm_realm *realm, const char *who, const vm_value *descriptor, uint32_t most_initial, uint32_t most_maximum, struct wasm_limits *limits);

/* Puts Table on the namespace object, a slot the collector knows: 0, or an errno value (api-table.c). */
int wasm_api_install_table(struct vm_realm *realm, const vm_value *space);

/*
 * A value of a script's as a reference of a type (funcref, externref or exnref): *reference is the function of WebAssembly's
 * inside, a null, or the value.  A value a funcref does not take, and any value for an exnref, throws a TypeError of who,
 * before and after around the reason (api-table.c).  It runs no script.
 */
int wasm_api_reference(struct vm_realm *realm, const char *who, const char *before, const char *after, uint8_t type, vm_value value, vm_value *reference);

/* Why a script's value is no exception's reference, which none is (api.c). */
const char *wasm_api_exception_refusal(vm_value value);

/* Puts Global on the namespace object, a slot the collector knows: 0, or an errno value (api-global.c). */
int wasm_api_install_global(struct vm_realm *realm, const vm_value *space);

/* Puts Tag and JSTag on the namespace object, a slot the collector knows: 0, or an errno value (api-tag.c). */
int wasm_api_install_tag(struct vm_realm *realm, const vm_value *space);

/*
 * Reads the length of an array-like object, a slot: a value whose text is an
 * array index; any other throws a TypeError of who with a text.  It may run a
 * script (api-tag.c).
 */
int wasm_api_array_length(struct vm_realm *realm, const char *who, const char *text, const vm_value *object, uint32_t *length);

/* Puts Exception on the namespace object, a slot the collector knows: 0, or an errno value (api-exception.c). */
int wasm_api_install_exception(struct vm_realm *realm, const vm_value *space);

/* Puts Module on the namespace object, a slot the collector knows: 0, or an errno value (api-module.c). */
int wasm_api_install_module(struct vm_realm *realm, const vm_value *space);

/* WebAssembly.validate (api-module.c). */
int wasm_api_validate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Asks the host whether the realm may compile a module from bytes: 0, VM_THROWN with a CompileError, or an errno value; may collect (api.c). */
int wasm_api_allowed(struct vm_realm *realm, const char *who);

/*
 * Reads and checks the module in the bytes of source, a value a script gave.
 * who heads the messages ("WebAssembly.Module()").  0 with a use of the
 * module, VM_THROWN, or an errno value.  It runs no script (api-module.c).
 */
int wasm_api_compile(struct vm_realm *realm, const char *who, vm_value source, struct wasm_shared_module **shared);

/* Throws the CompileError of what is wrong with a module's bytes: VM_THROWN, or an errno value (api-module.c). */
int wasm_api_compile_error(struct vm_realm *realm, const char *who, const struct wasm_error *error);

/*
 * Ends what a compiling the host took (realm->compile_wasm_later) was for,
 * once it is done: makes the Module, and the instance, and settles the
 * promise.  request is the body the host was given, a slot the collector
 * knows.  The host drops compiling after.  Returns 0, VM_TERMINATED or an
 * errno value (api-async.c).
 */
int wasm_api_compiled(struct vm_realm *realm, struct wasm_compiling *compiling, const vm_value *request);

/* Makes a Module object of a prototype, which takes the use of shared on success: 0, or an errno value (api-module.c). */
int wasm_api_module_new(struct vm_realm *realm, struct wasm_shared_module *shared, struct vm_object *prototype, vm_value *result);

/* Reports the module of a Module object, or NULL (api-module.c). */
struct wasm_shared_module *wasm_api_module_of(vm_value value);

/* A new Module object of the realm's own class, which shares the module of another (a slot): 0 or an errno value (api-module.c). */
int wasm_api_module_copy(struct vm_realm *realm, struct wasm_shared_module *shared, vm_value *result);

/* Throws an error of a kind of the engine's (enum vm_error_kind) with "<who>: <text>": VM_THROWN or ENOMEM (api.c). */
int wasm_api_throw(struct vm_realm *realm, int kind, const char *who, const char *text);

/* A value of a script's as one of WebAssembly's type: *number or *reference is written; may run a script (api-function.c). */
int wasm_api_from_js(struct vm_realm *realm, uint8_t type, vm_value value, uint64_t *number, vm_value *reference);

/* The value scripts see of one of WebAssembly's type; may collect, runs no script (api-function.c). */
int wasm_api_to_js(struct vm_realm *realm, uint8_t type, uint64_t number, vm_value reference, vm_value *result);

/* The function scripts see of a function of WebAssembly's, made the first time; function is a slot (api-function.c). */
int wasm_api_function(struct vm_realm *realm, const vm_value *function, vm_value *result);

/* The function of WebAssembly's inside one scripts see, or VM_VALUE_EMPTY for any other value (api-function.c). */
vm_value wasm_api_function_inside(vm_value value);

/* A function of WebAssembly's that calls a function of a script's, for an import; index is its number in the module (api-function.c). */
int wasm_api_import_function(struct vm_realm *realm, uint32_t type_number, uint32_t index, const vm_value *callee, vm_value *result);

/* The object scripts see of a memory's, a table's, a global's or a tag's body, made the first time; body is a slot (api-instance.c). */
int wasm_api_store_object(struct vm_realm *realm, const vm_value *body, vm_value *result);

/* Puts Instance on the namespace object, a slot the collector knows: 0, or an errno value (api-instance.c). */
int wasm_api_install_instance(struct vm_realm *realm, const vm_value *space);

/* Puts compile, validate and instantiate on the namespace object, a slot the collector knows: 0, or an errno value (api-async.c). */
int wasm_api_install_async(struct vm_realm *realm, const vm_value *space);

/* Puts compileStreaming and instantiateStreaming on the namespace object, a slot the collector knows, in a realm whose host reads responses: 0, or an errno value (api-async.c). */
int wasm_api_install_streaming(struct vm_realm *realm, const vm_value *space);

#if VM_HEAP_NEW

/* The imports of a module as read from an object, one value each, kept by a body the collector visits. */
struct wasm_api_imports {
	struct vm_native native;
	vm_value *values;
	uint32_t count;
};

#endif

/* Reads the imports of a module from object, a slot, into a new body whose value goes to result, a pinned slot (api-instance.c). */
int wasm_api_read_imports(struct vm_realm *realm, const char *who, const struct wasm_shared_module *shared, const vm_value *object, vm_value *result);

/* Makes an instance of imports already read, runs its start function, and makes its object of the prototype with its exports (api-instance.c). */
int wasm_api_instance_new(struct vm_realm *realm, const char *who, struct wasm_shared_module *shared, const vm_value *imports, struct vm_object *prototype, vm_value *result);

#endif

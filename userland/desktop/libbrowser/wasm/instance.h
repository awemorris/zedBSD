/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Instances of WebAssembly: a module that instances share, the making of an
 * instance from it and its imports, its exports, the functions of the
 * embedder's that a module imports, and the errors these report.
 *
 * instance.c makes instances, host.c is what the virtual machine asks of them
 * while their code runs (vm/raw.h), and errors.c throws.  The bodies are those
 * of the heap of vm/cell.h.
 *
 * What the code does not check, the edge does: the values a module imports are
 * checked here (a table or a global of functions holds only null and functions
 * of WebAssembly's, a tag has the declared type), and so are the references a function of the embedder's
 * gives.  An embedder that writes into a table or a global, or passes
 * references to vm_raw_call, gives only values of the right type.  An i32 or
 * f32 it passes or gives is in the low 32 bits of its 64.
 */

#ifndef KEILAND_BROWSER_WASM_INSTANCE_H
#define KEILAND_BROWSER_WASM_INSTANCE_H

#include "vm/raw.h"
#include "wasm/module.h"

#include <stdint.h>

/*
 * A module that instances share: the module, and the number of each of its
 * types in the process.  It is freed when the last of its users releases it.
 */
struct wasm_shared_module {
	struct wasm_module *module;
	uint32_t *type_numbers;
	int uses;
};

/* What a function of the embedder's that a module imports does: 0, VM_THROWN or an errno. */
typedef int (*wasm_host_call)(struct vm_realm *realm, vm_value callee, struct vm_raw_values arguments, struct vm_raw_values results);

/* The kinds of errors WebAssembly throws. */
enum wasm_error_kind {
	WASM_ERROR_COMPILE,
	WASM_ERROR_LINK,
	WASM_ERROR_RUNTIME
};

#if VM_HEAP_NEW

/* What is left of a segment of elements: its references, or none once it was dropped. */
struct wasm_segment {
	vm_value *items;
	uint32_t count;
};

/*
 * The body of an instance, or of a function of the embedder's that a module
 * imports (which has no module): the loop's part, then what it reaches.  The
 * functions' data refer to it, and they keep it alive.  The arrays are
 * outside the heap and are freed with it.
 */
struct wasm_instance {
	struct vm_raw_instance raw;	/* first: the loop reads it */
	struct wasm_shared_module *shared;	/* NULL for a function of the embedder's */
	vm_value memory;		/* the memory's body, or VM_VALUE_EMPTY */
	vm_value exports;		/* the object of the exports scripts see, or VM_VALUE_EMPTY */
	vm_value *table_values;		/* the bodies of the tables */
	vm_value *global_values;	/* and of the globals */
	vm_value *tag_values;		/* and of the tags */
	struct wasm_segment *elements;	/* what is left of each segment of elements */
	uint8_t *data_dropped;		/* set for a segment of data that was dropped */

	/* A function of the embedder's: what it does, what it is told, and its type. */
	wasm_host_call call;
	vm_value callee;
	uint32_t type_number;
	uint64_t shape;

	/* A bit for each of its reference results that may be any value; the others are functions or null. */
	uint32_t any_results[(WASM_MAX_RESULTS + 31U) / 32U];
};

/* What the loop asks of the instances of this part (host.c). */
extern const struct vm_raw_host wasm_instance_host;

/* Makes a body with no module, all empty, in a slot the caller pinned (instance.c). */
int wasm_instance_body_new(struct vm_heap *heap, vm_value *result);

/* Fills functions[index] of an instance with its function when it is not there; may collect (host.c). */
int wasm_instance_function(struct vm_realm *realm, struct wasm_instance *instance, uint32_t index);

/* Tells whether a value is a function of WebAssembly's (instance.c). */
int wasm_value_is_function(vm_value value);

/* The body of the instance an object a script sees shows, or NULL (instance.c). */
struct wasm_instance *wasm_instance_of_object(vm_value value);

#endif

/* Takes a module, which wasm_module_check passed, to be shared: 0, or an errno value (the module stays the caller's). */
int wasm_module_share(struct wasm_module *module, struct wasm_shared_module **shared);

/* Takes one more use of a shared module; any thread. */
void wasm_shared_module_keep(struct wasm_shared_module *shared);

/* Gives up one use of a shared module, and frees it with the last.  NULL does nothing. */
void wasm_shared_module_release(struct wasm_shared_module *shared);

/* Makes a function of the embedder's of a function type, to be imported (host.c). */
int wasm_host_function_new(struct vm_realm *realm, uint32_t type_number, uint64_t shape, wasm_host_call call, vm_value callee, vm_value *result);

/*
 * Makes an instance.  imports has a value for each import of the module, in
 * slots the collector knows: a function of WebAssembly's, or the body of a
 * table, a memory, a global or a tag.  Runs the start function.  Returns 0,
 * VM_THROWN with a LinkError, a RuntimeError or what start threw, or ENOMEM.
 */
int wasm_instance_new(struct vm_realm *realm, struct wasm_shared_module *shared, const vm_value *imports, vm_value *result);

/* The same, with who heading the messages of the errors it throws ("WebAssembly.Instance()"). */
int wasm_instance_new_for(struct vm_realm *realm, const char *who, struct wasm_shared_module *shared, const vm_value *imports, vm_value *result);

/* Throws the LinkError of one of a module's imports: who, its number and names, then text: VM_THROWN or ENOMEM (instance.c). */
int wasm_instance_link_error(struct vm_realm *realm, const char *who, const struct wasm_module *module, uint32_t number, const char *text);

/* The value of an export, by its place in the module's list; a function's is made now. */
int wasm_instance_export(struct vm_realm *realm, const vm_value *instance, uint32_t index, vm_value *result);

/* Throws the error of a kind (the realm's class, or else an Error of that name) with the message: VM_THROWN, or ENOMEM (errors.c). */
int wasm_throw(struct vm_realm *realm, enum wasm_error_kind kind, const char *message);

#endif

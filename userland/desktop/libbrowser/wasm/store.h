/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What instances of WebAssembly keep and share between them: memories, tables,
 * globals and tags, and the process's number of each function type; and the
 * exceptions of tags.
 *
 * The bodies are those of the heap of vm/cell.h.  Those of memories, tables,
 * globals and tags are shared (not owned by an object): an instance refers to
 * them as to any value, and so may a JavaScript object later.  An exception's
 * is owned by the object that shows it.  Each function that gives back a body
 * gives the value of its cell, which the caller pins.  Only wasm_exception_new
 * collects.
 */

#ifndef KEILAND_BROWSER_WASM_STORE_H
#define KEILAND_BROWSER_WASM_STORE_H

#include "vm/raw.h"
#include "wasm/module.h"

#include <stddef.h>
#include <stdint.h>

/* The most pages a memory can have here, and the most a machine of 32-bit addresses reserves without being asked for more. */
#define WASM_MEMORY_MAX_PAGES	32768U
#define WASM_MEMORY_PAGES_32	4096U

#if VM_HEAP_NEW

/* The bytes of a memory, outside the heap, and how many things use them. */
struct wasm_memory_block {
	struct vm_raw_memory raw;	/* first: instances point here */
	size_t reserved;
	uint32_t pages;
	uint32_t most;			/* pages it may grow to */
	uint32_t uses;
};

/* A memory: the body that uses a block. */
struct wasm_memory {
	struct vm_native native;
	struct wasm_memory_block *block;
	vm_value buffer;		/* the ArrayBuffer over the block scripts were given, or VM_VALUE_EMPTY */
	uint32_t maximum;		/* what was declared, WASM_NONE for none */
	size_t told;			/* bytes outside the heap it told the collector of */
};

/* A table: its items are outside the heap, room of them allocated. */
struct wasm_table {
	struct vm_raw_table raw;
	uint8_t type;
	uint32_t maximum;		/* WASM_NONE for none */
	uint32_t room;
	size_t told;			/* bytes outside the heap it told the collector of */
};

/* A global variable: 64 bits of a number, or one reference. */
struct wasm_variable {
	struct vm_native native;
	uint64_t bits;
	vm_value reference;
	uint8_t type;
	uint8_t changes;
};

/* A tag: what tells exceptions apart is which body it is. */
struct wasm_tag_body {
	struct vm_native native;
	uint32_t type_number;		/* the process's number of its function type, which gives nothing */
	uint32_t numbers;		/* what an exception carries of each kind */
	uint32_t references;
	uint8_t script;			/* the tag of whatever a script throws (WebAssembly.JSTag) */
};

/* What an object of an exception holds: its tag, then its numbers and its references behind the body. */
struct wasm_exception {
	struct vm_native native;
	vm_value tag;
	uint32_t numbers;
	uint32_t references;
};

int wasm_memory_new(struct vm_heap *heap, struct wasm_limits limits, vm_value *result);
int64_t wasm_memory_grow(struct vm_heap *heap, struct wasm_memory *memory, uint32_t pages);
void wasm_memory_block_keep(struct wasm_memory_block *block);
void wasm_memory_block_release(struct wasm_memory_block *block);

int wasm_table_new(struct vm_heap *heap, uint8_t type, struct wasm_limits limits, vm_value first, vm_value *result);
int wasm_table_get(const struct wasm_table *table, uint32_t index, vm_value *value);
int wasm_table_set(struct vm_heap *heap, struct wasm_table *table, uint32_t index, vm_value value);
int64_t wasm_table_grow(struct vm_heap *heap, struct wasm_table *table, uint32_t count, vm_value value);
int wasm_table_fill(struct vm_heap *heap, struct wasm_table *table, uint32_t index, uint32_t count, vm_value value);
int wasm_table_copy(struct vm_heap *heap, struct wasm_table *to, uint32_t to_index, const struct wasm_table *from, uint32_t from_index, uint32_t count);
int wasm_table_init(struct vm_heap *heap, struct wasm_table *to, uint32_t to_index, const vm_value *values, uint32_t count);

int wasm_variable_new(struct vm_heap *heap, uint8_t type, uint8_t changes, uint64_t bits, vm_value reference, vm_value *result);

int wasm_tag_new(struct vm_heap *heap, uint32_t type_number, int script, vm_value *result);

/*
 * Makes the object of an exception of a tag, both in slots the collector
 * knows, with numbers of zero and references of null, for the caller to write
 * before anything else allocates.  Returns 0, ENOMEM or another errno value.
 */
int wasm_exception_new(struct vm_realm *realm, const vm_value *tag, const vm_value *prototype, vm_value *result);

/* The body of an exception's object, or NULL for any other value. */
struct wasm_exception *wasm_exception_of_object(vm_value value);

/* Where an exception's numbers and references are, behind its body. */
uint64_t *wasm_exception_numbers(struct wasm_exception *exception);
vm_value *wasm_exception_references(struct wasm_exception *exception);

/* Each reports the body when the value is one, or NULL. */
struct wasm_memory *wasm_memory_of(vm_value value);
struct wasm_table *wasm_table_of(vm_value value);
struct wasm_variable *wasm_variable_of(vm_value value);
struct wasm_tag_body *wasm_tag_of(vm_value value);

/* Each reports the body of the object a script sees, or NULL. */
struct wasm_memory *wasm_memory_of_object(vm_value value);
struct wasm_table *wasm_table_of_object(vm_value value);
struct wasm_variable *wasm_variable_of_object(vm_value value);
struct wasm_tag_body *wasm_tag_of_object(vm_value value);

#endif

/* One function type of the process's: its bytes (the parameters, then the results), which last as long as the process. */
struct wasm_function_type {
	const uint8_t *types;
	uint32_t parameters;
	uint32_t results;
	uint8_t closed;		/* a parameter or result has no value scripts see (exnref, v128) */
};

/* The process's number of a function type (types.c); any thread. */
int wasm_type_number(const uint8_t *types, uint32_t parameters, uint32_t results, uint32_t *number);

/* Reports the type of a number wasm_type_number gave, without a lock: 0, or EINVAL (types.c); any thread. */
int wasm_type_of(uint32_t number, struct wasm_function_type *type);

#endif

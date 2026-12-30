/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Tables and globals of WebAssembly: not made yet. */

#include "wasm/store.h"

#include <errno.h>

int
wasm_table_new(
	struct vm_heap *heap,
	uint8_t type,
	struct wasm_limits limits,
	vm_value first,
	vm_value *result)
{
	(void)heap;
	(void)type;
	(void)limits;
	(void)first;
	*result = VM_VALUE_UNDEFINED;
	return ENOSYS;
}

int
wasm_table_get(
	const struct wasm_table *table,
	uint32_t index,
	vm_value *value)
{
	(void)table;
	(void)index;
	*value = VM_VALUE_UNDEFINED;
	return ENOSYS;
}

int
wasm_table_set(
	struct vm_heap *heap,
	struct wasm_table *table,
	uint32_t index,
	vm_value value)
{
	(void)heap;
	(void)table;
	(void)index;
	(void)value;
	return ENOSYS;
}

int64_t
wasm_table_grow(
	struct vm_heap *heap,
	struct wasm_table *table,
	uint32_t count,
	vm_value value)
{
	(void)heap;
	(void)table;
	(void)count;
	(void)value;
	return -1;
}

int
wasm_table_fill(
	struct vm_heap *heap,
	struct wasm_table *table,
	uint32_t index,
	uint32_t count,
	vm_value value)
{
	(void)heap;
	(void)table;
	(void)index;
	(void)count;
	(void)value;
	return ENOSYS;
}

int
wasm_table_copy(
	struct vm_heap *heap,
	struct wasm_table *to,
	uint32_t to_index,
	const struct wasm_table *from,
	uint32_t from_index,
	uint32_t count)
{
	(void)heap;
	(void)to;
	(void)to_index;
	(void)from;
	(void)from_index;
	(void)count;
	return ENOSYS;
}

int
wasm_table_init(
	struct vm_heap *heap,
	struct wasm_table *to,
	uint32_t to_index,
	const vm_value *values,
	uint32_t count)
{
	(void)heap;
	(void)to;
	(void)to_index;
	(void)values;
	(void)count;
	return ENOSYS;
}

int
wasm_variable_new(
	struct vm_heap *heap,
	uint8_t type,
	uint8_t changes,
	uint64_t bits,
	vm_value reference,
	vm_value *result)
{
	(void)heap;
	(void)type;
	(void)changes;
	(void)bits;
	(void)reference;
	*result = VM_VALUE_UNDEFINED;
	return ENOSYS;
}

struct wasm_table *
wasm_table_of(
	vm_value value)
{
	(void)value;
	return NULL;
}

struct wasm_variable *
wasm_variable_of(
	vm_value value)
{
	(void)value;
	return NULL;
}

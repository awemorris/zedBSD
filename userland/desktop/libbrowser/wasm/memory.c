/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* A memory of WebAssembly: not made yet. */

#include "wasm/store.h"

#include <errno.h>

int
wasm_memory_new(
	struct vm_heap *heap,
	struct wasm_limits limits,
	vm_value *result)
{
	(void)heap;
	(void)limits;
	*result = VM_VALUE_UNDEFINED;
	return ENOSYS;
}

int64_t
wasm_memory_grow(
	struct vm_heap *heap,
	struct wasm_memory *memory,
	uint32_t pages)
{
	(void)heap;
	(void)memory;
	(void)pages;
	return -1;
}

void
wasm_memory_block_release(
	struct wasm_memory_block *block)
{
	(void)block;
}

struct wasm_memory *
wasm_memory_of(
	vm_value value)
{
	(void)value;
	return NULL;
}

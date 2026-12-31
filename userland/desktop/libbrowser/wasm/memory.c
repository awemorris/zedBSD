/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A memory of WebAssembly: a block of bytes that is outside the heap, and the
 * body that uses it.
 *
 * The block reserves the address space for every page it may ever have and
 * commits only the pages in use, so that growing never moves a byte and every
 * instance that has the block sees the new pages.  It counts its users: the
 * address space goes back when the last one releases it.
 *
 * A script is given the bytes as an ArrayBuffer over the block, which is a
 * user of it of its own.  The body keeps that buffer until the memory grows;
 * then it is detached and the next read of Memory.buffer makes another over
 * the new size.  The address never moves, so a native function that took it
 * before the detach can only reach bytes the block still has.
 *
 * The collector is told of the committed bytes, so that they bring a
 * collection nearer.  A machine with 32-bit addresses reserves less to begin
 * with, and a memory there cannot grow past what it reserved.
 */

#include "wasm/store.h"
#include "base/os-system.h"
#include "js/builtin.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>

static void memory_visit(struct vm_visitor *visitor, struct vm_cell *cell);
static void memory_finalize(struct vm_heap *heap, struct vm_native *native);
static size_t memory_external(const struct vm_native *native);
static int memory_reserve(struct wasm_memory_block *block, uint32_t minimum, uint32_t most);
static void memory_tell(struct vm_heap *heap, struct wasm_memory *memory, size_t bytes);
static void memory_forget_buffer(struct vm_heap *heap, struct wasm_memory *memory);

/* A memory's body: the slot of its ArrayBuffer, and a finalize that gives up its block. */
static const struct vm_native_class memory_class = {
	{ "wasm-memory", memory_visit, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	memory_finalize,
	memory_external,
	0U
};

/*
 * Makes a memory of limits.minimum pages, all zero, that may grow to
 * limits.maximum (or to WASM_MEMORY_MAX_PAGES without one).
 *
 * Gives back the body's value in result and returns 0, or EINVAL for a
 * maximum below the minimum, or ENOMEM; on a failure result is undefined.
 */
int
wasm_memory_new(
	struct vm_heap *heap,
	struct wasm_limits limits,
	vm_value *result)
{
	struct wasm_memory_block *block;
	struct wasm_memory *memory;
	struct vm_native *native;
	uint32_t most;
	int error;

	/* Nothing is made yet. */
	*result = VM_VALUE_UNDEFINED;

	/* No memory starts larger than one can be here, and no maximum is below the start. */
	if (limits.minimum > WASM_MEMORY_MAX_PAGES)
		return ENOMEM;
	if (limits.maximum != WASM_NONE && limits.maximum < limits.minimum)
		return EINVAL;

	/* The pages it may grow to, as far as this implementation goes. */
	most = WASM_MEMORY_MAX_PAGES;
	if (limits.maximum != WASM_NONE && limits.maximum < most)
		most = limits.maximum;

	/* The block, with its first user. */
	block = calloc(1, sizeof(*block));
	if (block == NULL)
		return ENOMEM;
	block->uses = 1U;

	/* Its address space and its first pages. */
	error = memory_reserve(block, limits.minimum, most);
	if (error != 0) {
		free(block);
		return error;
	}

	/* The body that uses it; the block goes back without one. */
	native = vm_native_new(heap, &memory_class, sizeof(*memory));
	if (native == NULL) {
		wasm_memory_block_release(block);
		return ENOMEM;
	}

	/* What the body knows, and what the collector is told of. */
	memory = (struct wasm_memory *)(void *)native;
	memory->block = block;
	memory->buffer = VM_VALUE_EMPTY;
	memory->maximum = limits.maximum;
	memory_tell(heap, memory, (size_t)block->pages * WASM_PAGE_SIZE);

	/* Succeeded: the value of the body. */
	*result = vm_value_cell(native);
	return 0;
}

/*
 * Grows a memory by pages pages, all zero.
 *
 * Returns the number of pages it had before, or -1 when it cannot have so
 * many or the system refuses to commit them; then nothing changes.  A success
 * detaches the ArrayBuffer of the memory, even one that grew by nothing.
 */
int64_t
wasm_memory_grow(
	struct vm_heap *heap,
	struct wasm_memory *memory,
	uint32_t pages)
{
	struct wasm_memory_block *block;
	uint32_t before;
	size_t added;
	int error;

	/* Growing by nothing changes no size, but the old buffer goes as after any growth. */
	block = memory->block;
	before = block->pages;
	if (pages == 0U) {
		memory_forget_buffer(heap, memory);
		return (int64_t)before;
	}

	/* The sum is taken in 64 bits, for the count may be any. */
	if ((uint64_t)before + (uint64_t)pages > (uint64_t)block->most)
		return -1;

	/* The new pages of the reserved space; they read as zero. */
	added = (size_t)pages * WASM_PAGE_SIZE;
	error = wb_os_commit(block->raw.bytes, (size_t)before * WASM_PAGE_SIZE, added);
	if (error != 0)
		return -1;

	/* What the loop reads, and what the collector is told of. */
	block->pages = before + pages;
	block->raw.size = (uint64_t)block->pages * WASM_PAGE_SIZE;
	memory_tell(heap, memory, added);

	/* The buffer of the old size goes; nothing collects from the commit to here. */
	memory_forget_buffer(heap, memory);

	/* Succeeded: the size before. */
	return (int64_t)before;
}

/*
 * Takes one more use of a block, which wasm_memory_block_release gives up.
 * Any thread.
 */
void
wasm_memory_block_keep(
	struct wasm_memory_block *block)
{
	/* The caller has a use already, so the block is here to be counted. */
	portable_atomic_fetch_add(&block->uses, 1U, PORTABLE_RELAXED);
}

/*
 * Gives up one use of a block, and the block's address space with it when that
 * was the last.  NULL does nothing.
 */
void
wasm_memory_block_release(
	struct wasm_memory_block *block)
{
	uint32_t uses;

	/* There is none. */
	if (block == NULL)
		return;

	/* The others still use it; they may be on other threads. */
	uses = portable_atomic_fetch_sub(&block->uses, 1U, PORTABLE_ACQ_REL);
	if (uses != 1U)
		return;

	/* The last: the address space (none for a memory that can have no page) and the block. */
	wb_os_release(block->raw.bytes, block->reserved);
	free(block);
}

/* Reports the body of the memory an object a script sees shows, or NULL. */
struct wasm_memory *
wasm_memory_of_object(
	vm_value value)
{
	struct vm_native *native;

	/* The body of the object, when it is of the class. */
	native = vm_native_of(value, &memory_class);
	if (native == NULL)
		return NULL;

	/* It is the body. */
	return (struct wasm_memory *)(void *)native;
}

/* Reports the memory body a value is, or NULL. */
struct wasm_memory *
wasm_memory_of(
	vm_value value)
{
	struct vm_cell *cell;
	int is_cell;

	/* A number or a constant is no body. */
	is_cell = vm_value_is_cell(value);
	if (!is_cell)
		return NULL;

	/* A cell of another type is not one either. */
	cell = vm_value_as_cell(value);
	if (cell->type != &memory_class.cell)
		return NULL;

	/* It is the body. */
	return (struct wasm_memory *)(void *)cell;
}

/* Visits the ArrayBuffer of a memory's body. */
static void
memory_visit(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct wasm_memory *memory;

	/* The one slot; a body that is all zero holds nothing there. */
	memory = (struct wasm_memory *)(void *)cell;
	vm_visit_value(visitor, &memory->buffer);
}

/* Gives up the block of a dead body, and takes back what the collector was told. */
static void
memory_finalize(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct wasm_memory *memory;

	/* A body that is all zero was told of nothing and has no block. */
	memory = (struct wasm_memory *)(void *)native;
	if (memory->told != 0U)
		vm_heap_external(heap, -(ptrdiff_t)memory->told);
	wasm_memory_block_release(memory->block);
}

/* Reports the bytes outside the heap that a body keeps. */
static size_t
memory_external(
	const struct vm_native *native)
{
	const struct wasm_memory *memory;

	/* Those it told of. */
	memory = (const struct wasm_memory *)(const void *)native;
	return memory->told;
}

/*
 * Reserves the address space of a block that may grow to most pages and has
 * minimum of them now, and commits those.
 *
 * A reservation that the system refuses is tried again at half the size, down
 * to the pages the memory starts with (or one).  Returns 0, or ENOMEM with
 * nothing held.
 */
static int
memory_reserve(
	struct wasm_memory_block *block,
	uint32_t minimum,
	uint32_t most)
{
	void *bytes;
	uint32_t pages;
	uint32_t least;
	int error;

	/* A machine with 32-bit addresses starts with less, unless the memory starts larger. */
	pages = most;
	if (sizeof(void *) == 4U && pages > WASM_MEMORY_PAGES_32) {
		pages = WASM_MEMORY_PAGES_32;
		if (pages < minimum)
			pages = minimum;
	}

	/* A memory that can never hold a page reserves nothing. */
	if (pages == 0U)
		return 0;

	/* The fewest pages that are worth a reservation. */
	least = minimum;
	if (least == 0U)
		least = 1U;

	/* Halves until the system gives the space. */
	for (;;) {
		error = wb_os_reserve((size_t)pages * WASM_PAGE_SIZE, &bytes);
		if (error == 0)
			break;
		if (pages == least)
			return ENOMEM;
		pages /= 2U;
		if (pages < least)
			pages = least;
	}

	/* The pages it starts with; the system may refuse to commit them. */
	if (minimum != 0U) {
		error = wb_os_commit(bytes, 0U, (size_t)minimum * WASM_PAGE_SIZE);
		if (error != 0) {
			wb_os_release(bytes, (size_t)pages * WASM_PAGE_SIZE);
			return ENOMEM;
		}
	}

	/* What the block holds: it may not grow past what was reserved. */
	block->raw.bytes = bytes;
	block->raw.size = (uint64_t)minimum * WASM_PAGE_SIZE;
	block->reserved = (size_t)pages * WASM_PAGE_SIZE;
	block->pages = minimum;
	block->most = pages;

	/* Succeeded: the block holds its space. */
	return 0;
}

/* Adds bytes to what a body keeps outside the heap, up to the most the heap can be told of. */
static void
memory_tell(
	struct vm_heap *heap,
	struct wasm_memory *memory,
	size_t bytes)
{
	size_t room;

	/* The heap counts a change in a signed number, which 2 GiB of a 32-bit machine would not fit. */
	room = (size_t)PTRDIFF_MAX - memory->told;
	if (bytes > room)
		bytes = room;

	/* Nothing to tell of. */
	if (bytes == 0U)
		return;

	/* The body keeps them until it dies. */
	memory->told += bytes;
	vm_heap_external(heap, (ptrdiff_t)bytes);
}

/*
 * Detaches the ArrayBuffer of a memory, if it gave one, and forgets it.  A
 * detach of lent bytes neither allocates nor collects.
 */
static void
memory_forget_buffer(
	struct vm_heap *heap,
	struct wasm_memory *memory)
{
	vm_value buffer;

	/* No script has read the buffer since the last growth. */
	if (memory->buffer == VM_VALUE_EMPTY)
		return;

	/* The views reach nothing from now on, and the next read makes a new buffer. */
	buffer = vm_value_newest(memory->buffer);
	js_typed_detach(heap, buffer);
	memory->buffer = VM_VALUE_EMPTY;
}

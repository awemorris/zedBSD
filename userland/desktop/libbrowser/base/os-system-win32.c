/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system services of the operating-system layer on Windows.
 */

#include "base/os-system.h"
#include "base/os-win32.h"
#include "base/base.h"

#include <windows.h>
#include <bcrypt.h>

#include <errno.h>
#include <limits.h>
#include <malloc.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* The largest alignment wb_os_aligned_alloc accepts, in bytes. */
#define OS_ALIGNMENT_MAX	65536U


/* The first size, in UTF-16 units, of the buffer that receives the path of the running program. */
#define OS_MODULE_PATH_START	260U

/* The largest size, in UTF-16 units, the buffer for the path of the running program grows to. */
#define OS_MODULE_PATH_LIMIT	65536U

/* The suffix after the directory of the running program, where the bundled data lives. */
#define OS_DATA_SUFFIX		L"\\share"

/* The error of a process whose policy (Arbitrary Code Guard) refuses executable memory, where the headers lack it. */
#ifndef ERROR_DYNAMIC_CODE_BLOCKED
#define ERROR_DYNAMIC_CODE_BLOCKED	1655L
#endif

/* The error of a commit beyond the system's commit limit, where the headers lack it. */
#ifndef ERROR_COMMITMENT_LIMIT
#define ERROR_COMMITMENT_LIMIT	1455L
#endif

/* The pages a hint for a reservation near an address is a multiple of (a multiple of the allocation granularity). */
#define OS_CODE_GRANULE_PAGES	64U

/* The machine whose functions a table of the program's describes to the system's unwinder. */
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC)
#define OS_CODE_UNWIND		1
#endif

#ifdef OS_CODE_UNWIND

/* The fewest bytes of a block one entry of its table stands for, which bounds the entries. */
#define OS_UNWIND_FUNCTION_MIN	64U

/* The alignment of a function's unwind data. */
#define OS_UNWIND_ALIGN		4U

/*
 * The system's functions of the tables that grow, looked up by name so that
 * neither the headers' version nor a library to link matters.
 * Values referenced: Microsoft, Win32 API reference
 * (RtlAddGrowableFunctionTable, RtlGrowFunctionTable,
 * RtlDeleteGrowableFunctionTable; winnt.h, exported by ntdll.dll).
 */
typedef DWORD (NTAPI *os_unwind_add)(PVOID *table, PRUNTIME_FUNCTION entries, DWORD count, DWORD capacity, ULONG_PTR begin, ULONG_PTR end);
typedef VOID (NTAPI *os_unwind_grow)(PVOID table, DWORD count);
typedef VOID (NTAPI *os_unwind_delete)(PVOID table);

/* A block's table: the entries, in address space of their own that is committed as they come, and the system's handle of it. */
struct wb_os_code_unwind {
	os_unwind_add add;
	os_unwind_grow grow;
	os_unwind_delete remove;
	void *handle;			/* the system's; NULL when it would not take the table again (closed to adds) */
	unsigned char *base;		/* the block */
	size_t size;
	RUNTIME_FUNCTION *entries;	/* capacity of them reserved */
	size_t committed;		/* their bytes that are committed */
	DWORD capacity;
	DWORD count;			/* the entries the system was told of */
};

#endif

/*
 * Allocates memory whose address is a multiple of alignment.
 *
 * The block is released with wb_os_aligned_free.
 */
int
wb_os_aligned_alloc(
	size_t alignment,
	size_t size,
	void **memory)
{
	void *block;

	/* Refuses a call that names no place for the block. */
	if (memory == NULL)
		return EINVAL;

	/* Leaves the output in its failure state until the allocation has worked. */
	*memory = NULL;

	/* Refuses an empty block. */
	if (size == 0)
		return EINVAL;

	/* Refuses an alignment below a pointer's or above the largest the layer offers. */
	if (alignment < sizeof(void *) || alignment > OS_ALIGNMENT_MAX)
		return EINVAL;

	/* Refuses an alignment that is not a power of two. */
	if ((alignment & (alignment - 1U)) != 0)
		return EINVAL;

	/* Allocates the block at the alignment. */
	block = _aligned_malloc(size, alignment);
	if (block == NULL)
		return ENOMEM;

	/* Hands the block to the caller. */
	*memory = block;

	/* Succeeded: the caller owns the block. */
	return 0;
}

/*
 * Frees a block from wb_os_aligned_alloc.
 */
void
wb_os_aligned_free(
	void *memory)
{
	/* Does nothing for no block. */
	if (memory == NULL)
		return;

	/* A block from _aligned_malloc is released with _aligned_free. */
	_aligned_free(memory);
}

/*
 * Reserves address space with no access, which carries no commit charge.
 */
int
wb_os_reserve(
	size_t size,
	void **memory)
{
	void *block;

	/* Refuses a call that names no place for the block. */
	if (memory == NULL)
		return EINVAL;

	/* Leaves the output in its failure state until the reservation has worked. */
	*memory = NULL;

	/* Refuses an empty block. */
	if (size == 0)
		return EINVAL;

	/* Reserves the range; the system rounds it to whole pages. */
	block = VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
	if (block == NULL)
		return ENOMEM;

	/* Hands the block to the caller. */
	*memory = block;

	/* Succeeded: the caller owns the block. */
	return 0;
}

/*
 * Commits bytes of a reserved block.
 */
int
wb_os_commit(
	void *memory,
	size_t offset,
	size_t size)
{
	/* Refuses no block and no bytes. */
	if (memory == NULL || size == 0)
		return EINVAL;

	/* Commits the pages the bytes touch; pages already committed stay as they are. */
	if (VirtualAlloc((char *)memory + offset, size, MEM_COMMIT, PAGE_READWRITE) == NULL)
		return ENOMEM;

	/* Succeeded: the bytes are usable. */
	return 0;
}

/*
 * Releases a reserved block.
 */
void
wb_os_release(
	void *memory,
	size_t size)
{
	/* A whole reservation is released by its base with no size. */
	(void)size;
	if (memory == NULL)
		return;
	(void)VirtualFree(memory, 0, MEM_RELEASE);
}

/*
 * Maps the error of a failed call on code memory (GetLastError) to the
 * layer's value: EACCES for a refusal of the process's policy, ENOMEM for a
 * shortage, EINVAL for anything else (an address outside a reservation).
 */
static int
os_code_error(
	DWORD code)
{
	int error;

	/* The process's policy refuses executable memory. */
	if (code == (DWORD)ERROR_DYNAMIC_CODE_BLOCKED)
		return EACCES;

	/* The system's commit limit is a shortage like any other. */
	if (code == (DWORD)ERROR_COMMITMENT_LIMIT)
		return ENOMEM;

	/* The layer's mapping, kept to the values the code memory functions give. */
	error = wb_os_error_from_system(code);
	if (error == EACCES || error == ENOMEM)
		return error;
	return EINVAL;
}

/*
 * Tells the system's page size.
 */
static size_t
os_page_size(void)
{
	SYSTEM_INFO info;

	/* The size the system reports. */
	GetSystemInfo(&info);
	return (size_t)info.dwPageSize;
}

/*
 * Tells whether a range is whole pages: start and size multiples of the page
 * size, size more than 0, the end not past the address space.
 */
static int
os_code_range_valid(
	const void *start,
	size_t size)
{
	size_t page;

	/* No memory and no bytes are wrong. */
	if (start == NULL || size == 0)
		return 0;

	/* Both ends fall on page boundaries. */
	page = os_page_size();
	if (((uintptr_t)start & (uintptr_t)(page - 1U)) != 0 || (size & (page - 1U)) != 0)
		return 0;

	/* The range does not wrap. */
	if (size > UINTPTR_MAX - (uintptr_t)start)
		return 0;

	/* Succeeded: the range is whole pages. */
	return 1;
}

/*
 * Tells whether the layer can give code memory: always on Windows (a process
 * whose policy refuses it is found at the first seal).
 */
int
wb_os_code_supported(void)
{
	/* VirtualAlloc and VirtualProtect give it. */
	return 1;
}

/*
 * Tells the granule of code memory: the system's page size.
 */
size_t
wb_os_code_page_size(void)
{
	/* The page is the unit of VirtualAlloc, VirtualProtect and VirtualFree. */
	return os_page_size();
}

/*
 * Tells the address the blocks near anchor are tried around: anchor rounded
 * down to the granule of the tries.
 */
static uintptr_t
os_code_center(
	const void *anchor)
{
	uintptr_t granule;

	/* The granule is some pages. */
	granule = (uintptr_t)os_page_size() * OS_CODE_GRANULE_PAGES;
	return (uintptr_t)anchor - (uintptr_t)anchor % granule;
}

/* Tells whether a block lies within window of anchor, on both sides. */
static int
os_code_near(
	const void *block,
	size_t size,
	uintptr_t anchor,
	uint64_t window)
{
	uintptr_t start;
	uintptr_t end;

	/* The block's ends. */
	start = (uintptr_t)block;
	end = start + size;

	/* Not too far below, nor too far above. */
	if (start < anchor && anchor - start > window)
		return 0;
	if (end > anchor && end - anchor > window)
		return 0;

	/* Succeeded: every byte of it is near enough. */
	return 1;
}

/*
 * Reserves a code memory block within window of anchor, trying the addresses on
 * both sides at steps of step bytes: NULL when none gave one.
 */
static void *
os_code_reserve_near(
	size_t size,
	uintptr_t anchor,
	uint64_t step,
	uint64_t window)
{
	uint64_t distance;
	uintptr_t hint;
	void *block;
	unsigned side;
	unsigned n;
	int near_enough;

	/* Nearer first, above near and then below it. */
	for (n = 1U; n <= WB_OS_CODE_NEAR_TRIES; n++) {
		for (side = 0; side < 2U; side++) {
			distance = step * n;

			/* One whose block could not lie within the window is not asked for. */
			if (side == 0U) {
				if (distance + size > window)
					continue;
			} else {
				if (distance > window)
					continue;
				if (size > distance && size - distance > window)
					continue;
			}

			/* An address past the address space is not tried. */
			if (side == 0U) {
				if (distance > UINTPTR_MAX - anchor)
					continue;
				hint = anchor + (uintptr_t)distance;
			} else {
				if (distance > anchor)
					continue;
				hint = anchor - (uintptr_t)distance;
			}

			/* The system refuses a hint whose range is taken. */
			block = VirtualAlloc((void *)hint, size, MEM_RESERVE, PAGE_NOACCESS);
			if (block == NULL)
				continue;

			/* A block that lies near enough on both sides is taken. */
			near_enough = os_code_near(block, size, anchor, window);
			if (near_enough)
				return block;
			(void)VirtualFree(block, 0, MEM_RELEASE);
		}
	}

	/* None of them. */
	return NULL;
}

/*
 * Tells whether a block of code memory is near enough to anchor for a call
 * that reaches reach.
 */
int
wb_os_code_near(
	const void *block,
	size_t size,
	const void *anchor,
	uint64_t reach)
{
	uintptr_t center;
	int near_enough;

	/* No anchor, or no reach beyond the margin. */
	if (anchor == NULL || reach <= WB_OS_CODE_NEAR_MARGIN)
		return 0;

	/* The test the reservation takes a block by. */
	center = os_code_center(anchor);
	near_enough = os_code_near(block, size, center, reach - WB_OS_CODE_NEAR_MARGIN);
	return near_enough;
}

/*
 * Reserves address space for code with no access, which carries no commit
 * charge.
 */
int
wb_os_code_reserve(
	size_t size,
	const void *anchor,
	uint64_t reach,
	void **memory)
{
	uint64_t granule;
	uint64_t step;
	uintptr_t center;
	void *block;

	/* Refuses a call that names no place for the block. */
	if (memory == NULL)
		return EINVAL;

	/* Leaves the output in its failure state until the reservation has worked. */
	*memory = NULL;

	/* Refuses an empty block and one that is not whole pages. */
	if (size == 0 || (size & (os_page_size() - 1U)) != 0)
		return EINVAL;

	/* First near the address asked for, when one is and a call of the code reaches that far. */
	if (anchor != NULL && reach > WB_OS_CODE_NEAR_MARGIN) {
		granule = (uint64_t)os_page_size() * OS_CODE_GRANULE_PAGES;
		step = reach / 16U;
		if (step < size)
			step = size;
		step = (step + granule - 1U) / granule * granule;
		center = os_code_center(anchor);
		block = os_code_reserve_near(size, center, step, reach - WB_OS_CODE_NEAR_MARGIN);
		if (block != NULL) {
			*memory = block;
			return 0;
		}
	}

	/* Reserves the range anywhere; its base is a multiple of the allocation granularity. */
	block = VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
	if (block == NULL)
		return ENOMEM;

	/* Hands the block to the caller. */
	*memory = block;

	/* Succeeded: the caller owns the block. */
	return 0;
}

/*
 * Makes written pages of code memory readable and executable, not writable,
 * and synchronizes instruction fetch with them.
 */
int
wb_os_code_seal(
	void *start,
	size_t size)
{
	DWORD old;

	/* Refuses a range that is not whole pages. */
	if (!os_code_range_valid(start, size))
		return EINVAL;

	/* Takes write access away and gives execution. */
	if (!VirtualProtect(start, size, PAGE_EXECUTE_READ, &old))
		return os_code_error(GetLastError());

	/* Makes the written instructions visible to instruction fetch (the pages are already code, so a failure is not reported, as the POSIX cache clear reports none). */
	(void)FlushInstructionCache(GetCurrentProcess(), start, size);

	/* Succeeded: the pages are code. */
	return 0;
}

/*
 * Gives pages of code memory back to the reserved state, contents and commit
 * charge and all.
 */
int
wb_os_code_decommit(
	void *start,
	size_t size)
{
	int error;

	/* Refuses a range that is not whole pages. */
	if (!os_code_range_valid(start, size))
		return EINVAL;

	/* Decommits the pages; the addresses stay in the reservation. */
	if (!VirtualFree(start, size, MEM_DECOMMIT)) {
		error = os_code_error(GetLastError());
		if (error == EINVAL)
			return EINVAL;
		return ENOMEM;
	}

	/* Succeeded: the pages are reserved again. */
	return 0;
}

/*
 * Gives the address of sealed code as a function.
 */
wb_os_function
wb_os_code_entry(
	void *address)
{
	wb_os_function function;

	/* Copies the address's bytes (ISO C has no conversion from an object pointer). */
	memcpy(&function, &address, sizeof(function));

	/* The function at the address. */
	return function;
}

#ifdef OS_CODE_UNWIND

/* Gives a function of ntdll by its name, or NULL. */
static wb_os_function
os_unwind_function(
	const char *name)
{
	HMODULE module;
	FARPROC address;

	/* The library every process has. */
	module = GetModuleHandleW(L"ntdll.dll");
	if (module == NULL)
		return NULL;

	/* The function, in the layer's function type. */
	address = GetProcAddress(module, name);
	return (wb_os_function)address;
}

/*
 * Commits the first bytes of a table's entries up to size: 0, or ENOMEM.
 */
static int
os_unwind_commit(
	struct wb_os_code_unwind *table,
	size_t size)
{
	size_t page;
	size_t end;
	void *memory;

	/* There already. */
	if (size <= table->committed)
		return 0;

	/* Whole pages up to the last byte. */
	page = os_page_size();
	end = (size + page - 1U) / page * page;
	memory = VirtualAlloc((unsigned char *)table->entries + table->committed, end - table->committed, MEM_COMMIT, PAGE_READWRITE);
	if (memory == NULL)
		return ENOMEM;
	table->committed = end;

	/* Succeeded: the bytes may be written. */
	return 0;
}

/* Gives the system a table with no entry: 0; ENOMEM; or ENOTSUP for any other refusal. */
static int
os_unwind_register(
	struct wb_os_code_unwind *table)
{
	ULONG_PTR begin;
	PVOID handle;
	DWORD status;

	/* The entries' memory, for all of the block. */
	begin = (ULONG_PTR)table->base;
	handle = NULL;
	status = table->add(&handle, table->entries, 0, table->capacity, begin, begin + table->size);
	if (status == (DWORD)STATUS_NO_MEMORY)
		return ENOMEM;
	if (status != 0 || handle == NULL)
		return ENOTSUP;
	table->handle = handle;
	table->count = 0;

	/* Succeeded: the system knows the table. */
	return 0;
}

/*
 * Makes the table of a block of code memory.
 *
 * The address space for the most entries the block can need is reserved now,
 * so that the table never moves: a table that is replaced has a moment
 * without the entry of a function that runs.
 */
int
wb_os_code_unwind_open(
	void *base,
	size_t size,
	struct wb_os_code_unwind **table)
{
	struct wb_os_code_unwind *made;
	size_t capacity;
	int error;

	/* Refuses a call that names no place for the table. */
	if (table == NULL)
		return EINVAL;
	*table = NULL;

	/* Refuses no block, and one an entry's 32 bits do not reach the end of. */
	if (base == NULL || size == 0 || size > (size_t)UINT32_MAX)
		return EINVAL;

	/* The table, with the system's functions: a system without them can take no code. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->base = base;
	made->size = size;
	made->add = (os_unwind_add)os_unwind_function("RtlAddGrowableFunctionTable");
	made->grow = (os_unwind_grow)os_unwind_function("RtlGrowFunctionTable");
	made->remove = (os_unwind_delete)os_unwind_function("RtlDeleteGrowableFunctionTable");
	if (made->add == NULL || made->grow == NULL || made->remove == NULL) {
		free(made);
		return ENOTSUP;
	}

	/* The entries' address space, with the first page of it usable, for the system is given its address. */
	capacity = size / OS_UNWIND_FUNCTION_MIN + 1U;
	made->capacity = (DWORD)capacity;
	made->entries = VirtualAlloc(NULL, capacity * sizeof(*made->entries), MEM_RESERVE, PAGE_READWRITE);
	if (made->entries == NULL) {
		free(made);
		return ENOMEM;
	}
	error = os_unwind_commit(made, sizeof(*made->entries));
	if (error == 0)
		error = os_unwind_register(made);
	if (error != 0) {
		(void)VirtualFree(made->entries, 0, MEM_RELEASE);
		free(made);
		return error;
	}

	/* Succeeded: the table has no entry yet. */
	*table = made;
	return 0;
}

/*
 * Adds a function's entry: the entry is written, and then the system is told
 * that there is one more.
 */
int
wb_os_code_unwind_add(
	struct wb_os_code_unwind *table,
	size_t begin,
	size_t end,
	size_t info)
{
	RUNTIME_FUNCTION *entry;
	int error;

	/* No table was made for the block. */
	if (table == NULL)
		return EINVAL;

	/* The system would not take the table again. */
	if (table->handle == NULL)
		return ENOTSUP;

	/* Refuses offsets out of order or out of the block, and data that is not aligned. */
	if (begin >= end || end > table->size || info >= table->size || info % OS_UNWIND_ALIGN != 0)
		return EINVAL;

	/* The entries are in the order of the functions, none in another. */
	if (table->count != 0 && begin < table->entries[table->count - 1U].EndAddress)
		return EINVAL;

	/* Room for one more. */
	if (table->count == table->capacity)
		return ENOMEM;
	error = os_unwind_commit(table, ((size_t)table->count + 1U) * sizeof(*entry));
	if (error != 0)
		return error;

	/* The entry, before the system may read it. */
	entry = &table->entries[table->count];
	entry->BeginAddress = (DWORD)begin;
	entry->EndAddress = (DWORD)end;
	entry->UnwindData = (DWORD)info;
	table->count++;
	table->grow(table->handle, table->count);

	/* Succeeded: the system unwinds the function. */
	return 0;
}

/*
 * Forgets every entry of a table: the system's record of it goes, and a new
 * one with no entry comes in its place, over the same memory.
 */
void
wb_os_code_unwind_reset(
	struct wb_os_code_unwind *table)
{
	/* No table, or one that is closed to adds: that stays. */
	if (table == NULL || table->handle == NULL)
		return;

	/* The system's record goes before the entries may be written again. */
	table->remove(table->handle);
	table->handle = NULL;
	table->count = 0;

	/* A new one; a failure leaves none, and the adds are refused. */
	(void)os_unwind_register(table);
}

/* Gives a table back, the system's record of it first. */
void
wb_os_code_unwind_close(
	struct wb_os_code_unwind *table)
{
	/* No table was made. */
	if (table == NULL)
		return;

	/* The system's record, then the entries' memory. */
	if (table->handle != NULL)
		table->remove(table->handle);
	(void)VirtualFree(table->entries, 0, MEM_RELEASE);
	free(table);
}

#else

/*
 * Makes no table: the compilers write no code for this machine.
 */
int
wb_os_code_unwind_open(
	void *base,
	size_t size,
	struct wb_os_code_unwind **table)
{
	/* Refuses a call that names no block or no place for the table. */
	if (base == NULL || size == 0 || table == NULL)
		return EINVAL;

	/* Succeeded: the block has no table. */
	*table = NULL;
	return 0;
}

/* Adds nothing: there is no table. */
int
wb_os_code_unwind_add(
	struct wb_os_code_unwind *table,
	size_t begin,
	size_t end,
	size_t info)
{
	(void)table;
	(void)begin;
	(void)end;
	(void)info;

	/* Succeeded: there is nothing to add to. */
	return 0;
}

/* Forgets nothing: there is no table. */
void
wb_os_code_unwind_reset(
	struct wb_os_code_unwind *table)
{
	(void)table;
}

/* Gives nothing back: there is no table. */
void
wb_os_code_unwind_close(
	struct wb_os_code_unwind *table)
{
	(void)table;
}

#endif

/*
 * Fills bytes with random bytes from the system's preferred generator.
 *
 * The request is served in pieces no larger than the generator takes at once.
 */
int
wb_os_random(
	void *bytes,
	size_t length)
{
	unsigned char *cursor;
	size_t left;
	ULONG piece;
	NTSTATUS status;

	/* Does nothing for a request for no bytes, whatever the pointer is. */
	if (length == 0)
		return 0;

	/* Refuses a request for bytes with no place to put them. */
	if (bytes == NULL)
		return EINVAL;

	/* Fills the bytes a piece at a time. */
	cursor = (unsigned char *)bytes;
	left = length;
	while (left > 0) {
		piece = ULONG_MAX;
		if (left < (size_t)ULONG_MAX)
			piece = (ULONG)left;

		/* Asks the system's preferred generator for the piece. */
		status = BCryptGenRandom(NULL, cursor, piece, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
		if (status < 0)
			return EIO;

		/* Moves past the bytes that were filled. */
		cursor += piece;
		left -= piece;
	}

	/* Succeeded: every byte came from the system's generator. */
	return 0;
}

/*
 * Loads the first library of a list that the system can load.
 *
 * Every name is checked before the first one is tried, so a bad list loads
 * nothing.  Only the application's directory and the system directory are
 * searched, never the current directory or PATH.
 */
int
wb_os_library_open(
	const char *const *names,
	struct wb_os_library **library)
{
	HMODULE module;
	wchar_t *wide;
	size_t i;
	int error;

	/* Leaves the output in its failure state until a library has loaded. */
	if (library != NULL)
		*library = NULL;

	/* Refuses a call that names no list or no place for the library. */
	if (names == NULL || library == NULL)
		return EINVAL;

	/* Refuses an empty list. */
	if (names[0] == NULL)
		return EINVAL;

	/* Refuses a list that holds an empty name. */
	for (i = 0; names[i] != NULL; i++) {
		if (names[i][0] == '\0')
			return EINVAL;
	}

	/* Tries the names in order and keeps the first library that loads. */
	for (i = 0; names[i] != NULL; i++) {
		/* Converts the name; a name that is not UTF-8 cannot name a file, so it is skipped. */
		error = wb_os_wide_from_utf8(names[i], &wide, NULL);
		if (error == EILSEQ || error == ENAMETOOLONG)
			continue;
		if (error != 0)
			return error;

		/* Loads the library from the application's directory or the system directory only. */
		module = LoadLibraryExW(wide, NULL, LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
		free(wide);
		if (module != NULL) {
			*library = (struct wb_os_library *)module;
			return 0;
		}
	}

	/* No name in the list could be loaded. */
	return ENOENT;
}

/*
 * Looks up a function in a loaded library.
 */
wb_os_function
wb_os_library_symbol(
	struct wb_os_library *library,
	const char *name)
{
	FARPROC address;
	wb_os_function function;

	/* Finds nothing for a call that lacks the library or the name. */
	if (library == NULL || name == NULL)
		return NULL;

	/* Looks the name up in the library's exports. */
	address = GetProcAddress((HMODULE)library, name);
	if (address == NULL)
		return NULL;

	/* Turns the address into the layer's function type by copying its bytes. */
	memcpy(&function, &address, sizeof(function));

	/* The function the library exports. */
	return function;
}

/*
 * Unloads a library.
 */
void
wb_os_library_close(
	struct wb_os_library *library)
{
	/* Does nothing for no library. */
	if (library == NULL)
		return;

	/* Drops the library's reference; the system unloads it with its last user. */
	(void)FreeLibrary((HMODULE)library);
}

/*
 * Reports the value of navigator.platform.
 */
const char *
wb_os_platform_name(
	void)
{
	/* What browsers on Windows report on every processor. */
	return "Win32";
}

/*
 * Reports the system part of the User-Agent.
 */
const char *
wb_os_user_agent_system(
	void)
{
	/* What browsers on Windows send on every processor. */
	return "Windows NT 10.0; Win64; x64";
}

/*
 * Reports that Windows does not carry a Linux kernel release number.
 */
int
wb_os_system_release(
	char *buffer,
	size_t size)
{
	/* Refuses a call that names no buffer or a buffer of no bytes. */
	if (buffer == NULL || size == 0U)
		return EINVAL;

	/* Leaves an empty string when no Linux release exists. */
	buffer[0] = '\0';
	return ENOTSUP;
}

/*
 * Writes the language the user's system names into buffer.
 */
int
wb_os_language(
	char *buffer,
	size_t size)
{
	wchar_t name[LOCALE_NAME_MAX_LENGTH];
	size_t index;
	int units;

	if (buffer == NULL || size == 0U)
		return EINVAL;

	/* The user's locale name, such as "ja-JP". */
	units = GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH);
	if (units <= 1)
		return ENOENT;

	/* A language tag is ASCII. */
	if ((size_t)units > size)
		return ERANGE;
	for (index = 0; index + 1U < (size_t)units; index++) {
		if (name[index] > 0x7f)
			return ENOENT;
		buffer[index] = (char)name[index];
	}
	buffer[index] = '\0';

	/* Succeeded: the name is written. */
	return 0;
}

/*
 * Writes the directory of the bundled read-only data into buffer.
 *
 * It is the directory of the running program followed by "\share".
 */
int
wb_os_data_directory(
	char *buffer,
	size_t size)
{
	wchar_t *module_path;
	wchar_t *directory;
	char *text;
	size_t capacity;
	size_t length;
	size_t directory_length;
	size_t text_length;
	size_t suffix_length;
	DWORD got;
	int error;

	/* Refuses a call that names no buffer or a buffer of no bytes. */
	if (buffer == NULL || size == 0)
		return EINVAL;

	/* Asks for the path of the running program, with a larger buffer each time it did not fit. */
	module_path = NULL;
	capacity = OS_MODULE_PATH_START;
	for (;;) {
		module_path = (wchar_t *)malloc(capacity * sizeof(wchar_t));
		if (module_path == NULL)
			return ENOMEM;

		/* Asks for the path of the program's file. */
		got = GetModuleFileNameW(NULL, module_path, (DWORD)capacity);
		if (got == 0) {
			free(module_path);
			return EIO;
		}

		/* A result shorter than the buffer is the whole path. */
		if (got < capacity)
			break;

		/* The path was cut to fit; tries again with twice the room, up to the limit. */
		free(module_path);
		if (capacity >= OS_MODULE_PATH_LIMIT)
			return EIO;
		capacity *= 2U;
	}

	/* Keeps the length of the path the system wrote. */
	length = got;

	/* Cuts the path at its last separator, which leaves the directory without a trailing one. */
	directory_length = length;
	while (directory_length > 0) {
		if (module_path[directory_length - 1U] == L'\\' || module_path[directory_length - 1U] == L'/')
			break;
		directory_length--;
	}

	/* Drops the separator that ended the directory's name. */
	if (directory_length > 0)
		directory_length--;

	/* Builds the directory followed by the data suffix in a new string. */
	suffix_length = wcslen(OS_DATA_SUFFIX);
	directory = (wchar_t *)malloc((directory_length + suffix_length + 1U) * sizeof(wchar_t));
	if (directory == NULL) {
		free(module_path);
		return ENOMEM;
	}

	/* Builds the data directory's path from the program's directory. */
	wmemcpy(directory, module_path, directory_length);
	wmemcpy(directory + directory_length, OS_DATA_SUFFIX, suffix_length + 1U);
	free(module_path);

	/* Converts the path to UTF-8. */
	error = wb_os_utf8_from_wide(directory, (size_t)-1, &text, &text_length);
	free(directory);
	if (error == ENAMETOOLONG)
		return EIO;
	if (error != 0)
		return error;

	/* Reports a buffer too small for the path and its NUL, leaving an empty string. */
	if (text_length >= size) {
		buffer[0] = '\0';
		free(text);
		return ERANGE;
	}

	/* Copies the path with its NUL. */
	memcpy(buffer, text, text_length + 1U);
	free(text);

	/* Succeeded: the buffer holds the data directory. */
	return 0;
}

/*
 * Reports the bytes of physical memory the machine has.
 */
int
wb_os_physical_memory(
	uint64_t *bytes)
{
	MEMORYSTATUSEX status;

	/* Refuses a call that names no place for the answer. */
	if (bytes == NULL)
		return EINVAL;
	*bytes = 0;

	/* The system's account of its memory. */
	memset(&status, 0, sizeof(status));
	status.dwLength = sizeof(status);
	if (!GlobalMemoryStatusEx(&status))
		return ENOTSUP;
	*bytes = (uint64_t)status.ullTotalPhys;

	/* Succeeded: the bytes. */
	return 0;
}

/*
 * Reports the processors the system has online.
 */
int
wb_os_processor_count(
	unsigned *count)
{
	SYSTEM_INFO info;

	/* Refuses a call that names no place for the answer. */
	if (count == NULL)
		return EINVAL;
	*count = 0;

	/* The system's account of its processors. */
	memset(&info, 0, sizeof(info));
	GetSystemInfo(&info);
	if (info.dwNumberOfProcessors == 0)
		return ENOTSUP;
	*count = (unsigned)info.dwNumberOfProcessors;

	/* Succeeded: the number. */
	return 0;
}

/*
 * Reports the processors this process may run on: the bits of its affinity mask, else the processors online.
 */
int
wb_os_processor_usable(
	unsigned *count)
{
	DWORD_PTR process;
	DWORD_PTR system;
	unsigned usable;

	/* Refuses a call that names no place for the answer. */
	if (count == NULL)
		return EINVAL;

	/* The processors of the mask. */
	process = 0;
	system = 0;
	if (GetProcessAffinityMask(GetCurrentProcess(), &process, &system) && process != 0) {
		usable = 0;
		for (; process != 0; process >>= 1) {
			if ((process & 1U) != 0)
				usable++;
		}
		*count = usable;
		return 0;
	}

	/* The processors online. */
	return wb_os_processor_count(count);
}

/*
 * Gives the number the system knows this process by.
 */
unsigned long
wb_os_process_id(void)
{
	DWORD process;

	/* The number the task manager shows. */
	process = GetCurrentProcessId();
	return process;
}

/*
 * Reports that the C library's allocator does not tell what it has handed out.
 */
int
wb_os_heap_in_use(
	size_t *bytes,
	size_t *mapped)
{
	/* Refuses a call that names no place for the answers. */
	if (bytes == NULL || mapped == NULL)
		return EINVAL;

	/* This system's C library does not tell it. */
	*bytes = 0;
	*mapped = 0;

	/* Reports that the system cannot tell. */
	return ENOTSUP;
}

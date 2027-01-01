/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The system services of the operating-system layer on POSIX systems.
 */

#include "base/os-system.h"

#include "userland/desktop/paths.h"
#include "userland/desktop/portable.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#if defined(__GLIBC__) || defined(__ZEDBSD__)
#include <malloc.h>
#endif
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#if defined(__linux__)
#include <sys/utsname.h>
#endif
#include <unistd.h>

/* The processor's name in navigator.platform, as the compiler targets it. */
#if defined(__x86_64__)
#define OS_MACHINE_NAME		"x86_64"
#elif defined(__aarch64__)
#define OS_MACHINE_NAME		"aarch64"
#elif defined(__riscv) && __riscv_xlen == 64
#define OS_MACHINE_NAME		"riscv64"
#elif defined(__i386__)
#define OS_MACHINE_NAME		"i686"
#else
#define OS_MACHINE_NAME		"unknown"
#endif

/* The largest alignment wb_os_aligned_alloc accepts, in bytes. */
#define OS_ALIGNMENT_MAX	65536U

/*
 * The extra mapping flag of a code memory reservation, defined where the
 * layer serves code memory.  zedBSD needs none: an ordinary private mapping
 * may go from writable to executable, and MAP_JIT would only let the kernel
 * accept pages that are writable and executable at once, which this layer
 * never asks for.  On Linux MAP_NORESERVE keeps pages made writable later out
 * of the overcommit count in its heuristic modes.
 */
#if defined(__ZEDBSD__)
#define OS_CODE_MAP_FLAG	0
#elif defined(__linux__)
#define OS_CODE_MAP_FLAG	MAP_NORESERVE
#endif

/* The pages a hint for a reservation near an address is a multiple of. */
#define OS_CODE_GRANULE_PAGES	64U


/* How many blocks that could not be unmapped are remembered to be tried again. */
#define OS_UNRETURNED_MAX	64U

/* The most bytes one read of the random device asks for, so a huge request is served in pieces. */
#define OS_RANDOM_PIECE		(1U << 20)

/* The name of the device that serves the system's random bytes. */
#define OS_RANDOM_DEVICE	"/dev/urandom"

/*
 * The value of navigator.platform: the name browsers on Linux report and the
 * processor, composed from the pieces at build time.
 */
static const char os_platform_name[] = "Linux " OS_MACHINE_NAME;

/*
 * The blocks wb_os_release could not unmap: unmapping a part of what the
 * system keeps as one mapping needs memory of its own, which runs out just
 * when blocks are released for that.  Each is tried again by the releases
 * after it; its addresses stay mapped, so nothing else is given them.
 */
static struct {
	void *memory;
	size_t size;
} os_unreturned[OS_UNRETURNED_MAX];
static size_t os_unreturned_count;
static pthread_mutex_t os_unreturned_lock = PTHREAD_MUTEX_INITIALIZER;

/* The system part of the User-Agent that browsers on these systems send. */
static const char os_user_agent_system[] = "X11; Linux " OS_MACHINE_NAME;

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
	int status;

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
	block = NULL;
	status = posix_memalign(&block, alignment, size);
	if (status != 0) {
		if (status == ENOMEM)
			return ENOMEM;
		return EINVAL;
	}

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
	/* A block from posix_memalign is released with free. */
	free(memory);
}

/*
 * Tells the system's page size, or 4096 when it does not tell it.
 */
static size_t
os_page_size(void)
{
	long page;

	/* The size the system reports. */
	page = sysconf(_SC_PAGESIZE);
	if (page <= 0)
		return 4096U;

	/* Succeeded. */
	return (size_t)page;
}

/*
 * Reserves address space with no access, which carries no commit charge.
 */
int
wb_os_reserve(
	size_t size,
	void **memory)
{
	size_t page;
	void *block;

	/* Refuses a call that names no place for the block. */
	if (memory == NULL)
		return EINVAL;

	/* Leaves the output in its failure state until the mapping has worked. */
	*memory = NULL;

	/* Refuses an empty block, and one whose rounding up would wrap. */
	page = os_page_size();
	if (size == 0)
		return EINVAL;
	if (size > SIZE_MAX - (page - 1U))
		return ENOMEM;

	/* Maps the pages inaccessible: the system commits them only when they are made accessible. */
	block = mmap(NULL, (size + page - 1U) & ~(page - 1U), PROT_NONE,
	    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (block == MAP_FAILED)
		return ENOMEM;

	/* Hands the block to the caller. */
	*memory = block;

	/* Succeeded: the caller owns the block. */
	return 0;
}

/*
 * Commits bytes of a reserved block by making their pages accessible.
 */
int
wb_os_commit(
	void *memory,
	size_t offset,
	size_t size)
{
	uintptr_t start;
	uintptr_t end;
	size_t page;

	/* Refuses no block and no bytes. */
	if (memory == NULL || size == 0)
		return EINVAL;

	/* The whole pages the bytes touch. */
	page = os_page_size();
	start = ((uintptr_t)memory + offset) & ~(uintptr_t)(page - 1U);
	end = ((uintptr_t)memory + offset + size + page - 1U) & ~(uintptr_t)(page - 1U);

	/* Making them writable is where the system commits them. */
	if (mprotect((void *)start, (size_t)(end - start), PROT_READ | PROT_WRITE) != 0)
		return ENOMEM;

	/* Succeeded: the bytes are usable. */
	return 0;
}

/*
 * Releases a reserved block.  One the system does not take back now is
 * remembered, as long as there is room for it, and given back by a later
 * release.
 */
void
wb_os_release(
	void *memory,
	size_t size)
{
	size_t page;
	size_t whole;
	int failed;

	/* Does nothing for no block. */
	if (memory == NULL || size == 0)
		return;

	/* Unmaps the whole pages reserved. */
	page = os_page_size();
	whole = (size + page - 1U) & ~(page - 1U);
	(void)pthread_mutex_lock(&os_unreturned_lock);
	failed = munmap(memory, whole);

	/* The ones that failed before, the last first, until one fails again. */
	while (failed == 0 && os_unreturned_count > 0U) {
		if (munmap(os_unreturned[os_unreturned_count - 1U].memory, os_unreturned[os_unreturned_count - 1U].size) != 0)
			break;
		os_unreturned_count--;
	}

	/* This one waits for the next release (a block that never was one is not tried again). */
	if (failed != 0 && errno != EINVAL && os_unreturned_count < OS_UNRETURNED_MAX) {
		os_unreturned[os_unreturned_count].memory = memory;
		os_unreturned[os_unreturned_count].size = whole;
		os_unreturned_count++;
	}
	(void)pthread_mutex_unlock(&os_unreturned_lock);
}

/*
 * Maps the errno of a failed mmap or mprotect on code memory to the layer's
 * value.
 *
 * A refusal of the system's policy is EACCES; a shortage, or a range the
 * system held for a moment (zedBSD returns EAGAIN for a replacement of a held
 * or wired range and EBUSY for a split of a held one), is ENOMEM, which the
 * caller tries again later; anything else is EINVAL.
 */
static int
os_code_error(
	int error)
{
	/* The system's policy refused executable memory. */
	if (error == EPERM || error == EACCES)
		return EACCES;

	/* A transient failure. */
	if (error == ENOMEM || error == EAGAIN || error == EBUSY)
		return ENOMEM;

	/* A wrong range or argument. */
	return EINVAL;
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
 * Tells whether the layer can give code memory on this system.
 */
int
wb_os_code_supported(void)
{
#ifdef OS_CODE_MAP_FLAG
	/* The system has a mapping whose pages may be made executable. */
	return 1;
#else
	/* The layer does not know how this system gives such memory. */
	return 0;
#endif
}

/*
 * Tells the granule of code memory: the system's page size.
 */
size_t
wb_os_code_page_size(void)
{
	/* The page is the unit of mprotect and mmap. */
	return os_page_size();
}

#ifdef OS_CODE_MAP_FLAG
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

/*
 * Tells whether a block lies within window of anchor, on both sides.
 */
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
 * Maps a code memory block within window of anchor, trying the addresses on
 * both sides at steps of step bytes: NULL when none gave one.
 */
static void *
os_code_map_near(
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

			/* The system takes the hint when the address is free, else chooses one of its own. */
			block = mmap((void *)hint, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | OS_CODE_MAP_FLAG, -1, 0);
			if (block == MAP_FAILED)
				continue;
			near_enough = os_code_near(block, size, anchor, window);
			if (near_enough)
				return block;
			(void)munmap(block, size);
		}
	}

	/* None of them. */
	return NULL;
}
#endif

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
#ifdef OS_CODE_MAP_FLAG
	uintptr_t center;
	int near_enough;

	/* No anchor, or no reach beyond the margin. */
	if (anchor == NULL || reach <= WB_OS_CODE_NEAR_MARGIN)
		return 0;

	/* The test the reservation takes a block by. */
	center = os_code_center(anchor);
	near_enough = os_code_near(block, size, center, reach - WB_OS_CODE_NEAR_MARGIN);
	return near_enough;
#else
	/* The system has no code memory the layer knows. */
	(void)block;
	(void)size;
	(void)anchor;
	(void)reach;
	return 0;
#endif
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
#ifdef OS_CODE_MAP_FLAG
	uint64_t granule;
	uint64_t step;
	uintptr_t center;
	size_t page;
	void *block;
#endif

	/* Refuses a call that names no place for the block. */
	if (memory == NULL)
		return EINVAL;

	/* Leaves the output in its failure state until the mapping has worked. */
	*memory = NULL;

#ifdef OS_CODE_MAP_FLAG
	/* Refuses an empty block and one that is not whole pages. */
	page = os_page_size();
	if (size == 0 || (size & (page - 1U)) != 0)
		return EINVAL;

	/* First near the address asked for, when one is and a call of the code reaches that far. */
	if (anchor != NULL && reach > WB_OS_CODE_NEAR_MARGIN) {
		granule = (uint64_t)page * OS_CODE_GRANULE_PAGES;
		step = reach / 16U;
		if (step < size)
			step = size;
		step = (step + granule - 1U) / granule * granule;
		center = os_code_center(anchor);
		block = os_code_map_near(size, center, step, reach - WB_OS_CODE_NEAR_MARGIN);
		if (block != NULL) {
			*memory = block;
			return 0;
		}
	}

	/* Maps the pages inaccessible: the system commits them only when they are made accessible. */
	block = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | OS_CODE_MAP_FLAG, -1, 0);
	if (block == MAP_FAILED) {
		if (os_code_error(errno) == EACCES)
			return ENOTSUP;
		return ENOMEM;
	}

	/* Hands the block to the caller. */
	*memory = block;

	/* Succeeded: the caller owns the block. */
	return 0;
#else
	/* The system has no code memory the layer knows. */
	(void)size;
	(void)anchor;
	(void)reach;
	return ENOTSUP;
#endif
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
	/* Refuses a range that is not whole pages. */
	if (!os_code_range_valid(start, size))
		return EINVAL;

	/* Takes write access away and gives execution. */
	if (mprotect(start, size, PROT_READ | PROT_EXEC) != 0)
		return os_code_error(errno);

	/* Makes the written instructions visible to instruction fetch (the system may do it too). */
	PORTABLE_CLEAR_CACHE(start, (char *)start + size);

	/* Succeeded: the pages are code. */
	return 0;
}

/*
 * Gives pages of code memory back to the reserved state by mapping fresh
 * inaccessible pages over them, which drops their contents and their commit
 * charge.
 */
int
wb_os_code_decommit(
	void *start,
	size_t size)
{
#ifdef OS_CODE_MAP_FLAG
	void *mapped;
#endif

	/* Refuses a range that is not whole pages. */
	if (!os_code_range_valid(start, size))
		return EINVAL;

#ifdef OS_CODE_MAP_FLAG
	/* Replaces the pages in place; mprotect to PROT_NONE would keep the commit charge. */
	mapped = mmap(start, size, PROT_NONE, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | OS_CODE_MAP_FLAG, -1, 0);
	if (mapped == MAP_FAILED) {
		if (os_code_error(errno) == EINVAL)
			return EINVAL;
		return ENOMEM;
	}

	/* Succeeded: the pages are reserved again. */
	return 0;
#else
	/* No block of code memory exists on this system. */
	return EINVAL;
#endif
}

/*
 * Gives the address of sealed code as a function.
 */
wb_os_function
wb_os_code_entry(
	void *address)
{
	wb_os_function function;

	/* Copies the address's bytes, as dlsym's callers do (ISO C has no such conversion). */
	memcpy(&function, &address, sizeof(function));

	/* The function at the address. */
	return function;
}

/*
 * Makes no table: nothing here unwinds a stack by one the program registers.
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

	/* Succeeded: the block needs no table. */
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

	/* Succeeded: the function needs no entry. */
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

/*
 * Fills bytes with random bytes from the system's random device.
 *
 * Short reads and interrupted reads are retried; there is no fallback to a
 * predictable source.
 */
int
wb_os_random(
	void *bytes,
	size_t length)
{
	unsigned char *cursor;
	size_t left;
	size_t piece;
	ssize_t got;
	int descriptor;
	int flags;

	/* Does nothing for a request for no bytes, whatever the pointer is. */
	if (length == 0)
		return 0;

	/* Refuses a request for bytes with no place to put them. */
	if (bytes == NULL)
		return EINVAL;

	/* Opens the random device, closing it on exec where the system can. */
	flags = O_RDONLY;
#ifdef O_CLOEXEC
	flags |= O_CLOEXEC;
#endif
	descriptor = open(OS_RANDOM_DEVICE, flags);
	if (descriptor < 0)
		return EIO;

	/* Reads until every byte is filled, a piece at a time. */
	cursor = (unsigned char *)bytes;
	left = length;
	while (left > 0) {
		piece = left;
		if (piece > OS_RANDOM_PIECE)
			piece = OS_RANDOM_PIECE;

		/* Reads the next piece of random bytes. */
		got = read(descriptor, cursor, piece);
		if (got < 0) {
			/* A signal interrupted the read; asks again. */
			if (errno == EINTR)
				continue;

			/* Gives up when the read failed for any other reason. */
			close(descriptor);
			return EIO;
		}

		/* Gives up when the device ended. */
		if (got == 0) {
			/* The device ended, which a random source never does; refuses to go on. */
			close(descriptor);
			return EIO;
		}

		/* Moves past the bytes that were read. */
		cursor += (size_t)got;
		left -= (size_t)got;
	}

	/* Releases the random device. */
	close(descriptor);

	/* Succeeded: every byte came from the system's generator. */
	return 0;
}

/*
 * Loads the first library of a list that the system can load.
 *
 * Every name is checked before the first one is tried, so a bad list loads
 * nothing.
 */
int
wb_os_library_open(
	const char *const *names,
	struct wb_os_library **library)
{
	void *handle;
	size_t i;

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
		handle = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
		if (handle != NULL) {
			*library = (struct wb_os_library *)handle;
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
	void *address;
	wb_os_function function;

	/* Finds nothing for a call that lacks the library or the name. */
	if (library == NULL || name == NULL)
		return NULL;

	/* Looks the name up in the library. */
	address = dlsym((void *)library, name);
	if (address == NULL)
		return NULL;

	/*
	 * Turns the address into a function pointer by copying its bytes, the
	 * conversion POSIX describes for dlsym results.
	 */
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

	/* Releases the library's handle; the system unloads it with its last user. */
	dlclose((void *)library);
}

/*
 * Reports the value of navigator.platform.
 */
const char *
wb_os_platform_name(
	void)
{
	/* The static string composed from the name Linux browsers report and the processor. */
	return os_platform_name;
}

/*
 * Reports the system part of the User-Agent.
 */
const char *
wb_os_user_agent_system(
	void)
{
	/* The static string browsers on these systems send. */
	return os_user_agent_system;
}

/*
 * Writes the operating system's release number into buffer.
 */
int
wb_os_system_release(
	char *buffer,
	size_t size)
{
#if defined(__linux__)
	struct utsname name;
	int major;
	int minor;
	int patch;
	int found;
	int status;
	int written;

	/* Refuses a call that names no buffer or a buffer of no bytes. */
	if (buffer == NULL || size == 0U)
		return EINVAL;

	/* Leaves an empty string if the release cannot be read or does not fit. */
	buffer[0] = '\0';

	/* Asks the Linux kernel for its release string. */
	status = uname(&name);
	if (status != 0)
		return EIO;

	/* Reads the major, minor and optional patch numbers from the release string. */
	patch = 0;
	found = sscanf(name.release, "%d.%d.%d", &major, &minor, &patch);
	if (found < 2)
		return EIO;

	/* Formats the three-part release number into the caller's buffer. */
	written = snprintf(buffer, size, "%d.%d.%d", major, minor, patch);
	if (written < 0) {
		buffer[0] = '\0';
		return EIO;
	}

	/* Reports a buffer too small for the formatted release and its NUL. */
	if ((size_t)written >= size) {
		buffer[0] = '\0';
		return ERANGE;
	}

	/* Succeeded: the release number is written. */
	return 0;
#else
	/* Refuses a call that names no buffer or a buffer of no bytes. */
	if (buffer == NULL || size == 0U)
		return EINVAL;

	/* Non-Linux systems do not carry a Linux kernel release number. */
	buffer[0] = '\0';
	return ENOTSUP;
#endif
}

/*
 * Writes the language the user's system names into buffer.
 */
int
wb_os_language(
	char *buffer,
	size_t size)
{
	static const char *const names[] = { "LC_ALL", "LC_MESSAGES", "LANG" };
	const char *value;
	size_t length;
	size_t index;

	if (buffer == NULL || size == 0U)
		return EINVAL;

	/* The first variable that is set and not empty decides. */
	value = NULL;
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		value = getenv(names[index]);
		if (value != NULL && value[0] != '\0')
			break;
		value = NULL;
	}
	if (value == NULL)
		return ENOENT;

	/* The locale of no language. */
	if (strcmp(value, "C") == 0 || strcmp(value, "POSIX") == 0 || strncmp(value, "C.", 2) == 0)
		return ENOENT;

	/* The name, if it fits. */
	length = strlen(value);
	if (length >= size)
		return ERANGE;
	memcpy(buffer, value, length + 1U);

	/* Succeeded: the name is written. */
	return 0;
}

/*
 * Writes the directory of the bundled read-only data into buffer.
 */
int
wb_os_data_directory(
	char *buffer,
	size_t size)
{
	size_t length;

	/* Refuses a call that names no buffer or a buffer of no bytes. */
	if (buffer == NULL || size == 0)
		return EINVAL;

	/* Measures the directory the build installs the data in. */
	length = strlen(KEILAND_DATADIR);

	/* Reports a buffer too small for the directory and its NUL, leaving an empty string. */
	if (length >= size) {
		buffer[0] = '\0';
		return ERANGE;
	}

	/* Copies the directory with its NUL. */
	memcpy(buffer, KEILAND_DATADIR, length + 1U);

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
	/* Refuses a call that names no place for the answer. */
	if (bytes == NULL)
		return EINVAL;
	*bytes = 0;

#if defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE)
	{
		long pages;
		long page_size;

		/* The pages times their size, when the system tells both. */
		pages = sysconf(_SC_PHYS_PAGES);
		page_size = sysconf(_SC_PAGESIZE);
		if (pages > 0 && page_size > 0) {
			*bytes = (uint64_t)pages * (uint64_t)page_size;
			return 0;
		}
	}
#endif

	/* Reports that the system cannot tell. */
	return ENOTSUP;
}

/*
 * Reports the processors the system has online.
 */
int
wb_os_processor_count(
	unsigned *count)
{
	/* Refuses a call that names no place for the answer. */
	if (count == NULL)
		return EINVAL;
	*count = 0;

#if defined(_SC_NPROCESSORS_ONLN)
	{
		long online;

		/* The number, when the system tells it. */
		online = sysconf(_SC_NPROCESSORS_ONLN);
		if (online > 0) {
			*count = online > 65535L ? 65535U : (unsigned)online;
			return 0;
		}
	}
#endif

	/* Reports that the system cannot tell. */
	return ENOTSUP;
}

/*
 * Gives the number the system knows this process by.
 */
unsigned long
wb_os_process_id(void)
{
	pid_t process;

	/* A process's number is positive. */
	process = getpid();
	return (unsigned long)process;
}

/*
 * Reports the bytes the C library's allocator has handed out and not taken back, and those it has from the system.
 */
int
wb_os_heap_in_use(
	size_t *bytes,
	size_t *mapped)
{
#if defined(__ZEDBSD__) || (defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33)))
	struct mallinfo2 info;

	/* Refuses a call that names no place for the answers. */
	if (bytes == NULL || mapped == NULL)
		return EINVAL;

	/* The allocator's own account: the arenas' blocks in use and the blocks it mapped for large requests. */
	info = mallinfo2();
	*bytes = info.uordblks + info.hblkhd;
	*mapped = info.arena + info.hblkhd;

	/* Succeeded: both figures. */
	return 0;
#else
	/* Refuses a call that names no place for the answers. */
	if (bytes == NULL || mapped == NULL)
		return EINVAL;

	/* This system's C library does not tell it. */
	*bytes = 0;
	*mapped = 0;

	/* Reports that the system cannot tell. */
	return ENOTSUP;
#endif
}

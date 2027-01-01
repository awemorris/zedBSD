/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Keeps init in memory, so that it can stop the machine when its disk is gone.
 *
 * Only process 1 may turn the power off.  Its shutdown starts no program and
 * reads no file, but its own code is a file: a page of it that was never used,
 * or that the kernel took back when memory was short, is read from the disk
 * that holds the system.  Once that disk is gone the read fails, the fault
 * ends init, and nothing can turn the power off in order any more.
 *
 * Init therefore locks every segment of its program, the C library and the
 * loader, and the top of its stack, when it starts.  The services do not
 * inherit the locks (mlock(2)).  The heap and the thread's own data are left
 * out: the shutdown does not need the heap, and init uses the other every
 * time its loop comes round, so that it is not among the pages taken first.
 */

#include "resident.h"

#include <errno.h>
#include <link.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

/* The stack init's shutdown is given; the deepest call of it takes far less. */
#define RESIDENT_STACK_SIZE	(64U * 1024U)

/* The smallest page of any machine, which is how far apart the stack is touched. */
#define RESIDENT_PAGE_STEP	4096U

static int lock_object(struct dl_phdr_info *information, size_t size, void *argument);
static void lock_stack(int *error);

/*
 * Locks init's program, its libraries and its stack in memory.
 *
 * A lock that fails is said once on stderr and changes nothing else: init
 * runs without it as well, only less surely once its disk is gone.
 */
void
stay_resident(
	void)
{
	int error;

	/* Locks every loaded object, and the stack. */
	error = 0;
	(void)dl_iterate_phdr(lock_object, &error);
	lock_stack(&error);

	/* Says the first failure. */
	if (error != 0)
		fprintf(stderr, "init: cannot keep itself in memory: %s\n", strerror(error));
}

/* Locks the segments of one loaded object; keeps the first error and goes on. */
static int
lock_object(
	struct dl_phdr_info *information,
	size_t size,
	void *argument)
{
	const ElfW(Phdr) *header;
	const void *start;
	int *error;
	int status;
	unsigned index;

	(void)size;

	/* Each segment that is loaded; mlock rounds it out to whole pages. */
	error = argument;
	for (index = 0; index < information->dlpi_phnum; index++) {
		header = &information->dlpi_phdr[index];
		if (header->p_type != PT_LOAD || header->p_memsz == 0)
			continue;

		/* A segment that cannot be locked does not keep the others from it. */
		start = (const void *)(uintptr_t)(information->dlpi_addr + header->p_vaddr);
		status = mlock(start, header->p_memsz);
		if (status != 0 && *error == 0)
			*error = errno;
	}

	/* Goes on with the next object. */
	return 0;
}

/* Locks the stack below the caller, as far as the shutdown may need it; keeps the first error. */
static void
lock_stack(
	int *error)
{
	volatile unsigned char room[RESIDENT_STACK_SIZE];
	unsigned offset;
	int status;

	/* Only a part of the stack that was used can be locked: uses it from the top down. */
	for (offset = RESIDENT_STACK_SIZE; offset >= RESIDENT_PAGE_STEP; offset -= RESIDENT_PAGE_STEP)
		room[offset - RESIDENT_PAGE_STEP] = 0;

	/* Locks it; a stack does not shrink, so what is called later finds it locked. */
	status = mlock((const void *)room, sizeof(room));
	if (status != 0 && *error == 0)
		*error = errno;
}

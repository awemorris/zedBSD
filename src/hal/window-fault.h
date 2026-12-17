/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The failure injection of the HAL's window page tables, for a build with
 * the commit checks (CONFIG_VM_COMMIT_VERIFY).
 *
 * The check build of the kernel counts the page tables the HAL's windows
 * build, and a call that fails for lack of memory must leave none behind.
 * A test makes such calls happen on purpose: with the token vmwindowfail
 * on the boot command line, every third page taken for a table fails, as if
 * the page allocator had answered "no memory", but only in a call whose
 * length, rounded up to pages, is HAL_WINDOW_FAULT_SIZE.  No other length is
 * touched, so nothing but the test sees a failure.  include/kern/hal-window.h
 * names the same length as KERN_HAL_WINDOW_FAULT_SIZE, and the window test
 * of the kernel (src/drivers/pci/pci-vm-window-test.c) keeps it too; change the three
 * together.
 *
 * The counts of the injection are kept in static variables of the inline
 * function below, so every file that includes this header has its own.  One
 * file (the space.c of the x86_64 HAL) uses it; a second user would count
 * the takes apart from the first.
 *
 * A build without the checks has no failure at all: the hook is a constant
 * zero that the compiler removes.
 */

#ifndef HAL_WINDOW_FAULT_H
#define HAL_WINDOW_FAULT_H

#include <hal/hal.h>

/* The length of a call that the injection hits: 2 MiB and 8 KiB. */
#define HAL_WINDOW_FAULT_SIZE	(0x200000ULL + 0x2000ULL)

#ifdef CONFIG_VM_COMMIT_VERIFY

/* The token on the boot command line that turns the injection on. */
#define HAL_WINDOW_FAULT_TOKEN	"vmwindowfail"

/*
 * Reports whether the boot command line has the whole token: it starts at
 * the line's start or after a space, a tab or a newline, and ends at one of
 * those or at the line's end.
 */
static inline int
hal_window_fault_token_present(
	const char *text)
{
	const char *line;
	const char *start;
	const char *token;
	size_t length;
	size_t index;
	char after;

	/* The token's length. */
	token = HAL_WINDOW_FAULT_TOKEN;
	length = 0;
	while (token[length] != '\0')
		length++;

	/* Looks at every place the token could start. */
	start = text;
	for (line = text; *line != '\0'; line++) {
		for (index = 0; index < length; index++) {
			if (line[index] != token[index])
				break;
		}
		if (index != length)
			continue;

		/* A whole token starts after a separator or at the start, and ends at a separator or the end. */
		if (line != start && line[-1] != ' ' && line[-1] != '\t' && line[-1] != '\n')
			continue;
		after = line[length];
		if (after == '\0' || after == ' ' || after == '\t' || after == '\n')
			return 1;
	}

	/* Succeeded: not there. */
	return 0;
}

/*
 * Reports whether this page taken for a table must fail.
 *
 * Input: length, the call's length rounded up to pages.
 * Output: nonzero when this take is to fail: every third take of a call of
 * the injected length, while the token is on the boot command line.
 * The token is read after the length is checked, and is read again at the
 * next call while the boot command line is not yet known.
 */
static inline int
hal_window_fault_take(
	uint64_t length)
{
	static uint32_t token_state;	/* 0 not known yet, 1 absent, 2 present */
	static uint32_t take_count;	/* the takes of calls of the injected length, all processors */
	const char *line;
	uint32_t count;
	uint32_t state;
	int present;

	/* Only the one length is touched. */
	if (length != HAL_WINDOW_FAULT_SIZE)
		return 0;

	/* Reads the boot command line once it is known. */
	state = __atomic_load_n(&token_state, __ATOMIC_RELAXED);
	if (state == 0U) {
		line = (const char *)hal_get_arch_handoff("boot.command-line");
		if (line == NULL)
			return 0;
		present = hal_window_fault_token_present(line);
		state = present ? 2U : 1U;
		__atomic_store_n(&token_state, state, __ATOMIC_RELAXED);
	}
	if (state != 2U)
		return 0;

	/* Every third take fails. */
	count = __atomic_add_fetch(&take_count, 1U, __ATOMIC_RELAXED);

	/* Succeeded: whether this is the third. */
	return (count % 3U) == 0U;
}

#else /* CONFIG_VM_COMMIT_VERIFY */

/* A build without the checks never fails a take on purpose. */
static inline int
hal_window_fault_take(
	uint64_t length)
{
	(void)length;

	/* Succeeded: no injected failure. */
	return 0;
}

#endif /* CONFIG_VM_COMMIT_VERIFY */

#endif /* HAL_WINDOW_FAULT_H */

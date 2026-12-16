/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for kern_text_kernel_putc_try() in src/kern/tty/text-display.c,
 * the routine the log draws the HAL's characters with.  The function is cut
 * out of the source by tests/text-putc-try-host-test.sh (the file named by
 * TEXT_TRY_DISPLAY_BODY) and compiled here against stand-ins for the layer
 * around it.  It checks that:
 *   - without a backend nothing happens;
 *   - a backend with putc_try is drawn through it only, never through putc;
 *   - a drawn character advances the generation, a skipped one does not;
 *   - the observers are never told (the observer lock is not taken);
 *   - a backend without putc_try is drawn through kern_text_putc(), which
 *     tells the observers, as before.
 *
 * Run through tests/text-putc-try-host-test.sh.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#define KERN_HEADER_DRIVER_ONLY
#include <kern/text-display.h>

static const struct kern_text_ops *text_ops;
static uint32_t text_generation;
static unsigned putc_calls;
static unsigned try_calls;
static unsigned text_putc_calls;
static unsigned observer_wakes;
static int try_result;

static const struct kern_text_ops *
ops(void)
{
	return text_ops;
}

/* The observers are told here: the HAL's characters must not get this far. */
static void
kern_text_putc(int character)
{
	(void)character;
	text_putc_calls++;
	observer_wakes++;
}

/* Also the observers; never reached by the HAL's characters. */
static void __attribute__((unused))
text_changed(void)
{
	observer_wakes++;
}

static void
backend_putc(int character)
{
	(void)character;
	putc_calls++;
}

static int
backend_putc_try(int character)
{
	(void)character;
	try_calls++;
	return try_result;
}

#include TEXT_TRY_DISPLAY_BODY

static struct kern_text_ops with_try;
static struct kern_text_ops without_try;

int
main(void)
{
	/* No backend: nothing. */
	text_ops = NULL;
	kern_text_kernel_putc_try('a');
	assert(try_calls == 0 && putc_calls == 0 && text_putc_calls == 0 && text_generation == 0);

	with_try.putc = backend_putc;
	with_try.putc_try = backend_putc_try;
	without_try.putc = backend_putc;

	/* Drawn: the try form only, the generation advances, no observer. */
	text_ops = &with_try;
	try_result = 1;
	kern_text_kernel_putc_try('a');
	assert(try_calls == 1 && putc_calls == 0 && text_putc_calls == 0);
	assert(text_generation == 1 && observer_wakes == 0);

	/* Skipped: the generation stays. */
	try_result = 0;
	kern_text_kernel_putc_try('b');
	assert(try_calls == 2 && putc_calls == 0 && text_putc_calls == 0);
	assert(text_generation == 1 && observer_wakes == 0);

	/* A backend without the try form is drawn as the log's records are. */
	text_ops = &without_try;
	kern_text_kernel_putc_try('c');
	assert(try_calls == 2 && text_putc_calls == 1 && observer_wakes == 1);

	puts("text-putc-try-display-host-test: ok");
	return 0;
}

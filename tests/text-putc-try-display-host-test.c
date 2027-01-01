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
 *     tells the observers, as before;
 *   - a skipped character is remembered (kern_text_try_dropped()), a drawn
 *     one is not, and the mark stays;
 *   - after kern_text_fatal_draw_begin() the characters go through the
 *     backend's putc_fatal and nothing else (no putc_try, no generation, no
 *     observer), a backend without it is drawn as before, and showing the
 *     console for a stop (kern_text_reveal_fatal()) does not begin it.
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
static int text_try_dropped;
static int text_fatal_draw;
static unsigned fatal_calls;
static unsigned reveal_fatal_calls;
static unsigned quiet_calls;
static unsigned hold_calls;
static int hold_asked = -1;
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

static void
kern_log_set_quiet(int quiet)
{
	(void)quiet;
	quiet_calls++;
}

static int
kern_log_hold_console(int hold)
{
	hold_asked = hold;
	hold_calls++;
	return 1;
}

static void
backend_putc_fatal(int character)
{
	(void)character;
	fatal_calls++;
}

static void
backend_reveal_fatal(void)
{
	reveal_fatal_calls++;
}

#include TEXT_TRY_DISPLAY_BODY

static struct kern_text_ops with_try;
static struct kern_text_ops without_try;
static struct kern_text_ops with_try_only;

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
	with_try_only.putc = backend_putc;
	with_try_only.putc_try = backend_putc_try;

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

	/* A skipped character is remembered: the first one set the mark above, a later drawn one keeps it. */
	assert(kern_text_try_dropped() == 1);
	text_ops = &with_try;
	try_result = 1;
	kern_text_kernel_putc_try('d');
	assert(kern_text_try_dropped() == 1);

	/* A drawn character alone leaves the mark clear. */
	text_try_dropped = 0;
	kern_text_kernel_putc_try('e');
	assert(kern_text_try_dropped() == 0);
	text_ops = &without_try;
	kern_text_kernel_putc_try('f');
	assert(kern_text_try_dropped() == 0);

	/* Before the begin the fatal form is not used, also when the backend has it. */
	with_try.putc_fatal = backend_putc_fatal;
	with_try.reveal_fatal = backend_reveal_fatal;
	text_ops = &with_try;
	try_calls = 0;
	text_generation = 0;
	kern_text_kernel_putc_try('g');
	assert(fatal_calls == 0 && try_calls == 1 && text_generation == 1);

	/* Showing the console for a stop (the way main.c does) does not begin the fatal drawing. */
	assert(text_fatal_draw == 0);
	kern_text_reveal_fatal();
	assert(reveal_fatal_calls == 1 && quiet_calls == 1 && text_fatal_draw == 0);
	assert(hold_calls == 1 && hold_asked == 0);
	kern_text_kernel_putc_try('h');
	assert(fatal_calls == 0 && try_calls == 2 && text_generation == 2);

	/* After the begin the characters go through the fatal form only. */
	kern_text_fatal_draw_begin();
	assert(text_fatal_draw == 1);
	kern_text_kernel_putc_try('i');
	kern_text_kernel_putc_try('\n');
	assert(fatal_calls == 2 && try_calls == 2 && putc_calls == 0 && text_putc_calls == 2);
	assert(text_generation == 2 && observer_wakes == 2);
	try_result = 0;
	text_try_dropped = 0;
	kern_text_kernel_putc_try('j');
	assert(fatal_calls == 3 && try_calls == 2 && kern_text_try_dropped() == 0);

	/* A backend without the fatal form is drawn as before, and no backend draws nothing. */
	text_ops = &with_try_only;
	try_result = 1;
	kern_text_kernel_putc_try('k');
	assert(fatal_calls == 3 && try_calls == 3);
	text_ops = &without_try;
	kern_text_kernel_putc_try('l');
	assert(fatal_calls == 3 && text_putc_calls == 3);
	text_ops = NULL;
	kern_text_kernel_putc_try('m');
	assert(fatal_calls == 3);

	puts("text-putc-try-display-host-test: ok");
	return 0;
}

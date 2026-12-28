/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display core's decisions about the text console (../gpu-console.c) on
 * the host: the lease count and the return it plans, the flips that move the
 * console off the display, when a return is due, the walk's verdict from the
 * devices' answers, and the reasons logged once.
 *
 * Build and run from the top of the tree:
 *
 *   cc -std=gnu11 -Wall -Wextra -Werror -DKERN_USER_ABI_LP64 -Iinclude -Isrc \
 *      src/drivers/gpu/tests/host-gpu-console-test.c src/drivers/gpu/gpu-console.c -o <out> && <out>
 */

#include "../gpu-console.h"
#include <uapi/errno.h>
#include <stdio.h>
#include <string.h>

/* How many checks failed. */
static unsigned failures;

static void
check(
	const char *what,
	long got,
	long expected)
{
	/* Reports a wrong answer. */
	if (got != expected) {
		printf("FAIL %s: got %ld, expected %ld\n", what, got, expected);
		failures++;
	}
}

/* The screen the console left, and the copy a device reports as the one it shows. */
static const struct kern_boot_framebuffer boot_screen = {
	0xc0000000ULL, 0x800000ULL, 1920U, 1080U, 1920U, 1U
};

/* A state at the start of a boot: no lease, the console drawing. */
static void
fresh(
	struct gpu_console_state *state)
{
	memset(state, 0, sizeof(*state));
	state->console = GPU_CONSOLE_DRAWING;
}

/* A state whose console a flip moved off and whose leases are as given. */
static void
left_with(
	struct gpu_console_state *state,
	unsigned leases)
{
	fresh(state);
	state->leases = leases;
	state->console = GPU_CONSOLE_LEFT;
}

/* One answer: has an op, the answer error, and the boot screen when it is 0. */
static void
answer(
	struct gpu_console_answer *entry,
	unsigned number,
	unsigned has_op,
	int error)
{
	memset(entry, 0, sizeof(*entry));
	entry->number = number;
	entry->has_op = has_op;
	entry->error = error;
	if (error == 0)
		entry->surface = boot_screen;
}

/* The count of leases, the pending return and the underflow mark. */
static void
test_reserve_give(void)
{
	struct gpu_console_state state;

	/* A reserve counts a lease and takes back a waiting return. */
	left_with(&state, 0U);
	state.pending = 1U;
	check("reserve", drv_gpu_console_reserve(&state), 0);
	check("reserve counts", (long)state.leases, 1);
	check("reserve cancels the return", (long)state.pending, 0);

	/* A give of the last lease plans a return at the given time. */
	check("give the last lease", drv_gpu_console_give(&state, 1U, 500U), 1);
	check("give leaves none", (long)state.leases, 0);
	check("give plans a return", (long)state.pending, 1);
	check("give notes the quiet moment", (long)state.zero_tick, 500);
	check("no underflow", (long)state.underflow, 0);

	/* A claim during the wait cancels it, and a later release plans it again. */
	check("reserve in the wait", drv_gpu_console_reserve(&state), 0);
	check("the wait is cancelled", (long)state.pending, 0);
	check("give again", drv_gpu_console_give(&state, 1U, 900U), 1);
	check("the quiet moment moves", (long)state.zero_tick, 900);

	/* Two leases, given one at a time: only the last plans. */
	left_with(&state, 2U);
	check("give one of two", drv_gpu_console_give(&state, 1U, 10U), 0);
	check("one lease left", (long)state.leases, 1);
	check("nothing planned", (long)state.pending, 0);
	check("give the other", drv_gpu_console_give(&state, 1U, 20U), 1);

	/* A close giving several leases back at once. */
	left_with(&state, 3U);
	check("give three", drv_gpu_console_give(&state, 3U, 30U), 1);
	check("three given", (long)state.leases, 0);
	left_with(&state, 3U);
	check("give two of three", drv_gpu_console_give(&state, 2U, 30U), 0);
	check("one is left of three", (long)state.leases, 1);

	/* More given than counted stops at zero and marks the underflow. */
	left_with(&state, 1U);
	check("give too many", drv_gpu_console_give(&state, 2U, 40U), 1);
	check("count stops at zero", (long)state.leases, 0);
	check("underflow marked", (long)state.underflow, 1);

	/* A give of nothing changes nothing. */
	left_with(&state, 0U);
	check("give nothing", drv_gpu_console_give(&state, 0U, 50U), 0);
	check("no return planned for nothing", (long)state.pending, 0);

	/* The console that never left, or left for good, plans nothing. */
	fresh(&state);
	state.leases = 1U;
	check("give while drawing", drv_gpu_console_give(&state, 1U, 60U), 0);
	check("no return while drawing", (long)state.pending, 0);
	state.leases = 1U;
	state.console = GPU_CONSOLE_GONE;
	check("give while gone", drv_gpu_console_give(&state, 1U, 60U), 0);
	check("no return while gone", (long)state.pending, 0);

	/* The count does not wrap. */
	fresh(&state);
	state.leases = UINT_MAX;
	check("reserve overflow", drv_gpu_console_reserve(&state), EOVERFLOW);
	check("overflow changes nothing", (long)state.leases, (long)UINT_MAX);
}

/* The flips and what they do to the console's place. */
static void
test_flip(void)
{
	struct gpu_console_state state;

	/* A leased flip with no lease counted leaves the console. */
	fresh(&state);
	check("leased flip, no lease", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_LEASED), 0);
	check("still drawing", (long)state.console, GPU_CONSOLE_DRAWING);

	/* A leased flip with a lease moves it, and cancels a planned return. */
	fresh(&state);
	state.leases = 1U;
	state.pending = 1U;
	check("leased flip, a lease", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_LEASED), 1);
	check("now left", (long)state.console, GPU_CONSOLE_LEFT);
	check("flip cancels a return", (long)state.pending, 0);

	/* A flip with no lease at all moves it whatever the count. */
	fresh(&state);
	check("unleased flip, no lease", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_UNLEASED), 1);
	check("unleased flip left", (long)state.console, GPU_CONSOLE_LEFT);

	/* A console already off, or gone, is not moved again. */
	left_with(&state, 1U);
	check("flip after left", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_LEASED), 0);
	check("unleased flip after left", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_UNLEASED), 0);
	state.console = GPU_CONSOLE_GONE;
	check("flip after gone", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_LEASED), 0);
	check("gone stays", (long)state.console, GPU_CONSOLE_GONE);

	/* A board that cannot leave makes the place gone; another error does not. */
	left_with(&state, 1U);
	drv_gpu_console_left(&state, ENOTSUP);
	check("left, not supported", (long)state.console, GPU_CONSOLE_GONE);
	left_with(&state, 1U);
	drv_gpu_console_left(&state, EBUSY);
	check("left, busy", (long)state.console, GPU_CONSOLE_LEFT);
	drv_gpu_console_left(&state, 0);
	check("left, done", (long)state.console, GPU_CONSOLE_LEFT);
}

/* When a return is due. */
static void
test_due(void)
{
	struct gpu_console_state state;

	/* No return waits. */
	left_with(&state, 0U);
	check("due, nothing pending", (long)(drv_gpu_console_due(&state, 5000U, 100U) == GPU_CONSOLE_NOT_DUE), 1);

	/* A lease is counted. */
	left_with(&state, 1U);
	state.pending = 1U;
	check("due, a lease", (long)(drv_gpu_console_due(&state, 5000U, 100U) == GPU_CONSOLE_NOT_DUE), 1);

	/* The console is not off the display. */
	left_with(&state, 0U);
	state.pending = 1U;
	state.console = GPU_CONSOLE_DRAWING;
	check("due, drawing", (long)(drv_gpu_console_due(&state, 5000U, 100U) == GPU_CONSOLE_NOT_DUE), 1);
	state.console = GPU_CONSOLE_GONE;
	check("due, gone", (long)(drv_gpu_console_due(&state, 5000U, 100U) == GPU_CONSOLE_NOT_DUE), 1);

	/* The delay: one tick short, exactly, and past. */
	left_with(&state, 0U);
	state.pending = 1U;
	state.zero_tick = 1000U;
	check("due one tick before", (long)drv_gpu_console_due(&state, 1099U, 100U), 1);
	check("due exactly", (long)drv_gpu_console_due(&state, 1100U, 100U), 0);
	check("due one tick past", (long)drv_gpu_console_due(&state, 1101U, 100U), 0);
	check("due after", (long)drv_gpu_console_due(&state, 1500U, 100U), 0);
	check("due at the moment itself", (long)drv_gpu_console_due(&state, 1000U, 100U), 100);
	check("due before the moment", (long)drv_gpu_console_due(&state, 900U, 100U), 100);
	check("due with no delay", (long)drv_gpu_console_due(&state, 1000U, 0U), 0);

	/* A poke makes a return wait with the moment it had. */
	left_with(&state, 0U);
	state.zero_tick = 1000U;
	check("poke", drv_gpu_console_poke(&state), 1);
	check("poke plans a return", (long)state.pending, 1);
	check("poke keeps the moment", (long)state.zero_tick, 1000);
	check("a passed delay is due at once", (long)drv_gpu_console_due(&state, 1100U, 100U), 0);
	left_with(&state, 1U);
	check("poke with a lease", drv_gpu_console_poke(&state), 0);
	check("poke with a lease plans nothing", (long)state.pending, 0);
	fresh(&state);
	check("poke while drawing", drv_gpu_console_poke(&state), 0);
	state.console = GPU_CONSOLE_GONE;
	check("poke while gone", drv_gpu_console_poke(&state), 0);

	/* The return on request. */
	left_with(&state, 0U);
	check("can return", drv_gpu_console_can_return(&state), 1);
	left_with(&state, 1U);
	check("can return, a lease", drv_gpu_console_can_return(&state), 0);
	fresh(&state);
	check("can return, drawing", drv_gpu_console_can_return(&state), 0);
	state.console = GPU_CONSOLE_GONE;
	check("can return, gone", drv_gpu_console_can_return(&state), 0);
}

/* The verdict of the walk, every reason and the order of the checks. */
static void
test_verdict(void)
{
	struct gpu_console_answer answers[3];
	struct kern_boot_framebuffer other;
	unsigned chosen;

	/* No screen was handed over. */
	answer(&answers[0], 0U, 1U, 0);
	check("no boot screen", drv_gpu_console_verdict(answers, 1U, NULL, &chosen), GPU_CONSOLE_STAY_NO_BOOT);

	/* One owner with the same screen. */
	check("one owner", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_RESTART);
	check("the owner", (long)chosen, 0);

	/* The owner is the second device, the first is not the owner. */
	answer(&answers[0], 0U, 1U, ENODEV);
	answer(&answers[1], 1U, 1U, 0);
	check("the second owns it", drv_gpu_console_verdict(answers, 2U, &boot_screen, &chosen), GPU_CONSOLE_RESTART);
	check("the owner is second", (long)chosen, 1);

	/* Every device says it is not theirs. */
	answer(&answers[0], 0U, 1U, ENODEV);
	answer(&answers[1], 1U, 1U, ENODEV);
	check("nobody", drv_gpu_console_verdict(answers, 2U, &boot_screen, &chosen), GPU_CONSOLE_STAY_NOBODY);
	check("no devices", drv_gpu_console_verdict(answers, 0U, &boot_screen, &chosen), GPU_CONSOLE_STAY_NOBODY);

	/* Two devices claim it. */
	answer(&answers[0], 0U, 1U, 0);
	answer(&answers[1], 1U, 1U, 0);
	check("ambiguous", drv_gpu_console_verdict(answers, 2U, &boot_screen, &chosen), GPU_CONSOLE_STAY_AMBIGUOUS);

	/* A device with no op, or one that is busy, or one that failed another way. */
	answer(&answers[0], 0U, 0U, 0);
	check("no op", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_NO_OP);
	check("no op index", (long)chosen, 0);
	answer(&answers[0], 0U, 1U, EBUSY);
	check("busy", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_BUSY);
	answer(&answers[0], 0U, 1U, EIO);
	check("another error", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_BUSY);
	check("in progress is not another error", (long)EINPROGRESS != (long)EIO, 1);
	check("in progress is not busy", (long)EINPROGRESS != (long)EBUSY, 1);
	check("in progress is not no device", (long)EINPROGRESS != (long)ENODEV, 1);
	check("the wait shares no reason", GPU_CONSOLE_STAY_WAIT != GPU_CONSOLE_LOG_UNDERFLOW
	      && GPU_CONSOLE_STAY_WAIT != GPU_CONSOLE_LOG_NO_WORKER && GPU_CONSOLE_STAY_WAIT > GPU_CONSOLE_STAY_RESTART, 1);

	/* A device bringing the screen back makes the walk wait, wherever the others stand. */
	answer(&answers[0], 0U, 1U, EINPROGRESS);
	check("in progress", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_WAIT);
	check("in progress index", (long)chosen, 0);
	answer(&answers[0], 0U, 1U, ENODEV);
	answer(&answers[1], 1U, 1U, EINPROGRESS);
	answer(&answers[2], 2U, 1U, 0);
	check("in progress after no device", drv_gpu_console_verdict(answers, 3U, &boot_screen, &chosen), GPU_CONSOLE_STAY_WAIT);
	check("in progress after no device index", (long)chosen, 1);
	answer(&answers[0], 0U, 1U, EINPROGRESS);
	answer(&answers[1], 1U, 1U, EBUSY);
	check("in progress before busy", drv_gpu_console_verdict(answers, 2U, &boot_screen, &chosen), GPU_CONSOLE_STAY_WAIT);
	check("in progress before busy index", (long)chosen, 0);
	answer(&answers[0], 0U, 1U, EBUSY);
	answer(&answers[1], 1U, 1U, EINPROGRESS);
	check("busy before in progress", drv_gpu_console_verdict(answers, 2U, &boot_screen, &chosen), GPU_CONSOLE_STAY_BUSY);
	check("busy before in progress index", (long)chosen, 0);
	answer(&answers[0], 0U, 0U, 0);
	answer(&answers[1], 1U, 1U, EINPROGRESS);
	check("no op before in progress", drv_gpu_console_verdict(answers, 2U, &boot_screen, &chosen), GPU_CONSOLE_STAY_NO_OP);
	check("no op before in progress index", (long)chosen, 0);
	answer(&answers[0], 0U, 1U, EINPROGRESS);
	answer(&answers[1], 1U, 1U, 0);
	check("in progress beside an owner", drv_gpu_console_verdict(answers, 2U, &boot_screen, &chosen), GPU_CONSOLE_STAY_WAIT);
	check("in progress beside an owner index", (long)chosen, 0);

	/* The first refusal wins, wherever it is, even when another device owns the screen. */
	answer(&answers[0], 0U, 1U, 0);
	answer(&answers[1], 1U, 1U, EBUSY);
	answer(&answers[2], 2U, 0U, 0);
	check("busy before no op", drv_gpu_console_verdict(answers, 3U, &boot_screen, &chosen), GPU_CONSOLE_STAY_BUSY);
	check("busy index", (long)chosen, 1);
	answer(&answers[1], 1U, 0U, 0);
	answer(&answers[2], 2U, 1U, EBUSY);
	check("no op before busy", drv_gpu_console_verdict(answers, 3U, &boot_screen, &chosen), GPU_CONSOLE_STAY_NO_OP);
	check("no op before busy index", (long)chosen, 1);
	answer(&answers[0], 0U, 1U, ENODEV);
	answer(&answers[1], 1U, 1U, ENODEV);
	answer(&answers[2], 2U, 1U, EBUSY);
	check("busy after the others said no", drv_gpu_console_verdict(answers, 3U, &boot_screen, &chosen), GPU_CONSOLE_STAY_BUSY);

	/* A device that owns the screen but shows another one, one field at a time. */
	answer(&answers[0], 0U, 1U, 0);
	other = boot_screen;
	other.physical_base += 0x1000U;
	answers[0].surface = other;
	check("another address", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_MISMATCH);
	other = boot_screen;
	other.width -= 1U;
	answers[0].surface = other;
	check("another width", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_MISMATCH);
	other = boot_screen;
	other.height -= 1U;
	answers[0].surface = other;
	check("another height", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_MISMATCH);
	other = boot_screen;
	other.pitch += 64U;
	answers[0].surface = other;
	check("another pitch", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_MISMATCH);
	other = boot_screen;
	other.format += 1U;
	answers[0].surface = other;
	check("another format", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_MISMATCH);

	/* The size alone does not matter: a driver may count only the visible rows. */
	other = boot_screen;
	other.size -= 0x1000U;
	answers[0].surface = other;
	check("another size", drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_RESTART);

	/* A caller that does not want the index. */
	check("no index wanted", drv_gpu_console_verdict(answers, 1U, &boot_screen, NULL), GPU_CONSOLE_RESTART);
}

/* The answer a driver gives from its four facts, in every combination. */
static void
test_answer(void)
{
	struct gpu_console_scan scan;
	unsigned combination;
	int expected;
	char name[64];

	/* Each of the sixteen combinations of the four facts. */
	for (combination = 0U; combination < 16U; combination++) {
		scan.on_device = (combination & 1U) != 0U;
		scan.leased = (combination & 2U) != 0U;
		scan.failed = (combination & 4U) != 0U;
		scan.shows_boot = (combination & 8U) != 0U;

		/* The boot framebuffer is another device's first, whatever else holds. */
		expected = 0;
		if (scan.on_device == 0U)
			expected = ENODEV;
		else if (scan.leased != 0U || scan.failed != 0U || scan.shows_boot == 0U)
			expected = EBUSY;

		snprintf(name, sizeof(name), "answer %u", combination);
		check(name, drv_gpu_console_answer(&scan), expected);
	}

	/* Spot checks of the named cases, so a wrong table above cannot hide a wrong order. */
	scan.on_device = 0U;
	scan.leased = 1U;
	scan.failed = 1U;
	scan.shows_boot = 0U;
	check("another device's screen is ENODEV even when busy", drv_gpu_console_answer(&scan), ENODEV);
	scan.on_device = 1U;
	scan.leased = 0U;
	scan.failed = 1U;
	scan.shows_boot = 1U;
	check("a failed display is EBUSY", drv_gpu_console_answer(&scan), EBUSY);
	scan.failed = 0U;
	check("the one answer of 0", drv_gpu_console_answer(&scan), 0);
}

/* Where the boot framebuffer lies against a range, with the edges and the wraps. */
static void
test_within(void)
{
	struct kern_boot_framebuffer screen;

	screen = boot_screen;

	/* The range is exactly the framebuffer. */
	check("exact", drv_gpu_console_within(&screen, 0xc0000000ULL, 0x800000ULL), 1);

	/* A range that holds the whole framebuffer. */
	check("inside", drv_gpu_console_within(&screen, 0xbf000000ULL, 0x2000000ULL), 1);

	/* A range that ends one byte short of the framebuffer's end. */
	check("one byte short at the end", drv_gpu_console_within(&screen, 0xc0000000ULL, 0x7fffffULL), 0);

	/* A range that starts one byte after the framebuffer starts. */
	check("one byte late at the start", drv_gpu_console_within(&screen, 0xc0000001ULL, 0x800000ULL), 0);

	/* A range wholly elsewhere. */
	check("elsewhere", drv_gpu_console_within(&screen, 0x1000ULL, 0x1000ULL), 0);

	/* A range of no bytes. */
	check("range of no bytes", drv_gpu_console_within(&screen, 0xc0000000ULL, 0U), 0);

	/* A framebuffer of no bytes. */
	screen.size = 0U;
	check("framebuffer of no bytes", drv_gpu_console_within(&screen, 0xc0000000ULL, 0x800000ULL), 0);

	/* A range that wraps past the end of the address space. */
	screen = boot_screen;
	check("range wraps", drv_gpu_console_within(&screen, UINT64_MAX - 0x1000ULL, 0x10000000ULL), 0);

	/* A framebuffer that wraps past the end of the address space. */
	screen.physical_base = UINT64_MAX - 0x1000ULL;
	screen.size = 0x2000ULL;
	check("framebuffer wraps", drv_gpu_console_within(&screen, 0ULL, UINT64_MAX), 0);

	/* A framebuffer that ends at the very top of the address space is not a wrap. */
	screen.physical_base = UINT64_MAX - 0xfffULL;
	screen.size = 0xfffULL;
	check("framebuffer ends at the top", drv_gpu_console_within(&screen, UINT64_MAX - 0xfffULL, 0xfffULL), 1);
}

/* The result of a restart, and the reasons logged once. */
static void
test_returned_log(void)
{
	struct gpu_console_state state;
	unsigned reason;

	/* Done: drawing again, and the waiting return is over. */
	left_with(&state, 0U);
	state.pending = 1U;
	drv_gpu_console_returned(&state, 0);
	check("returned, done", (long)state.console, GPU_CONSOLE_DRAWING);
	check("returned, done, no return waits", (long)state.pending, 0);

	/* Never again: gone. */
	left_with(&state, 0U);
	state.pending = 1U;
	drv_gpu_console_returned(&state, ENOTSUP);
	check("returned, not supported", (long)state.console, GPU_CONSOLE_GONE);
	check("returned, not supported, no return waits", (long)state.pending, 0);

	/* A failure: still off, no return waits. */
	left_with(&state, 0U);
	state.pending = 1U;
	drv_gpu_console_returned(&state, EIO);
	check("returned, failed", (long)state.console, GPU_CONSOLE_LEFT);
	check("returned, failed, no return waits", (long)state.pending, 0);

	/* Each reason is logged once. */
	fresh(&state);
	check("log first", drv_gpu_console_log_once(&state, GPU_CONSOLE_STAY_NO_OP), 1);
	check("log again", drv_gpu_console_log_once(&state, GPU_CONSOLE_STAY_NO_OP), 0);
	check("log another", drv_gpu_console_log_once(&state, GPU_CONSOLE_STAY_BUSY), 1);
	check("log the first still", drv_gpu_console_log_once(&state, GPU_CONSOLE_STAY_NO_OP), 0);
	for (reason = GPU_CONSOLE_STAY_NO_BOOT; reason <= GPU_CONSOLE_STAY_RESTART; reason++)
		(void)drv_gpu_console_log_once(&state, reason);
	check("every reason logged", drv_gpu_console_log_once(&state, GPU_CONSOLE_STAY_RESTART), 0);
	check("a reason with no bit", drv_gpu_console_log_once(&state, 40U), 0);
}

/*
 * The orders the system goes through: a handoff whose claim comes before
 * the delay, a flip racing a release, a close with no release, and a quiet
 * display that comes back.
 */
static void
test_scenes(void)
{
	struct gpu_console_state state;
	uint64_t wait;

	/* The first client claims and flips: the console leaves. */
	fresh(&state);
	check("claim", drv_gpu_console_reserve(&state), 0);
	check("flip", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_LEASED), 1);

	/* A release, then a claim before the delay, then a flip and a release: only the last return stands. */
	check("release", drv_gpu_console_give(&state, 1U, 1000U), 1);
	check("claim in the delay", drv_gpu_console_reserve(&state), 0);
	wait = drv_gpu_console_due(&state, 1100U, 2000U);
	check("a claim ends the wait", (long)(wait == GPU_CONSOLE_NOT_DUE), 1);
	check("second flip finds it already off", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_LEASED), 0);
	check("second release", drv_gpu_console_give(&state, 1U, 3000U), 1);
	check("not due before the delay", (long)drv_gpu_console_due(&state, 4999U, 2000U), 1);
	check("due after the delay", (long)drv_gpu_console_due(&state, 5000U, 2000U), 0);

	/* The return is decided and done. */
	drv_gpu_console_returned(&state, 0);
	check("back on the display", (long)state.console, GPU_CONSOLE_DRAWING);
	check("nothing waits", (long)(drv_gpu_console_due(&state, 9000U, 2000U) == GPU_CONSOLE_NOT_DUE), 1);

	/* A flip that arrives after the release does not move it off. */
	fresh(&state);
	check("claim", drv_gpu_console_reserve(&state), 0);
	check("release without a flip", drv_gpu_console_give(&state, 1U, 10U), 0);
	check("a late flip does not move the console", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_LEASED), 0);
	check("console draws", (long)state.console, GPU_CONSOLE_DRAWING);

	/* An open that exits without a release: the close gives its claims back. */
	fresh(&state);
	check("claim one", drv_gpu_console_reserve(&state), 0);
	check("claim two", drv_gpu_console_reserve(&state), 0);
	check("flip", drv_gpu_console_flip(&state, GPU_CONSOLE_FLIP_LEASED), 1);
	check("close with two claims", drv_gpu_console_give(&state, 2U, 100U), 1);
	check("quiet", (long)state.leases, 0);
	check("a return is due", (long)drv_gpu_console_due(&state, 100U + 2000U, 2000U), 0);
}

/* Which devices the walk asks. */
static void
test_askable(void)
{
	struct gpu_console_answer answers[1];
	unsigned chosen;

	/* A device that is there and not being reset is asked, the GPU's failure being no reason not to. */
	check("askable", drv_gpu_console_askable(1U, 0U), 1);
	check("withdrawn is not askable", drv_gpu_console_askable(0U, 0U), 0);
	check("being reset is not askable", drv_gpu_console_askable(1U, 1U), 0);
	check("withdrawn and being reset is not askable", drv_gpu_console_askable(0U, 1U), 0);

	/* A failed device's display answers for itself: the console comes back on it. */
	answer(&answers[0], 0U, 1U, 0);
	check("a failed device that shows the boot screen brings the console back",
	      drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_RESTART);

	/* A device not asked is answered busy, which keeps the console off. */
	answer(&answers[0], 0U, 1U, EBUSY);
	check("a device not asked keeps the console off",
	      drv_gpu_console_verdict(answers, 1U, &boot_screen, &chosen), GPU_CONSOLE_STAY_BUSY);
}

int
main(void)
{
	/* The pieces. */
	test_reserve_give();
	test_flip();
	test_due();
	test_verdict();
	test_askable();
	test_answer();
	test_within();
	test_returned_log();

	/* The orders of events. */
	test_scenes();

	/* Reports the result. */
	if (failures != 0U) {
		printf("host-gpu-console: %u check(s) failed\n", failures);
		return 1;
	}
	printf("host-gpu-console: all checks passed\n");
	return 0;
}

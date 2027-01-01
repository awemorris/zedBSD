/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the VideoCore display's planes: what a commit may read, and
 * the images an unfinished restore leaves behind.  It is compiled twice,
 * with display-flip.c and with hvs6-flip.c; no list reaches a hardware.
 *
 * Build and run:
 *   sh tests/videocore-flip-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <string.h>

#ifdef TEST_HVS6
#include "drivers/gpu/videocore/display/hvs6-flip.c"
#else
#include "drivers/gpu/videocore/display/display-flip.c"
#endif

/* The list the console is shown with. */
#define TEST_CONSOLE_LIST	100U

/* The display under test, large enough for either generation, and its owner. */
static union {
	struct bcm2711_display base;
#ifdef TEST_HVS6
	struct bcm2712_display hvs6;
#endif
} test_display;
static struct bcm2711_flip_owner test_owner;

/* What a commit's cache clean is given, and an image's identity. */
static uint8_t test_memory[16];
static int test_image;

static void test_start(uint32_t width, uint32_t height);
static int test_commit(unsigned plane, uint32_t width, uint32_t height);
static unsigned test_check(const char *name, int ok);

/* Runs every check. */
int
main(void)
{
	struct bcm2711_display *display;
	unsigned failures;
	bool shown;
	int error;

	/* A failure's line is out even when a later check stops the program. */
	(void)setvbuf(stdout, NULL, _IONBF, 0);

	/* 3840x2160 at 60 Hz: a page alone is shown, though it passes the budget. */
	display = &test_display.base;
	test_start(3840U, 2160U);
	error = test_commit(0U, 3840U, 2160U);
	failures = test_check("a page at 3840x2160 and 60 Hz", error == 0);

	/* An overlay over it is more than the output reads for its page. */
	error = test_commit(1U, 1280U, 720U);
	failures += test_check("no room for an overlay there", error == ENOSPC);

	/* 1920x1080: a page and two overlays as large fit the budget. */
	test_start(1920U, 1080U);
	error = test_commit(0U, 1920U, 1080U);
	failures += test_check("a page at 1920x1080", error == 0);
	error = test_commit(1U, 1920U, 1080U);
	failures += test_check("an overlay at 1920x1080", error == 0);
	error = test_commit(2U, 1920U, 1080U);
	failures += test_check("a second overlay at 1920x1080", error == 0);

	/* The console is shown as it was once nothing is borrowed. */
	test_start(1920U, 1080U);
	shown = bcm2711_display_flip_console_shown(display);
	failures += test_check("the console is shown", shown);

	/* An image a late console left on an overlay keeps the restore and the detach. */
	display->flip.overlays[1].hold = (struct bcm2711_buffer *)(void *)&test_image;
	shown = bcm2711_display_flip_console_shown(display);
	failures += test_check("a held overlay asks for a restore", !shown);
	error = bcm2711_display_flip_detach(display);
	failures += test_check("a held overlay keeps the detach busy", error == EBUSY);

	/* One line says how it went. */
	if (failures != 0) {
		printf("videocore flip: %u failures\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("videocore flip ok\n");
	return 0;
}

/*
 * The kernel as the code under test sees it.
 */

/* Takes a lock: the test has one thread. */
unsigned long
spin_lock_irqsave(
	struct spinlock *lock)
{
	(void)lock;

	/* Succeeded: no interrupt state is kept. */
	return 0;
}

/* Gives a lock back. */
void
spin_unlock_irqrestore(
	struct spinlock *lock,
	unsigned long enabled)
{
	(void)lock;
	(void)enabled;
}

/* Takes the clock's mutex: the test has one thread. */
void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

/* Gives the clock's mutex back. */
void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

/* Maps a picture: every one is the same few bytes, which nothing reads. */
void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	(void)address;

	/* Succeeded: the stand-in. */
	return test_memory;
}

/* Cleans a picture's bytes: nothing to do. */
void
kern_dcache_clean_range(
	const void *address,
	size_t size)
{
	(void)address;
	(void)size;
}

/* Orders device writes: nothing to do. */
void
kern_io_write_barrier(void)
{
}

/* Starts an output at 60 Hz that shows the console and is lent to one owner. */
static void
test_start(
	uint32_t width,
	uint32_t height)
{
	struct bcm2711_display *display;

	/* The output as the firmware left it. */
	memset(&test_display, 0, sizeof(test_display));
	display = &test_display.base;
	display->screen.physical = 0x10000000U;
	display->screen.width = width;
	display->screen.height = height;
	display->screen.pitch = width * 4U;
	display->screen.size = (uint64_t)width * 4U * height;
	display->screen.format = BCM2711_FLIP_FORMAT_BGRA;
	display->refresh_millihz = 60000U;
	display->max_core_hz = 700000000U;
	display->console_core_hz = 700000000U;

	/* The console's list is the adopted one. */
#ifdef TEST_HVS6
	test_display.hvs6.version = 0x54U;
	test_display.hvs6.own_head = TEST_CONSOLE_LIST;
	display->flip.active_list = console_list(display);
#else
	display->flip.active_list = FLIP_CONSOLE_LIST;
#endif

	/* One lease owns the planes. */
	display->flip.initialized = true;
	display->flip.attached = true;
	display->flip.core_hz = display->console_core_hz;
	test_owner.session = &test_owner;
	test_owner.lease = 7U;
	display->flip.owner = test_owner.session;
	display->flip.lease = test_owner.lease;
}

/* Commits an unscaled picture of a size on one plane; no list goes out. */
static int
test_commit(
	unsigned plane,
	uint32_t width,
	uint32_t height)
{
	struct bcm2711_flip_change change;
	uint64_t serial;
	uint64_t adopted;
	int error;

	/* Two lists are out already, so the record waits for an adoption. */
	test_display.base.flip.pending_count = 2U;

	/* The picture, at the output's origin. */
	memset(&change, 0, sizeof(change));
	change.plane = plane;
	change.serial = test_display.base.flip.state_serial + 1U;
	change.shown = true;
	change.image = true;
	change.frame.physical = 0x20000000U + plane * 0x04000000U;
	change.frame.width = width;
	change.frame.height = height;
	change.frame.pitch = width * 4U;
	change.frame.size = (uint64_t)width * 4U * height;
	change.frame.format = BCM2711_FLIP_FORMAT_BGRA;
	change.hold = (struct bcm2711_buffer *)(void *)&test_image;
	change.src_width = width;
	change.src_height = height;
	change.dst_width = width;
	change.dst_height = height;

	/* Reports what the commit said. */
	error = bcm2711_display_flip_commit(&test_display.base, &test_owner, &change, 1U, &serial, &adopted);
	return error;
}

/* Prints a failed check; reports 1 for a failure. */
static unsigned
test_check(
	const char *name,
	int ok)
{
	/* A passed check says nothing. */
	if (ok)
		return 0;

	/* Names the failed one. */
	printf("FAIL: %s\n", name);
	return 1;
}

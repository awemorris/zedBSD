/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PowerVR display node's plane bookkeeping (../powervr/display/display.c
 * and dc8200-flip.c) on the host, against a simulated display controller:
 * the vertical blanks are a counter the test moves, a commit records what
 * it wrote, and a wait for a blank either reaches it or stalls.
 *
 * It checks what the overlay plane's underlay (a video below the primary)
 * relies on: a commit staged behind one in flight is written without a
 * further request (the kicker's step) and also by a present that comes
 * first, in the present's own commit; a present never adopts a number whose
 * overlay state was not written; an overlay buffer the owner destroys while
 * only the overlay holds it is freed once the plane let it go, and not
 * before; a stalled commit loses the output only until the blanks come
 * again; a wait that sleeps behind another waiter sleeps rather than
 * failing at once.  Each case fails on the code before these were fixed.
 *
 * cc -std=c11 -Wall -Wextra -Werror -Iinclude -Isrc -DKERN_UAPI_NATIVE \
 *    src/drivers/gpu/tests/host-powervr-display-test.c -o <out> && <out>
 */

#include "../powervr/display/display.c"
#include "../powervr/display/dc8200-flip.c"
#include "../gpu-console.c"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The simulated screen: the loader's 1080p, 32-bit framebuffer. */
#define TEST_WIDTH		1920U
#define TEST_HEIGHT		1080U
#define TEST_PITCH		(TEST_WIDTH * 4U)

/* The simulated video frames: 640x360 NV12, rows of 640 bytes. */
#define TEST_VIDEO_WIDTH	640U
#define TEST_VIDEO_HEIGHT	360U

/* The page size the simulated buffers are made of, and the most pages one has. */
#define TEST_PAGE		4096U
#define TEST_PAGES_MAX		2048U

/*
 * A render buffer as the simulated render node lends it: its size and
 * whether its reference was given back.
 */
struct powervr_buffer {
	uint64_t bytes;
	int released;
};

/*
 * The simulated display controller and kernel services.
 *
 * sequence is the blank count; stall makes every wait for a blank fail as
 * the real one does after 100 ms without a blank.  writes counts commits;
 * overlay_y is the overlay's luma address last written (0 when the
 * overlay was last written hidden) and overlay_writes the overlay writes;
 * primary_below whether the primary was last written blended over an
 * overlay below it.  ticks is the scheduler's clock, moved by every sleep.
 * bad_waits counts sleeps asked with flags a sleep refuses; other_waiter
 * makes a sleep stand for another thread that was waiting for the commit
 * in flight and saw it taken.  buffers_live counts lent render buffers not
 * given back.
 */
struct test_sim {
	uint64_t sequence;
	int stall;
	int ready;
	unsigned writes;
	unsigned overlay_writes;
	uint64_t overlay_y;
	int primary_below;
	uint64_t ticks;
	unsigned bad_waits;
	unsigned sleeps;
	int other_waiter;
	int buffers_live;
	int verbose;
};

/* The simulation; one test runs at a time on one thread. */
static struct test_sim sim;

/* The pages of every simulated buffer's backing, one run each, handed out in turn. */
static uint64_t test_pages[TEST_PAGES_MAX];

/* The screen's pixels, which the copies write. */
static uint8_t *test_screen;

/* The next physical address a simulated buffer starts at; below 4 GiB. */
static uint64_t test_next_physical;

/* The bytes the next lent render buffer has. */
static uint64_t sim_lend_bytes;

/* Resources a step outside a request let go of (the simulated other thread), freed at the next request's end. */
static struct powervr_display_resource *sim_freed[POWERVR_DISPLAY_FREED_MAX];
static unsigned sim_freed_count;

/*
 * The case's imported resources, each until the case destroys it, and the
 * render buffers lent during the case, freed when it ends.
 */
#define TEST_RESOURCES_MAX	16U
static struct powervr_display_resource *test_resources[TEST_RESOURCES_MAX];
static unsigned test_resource_count;
static struct powervr_buffer *test_buffers[TEST_RESOURCES_MAX];
static unsigned test_buffer_count;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void test_reset(void);
static struct powervr_display_session *test_open(void);
static uint64_t test_claim(struct powervr_display_session *session);
static struct powervr_display_resource *test_import(struct powervr_display_session *session, uint32_t format);
static int test_overlay(struct powervr_display_session *session, uint64_t lease, struct powervr_display_resource *resource, int below, uint64_t serial, uint64_t *sequence);
static int test_hide(struct powervr_display_session *session, uint64_t lease, uint64_t serial, uint64_t *sequence);
static int test_present(struct powervr_display_session *session, uint64_t lease, struct powervr_display_resource *resource, uint64_t *sequence);
static int test_wait(struct powervr_display_session *session, uint64_t lease, uint64_t sequence, uint64_t timeout_ns);
static void test_kick(void);
static void test_destroy(struct powervr_display_session *session, struct powervr_display_resource *resource);
static void test_end(struct powervr_display_session *session, uint64_t lease);
static void case_staged_written_by_kicker(void);
static void case_present_folds_staged(void);
static void case_present_during_commit(void);
static void case_destroyed_overlay_freed(void);
static void case_retired_kept_until_taken(void);
static void case_lost_commit_recovers(void);
static void case_wait_behind_waiter(void);
static void case_crash_frees_overlay(void);
static void case_console_surface(void);

/*
 * Runs every case and reports the count.
 *
 * The exit status is zero only when every check held.
 */
int
main(
	int argc,
	char **argv)
{
	/* -v writes the node's log lines too. */
	sim.verbose = 0;
	if (argc > 1 && strcmp(argv[1], "-v") == 0)
		sim.verbose = 1;

	/* The screen the copies write. */
	test_screen = calloc((size_t)TEST_PITCH * TEST_HEIGHT, 1U);
	if (test_screen == NULL) {
		printf("host-powervr-display-test: no memory\n");
		return 1;
	}

	/* The cases, each from a fresh node. */
	case_staged_written_by_kicker();
	case_present_folds_staged();
	case_present_during_commit();
	case_destroyed_overlay_freed();
	case_retired_kept_until_taken();
	case_lost_commit_recovers();
	case_wait_behind_waiter();
	case_crash_frees_overlay();
	case_console_surface();

	free(test_screen);

	/* Reports the tally. */
	printf("host-powervr-display-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/*
 * An overlay commit that comes while another is in flight is staged; once
 * the commit in flight is taken, the kicker's step writes it without any
 * further request, and its number is adopted when that write is taken.
 */
static void
case_staged_written_by_kicker(
	void)
{
	struct powervr_display_session *session;
	struct powervr_display_resource *primary;
	struct powervr_display_resource *first;
	struct powervr_display_resource *second;
	uint64_t lease;
	uint64_t sequence;
	int error;

	/* A lease showing a primary frame. */
	test_reset();
	session = test_open();
	lease = test_claim(session);
	primary = test_import(session, GPU_PIXEL_BGRA8888);
	first = test_import(session, GPU_PIXEL_NV12);
	second = test_import(session, GPU_PIXEL_NV12);
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "kicker: present");

	/* The first overlay frame is written at once; the second waits behind it. */
	error = test_overlay(session, lease, first, 1, 1U, &sequence);
	check(error == 0, "kicker: first overlay commit");
	check(sim.overlay_y == first->frame.physical, "kicker: first overlay written");
	error = test_overlay(session, lease, second, 1, 2U, &sequence);
	check(error == 0, "kicker: second overlay commit");
	check(sim.overlay_y == first->frame.physical, "kicker: second staged behind the first");

	/* The blanks pass; the kicker alone writes the second. */
	sim.sequence += POWERVR_FLIP_LATCH_BLANKS;
	test_kick();
	check(sim.overlay_y == second->frame.physical, "kicker: second written without a request");
	check(board_display.adopted_sequence < sequence, "kicker: second not adopted before its taking");
	sim.sequence += POWERVR_FLIP_LATCH_BLANKS;
	error = test_wait(session, lease, sequence, 0U);
	check(error == 0, "kicker: second adopted once taken");

	test_end(session, lease);
}

/*
 * A present that comes while an overlay change is staged writes the change
 * in its own commit, and its number is adopted with the overlay on the
 * screen; the primary is blended against the overlay written with it.
 */
static void
case_present_folds_staged(
	void)
{
	struct powervr_display_session *session;
	struct powervr_display_resource *primary;
	struct powervr_display_resource *first;
	struct powervr_display_resource *second;
	uint64_t lease;
	uint64_t sequence;
	uint64_t staged_sequence;
	int error;

	/* A lease showing a primary frame and an overlay below it. */
	test_reset();
	session = test_open();
	lease = test_claim(session);
	primary = test_import(session, GPU_PIXEL_BGRA8888);
	first = test_import(session, GPU_PIXEL_NV12);
	second = test_import(session, GPU_PIXEL_NV12);
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "fold: present");
	error = test_overlay(session, lease, first, 1, 1U, &sequence);
	check(error == 0, "fold: first overlay");

	/* The second overlay frame is staged, now above the primary. */
	error = test_overlay(session, lease, second, 0, 2U, &staged_sequence);
	check(error == 0, "fold: second overlay staged");
	check(sim.overlay_y == first->frame.physical, "fold: second not yet written");

	/* The next present (no kicker ran) writes it with the frame. */
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "fold: second present");
	check(sim.overlay_y == second->frame.physical, "fold: the present wrote the staged overlay");
	check(sim.primary_below == 0, "fold: the primary blended against the overlay written");
	check(board_display.adopted_sequence >= staged_sequence, "fold: the staged number adopted with the present");
	check(board_display.staged[1].dirty == 0, "fold: nothing left staged");

	test_end(session, lease);
}

/*
 * A present's number is not adopted past an overlay change it did not
 * write: the change is written after the frame, and the number is adopted
 * once that write is taken.
 */
static void
case_present_during_commit(
	void)
{
	struct gpu_display_plane_state state;
	struct powervr_display_resource *freed[POWERVR_DISPLAY_FREED_MAX];
	unsigned count;
	struct powervr_display_session *session;
	struct powervr_display_resource *primary;
	struct powervr_display_resource *first;
	struct powervr_display_resource *second;
	struct powervr_display_resource *resource;
	uint64_t lease;
	uint64_t sequence;
	int shown;
	int error;

	/* A lease with a commit in flight. */
	test_reset();
	session = test_open();
	lease = test_claim(session);
	primary = test_import(session, GPU_PIXEL_BGRA8888);
	first = test_import(session, GPU_PIXEL_NV12);
	second = test_import(session, GPU_PIXEL_NV12);
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "after: present");
	error = test_overlay(session, lease, first, 1, 1U, &sequence);
	check(error == 0, "after: first overlay");

	/* A change staged while a present's frame is being taken, as another thread would. */
	board_display.staged[1].dirty = 0;
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "after: second present");
	board_display.pending_sequence = board_display.sequence + 1U;
	board_display.sequence++;
	memset(&state, 0, sizeof(state));
	state.plane = 1U;
	state.flags = GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_IMAGE | GPU_DISPLAY_PLANE_BELOW;
	state.serial = 3U;
	state.width = TEST_VIDEO_WIDTH;
	state.height = TEST_VIDEO_HEIGHT;
	state.stride = TEST_VIDEO_WIDTH;
	state.format = GPU_PIXEL_NV12;
	state.src_width = TEST_VIDEO_WIDTH;
	state.src_height = TEST_VIDEO_HEIGHT;
	state.dst_width = TEST_VIDEO_WIDTH;
	state.dst_height = TEST_VIDEO_HEIGHT;
	state.wait_fd = -1;
	count = 0U;
	error = commit_plane_check(&board_display, session, second, &state, &resource, &shown);
	check(error == 0, "after: staged during the frame");
	if (error == 0)
		commit_plane_apply(&board_display, &state, resource, shown, freed, &count);
	board_display.sequence--;

	/* The present after it writes it and adopts its number only with that write. */
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "after: third present");
	check(sim.overlay_y == second->frame.physical, "after: the staged overlay written");
	check(board_display.adopted_sequence >= board_display.pending_sequence, "after: adoption covers the staged number");

	test_end(session, lease);
}

/*
 * An overlay buffer whose owner destroys it while only the overlay plane
 * holds it (no flip hold) is freed once the plane let it go and that was
 * taken, and not before.
 */
static void
case_destroyed_overlay_freed(
	void)
{
	struct powervr_display_session *session;
	struct powervr_display_resource *primary;
	struct powervr_display_resource *video;
	struct powervr_buffer *buffer;
	uint64_t lease;
	uint64_t sequence;
	int live;
	int error;

	/* A lease showing a video frame on the overlay. */
	test_reset();
	session = test_open();
	lease = test_claim(session);
	primary = test_import(session, GPU_PIXEL_BGRA8888);
	video = test_import(session, GPU_PIXEL_NV12);
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "destroy: present");
	error = test_overlay(session, lease, video, 1, 1U, &sequence);
	check(error == 0, "destroy: overlay shown");
	sim.sequence += POWERVR_FLIP_LATCH_BLANKS;
	error = test_wait(session, lease, sequence, 0U);
	check(error == 0, "destroy: overlay taken");

	/* The owner destroys it while it is shown: it stays. */
	buffer = video->buffer;
	live = sim.buffers_live;
	test_destroy(session, video);
	check(buffer->released == 0, "destroy: kept while shown");

	/* The plane hides it; it stays until the hiding is taken, then goes. */
	error = test_hide(session, lease, 2U, &sequence);
	check(error == 0, "destroy: hidden");
	check(buffer->released == 0, "destroy: kept until the hiding is taken");
	sim.sequence += POWERVR_FLIP_LATCH_BLANKS;
	error = test_wait(session, lease, sequence, 0U);
	check(error == 0, "destroy: hiding taken");
	check(buffer->released == 1, "destroy: freed once let go");
	check(sim.buffers_live == live - 1, "destroy: one buffer given back");

	test_end(session, lease);
}

/*
 * The buffer an overlay commit replaced stays held until a commit written
 * after it is taken, also when the owner destroys it meanwhile.
 */
static void
case_retired_kept_until_taken(
	void)
{
	struct powervr_display_session *session;
	struct powervr_display_resource *primary;
	struct powervr_display_resource *first;
	struct powervr_display_resource *second;
	struct powervr_buffer *buffer;
	uint64_t lease;
	uint64_t sequence;
	int error;

	/* The first frame shown and taken. */
	test_reset();
	session = test_open();
	lease = test_claim(session);
	primary = test_import(session, GPU_PIXEL_BGRA8888);
	first = test_import(session, GPU_PIXEL_NV12);
	second = test_import(session, GPU_PIXEL_NV12);
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "retired: present");
	error = test_overlay(session, lease, first, 1, 1U, &sequence);
	check(error == 0, "retired: first");
	sim.sequence += POWERVR_FLIP_LATCH_BLANKS;
	error = test_wait(session, lease, sequence, 0U);
	check(error == 0, "retired: first taken");

	/* The second replaces it; the first is destroyed before the second is taken. */
	error = test_overlay(session, lease, second, 1, 2U, &sequence);
	check(error == 0, "retired: second");
	buffer = first->buffer;
	test_destroy(session, first);
	check(buffer->released == 0, "retired: kept while the controller may read it");
	sim.sequence += POWERVR_FLIP_LATCH_BLANKS;
	error = test_wait(session, lease, sequence, 0U);
	check(error == 0, "retired: second taken");
	check(buffer->released == 1, "retired: freed once the second is taken");

	test_end(session, lease);
}

/*
 * A commit whose blanks stop counts the output lost only until they come
 * again: the next commit then writes the state back, and the lease's
 * presents work again.
 */
static void
case_lost_commit_recovers(
	void)
{
	struct powervr_display_session *session;
	struct powervr_display_resource *primary;
	struct powervr_display_resource *first;
	struct powervr_display_resource *second;
	uint64_t lease;
	uint64_t sequence;
	int error;

	/* An overlay commit in flight when the blanks stop. */
	test_reset();
	session = test_open();
	lease = test_claim(session);
	primary = test_import(session, GPU_PIXEL_BGRA8888);
	first = test_import(session, GPU_PIXEL_NV12);
	second = test_import(session, GPU_PIXEL_NV12);
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "lost: present");
	error = test_overlay(session, lease, first, 1, 1U, &sequence);
	check(error == 0, "lost: overlay");
	sim.stall = 1;
	error = test_wait(session, lease, sequence, 100000000U);
	check(error != 0, "lost: the stalled commit is not adopted");
	check(board_display.commit_lost == 1, "lost: the output counts as lost");

	/* While the blanks stay away, commits are refused. */
	error = test_overlay(session, lease, second, 1, 2U, &sequence);
	check(error == ENXIO, "lost: refused while no blank comes");

	/* The blanks come again: the next commit is written with the state written back. */
	sim.stall = 0;
	sim.sequence++;
	error = test_overlay(session, lease, second, 1, 3U, &sequence);
	check(error == 0, "lost: accepted once the blanks come");
	check(sim.overlay_y == second->frame.physical, "lost: written");
	sim.sequence += POWERVR_FLIP_LATCH_BLANKS;
	error = test_wait(session, lease, sequence, 0U);
	check(error == 0, "lost: adopted again");
	check(board_display.flip.lost == 0, "lost: the primary is back");

	/* A present works again. */
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "lost: present after the recovery");

	test_end(session, lease);
}

/*
 * A wait that finds another thread waiting for the commit in flight sleeps
 * until that commit is taken, with a sleep the kernel accepts, instead of
 * failing at once with ETIMEDOUT.
 */
static void
case_wait_behind_waiter(
	void)
{
	struct powervr_display_session *session;
	struct powervr_display_resource *primary;
	struct powervr_display_resource *video;
	uint64_t lease;
	uint64_t sequence;
	int error;

	/* An overlay commit in flight that another thread waits for. */
	test_reset();
	session = test_open();
	lease = test_claim(session);
	primary = test_import(session, GPU_PIXEL_BGRA8888);
	video = test_import(session, GPU_PIXEL_NV12);
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "behind: present");
	error = test_overlay(session, lease, video, 1, 1U, &sequence);
	check(error == 0, "behind: overlay");
	board_display.waiter_active = 1;
	sim.other_waiter = 1;

	/* The wait sleeps behind it and sees the adoption. */
	error = test_wait(session, lease, sequence, 1000000000U);
	check(error == 0, "behind: adopted after sleeping");
	check(sim.bad_waits == 0U, "behind: every sleep had valid flags");
	check(sim.sleeps != 0U, "behind: it slept");

	/* The other thread's wait is over either way. */
	board_display.waiter_active = 0;
	sim.other_waiter = 0;

	test_end(session, lease);
}

/*
 * A compositor that dies while a video frame is on the overlay, with
 * another staged behind it: the core destroys every resource and then
 * closes the session, which ends the lease; every video buffer is given
 * back.
 */
static void
case_crash_frees_overlay(
	void)
{
	struct powervr_display_session *session;
	struct powervr_display_resource *primary;
	struct powervr_display_resource *first;
	struct powervr_display_resource *second;
	uint64_t lease;
	uint64_t sequence;
	unsigned index;
	int error;

	/* A frame shown and one staged. */
	test_reset();
	session = test_open();
	lease = test_claim(session);
	primary = test_import(session, GPU_PIXEL_BGRA8888);
	first = test_import(session, GPU_PIXEL_NV12);
	second = test_import(session, GPU_PIXEL_NV12);
	error = test_present(session, lease, primary, &sequence);
	check(error == 0, "crash: present");
	error = test_overlay(session, lease, first, 1, 1U, &sequence);
	check(error == 0, "crash: first");
	error = test_overlay(session, lease, second, 1, 2U, &sequence);
	check(error == 0, "crash: second staged");

	/* The core's teardown: resources first, then the close, which ends the lease. */
	for (index = 0U; index < test_resource_count; index++)
		resource_destroy(&board_display, session, test_resources[index]);
	test_resource_count = 0U;
	display_close(&board_display, session);
	check(board_display.owner == NULL, "crash: the lease ended");
	check(sim.buffers_live == 0, "crash: every video buffer given back");
	check(board_display.flip.mismatches == 0U, "crash: flips in the promised order");

	/* The lent buffers' records. */
	for (index = 0U; index < test_buffer_count; index++)
		free(test_buffers[index]);
	test_buffer_count = 0U;
}

/* Counts one check and prints a failed one. */
static void
check(
	int condition,
	const char *name)
{
	/* Every check counts toward the summary. */
	checks++;

	/* A failure is printed and counted. */
	if (!condition) {
		printf("FAIL %s\n", name);
		failures++;
	}
}

/*
 * The console_surface display operation: the boot framebuffer is shown
 * again only with no lease, nothing of a lease left on the plane, and the
 * output not lost.
 */
static void
case_console_surface(
	void)
{
	struct kern_boot_framebuffer surface;
	struct powervr_display_session *session;
	struct powervr_flip_hold hold;
	struct powervr_display_resource resource;
	uint64_t lease;
	int error;

	/* A fresh node shows the framebuffer: 0, and the screen the node was made on. */
	test_reset();
	board_display.screen.physical_base = 0x7f000000ULL;
	board_display.screen.size = (uint64_t)TEST_PITCH * TEST_HEIGHT;
	board_display.screen.format = KERN_BOOT_FRAMEBUFFER_BGRX8888;
	memset(&surface, 0, sizeof(surface));
	error = output_console_surface(&board_display, &surface);
	check(error == 0, "console: a fresh node answers 0");
	check(surface.physical_base == 0x7f000000ULL, "console: the answer carries the screen's address");
	check(surface.width == TEST_WIDTH && surface.height == TEST_HEIGHT && surface.pitch == TEST_PITCH, "console: the answer carries the screen's size");
	check(surface.format == KERN_BOOT_FRAMEBUFFER_BGRX8888, "console: the answer carries the screen's format");

	/* A lease is held: busy, and the screen is not filled. */
	session = test_open();
	lease = test_claim(session);
	memset(&surface, 0, sizeof(surface));
	error = output_console_surface(&board_display, &surface);
	check(error == EBUSY, "console: a lease is busy");
	check(surface.width == 0U, "console: a refusal leaves the screen alone");

	/* The lease ended: 0 again. */
	test_end(session, lease);
	error = output_console_surface(&board_display, &surface);
	check(error == 0, "console: after the release 0");

	/* A buffer on the primary plane. */
	memset(&hold, 0, sizeof(hold));
	board_display.flip.front = &hold;
	error = output_console_surface(&board_display, &surface);
	check(error == EBUSY, "console: a front buffer is busy");
	board_display.flip.front = NULL;

	/* A buffer the overlay shows, and a shown overlay. */
	memset(&resource, 0, sizeof(resource));
	board_display.overlay_active = &resource;
	error = output_console_surface(&board_display, &surface);
	check(error == EBUSY, "console: an active overlay is busy");
	board_display.overlay_active = NULL;
	board_display.overlay_hw.shown = 1;
	error = output_console_surface(&board_display, &surface);
	check(error == EBUSY, "console: a shown overlay is busy");
	board_display.overlay_hw.shown = 0;

	/* A change under way. */
	board_display.flipping = 1;
	error = output_console_surface(&board_display, &surface);
	check(error == EBUSY, "console: a commit in flight is busy");
	board_display.flipping = 0;

	/* A cursor on the screen. */
	board_display.cursor_shown = 1;
	error = output_console_surface(&board_display, &surface);
	check(error == EBUSY, "console: a shown cursor is busy");
	board_display.cursor_shown = 0;

	/* A lost output. */
	board_display.commit_lost = 1;
	error = output_console_surface(&board_display, &surface);
	check(error == EBUSY, "console: a lost output is busy");
	board_display.commit_lost = 0;

	/* A node that is not ready is not the boot framebuffer's. */
	board_display.ready = 0;
	error = output_console_surface(&board_display, &surface);
	check(error == ENODEV, "console: a node that is not ready is not the screen's");
	board_display.ready = 1;
	error = output_console_surface(&board_display, &surface);
	check(error == 0, "console: shown again after every state cleared");
}

/* Starts a fresh node on the simulated controller, as attach leaves it. */
static void
test_reset(
	void)
{
	struct powervr_display *display;
	int verbose;

	/* The controller counts blanks and takes commits; -v stays. */
	verbose = sim.verbose;
	memset(&sim, 0, sizeof(sim));
	sim.verbose = verbose;
	sim.ready = 1;
	sim.sequence = 100U;
	sim.ticks = 1000U;
	test_next_physical = 0x40000000ULL;

	/* The node on the loader's screen, without the kicker thread (the test takes its steps). */
	display = &board_display;
	memset(display, 0, sizeof(*display));
	display->screen.width = TEST_WIDTH;
	display->screen.height = TEST_HEIGHT;
	display->screen.pitch = TEST_PITCH;
	display->pixels = test_screen;
	(void)mutex_init(&display->mutex, LOCK_RANK_DEVICE, "test");
	powervr_flip_init(&display->flip);
	waitq_init(&display->flip_done, "test");
	display->next_lease = 1U;
	display->scanout = 1;
	display->ready = 1;
}

/* Opens the node. */
static struct powervr_display_session *
test_open(
	void)
{
	void *session;
	int error;

	/* A session as the core makes it. */
	error = display_open(&board_display, &session);
	check(error == 0, "open");

	/* Succeeded: the session. */
	return session;
}

/* Claims the output for a session and gives its lease. */
static uint64_t
test_claim(
	struct powervr_display_session *session)
{
	struct gpu_display_claim request;
	int error;

	/* Plane 0 of the one output. */
	memset(&request, 0, sizeof(request));
	request.display_id = POWERVR_DISPLAY_ID;
	request.generation = POWERVR_DISPLAY_GENERATION;
	error = output_claim(&board_display, session, &request);
	check(error == 0, "claim");

	/* Succeeded: the lease. */
	return request.lease;
}

/*
 * Imports a simulated render buffer: a full-screen BGRA frame or a video
 * NV12 frame, in one contiguous run below 4 GiB.
 */
static struct powervr_display_resource *
test_import(
	struct powervr_display_session *session,
	uint32_t format)
{
	struct gpu_image_descriptor image;
	struct drv_gpu_scanout_backing backing;
	uint64_t bytes;
	uint64_t index;
	void *resource;
	int error;

	/* The image the client exported. */
	memset(&image, 0, sizeof(image));
	image.tiling = GPU_IMAGE_LINEAR;
	image.format = format;
	if (format == GPU_PIXEL_NV12) {
		image.width = TEST_VIDEO_WIDTH;
		image.height = TEST_VIDEO_HEIGHT;
		image.stride = TEST_VIDEO_WIDTH;
		bytes = (uint64_t)TEST_VIDEO_WIDTH * TEST_VIDEO_HEIGHT * 3U / 2U;
	} else {
		image.width = TEST_WIDTH;
		image.height = TEST_HEIGHT;
		image.stride = TEST_PITCH;
		bytes = (uint64_t)TEST_PITCH * TEST_HEIGHT;
	}

	/* Its pages, one run from the next free address. */
	memset(&backing, 0, sizeof(backing));
	backing.page_bytes = TEST_PAGE;
	backing.page_count = (bytes + TEST_PAGE - 1U) / TEST_PAGE;
	backing.bytes = backing.page_count * TEST_PAGE;
	backing.pages = test_pages;
	for (index = 0; index < backing.page_count; index++)
		test_pages[index] = test_next_physical + index * TEST_PAGE;
	test_next_physical += backing.bytes;
	sim_lend_bytes = backing.bytes;

	/* The import the core would make. */
	error = import_image(&board_display, session, &image, &backing, &resource);
	check(error == 0, "import");
	check(((struct powervr_display_resource *)resource)->direct == 1, "import scannable");
	if (test_resource_count < TEST_RESOURCES_MAX) {
		test_resources[test_resource_count] = resource;
		test_resource_count++;
	}

	/* Succeeded: the resource. */
	return resource;
}

/* Commits the overlay plane shown with a video frame, below the primary or above it. */
static int
test_overlay(
	struct powervr_display_session *session,
	uint64_t lease,
	struct powervr_display_resource *resource,
	int below,
	uint64_t serial,
	uint64_t *sequence)
{
	struct gpu_display_commit request;
	void *objects[1];
	int error;

	/* The whole frame at the top left. */
	memset(&request, 0, sizeof(request));
	request.lease = lease;
	request.generation = POWERVR_DISPLAY_GENERATION;
	request.count = 1U;
	request.planes[0].plane = 1U;
	request.planes[0].flags = GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_IMAGE;
	if (below)
		request.planes[0].flags |= GPU_DISPLAY_PLANE_BELOW;
	request.planes[0].serial = serial;
	request.planes[0].width = TEST_VIDEO_WIDTH;
	request.planes[0].height = TEST_VIDEO_HEIGHT;
	request.planes[0].stride = TEST_VIDEO_WIDTH;
	request.planes[0].format = GPU_PIXEL_NV12;
	request.planes[0].src_width = TEST_VIDEO_WIDTH;
	request.planes[0].src_height = TEST_VIDEO_HEIGHT;
	request.planes[0].dst_width = TEST_VIDEO_WIDTH;
	request.planes[0].dst_height = TEST_VIDEO_HEIGHT;
	request.planes[0].wait_fd = -1;
	objects[0] = resource;

	/* The backend's commit. */
	error = output_commit(&board_display, session, objects, NULL, &request);
	*sequence = request.sequence;

	/* Reports the backend's answer. */
	if (error != 0)
		return error;

	/* Succeeded: recorded. */
	return 0;
}

/* Commits the overlay plane hidden. */
static int
test_hide(
	struct powervr_display_session *session,
	uint64_t lease,
	uint64_t serial,
	uint64_t *sequence)
{
	struct gpu_display_commit request;
	void *objects[1];
	int error;

	/* No image, not shown. */
	memset(&request, 0, sizeof(request));
	request.lease = lease;
	request.generation = POWERVR_DISPLAY_GENERATION;
	request.count = 1U;
	request.planes[0].plane = 1U;
	request.planes[0].serial = serial;
	request.planes[0].wait_fd = -1;
	objects[0] = NULL;

	/* The backend's commit. */
	error = output_commit(&board_display, session, objects, NULL, &request);
	*sequence = request.sequence;

	/* Reports the backend's answer. */
	if (error != 0)
		return error;

	/* Succeeded: recorded. */
	return 0;
}

/* Presents a full-screen frame, scanned directly. */
static int
test_present(
	struct powervr_display_session *session,
	uint64_t lease,
	struct powervr_display_resource *resource,
	uint64_t *sequence)
{
	struct gpu_display_present request;
	int error;

	/* The frame as exported. */
	memset(&request, 0, sizeof(request));
	request.lease = lease;
	request.width = resource->image.width;
	request.height = resource->image.height;
	request.stride = resource->image.stride;
	request.format = resource->image.format;
	request.flags = GPU_DISPLAY_PRESENT_FIFO | GPU_DISPLAY_PRESENT_BLOB;
	request.generation = POWERVR_DISPLAY_GENERATION;

	/* The backend's present, which returns once the frame is taken. */
	error = output_present(&board_display, session, resource, &request);
	*sequence = request.sequence;

	/* Reports the backend's answer. */
	if (error != 0)
		return error;

	/* Succeeded: on the screen. */
	return 0;
}

/* Waits for a number's adoption. */
static int
test_wait(
	struct powervr_display_session *session,
	uint64_t lease,
	uint64_t sequence,
	uint64_t timeout_ns)
{
	struct gpu_display_wait request;
	int error;

	/* The lease's number. */
	memset(&request, 0, sizeof(request));
	request.lease = lease;
	request.sequence = sequence;
	request.timeout_ns = timeout_ns;
	error = output_wait(&board_display, session, &request);

	/* Reports the backend's answer. */
	if (error != 0)
		return error;

	/* Succeeded: adopted. */
	return 0;
}

/* Takes the kicker thread's steps until it would sleep. */
static void
test_kick(
	void)
{
	struct powervr_display_resource *freed[POWERVR_DISPLAY_FREED_MAX];
	unsigned count;
	unsigned steps;
	int worked;

	/* Steps as the thread does, a bounded number of times. */
	mutex_lock(&board_display.mutex);
	for (steps = 0U; steps < 16U; steps++) {
		count = 0U;
		worked = kick_step_locked(&board_display, freed, &count);
		mutex_unlock(&board_display.mutex);
		free_resources(freed, count);
		mutex_lock(&board_display.mutex);
		if (!worked && count == 0U)
			break;
	}
	mutex_unlock(&board_display.mutex);
}

/* Destroys a resource as the core does when its owner lets it go. */
static void
test_destroy(
	struct powervr_display_session *session,
	struct powervr_display_resource *resource)
{
	unsigned index;

	/* The case no longer has it. */
	for (index = 0U; index < test_resource_count; index++) {
		if (test_resources[index] == resource)
			test_resources[index] = NULL;
	}
	resource_destroy(&board_display, session, resource);
}

/*
 * Ends a lease and closes its session as the core does (every resource
 * destroyed first), and checks the flips' order held and every lent
 * buffer came back: an ended lease keeps no video buffer.
 */
static void
test_end(
	struct powervr_display_session *session,
	uint64_t lease)
{
	struct gpu_display_release request;
	unsigned index;
	int error;

	/* The release puts the framebuffer back. */
	memset(&request, 0, sizeof(request));
	request.lease = lease;
	error = output_release(&board_display, session, &request);
	check(error == 0, "release");
	check(board_display.flip.mismatches == 0U, "flips in the promised order");

	/* The core destroys what the session still has, then closes it. */
	for (index = 0U; index < test_resource_count; index++) {
		if (test_resources[index] != NULL)
			resource_destroy(&board_display, session, test_resources[index]);
	}
	test_resource_count = 0U;
	display_close(&board_display, session);
	check(sim.buffers_live == 0, "every lent buffer given back");

	/* The lent buffers' records. */
	for (index = 0U; index < test_buffer_count; index++)
		free(test_buffers[index]);
	test_buffer_count = 0U;
}

/* The simulated render node: lends a buffer of the import's backing. */
int
powervr_render_lookup(
	const struct gpu_image_descriptor *image,
	const struct drv_gpu_scanout_backing *backing,
	struct powervr_buffer **result)
{
	struct powervr_buffer *buffer;

	(void)image;
	(void)backing;

	/* A fresh buffer, counted as lent. */
	buffer = calloc(1U, sizeof(*buffer));
	if (buffer == NULL)
		return ENOMEM;
	buffer->bytes = sim_lend_bytes;
	sim.buffers_live++;
	if (test_buffer_count < TEST_RESOURCES_MAX) {
		test_buffers[test_buffer_count] = buffer;
		test_buffer_count++;
	}
	*result = buffer;

	/* Succeeded: lent. */
	return 0;
}

/* Gives a lent buffer back; the test frees the record itself after checking it. */
void
powervr_buffer_release(
	struct powervr_buffer *buffer)
{
	/* Counts the return; a second one is a fault the checks see. */
	buffer->released++;
	sim.buffers_live--;
}

/* The buffer's size. */
uint64_t
powervr_buffer_bytes(
	const struct powervr_buffer *buffer)
{
	/* The size lent. */
	return buffer->bytes;
}

/* No CPU view: the cases scan directly. */
const volatile uint8_t *
powervr_buffer_view(
	const struct powervr_buffer *buffer)
{
	(void)buffer;

	/* None. */
	return NULL;
}

/* Records what a commit wrote. */
int
drv_powervr_dc_commit_planes(
	int primary_set,
	int primary_shown,
	const struct drv_powervr_dc_frame *primary,
	int overlay_set,
	const struct drv_powervr_dc_overlay *overlay,
	uint64_t *base)
{
	(void)primary_shown;
	(void)primary;

	/* A stopped controller takes no commit. */
	if (!sim.ready)
		return ENXIO;

	/* The primary's blending and the overlay's buffer, as written. */
	sim.writes++;
	if (primary_set) {
		sim.primary_below = 0;
		if (overlay != NULL && overlay->shown && overlay->below_primary)
			sim.primary_below = 1;
	}
	if (overlay_set) {
		sim.overlay_writes++;
		sim.overlay_y = 0U;
		if (overlay->shown)
			sim.overlay_y = overlay->y_physical;
	}

	/* Taken two blanks after the count now. */
	*base = sim.sequence;
	return 0;
}

/* Waits for a blank count: reached at once, or a stall. */
int
drv_powervr_dc_wait(
	uint64_t target,
	uint64_t *reached)
{
	/* A stalled controller sends no blank. */
	if (sim.stall) {
		*reached = sim.sequence;
		return ETIMEDOUT;
	}

	/* The blanks pass up to the target. */
	if (sim.sequence < target)
		sim.sequence = target;
	*reached = sim.sequence;
	return 0;
}

/* The blank count. */
uint64_t
drv_powervr_dc_sequence(
	void)
{
	/* The simulated count. */
	return sim.sequence;
}

/* Whether the controller takes commits. */
int
drv_powervr_dc_scanout_ready(
	void)
{
	/* The simulated state. */
	return sim.ready;
}

/* Every frame fits the plane. */
int
drv_powervr_dc_frame_fits(
	uint32_t width,
	uint32_t height,
	uint32_t stride)
{
	(void)width;
	(void)height;
	(void)stride;

	/* Fits. */
	return 1;
}

/* Starts the blank count; the simulation counts from the start. */
int
drv_powervr_dc_vblank_start(
	void)
{
	/* Counting. */
	return 0;
}

/* Nothing to report. */
void
drv_powervr_dc_vblank_report(
	void)
{
}

/* The last commit's place: unknown. */
void
drv_powervr_dc_commit_noted(
	struct drv_powervr_dc_commit_note *note)
{
	/* No place. */
	memset(note, 0, sizeof(*note));
}

/* The cursor plane takes everything. */
int
drv_powervr_dc_cursor(
	int shown,
	uint64_t physical,
	int32_t x,
	int32_t y)
{
	(void)shown;
	(void)physical;
	(void)x;
	(void)y;

	/* Shown. */
	return 0;
}

/* The core's registration: accepted. */
int
drv_gpu_register(
	const struct drv_gpu_ops *ops,
	void *private_data,
	struct drv_gpu_device **result)
{
	(void)ops;
	(void)private_data;

	/* No handle is needed. */
	*result = NULL;
	return 0;
}

/* One thread: the mutex has no contention. */
int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)mutex;
	(void)rank;
	(void)name;

	/* Ready. */
	return 0;
}

/* One thread: taking the mutex never waits. */
void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

/* One thread: nothing waits for the mutex. */
void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

/*
 * A sleep on a condition: refused for flags a sleep refuses, as the real
 * one does; otherwise time passes, and when another waiter is simulated it
 * sees the commit in flight taken and wakes the sleeper.
 */
int
mutex_wait(
	struct mutex *mutex,
	struct wait_queue *condition,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)mutex;
	(void)condition;
	(void)observed;

	/* The real sleep refuses unknown flags. */
	if ((flags & ~(WAITQ_INTERRUPTIBLE | WAITQ_CANCELABLE)) != 0U) {
		sim.bad_waits++;
		return EINVAL;
	}

	/* A tick passes. */
	sim.sleeps++;
	sim.ticks++;

	/* The other waiter sees the blanks pass and the commit taken. */
	if (sim.other_waiter && board_display.waiter_active) {
		sim.sequence += POWERVR_FLIP_LATCH_BLANKS;
		board_display.waiter_active = 0;
		commit_settle_locked(&board_display, sim_freed, &sim_freed_count);
		return 0;
	}

	/* The deadline passed. */
	if (deadline != 0U && sim.ticks >= deadline)
		return ETIMEDOUT;

	/* Woken. */
	return 0;
}

/* The wait queues count wakeups only. */
void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	/* No wakeup yet. */
	memset(queue, 0, sizeof(*queue));
	queue->name = name;
}

/* The queue's wakeup count. */
uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	/* The count. */
	return queue->sequence;
}

/* Counts a wakeup. */
void
waitq_wake_all(
	struct wait_queue *queue)
{
	queue->sequence++;
}

/* The scheduler's clock. */
uint64_t
clock_ticks(
	void)
{
	/* The simulated ticks. */
	return sim.ticks;
}

/* A tick is a millisecond. */
uint64_t
kern_ns_to_ticks(
	uint64_t nanoseconds)
{
	/* Whole milliseconds. */
	return nanoseconds / 1000000U;
}

/* A tick is a millisecond. */
uint64_t
kern_ms_to_ticks(
	uint64_t milliseconds)
{
	/* The same count. */
	return milliseconds;
}

/* A tick is a millisecond. */
uint64_t
kern_ticks_to_ns(
	uint64_t ticks)
{
	/* In nanoseconds. */
	return ticks * 1000000U;
}

/* No fine counter. */
bool
kern_rtc_read_counter(
	uint64_t *counter,
	uint64_t *frequency_hz)
{
	*counter = 0U;
	*frequency_hz = 0U;

	/* None. */
	return false;
}

/* The node's log, printed with -v. */
void
kern_logf(
	const char *format,
	...)
{
	va_list arguments;

	/* Quiet unless asked. */
	if (!sim.verbose)
		return;

	va_start(arguments, format);
	vprintf(format, arguments);
	va_end(arguments);
}

/* Allocations come from the host. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	/* The host's. */
	return calloc(count, size);
}

/* Frees with the host. */
void
kern_free(
	void *pointer)
{
	free(pointer);
}

/* No kernel thread in the test: the cases take the kicker's steps. */
int
kthread_create(
	void (*entry)(void *),
	void *arg,
	int priority,
	struct thread **result)
{
	(void)entry;
	(void)arg;
	(void)priority;

	/* Not made. */
	*result = NULL;
	return ENOSYS;
}

/* Never called: no thread is made. */
void
thread_start(
	struct thread *thread)
{
	(void)thread;
}

/* No boot parameters: the defaults. */
const struct kern_boot_parameters *
kern_boot_parameters_current(
	void)
{
	/* None. */
	return NULL;
}

/* No boot parameters. */
const char *
kern_boot_parameters_value(
	const struct kern_boot_parameters *parameters,
	enum kern_boot_parameter_key key)
{
	(void)parameters;
	(void)key;

	/* None. */
	return NULL;
}

/* No loader screen is read: the test sets the node up itself. */
int
kern_boot_framebuffer(
	const char *prefix,
	struct kern_boot_framebuffer *framebuffer)
{
	(void)prefix;
	(void)framebuffer;

	/* None. */
	return ENOENT;
}

/* The text console is not there. */
void
kern_text_suspend(
	void)
{
}

/* The text console is not there. */
void
kern_text_resume(
	void)
{
}

/* The caches need nothing on the host. */
void
kern_dcache_clean_range(
	const void *address,
	size_t size)
{
	(void)address;
	(void)size;
}

/* Writes need no barrier on the host. */
void
kern_io_write_barrier(
	void)
{
}

/* No device views. */
int
kern_device_map(
	uint64_t address,
	size_t size,
	unsigned attributes,
	void **mapped)
{
	(void)address;
	(void)size;
	(void)attributes;

	/* None. */
	*mapped = NULL;
	return ENOTSUP;
}

/* No device views. */
int
kern_device_unmap(
	void *mapped,
	size_t size)
{
	(void)mapped;
	(void)size;

	/* Nothing to undo. */
	return 0;
}

/* Runs come from the host; their address is the host pointer. */
int
kern_pmem_alloc(
	size_t size,
	size_t alignment,
	struct kern_pmem *run)
{
	void *memory;

	(void)alignment;

	/* A host allocation stands for the run. */
	memory = calloc(1U, size);
	if (memory == NULL)
		return ENOMEM;
	run->paddr = (kern_physaddr_t)memory;
	run->size = size;

	/* Succeeded: allocated. */
	return 0;
}

/* Runs come from the host. */
int
kern_pmem_alloc_limited(
	size_t size,
	size_t alignment,
	uint64_t max_address,
	size_t boundary,
	struct kern_pmem *run)
{
	int error;

	(void)max_address;
	(void)boundary;

	/* As an ordinary run. */
	error = kern_pmem_alloc(size, alignment, run);
	if (error != 0)
		return error;

	/* Succeeded: allocated. */
	return 0;
}

/* Frees a run. */
int
kern_pmem_free(
	struct kern_pmem *run)
{
	free((void *)run->paddr);

	/* Freed. */
	return 0;
}

/* A run's address is its host pointer. */
void *
kern_pmem_to_kernel(
	kern_physaddr_t address)
{
	/* The same pointer. */
	return (void *)address;
}

/* No uncached views. */
int
kern_pmem_map_uncached(
	const struct kern_pmem *run,
	void **mapped)
{
	(void)run;

	/* None. */
	*mapped = NULL;
	return ENOTSUP;
}

/* No uncached views. */
int
kern_pmem_unmap_uncached(
	void *mapped,
	size_t size)
{
	(void)mapped;
	(void)size;

	/* Nothing to undo. */
	return 0;
}

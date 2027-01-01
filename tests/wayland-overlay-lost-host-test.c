/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the compositor's answer to an overlay the output took
 * off by itself (userland/desktop/wayland/overlay.c, kwl_overlay_lost),
 * with a full-screen NV12 surface on a simulated backend overlay plane
 * (kl_backend_gpu_overlay_*).
 *
 * It checks that a video takes the plane only after it kept still for three
 * pictures and 100 ms; that the loss closes the hole without a refusal's
 * wait, draws the whole output, and schedules a hiding with the next frame;
 * that the buffer the output showed is then composed (a paused video stays
 * on screen) while the next buffer goes to the overlay again; that a
 * schedule reporting the loss (VK_SUBOPTIMAL_KHR) is no refusal while one
 * reporting a refusal makes the video wait; that every frame with the hole
 * carries the state; that the first answer is taken once, also while frames
 * keep being drawn, and a refused first frame is not also accepted; and that
 * a refusal of another video's state is left alone.
 *
 * It also checks the answers for the states carried by frames: that a busy
 * commit is retried by a timed pass, that a refusal read when a frame is
 * shown draws the dropped frame again, and how each answer moves the last
 * answered job, also across a closed output whose numbers start again.
 * A buffer the plane still reads is asked again by a timer until it comes
 * back, and pictures replaced while the output is busy are never held.
 *
 * And how the compositor's menus, the popups and what is drawn at the
 * pointer over a video keep it composed:
 * on the plane above the desktop every one that overlaps the video, on the
 * plane below it only the arrangement menu's glass within the reach of its
 * blur; and that the box of a rectangle and its shadow is added up.  A video
 * is composed too while a display copies the desktop, and while it or its
 * window reaches another output of the extended desktop.
 *
 * And that the sum line (KWL OVERLAY sum) is said once in ten seconds with
 * the time on the plane and the counts of the state lines, and not at all
 * for ten seconds without a video.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland tests/wayland-overlay-lost-host-test.c \
 *    userland/desktop/wayland/client-units.c -o <out> -lm && <out>
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The compositor's lines pass through here, so that the sum lines are kept. */
static int test_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

#define printf(...)	test_printf(__VA_ARGS__)
#include "userland/desktop/wayland/overlay.c"
#include "userland/desktop/wayland/overlay-state.c"
#undef printf

#include <stdlib.h>

/* The sum lines said, the last one, and whether it is still being written. */
static unsigned sum_lines;
static char sum_line[1024];
static int sum_writing;

/* The simulated overlay plane's counts: schedules seen through commits, and the overlay commits. */
static unsigned commits;

/* The number of the last job a case gave. */
static uint64_t job_number;

/* The answers the plane gives, the last buffer committed, the asks, and the clock. */
static VkResult commit_result;
static VkResult answer_result;
static VkResult query_result;
static uint64_t commit_handle;
static unsigned answers;
static uint64_t clock_ms;

/* Puts of a buffer that had no hold. */
static unsigned bad_puts;

/* A menu shown over the whole output, and a picture of the desktop asked for. */
static int menu_open;
static int shot_waiting;

/* Whether a frame given is still to be shown (kwl_compose_showing). */
static int frame_showing;

/* The compositor's UI that has a box over the desktop, by the order of the overlay's list. */
enum test_ui {
	TEST_UI_MENU,
	TEST_UI_NETWORK,
	TEST_UI_BLUETOOTH,
	TEST_UI_POWER,
	TEST_UI_VOLUME,
	TEST_UI_STATUS,
	TEST_UI_ARRANGE,
	TEST_UI_APPS,
	TEST_UI_SUGGESTIONS,
	TEST_UI_IME,
	TEST_UI_POPUP,
	TEST_UI_CURSOR,
	TEST_UI_COUNT
};

/* The boxes shown (a width of zero: not shown), the solid look, and the video surface's size. */
static struct kwl_overlay_box ui_boxes[TEST_UI_COUNT];
static int glass_solid;
static uint32_t video_width;
static uint32_t video_height;

/* Another output of the extended desktop (a width of zero: none). */
static struct kwl_plane_rect other_output;

/* How many more times the plane reads each handle's buffer. */
static unsigned busy[16];

/* The state a test frame carries. */
static const struct kl_backend_gpu_overlay_state carried_state = { .handle = 11U, .shown = 1U, .acquire_fence_fd = -1 };

/* The case's server, compositor state, surface, buffers and their imports. */
static struct kwl_server *server;
static struct kwl_compose *compose;
static struct kwl_object surface;
static struct kwl_object buffer_a;
static struct kwl_object buffer_b;
static struct kwl_object buffer_c;
static struct kwl_object buffer_d;
static struct kwl_import import_a;
static struct kwl_import import_b;
static struct kwl_import import_c;
static struct kwl_import import_d;

/* A window the surface is put below, and its picture. */
static struct kwl_object window;
static struct kwl_object window_buffer;
static struct kwl_import window_import;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void test_reset(void);
static void test_buffer(struct kwl_object *buffer, struct kwl_import *import, uint64_t handle);
static void case_lost_composes_again(void);
static void case_suboptimal_is_no_refusal(void);
static void case_lost_without_overlay(void);
static void case_busy_commit_retried(void);
static void case_paused_refusal_redraws(void);
static void case_answer_rows(void);
static void case_numbers_restart(void);
static void case_capabilities_wait_for_states(void);
static void test_shown_video(void);
static void test_entering(void);
static void test_reach_entering(void);
static void test_picture(void);
static uint64_t test_frame(int result);
static void test_close_hole(void);
static void test_carry(uint64_t number);
static void case_hole_frames_carry(void);
static void case_continuous_drawing(void);
static void case_first_frame_refused(void);
static void case_accept_waits_for_its_job(void);
static void case_block_reasons(void);
static void case_opaque_window_above(void);
static void case_buffers_way_back_measured(void);
static void case_unpresented_state_waited_for(void);
static void case_awaited_windows_first(void);
static void case_other_video_refusal(void);
static void case_full_waiting_list(void);
static void case_quiesce_waits_for_hide(void);
static void case_quiesce_gives_up(void);
static void case_quiesce_buffers_back(void);
static void case_waiting_buffer_asked_again(void);
static void case_busy_pictures_replaced(void);
static void case_sum_once_in_ten_seconds(void);
static void case_ui_above(void);
static void case_ui_below(void);
static void case_box_shadow(void);
static void case_mirror(void);
static void case_other_output(void);
static void test_small_video(unsigned above);
static void test_passes(unsigned count);
static int test_ui_box(enum test_ui which, struct kwl_overlay_box *box);
static void test_show(enum test_ui which, int32_t x, int32_t y, uint32_t width, uint32_t height);
static void test_fire(void);

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The cases, each from a fresh output. */
	case_lost_composes_again();
	case_suboptimal_is_no_refusal();
	case_lost_without_overlay();
	case_busy_commit_retried();
	case_paused_refusal_redraws();
	case_answer_rows();
	case_numbers_restart();
	case_capabilities_wait_for_states();
	case_waiting_buffer_asked_again();
	case_busy_pictures_replaced();
	case_hole_frames_carry();
	case_continuous_drawing();
	case_first_frame_refused();
	case_accept_waits_for_its_job();
	case_block_reasons();
	case_ui_above();
	case_ui_below();
	case_box_shadow();
	case_mirror();
	case_other_output();
	case_opaque_window_above();
	case_buffers_way_back_measured();
	case_unpresented_state_waited_for();
	case_awaited_windows_first();
	case_other_video_refusal();
	case_full_waiting_list();
	case_quiesce_waits_for_hide();
	case_quiesce_gives_up();
	case_quiesce_buffers_back();
	case_sum_once_in_ten_seconds();

	/* Reports the tally. */
	printf("wayland-overlay-lost-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/*
 * The loss closes the hole without a wait, draws the whole output and hides
 * the plane with the next frame; the shown buffer is composed, the next one
 * takes the plane again once it kept still.
 */
static void
case_lost_composes_again(
	void)
{
	struct kwl_frame_slot *slot;
	int fast;

	/* The video on the plane. */
	test_reset();
	test_shown_video();
	check(server->overlay_active == 1U && server->overlay_machine.state == KWL_OVERLAY_PLANE, "lost: on the plane");

	/* The output takes it off by itself. */
	kwl_overlay_lost(server);
	check(server->overlay_active == 0U, "lost: the hole closes");
	check(surface.overlay_memory.wait_ms == 0U, "lost: no wait");
	check(server->dirty == 1U, "lost: the whole output is drawn");
	check(server->overlay_lost_handle == 11U, "lost: the shown buffer is kept composed");
	slot = &compose->slots[0];
	compose->ready.number = ++job_number;
	kwl_overlay_frame_take(server, slot);
	check(slot->overlay_valid && slot->overlay.shown == 0U, "lost: the next frame hides the plane");
	kwl_overlay_frame_done(server, slot, VK_SUBOPTIMAL_KHR);
	check(surface.overlay_memory.wait_ms == 0U, "lost: the hiding's report is no refusal");

	/* A pass with the same buffer composes it. */
	server->dirty = 0U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && server->overlay_active == 0U, "lost: the same buffer is composed");
	check(!compose->overlay_pending_valid, "lost: no state for it");

	/* The next buffer is watched, and takes the plane. */
	surface.current = &buffer_b;
	test_reach_entering();
	check(server->overlay_active == 1U, "lost: the next buffer takes the plane");
	check(server->overlay_lost_handle == 0U, "lost: composed no longer");
	check(compose->overlay_pending_valid && compose->overlay_pending.handle == 12U, "lost: its state waits for the frame");
}

/* A schedule reporting the loss is no refusal; one reporting a refusal makes the video wait. */
static void
case_suboptimal_is_no_refusal(
	void)
{
	/* The video on the plane; a frame's schedule reports a loss. */
	test_reset();
	test_shown_video();
	server->dirty = 1U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	(void)test_frame(VK_SUBOPTIMAL_KHR);
	check(surface.overlay_memory.wait_ms == 0U && server->overlay_active == 1U, "suboptimal: still on the plane");

	/* A refusal waits it out. */
	server->dirty = 1U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	(void)test_frame(VK_ERROR_OUT_OF_DATE_KHR);
	check(server->overlay_machine.state == KWL_OVERLAY_BACKOFF && surface.overlay_memory.wait_ms == 1000U, "suboptimal: a refusal waits");
	check(server->overlay_active == 0U, "suboptimal: the refused one is composed");
}

/* A loss while nothing is on the overlay changes nothing. */
static void
case_lost_without_overlay(
	void)
{
	/* Nothing shown. */
	test_reset();
	kwl_overlay_lost(server);
	check(server->overlay_active == 0U && server->dirty == 0U, "none: nothing changes");
	check(server->overlay_lost_handle == 0U, "none: nothing kept composed");
}

/*
 * A video-only commit the output cannot take arms a pass, the interval
 * growing from 4 ms to a refresh and then to 100 ms, and the pass commits
 * the newest picture; a commit taken starts again at 4 ms.
 */
static void
case_busy_commit_retried(
	void)
{
	uint64_t delay;
	unsigned round;
	unsigned short_rounds;
	unsigned refresh_rounds;
	int fast;

	/* The video on the overlay, its frame done. */
	test_reset();
	test_shown_video();

	/* A new picture the output cannot take yet. */
	surface.current = &buffer_b;
	commit_result = VK_NOT_READY;
	short_rounds = 0U;
	refresh_rounds = 0U;
	delay = 0U;
	for (round = 0U; round < 200U; round++) {
		server->overlay_retry_timer.place = 0U;
		fast = kwl_overlay_pass(server, &surface, 0U);
		check(fast == 1 && server->overlay_retry_timer.place != 0U, "retry: a pass armed");
		delay = server->overlay_retry_timer.due_ms - clock_ms;
		if (delay == 4U)
			short_rounds++;
		if (delay == 16U)
			refresh_rounds++;
		if (delay == 100U)
			break;
		clock_ms += delay;
	}
	check(short_rounds == 8U, "retry: eight short intervals");
	check(refresh_rounds > 0U && delay == 100U, "retry: then a refresh, then 100 ms");

	/* The output takes the newest picture, and the next miss starts short. */
	commit_result = VK_SUCCESS;
	server->overlay_retry_timer.place = 0U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 1 && commit_handle == 12U && server->overlay_last_handle == 12U, "retry: the newest committed");
	surface.current = &buffer_a;
	commit_result = VK_NOT_READY;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_retry_timer.due_ms - clock_ms == 4U, "retry: short again after a commit");

	/* The hole closed, its row of misses goes with it. */
	test_close_hole();
	check(server->overlay_retry_count == 0U && server->overlay_retry_since_ms == 0U, "retry: forgotten with the overlay");

	/* A commit the output fails after the misses has the video composed. */
	test_reset();
	test_shown_video();
	surface.current = &buffer_b;
	commit_result = VK_NOT_READY;
	(void)kwl_overlay_pass(server, &surface, 0U);
	commit_result = VK_ERROR_DEVICE_LOST;
	server->dirty = 0;
	test_fire();
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && server->overlay_active == 0U && surface.overlay_memory.wait_ms != 0U, "retry: a failed commit composes");
	check(server->dirty != 0, "retry: and the output drawn");
}

/*
 * A paused video whose frame's state is refused is composed, and the
 * dropped frame drawn again, with no new picture or schedule; also without
 * an overlay surface.
 */
static void
case_paused_refusal_redraws(
	void)
{
	struct kwl_frame_slot *slot;

	/* The frame that carried the first state is shown; the answer is a refusal. */
	test_reset();
	test_entering();
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, job_number, 1U);
	check(surface.overlay_memory.wait_ms == 1000U && server->overlay_active == 0U, "paused: composed");
	check(server->dirty == 1U, "paused: drawn again");
	check(server->overlay_answered_number == job_number && server->overlay_retry_timer.place == 0U, "paused: answered");

	/* A refusal when the surface is gone. */
	test_reset();
	test_entering();
	kwl_overlay_surface_gone(server, &surface);
	server->dirty = 0U;
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, job_number, 1U);
	check(server->dirty == 1U, "paused: drawn again without a surface");

	/* A refused schedule's completion without a surface draws again too. */
	test_reset();
	slot = &compose->slots[0];
	overlay_schedule(server, &carried_state, &buffer_a, 0U);
	kwl_overlay_frame_take(server, slot);
	kwl_overlay_frame_done(server, slot, VK_ERROR_OUT_OF_DATE_KHR);
	check(server->dirty == 1U, "paused: a refused schedule draws again");
}

/* Each row of the answers, by the answer and whether the job is done. */
static void
case_answer_rows(
	void)
{
	/* A refusal of a job not known to be done, the last carrier: asked again. */
	test_reset();
	test_carry(3U);
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, 3U, 0U);
	check(server->overlay_answered_number == 0U && server->overlay_ask_number == 3U, "rows: refusal not judged asked again");
	check(server->overlay_retry_timer.place != 0U && server->dirty == 1U, "rows: with a pass and a frame");

	/* Every state taken: up to the last carrier, never back. */
	test_reset();
	test_carry(3U);
	answer_result = VK_SUCCESS;
	kwl_overlay_frame_shown(server, 7U, 0U);
	check(server->overlay_answered_number == 3U, "rows: success up to the carrier");
	test_carry(9U);
	kwl_overlay_frame_shown(server, 2U, 0U);
	check(server->overlay_answered_number == 3U, "rows: never back");

	/* Not decided, the job done: only a later frame waits. */
	test_reset();
	test_carry(5U);
	test_carry(6U);
	answer_result = VK_NOT_READY;
	kwl_overlay_frame_shown(server, 5U, 1U);
	check(server->overlay_answered_number == 5U && server->overlay_retry_timer.place == 0U, "rows: a done job answered, no pass");

	/* Not decided, not done, a later carrier: left to it. */
	test_reset();
	test_carry(5U);
	test_carry(6U);
	answer_result = VK_NOT_READY;
	kwl_overlay_frame_shown(server, 5U, 0U);
	check(server->overlay_answered_number == 0U && server->overlay_ask_number == 0U && server->overlay_retry_timer.place == 0U, "rows: left to the later one");

	/* Not decided, not done, the last carrier: asked again, twice, then taken. */
	kwl_overlay_frame_shown(server, 6U, 0U);
	check(server->overlay_ask_number == 6U && server->overlay_retry_timer.place != 0U, "rows: asked again");
	server->overlay_retry_timer.place = 0U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_ask_number == 6U && server->overlay_retry_timer.place != 0U, "rows: and again");
	answer_result = VK_SUCCESS;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_answered_number == 6U && server->overlay_ask_number == 0U, "rows: answered by the pass");

	/* A refusal on the second ask draws again. */
	test_reset();
	test_carry(4U);
	answer_result = VK_NOT_READY;
	kwl_overlay_frame_shown(server, 4U, 0U);
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	server->dirty = 0U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->dirty == 1U, "rows: a refusal on the ask draws again");

	/* A later state frame given before the ask: only the asked one is answered. */
	test_reset();
	test_carry(4U);
	answer_result = VK_NOT_READY;
	kwl_overlay_frame_shown(server, 4U, 0U);
	test_carry(8U);
	answer_result = VK_SUCCESS;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_answered_number == 4U, "rows: up to the asked job only");
}

/*
 * A closed output's numbers are forgotten: an old notice asks nothing, and
 * jobs numbered from 1 again are answered.
 */
static void
case_numbers_restart(
	void)
{
	/* Far on, then the output closes. */
	test_reset();
	test_carry(5000U);
	answer_result = VK_SUCCESS;
	kwl_overlay_frame_shown(server, 5000U, 1U);
	kwl_overlay_output_closed(server);
	answers = 0U;
	kwl_overlay_frame_shown(server, 4999U, 1U);
	check(answers == 0U, "restart: an old notice asks nothing");

	/* A new frame, then an old notice before its number. */
	test_carry(7U);
	kwl_overlay_frame_shown(server, 3U, 1U);
	check(server->overlay_answered_number == 3U, "restart: an old notice up to its own number");

	/* Numbered from 1 again, the first frame refused. */
	test_reset();
	test_carry(5000U);
	kwl_overlay_frame_shown(server, 5000U, 1U);
	kwl_overlay_output_closed(server);
	server->dirty = 0U;
	test_carry(1U);
	answers = 0U;
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, 1U, 1U);
	check(answers == 1U && server->dirty == 1U, "restart: the first frame's refusal asked once");
}

/* A capability query while states wait is asked again on a later pass. */
static void
case_capabilities_wait_for_states(
	void)
{
	int fast;

	/* A state not decided yet: no capabilities, and the desktop is drawn. */
	test_reset();
	query_result = VK_NOT_READY;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && !server->overlay_caps_valid && server->overlay_active == 0U, "caps: not decided, composed");

	/* A refusal there draws again. */
	query_result = VK_ERROR_OUT_OF_DATE_KHR;
	server->dirty = 0U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && !server->overlay_caps_valid && server->dirty == 1U, "caps: a refusal draws again");

	/* Then the capabilities come. */
	query_result = VK_SUCCESS;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_caps_valid && server->overlay_machine.state == KWL_OVERLAY_SETTLING, "caps: then watched");
	test_reach_entering();
	check(server->overlay_active == 1U, "caps: then on the plane");
	(void)fast;
}

/*
 * The plane is off only once the job that hid it is answered: a notice of an
 * earlier job does not tell so, and a plane that shows nothing is off at
 * once.
 */
static void
case_quiesce_waits_for_hide(
	void)
{
	uint64_t hidden;
	int off;

	/* Nothing shown: off at once, the video watched as before. */
	test_reset();
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	check(off == 1 && !server->overlay_quiescing, "quiesce: nothing shown");

	/* The video on the plane: composed, a hiding given to the next frame. */
	test_shown_video();
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	check(off == 0 && server->overlay_active == 0U, "quiesce: waits, composed");
	check(server->overlay_machine.state == KWL_OVERLAY_UNAVAILABLE, "quiesce: unavailable");
	check(compose->overlay_pending_valid && compose->overlay_pending.shown == 0U && server->dirty == 1, "quiesce: the hiding waits for a frame");
	check(server->overlay_retry_timer.place != 0U, "quiesce: a pass armed");

	/* A pass meanwhile does not take the video back. */
	test_picture();
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_machine.state == KWL_OVERLAY_UNAVAILABLE, "quiesce: not watched meanwhile");

	/* The frame with the hiding given, not yet on screen. */
	hidden = test_frame(VK_SUCCESS);
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	check(off == 0, "quiesce: given is not shown");

	/* An earlier job's notice, then the hiding's. */
	kwl_overlay_frame_shown(server, hidden - 1U, 1U);
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	check(off == 0, "quiesce: an earlier job does not hide");
	kwl_overlay_frame_shown(server, hidden, 1U);
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	check(off == 1 && server->overlay_lit == 0U && !server->overlay_quiescing, "quiesce: hidden");

	/* A frame with the video given before the hiding, its notice still to come. */
	test_reset();
	test_shown_video();
	server->dirty = 1U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	(void)test_frame(VK_SUCCESS);
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	hidden = test_frame(VK_SUCCESS);
	kwl_overlay_frame_shown(server, hidden - 1U, 1U);
	check(server->overlay_answered_number == hidden - 1U, "quiesce: the earlier frame answered");
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	check(off == 0 && server->overlay_lit == 1U, "quiesce: the earlier frame's notice does not hide");
	kwl_overlay_frame_shown(server, hidden, 1U);
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	check(off == 1, "quiesce: the hiding's does");

	/* The next pass may watch the video again. */
	test_picture();
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_machine.state != KWL_OVERLAY_UNAVAILABLE, "quiesce: watched again");

	/* The numbers start again with the next output: the old hiding tells nothing. */
	test_reset();
	test_carry(5000U);
	kwl_overlay_frame_shown(server, 5000U, 1U);
	kwl_overlay_output_closed(server);
	check(server->overlay_lit == 0U && server->overlay_hidden_number == 0U, "quiesce: a closed output shows nothing");
	job_number = 0U;
	test_shown_video();
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SLEEP, clock_ms);
	hidden = test_frame(VK_SUCCESS);
	kwl_overlay_frame_shown(server, hidden - 1U, 1U);
	check(off == 0 && server->overlay_lit == 1U, "quiesce: after a restart, still lit");
	kwl_overlay_frame_shown(server, hidden, 1U);
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SLEEP, clock_ms);
	check(off == 1, "quiesce: after a restart, hidden");
}

/* A plane never seen to be hidden is waited for one second only. */
static void
case_quiesce_gives_up(
	void)
{
	int off;

	test_reset();
	test_shown_video();
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SLEEP, clock_ms);
	clock_ms += 999U;
	off |= kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SLEEP, clock_ms);
	check(off == 0, "give up: not before a second");
	clock_ms += 1U;
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SLEEP, clock_ms);
	check(off == 1 && !server->overlay_quiescing, "give up: after a second");

	/* Given up on, the next use waits for nothing. */
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SLEEP, clock_ms);
	check(off == 1 && server->overlay_lit == 0U && server->overlay_hidden_number == 0U, "give up: not waited for again");

	/* A wait its caller left, the plane shown again since: a new one, not a timeout at once. */
	test_reset();
	test_shown_video();
	(void)kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	clock_ms += 5000U;
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SLEEP, clock_ms);
	check(off == 0 && server->overlay_quiescing && server->overlay_quiesce_why == KWL_OVERLAY_WHY_SLEEP, "give up: a left wait starts again");
	clock_ms += 999U;
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SLEEP, clock_ms);
	check(off == 0, "give up: with its own second");

	/* A wait its caller left is over after a second too. */
	test_reset();
	test_shown_video();
	(void)kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	clock_ms += 1000U;
	test_picture();
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_machine.state != KWL_OVERLAY_UNAVAILABLE, "give up: watched again");
}

/*
 * The buffer goes back once when the client dies, when the output closes and
 * when it closes while the plane is being hidden.
 */
static void
case_quiesce_buffers_back(
	void)
{
	struct kwl_client client;
	struct kwl_frame_slot *slot;
	int off;

	/* The output closes on the video. */
	test_reset();
	test_shown_video();
	bad_puts = 0U;
	kwl_overlay_output_closed(server);
	check(buffer_a.holds == 0U && bad_puts == 0U, "back: the output closed");

	/* It closes while the plane is being hidden. */
	test_reset();
	test_shown_video();
	bad_puts = 0U;
	(void)kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	kwl_overlay_output_closed(server);
	off = kwl_overlay_quiesce(server, KWL_OVERLAY_WHY_SCANOUT, clock_ms);
	check(off == 1 && buffer_a.holds == 0U && bad_puts == 0U, "back: closed during the wait");

	/* The client dies with the video on the plane and a frame carrying it in flight. */
	test_reset();
	test_shown_video();
	memset(&client, 0, sizeof(client));
	surface.kind = KWL_SURFACE;
	client.objects = &surface;
	buffer_a.client = &client;
	server->dirty = 1;
	(void)kwl_overlay_pass(server, &surface, 0U);
	slot = &compose->slots[0];
	compose->ready.number = ++job_number;
	kwl_overlay_frame_take(server, slot);
	bad_puts = 0U;
	kwl_overlay_client_gone(server, &client);
	kwl_overlay_buffer_gone(server, &buffer_a);
	kwl_overlay_surface_gone(server, &surface);
	kwl_overlay_frame_done(server, slot, VK_SUCCESS);
	check(server->overlay_held_buffer == NULL && buffer_a.holds == 0U && bad_puts == 0U, "back: the client's holds put once");
	check(server->overlay_active == 0U && server->overlay_machine.surface == 0U, "back: nothing watched");
}

/*
 * Every frame drawn while the desktop has a hole carries the state, also with
 * the same picture and place.
 */
static void
case_hole_frames_carry(
	void)
{
	int fast;

	/* On the plane; the desktop changes and the video does not. */
	test_reset();
	test_shown_video();
	server->dirty = 1U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && compose->overlay_pending_valid && compose->overlay_pending.shown == 1U, "hole: the frame carries the state");
	(void)test_frame(VK_SUCCESS);

	/* A part of the desktop damaged. */
	server->damaged = 1U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && compose->overlay_pending_valid, "hole: a damaged frame too");
	server->damaged = 0U;
	(void)test_frame(VK_SUCCESS);

	/* The hiding goes once. */
	test_close_hole();
	check(compose->overlay_pending_valid && compose->overlay_pending.shown == 0U, "hole: the closing hides");
	(void)test_frame(VK_SUCCESS);
	server->locked = 1U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	server->locked = 0U;
	check(!compose->overlay_pending_valid, "hole: the hiding once");
	check(buffer_a.holds == 0U, "hole: the buffer back once");
}

/* Frames keep being drawn: the next state is given before each notice; accepted once, the wait forgotten at 10 s. */
static void
case_continuous_drawing(
	void)
{
	uint64_t first;
	unsigned round;
	unsigned plane;

	/* Entering, its frame done but not yet shown. */
	test_reset();
	test_reach_entering();
	first = test_frame(VK_SUCCESS);
	surface.overlay_memory.wait_ms = 4000U;

	/* Each notice comes when the next state is already given. */
	plane = 0U;
	for (round = 0U; round < 800U; round++) {
		server->dirty = 1U;
		clock_ms += 16U;
		answer_result = VK_NOT_READY;
		(void)kwl_overlay_pass(server, &surface, 0U);
		(void)test_frame(VK_SUCCESS);
		answer_result = VK_SUCCESS;
		kwl_overlay_frame_shown(server, first + round, 1U);
		if (server->overlay_machine.state == KWL_OVERLAY_PLANE && plane == 0U)
			plane = round + 1U;
	}
	check(plane == 1U, "continuous: on the plane at the first notice");
	check(server->overlay_enter_number == 0U && server->overlay_machine.state == KWL_OVERLAY_PLANE, "continuous: stays on the plane");
	check(surface.overlay_memory.wait_ms == 0U, "continuous: the wait forgotten");
}

/* The first frame refused and judged: a refusal only, never also accepted. */
static void
case_first_frame_refused(
	void)
{
	/* Entering, the frame done. */
	test_reset();
	test_entering();

	/* The notice brings the refusal. */
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, job_number, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_BACKOFF, "first refused: backoff");
	check(surface.overlay_memory.wait_ms == 1000U, "first refused: a second");
	check(server->overlay_enter_number == 0U, "first refused: nothing to accept");

	/* A later success does not put it on the plane. */
	answer_result = VK_SUCCESS;
	kwl_overlay_frame_shown(server, job_number + 1U, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_BACKOFF, "first refused: stays waiting");

	/* Numbers restarted after a closed output: no acceptance before the first frame's notice. */
	test_reset();
	test_carry(5000U);
	kwl_overlay_frame_shown(server, 5000U, 1U);
	kwl_overlay_output_closed(server);
	job_number = 0U;
	test_reach_entering();
	answer_result = VK_NOT_READY;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_machine.state == KWL_OVERLAY_ENTERING, "restart: not accepted before the frame");
	(void)test_frame(VK_SUCCESS);
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_machine.state == KWL_OVERLAY_ENTERING, "restart: nor before its notice");
	answer_result = VK_SUCCESS;
	kwl_overlay_frame_shown(server, job_number, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "restart: then accepted");
}

/* The plane has the video only once the job that carried its first state is answered. */
static void
case_accept_waits_for_its_job(
	void)
{
	uint64_t entered;

	/* A composed frame between the last answered job and the hole's first. */
	test_reset();
	test_reach_entering();
	job_number++;
	entered = test_frame(VK_SUCCESS);
	answer_result = VK_SUCCESS;
	kwl_overlay_frame_shown(server, entered - 1U, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_ENTERING, "accept: an earlier job's notice is not its answer");
	kwl_overlay_frame_shown(server, entered, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "accept: then its own");
}

/* Each thing over the video, or read of the desktop, composes it, one at a time, and it goes back once that is gone. */
static void
case_block_reasons(
	void)
{
	/* The screen black. */
	test_reset();
	test_shown_video();
	server->screen_off = 1U;
	server->dirty = 1;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_active == 0U && server->overlay_machine.state == KWL_OVERLAY_UNAVAILABLE, "blocked: screen off");
	check(surface.overlay_memory.told_why == KWL_OVERLAY_WHY_SCREEN_OFF, "blocked: screen off said");
	server->screen_off = 0U;
	test_reach_entering();
	check(server->overlay_active == 1U, "blocked: screen on again");

	/* A menu open. */
	test_reset();
	test_shown_video();
	menu_open = 1;
	server->dirty = 1;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_active == 0U && server->overlay_machine.state == KWL_OVERLAY_COMPOSED, "blocked: a menu");
	check(surface.overlay_memory.told_why == KWL_OVERLAY_WHY_MENU, "blocked: a menu said");
	menu_open = 0;
	test_reach_entering();
	check(server->overlay_active == 1U, "blocked: the menu closed");

	/* A picture of the desktop asked for. */
	test_reset();
	test_shown_video();
	shot_waiting = 1;
	server->dirty = 1;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_active == 0U && server->overlay_machine.state == KWL_OVERLAY_COMPOSED, "blocked: a picture of the desktop");
	check(surface.overlay_memory.told_why == KWL_OVERLAY_WHY_CAPTURE, "blocked: a picture said");
	shot_waiting = 0;
	test_reach_entering();
	check(server->overlay_active == 1U, "blocked: the picture taken");
}

/* A video below its window goes to the plane only while the window's picture can show it. */
static void
case_opaque_window_above(
	void)
{
	unsigned round;
	unsigned opaque;

	for (opaque = 0U; opaque < 2U; opaque++) {
		/* The surface below a fullscreen window. */
		test_reset();
		test_buffer(&window_buffer, &window_import, 15U);
		window_import.nv12 = 0U;
		window_import.draw = opaque ? KWL_DRAW_OPAQUE : KWL_DRAW_ALPHA;
		memset(&window, 0, sizeof(window));
		window.id = 8U;
		window.mapped = 1U;
		window.fullscreen = 1U;
		window.current = &window_buffer;
		window.sub_children = &surface;
		surface.sub_parent = &window;
		surface.sub_above = 0U;
		surface.fullscreen = 0U;

		/* New pictures for longer than a video needs to keep still. */
		for (round = 0U; round < 8U; round++) {
			test_picture();
			(void)kwl_overlay_pass(server, &window, 0U);
			if (server->overlay_machine.state == KWL_OVERLAY_ENTERING)
				break;
			clock_ms += 50U;
		}
		if (opaque) {
			check(server->overlay_active == 0U && surface.overlay_memory.told_why == KWL_OVERLAY_WHY_OPAQUE_PARENT, "blocked: an opaque window above");
		} else {
			check(server->overlay_active == 1U && server->overlay_below == 1U, "blocked: below a window seen through");
		}
	}
}

/* The way back of a buffer handed to the plane, and the buffers waiting, are kept by the second of the window. */
static void
case_buffers_way_back_measured(
	void)
{
	struct kwl_client client;

	/* On the plane, a window begun; the next picture keeps the first one waiting. */
	test_reset();
	server->perf.window_start_ms = clock_ms;
	test_shown_video();
	check(buffer_a.overlay_handed_cycles != 0U, "way back: stamped when handed");
	surface.current = &buffer_b;
	busy[11] = 1000U;
	test_picture();
	server->dirty = 1;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_waiting_count == 1U, "way back: one waits");
	check(server->perf.overlay_waiting_max[(clock_ms - server->perf.window_start_ms) / 1000U] == 1U, "way back: counted in its second");

	/* Back two seconds later: its time, in that second. */
	memset(&client, 0, sizeof(client));
	buffer_a.client = &client;
	buffer_a.busy = 1U;
	clock_ms = server->perf.window_start_ms + 2500U;
	kwl_overlay_buffer_returned(server, &buffer_a);
	check(buffer_a.overlay_handed_cycles == 0U, "way back: forgotten once back");
	check(server->perf.overlay_return_max_cycles[2] != 0U && server->perf.overlay_return_max_cycles[0] == 0U, "way back: in the third second");

	/* A destroyed buffer tells nothing; one long past the window counts in its last second. */
	buffer_b.client = &client;
	buffer_b.busy = 1U;
	buffer_b.dead = 1U;
	kwl_overlay_buffer_returned(server, &buffer_b);
	check(server->perf.overlay_return_max_cycles[4] == 0U && buffer_b.overlay_handed_cycles == 0U, "way back: none for a destroyed one");
	buffer_c.client = &client;
	buffer_c.busy = 1U;
	buffer_c.overlay_handed_cycles = clock_ms;
	clock_ms += 60000U;
	kwl_overlay_buffer_returned(server, &buffer_c);
	check(server->perf.overlay_return_max_cycles[4] == 60000U, "way back: the last second");
}

/*
 * A newer picture that comes while the frame carrying the video is not
 * presented yet waits, so that it is never shown before that frame's older
 * one; the retry commits it once the present is made, or once the frame's job
 * is over without one.
 */
static void
case_unpresented_state_waited_for(
	void)
{
	unsigned ended;
	unsigned before;
	int fast;

	for (ended = 0U; ended < 2U; ended++) {
		/* A frame with the second picture given to the render thread. */
		test_reset();
		test_shown_video();
		surface.current = &buffer_b;
		test_picture();
		server->dirty = 1;
		(void)kwl_overlay_pass(server, &surface, 0U);
		compose->ready.number = ++job_number;
		kwl_overlay_frame_take(server, &compose->slots[0]);
		compose->slots[0].flying = 1U;
		server->dirty = 0U;

		/* The third picture: waited for, a retry armed, nothing committed. */
		surface.current = &buffer_c;
		test_picture();
		before = commits;
		server->overlay_retry_timer.place = 0U;
		fast = kwl_overlay_pass(server, &surface, 0U);
		check(fast == 1 && commits == before, "unpresented: the newer picture waits");
		check(server->perf.overlay_held == 1U, "unpresented: the wait counted");
		check(server->overlay_retry_timer.place != 0U, "unpresented: asked again");

		/* The present made (or the job over without it), the retry commits the newest, the video paused or not. */
		if (ended == 0U) {
			compose->slots[0].overlay_presented = 1U;
		} else {
			compose->slots[0].flying = 0U;
		}
		server->overlay_retry_timer.place = 0U;
		(void)kwl_overlay_pass(server, &surface, 0U);
		check(commits == before + 1U && commit_handle == 13U, ended == 0U ? "unpresented: committed once presented" : "unpresented: committed once the job ended");
		check(server->overlay_last_handle == 13U, "unpresented: the newest is the one shown");
	}
}

/*
 * A new picture alone lets the windows the last frame told answer first, for
 * the output takes one change a refresh: it waits while that frame is not
 * shown yet and then for the frame pacing's time, half a refresh at the most.
 * It goes with the frame of a window that answers, and alone once the time is
 * over, or at once when no window is awaited.
 */
static void
case_awaited_windows_first(
	void)
{
	unsigned before;
	int fast;

	/* The video on the plane; the last frame, with a window's callbacks, is not shown yet. */
	test_reset();
	test_shown_video();
	server->dirty = 0U;
	server->awaiting = 1U;
	server->frame_wait_ms = 9U;
	frame_showing = 1;
	surface.current = &buffer_b;
	test_picture();
	before = commits;
	server->overlay_retry_timer.place = 0U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 1 && commits == before, "awaited: waits for the frame to be shown");
	check(server->perf.overlay_held == 1U, "awaited: the wait counted");
	check(server->overlay_retry_timer.place != 0U && server->overlay_retry_timer.due_ms == clock_ms + 16U, "awaited: asked again a refresh later");

	/* Shown: the window has half a refresh to answer, less than the pacing's wait. */
	frame_showing = 0;
	server->frame_done_ms = clock_ms;
	clock_ms += 2U;
	server->overlay_retry_timer.place = 0U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 1 && commits == before, "awaited: waits for the window");
	check(server->overlay_retry_timer.due_ms == clock_ms + 6U, "awaited: until half a refresh after the showing");

	/* The window answers: the picture goes with its frame. */
	server->awaiting = 0U;
	server->damaged = 1;
	fast = kwl_overlay_pass(server, &surface, 1U);
	check(fast == 0 && commits == before, "awaited: no commit alone");
	check(compose->overlay_pending_valid && compose->overlay_pending.handle == 12U, "awaited: the picture goes with the window's frame");
	(void)test_frame(VK_SUCCESS);
	server->damaged = 0;

	/* A window that does not answer: the picture goes alone once the time is over. */
	server->awaiting = 1U;
	server->frame_done_ms = clock_ms;
	surface.current = &buffer_c;
	test_picture();
	server->overlay_retry_timer.place = 0U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 1 && commits == before, "awaited: the next one waits too");
	test_fire();
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(commits == before + 1U && commit_handle == 13U, "awaited: alone once the time is over");

	/* A shorter wait of the pacing's ends sooner. */
	server->frame_wait_ms = 3U;
	server->frame_done_ms = clock_ms;
	surface.current = &buffer_d;
	test_picture();
	clock_ms += 3U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(commits == before + 2U && commit_handle == 14U, "awaited: the pacing's wait over");

	/* No window awaited: at once. */
	server->awaiting = 0U;
	server->frame_done_ms = clock_ms;
	surface.current = &buffer_a;
	test_picture();
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(commits == before + 3U && commit_handle == 11U, "awaited: at once with none awaited");
}

/*
 * The output tells a refusal once and with no job number: one read with an
 * earlier job's notice is the watched video's, one read while the last states
 * were another video's is left out.
 */
static void
case_other_video_refusal(
	void)
{
	uint64_t refused;

	/* The hole's first frame after a composed one, refused before its own notice. */
	test_reset();
	test_reach_entering();
	job_number++;
	refused = test_frame(VK_SUCCESS);
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, refused - 1U, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_BACKOFF, "other: an earlier job's notice brings the refusal");
	check(server->overlay_enter_number == 0U && surface.overlay_memory.wait_ms == 1000U, "other: nothing to accept, a second");
	answer_result = VK_SUCCESS;
	kwl_overlay_frame_shown(server, refused, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_BACKOFF, "other: its own notice accepts nothing");

	/* The same on the plane. */
	test_reset();
	test_shown_video();
	test_carry(12U);
	server->overlay_answered_number = 0U;
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, 9U, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_BACKOFF, "other: on the plane too");

	/* The last states another surface's. */
	test_reset();
	test_shown_video();
	server->overlay_shown_surface = surface.overlay_serial + 1U;
	server->overlay_answered_number = 0U;
	server->overlay_carried_number = 20U;
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, 20U, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE && surface.overlay_memory.wait_ms == 0U, "other: another video's run left");

	/* While entering: nothing is waited out, and the next state given is waited for afresh. */
	test_reset();
	test_entering();
	check(server->overlay_enter_number != 0U, "other: a frame awaited");
	server->overlay_shown_surface = surface.overlay_serial + 1U;
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, job_number, 1U);
	check(server->overlay_machine.state == KWL_OVERLAY_ENTERING, "other: still entering");
	check(server->overlay_enter_number == 0U, "other: the awaited frame forgotten");
}

/* A full list of buffers still read: a new buffer is not taken, and none read is given back. */
static void
case_full_waiting_list(
	void)
{
	struct kwl_object held[KWL_OVERLAY_WAIT_MAX];
	unsigned index;
	int fast;

	/* On the plane, the list full of buffers the plane reads. */
	test_reset();
	test_shown_video();
	for (index = 0U; index < KWL_OVERLAY_WAIT_MAX; index++) {
		memset(&held[index], 0, sizeof(held[index]));
		held[index].holds = 1U;
		held[index].overlay_handle = 1U;
		server->overlay_waiting_buffers[index] = &held[index];
	}
	server->overlay_waiting_count = KWL_OVERLAY_WAIT_MAX;
	busy[1] = 1000U;
	busy[11] = 1000U;

	/* The new picture waits. */
	commits = 0U;
	surface.current = &buffer_b;
	test_picture();
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 1 && commits == 0U, "full: the new picture waits");
	check(buffer_a.holds == 1U && server->overlay_held_buffer == &buffer_a, "full: the read one stays");

	/* A frame of the desktop shows the held one. */
	server->dirty = 1U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(compose->overlay_pending_valid && compose->overlay_pending.handle == 11U, "full: a frame keeps the held picture");
	(void)test_frame(VK_SUCCESS);

	/* The hole closes with the list still full: held on. */
	test_close_hole();
	check(server->overlay_held_buffer == &buffer_a && buffer_a.holds >= 1U, "full: held on while read");
	for (index = 0U; index < KWL_OVERLAY_WAIT_MAX; index++)
		check(held[index].holds == 1U, "full: none read is given back");

	/* Read no more: everything comes back. */
	(void)test_frame(VK_SUCCESS);
	busy[1] = 0U;
	busy[11] = 0U;
	server->locked = 1U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	server->locked = 0U;
	check(server->overlay_held_buffer == NULL && buffer_a.holds == 0U, "full: back once read no more");
}

/* Puts the video on the plane: entering, the frame done and its notice taken. */
static void
test_shown_video(
	void)
{
	test_entering();
	answer_result = VK_SUCCESS;
	kwl_overlay_frame_shown(server, job_number, 1U);
}

/* Takes the video to ENTERING and finishes the frame that carried the state. */
static void
test_entering(
	void)
{
	test_reach_entering();
	(void)test_frame(VK_SUCCESS);
}

/* Passes with new pictures until the video kept still long enough. */
static void
test_reach_entering(
	void)
{
	VkResult result;
	unsigned round;

	/* The notices of the frames given before, which the video waits for. */
	result = answer_result;
	answer_result = VK_SUCCESS;
	kwl_overlay_frame_shown(server, job_number, 1U);
	answer_result = result;

	for (round = 0U; round < 8U; round++) {
		test_picture();
		(void)kwl_overlay_pass(server, &surface, 0U);
		if (server->overlay_machine.state == KWL_OVERLAY_ENTERING)
			return;
		clock_ms += 50U;
	}
}

/* A new picture of the surface. */
static void
test_picture(
	void)
{
	surface.overlay_pictures++;
}

/* Gives the frame drawn after a pass, which the output finishes with result; returns its number. */
static uint64_t
test_frame(
	int result)
{
	struct kwl_frame_slot *slot;

	slot = &compose->slots[0];
	compose->ready.number = ++job_number;
	kwl_overlay_frame_take(server, slot);
	kwl_overlay_frame_done(server, slot, result);
	server->dirty = 0U;
	return job_number;
}

/* Closes the hole, as a lock does, and unlocks again. */
static void
test_close_hole(
	void)
{
	server->locked = 1U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	server->locked = 0U;
}

/* Gives a frame's job that carries a state, numbered number. */
static void
test_carry(
	uint64_t number)
{
	struct kwl_frame_slot *slot;

	slot = &compose->slots[0];
	overlay_schedule(server, &carried_state, &buffer_a, surface.overlay_serial);
	compose->ready.number = number;
	kwl_overlay_frame_take(server, slot);
	kwl_overlay_frame_done(server, slot, VK_SUCCESS);
	server->dirty = 0U;
}

/*
 * A buffer the plane still reads when it was replaced is asked again a
 * refresh later, with no other event; once it came back no pass is armed,
 * and a paused video arms none.
 */
static void
case_waiting_buffer_asked_again(
	void)
{
	unsigned round;

	/* Paused: only the shown buffer, so nothing is asked again. */
	test_reset();
	test_shown_video();
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_retry_timer.place == 0U, "waiting: none while paused");

	/* The next picture replaces it, and the plane reads it still. */
	surface.current = &buffer_b;
	busy[11] = 1U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_retry_timer.place != 0U && server->overlay_retry_timer.due_ms - clock_ms == 16U, "waiting: a refresh later");
	test_fire();
	check(buffer_a.holds == 1U && server->overlay_retry_timer.place != 0U, "waiting: still read, asked again");
	test_fire();
	check(buffer_a.holds == 0U && server->overlay_retry_timer.place == 0U, "waiting: back, and no pass armed");

	/* The overlay goes meanwhile: the buffers still come back. */
	test_reset();
	test_shown_video();
	surface.current = &buffer_b;
	busy[11] = 3U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	test_close_hole();
	(void)test_frame(VK_SUCCESS);
	for (round = 0U; round < 8U && server->overlay_retry_timer.place != 0U; round++)
		test_fire();
	check(buffer_a.holds == 0U && buffer_b.holds == 0U, "waiting: back after the overlay went");
	check(server->overlay_retry_timer.place == 0U, "waiting: then no pass armed");

	/* Nothing comes back for a second: asked seldom. */
	test_reset();
	test_shown_video();
	surface.current = &buffer_b;
	busy[11] = 1000U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	for (round = 0U; round < 100U; round++)
		test_fire();
	check(server->overlay_retry_timer.due_ms - clock_ms == 100U, "waiting: seldom after a second");
}

/*
 * Pictures that come while the output cannot take one are not committed;
 * the last one is, and each of the others is never held.
 */
static void
case_busy_pictures_replaced(
	void)
{
	test_reset();
	test_shown_video();
	commits = 0U;
	commit_result = VK_NOT_READY;
	surface.current = &buffer_b;
	(void)kwl_overlay_pass(server, &surface, 0U);
	surface.current = &buffer_c;
	kwl_overlay_replaced(server, &surface, &buffer_b);
	(void)kwl_overlay_pass(server, &surface, 0U);
	surface.current = &buffer_d;
	kwl_overlay_replaced(server, &surface, &buffer_c);
	commit_result = VK_SUCCESS;
	test_fire();
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(commit_handle == 14U && server->overlay_last_handle == 14U, "replaced: the last picture committed");
	check(buffer_b.holds == 0U && buffer_c.holds == 0U && buffer_d.holds == 1U, "replaced: the others never held");
	check(server->perf.overlay_replaced == 2U, "replaced: two counted");
	check(server->perf.overlay_commits == 3U && server->perf.overlay_not_ready == 2U, "replaced: the commits counted");

	/* A picture the plane took is not counted. */
	surface.current = &buffer_a;
	kwl_overlay_replaced(server, &surface, &buffer_d);
	check(server->perf.overlay_replaced == 2U, "replaced: a taken one not counted");
}

/* Fires the retry timer at its time, as the loop does. */
static void
test_fire(
	void)
{
	struct kwl_timer *timer;

	timer = &server->overlay_retry_timer;
	if (timer->place == 0U)
		return;
	timer->place = 0U;
	clock_ms = timer->due_ms;
	timer->fire(server, timer);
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

/* Starts a 1080p output with a full-screen NV12 surface on the overlay's path. */
static void
test_reset(
	void)
{
	/* The server and its compositor state (never freed: one case at a time). */
	server = calloc(1U, sizeof(*server));
	compose = calloc(1U, sizeof(*compose));
	if (server == NULL || compose == NULL) {
		printf("wayland-overlay-lost-host-test: no memory\n");
		exit(1);
	}
	server->compose = compose;
	server->windowed = 1U;
	server->refresh = 60000U;
	server->wake[1] = -1;
	compose->output_open = 1U;
	compose->output.swapchain = (VkSwapchainKHR)(uintptr_t)1U;
	compose->mode_width = 1920U;
	compose->mode_height = 1080U;

	/* The surface, full screen, showing the first buffer. */
	memset(&surface, 0, sizeof(surface));
	surface.id = 7U;
	surface.mapped = 1U;
	surface.fullscreen = 1U;
	test_buffer(&buffer_a, &import_a, 11U);
	test_buffer(&buffer_b, &import_b, 12U);
	test_buffer(&buffer_c, &import_c, 13U);
	test_buffer(&buffer_d, &import_d, 14U);
	memset(busy, 0, sizeof(busy));
	surface.current = &buffer_a;
	commits = 0U;
	commit_result = VK_SUCCESS;
	answer_result = VK_SUCCESS;
	query_result = VK_SUCCESS;
	commit_handle = 0U;
	answers = 0U;
	clock_ms = 1000U;
	job_number = 0U;
	menu_open = 0;
	shot_waiting = 0;
	frame_showing = 0;
	memset(ui_boxes, 0, sizeof(ui_boxes));
	glass_solid = 0;
	video_width = 1920U;
	video_height = 1080U;
	memset(&other_output, 0, sizeof(other_output));
	memset(&overlay_sum, 0, sizeof(overlay_sum));
	sum_lines = 0U;
	sum_line[0] = '\0';
	sum_writing = 0;
}

/* Makes a 1080p NV12 buffer already imported for the overlay. */
static void
test_buffer(
	struct kwl_object *buffer,
	struct kwl_import *import,
	uint64_t handle)
{
	/* The import and the buffer's overlay handle. */
	memset(buffer, 0, sizeof(*buffer));
	memset(import, 0, sizeof(*import));
	import->width = 1920U;
	import->height = 1080U;
	import->nv12 = 1U;
	buffer->import = import;
	buffer->has_scanout_desc = 1U;
	buffer->scanout_size = 64U;
	buffer->scanout_fd = 3;
	buffer->overlay_handle = handle;
}

/* The output's overlay: NV12, the output's size, below the primary. */
VkResult
kl_backend_gpu_overlay_query(
	VkSwapchainKHR swapchain,
	struct kl_backend_gpu_overlay_caps *caps)
{
	(void)swapchain;

	/* The case's answer. */
	if (query_result != VK_SUCCESS)
		return query_result;

	/* One NV12 plane. */
	caps->formats = KL_BACKEND_GPU_OVERLAY_FORMAT_NV12;
	caps->flags = KL_BACKEND_GPU_OVERLAY_BELOW;
	caps->max_src_width = 4096U;
	caps->max_src_height = 4320U;
	caps->max_dst_width = 1920U;
	caps->max_dst_height = 1080U;
	return VK_SUCCESS;
}

/* Not reached: the buffers are imported. */
VkResult
kl_backend_gpu_overlay_import(
	VkDevice device,
	VkSwapchainKHR swapchain,
	int fd,
	const unsigned char *description,
	size_t size,
	uint64_t *handle)
{
	(void)device;
	(void)swapchain;
	(void)fd;
	(void)description;
	(void)size;

	/* Refused. */
	*handle = 0U;
	return VK_ERROR_FEATURE_NOT_PRESENT;
}

/* One layout for every buffer. */
uint64_t
kl_backend_gpu_overlay_layout(
	const unsigned char *description,
	size_t size)
{
	(void)description;
	(void)size;
	return 1U;
}

/* Every colour is the shader's. */
int
kl_backend_gpu_overlay_colour(
	const unsigned char *description,
	size_t size)
{
	(void)description;
	(void)size;
	return 1;
}

/* Nothing to destroy. */
void
kl_backend_gpu_overlay_destroy(
	VkSwapchainKHR swapchain,
	uint64_t handle)
{
	(void)swapchain;
	(void)handle;
}

/* A commit is counted and given the case's answer. */
VkResult
kl_backend_gpu_overlay_commit(
	VkSwapchainKHR swapchain,
	const struct kl_backend_gpu_overlay_state *state)
{
	(void)swapchain;

	/* Committed, or refused. */
	commits++;
	if (commit_result == VK_SUCCESS)
		commit_handle = state->handle;
	return commit_result;
}

/* The case's answer about the states, counted. */
VkResult
kl_backend_gpu_overlay_answer(
	VkSwapchainKHR swapchain)
{
	(void)swapchain;

	answers++;
	return answer_result;
}

/* The output reads a buffer as often as the case asks. */
int
kl_backend_gpu_overlay_in_use(
	VkSwapchainKHR swapchain,
	uint64_t handle)
{
	(void)swapchain;

	if (handle >= 16U || busy[handle] == 0U)
		return 0;

	/* Read still. */
	busy[handle]--;
	return 1;
}

/* The surface's size: the video's as the case set it, the window's the output's. */
void
kwl_surface_size(
	const struct kwl_object *object,
	uint32_t *width,
	uint32_t *height)
{
	/* The window covers the output. */
	if (object == &window) {
		*width = 1920U;
		*height = 1080U;
		return;
	}

	/* The video. */
	*width = video_width;
	*height = video_height;
}

/* The whole buffer. */
void
kwl_viewport_source(
	const struct kwl_object *object,
	float *uv)
{
	(void)object;

	/* No viewport. */
	uv[0] = 0.0f;
	uv[1] = 0.0f;
	uv[2] = 1.0f;
	uv[3] = 1.0f;
}

/* A buffer's holds are counted. */
void
kwl_buffer_get(
	struct kwl_object *buffer)
{
	if (buffer != NULL)
		buffer->holds++;
}

/* A buffer's holds are counted. */
void
kwl_buffer_put(
	struct kwl_object *buffer)
{
	if (buffer != NULL && buffer->holds != 0U)
		buffer->holds--;
	else if (buffer != NULL)
		bad_puts++;
}

/* No callbacks. */
void
kwl_callbacks_done(
	struct kwl_object **callbacks)
{
	*callbacks = NULL;
}

/* No objects are destroyed. */
void
kwl_object_destroy(
	struct kwl_object *object)
{
	(void)object;
}

/* Whether the case's last frame is still to be shown. */
int
kwl_compose_showing(
	const struct kwl_server *owner)
{
	(void)owner;
	return frame_showing;
}

/* The case's clock. */
uint64_t
kwl_milliseconds(
	void)
{
	return clock_ms;
}

/* Nothing is typed in secret. */
int
kwl_log_quiet(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

/* The log's clock is the case's, in microseconds. */
uint64_t
kwl_log_us(
	void)
{
	return clock_ms * 1000U;
}

/* No timers run. */
void
kwl_timer_init(
	struct kwl_timer *timer,
	const char *name,
	kwl_timer_fire_fn *fire)
{
	(void)name;
	timer->fire = fire;
}

/* Timers only keep their time; the cases fire them by a pass. */
void
kwl_timer_set(
	struct kwl_server *owner,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	(void)owner;
	timer->due_ms = at_ms;
	timer->place = 1U;
}

/* The clock of the pass's counters. */
uint64_t
kwl_cycles(
	void)
{
	return clock_ms;
}

/* Armed while it has a place. */
int
kwl_timer_armed(
	const struct kwl_timer *timer)
{
	return timer->place != 0U;
}

/* A disarmed timer has no place. */
void
kwl_timer_disarm(
	struct kwl_timers *timers,
	struct kwl_timer *timer)
{
	(void)timers;
	timer->place = 0U;
}

/* The loop is not woken. */
void
kwl_thread_wake(
	int descriptor)
{
	(void)descriptor;
}

/* The glass look shows the surface where it is, at its size. */
void
kwl_glass_body_rect(
	struct kwl_server *owner,
	const struct kwl_object *object,
	int32_t *x,
	int32_t *y,
	uint32_t *width,
	uint32_t *height)
{
	(void)owner;
	*x = object->x;
	*y = object->y;
	kwl_surface_size(object, width, height);
}

/* The plain look keeps no band for a system bar. */
int32_t
kwl_plain_bar_top(
	const struct kwl_server *owner)
{
	(void)owner;

	/* No band. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_glass_overlay(
	struct kwl_server *owner)
{
	(void)owner;

	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_power_dialog_showing(
	struct kwl_server *owner)
{
	(void)owner;

	/* Not shown. */
	return 0;
}

/* The solid look as the case set it. */
int
kwl_glass_solid(
	const struct kwl_server *owner)
{
	(void)owner;

	/* As set. */
	return glass_solid;
}

/* The blur's reach, as backdrop.c gives it. */
uint32_t
kwl_backdrop_reach(
	void)
{
	/* Eight times eleven texels. */
	return 88U;
}

/* The outputs: the anchor, and the other one as the case placed it. */
unsigned
kwl_outputs(
	struct kwl_server *owner,
	struct kwl_plane_rect *outputs)
{
	(void)owner;
	memset(outputs, 0, KWL_PLANE_SLOTS * sizeof(outputs[0]));
	outputs[KWL_PLANE_ANCHOR].width = 1920U;
	outputs[KWL_PLANE_ANCHOR].height = 1080U;
	outputs[1] = other_output;

	/* Every slot. */
	return KWL_PLANE_SLOTS;
}

/* The shell's menu: over the whole output when a case opened it, else as the case placed it. */
int
kwl_menu_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	int shown;

	(void)owner;
	if (menu_open) {
		box->x = 0;
		box->y = 0;
		box->width = 1920U;
		box->height = 1080U;
		return 1;
	}
	shown = test_ui_box(TEST_UI_MENU, box);
	return shown;
}

/* The other UIs' boxes, as the case placed them. */
int
kwl_network_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_NETWORK, box);
}

int
kwl_cloud_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_bluetooth_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_BLUETOOTH, box);
}

int
kwl_power_menu_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_POWER, box);
}

int
kwl_volume_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_VOLUME, box);
}

int
kwl_status_panel_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_STATUS, box);
}

int
kwl_arrange_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_ARRANGE, box);
}

int
kwl_apps_bar_popup_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_APPS, box);
}

int
kwl_titlebar_suggestions_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_SUGGESTIONS, box);
}

int
kwl_ime_popup_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_IME, box);
}

int
kwl_popup_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_POPUP, box);
}

int
kwl_compose_cursor_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	return test_ui_box(TEST_UI_CURSOR, box);
}

/* Nothing covers the video. */
int
kwl_shot_waiting(
	void)
{
	/* As the case set it. */
	return shot_waiting;
}

/* Nothing covers the video. */
int
kwl_screenshot_waiting(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nothing is being recorded. */
int
kwl_record_wants_frames(
	void)
{
	/* No frame is wanted. */
	return 0;
}

/* The recording's panel is not open. */
int
kwl_record_panel_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_system_dialog_showing(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_bluetooth_ask_showing(
	void)
{
	/* Not shown. */
	return 0;
}

/* The backend's table is not used: the overlay's capabilities go nowhere. */
const struct kl_backend_protocol_host *
kwl_gpu_host(
	void)
{
	/* No table. */
	return NULL;
}

/* The object as the backend sees it. */
struct kl_backend_resource *
kwl_gpu_resource(
	struct kwl_object *object)
{
	/* The same object. */
	return (struct kl_backend_resource *)object;
}

/* The overlay's capabilities are not told in these cases (no clients). */
int
kl_backend_gpu_overlay_caps(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *factory,
	const struct kl_backend_gpu_overlay_caps *caps)
{
	(void)host;
	(void)factory;
	(void)caps;

	/* Told. */
	return 0;
}

/* No client fails. */
void
kwl_client_fail(
	struct kwl_client *client)
{
	(void)client;
}

/* A video above the desktop is composed while anything that draws over it overlaps it. */
static void
case_ui_above(
	void)
{
	static const enum kwl_overlay_why whys[TEST_UI_COUNT] = {
		KWL_OVERLAY_WHY_MENU, KWL_OVERLAY_WHY_MENU, KWL_OVERLAY_WHY_MENU,
		KWL_OVERLAY_WHY_MENU, KWL_OVERLAY_WHY_MENU, KWL_OVERLAY_WHY_MENU,
		KWL_OVERLAY_WHY_MENU, KWL_OVERLAY_WHY_MENU, KWL_OVERLAY_WHY_MENU,
		KWL_OVERLAY_WHY_IME, KWL_OVERLAY_WHY_POPUP, KWL_OVERLAY_WHY_CURSOR
	};
	unsigned which;
	unsigned round;

	/* Each, over the video's corner and beside it (the video is at 100,200, 640x360). */
	for (which = 0U; which < TEST_UI_COUNT; which++) {
		test_reset();
		test_small_video(1U);
		check(server->overlay_active == 1U && server->overlay_below == 0U, "above: the video on the plane");
		test_show((enum test_ui)which, 739, 559, 100U, 100U);
		test_passes(1U);
		check(server->overlay_active == 0U && server->overlay_machine.state == KWL_OVERLAY_COMPOSED, "above: an overlapping one composes");
		check(surface.overlay_memory.told_why == whys[which], "above: the reason said");
	}

	/* One that only touches its edges, or lies beside it, leaves the plane alone. */
	test_reset();
	test_small_video(1U);
	test_show(TEST_UI_MENU, 740, 200, 100U, 100U);
	test_show(TEST_UI_IME, 100, 560, 100U, 100U);
	test_show(TEST_UI_STATUS, 0, 100, 100U, 100U);
	test_show(TEST_UI_POPUP, 1200, 700, 300U, 300U);
	test_passes(4U);
	check(server->overlay_active == 1U && server->overlay_machine.state == KWL_OVERLAY_PLANE, "above: edges and beside keep the plane");

	/* A popup beside it opening and closing again and again never leaves the plane. */
	for (round = 0U; round < 6U; round++) {
		test_show(TEST_UI_POPUP, 1200, 700, (round % 2U) == 0U ? 300U : 0U, 300U);
		test_passes(2U);
		check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "above: no flapping beside");
	}

	/* One over it keeps it composed however long it stays; closing it gives the plane back after the video kept still. */
	test_show(TEST_UI_POPUP, 300, 300, 300U, 300U);
	for (round = 0U; round < 8U; round++) {
		test_passes(2U);
		check(server->overlay_machine.state == KWL_OVERLAY_COMPOSED, "above: composed while it stays");
	}
	test_show(TEST_UI_POPUP, 0, 0, 0U, 0U);
	test_passes(8U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "above: back on the plane");

	/* A pointer moved beside it keeps the plane, over it composes, and off it gives the plane back. */
	for (round = 0U; round < 6U; round++) {
		test_show(TEST_UI_CURSOR, 740, 200 + 8 * (int32_t)round, 24U, 24U);
		test_passes(1U);
		check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "above: the pointer beside keeps the plane");
	}
	test_show(TEST_UI_CURSOR, 716, 240, 25U, 24U);
	test_passes(1U);
	check(server->overlay_machine.state == KWL_OVERLAY_COMPOSED, "above: the pointer over it composes");
	test_show(TEST_UI_CURSOR, 740, 240, 24U, 24U);
	test_passes(8U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "above: the pointer gone, back on the plane");
}

/* A video below the desktop is composed only while glass that reads it reaches it. */
static void
case_ui_below(
	void)
{
	unsigned which;

	/* Menus, popups and the rest over it blend over the hole: the plane stays. */
	test_reset();
	test_small_video(0U);
	check(server->overlay_active == 1U && server->overlay_below == 1U, "below: the video on the plane");
	for (which = 0U; which < TEST_UI_COUNT; which++) {
		if (which == TEST_UI_ARRANGE)
			continue;
		test_show((enum test_ui)which, 100, 200, 640U, 360U);
	}
	test_passes(3U);
	check(server->overlay_active == 1U && server->overlay_machine.state == KWL_OVERLAY_PLANE, "below: menus over it keep the plane");

	/* The arrangement menu's glass just past the blur's reach (88) keeps the plane. */
	test_reset();
	test_small_video(0U);
	test_show(TEST_UI_ARRANGE, 828, 200, 100U, 100U);
	test_passes(2U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "below: the blur touching keeps the plane");

	/* One pixel inside the reach composes, though the boxes do not overlap. */
	test_show(TEST_UI_ARRANGE, 827, 200, 100U, 100U);
	test_passes(1U);
	check(server->overlay_machine.state == KWL_OVERLAY_COMPOSED && surface.overlay_memory.told_why == KWL_OVERLAY_WHY_MENU, "below: the blur reaching composes");
	test_passes(6U);
	check(server->overlay_machine.state == KWL_OVERLAY_COMPOSED, "below: composed while it stays");
	test_show(TEST_UI_ARRANGE, 0, 0, 0U, 0U);
	test_passes(8U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "below: back on the plane");

	/* Under the menu's box the blur composes; without the blur it does not. */
	for (which = 0U; which < 3U; which++) {
		test_reset();
		test_small_video(0U);
		glass_solid = which == 0U;
		server->panels_opaque = which == 1U;
		server->glass = which != 2U;
		test_show(TEST_UI_ARRANGE, 300, 300, 100U, 100U);
		test_passes(3U);
		check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "below: no blur, the plane stays");
	}

	/* At twice the scale the reach is half as far in the desktop's units (44). */
	test_reset();
	server->scale120 = 2U * KWL_SCALE_ONE;
	test_small_video(0U);
	check(server->overlay_active == 1U, "below: scaled, on the plane");
	test_show(TEST_UI_ARRANGE, 784, 100, 100U, 100U);
	test_passes(2U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "below: scaled, past the reach");
	test_show(TEST_UI_ARRANGE, 783, 100, 100U, 100U);
	test_passes(1U);
	check(server->overlay_machine.state == KWL_OVERLAY_COMPOSED, "below: scaled, within the reach");
}

/* The box of rectangles and their shadows. */
static void
case_box_shadow(
	void)
{
	struct kwl_overlay_box box;

	/* A rectangle with its shadow moved down 6 and grown 40. */
	memset(&box, 0, sizeof(box));
	kwl_overlay_box_add_shadowed(&box, 100, 200, 50U, 20U, 6, 40);
	check(box.x == 60 && box.y == 166 && box.width == 130U && box.height == 100U, "box: one with its shadow");

	/* A shadow moved down past the margin still holds the rectangle's top. */
	memset(&box, 0, sizeof(box));
	kwl_overlay_box_add_shadowed(&box, 0, 0, 10U, 10U, 6, 0);
	check(box.x == 0 && box.y == 0 && box.width == 10U && box.height == 16U, "box: moved past the margin");

	/* A second one grows the first. */
	kwl_overlay_box_add_shadowed(&box, -5, 30, 5U, 5U, 0, 0);
	check(box.x == -5 && box.y == 0 && box.width == 15U && box.height == 35U, "box: two added");
}

/* A video is composed while a display copies the desktop. */
static void
case_mirror(
	void)
{
	/* A mirrored display composes; a lost one, none, or the extended desktop does not. */
	test_reset();
	test_small_video(1U);
	compose->display_mode = KWL_DISPLAYS_MIRROR;
	compose->heads[0].open = 1U;
	test_passes(1U);
	check(server->overlay_machine.state == KWL_OVERLAY_COMPOSED && surface.overlay_memory.told_why == KWL_OVERLAY_WHY_MIRROR, "mirror: composed");
	compose->heads[0].lost = 1U;
	test_passes(8U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "mirror: a lost display copies nothing");
	compose->heads[0].lost = 0U;
	compose->heads[0].open = 0U;
	test_passes(3U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "mirror: no display copies");
	compose->heads[0].open = 1U;
	compose->display_mode = KWL_DISPLAYS_EXTENDED;
	test_passes(3U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "mirror: the extended desktop keeps the plane");

	/* A video below the desktop the same. */
	test_reset();
	test_small_video(0U);
	compose->display_mode = KWL_DISPLAYS_MIRROR;
	compose->heads[0].open = 1U;
	test_passes(1U);
	check(server->overlay_machine.state == KWL_OVERLAY_COMPOSED && surface.overlay_memory.told_why == KWL_OVERLAY_WHY_MIRROR, "mirror: below composed");
}

/* A video is composed while it or its window reaches another output. */
static void
case_other_output(
	void)
{
	/* Beside the window, touching it: the plane stays. */
	test_reset();
	other_output.x = 1920;
	other_output.width = 1280U;
	other_output.height = 720U;
	test_small_video(1U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "other output: beside keeps the plane");

	/* The window reaches it by a pixel: composed. */
	other_output.x = 1919;
	test_passes(1U);
	check(server->overlay_machine.state == KWL_OVERLAY_COMPOSED && surface.overlay_memory.told_why == KWL_OVERLAY_WHY_OTHER_OUTPUT, "other output: the window reaches it");

	/* Under it, touching: the plane again. */
	other_output.x = 0;
	other_output.y = 1080;
	test_passes(8U);
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "other output: under keeps the plane");

	/* The video reaches it past its window. */
	other_output.x = 1920;
	other_output.y = 0;
	surface.sub_x = 1700;
	test_passes(1U);
	check(server->overlay_machine.state == KWL_OVERLAY_COMPOSED && surface.overlay_memory.told_why == KWL_OVERLAY_WHY_OTHER_OUTPUT, "other output: the video reaches it");
}

/*
 * Puts a 640x360 video at 100,200 (100,100 scaled) in a fullscreen window on
 * the plane: a sub-surface above it, in the plain look, or below it, in the
 * glass look.
 */
static void
test_small_video(
	unsigned above)
{
	test_buffer(&window_buffer, &window_import, 15U);
	window_import.nv12 = 0U;
	window_import.draw = KWL_DRAW_ALPHA;
	memset(&window, 0, sizeof(window));
	window.id = 8U;
	window.mapped = 1U;
	window.fullscreen = 1U;
	window.current = &window_buffer;
	window.sub_children = &surface;
	surface.sub_parent = &window;
	surface.sub_above = above;
	surface.fullscreen = 0U;
	surface.sub_x = 100;
	surface.sub_y = 200;
	if (server->scale120 != 0U)
		surface.sub_y = 100;
	server->glass = above == 0U;
	video_width = 640U;
	video_height = 360U;
	test_passes(8U);
}

/* Passes with new pictures, 50 ms apart, drawing and showing what the passes ask for. */
static void
test_passes(
	unsigned count)
{
	struct kwl_object *top;
	unsigned index;

	top = &surface;
	if (surface.sub_parent != NULL)
		top = surface.sub_parent;
	for (index = 0U; index < count; index++) {
		clock_ms += 50U;
		test_picture();
		server->dirty = 1;
		(void)kwl_overlay_pass(server, top, 0U);
		if (server->overlay_machine.state == KWL_OVERLAY_ENTERING) {
			(void)test_frame(VK_SUCCESS);
			kwl_overlay_frame_shown(server, job_number, 1U);
		}
		server->dirty = 0U;
	}
}

/* Gives a UI's box as a case placed it. */
static int
test_ui_box(
	enum test_ui which,
	struct kwl_overlay_box *box)
{
	*box = ui_boxes[which];
	return ui_boxes[which].width != 0U;
}

/* Places a UI's box (a width of zero hides it). */
static void
test_show(
	enum test_ui which,
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height)
{
	ui_boxes[which].x = x;
	ui_boxes[which].y = y;
	ui_boxes[which].width = width;
	ui_boxes[which].height = height;
}

/* Ten seconds of a video give one sum line; ten seconds without one, none. */
static void
case_sum_once_in_ten_seconds(
	void)
{
	char wanted[32];
	uint64_t planed;

	/* A surface with no picture is no video. */
	test_reset();
	surface.current = NULL;
	(void)kwl_overlay_pass(server, &surface, 0U);
	clock_ms = 12000U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	clock_ms = 25000U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(sum_lines == 0U, "sum: no video, no line");

	/* A video that reaches the plane at planed, from 1000. */
	test_reset();
	test_shown_video();
	check(server->overlay_machine.state == KWL_OVERLAY_PLANE, "sum: on the plane");
	planed = clock_ms;
	clock_ms = 10999U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(sum_lines == 0U, "sum: not before ten seconds");

	/* One line at ten seconds, with the share of them on the plane. */
	clock_ms = 11000U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	clock_ms = 11001U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(sum_lines == 1U, "sum: once");
	snprintf(wanted, sizeof(wanted), " plane_pct=%u ", (unsigned)((11000U - planed) * 100U / 10000U));
	check(strstr(sum_line, "t=11000 ms=10000 state=plane why=accepted ") != NULL && strstr(sum_line, wanted) != NULL, "sum: the share on the plane");
	check(strstr(sum_line, " entering=1 refused=0 ") != NULL, "sum: entered once");
	check(strstr(sum_line, " why.ready=1") != NULL && strstr(sum_line, " why.stable=1") != NULL && strstr(sum_line, " why.accepted=1") != NULL, "sum: the reasons");

	/* The next ten seconds stay on the plane: nothing else to count. */
	clock_ms = 21000U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(sum_lines == 2U, "sum: the next ten seconds");
	check(strcmp(sum_line, "KWL OVERLAY sum t=21000 ms=10000 state=plane why=accepted plane_pct=100 entering=0 refused=0\n") == 0, "sum: kept on the plane");

	/* A pass long after the last one: the line says how long it covered. */
	clock_ms = 80000U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(sum_lines == 3U && strstr(sum_line, " ms=59000 ") != NULL, "sum: a long time said");

	/* A refused first frame: no time on the plane, one refusal. */
	test_reset();
	test_entering();
	answer_result = VK_ERROR_OUT_OF_DATE_KHR;
	kwl_overlay_frame_shown(server, job_number, 1U);
	clock_ms = 11000U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(sum_lines == 1U, "sum: refused, one line");
	check(strstr(sum_line, " plane_pct=0 entering=1 refused=1 ") != NULL && strstr(sum_line, " why.refused=1") != NULL, "sum: the refusal");
}

/* Writes what the compositor prints, keeping the sum lines. */
static int
test_printf(
	const char *format,
	...)
{
	char text_line[512];
	va_list arguments;

	va_start(arguments, format);
	(void)vsnprintf(text_line, sizeof(text_line), format, arguments);
	va_end(arguments);

	/* A sum line starts, goes on, and ends at its newline. */
	if (strncmp(text_line, "KWL OVERLAY sum ", 16U) == 0) {
		sum_lines++;
		sum_line[0] = '\0';
		sum_writing = 1;
	}
	if (sum_writing) {
		strncat(sum_line, text_line, sizeof(sum_line) - strlen(sum_line) - 1U);
		if (strchr(text_line, '\n') != NULL)
			sum_writing = 0;
	}

	/* Passed on. */
	return fputs(text_line, stdout);
}

/* No window is a desktop's icons, and every window is the anchor's. */
int
kwl_desktop_is(
	const struct kwl_object *surface)
{
	(void)surface;
	return 0;
}

unsigned
kwl_window_output(
	struct kwl_object *surface)
{
	(void)surface;
	return 0U;
}

/* A surface's picture is its buffer's. */
const struct kwl_import *
kwl_compose_surface_image(
	const struct kwl_object *surface)
{
	if (surface->current == NULL)
		return NULL;
	return surface->current->import;
}

/* No glass is drawn over any window. */
void
kwl_glass_window_over(
	struct kwl_server *server,
	struct kwl_object *surface,
	struct kwl_overlay_cover *cover)
{
	(void)server;
	(void)surface;
	(void)cover;
}

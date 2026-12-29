/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of libvulkan's display overlay paths
 * (userland/desktop/libvulkan/wsi-display.c) against a simulated display
 * node that answers the commit, present and wait requests.
 *
 * It checks that a primary commit made with a scheduled overlay keeps the
 * primary image it replaced held (not handed out to be drawn) until the
 * record is adopted, also when the adoption does not come, and then
 * reports the surface lost rather than the device; that an overlay state
 * the output refuses is reported to the overlay's caller and the primary
 * is still shown; that a replaced overlay buffer is reported free once the
 * kernel says its record is adopted, without a further commit; that
 * destroying a shown overlay buffer neither commits nor waits; and that an
 * overlay the output took off by itself (GPU_DISPLAY_EVENT_OVERLAY_LOST)
 * is read from the display events, by the overlay calls and by the
 * acquisition's observation (also when only the acknowledgement's reply
 * tells it), reported once with VK_SUBOPTIMAL_KHR with the state taken,
 * apart from a refusal, which keeps its own report.  It checks that each
 * scheduled state goes with the primary ticket given after it whatever
 * order the calls and the commits come in, that a refused state lets the
 * primary go alone only where the plane already shows the state, that the
 * refusal is reported once, also to a capability query racing the commit,
 * and that every buffer's hold comes back once.
 *
 * It checks that neither a commit of the video alone nor a buffer's in-use
 * question waits for a lock or for the output.
 *
 * mkdir -p <dir>/vulkan-include && ln -s $PWD/include/libc/vulkan <dir>/vulkan-include/vulkan
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I<dir>/vulkan-include -Iinclude -I. \
 *    -Iuserland/desktop/libvulkan tests/libvulkan-overlay-host-test.c -pthread -o <out> && <out>
 */

#include "userland/desktop/libvulkan/wsi-display.c"

#include <fcntl.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>

/*
 * The simulated display node.
 *
 * sequence is the last record's number and adopted the highest adopted one;
 * adopt_on_wait makes a wait adopt every record, otherwise a wait times
 * out (the output stopped).  refuse is the error a commit naming an
 * overlay gets (0 for none).  commits, presents and waits count the
 * requests.
 */
struct test_node {
	uint64_t sequence;
	uint64_t adopted;
	int adopt_on_wait;
	int refuse;

	/* Run once inside the next wait, as another thread would while it lasts. */
	void (*during_wait)(void);

	/* Whether the overlay mutex was free while the last wait was answered. */
	int wait_free;

	/* Whether the last commit named the overlay plane, shown or hidden, and its buffer. */
	int named;
	int named_shown;
	uint64_t named_handle;

	unsigned commits;
	unsigned presents;
	unsigned waits;

	/*
	 * The display events: topology the open has not acknowledged (the
	 * sequence past acknowledged), lost overlays not told yet, and whether
	 * only an acknowledgement's reply tells them (a loss that came between
	 * the query and the acknowledgement).  queries and acks count the
	 * replies.
	 */
	uint64_t topology;
	uint64_t acknowledged;
	unsigned lost;
	int lost_on_ack;
	unsigned queries;
	unsigned acks;
};

/* The node; one case at a time on the test's thread. */
static struct test_node node;

/* The case's plane, lease, connection, surface and its mode. */
static struct wsi_display_plane test_plane;
static struct wsi_display_lease test_lease;
static struct wsi_display_connection test_connection;
static struct vulkan_surface test_surface;
static struct vulkan_display_mode test_mode;

/* The output, its physical device, the logical device and the renderer's context the observation reads. */
static struct vulkan_display test_display;
static struct VkPhysicalDevice_T test_physical;
static struct VkDevice_T test_device;
static struct vulkan_context test_context;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void test_reset(void);
static struct wsi_display_image *test_image(uint32_t format, uint32_t overlay);
static VkResult test_schedule(struct wsi_display_image *image);
static void case_primary_kept_until_adopted(void);
static void case_refused_overlay_reported(void);
static void case_retired_overlay_freed_by_query(void);
static void case_destroy_without_commit(void);
static void case_lost_reported_once(void);
static void case_lost_apart_from_refused(void);
static void case_lost_by_commit(void);
static void case_lost_through_progress(void);
static VkResult test_commit(struct wsi_display_image *image);
static VkResult test_hide(void);
static VkResult test_schedule_at(struct wsi_display_image *image, uint32_t x);
static VkResult test_present(struct wsi_display_image *image, uint64_t ticket);
static VkResult test_query(void);
static struct wsi_display_direct_state *test_staged(void);
static struct wsi_display_image *test_front(void);
static struct wsi_display_image *test_placed(void);
static int test_named(const struct wsi_display_image *image);
static int test_named_hidden(void);
static void case_states_keep_their_frames(void);
static void case_commit_waits_for_the_state(void);
static void case_failed_present_drops_its_state(void);
static void case_refused_frame_alone_or_held(void);
static void case_refused_then_scheduled(void);
static void case_refused_after_lost(void);
static void case_refused_hide(void);
static void case_stale_is_no_refusal(void);
static void case_destroyed_before_taken(void);
static void case_states_full_and_replaced(void);
static void case_query_races_refusal(void);
static void case_stuck_record_is_committed_over(void);
static void case_stuck_over_and_over_refused(void);
static void case_waiting_state_takes_the_picture(void);
static void case_waiting_state_kept(void);
static void case_taken_after_the_record_before(void);
static void case_swapped_before_the_ticket_fails(void);
static void case_swapped_state_refused(void);
static void case_swaps_logged(void);
static void test_log_begin(void);
static unsigned test_log_end(const char *expected);
static void test_commit_in_wait(void);
static VkResult test_commit_at(struct wsi_display_image *image, uint32_t x, VkBool32 below);
static void test_pass_limit(void);
static void test_spin(unsigned *spins);
static void *test_query_thread(void *argument);
static void case_commit_does_not_wait(void);
static void case_in_use_does_not_wait(void);

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	int error;

	/* Initializes the monotonic overlay condition variable before running display cases. */
	error = vulkan_wsi_display_prepare();
	if (error != 0) {
		printf("libvulkan-overlay-host-test: prepare failed (%d)\n", error);
		return 1;
	}

	/* The cases, each from a fresh claim. */
	case_primary_kept_until_adopted();
	case_refused_overlay_reported();
	case_retired_overlay_freed_by_query();
	case_destroy_without_commit();
	case_lost_reported_once();
	case_lost_apart_from_refused();
	case_lost_by_commit();
	case_lost_through_progress();
	case_states_keep_their_frames();
	case_commit_waits_for_the_state();
	case_failed_present_drops_its_state();
	case_refused_frame_alone_or_held();
	case_refused_then_scheduled();
	case_refused_after_lost();
	case_refused_hide();
	case_stale_is_no_refusal();
	case_destroyed_before_taken();
	case_states_full_and_replaced();
	case_query_races_refusal();
	case_commit_does_not_wait();
	case_in_use_does_not_wait();
	case_stuck_record_is_committed_over();
	case_stuck_over_and_over_refused();
	case_waiting_state_takes_the_picture();
	case_waiting_state_kept();
	case_taken_after_the_record_before();
	case_swapped_before_the_ticket_fails();
	case_swapped_state_refused();
	case_swaps_logged();

	/* Reports the tally. */
	printf("libvulkan-overlay-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/*
 * A primary commit with a scheduled overlay keeps the replaced primary
 * held until the adoption; an adoption that does not come keeps it held
 * and loses the surface, not the device; a later present that is taken
 * lets it go.
 */
static void
case_primary_kept_until_adopted(
	void)
{
	struct wsi_display_image *first;
	struct wsi_display_image *second;
	struct wsi_display_image *video;
	uint64_t sequence;
	uint64_t ticket;
	VkResult result;

	/* The first frame is the front. */
	test_reset();
	first = test_image(GPU_PIXEL_BGRA8888, 0U);
	second = test_image(GPU_PIXEL_BGRA8888, 0U);
	video = test_image(GPU_PIXEL_NV12, 1U);
	result = display_present_image_sync(&test_lease, first, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "kept: first present");
	check(display_image_available(first) == VK_FALSE, "kept: the front is held");

	/* The second frame goes with a scheduled overlay; the adoption does not come. */
	result = test_schedule(video);
	check(result == VK_SUCCESS, "kept: schedule");
	node.adopt_on_wait = 0;
	ticket = display_primary_ticket(&test_lease);
	result = display_present_primary(&test_lease, second, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U, ticket);
	check(node.commits == 1U, "kept: committed with the overlay");
	check(result == VK_ERROR_SURFACE_LOST_KHR, "kept: no adoption loses the surface, not the device");
	check(display_image_available(first) == VK_FALSE, "kept: the replaced front stays held while it may be scanned");

	/* A taken present lets it go. */
	node.adopt_on_wait = 1;
	result = display_present_image_sync(&test_lease, second, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "kept: later present");
	check(display_image_available(first) == VK_TRUE, "kept: free once a later frame is taken");

	/* With adoptions, the replaced front goes right after the commit's. */
	result = test_schedule(video);
	check(result == VK_SUCCESS, "kept: second schedule");
	ticket = display_primary_ticket(&test_lease);
	result = display_present_primary(&test_lease, first, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U, ticket);
	check(result == VK_SUCCESS, "kept: adopted commit");
	check(display_image_available(second) == VK_TRUE, "kept: free once adopted");
	check(display_image_available(first) == VK_FALSE, "kept: the new front is held");
}

/*
 * A scheduled overlay the output refuses while the plane shows nothing:
 * the primary is not shown (its hole would be black), and the overlay's
 * next shown state reports the refusal once.
 */
static void
case_refused_overlay_reported(
	void)
{
	struct wsi_display_image *first;
	struct wsi_display_image *second;
	struct wsi_display_image *video;
	uint64_t sequence;
	uint64_t ticket;
	VkResult result;

	/* A front, then a frame with an overlay the output cannot show. */
	test_reset();
	first = test_image(GPU_PIXEL_BGRA8888, 0U);
	second = test_image(GPU_PIXEL_BGRA8888, 0U);
	video = test_image(GPU_PIXEL_NV12, 1U);
	result = display_present_image_sync(&test_lease, first, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "refused: first present");
	result = test_schedule(video);
	check(result == VK_SUCCESS, "refused: schedule");
	node.refuse = ENOSPC;
	node.presents = 0U;
	ticket = display_primary_ticket(&test_lease);
	result = display_present_primary(&test_lease, second, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U, ticket);
	check(result == VK_SUCCESS, "refused: the present succeeds");
	check(node.presents == 0U, "refused: the primary is not shown without the plane");
	check(test_plane.front == first, "refused: the earlier frame stays");
	check(video->holds == 0U, "refused: the video is not held");

	/* The overlay's caller hears it once; hiding always goes. */
	result = test_schedule(video);
	check(result == VK_ERROR_OUT_OF_DATE_KHR, "refused: reported to the next schedule");
	result = test_schedule(video);
	check(result == VK_SUCCESS, "refused: reported once");
}

/*
 * A buffer a commit replaced is in use until the record is adopted, and
 * reported free as soon as the kernel says so, without another commit.
 */
static void
case_retired_overlay_freed_by_query(
	void)
{
	struct wsi_display_image *first;
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	VkOverlayPresentZEDBSD present;
	uint64_t sequence;
	VkBool32 in_use;
	VkResult result;

	/* A front and the first video frame shown. */
	test_reset();
	first = test_image(GPU_PIXEL_BGRA8888, 0U);
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	result = display_present_image_sync(&test_lease, first, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "query: present");
	memset(&present, 0, sizeof(present));
	present.shown = VK_TRUE;
	present.acquireFenceFd = -1;
	present.srcWidth = 640U;
	present.srcHeight = 360U;
	present.dstWidth = 640U;
	present.dstHeight = 360U;
	present.bufferHandle = (uint64_t)(uintptr_t)video_a;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &present);
	check(result == VK_SUCCESS, "query: first video");

	/* The second replaces it once the first is on the screen; the kernel has not adopted that yet. */
	present.bufferHandle = (uint64_t)(uintptr_t)video_b;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &present);
	check(result == VK_SUCCESS, "query: second video");
	node.adopt_on_wait = 0;
	in_use = vkOverlayBufferInUseZEDBSD(VK_NULL_HANDLE, (uint64_t)(uintptr_t)video_a);
	check(in_use == VK_TRUE, "query: in use before the adoption");

	/* The kernel adopts it: the first is free without another commit. */
	node.adopted = node.sequence;
	in_use = vkOverlayBufferInUseZEDBSD(VK_NULL_HANDLE, (uint64_t)(uintptr_t)video_a);
	check(in_use == VK_FALSE, "query: free once the kernel adopted it");
	in_use = vkOverlayBufferInUseZEDBSD(VK_NULL_HANDLE, (uint64_t)(uintptr_t)video_b);
	check(in_use == VK_TRUE, "query: the shown one stays in use");
}

/*
 * Destroying the overlay buffer the output shows neither commits a hiding
 * of its own nor waits: the kernel keeps the buffer while it is scanned.
 */
static void
case_destroy_without_commit(
	void)
{
	struct wsi_display_image *first;
	struct wsi_display_image *video;
	VkOverlayPresentZEDBSD present;
	uint64_t sequence;
	unsigned commits;
	unsigned waits;
	VkResult result;

	/* A video frame on the overlay. */
	test_reset();
	first = test_image(GPU_PIXEL_BGRA8888, 0U);
	video = test_image(GPU_PIXEL_NV12, 1U);
	result = display_present_image_sync(&test_lease, first, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "destroy: present");
	memset(&present, 0, sizeof(present));
	present.shown = VK_TRUE;
	present.acquireFenceFd = -1;
	present.srcWidth = 640U;
	present.srcHeight = 360U;
	present.dstWidth = 640U;
	present.dstHeight = 360U;
	present.bufferHandle = (uint64_t)(uintptr_t)video;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &present);
	check(result == VK_SUCCESS, "destroy: shown");

	/* Its destruction asks nothing of the output. */
	commits = node.commits;
	waits = node.waits;
	vkDestroyOverlayBufferZEDBSD(VK_NULL_HANDLE, (uint64_t)(uintptr_t)video);
	check(node.commits == commits, "destroy: no commit of its own");
	check(node.waits == waits, "destroy: no wait");
	check(test_plane.direct_overlay.active == NULL, "destroy: the plane forgets it");
}

/*
 * An overlay the output took off by itself is read from the display events
 * by the next schedule, which stages its state as usual and reports the
 * loss once with VK_SUBOPTIMAL_KHR; the overlay is not refused, and a
 * hiding schedule reports it as well.
 */
static void
case_lost_reported_once(
	void)
{
	struct wsi_display_image *first;
	struct wsi_display_image *video;
	uint64_t sequence;
	VkResult result;

	/* A front; nothing lost yet. */
	test_reset();
	first = test_image(GPU_PIXEL_BGRA8888, 0U);
	video = test_image(GPU_PIXEL_NV12, 1U);
	result = display_present_image_sync(&test_lease, first, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "lost: present");
	result = test_schedule(video);
	check(result == VK_SUCCESS, "lost: nothing lost, nothing reported");
	check(node.queries == 0U, "lost: no event, no query");

	/* The output takes it off: the next schedule reads it, stages and reports. */
	node.lost = 1U;
	result = test_schedule(video);
	check(result == VK_SUBOPTIMAL_KHR, "lost: reported to the next schedule");
	check(node.lost == 0U && node.queries == 1U, "lost: read from the events with one query");
	check(node.acks == 0U, "lost: the overlay call acknowledges no topology");
	check(test_staged() != NULL && test_staged()->image == video, "lost: the state is staged all the same");
	check(test_plane.direct_overlay.failed == VK_SUCCESS, "lost: not a refusal");

	/* Once. */
	result = test_schedule(video);
	check(result == VK_SUCCESS, "lost: reported once");

	/* A hiding schedule reports it as well. */
	node.lost = 1U;
	result = test_hide();
	check(result == VK_SUBOPTIMAL_KHR, "lost: reported to a hiding schedule");
	check(test_staged() != NULL && test_staged()->shown == VK_FALSE, "lost: the hiding is staged");
}

/*
 * A refusal and a loss keep their own reports: the refusal
 * (VK_ERROR_OUT_OF_DATE_KHR, the caller composes the surface from then
 * on) first, the state staged; then the loss (VK_SUBOPTIMAL_KHR).
 */
static void
case_lost_apart_from_refused(
	void)
{
	struct wsi_display_image *first;
	struct wsi_display_image *second;
	struct wsi_display_image *video;
	uint64_t sequence;
	uint64_t ticket;
	VkResult result;

	/* A frame whose overlay the output refuses, and a loss besides. */
	test_reset();
	first = test_image(GPU_PIXEL_BGRA8888, 0U);
	second = test_image(GPU_PIXEL_BGRA8888, 0U);
	video = test_image(GPU_PIXEL_NV12, 1U);
	result = display_present_image_sync(&test_lease, first, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "apart: present");
	result = test_schedule(video);
	check(result == VK_SUCCESS, "apart: schedule");
	node.refuse = ENOSPC;
	ticket = display_primary_ticket(&test_lease);
	result = display_present_primary(&test_lease, second, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U, ticket);
	check(result == VK_SUCCESS, "apart: the primary goes");
	node.refuse = 0;
	node.lost = 1U;

	/* The refusal first, with the state staged; the loss is kept. */
	result = test_schedule(video);
	check(result == VK_ERROR_OUT_OF_DATE_KHR, "apart: the refusal first");
	check(test_staged() != NULL && test_staged()->image == video, "apart: a refused report stages the state");
	check(node.lost == 0U, "apart: the loss was read");

	/* Then the loss, with the state staged. */
	result = test_schedule(video);
	check(result == VK_SUBOPTIMAL_KHR, "apart: then the loss");
	check(test_staged() != NULL && test_staged()->image == video, "apart: staged with the loss");
	result = test_schedule(video);
	check(result == VK_SUCCESS, "apart: each once");
}

/*
 * A commit reports the loss once with the state committed; a commit the
 * output refuses reports the refusal and keeps the loss for the next.
 */
static void
case_lost_by_commit(
	void)
{
	struct wsi_display_image *first;
	struct wsi_display_image *video;
	uint64_t sequence;
	unsigned commits;
	VkResult result;

	/* A front and a loss. */
	test_reset();
	first = test_image(GPU_PIXEL_BGRA8888, 0U);
	video = test_image(GPU_PIXEL_NV12, 1U);
	result = display_present_image_sync(&test_lease, first, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "commit lost: present");
	node.lost = 1U;

	/* A refused commit reports the refusal; the loss waits. */
	node.refuse = EINVAL;
	result = test_commit(video);
	check(result == VK_ERROR_OUT_OF_DATE_KHR, "commit lost: the refusal");
	node.refuse = 0;

	/* The next commit goes and reports the loss. */
	commits = node.commits;
	result = test_commit(video);
	check(result == VK_SUBOPTIMAL_KHR, "commit lost: reported with the commit");
	check(node.commits == commits + 1U, "commit lost: committed");
	check(test_plane.direct_overlay.active == video, "commit lost: the video is the output's");
	result = test_commit(video);
	check(result == VK_SUCCESS, "commit lost: once");
}

/*
 * The acquisition's observation reads the events when the open is
 * POLLPRI-ready, inventories and acknowledges the topology, and keeps a
 * loss either reply told (also one only the acknowledgement's reply tells)
 * for the next overlay call, which then has nothing to query.
 */
static void
case_lost_through_progress(
	void)
{
	struct wsi_display_image *first;
	struct wsi_display_image *video;
	uint64_t sequence;
	unsigned queries;
	VkResult result;

	/* A front, then a topology change with a loss only the acknowledgement tells. */
	test_reset();
	first = test_image(GPU_PIXEL_BGRA8888, 0U);
	video = test_image(GPU_PIXEL_NV12, 1U);
	result = display_present_image_sync(&test_lease, first, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "progress: present");
	node.topology = 2U;
	node.lost = 1U;
	node.lost_on_ack = 1;
	result = display_progress(&test_lease);
	check(result == VK_SUCCESS, "progress: observed");
	check(node.acks == 1U && node.acknowledged == 2U, "progress: the topology acknowledged");
	check(node.lost == 0U, "progress: the acknowledgement's reply told the loss");

	/* The next schedule reports it without asking again. */
	queries = node.queries;
	result = test_schedule(video);
	check(result == VK_SUBOPTIMAL_KHR, "progress: the loss reported to the schedule");
	check(node.queries == queries, "progress: nothing left to query");

	/* The frame made for the state takes it. */
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), display_primary_ticket(&test_lease));
	check(result == VK_SUCCESS, "progress: the staged state presented");

	/* A loss the query tells, with no topology change. */
	node.lost_on_ack = 0;
	node.lost = 1U;
	result = display_progress(&test_lease);
	check(result == VK_SUCCESS && node.lost == 0U, "progress: the query told it");
	result = test_commit(video);
	check(result == VK_SUBOPTIMAL_KHR, "progress: reported to the commit");
	result = test_commit(video);
	check(result == VK_SUCCESS, "progress: once");
}

/*
 * Each scheduled state goes with the primary ticket given after it, in
 * every order of the calls and the commits: a state never moves to an
 * earlier or a later frame.
 */
static void
case_states_keep_their_frames(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	struct wsi_display_image *frames[8];
	uint64_t first;
	uint64_t second;
	unsigned index;
	VkResult result;

	/* A front; images for eight frames. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	for (index = 0U; index < 8U; index++)
		frames[index] = test_image(GPU_PIXEL_BGRA8888, 0U);
	(void)test_front();

	/* Schedule, present and commit in turn. */
	result = test_schedule(video_a);
	check(result == VK_SUCCESS, "order 1: schedule the hole");
	first = display_primary_ticket(&test_lease);
	result = test_present(frames[0], first);
	check(result == VK_SUCCESS && test_named(video_a), "order 1: the first frame carries the video");
	result = test_hide();
	second = display_primary_ticket(&test_lease);
	result = test_present(frames[1], second);
	check(result == VK_SUCCESS && test_named_hidden(), "order 1: the second frame hides it");

	/* Two calls before the first commit: each commit takes its own. */
	(void)test_schedule(video_a);
	first = display_primary_ticket(&test_lease);
	(void)test_hide();
	second = display_primary_ticket(&test_lease);
	result = test_present(frames[2], first);
	check(result == VK_SUCCESS && test_named(video_a), "order 2: the first commit shows, no black");
	result = test_present(frames[3], second);
	check(result == VK_SUCCESS && test_named_hidden(), "order 2: the second commit hides");

	/* The hide first, then the hole. */
	(void)test_hide();
	first = display_primary_ticket(&test_lease);
	(void)test_schedule(video_a);
	second = display_primary_ticket(&test_lease);
	result = test_present(frames[4], first);
	check(result == VK_SUCCESS && test_named_hidden(), "order 3: the first commit hides");
	result = test_present(frames[5], second);
	check(result == VK_SUCCESS && test_named(video_a), "order 3: the second shows with its hole");

	/* Two videos. */
	(void)test_schedule(video_a);
	first = display_primary_ticket(&test_lease);
	(void)test_schedule(video_b);
	second = display_primary_ticket(&test_lease);
	result = test_present(frames[6], first);
	check(result == VK_SUCCESS && test_named(video_a), "order 4: the first frame with its video");
	result = test_present(frames[7], second);
	check(result == VK_SUCCESS && test_named(video_b), "order 4: the second frame with its video");
	check(test_plane.direct_overlay.queued == 0U, "order 4: nothing left queued");
	check(video_b->holds == 1U, "order 4: the shown video is held once");
}

/*
 * A commit of the video alone at another place (or a hide) changes nothing
 * while a scheduled state waits for its primary, and goes once that was
 * presented.
 */
static void
case_commit_waits_for_the_state(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	uint64_t ticket;
	unsigned commits;
	VkResult result;

	/* A front and a scheduled hole not presented yet. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video_a);
	ticket = display_primary_ticket(&test_lease);

	/* The commit alone, shown elsewhere or hiding, waits. */
	commits = node.commits;
	result = test_commit_at(video_b, 8U, VK_TRUE);
	check(result == VK_NOT_READY, "order 5: a shown commit elsewhere waits");
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &(VkOverlayPresentZEDBSD){ .shown = VK_FALSE, .acquireFenceFd = -1 });
	check(result == VK_NOT_READY, "order 5: a hiding commit waits");
	check(node.commits == commits, "order 5: no request");
	check(test_plane.direct_overlay.queued == 1U && test_staged()->image == video_a, "order 5: the state unchanged");
	check(video_b->holds == 0U, "order 5: the newer picture not held");

	/* The frame presented, the newest picture goes. */
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	check(result == VK_SUCCESS && test_named(video_a), "order 5: the frame takes its video");
	result = test_commit(video_b);
	check(result == VK_SUCCESS && test_named(video_b), "order 5: then the newest alone");
}

/*
 * A primary present that fails drops the states made for it, so they do
 * not go with a later frame.
 */
static void
case_failed_present_drops_its_state(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	uint64_t first;
	uint64_t second;
	unsigned presents;
	unsigned commits;
	uint64_t sequence;
	VkResult result;

	/* A frame with a state fails to commit (a busy output, not a refusal). */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video_a);
	first = display_primary_ticket(&test_lease);
	node.refuse = EBUSY;
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), first);
	node.refuse = 0;
	check(result != VK_SUCCESS, "order 6: the present fails");
	check(test_plane.direct_overlay.queued == 0U && video_a->holds == 0U, "order 6: its state dropped");
	check(test_query() == VK_SUCCESS, "order 6: no refusal");

	/* The next frame without a state is an ordinary selection. */
	second = display_primary_ticket(&test_lease);
	presents = node.presents;
	commits = node.commits;
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), second);
	check(result == VK_SUCCESS && node.presents == presents + 1U && node.commits == commits, "order 6: the next frame alone");

	/* A present refused before the output is asked drops its state as refused. */
	(void)test_schedule(video_b);
	first = display_primary_ticket(&test_lease);
	result = display_present_primary(&test_lease, test_image(GPU_PIXEL_BGRA8888, 0U), VK_PRESENT_MODE_MAILBOX_KHR, &sequence, -1, 0U, first);
	check(result == VK_ERROR_INITIALIZATION_FAILED, "order 6: a mode the output has not");
	check(test_plane.direct_overlay.queued == 0U && video_b->holds == 0U, "order 6: dropped before the commit");
	check(test_query() == VK_ERROR_OUT_OF_DATE_KHR, "order 6: reported as refused");
}

/*
 * A refused state: the primary goes alone where the plane already shows the
 * state's place, and is not shown otherwise; either way the present
 * succeeds and the refusal is reported once.
 */
static void
case_refused_frame_alone_or_held(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	struct wsi_display_image *alone;
	struct wsi_display_image *held;
	uint64_t first;
	uint64_t second;
	unsigned presents;
	VkResult result;

	/* The plane shows the video below the primary. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_placed();

	/* A state at the same place refused: the desktop goes over the earlier picture. */
	(void)test_schedule(video_a);
	first = display_primary_ticket(&test_lease);
	(void)test_schedule(video_b);
	second = display_primary_ticket(&test_lease);
	node.refuse = ENOSPC;
	presents = node.presents;
	alone = test_image(GPU_PIXEL_BGRA8888, 0U);
	result = test_present(alone, first);
	check(result == VK_SUCCESS && node.presents == presents + 1U && test_plane.front == alone, "order 7: same place, the desktop alone");
	node.refuse = 0;
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), second);
	check(result == VK_SUCCESS && test_named(video_b), "order 7: the next frame decides for itself");
	check(test_query() == VK_ERROR_OUT_OF_DATE_KHR, "order 7: the refusal once");
	check(test_query() == VK_SUCCESS, "order 7: then the capabilities");

	/* A state at another place refused: nothing shown, the frame before stays. */
	(void)test_schedule_at(video_a, 64U);
	first = display_primary_ticket(&test_lease);
	node.refuse = ENOSPC;
	presents = node.presents;
	held = test_plane.front;
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), first);
	check(result == VK_SUCCESS && node.presents == presents && test_plane.front == held, "order 7: another place, nothing shown");
	check(test_query() == VK_ERROR_OUT_OF_DATE_KHR, "order 7: reported");
	check(video_a->holds == 0U, "order 7: the refused video free");
}

/*
 * A refusal reported to a later schedule: the state of that call is staged
 * all the same and goes with its frame.
 */
static void
case_refused_then_scheduled(
	void)
{
	struct wsi_display_image *video;
	uint64_t first;
	uint64_t second;
	VkResult result;

	/* A refused frame. */
	test_reset();
	video = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video);
	first = display_primary_ticket(&test_lease);
	node.refuse = ENOSPC;
	(void)test_present(test_image(GPU_PIXEL_BGRA8888, 0U), first);
	node.refuse = 0;

	/* The next state reports it and is staged. */
	result = test_schedule(video);
	check(result == VK_ERROR_OUT_OF_DATE_KHR, "order 8: reported to the schedule");
	check(test_plane.direct_overlay.queued == 1U, "order 8: and staged");
	second = display_primary_ticket(&test_lease);
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), second);
	check(result == VK_SUCCESS && test_named(video), "order 8: its frame carries it");
}

/*
 * A plane the output took off before the refusal, not yet read from the
 * events: the commit reads it first and does not show the primary alone.
 */
static void
case_refused_after_lost(
	void)
{
	struct wsi_display_image *video;
	struct wsi_display_image *held;
	uint64_t ticket;
	unsigned presents;
	VkResult result;

	/* The plane shows the video; the same place is scheduled again. */
	test_reset();
	video = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_placed();
	(void)test_schedule(video);
	ticket = display_primary_ticket(&test_lease);

	/* The output takes the plane off, then refuses the state. */
	node.lost = 1U;
	node.refuse = ENOSPC;
	presents = node.presents;
	held = test_plane.front;
	alarm(10U);
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	alarm(0U);
	check(node.lost == 0U, "lost refusal: the event read by the commit");
	check(result == VK_SUCCESS && node.presents == presents && test_plane.front == held, "lost refusal: the primary not shown alone");
}

/* A refused hiding state: the primary goes, and nothing is reported. */
static void
case_refused_hide(
	void)
{
	uint64_t ticket;
	unsigned presents;
	VkResult result;

	/* The plane shows; the hide is refused. */
	test_reset();
	(void)test_front();
	(void)test_placed();
	(void)test_hide();
	ticket = display_primary_ticket(&test_lease);
	node.refuse = EINVAL;
	presents = node.presents;
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	check(result == VK_SUCCESS && node.presents == presents + 1U, "refused hide: the primary shown");
	check(test_query() == VK_SUCCESS, "refused hide: nothing reported");
}

/* A stale lease is the output's failure, not a refusal of the overlay. */
static void
case_stale_is_no_refusal(
	void)
{
	struct wsi_display_image *video;
	uint64_t ticket;
	VkResult result;

	/* The commit finds the lease stale. */
	test_reset();
	video = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video);
	ticket = display_primary_ticket(&test_lease);
	node.refuse = ESTALE;
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	check(result == VK_ERROR_OUT_OF_DATE_KHR, "stale: out of date");
	check(test_query() == VK_SUCCESS, "stale: no overlay refusal");
	check(video->holds == 0U, "stale: the video free");
}

/*
 * A buffer destroyed while its state waits: the hold goes once, and the
 * commit that takes the state treats it as refused.
 */
static void
case_destroyed_before_taken(
	void)
{
	struct wsi_display_image *video;
	uint64_t ticket;
	unsigned commits;
	unsigned presents;
	VkResult result;

	/* A scheduled state, then its buffer goes. */
	test_reset();
	video = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video);
	ticket = display_primary_ticket(&test_lease);
	vkDestroyOverlayBufferZEDBSD(VK_NULL_HANDLE, (uint64_t)(uintptr_t)video);
	check(test_staged() != NULL && test_staged()->dead != VK_FALSE && test_staged()->image == NULL, "destroyed: the state is dead");

	/* The commit asks nothing and refuses it. */
	commits = node.commits;
	presents = node.presents;
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	check(result == VK_SUCCESS && node.commits == commits && node.presents == presents, "destroyed: refused without the output");
	check(test_plane.direct_overlay.queued == 0U, "destroyed: the place free");
	check(test_query() == VK_ERROR_OUT_OF_DATE_KHR, "destroyed: reported");
}

/*
 * The states are bounded: with no present, the ninth is refused and holds
 * nothing; the same ticket scheduled twice keeps the later state only; the
 * plane's release gives every hold back.
 */
static void
case_states_full_and_replaced(
	void)
{
	struct wsi_display_image *videos[9];
	unsigned index;
	uint32_t held;
	VkResult result;
	VkResult status;

	/* Eight states, one per ticket. */
	test_reset();
	for (index = 0U; index < 9U; index++)
		videos[index] = test_image(GPU_PIXEL_NV12, 1U);
	for (index = 0U; index < 8U; index++) {
		result = test_schedule(videos[index]);
		check(result == VK_SUCCESS, "full: scheduled");
		(void)display_primary_ticket(&test_lease);
	}

	/* The ninth finds no place. */
	result = test_schedule(videos[8]);
	check(result == VK_ERROR_OUT_OF_HOST_MEMORY, "full: the ninth refused");
	check(videos[8]->holds == 0U, "full: nothing held for it");
	held = 0U;
	for (index = 0U; index < 8U; index++)
		held += videos[index]->holds;
	check(held == 8U, "full: the eight stay held");

	/* The final release gives them back. */
	test_lease.references = 1U;
	test_plane.references = 1U;
	test_connection.references = 1U;
	display_connections = &test_connection;
	status = display_release_native(&test_lease);
	check(status == VK_SUCCESS, "full: released");
	held = 0U;
	for (index = 0U; index < 8U; index++)
		held += videos[index]->holds;
	check(held == 0U, "full: every hold back");

	/* The same ticket twice keeps the later one. */
	test_reset();
	(void)test_schedule(videos[0]);
	(void)test_schedule(videos[1]);
	check(test_plane.direct_overlay.queued == 1U && test_staged()->image == videos[1], "replaced: the later state only");
	check(videos[0]->holds == 0U && videos[1]->holds == 1U, "replaced: the earlier hold back");
}

/* The query thread's turn and what it saw, shared by atomics. */
struct test_race {
	unsigned go;
	unsigned done;
	unsigned stop;
	VkResult first;
};

/*
 * A query that runs while the commit refuses the state sees the refusal
 * before it sees every state decided, and exactly once.
 */
static void
case_query_races_refusal(
	void)
{
	struct wsi_display_image *video;
	struct wsi_display_image *frame;
	struct test_race race;
	pthread_t thread;
	uint64_t ticket;
	unsigned round;
	unsigned lost_first;
	unsigned again;
	int error;
	int log_saved;
	int log_none;

	/* One thread queries in turns with the commits. */
	test_reset();
	video = test_image(GPU_PIXEL_NV12, 1U);
	frame = test_image(GPU_PIXEL_BGRA8888, 0U);
	(void)test_front();
	memset(&race, 0, sizeof(race));
	error = pthread_create(&thread, NULL, test_query_thread, &race);
	check(error == 0, "race: thread");
	if (error != 0)
		return;

	/* Each round logs a refusal: the lines are thrown away while the rounds run. */
	log_saved = dup(2);
	log_none = open("/dev/null", O_WRONLY);
	if (log_saved >= 0 && log_none >= 0)
		(void)dup2(log_none, 2);

	/* A refused commit each round while the thread queries. */
	lost_first = 0U;
	again = 0U;
	for (round = 0U; round < 200000U; round++) {
		(void)test_schedule(video);
		ticket = display_primary_ticket(&test_lease);
		node.refuse = ENOSPC;
		portable_atomic_store(&race.go, round + 1U, PORTABLE_RELEASE);
		(void)test_present(frame, ticket);
		while (portable_atomic_load(&race.done, PORTABLE_ACQUIRE) != round + 1U)
			(void)sched_yield();
		if (race.first != VK_ERROR_OUT_OF_DATE_KHR)
			lost_first++;
		if (test_query() != VK_SUCCESS)
			again++;
	}
	portable_atomic_store(&race.stop, 1U, PORTABLE_RELEASE);
	(void)pthread_join(thread, NULL);

	/* The log goes where it went. */
	if (log_saved >= 0 && log_none >= 0)
		(void)dup2(log_saved, 2);
	if (log_saved >= 0)
		(void)close(log_saved);
	if (log_none >= 0)
		(void)close(log_none);

	check(lost_first == 0U, "race: the refusal before the decision");
	check(again == 0U, "race: exactly once");
}

/* Queries until the answer is not VK_NOT_READY, each time the main thread gives a turn. */
static void *
test_query_thread(
	void *argument)
{
	struct test_race *race;
	unsigned turn;
	unsigned spins;
	VkResult result;

	race = argument;
	turn = 0U;
	spins = 0U;
	while (portable_atomic_load(&race->stop, PORTABLE_ACQUIRE) == 0U) {
		/* The main thread's turn: it may share the processor. */
		if (portable_atomic_load(&race->go, PORTABLE_ACQUIRE) == turn) {
			test_spin(&spins);
			continue;
		}
		turn++;

		/* The first decided answer. */
		do {
			result = test_query();
			if (result == VK_NOT_READY)
				test_spin(&spins);
		} while (result == VK_NOT_READY);
		race->first = result;
		portable_atomic_store(&race->done, turn, PORTABLE_RELEASE);
	}

	return NULL;
}

/*
 * A commit of the video alone answers VK_NOT_READY, asking nothing of the
 * output, while a lock is held elsewhere; it asks once without waiting
 * whether the record before is on the screen; and it keeps a refusal for a
 * commit that goes.
 */
static void
case_commit_does_not_wait(
	void)
{
	struct wsi_display_image *video;
	unsigned commits;
	unsigned waits;
	VkResult result;

	/* A front; a present or a commit holds a lock. */
	test_reset();
	video = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	commits = node.commits;
	pthread_mutex_lock(&display_mutex);
	alarm(10U);
	result = test_commit(video);
	alarm(0U);
	pthread_mutex_unlock(&display_mutex);
	check(result == VK_NOT_READY && node.commits == commits, "busy: a present in flight");
	pthread_mutex_lock(&display_overlay_mutex);
	alarm(10U);
	result = test_commit(video);
	alarm(0U);
	pthread_mutex_unlock(&display_overlay_mutex);
	check(result == VK_NOT_READY && node.commits == commits, "busy: a commit in flight");
	check(pthread_mutex_trylock(&display_mutex) == 0, "busy: display_mutex let go");
	pthread_mutex_unlock(&display_mutex);

	/* A record not on the screen yet: asked once, not waited for. */
	node.adopt_on_wait = 0;
	result = test_commit(video);
	check(result == VK_SUCCESS, "busy: the first record");
	commits = node.commits;
	waits = node.waits;
	result = test_commit(video);
	check(result == VK_NOT_READY && node.commits == commits && node.waits == waits + 1U, "busy: the record not shown yet");
	node.adopted = node.sequence;
	result = test_commit(video);
	check(result == VK_SUCCESS && node.commits == commits + 1U, "busy: then committed");

	/* A refusal kept while a record waits is not taken by a commit that does not go. */
	test_reset();
	video = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video);
	node.refuse = ENOSPC;
	(void)test_present(test_image(GPU_PIXEL_BGRA8888, 0U), display_primary_ticket(&test_lease));
	node.refuse = 0;
	node.adopt_on_wait = 0;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &(VkOverlayPresentZEDBSD){ .shown = VK_FALSE, .acquireFenceFd = -1 });
	check(result == VK_SUCCESS, "busy: a hide record");
	result = test_commit(video);
	check(result == VK_NOT_READY, "busy: not ready over the refusal");
	node.adopted = node.sequence;
	result = test_commit(video);
	check(result == VK_ERROR_OUT_OF_DATE_KHR, "busy: then the refusal");
	result = test_commit(video);
	check(result == VK_SUCCESS, "busy: once");
}

/*
 * A buffer's in-use question asks nothing while a lock is held elsewhere:
 * it answers "in use", or "free" for a buffer nothing holds when the overlay
 * mutex is the busy one; while the kernel is asked, the mutex is free.
 */
static void
case_in_use_does_not_wait(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	struct wsi_display_image *video_c;
	uint64_t handle;
	unsigned waits;
	VkBool32 in_use;
	VkResult result;

	/* The first video replaced by the second, not yet adopted. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	video_c = test_image(GPU_PIXEL_NV12, 1U);
	handle = (uint64_t)(uintptr_t)video_a;
	(void)test_front();
	result = test_commit(video_a);
	check(result == VK_SUCCESS, "in use: first");
	result = test_commit(video_b);
	check(result == VK_SUCCESS, "in use: second");
	node.adopt_on_wait = 0;
	node.adopted = node.sequence;

	/* A present or a commit holds a lock: in use, and the kernel is not asked. */
	waits = node.waits;
	pthread_mutex_lock(&display_overlay_mutex);
	alarm(10U);
	in_use = vkOverlayBufferInUseZEDBSD(VK_NULL_HANDLE, handle);
	alarm(0U);
	pthread_mutex_unlock(&display_overlay_mutex);
	check(in_use == VK_TRUE && node.waits == waits, "in use: the overlay mutex held");
	pthread_mutex_lock(&display_overlay_mutex);
	alarm(10U);
	in_use = vkOverlayBufferInUseZEDBSD(VK_NULL_HANDLE, (uint64_t)(uintptr_t)video_c);
	alarm(0U);
	pthread_mutex_unlock(&display_overlay_mutex);
	check(in_use == VK_FALSE && node.waits == waits, "in use: a buffer nothing holds, the overlay mutex held");
	pthread_mutex_lock(&display_mutex);
	alarm(10U);
	in_use = vkOverlayBufferInUseZEDBSD(VK_NULL_HANDLE, handle);
	alarm(0U);
	pthread_mutex_unlock(&display_mutex);
	check(in_use == VK_TRUE && node.waits == waits, "in use: display_mutex held");

	/* Free: the kernel is asked with the overlay mutex free, and the buffer comes back. */
	node.wait_free = 0;
	in_use = vkOverlayBufferInUseZEDBSD(VK_NULL_HANDLE, handle);
	check(in_use == VK_FALSE && node.waits == waits + 1U, "in use: then free");
	check(node.wait_free != 0, "in use: the kernel asked with the overlay mutex free");
}

/*
 * A record that has not reached the screen is waited for by asking again only
 * so long; then the commit goes to the output, whose error is reported.
 */
static void
case_stuck_record_is_committed_over(
	void)
{
	struct wsi_display_image *video;
	unsigned commits;
	uint64_t ticket;
	VkResult result;

	/* A state its frame carried, which the output does not show. */
	test_reset();
	video = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	node.adopt_on_wait = 0;
	(void)test_schedule(video);
	ticket = display_primary_ticket(&test_lease);
	(void)test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	commits = node.commits;
	result = test_commit(video);
	check(result == VK_NOT_READY && node.commits == commits, "stuck: a frame's record waited for");

	/* Past the limit the commit goes, and its record is waited for in turn. */
	test_pass_limit();
	result = test_commit(video);
	check(result == VK_SUCCESS && node.commits == commits + 1U, "stuck: committed past the limit");
	result = test_commit(video);
	check(result == VK_NOT_READY && node.commits == commits + 1U, "stuck: the new record waited for");

	/* The output judges the record and fails: the caller composes. */
	test_pass_limit();
	node.refuse = EIO;
	result = test_commit(video);
	check(result == VK_ERROR_DEVICE_LOST && node.commits == commits + 2U, "stuck: the output's failure reported");
}

/*
 * An output that adopts no record in time shows a video a few times a
 * second: the third commit past the limit in a row is refused, and a record
 * found on the screen starts the count again.
 */
static void
case_stuck_over_and_over_refused(
	void)
{
	struct wsi_display_image *video;
	unsigned commits;
	uint64_t ticket;
	VkResult result;
	unsigned round;

	/* A state its frame carried, which the output does not show. */
	test_reset();
	video = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	node.adopt_on_wait = 0;
	(void)test_schedule(video);
	ticket = display_primary_ticket(&test_lease);
	(void)test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	commits = node.commits;

	/* Two commits past the limit go; the third is refused and commits nothing. */
	for (round = 0U; round < 2U; round++) {
		test_pass_limit();
		result = test_commit(video);
		check(result == VK_SUCCESS, "stalls: the first two go on");
	}
	test_pass_limit();
	result = test_commit(video);
	check(result == VK_ERROR_OUT_OF_DATE_KHR && node.commits == commits + 2U, "stalls: the third is refused");

	/* The count starts anew after the refusal. */
	result = test_commit(video);
	check(result == VK_SUCCESS && node.commits == commits + 3U, "stalls: counted anew after it");

	/* One stall, then a record found on the screen, then two more stalls go on. */
	node.adopt_on_wait = 1;
	result = test_commit(video);
	check(result == VK_SUCCESS && node.commits == commits + 4U, "stalls: a record on the screen");
	node.adopt_on_wait = 0;
	for (round = 0U; round < 2U; round++) {
		test_pass_limit();
		result = test_commit(video);
		check(result == VK_SUCCESS, "stalls: counted from the record on the screen");
	}
}

/*
 * A newer picture at the waiting state's place is taken into it, with
 * nothing asked of the output, also while a present holds display_mutex;
 * the picture it replaces is let go once, and the frames show each the
 * newest they were given.
 */
static void
case_waiting_state_takes_the_picture(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	struct wsi_display_image *video_c;
	uint64_t first;
	uint64_t second;
	unsigned commits;
	VkResult result;

	/* A scheduled hole not presented yet. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	video_c = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video_a);
	first = display_primary_ticket(&test_lease);

	/* The newer picture takes its place. */
	commits = node.commits;
	result = test_commit(video_b);
	check(result == VK_SUCCESS && node.commits == commits, "newer: taken without a request");
	check(test_plane.direct_overlay.queued == 1U && test_staged()->image == video_b, "newer: the state names it");
	check(video_a->holds == 0U && video_b->holds == 1U, "newer: the replaced one let go once");

	/* A present in flight does not stop it. */
	pthread_mutex_lock(&display_mutex);
	alarm(10U);
	result = test_commit(video_c);
	alarm(0U);
	pthread_mutex_unlock(&display_mutex);
	check(result == VK_SUCCESS && video_b->holds == 0U && video_c->holds == 1U, "newer: during a present");

	/* The same picture again keeps one hold. */
	result = test_commit(video_c);
	check(result == VK_SUCCESS && video_c->holds == 1U, "newer: the same one held once");

	/* The frame shows the newest. */
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), first);
	check(result == VK_SUCCESS && test_named(video_c), "newer: the frame carries it");
	check(video_c->holds == 1U && test_plane.direct_overlay.queued == 0U, "newer: then the record holds it");

	/* Two frames waiting: the newest state takes it, the earlier frame its own. */
	(void)test_schedule(video_a);
	first = display_primary_ticket(&test_lease);
	(void)test_schedule(video_b);
	second = display_primary_ticket(&test_lease);
	result = test_commit(video_c);
	check(result == VK_SUCCESS && video_b->holds == 0U, "newer: into the later state");
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), first);
	check(result == VK_SUCCESS && test_named(video_a), "newer: the earlier frame with its own");
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), second);
	check(result == VK_SUCCESS && test_named(video_c), "newer: the later with the newest");
	check(video_a->holds == 0U && video_b->holds == 0U && video_c->holds == 1U, "newer: only the shown one held");

	/* A hide for the same frame lets the taken picture go once. */
	(void)test_schedule(video_a);
	(void)test_commit(video_b);
	(void)test_hide();
	check(video_a->holds == 0U && video_b->holds == 0U && test_plane.direct_overlay.queued == 1U, "newer: a hide after it");

	/* The plane's final release gives it back once. */
	(void)test_schedule(video_a);
	(void)test_commit(video_b);
	test_lease.references = 1U;
	test_plane.references = 1U;
	test_connection.references = 1U;
	display_connections = &test_connection;
	check(display_release_native(&test_lease) == VK_SUCCESS, "newer: released");
	check(video_a->holds == 0U && video_b->holds == 0U && video_c->holds == 0U, "newer: every hold back");
}

/*
 * The waiting state is left as it is for a picture elsewhere, a fence not
 * done, a busy overlay, a destroyed buffer, or a refusal or a loss still to
 * be told.
 */
static void
case_waiting_state_kept(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	VkOverlayPresentZEDBSD present;
	uint64_t first;
	VkResult result;

	/* A scheduled hole not presented yet. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video_a);
	(void)display_primary_ticket(&test_lease);

	/* Another destination, side or part of the picture. */
	result = test_commit_at(video_b, 8U, VK_TRUE);
	check(result == VK_NOT_READY, "kept state: another place");
	result = test_commit_at(video_b, 0U, VK_FALSE);
	check(result == VK_NOT_READY, "kept state: above the primary");
	memset(&present, 0, sizeof(present));
	present.bufferHandle = (uint64_t)(uintptr_t)video_b;
	present.shown = VK_TRUE;
	present.belowPrimary = VK_TRUE;
	present.acquireFenceFd = -1;
	present.srcWidth = 320U;
	present.srcHeight = 360U;
	present.dstWidth = 640U;
	present.dstHeight = 360U;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &present);
	check(result == VK_NOT_READY, "kept state: another part");

	/* A frame still being written, and a busy overlay. */
	present.srcWidth = 640U;
	present.acquireFenceFd = 100;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &present);
	check(result == VK_NOT_READY, "kept state: the fence not done");
	pthread_mutex_lock(&display_overlay_mutex);
	alarm(10U);
	result = test_commit(video_b);
	alarm(0U);
	pthread_mutex_unlock(&display_overlay_mutex);
	check(result == VK_NOT_READY, "kept state: the overlay busy");
	check(test_staged()->image == video_a && video_a->holds == 1U && video_b->holds == 0U, "kept state: unchanged");

	/* A hide with the same rectangles is no picture: it waits for the state's frame. */
	present.shown = VK_FALSE;
	present.bufferHandle = 0U;
	present.acquireFenceFd = -1;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &present);
	check(result == VK_NOT_READY && test_staged()->image == video_a && video_a->holds == 1U, "kept state: a hide with the rectangles");

	/* A waiting hide with rectangles takes no picture. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_placed();
	result = vkScheduleOverlayZEDBSD(VK_NULL_HANDLE, &present);
	check(result == VK_SUCCESS && test_staged()->shown == VK_FALSE, "kept state: a hide scheduled");
	result = test_commit(video_b);
	check(result == VK_NOT_READY && video_b->holds == 0U, "kept state: a hide keeps no picture");

	/* A destroyed buffer's state is refused with its frame. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video_a);
	(void)display_primary_ticket(&test_lease);
	vkDestroyOverlayBufferZEDBSD(VK_NULL_HANDLE, (uint64_t)(uintptr_t)video_a);
	result = test_commit(video_b);
	check(result == VK_NOT_READY && video_b->holds == 0U, "kept state: a destroyed one");

	/* A lost overlay is told first. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video_a);
	node.lost = 1U;
	result = test_commit(video_b);
	check(result == VK_NOT_READY && video_b->holds == 0U, "kept state: a loss to tell");

	/* A refusal is told first. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video_a);
	first = display_primary_ticket(&test_lease);
	(void)test_schedule(video_a);
	(void)display_primary_ticket(&test_lease);
	node.refuse = ENOSPC;
	(void)test_present(test_image(GPU_PIXEL_BGRA8888, 0U), first);
	node.refuse = 0;
	result = test_commit(video_b);
	check(result == VK_NOT_READY && video_b->holds == 0U, "kept state: a refusal to tell");
}

/* The commit the other thread makes while a primary commit waits, and its answer. */
static struct wsi_display_image *test_late_image;
static VkResult test_late_result;

/* Commits the video alone from inside a wait of the output. */
static void
test_commit_in_wait(
	void)
{
	test_late_result = test_commit(test_late_image);
}

/*
 * A primary commit with a scheduled state waits for the record before and
 * only then takes the state: a picture that comes during that wait is the
 * one the frame shows.
 */
static void
case_taken_after_the_record_before(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	struct wsi_display_image *video_c;
	uint64_t ticket;
	unsigned commits;
	VkResult result;

	/* On the plane, then a video-only record not on the screen yet. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	video_c = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_placed();
	node.adopt_on_wait = 0;
	result = test_commit(video_a);
	check(result == VK_SUCCESS, "late: the record before");

	/* The next frame's state; a newer picture while the record is waited for. */
	(void)test_schedule(video_b);
	ticket = display_primary_ticket(&test_lease);
	node.adopt_on_wait = 1;
	test_late_image = video_c;
	test_late_result = VK_INCOMPLETE;
	node.during_wait = test_commit_in_wait;
	commits = node.commits;
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	check(result == VK_SUCCESS && test_late_result == VK_SUCCESS, "late: taken during the wait");
	check(node.commits == commits + 1U && test_named(video_c), "late: the frame carries it");
	check(video_b->holds == 0U, "late: the replaced one let go");
}

/*
 * A frame that fails around its ticket leaves no buffer held: before the
 * ticket the state with the swapped picture waits on and the next frame's
 * state replaces it; after the ticket it is dropped as refused and told once.
 */
static void
case_swapped_before_the_ticket_fails(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	struct wsi_display_image *video_c;
	uint64_t ticket;
	VkResult result;

	/* No ticket was given: the present failed before it. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	video_c = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_placed();
	(void)test_schedule(video_a);
	result = test_commit(video_b);
	check(result == VK_SUCCESS && video_a->holds == 0U && video_b->holds == 1U, "failed: swapped with no ticket yet");
	(void)test_schedule(video_c);
	check(video_b->holds == 0U && video_c->holds == 1U && test_plane.direct_overlay.queued == 1U, "failed: the next frame's state replaces it");
	ticket = display_primary_ticket(&test_lease);
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	check(result == VK_SUCCESS && test_named(video_c), "failed: the next frame shows its own");
	check(video_a->holds == 0U && video_b->holds == 0U && video_c->holds == 1U, "failed: only the shown one held");

	/* The ticket was given, then the frame skipped. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_placed();
	(void)test_schedule(video_a);
	ticket = display_primary_ticket(&test_lease);
	result = test_commit(video_b);
	check(result == VK_SUCCESS, "skipped: swapped");
	display_primary_skip(&test_lease, ticket, VK_ERROR_SURFACE_LOST_KHR);
	check(video_a->holds == 0U && video_b->holds == 0U && test_plane.direct_overlay.queued == 0U, "skipped: every hold back");
	result = test_query();
	check(result == VK_ERROR_OUT_OF_DATE_KHR, "skipped: told as refused");
	result = test_query();
	check(result == VK_SUCCESS, "skipped: told once");
}

/* A refusal of the frame that took a swapped picture lets its hold go once. */
static void
case_swapped_state_refused(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	uint64_t ticket;
	VkResult result;

	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_placed();
	(void)test_schedule(video_a);
	ticket = display_primary_ticket(&test_lease);
	result = test_commit(video_b);
	check(result == VK_SUCCESS, "swapped refused: swapped");
	node.refuse = ENOSPC;
	(void)test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	node.refuse = 0;
	result = test_query();
	check(result == VK_ERROR_OUT_OF_DATE_KHR, "swapped refused: told");
	check(video_a->holds == 0U && video_b->holds == 0U, "swapped refused: every hold back");
}

/*
 * The swapped pictures of a window are told in one line, never more often;
 * the states primary commits took are counted beside them, and the last
 * window goes with the plane.
 */
static void
case_swaps_logged(
	void)
{
	struct wsi_display_image *video_a;
	struct wsi_display_image *video_b;
	struct wsi_display_image *video_c;
	uint64_t ticket;
	unsigned lines;
	unsigned index;

	/* Many swaps in a young window: nothing written. */
	test_reset();
	video_a = test_image(GPU_PIXEL_NV12, 1U);
	video_b = test_image(GPU_PIXEL_NV12, 1U);
	video_c = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_front();
	(void)test_schedule(video_a);
	ticket = display_primary_ticket(&test_lease);
	test_log_begin();
	for (index = 0U; index < 100U; index++)
		(void)test_commit((index & 1U) == 0U ? video_b : video_c);
	(void)test_commit(video_c);
	lines = test_log_end(NULL);
	check(lines == 0U, "swaps: a young window is silent");
	check(test_plane.direct_overlay.swapped == 100U, "swaps: each old picture counted, the same one not");

	/* The window over, the frame's commit tells it, the taken state with it. */
	test_plane.direct_overlay.counted_ns -= 6000000000ULL;
	test_log_begin();
	(void)test_present(test_image(GPU_PIXEL_BGRA8888, 0U), ticket);
	lines = test_log_end("WSI OVERLAY swapped=100 taken=1 ms=6");
	check(lines == 1U, "swaps: one line with the counts");
	check(test_plane.direct_overlay.swapped == 0U && test_plane.direct_overlay.counted_ns == 0U, "swaps: a new window");

	/* The next swaps at once write nothing. */
	(void)test_schedule(video_a);
	(void)display_primary_ticket(&test_lease);
	test_log_begin();
	(void)test_commit(video_b);
	(void)test_commit(video_c);
	lines = test_log_end(NULL);
	check(lines == 0U, "swaps: not a second line at once");

	/* A window with no swap is not told. */
	test_plane.direct_overlay.swapped = 0U;
	test_plane.direct_overlay.counted_ns -= 6000000000ULL;
	test_log_begin();
	(void)test_commit(video_c);
	lines = test_log_end(NULL);
	check(lines == 0U, "swaps: nothing to tell is silent");

	/* The plane's release tells the last window. */
	(void)test_commit(video_b);
	test_lease.references = 1U;
	test_plane.references = 1U;
	test_connection.references = 1U;
	display_connections = &test_connection;
	test_log_begin();
	(void)display_release_native(&test_lease);
	lines = test_log_end("WSI OVERLAY swapped=1 ");
	check(lines == 1U, "swaps: the last window with the plane");
}

/* The pipe standard error goes into while a case reads the lines written, and the one it replaced. */
static int test_log_pipe[2];
static int test_log_saved;

/* Sends standard error into a pipe. */
static void
test_log_begin(
	void)
{
	int status;

	status = pipe(test_log_pipe);
	check(status == 0, "log: a pipe");
	(void)fcntl(test_log_pipe[0], F_SETFL, O_NONBLOCK);
	fflush(stderr);
	test_log_saved = dup(2);
	(void)dup2(test_log_pipe[1], 2);
}

/*
 * Gives standard error back and counts the WSI OVERLAY swapped lines
 * written, only those starting with expected when one is given.
 */
static unsigned
test_log_end(
	const char *expected)
{
	char text[4096];
	char *line;
	ssize_t length;
	unsigned lines;
	int differs;

	(void)dup2(test_log_saved, 2);
	close(test_log_saved);
	close(test_log_pipe[1]);
	length = read(test_log_pipe[0], text, sizeof(text) - 1U);
	close(test_log_pipe[0]);
	if (length < 0)
		length = 0;
	text[length] = '\0';

	lines = 0U;
	for (line = strstr(text, "WSI OVERLAY swapped="); line != NULL; line = strstr(line + 1, "WSI OVERLAY swapped=")) {
		differs = 0;
		if (expected != NULL)
			differs = strncmp(line, expected, strlen(expected));
		if (differs == 0)
			lines++;
	}

	/* Succeeded: the lines counted. */
	return lines;
}

/*
 * One turn of a busy wait: the processor is given away now and then, so that
 * the other thread runs on a single processor too, without making the waits
 * too seldom to meet the race.
 */
static void
test_spin(
	unsigned *spins)
{
	(*spins)++;
	if (*spins % 256U == 0U)
		(void)sched_yield();
}

/* Lets more time pass than a record is waited for. */
static void
test_pass_limit(
	void)
{
	struct timespec time;

	time.tv_sec = 0;
	time.tv_nsec = (long)DISPLAY_OVERLAY_STUCK_NS + 10000000L;
	while (nanosleep(&time, &time) != 0 && errno == EINTR)
		;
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

/* Starts a fresh claim with one overlay plane on a simulated node. */
static void
test_reset(
	void)
{
	/* The node, with no record yet. */
	memset(&node, 0, sizeof(node));
	node.adopt_on_wait = 1;

	/* The claim of a 1080p output with one overlay plane. */
	memset(&test_plane, 0, sizeof(test_plane));
	memset(&test_lease, 0, sizeof(test_lease));
	memset(&test_connection, 0, sizeof(test_connection));
	memset(&test_surface, 0, sizeof(test_surface));
	memset(&test_mode, 0, sizeof(test_mode));
	test_connection.fd = 7;
	test_plane.connection = &test_connection;
	test_plane.identifier = 1U;
	test_plane.generation = 1U;
	test_plane.overlay_count = 1U;
	test_plane.completion_fd = -1;
	test_mode.parameters.refreshRate = 60000U;
	test_surface.display_mode = &test_mode;
	test_lease.surface = &test_surface;
	test_lease.plane = &test_plane;
	test_lease.identifier = 1U;
	test_lease.generation = 1U;

	/* The display, device and context the acquisition's observation reads. */
	memset(&test_display, 0, sizeof(test_display));
	memset(&test_physical, 0, sizeof(test_physical));
	memset(&test_device, 0, sizeof(test_device));
	memset(&test_context, 0, sizeof(test_context));
	test_display.physical = &test_physical;
	test_mode.display = &test_display;
	test_mode.generation = 1U;
	test_device.physical = &test_physical;
	test_device.object.context = &test_context;
	test_context.fd = 5;
	test_lease.device = &test_device;
}

/* Makes an imported image: a full-screen frame or a video frame of the overlay. */
static struct wsi_display_image *
test_image(
	uint32_t format,
	uint32_t overlay)
{
	struct wsi_display_image *image;

	/* Never freed: the case's images live to the end of the run. */
	image = calloc(1U, sizeof(*image));
	if (image == NULL) {
		printf("libvulkan-overlay-host-test: no memory\n");
		exit(1);
	}
	image->connection = &test_connection;
	image->imported.handle = (uint64_t)(uintptr_t)image;
	image->imported.image.format = format;
	image->imported.image.width = 1920U;
	image->imported.image.height = 1080U;
	image->imported.image.stride = 7680U;
	if (format == GPU_PIXEL_NV12) {
		image->imported.image.width = 640U;
		image->imported.image.height = 360U;
		image->imported.image.stride = 640U;
	}
	image->overlay = overlay;
	if (overlay != 0U)
		image->claim = &test_plane;

	/* Succeeded: the image. */
	return image;
}

/* Schedules the video below the primary. */
static VkResult
test_schedule(
	struct wsi_display_image *image)
{
	VkOverlayPresentZEDBSD present;
	VkResult result;

	/* The whole frame at the top left. */
	memset(&present, 0, sizeof(present));
	present.bufferHandle = (uint64_t)(uintptr_t)image;
	present.shown = VK_TRUE;
	present.belowPrimary = VK_TRUE;
	present.acquireFenceFd = -1;
	present.srcWidth = 640U;
	present.srcHeight = 360U;
	present.dstWidth = 640U;
	present.dstHeight = 360U;
	result = vkScheduleOverlayZEDBSD(VK_NULL_HANDLE, &present);

	/* Reports the library's answer. */
	return result;
}

/* Hides the overlay. */
static VkResult
test_hide(
	void)
{
	VkOverlayPresentZEDBSD present;
	VkResult result;

	/* No buffer. */
	memset(&present, 0, sizeof(present));
	present.shown = VK_FALSE;
	present.acquireFenceFd = -1;
	result = vkScheduleOverlayZEDBSD(VK_NULL_HANDLE, &present);

	/* Reports the library's answer. */
	return result;
}

/* Commits the video below the primary alone. */
static VkResult
test_commit(
	struct wsi_display_image *image)
{
	VkOverlayPresentZEDBSD present;
	VkResult result;

	/* The whole frame at the top left. */
	memset(&present, 0, sizeof(present));
	present.bufferHandle = (uint64_t)(uintptr_t)image;
	present.shown = VK_TRUE;
	present.belowPrimary = VK_TRUE;
	present.acquireFenceFd = -1;
	present.srcWidth = 640U;
	present.srcHeight = 360U;
	present.dstWidth = 640U;
	present.dstHeight = 360U;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &present);

	/* Reports the library's answer. */
	return result;
}

/* Commits the video alone at x, below or above the primary. */
static VkResult
test_commit_at(
	struct wsi_display_image *image,
	uint32_t x,
	VkBool32 below)
{
	VkOverlayPresentZEDBSD present;
	VkResult result;

	/* The whole frame, moved right. */
	memset(&present, 0, sizeof(present));
	present.bufferHandle = (uint64_t)(uintptr_t)image;
	present.shown = VK_TRUE;
	present.belowPrimary = below;
	present.acquireFenceFd = -1;
	present.srcWidth = 640U;
	present.srcHeight = 360U;
	present.dstX = x;
	present.dstWidth = 640U;
	present.dstHeight = 360U;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &present);

	/* Reports the library's answer. */
	return result;
}

/* Schedules the video below the primary at x. */
static VkResult
test_schedule_at(
	struct wsi_display_image *image,
	uint32_t x)
{
	VkOverlayPresentZEDBSD present;
	VkResult result;

	/* The whole frame, moved right. */
	memset(&present, 0, sizeof(present));
	present.bufferHandle = (uint64_t)(uintptr_t)image;
	present.shown = VK_TRUE;
	present.belowPrimary = VK_TRUE;
	present.acquireFenceFd = -1;
	present.srcWidth = 640U;
	present.srcHeight = 360U;
	present.dstX = x;
	present.dstWidth = 640U;
	present.dstHeight = 360U;
	result = vkScheduleOverlayZEDBSD(VK_NULL_HANDLE, &present);

	/* Reports the library's answer. */
	return result;
}

/* Presents a primary image with a ticket given before. */
static VkResult
test_present(
	struct wsi_display_image *image,
	uint64_t ticket)
{
	uint64_t sequence;
	VkResult result;

	result = display_present_primary(&test_lease, image, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U, ticket);

	/* Reports the library's answer. */
	return result;
}

/* The answer of a capability query. */
static VkResult
test_query(
	void)
{
	VkOverlayCapsZEDBSD caps;
	VkResult result;

	result = vkQueryOverlayCapsZEDBSD(VK_NULL_HANDLE, &caps);

	/* Reports the library's answer. */
	return result;
}

/* The newest scheduled state, or NULL. */
static struct wsi_display_direct_state *
test_staged(
	void)
{
	struct wsi_display_direct_state *state;
	struct wsi_display_direct_state *newest;
	unsigned index;

	newest = NULL;
	for (index = 0U; index < DISPLAY_DIRECT_STATES; index++) {
		state = &test_plane.direct_overlay.states[index];
		if (state->used != VK_FALSE && (newest == NULL || state->min_primary > newest->min_primary))
			newest = state;
	}

	/* Reports it. */
	return newest;
}

/* Presents a first front. */
static struct wsi_display_image *
test_front(
	void)
{
	struct wsi_display_image *image;
	uint64_t sequence;
	VkResult result;

	image = test_image(GPU_PIXEL_BGRA8888, 0U);
	result = display_present_image_sync(&test_lease, image, VK_PRESENT_MODE_FIFO_KHR, &sequence, -1, 0U);
	check(result == VK_SUCCESS, "front presented");

	/* Reports it. */
	return image;
}

/* Puts a video on the plane, below the primary at the top left, with its frame. */
static struct wsi_display_image *
test_placed(
	void)
{
	struct wsi_display_image *video;
	VkResult result;

	video = test_image(GPU_PIXEL_NV12, 1U);
	(void)test_schedule(video);
	result = test_present(test_image(GPU_PIXEL_BGRA8888, 0U), display_primary_ticket(&test_lease));
	check(result == VK_SUCCESS && test_named(video), "placed on the plane");

	/* Reports it. */
	return video;
}

/* Whether the last commit showed this image on the overlay. */
static int
test_named(
	const struct wsi_display_image *image)
{
	return node.named != 0 && node.named_shown != 0 && node.named_handle == image->imported.handle;
}

/* Whether the last commit hid the overlay. */
static int
test_named_hidden(
	void)
{
	return node.named != 0 && node.named_shown == 0;
}

/* The swapchain's lease: the case's. */
void *
vulkan_wsi_swapchain_display_lease(
	VkSwapchainKHR swapchain)
{
	(void)swapchain;

	/* The one lease. */
	return &test_lease;
}

/* The simulated display node's requests. */
int
ioctl(
	int fd,
	unsigned long request,
	...)
{
	struct gpu_display_commit *commit;
	struct gpu_display_present *present;
	struct gpu_display_wait *wait;
	struct gpu_display_events *events;
	void (*during)(void);
	uint32_t index;
	va_list arguments;
	void *argument;

	(void)fd;
	va_start(arguments, request);
	argument = va_arg(arguments, void *);
	va_end(arguments);

	/* A commit is recorded, or refused when it names an overlay the output refuses. */
	if (request == GPU_DISPLAY_COMMIT) {
		commit = argument;
		node.commits++;
		node.named = 0;
		for (index = 0U; index < commit->count; index++) {
			if (commit->planes[index].plane == 0U)
				continue;
			node.named = 1;
			node.named_shown = (commit->planes[index].flags & GPU_DISPLAY_PLANE_SHOWN) != 0U;
			node.named_handle = commit->planes[index].handle;
		}
		for (index = 0U; index < commit->count; index++) {
			if (commit->planes[index].plane != 0U && node.refuse != 0) {
				errno = node.refuse;
				return -1;
			}
		}
		node.sequence++;
		for (index = 0U; index < commit->count; index++)
			commit->planes[index].result = GPU_DISPLAY_PLANE_APPLIED;
		commit->sequence = node.sequence;
		commit->adopted = node.adopted;
		return 0;
	}

	/* A present is shown, and every record before it with it. */
	if (request == GPU_DISPLAY_PRESENT) {
		present = argument;
		node.presents++;
		node.sequence++;
		node.adopted = node.sequence;
		present->sequence = node.sequence;
		return 0;
	}

	/* A wait adopts every record, or times out (a zero timeout answers EAGAIN). */
	if (request == GPU_DISPLAY_WAIT) {
		wait = argument;
		node.waits++;
		node.wait_free = 0;
		if (pthread_mutex_trylock(&display_overlay_mutex) == 0) {
			node.wait_free = 1;
			pthread_mutex_unlock(&display_overlay_mutex);
		}
		/* Another thread's turn while the output keeps this one waiting. */
		if (node.during_wait != NULL) {
			during = node.during_wait;
			node.during_wait = NULL;
			during();
		}
		if (node.adopt_on_wait)
			node.adopted = node.sequence;
		if (wait->sequence <= node.adopted) {
			wait->completed_sequence = node.adopted;
			return 0;
		}
		errno = ETIMEDOUT;
		if (wait->timeout_ns == 0U)
			errno = EAGAIN;
		return -1;
	}

	/* The display events of the open: a query tells, an acknowledgement records and tells. */
	if (request == GPU_DISPLAY_EVENTS) {
		events = argument;
		events->events = 0U;
		events->sequence = node.topology;
		if (events->flags == GPU_DISPLAY_EVENT_ACK) {
			node.acks++;
			if (events->ack_sequence > node.acknowledged)
				node.acknowledged = events->ack_sequence;
		} else {
			node.queries++;
		}
		if (node.topology > node.acknowledged)
			events->events |= GPU_DISPLAY_EVENT_CHANGE;
		if (node.lost != 0U && (node.lost_on_ack == 0 || events->flags == GPU_DISPLAY_EVENT_ACK)) {
			events->events |= GPU_DISPLAY_EVENT_OVERLAY_LOST;
			node.lost = 0U;
		}
		return 0;
	}

	/* A release of the claim is accepted. */
	if (request == GPU_DISPLAY_RELEASE)
		return 0;

	/* A destroy is accepted. */
	if (request == GPU_RESOURCE_DESTROY)
		return 0;

	/* Nothing else is asked. */
	errno = ENOTTY;
	return -1;
}

/*
 * The simulated readiness: the display open is POLLPRI-ready while the node
 * has an unacknowledged topology or an untold loss; nothing else is ready.
 */
int
poll(
	struct pollfd *descriptors,
	nfds_t count,
	int timeout)
{
	nfds_t index;
	int ready;

	(void)timeout;

	/* Each descriptor asked about. */
	ready = 0;
	for (index = 0U; index < count; index++) {
		descriptors[index].revents = 0;
		if (descriptors[index].fd != test_connection.fd || (descriptors[index].events & POLLPRI) == 0)
			continue;
		if (node.topology > node.acknowledged || node.lost != 0U) {
			descriptors[index].revents = POLLPRI;
			ready++;
		}
	}

	/* The ready ones. */
	return ready;
}

/* Images are told nothing. */
void
vulkan_wsi_image_notify(
	void)
{
}

/* The library's allocations come from the host. */
void *
vulkan_allocate(
	const struct vulkan_allocator *allocator,
	size_t size,
	size_t alignment,
	VkSystemAllocationScope scope)
{
	(void)allocator;
	(void)alignment;
	(void)scope;

	/* The host's. */
	return calloc(1U, size);
}

/* Frees with the host; the cases keep their images. */
void
vulkan_free(
	const struct vulkan_allocator *allocator,
	void *pointer)
{
	(void)allocator;
	(void)pointer;
}

/* A device error is counted as a failure: none is expected. */
void
vulkan_device_error_at(
	struct VkDevice_T *device,
	VkResult error,
	const char *file,
	int line)
{
	(void)device;
	(void)file;
	(void)line;
	printf("FAIL device error %d\n", (int)error);
	failures++;
}

/* The kernel answer behind a loss is not kept here. */
void
vulkan_lost_detail(
	struct VkDevice_T *device,
	const char *what,
	int error)
{
	(void)device;
	(void)what;
	(void)error;
}

/* A context error is counted as a failure: none is expected. */
void
vulkan_context_error_at(
	struct vulkan_context *context,
	VkResult error,
	const char *file,
	int line)
{
	(void)context;
	(void)file;
	(void)line;
	printf("FAIL context error %d\n", (int)error);
	failures++;
}

/* Not reached by the cases. */
VkResult
vulkan_wsi_display_node_query(
	struct VkPhysicalDevice_T *physical,
	uint32_t index,
	uint32_t *count,
	struct gpu_display_info *request,
	uint64_t *device_id,
	char *path)
{
	(void)physical;
	(void)index;
	(void)request;
	(void)device_id;
	(void)path;

	/* No display. */
	*count = 0U;
	return VK_ERROR_INITIALIZATION_FAILED;
}

/* Not reached by the cases. */
int
vulkan_wsi_display_node_ioctl(
	struct VkPhysicalDevice_T *physical,
	const struct vulkan_wsi_output *output,
	unsigned long request,
	void *argument)
{
	(void)physical;
	(void)output;
	(void)request;
	(void)argument;

	/* Refused. */
	errno = ENODEV;
	return -1;
}

/* The display as the mode describes it: the observation's inventory finds it unchanged. */
VkResult
vulkan_wsi_display_snapshot(
	struct vulkan_display *display,
	struct vulkan_wsi_output *output)
{
	(void)display;

	/* The mode's generation. */
	memset(output, 0, sizeof(*output));
	output->generation = test_mode.generation;
	return VK_SUCCESS;
}

/* The inventory is read again without a change. */
VkResult
vulkan_wsi_display_refresh(
	struct vulkan_display *display)
{
	(void)display;

	/* Unchanged. */
	return VK_SUCCESS;
}

/* Not reached by the cases. */
uint64_t
vulkan_wsi_cursor_clock(
	void)
{
	/* No counter. */
	return 0U;
}

/* Not reached by the cases. */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceImageFormatProperties(
	VkPhysicalDevice physicalDevice,
	VkFormat format,
	VkImageType type,
	VkImageTiling tiling,
	VkImageUsageFlags usage,
	VkImageCreateFlags flags,
	VkImageFormatProperties *pImageFormatProperties)
{
	(void)physicalDevice;
	(void)format;
	(void)type;
	(void)tiling;
	(void)usage;
	(void)flags;
	(void)pImageFormatProperties;

	/* No format. */
	return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

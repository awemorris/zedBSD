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
 * apart from a refusal, which keeps its own report.
 *
 * mkdir -p <dir>/vulkan-include && ln -s $PWD/include/libc/vulkan <dir>/vulkan-include/vulkan
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I<dir>/vulkan-include -Iinclude -I. \
 *    -Iuserland/desktop/libvulkan tests/libvulkan-overlay-host-test.c -pthread -o <out> && <out>
 */

#include "userland/desktop/libvulkan/wsi-display.c"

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

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The cases, each from a fresh claim. */
	case_primary_kept_until_adopted();
	case_refused_overlay_reported();
	case_retired_overlay_freed_by_query();
	case_destroy_without_commit();
	case_lost_reported_once();
	case_lost_apart_from_refused();
	case_lost_by_commit();
	case_lost_through_progress();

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
 * A scheduled overlay the output refuses: the primary is still shown, and
 * the overlay's next shown state reports the refusal once.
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
	check(node.presents == 1U, "refused: the primary is shown alone");
	check(test_plane.front == second, "refused: the new frame is the front");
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

	/* The second replaces it; the kernel has not adopted that yet. */
	present.bufferHandle = (uint64_t)(uintptr_t)video_b;
	node.adopt_on_wait = 0;
	result = vkCommitOverlayZEDBSD(VK_NULL_HANDLE, &present);
	check(result == VK_SUCCESS, "query: second video");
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
	check(test_plane.direct_overlay.dirty == VK_TRUE && test_plane.direct_overlay.staged == video, "lost: the state is staged all the same");
	check(test_plane.direct_overlay.failed == VK_SUCCESS, "lost: not a refusal");

	/* Once. */
	result = test_schedule(video);
	check(result == VK_SUCCESS, "lost: reported once");

	/* A hiding schedule reports it as well. */
	node.lost = 1U;
	result = test_hide();
	check(result == VK_SUBOPTIMAL_KHR, "lost: reported to a hiding schedule");
	check(test_plane.direct_overlay.shown == VK_FALSE, "lost: the hiding is staged");
}

/*
 * A refusal and a loss keep their own reports: the refusal
 * (VK_ERROR_OUT_OF_DATE_KHR, the caller composes the surface from then
 * on) first, nothing staged; then the loss (VK_SUBOPTIMAL_KHR, staged).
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

	/* The refusal first, nothing staged; the loss is kept. */
	result = test_schedule(video);
	check(result == VK_ERROR_OUT_OF_DATE_KHR, "apart: the refusal first");
	check(test_plane.direct_overlay.staged == NULL, "apart: a refused report stages nothing");
	check(node.lost == 0U, "apart: the loss was read");

	/* Then the loss, with the state staged. */
	result = test_schedule(video);
	check(result == VK_SUBOPTIMAL_KHR, "apart: then the loss");
	check(test_plane.direct_overlay.staged == video, "apart: staged with the loss");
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

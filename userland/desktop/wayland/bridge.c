/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bridge between the GPU the compositor draws on and the GPU whose
 * display shows the picture (see bridge.h).
 */

#include "bridge.h"
#include "compose.h"
#include "record.h"
#include "rdp-headless.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>

/* The longest display name the log keeps (with its end). */
#define BRIDGE_DISPLAY_NAME	64U

/* How many pictures the bridge's thread has in flight at once: each has its own upload buffer, command buffer, fence and acquire semaphore. */
#define BRIDGE_SLOTS		2U

/* The longest the thread waits for the box, a fence or an image before it looks at its stop flag again, in milliseconds and nanoseconds. */
#define BRIDGE_IDLE_MS		1000U
#define BRIDGE_WAIT_NS		100000000ULL

/* The interval of the statistics line, and how long a close waits for the thread to end and how often it looks, in milliseconds. */
#define BRIDGE_STATS_MS		5000U
#define BRIDGE_JOIN_MS		2000U
#define BRIDGE_JOIN_STEP_MS	5U

/* What a step of the thread's loop came to. */
#define BRIDGE_CONTINUE		0
#define BRIDGE_STOPPED		1
#define BRIDGE_FAILED		2

/*
 * One of the bridge's pictures in flight: the host-visible buffer the
 * picture is written into, the command buffer that copies it to the
 * swapchain's image, the fence of that command buffer's submission (signaled
 * while the slot is free), and the semaphore the image's acquire signals.
 * The slot belongs to the bridge's thread.
 */
struct bridge_slot {
	VkBuffer upload;
	VkDeviceMemory upload_memory;
	void *upload_map;
	VkCommandBuffer command;
	VkFence fence;
	VkSemaphore acquire;
};

/*
 * The state of an open bridge.
 *
 * The compositor's main thread makes it in kwl_bridge_open and frees it in
 * kwl_bridge_close; compose->bridge points to it in between.  The render
 * thread hands it pictures (kwl_bridge_frame) and the bridge's own thread
 * shows them; frame_lock guards the three frame buffers' hand-over and the
 * snapshot, and the flags and counters marked atomic are read and written
 * with __atomic builtins by their different threads.
 */
struct kwl_bridge {
	/* The compositor's server, whose backend gives the display permission, and its Vulkan instance. */
	struct kwl_server *server;
	VkInstance instance;
	/* The scanout device, its graphics queue family, and the one queue the bridge uses. */
	VkPhysicalDevice physical;
	uint32_t family;
	VkDevice device;
	VkQueue queue;
	/* The display that shows the picture, its name for the log, and its native size. */
	VkDisplayKHR display;
	char display_name[BRIDGE_DISPLAY_NAME];
	uint32_t native_width;
	uint32_t native_height;
	/* The display's modes, as the rules pick among them. */
	struct kwl_bridge_mode *modes;
	unsigned mode_count;
	/* The mode the picture is shown in, how the picture reaches it, and where it sits there. */
	unsigned mode_index;
	unsigned path;
	struct kwl_bridge_rect rect;
	uint32_t scale;
	/* The picture's size (the compositor's output size). */
	uint32_t width;
	uint32_t height;
	/* Whether the device blits the swapchain's formats, which decides the scaled path. */
	int can_blit;
	/* The arrow laid over the picture (0xAARRGGBB) and its size. */
	uint32_t *arrow;
	uint32_t arrow_width;
	uint32_t arrow_height;
	/* The display's surface and swapchain (the images are borrowed from it) and whether the backend gave the display's permission. */
	struct vkdemo_display output;
	int claimed;
	/* Whether the swapchain's format has its red and blue bytes the other way round from the pictures' (BGRA). */
	int swizzle;
	/* The pool of the slots' command buffers, the slots, and the present semaphore of each swapchain image. */
	VkCommandPool pool;
	struct bridge_slot slots[BRIDGE_SLOTS];
	VkSemaphore *present;
	/* The intermediate image of the scaled path (the swapchain's format, the picture's size). */
	VkImage stage;
	VkDeviceMemory stage_memory;
	/* The three frame buffers (BGRA, rows packed) and their size in bytes; triple says which is which. */
	uint8_t *frames[3];
	size_t frame_size;
	struct kwl_bridge_triple triple;
	/* The picture and its description as last shown, for a test image's capture (NULL when no capture is built), and whether one was shown. */
	uint8_t *snapshot;
	struct kwl_bridge_shot shot;
	int snapshot_valid;
	pthread_mutex_t frame_lock;
	int lock_ready;
	/* The cursor's box, whose writes wake the thread, and the main thread's wake pipe. */
	struct kwl_cursor_box *box;
	int wake;
	/* The bridge's thread, whether it was started, and (atomic) whether it has ended. */
	struct kwl_thread thread;
	unsigned thread_started;
	unsigned exited;
	/* Flags between the threads (atomic): stop (close sets it), a picture waits, the cursor is shown, the thread failed. */
	unsigned stop;
	unsigned frame_pending;
	unsigned cursor_show;
	unsigned failed;
	/* Where and how the thread failed (written before failed is set). */
	const char *fail_site;
	int fail_result;
	/* The counters of the statistics line (atomic; maxima are of the window and are cleared when logged). */
	uint32_t stat_frames;
	uint32_t stat_presents;
	uint32_t stat_cursor_presents;
	uint32_t stat_dropped;
	uint32_t stat_readback_max;
	uint32_t stat_gpu_max;
	uint32_t stat_upload_max;
	uint32_t stat_gap_max;
	uint32_t last_wake_ms;
	/* When the thread last presented, in microseconds (the thread only). */
	uint64_t last_present_us;
	/* The statistics' timer and the time it is next due (the main thread only), what cursor_takes answered last and whether the failure was logged. */
	struct kwl_timer stats_timer;
	uint64_t stats_due_ms;
	int takes_last;
	int failure_logged;
};

static int bridge_device_create(struct kwl_bridge *bridge);
static int bridge_display_choose(struct kwl_bridge *bridge);
static int bridge_modes_read(struct kwl_bridge *bridge);
static int bridge_blit_check(VkPhysicalDevice physical);
static int bridge_format_blit(VkPhysicalDevice physical, VkFormat format);
static const char *bridge_path_name(unsigned path);
static int bridge_place(struct kwl_bridge *bridge);
static int bridge_surface_make(struct kwl_bridge *bridge);
static int bridge_swapchain_make(struct kwl_bridge *bridge);
static int bridge_slots_make(struct kwl_bridge *bridge);
static int bridge_upload_make(struct kwl_bridge *bridge, struct bridge_slot *slot);
static int bridge_stage_make(struct kwl_bridge *bridge);
static int bridge_frames_make(struct kwl_bridge *bridge);
static uint32_t bridge_memory_find(VkPhysicalDevice physical, uint32_t bits, VkMemoryPropertyFlags wanted);
static int bridge_open_fail(struct kwl_bridge *bridge, const char *site, int error);
static void bridge_destroy(struct kwl_bridge *bridge);
static void *bridge_run(void *argument);
static int bridge_present(struct kwl_bridge *bridge, unsigned slot_index, unsigned front, int fresh, int show, int32_t x, int32_t y);
static int bridge_fence_wait(struct kwl_bridge *bridge, VkFence fence);
static int bridge_acquire(struct kwl_bridge *bridge, struct bridge_slot *slot, uint32_t *image_index);
static int bridge_record(struct kwl_bridge *bridge, struct bridge_slot *slot, uint32_t image_index);
static void bridge_barrier(VkCommandBuffer command, VkImage image, VkImageLayout old_layout, VkImageLayout new_layout, VkPipelineStageFlags source_stage,
    VkPipelineStageFlags target_stage, VkAccessFlags source_access, VkAccessFlags target_access);
static void bridge_snapshot_take(struct kwl_bridge *bridge, unsigned front, int show, int32_t x, int32_t y);
static void bridge_fail(struct kwl_bridge *bridge, const char *site, int result);
static uint32_t bridge_ms_ceil(uint64_t microseconds);
static void bridge_max_note(uint32_t *maximum, uint32_t value);
static int bridge_stopped(const struct kwl_bridge *bridge);

/*
 * Makes what the bridge needs on the scanout device.
 */
int
kwl_bridge_open(
	struct kwl_server *server)
{
	struct kwl_compose *compose;
	struct kwl_bridge *bridge;
	uint32_t want_width;
	uint32_t want_height;
	int error;

	/* The compositor must have chosen the scanout device. */
	compose = server->compose;
	if (compose == NULL || compose->scanout_physical == VK_NULL_HANDLE)
		return ENODEV;

	/* The state lives until the bridge is closed. */
	bridge = calloc(1U, sizeof(*bridge));
	if (bridge == NULL)
		return ENOMEM;
	bridge->server = server;
	bridge->instance = compose->instance;
	bridge->physical = compose->scanout_physical;
	bridge->family = compose->scanout_family;
	bridge->width = compose->output.width;
	bridge->height = compose->output.height;
	bridge->box = &server->cursor_box;
	bridge->wake = server->wake[1];
	bridge->frame_size = (size_t)bridge->width * (size_t)bridge->height * 4U;
	want_width = bridge->width;
	want_height = bridge->height;

	/* The hand-over of the frame buffers starts empty. */
	kwl_bridge_triple_init(&bridge->triple);
	error = pthread_mutex_init(&bridge->frame_lock, NULL);
	if (error != 0)
		return bridge_open_fail(bridge, "lock", error);
	bridge->lock_ready = 1;

	/* The scanout device's own VkDevice, with a queue for the bridge's thread. */
	error = bridge_device_create(bridge);
	if (error != 0)
		return bridge_open_fail(bridge, "device", error);

	/* The display that shows the picture, and its modes. */
	error = bridge_display_choose(bridge);
	if (error != 0)
		return bridge_open_fail(bridge, "display", error);
	error = bridge_modes_read(bridge);
	if (error != 0)
		return bridge_open_fail(bridge, "modes", error);

	/* Whether the device can enlarge the picture by a blit (judged for the swapchain's own format once it is known). */
	bridge->can_blit = bridge_blit_check(bridge->physical);

	/* The mode the picture is shown in. */
	error = kwl_bridge_mode_pick(bridge->modes, bridge->mode_count, want_width, want_height, bridge->native_width, bridge->native_height,
	    server->scanout_exact != 0U, bridge->can_blit, &bridge->mode_index, &bridge->path);
	if (error != 0)
		return bridge_open_fail(bridge, "mode", error);

	/* Where the picture sits in that mode: exactly filling it, in whole-number steps, or unscaled in the middle. */
	error = bridge_place(bridge);
	if (error != 0)
		return bridge_open_fail(bridge, "fit", error);

	/* The arrow the bridge lays over the picture, at the cursor's scale. */
	bridge->arrow = malloc((size_t)KWL_BRIDGE_CURSOR_MAX * (size_t)KWL_BRIDGE_CURSOR_MAX * sizeof(*bridge->arrow));
	if (bridge->arrow == NULL)
		return bridge_open_fail(bridge, "arrow", ENOMEM);
	error = kwl_arrow_pixels(server->cursor_scale120, bridge->arrow, KWL_BRIDGE_CURSOR_MAX * KWL_BRIDGE_CURSOR_MAX, &bridge->arrow_width,
	    &bridge->arrow_height);
	if (error != 0)
		return bridge_open_fail(bridge, "arrow", ENOTSUP);
	if (bridge->arrow_width > KWL_BRIDGE_CURSOR_MAX || bridge->arrow_height > KWL_BRIDGE_CURSOR_MAX)
		return bridge_open_fail(bridge, "arrow", ENOTSUP);

	/* The display's surface, whose format decides how the picture reaches the swapchain. */
	error = bridge_surface_make(bridge);
	if (error != 0)
		return bridge_open_fail(bridge, "surface", error);

	/* The swapchain, which takes the display from the console. */
	error = bridge_swapchain_make(bridge);
	if (error != 0)
		return bridge_open_fail(bridge, "swapchain", error);

	/* The slots, the present semaphores and the stage image. */
	error = bridge_slots_make(bridge);
	if (error != 0)
		return bridge_open_fail(bridge, "slots", error);

	/* The frame buffers and the capture's copy. */
	error = bridge_frames_make(bridge);
	if (error != 0)
		return bridge_open_fail(bridge, "frames", error);

	/* The choice, for the log. */
	printf("KWL BRIDGE mode display=\"%s\" native=%ux%u want=%ux%u chosen=%ux%u@%u path=%s scale=%u rect=%d,%d,%u,%u format=%d images=%u\n",
	    bridge->display_name, (unsigned)bridge->native_width, (unsigned)bridge->native_height, (unsigned)want_width, (unsigned)want_height,
	    (unsigned)bridge->modes[bridge->mode_index].width, (unsigned)bridge->modes[bridge->mode_index].height,
	    (unsigned)bridge->modes[bridge->mode_index].refresh_mhz, bridge_path_name(bridge->path), (unsigned)bridge->scale, (int)bridge->rect.x,
	    (int)bridge->rect.y, (unsigned)bridge->rect.width, (unsigned)bridge->rect.height, (int)bridge->output.format,
	    (unsigned)bridge->output.image_count);

	/* Succeeded: the compositor owns the bridge until kwl_bridge_close. */
	compose->bridge = bridge;
	return 0;
}

/*
 * Starts the bridge's thread.
 */
int
kwl_bridge_start(
	struct kwl_server *server)
{
	struct kwl_compose *compose;
	struct kwl_bridge *bridge;
	uint64_t now;
	int error;

	/* The bridge must be open. */
	compose = server->compose;
	if (compose == NULL || compose->bridge == NULL)
		return ENODEV;
	bridge = compose->bridge;

	/* A second start does nothing. */
	if (bridge->thread_started != 0U)
		return 0;

	/* The statistics count from now, and the thread has just been awake. */
	now = kwl_milliseconds();
	bridge->stats_due_ms = now + BRIDGE_STATS_MS;
	__atomic_store_n(&bridge->last_wake_ms, (uint32_t)now, __ATOMIC_RELEASE);

	/* The thread that shows the pictures and lays the cursor. */
	error = kwl_thread_start(&bridge->thread, "bridge", bridge_run, bridge);
	if (error != 0) {
		printf("KWL BRIDGE failed site=thread errno=%d\n", error);
		return error;
	}
	bridge->thread_started = 1U;

	/* Succeeded: the thread runs. */
	return 0;
}

/*
 * Receives a drawn picture and hands it to the bridge's thread.
 */
void
kwl_bridge_frame(
	struct kwl_bridge *bridge,
	const void *pixels,
	uint32_t width,
	uint32_t height)
{
	unsigned back;

	/* Nothing to hand it to. */
	if (bridge == NULL || pixels == NULL)
		return;

	/* A picture of another size cannot be shown; it is only counted. */
	if (width != bridge->width || height != bridge->height) {
		__atomic_fetch_add(&bridge->stat_dropped, 1U, __ATOMIC_RELAXED);
		return;
	}

	/* The buffer this thread writes: the hand-over changes it only when this thread publishes. */
	pthread_mutex_lock(&bridge->frame_lock);

	back = bridge->triple.back;

	pthread_mutex_unlock(&bridge->frame_lock);

	/* The picture, copied while no other thread reads that buffer. */
	memcpy(bridge->frames[back], pixels, bridge->frame_size);

	/* The finished buffer becomes the newest picture waiting. */
	pthread_mutex_lock(&bridge->frame_lock);

	kwl_bridge_triple_publish(&bridge->triple);

	pthread_mutex_unlock(&bridge->frame_lock);

	/* A picture waits: the flag first, then the wake-up that makes the thread look at it. */
	__atomic_fetch_add(&bridge->stat_frames, 1U, __ATOMIC_RELAXED);
	__atomic_store_n(&bridge->frame_pending, 1U, __ATOMIC_RELEASE);
	kwl_cursor_box_nudge(bridge->box);
}

/*
 * Counts the read back of a picture: how long it took, and whether it
 * failed (a failed one is a dropped picture).
 */
void
kwl_bridge_readback_done(
	struct kwl_bridge *bridge,
	uint64_t microseconds,
	int failed)
{
	/* Nothing to count it on. */
	if (bridge == NULL)
		return;

	/* The longest read back of the window. */
	bridge_max_note(&bridge->stat_readback_max, bridge_ms_ceil(microseconds));

	/* A picture that could not be read back is lost. */
	if (failed)
		__atomic_fetch_add(&bridge->stat_dropped, 1U, __ATOMIC_RELAXED);
}

/*
 * Counts how long the GPU took for a frame, from its submission to its
 * fence, as the longest of the window.
 */
void
kwl_bridge_gpu_done(
	struct kwl_bridge *bridge,
	uint64_t microseconds)
{
	/* Nothing to count it on. */
	if (bridge == NULL)
		return;

	/* The longest of the window. */
	bridge_max_note(&bridge->stat_gpu_max, bridge_ms_ceil(microseconds));
}

/*
 * The event loop's turn: passes on whether the pointer shows, reports a
 * failure of the bridge's thread, and logs the statistics.
 */
void
kwl_bridge_tick(
	struct kwl_server *server)
{
	struct kwl_compose *compose;
	struct kwl_bridge *bridge;
	uint64_t now;
	unsigned was;
	unsigned failed;
	unsigned show;
	int takes;
	uint32_t frames;
	uint32_t presents;
	uint32_t cursor_presents;
	uint32_t dropped;
	uint32_t readback_max;
	uint32_t upload_max;
	uint32_t gap_max;
	uint32_t gpu_max;
	uint32_t last_wake;
	int secret;

	/* Only an open bridge has anything to pass on. */
	compose = server->compose;
	if (compose == NULL || compose->bridge == NULL)
		return;
	bridge = compose->bridge;

	/* The thread failed: say so once and end the compositor. */
	failed = __atomic_load_n(&bridge->failed, __ATOMIC_ACQUIRE);
	if (failed != 0U && !bridge->failure_logged) {
		bridge->failure_logged = 1;
		printf("KWL BRIDGE failed site=%s result=%d\n", bridge->fail_site, bridge->fail_result);
		kwl_fatal("KWL FAILED site=bridge errno=%d", EIO);
		server->failed = 1;
	}

	/* Whether the bridge lays the cursor, which the frames then leave out: a change draws the next frame again. */
	takes = kwl_bridge_cursor_takes(server);
	if (takes != bridge->takes_last) {
		bridge->takes_last = takes;
		server->dirty = 1U;
	}

	/* The cursor shows once the pointer has moved, and only when the bridge is the one that lays it; the thread is woken when that changes. */
	show = 0U;
	if (takes && !server->pointer_unmoved)
		show = 1U;
	was = __atomic_exchange_n(&bridge->cursor_show, show, __ATOMIC_ACQ_REL);
	if (was != show) {
		/* The thread's work flag also says "look again": the box's writes alone do not end its wait when the cursor appears or goes. */
		__atomic_store_n(&bridge->frame_pending, 1U, __ATOMIC_RELEASE);
		kwl_cursor_box_nudge(bridge->box);
	}

	/* The statistics are due every interval; the timer brings the pass that logs them.  Not said while a secret is typed. */
	now = kwl_milliseconds();
	if (now >= bridge->stats_due_ms) {
		secret = kwl_input_secret(server);
		if (!secret) {
			frames = __atomic_load_n(&bridge->stat_frames, __ATOMIC_RELAXED);
			presents = __atomic_load_n(&bridge->stat_presents, __ATOMIC_RELAXED);
			cursor_presents = __atomic_load_n(&bridge->stat_cursor_presents, __ATOMIC_RELAXED);
			dropped = __atomic_load_n(&bridge->stat_dropped, __ATOMIC_RELAXED);
			readback_max = __atomic_exchange_n(&bridge->stat_readback_max, 0U, __ATOMIC_RELAXED);
			upload_max = __atomic_exchange_n(&bridge->stat_upload_max, 0U, __ATOMIC_RELAXED);
			gap_max = __atomic_exchange_n(&bridge->stat_gap_max, 0U, __ATOMIC_RELAXED);
			gpu_max = __atomic_exchange_n(&bridge->stat_gpu_max, 0U, __ATOMIC_RELAXED);
			last_wake = __atomic_load_n(&bridge->last_wake_ms, __ATOMIC_ACQUIRE);
			printf("KWL BRIDGE stats frames=%u presents=%u cursor_presents=%u dropped=%u readback_ms_max=%u upload_ms_max=%u present_gap_ms_max=%u idle_ms=%u gpu_ms_max=%u\n",
			    (unsigned)frames, (unsigned)presents, (unsigned)cursor_presents, (unsigned)dropped, (unsigned)readback_max, (unsigned)upload_max,
			    (unsigned)gap_max, (unsigned)((uint32_t)now - last_wake), (unsigned)gpu_max);
		}
		bridge->stats_due_ms = now + BRIDGE_STATS_MS;
	}
	kwl_timer_wake_at(server, &bridge->stats_timer, "bridge-stats", bridge->stats_due_ms);
}

/*
 * Drops the statistics' counts without saying them: what a secret's typing
 * drew and presented is left out of the log (input-secret.c).
 */
void
kwl_bridge_forget(
	struct kwl_server *server)
{
	struct kwl_bridge *bridge;

	/* Only an open bridge counts. */
	if (server->compose == NULL || server->compose->bridge == NULL)
		return;
	bridge = server->compose->bridge;

	__atomic_store_n(&bridge->stat_frames, 0U, __ATOMIC_RELAXED);
	__atomic_store_n(&bridge->stat_presents, 0U, __ATOMIC_RELAXED);
	__atomic_store_n(&bridge->stat_cursor_presents, 0U, __ATOMIC_RELAXED);
	__atomic_store_n(&bridge->stat_dropped, 0U, __ATOMIC_RELAXED);
	__atomic_store_n(&bridge->stat_readback_max, 0U, __ATOMIC_RELAXED);
	__atomic_store_n(&bridge->stat_upload_max, 0U, __ATOMIC_RELAXED);
	__atomic_store_n(&bridge->stat_gap_max, 0U, __ATOMIC_RELAXED);
	__atomic_store_n(&bridge->stat_gpu_max, 0U, __ATOMIC_RELAXED);
}

/*
 * Tells whether the bridge lays the cursor itself: it does for as long as it
 * is open, a drag included (the frames then carry no arrow), unless a
 * network display mirrors the desktop or the screen is recorded: both take a
 * copy of the frames.
 */
int
kwl_bridge_cursor_takes(
	const struct kwl_server *server)
{
	int mirrored;
	int recording;

	/* Without a compositor or an open bridge the frames carry the cursor. */
	if (server->compose == NULL || server->compose->bridge == NULL)
		return 0;

	/* So they do while a display shows a copy of them. */
	mirrored = kwl_overlay_mirrored(server);
	if (mirrored)
		return 0;

	/* And while the frames are recorded. */
	recording = kwl_record_active();
	if (recording)
		return 0;

	/* The bridge lays it over each picture it shows. */
	return 1;
}

/*
 * Stops the bridge's thread and releases everything the bridge made.
 */
void
kwl_bridge_close(
	struct kwl_server *server)
{
	struct kwl_compose *compose;
	struct kwl_bridge *bridge;
	struct timespec step;
	unsigned waited;
	unsigned exited;

	/* Nothing was opened, or it is closed already. */
	compose = server->compose;
	if (compose == NULL)
		return;
	bridge = compose->bridge;
	if (bridge == NULL)
		return;

	/* The record goes first so that a second call finds nothing; the statistics' timer goes with it. */
	compose->bridge = NULL;
	kwl_timer_set(server, &bridge->stats_timer, UINT64_MAX);

	/* The thread is asked to stop and woken, then waited for in steps up to a limit. */
	if (bridge->thread_started != 0U) {
		__atomic_store_n(&bridge->stop, 1U, __ATOMIC_RELEASE);
		kwl_cursor_box_nudge(bridge->box);
		step.tv_sec = 0;
		step.tv_nsec = (long)BRIDGE_JOIN_STEP_MS * 1000000L;
		waited = 0U;
		exited = __atomic_load_n(&bridge->exited, __ATOMIC_ACQUIRE);
		while (exited == 0U && waited < BRIDGE_JOIN_MS) {
			(void)nanosleep(&step, NULL);
			waited += BRIDGE_JOIN_STEP_MS;
			exited = __atomic_load_n(&bridge->exited, __ATOMIC_ACQUIRE);
		}

		/* A thread that does not end is left running with everything it uses (Vulkan's objects and the state), and the close goes on. */
		if (exited == 0U) {
			printf("KWL BRIDGE stuck waited_ms=%u\n", waited);
			(void)pthread_detach(bridge->thread.thread);
			kwl_thread_ended(bridge->thread.name);
			bridge->thread_started = 0U;
			return;
		}

		/* The thread has ended: this returns at once. */
		kwl_thread_join(&bridge->thread);
		bridge->thread_started = 0U;
	}

	/* With no thread left, the Vulkan objects and the state go. */
	bridge_destroy(bridge);
}

/*
 * Copies the last picture shown into a test image's capture.
 */
int
kwl_bridge_snapshot(
	struct kwl_server *server,
	void *pixels,
	size_t size,
	struct kwl_bridge_shot *info)
{
	struct kwl_compose *compose;
	struct kwl_bridge *bridge;
	int error;

	/* A bridge that shows nothing has nothing to capture. */
	compose = server->compose;
	if (compose == NULL || compose->bridge == NULL)
		return ENOENT;
	bridge = compose->bridge;
	if (bridge->snapshot == NULL)
		return ENOENT;

	/* The picture and its description are copied together, so that they belong to the same present. */
	error = 0;
	pthread_mutex_lock(&bridge->frame_lock);

	if (!bridge->snapshot_valid) {
		error = ENOENT;
	} else if (size < bridge->frame_size) {
		error = EINVAL;
	} else {
		memcpy(pixels, bridge->snapshot, bridge->frame_size);
		*info = bridge->shot;
	}

	pthread_mutex_unlock(&bridge->frame_lock);

	/* Reports what the copy came to. */
	if (error != 0)
		return error;

	/* Succeeded: the picture shown last. */
	return 0;
}

/*
 * Creates the scanout device's VkDevice with one queue of the graphics
 * family and VK_KHR_swapchain.
 */
static int
bridge_device_create(
	struct kwl_bridge *bridge)
{
	static const char *const extensions[1] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
	VkExtensionProperties available[256];
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo device;
	float priority;
	uint32_t found;
	uint32_t index;
	int has_swapchain;
	int match;
	VkResult result;

	/* The device must offer the swapchain, which the picture is presented through. */
	found = 256U;
	result = vkEnumerateDeviceExtensionProperties(bridge->physical, NULL, &found, available);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return EIO;
	has_swapchain = 0;
	for (index = 0U;
	     index < found;
	     index++) {
		match = strcmp(available[index].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
		if (match == 0)
			has_swapchain = 1;
	}
	if (!has_swapchain)
		return ENOTSUP;

	/* One queue of the graphics family. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = bridge->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;

	/* The device with the swapchain extension. */
	memset(&device, 0, sizeof(device));
	device.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device.queueCreateInfoCount = 1U;
	device.pQueueCreateInfos = &queue;
	device.enabledExtensionCount = 1U;
	device.ppEnabledExtensionNames = extensions;
	result = vkCreateDevice(bridge->physical, &device, NULL, &bridge->device);
	if (result != VK_SUCCESS)
		return EIO;

	/* The queue. */
	vkGetDeviceQueue(bridge->device, bridge->family, 0U, &bridge->queue);
	return 0;
}

/*
 * Picks the first display of the scanout device that shows an image
 * unrotated, as the compositor's own window mode does, with its name and
 * native size.
 */
static int
bridge_display_choose(
	struct kwl_bridge *bridge)
{
	VkDisplayPropertiesKHR *properties;
	uint32_t count;
	uint32_t index;
	VkResult result;

	/* How many displays there are. */
	count = 0U;
	result = vkGetPhysicalDeviceDisplayPropertiesKHR(bridge->physical, &count, NULL);
	if (result != VK_SUCCESS)
		return EIO;
	if (count == 0U)
		return ENODEV;

	/* Their properties. */
	properties = calloc(count, sizeof(*properties));
	if (properties == NULL)
		return ENOMEM;
	result = vkGetPhysicalDeviceDisplayPropertiesKHR(bridge->physical, &count, properties);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
		free(properties);
		return EIO;
	}

	/* The first display that takes an unrotated image. */
	bridge->display = VK_NULL_HANDLE;
	for (index = 0U;
	     index < count;
	     index++) {
		if ((properties[index].supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) == 0U)
			continue;
		bridge->display = properties[index].display;
		bridge->native_width = properties[index].physicalResolution.width;
		bridge->native_height = properties[index].physicalResolution.height;
		bridge->display_name[0] = '\0';
		if (properties[index].displayName != NULL)
			(void)snprintf(bridge->display_name, sizeof(bridge->display_name), "%s", properties[index].displayName);
		break;
	}
	free(properties);

	/* No display shows an unrotated image. */
	if (bridge->display == VK_NULL_HANDLE)
		return ENODEV;
	return 0;
}

/* Reads the display's list of modes into the form the rules pick among. */
static int
bridge_modes_read(
	struct kwl_bridge *bridge)
{
	VkDisplayModePropertiesKHR *properties;
	uint32_t count;
	uint32_t index;
	VkResult result;

	/* How many modes there are. */
	count = 0U;
	result = vkGetDisplayModePropertiesKHR(bridge->physical, bridge->display, &count, NULL);
	if (result != VK_SUCCESS)
		return EIO;
	if (count == 0U)
		return ENODEV;

	/* Their parameters. */
	properties = calloc(count, sizeof(*properties));
	if (properties == NULL)
		return ENOMEM;
	result = vkGetDisplayModePropertiesKHR(bridge->physical, bridge->display, &count, properties);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
		free(properties);
		return EIO;
	}

	/* The list the rules take: size and refresh (millihertz, as Vulkan gives it). */
	bridge->modes = calloc(count, sizeof(*bridge->modes));
	if (bridge->modes == NULL) {
		free(properties);
		return ENOMEM;
	}
	for (index = 0U;
	     index < count;
	     index++) {
		bridge->modes[index].width = properties[index].parameters.visibleRegion.width;
		bridge->modes[index].height = properties[index].parameters.visibleRegion.height;
		bridge->modes[index].refresh_mhz = properties[index].parameters.refreshRate;
	}
	bridge->mode_count = count;
	free(properties);
	return 0;
}

/*
 * Tells whether the device blits the formats a display's swapchain takes:
 * every one of R8G8B8A8_UNORM and B8G8R8A8_UNORM that it draws must also be
 * a blit's source and destination, and at least one must be drawn.
 */
static int
bridge_blit_check(
	VkPhysicalDevice physical)
{
	static const VkFormat candidates[2] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM };
	static const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
	VkFormatProperties properties;
	unsigned index;
	int drawn;

	/* Looks at each candidate format the device draws. */
	drawn = 0;
	for (index = 0U;
	     index < 2U;
	     index++) {
		vkGetPhysicalDeviceFormatProperties(physical, candidates[index], &properties);
		if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0U)
			continue;
		drawn = 1;
		if ((properties.optimalTilingFeatures & blit) != blit)
			return 0;
	}

	/* A device that draws neither cannot show the picture at all. */
	return drawn;
}

/* Returns the name of a path for the log. */
static const char *
bridge_path_name(
	unsigned path)
{
	if (path == KWL_BRIDGE_PATH_EXACT)
		return "exact";
	if (path == KWL_BRIDGE_PATH_SCALED)
		return "scaled";
	return "center";
}

/*
 * Tells whether the device blits one format: it is both a blit's source
 * and its destination in optimal tiling.
 */
static int
bridge_format_blit(
	VkPhysicalDevice physical,
	VkFormat format)
{
	static const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
	VkFormatProperties properties;

	/* What the device does with the format. */
	vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
	if ((properties.optimalTilingFeatures & blit) != blit)
		return 0;

	/* Succeeded: the format can be blitted. */
	return 1;
}

/*
 * Places the picture in the chosen mode: filling it exactly, enlarged by a
 * whole number, or unscaled in the middle, as the path says.
 */
static int
bridge_place(
	struct kwl_bridge *bridge)
{
	int error;

	/* The picture has the size of the mode: it fills it. */
	if (bridge->path == KWL_BRIDGE_PATH_EXACT) {
		bridge->rect.x = 0;
		bridge->rect.y = 0;
		bridge->rect.width = bridge->width;
		bridge->rect.height = bridge->height;
		bridge->scale = 1U;
		return 0;
	}

	/* The picture in the middle of the mode, enlarged only on the scaled path. */
	error = kwl_bridge_fit(bridge->width, bridge->height, bridge->modes[bridge->mode_index].width, bridge->modes[bridge->mode_index].height,
	    bridge->path == KWL_BRIDGE_PATH_SCALED, &bridge->rect, &bridge->scale);
	if (error != 0)
		return error;

	/* Succeeded: the picture's place. */
	return 0;
}

/*
 * Makes the display's surface for the chosen mode and takes its format
 * (the swapchain is made later: it claims the display).  The format decides
 * whether the picture's bytes are exchanged and, with it, whether the device
 * blits, so the path of a picture shown at the display's own size is judged
 * again here.
 */
static int
bridge_surface_make(
	struct kwl_bridge *bridge)
{
	const struct kwl_bridge_mode *mode;
	VkBool32 supported;
	VkResult result;
	int blits;
	int error;

	/* The surface at the chosen mode, with its refresh so that the mode of the same size and another refresh is not taken. */
	mode = &bridge->modes[bridge->mode_index];
	result = vkdemo_display_open_mode(bridge->instance, bridge->physical, bridge->display, mode->width, mode->height, mode->refresh_mhz, &bridge->output);
	if (result != VK_SUCCESS) {
		printf("KWL BRIDGE failed site=surface result=%d\n", (int)result);
		return EIO;
	}

	/* The swapchain's format, one of the two the picture's bytes can be written in. */
	result = vkdemo_display_choose_format(bridge->physical, &bridge->output);
	if (result != VK_SUCCESS) {
		printf("KWL BRIDGE failed site=format result=%d\n", (int)result);
		return ENOTSUP;
	}
	if (bridge->output.format != VK_FORMAT_R8G8B8A8_UNORM && bridge->output.format != VK_FORMAT_B8G8R8A8_UNORM)
		return ENOTSUP;
	bridge->swizzle = 0;
	if (bridge->output.format == VK_FORMAT_R8G8B8A8_UNORM)
		bridge->swizzle = 1;

	/* The graphics queue family must be able to present to the surface. */
	supported = VK_FALSE;
	result = vkGetPhysicalDeviceSurfaceSupportKHR(bridge->physical, bridge->family, bridge->output.surface, &supported);
	if (result != VK_SUCCESS)
		return EIO;
	if (supported == VK_FALSE) {
		printf("KWL BRIDGE failed site=surface-support result=%d\n", (int)supported);
		return ENOTSUP;
	}

	/* A picture shown at the display's own mode is enlarged by a blit only when the device blits the swapchain's own format. */
	if (bridge->path != KWL_BRIDGE_PATH_EXACT) {
		blits = bridge_format_blit(bridge->physical, bridge->output.format);
		bridge->can_blit = blits;
		if (blits)
			bridge->path = KWL_BRIDGE_PATH_SCALED;
		else
			bridge->path = KWL_BRIDGE_PATH_CENTER;
		error = bridge_place(bridge);
		if (error != 0)
			return error;
	}

	/* Succeeded: the surface and its format are known. */
	return 0;
}

/*
 * Takes the display's permission and makes the swapchain, whose images the
 * pictures are copied into (they are only written by transfers).
 */
static int
bridge_swapchain_make(
	struct kwl_bridge *bridge)
{
	VkResult result;

	/* The backend gives the display's permission before the swapchain claims the display. */
	result = kwl_os_display_acquire(bridge->server, bridge->physical, bridge->display);
	if (result != VK_SUCCESS) {
		printf("KWL BRIDGE failed site=display-acquire result=%d\n", (int)result);
		return EIO;
	}
	bridge->claimed = 1;

	/* The swapchain, whose images take a copy's or a blit's destination. */
	result = vkdemo_display_create_swapchain_usage(bridge->physical, bridge->device, bridge->family, &bridge->output, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	if (result == VK_ERROR_FORMAT_NOT_SUPPORTED) {
		printf("KWL BRIDGE failed site=swapchain result=%d\n", (int)result);
		return ENOTSUP;
	}
	if (result != VK_SUCCESS) {
		printf("KWL BRIDGE failed site=swapchain result=%d\n", (int)result);
		return EIO;
	}

	/* The format must be the one that was judged. */
	if (bridge->output.image_count == 0U)
		return EIO;

	/* Succeeded: the display shows the swapchain's images. */
	return 0;
}

/*
 * Makes the slots (upload buffer, command buffer, fence and acquire
 * semaphore each), the present semaphore of every swapchain image, and the
 * stage image of the scaled path.
 */
static int
bridge_slots_make(
	struct kwl_bridge *bridge)
{
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkFenceCreateInfo fence;
	VkSemaphoreCreateInfo semaphore;
	struct bridge_slot *slot;
	unsigned index;
	VkResult result;
	int error;

	/* The pool of the command buffers, which are reset for every picture. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = bridge->family;
	result = vkCreateCommandPool(bridge->device, &pool, NULL, &bridge->pool);
	if (result != VK_SUCCESS)
		return EIO;

	/* Each slot's objects, one kind at a time. */
	memset(&semaphore, 0, sizeof(semaphore));
	semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = bridge->pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	for (index = 0U; index < BRIDGE_SLOTS; index++) {
		slot = &bridge->slots[index];

		/* The upload buffer the picture is written into. */
		error = bridge_upload_make(bridge, slot);
		if (error != 0)
			return error;

		/* Free at the start: the fence is signaled. */
		result = vkCreateFence(bridge->device, &fence, NULL, &slot->fence);
		if (result != VK_SUCCESS)
			return EIO;

		/* The semaphore the image's acquire signals. */
		result = vkCreateSemaphore(bridge->device, &semaphore, NULL, &slot->acquire);
		if (result != VK_SUCCESS)
			return EIO;

		/* The command buffer recorded for every picture. */
		result = vkAllocateCommandBuffers(bridge->device, &allocate, &slot->command);
		if (result != VK_SUCCESS)
			return EIO;
	}

	/* The semaphore the submission signals and the present waits for, one for each image of the swapchain. */
	bridge->present = calloc(bridge->output.image_count, sizeof(*bridge->present));
	if (bridge->present == NULL)
		return ENOMEM;
	for (index = 0U; index < bridge->output.image_count; index++) {
		result = vkCreateSemaphore(bridge->device, &semaphore, NULL, &bridge->present[index]);
		if (result != VK_SUCCESS)
			return EIO;
	}

	/* The picture is scaled out of an image of its own size. */
	if (bridge->path == KWL_BRIDGE_PATH_SCALED) {
		error = bridge_stage_make(bridge);
		if (error != 0)
			return error;
	}

	/* Succeeded: the slots are free. */
	return 0;
}

/*
 * Makes a slot's upload buffer: host-visible and coherent memory, mapped
 * for as long as the buffer lives, of the size of a picture.
 */
static int
bridge_upload_make(
	struct kwl_bridge *bridge,
	struct bridge_slot *slot)
{
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	uint32_t type;
	VkResult result;

	/* The buffer, a copy's source. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = bridge->frame_size;
	create.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(bridge->device, &create, NULL, &slot->upload);
	if (result != VK_SUCCESS)
		return EIO;

	/* Memory the host writes and the device reads without a flush. */
	vkGetBufferMemoryRequirements(bridge->device, slot->upload, &requirements);
	type = bridge_memory_find(bridge->physical, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (type == UINT32_MAX)
		return ENOTSUP;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(bridge->device, &allocate, NULL, &slot->upload_memory);
	if (result != VK_SUCCESS)
		return EIO;

	/* The buffer on the memory, and the memory mapped. */
	result = vkBindBufferMemory(bridge->device, slot->upload, slot->upload_memory, 0U);
	if (result != VK_SUCCESS)
		return EIO;
	result = vkMapMemory(bridge->device, slot->upload_memory, 0U, bridge->frame_size, 0U, &slot->upload_map);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the buffer is ready to be written. */
	return 0;
}

/*
 * Makes the stage image: the picture is copied into it at its own size and
 * blitted from it into the swapchain's image at the scaled size.
 */
static int
bridge_stage_make(
	struct kwl_bridge *bridge)
{
	VkImageCreateInfo create;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	uint32_t type;
	VkResult result;

	/* The image, in the swapchain's format, a copy's destination and a blit's source. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = bridge->output.format;
	create.extent.width = bridge->width;
	create.extent.height = bridge->height;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_OPTIMAL;
	create.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(bridge->device, &create, NULL, &bridge->stage);
	if (result != VK_SUCCESS)
		return EIO;

	/* Device memory for it, the device's own kind when there is one. */
	vkGetImageMemoryRequirements(bridge->device, bridge->stage, &requirements);
	type = bridge_memory_find(bridge->physical, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (type == UINT32_MAX)
		type = bridge_memory_find(bridge->physical, requirements.memoryTypeBits, 0U);
	if (type == UINT32_MAX)
		return ENOTSUP;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(bridge->device, &allocate, NULL, &bridge->stage_memory);
	if (result != VK_SUCCESS)
		return EIO;

	/* The image on the memory. */
	result = vkBindImageMemory(bridge->device, bridge->stage, bridge->stage_memory, 0U);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the stage image is ready. */
	return 0;
}

/*
 * Makes the three frame buffers (all black until the first picture), and
 * the capture's copy of the picture shown when the compositor is built with
 * the capture.
 */
static int
bridge_frames_make(
	struct kwl_bridge *bridge)
{
	unsigned index;
	int capture;

	/* The frame buffers, one at a time. */
	for (index = 0U; index < 3U; index++) {
		bridge->frames[index] = calloc(1U, bridge->frame_size);
		if (bridge->frames[index] == NULL)
			return ENOMEM;
	}

	/* The capture's copy, for a test image only. */
	capture = kwl_shot_enabled();
	if (capture) {
		bridge->snapshot = calloc(1U, bridge->frame_size);
		if (bridge->snapshot == NULL)
			return ENOMEM;
	}

	/* Succeeded: the buffers are ready. */
	return 0;
}

/*
 * Finds a memory type of the device that the buffer or image accepts
 * (bits) and that has every wanted property: its index, or UINT32_MAX.
 */
static uint32_t
bridge_memory_find(
	VkPhysicalDevice physical,
	uint32_t bits,
	VkMemoryPropertyFlags wanted)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t index;

	/* The first type that is accepted and has the properties. */
	vkGetPhysicalDeviceMemoryProperties(physical, &properties);
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) == 0U)
			continue;
		if ((properties.memoryTypes[index].propertyFlags & wanted) != wanted)
			continue;

		/* Succeeded: this type fits. */
		return index;
	}

	/* No type fits. */
	return UINT32_MAX;
}

/*
 * Ends a failed open: says where it failed, destroys what was made and
 * gives the error back.
 */
static int
bridge_open_fail(
	struct kwl_bridge *bridge,
	const char *site,
	int error)
{
	/* The failure, for the log. */
	printf("KWL BRIDGE failed site=%s errno=%d\n", site, error);

	/* What was made goes. */
	bridge_destroy(bridge);

	/* Reports the error that ended the open. */
	return error;
}

/*
 * The bridge's thread: shows the newest picture, with the cursor laid, each
 * time a picture comes or the cursor moves or appears, until it is told to
 * stop or a Vulkan call fails.
 */
static void *
bridge_run(
	void *argument)
{
	struct kwl_bridge *bridge;
	uint64_t writes;
	uint64_t seen;
	unsigned slot_index;
	unsigned front;
	uint64_t front_seq;
	unsigned show;
	unsigned last_show;
	unsigned fresh;
	int changed;
	int status;
	int32_t pointer_x;
	int32_t pointer_y;

	/* Nothing seen yet, the cursor not shown, the first slot. */
	bridge = argument;
	seen = 0U;
	last_show = 0U;
	slot_index = 0U;
	pointer_x = 0;
	pointer_y = 0;

	/* Shows pictures until told to stop. */
	for (;;) {
		/* Waits for a picture, a write of the box, a wake-up or the idle limit. */
		writes = kwl_cursor_box_wait(bridge->box, seen, &bridge->stop, &bridge->frame_pending, BRIDGE_IDLE_MS, &pointer_x, &pointer_y);
		__atomic_store_n(&bridge->last_wake_ms, (uint32_t)kwl_milliseconds(), __ATOMIC_RELEASE);
		if (bridge_stopped(bridge))
			break;

		/* The picture flag is cleared before the picture is taken, so that one published after the take is not forgotten. */
		(void)__atomic_exchange_n(&bridge->frame_pending, 0U, __ATOMIC_ACQ_REL);

		/* The newest picture, if one was published since the last take. */
		pthread_mutex_lock(&bridge->frame_lock);

		fresh = (unsigned)kwl_bridge_triple_take(&bridge->triple);
		front = bridge->triple.front;
		front_seq = bridge->triple.front_seq;

		pthread_mutex_unlock(&bridge->frame_lock);

		/* A new picture, or a cursor that shows, hides or moves while it shows, changes what is on the display. */
		show = __atomic_load_n(&bridge->cursor_show, __ATOMIC_ACQUIRE);
		changed = 0;
		if (fresh != 0U)
			changed = 1;
		else if (show != last_show)
			changed = 1;
		else if (show != 0U && writes != seen)
			changed = 1;
		seen = writes;
		last_show = show;
		if (!changed)
			continue;

		/* Nothing is shown before the first picture. */
		if (front_seq == 0U)
			continue;

		/* The picture, uploaded and presented. */
		status = bridge_present(bridge, slot_index, front, (int)fresh, (int)show, pointer_x, pointer_y);
		if (status != BRIDGE_CONTINUE)
			break;
		slot_index = (slot_index + 1U) % BRIDGE_SLOTS;
	}

	/* The close sees the end of the thread with this flag, and then joins it. */
	__atomic_store_n(&bridge->exited, 1U, __ATOMIC_RELEASE);

	/* Succeeded: the thread ends. */
	return NULL;
}

/*
 * Shows one picture: waits for the slot to be free, takes the next image of
 * the swapchain, writes the picture (the cursor laid over it) into the
 * slot's upload buffer, records the copy, submits it and presents.
 * Returns BRIDGE_CONTINUE, BRIDGE_STOPPED (the stop flag was seen while
 * waiting) or BRIDGE_FAILED (the failure is recorded for the main thread).
 */
static int
bridge_present(
	struct kwl_bridge *bridge,
	unsigned slot_index,
	unsigned front,
	int fresh,
	int show,
	int32_t x,
	int32_t y)
{
	VkSubmitInfo submit;
	VkPresentInfoKHR present;
	VkPipelineStageFlags wait_stage;
	struct bridge_slot *slot;
	uint64_t started;
	uint64_t ended;
	uint32_t image_index;
	VkResult result;
	int status;

	/* The slot's last submission has finished, so its buffer and command buffer are free. */
	slot = &bridge->slots[slot_index];
	status = bridge_fence_wait(bridge, slot->fence);
	if (status != BRIDGE_CONTINUE)
		return status;

	/* The swapchain's next image. */
	status = bridge_acquire(bridge, slot, &image_index);
	if (status != BRIDGE_CONTINUE)
		return status;

	/* The picture into the upload buffer, with the cursor over it. */
	started = kwl_microseconds();
	kwl_bridge_copy_pixels(slot->upload_map, bridge->frames[front], bridge->width, bridge->height, bridge->swizzle);
	if (show)
		kwl_bridge_blend_cursor(slot->upload_map, bridge->width, bridge->height, bridge->swizzle, bridge->arrow, bridge->arrow_width,
		    bridge->arrow_height, x, y);

	/* A test image's capture takes what is shown. */
	bridge_snapshot_take(bridge, front, show, x, y);

	/* The commands that copy the picture into the image. */
	status = bridge_record(bridge, slot, image_index);
	if (status != BRIDGE_CONTINUE)
		return status;

	/* The slot is busy again from this submission; the commands wait for the image and signal the image's present semaphore. */
	wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.waitSemaphoreCount = 1U;
	submit.pWaitSemaphores = &slot->acquire;
	submit.pWaitDstStageMask = &wait_stage;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &slot->command;
	submit.signalSemaphoreCount = 1U;
	submit.pSignalSemaphores = &bridge->present[image_index];
	result = vkResetFences(bridge->device, 1U, &slot->fence);
	if (result != VK_SUCCESS) {
		bridge_fail(bridge, "submit", (int)result);
		return BRIDGE_FAILED;
	}
	result = vkQueueSubmit(bridge->queue, 1U, &submit, slot->fence);
	if (result != VK_SUCCESS) {
		bridge_fail(bridge, "submit", (int)result);
		return BRIDGE_FAILED;
	}

	/* The image goes to the display after the copy; a swapchain that is no longer optimal still shows it. */
	memset(&present, 0, sizeof(present));
	present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	present.waitSemaphoreCount = 1U;
	present.pWaitSemaphores = &bridge->present[image_index];
	present.swapchainCount = 1U;
	present.pSwapchains = &bridge->output.swapchain;
	present.pImageIndices = &image_index;
	result = vkQueuePresentKHR(bridge->queue, &present);
	if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
		bridge_fail(bridge, "present", (int)result);
		return BRIDGE_FAILED;
	}

	/* The counts of the statistics, and how long this picture took on the thread and since the last one. */
	ended = kwl_microseconds();
	__atomic_fetch_add(&bridge->stat_presents, 1U, __ATOMIC_RELAXED);
	if (!fresh)
		__atomic_fetch_add(&bridge->stat_cursor_presents, 1U, __ATOMIC_RELAXED);
	bridge_max_note(&bridge->stat_upload_max, bridge_ms_ceil(ended - started));
	if (bridge->last_present_us != 0U)
		bridge_max_note(&bridge->stat_gap_max, bridge_ms_ceil(ended - bridge->last_present_us));
	bridge->last_present_us = ended;

	/* Succeeded: the picture is on its way to the display. */
	return BRIDGE_CONTINUE;
}

/*
 * Waits for a fence in steps, looking at the stop flag between them.
 */
static int
bridge_fence_wait(
	struct kwl_bridge *bridge,
	VkFence fence)
{
	VkResult result;

	/* A fence that is not signaled yet is waited for again until the flag says stop. */
	for (;;) {
		result = vkWaitForFences(bridge->device, 1U, &fence, VK_TRUE, BRIDGE_WAIT_NS);
		if (result == VK_SUCCESS)
			break;
		if (result != VK_TIMEOUT) {
			bridge_fail(bridge, "device", (int)result);
			return BRIDGE_FAILED;
		}
		if (bridge_stopped(bridge))
			return BRIDGE_STOPPED;
	}

	/* Succeeded: the fence is signaled. */
	return BRIDGE_CONTINUE;
}

/*
 * Takes the swapchain's next image, waiting in steps and looking at the stop
 * flag between them; the slot's semaphore is signaled when the image is
 * ready.  A swapchain that is suboptimal still gives images.
 */
static int
bridge_acquire(
	struct kwl_bridge *bridge,
	struct bridge_slot *slot,
	uint32_t *image_index)
{
	VkResult result;

	/* An image that is not ready yet is waited for again until the flag says stop. */
	for (;;) {
		result = vkAcquireNextImageKHR(bridge->device, bridge->output.swapchain, BRIDGE_WAIT_NS, slot->acquire, VK_NULL_HANDLE, image_index);
		if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
			break;
		if (result != VK_TIMEOUT && result != VK_NOT_READY) {
			bridge_fail(bridge, "acquire", (int)result);
			return BRIDGE_FAILED;
		}
		if (bridge_stopped(bridge))
			return BRIDGE_STOPPED;
	}

	/* Succeeded: the image is acquired. */
	return BRIDGE_CONTINUE;
}

/*
 * Records the commands that put the picture into the swapchain's image:
 * a copy for the exact path; for the scaled path the image is cleared to
 * black, the picture copied into the stage image and blitted from it to the
 * picture's place; for the centered path the image is cleared and the
 * picture copied to its place.  The image ends in the presentation layout.
 */
static int
bridge_record(
	struct kwl_bridge *bridge,
	struct bridge_slot *slot,
	uint32_t image_index)
{
	VkCommandBufferBeginInfo begin;
	VkBufferImageCopy copy;
	VkImageBlit blit;
	VkClearColorValue black;
	VkImageSubresourceRange range;
	VkImage target;
	VkResult result;

	/* The command buffer is empty and recorded for one submission. */
	target = bridge->output.images[image_index];
	result = vkResetCommandBuffer(slot->command, 0U);
	if (result != VK_SUCCESS) {
		bridge_fail(bridge, "submit", (int)result);
		return BRIDGE_FAILED;
	}
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(slot->command, &begin);
	if (result != VK_SUCCESS) {
		bridge_fail(bridge, "submit", (int)result);
		return BRIDGE_FAILED;
	}

	/* The image is written by transfers; its old contents are not wanted, and the acquire's wait is at the transfer stage. */
	bridge_barrier(slot->command, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
	    VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, VK_ACCESS_TRANSFER_WRITE_BIT);

	/* The copy of the upload buffer's rows, packed, at the picture's own size. */
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = bridge->width;
	copy.imageExtent.height = bridge->height;
	copy.imageExtent.depth = 1U;

	/* What surrounds the picture is black, so every path but the exact one clears the image first. */
	memset(&black, 0, sizeof(black));
	black.float32[3] = 1.0f;
	memset(&range, 0, sizeof(range));
	range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	range.levelCount = 1U;
	range.layerCount = 1U;

	/* The path decides how the picture reaches the image. */
	if (bridge->path == KWL_BRIDGE_PATH_EXACT) {
		/* The picture is the image's size: copied as it is. */
		vkCmdCopyBufferToImage(slot->command, slot->upload, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
	} else if (bridge->path == KWL_BRIDGE_PATH_SCALED) {
		/* Black first, then the picture into the stage image (the stage's last blit read has finished) and from it, enlarged, into its place. */
		vkCmdClearColorImage(slot->command, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1U, &range);
		bridge_barrier(slot->command, bridge->stage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
		    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
		vkCmdCopyBufferToImage(slot->command, slot->upload, bridge->stage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
		bridge_barrier(slot->command, bridge->stage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
		bridge_barrier(slot->command, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
		memset(&blit, 0, sizeof(blit));
		blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.srcSubresource.layerCount = 1U;
		blit.srcOffsets[1].x = (int32_t)bridge->width;
		blit.srcOffsets[1].y = (int32_t)bridge->height;
		blit.srcOffsets[1].z = 1;
		blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.dstSubresource.layerCount = 1U;
		blit.dstOffsets[0].x = bridge->rect.x;
		blit.dstOffsets[0].y = bridge->rect.y;
		blit.dstOffsets[1].x = bridge->rect.x + (int32_t)bridge->rect.width;
		blit.dstOffsets[1].y = bridge->rect.y + (int32_t)bridge->rect.height;
		blit.dstOffsets[1].z = 1;
		vkCmdBlitImage(slot->command, bridge->stage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &blit,
		    VK_FILTER_NEAREST);
	} else {
		/* Black first, then the picture, unscaled, in the middle. */
		vkCmdClearColorImage(slot->command, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1U, &range);
		bridge_barrier(slot->command, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		    VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
		copy.imageOffset.x = bridge->rect.x;
		copy.imageOffset.y = bridge->rect.y;
		vkCmdCopyBufferToImage(slot->command, slot->upload, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
	}

	/* The image is handed to the presentation. */
	bridge_barrier(slot->command, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_TRANSFER_BIT,
	    VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, 0U);
	result = vkEndCommandBuffer(slot->command);
	if (result != VK_SUCCESS) {
		bridge_fail(bridge, "submit", (int)result);
		return BRIDGE_FAILED;
	}

	/* Succeeded: the commands are recorded. */
	return BRIDGE_CONTINUE;
}

/*
 * Records a barrier of one color image: a layout change and the stages and
 * accesses it orders.
 */
static void
bridge_barrier(
	VkCommandBuffer command,
	VkImage image,
	VkImageLayout old_layout,
	VkImageLayout new_layout,
	VkPipelineStageFlags source_stage,
	VkPipelineStageFlags target_stage,
	VkAccessFlags source_access,
	VkAccessFlags target_access)
{
	VkImageMemoryBarrier barrier;

	/* The one image's whole color subresource. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = source_access;
	barrier.dstAccessMask = target_access;
	barrier.oldLayout = old_layout;
	barrier.newLayout = new_layout;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(command, source_stage, target_stage, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
}

/*
 * Keeps a copy of the picture shown, with the cursor laid, in the BGRA order
 * of the frames (a test image's capture; nothing is done without one).
 */
static void
bridge_snapshot_take(
	struct kwl_bridge *bridge,
	unsigned front,
	int show,
	int32_t x,
	int32_t y)
{
	/* Only a build with the capture keeps a copy. */
	if (bridge->snapshot == NULL)
		return;

	/* The copy and its description change together, away from the capture's reading. */
	pthread_mutex_lock(&bridge->frame_lock);

	kwl_bridge_copy_pixels(bridge->snapshot, bridge->frames[front], bridge->width, bridge->height, 0);
	bridge->shot.path = bridge->path;
	bridge->shot.rect = bridge->rect;
	bridge->shot.scale = bridge->scale;
	bridge->shot.cursor_x = INT32_MIN;
	bridge->shot.cursor_y = INT32_MIN;
	if (show) {
		kwl_bridge_blend_cursor(bridge->snapshot, bridge->width, bridge->height, 0, bridge->arrow, bridge->arrow_width, bridge->arrow_height, x, y);
		bridge->shot.cursor_x = x;
		bridge->shot.cursor_y = y;
	}
	bridge->snapshot_valid = 1;

	pthread_mutex_unlock(&bridge->frame_lock);
}

/*
 * Records that the thread failed and wakes the main thread, which logs it
 * and ends the compositor.
 */
static void
bridge_fail(
	struct kwl_bridge *bridge,
	const char *site,
	int result)
{
	/* Where and how, before the flag that publishes them. */
	bridge->fail_site = site;
	bridge->fail_result = result;
	__atomic_store_n(&bridge->failed, 1U, __ATOMIC_RELEASE);

	/* The main thread looks at the flag at its next turn. */
	kwl_thread_wake(bridge->wake);
}

/* Rounds microseconds up to whole milliseconds, so that a nonzero time is never shown as 0. */
static uint32_t
bridge_ms_ceil(
	uint64_t microseconds)
{
	uint64_t milliseconds;

	/* Up, and no further than a 32 bit counter holds. */
	milliseconds = (microseconds + 999U) / 1000U;
	if (milliseconds > (uint64_t)UINT32_MAX)
		return UINT32_MAX;

	/* The whole milliseconds. */
	return (uint32_t)milliseconds;
}

/*
 * Raises a window's maximum.  One thread writes it and the main thread
 * clears it when it logs; a value lost to that race is only a statistic.
 */
static void
bridge_max_note(
	uint32_t *maximum,
	uint32_t value)
{
	uint32_t old;

	/* The larger of the two stays. */
	old = __atomic_load_n(maximum, __ATOMIC_RELAXED);
	if (value > old)
		__atomic_store_n(maximum, value, __ATOMIC_RELAXED);
}

/* Tells whether the stop flag is set (1) or not (0). */
static int
bridge_stopped(
	const struct kwl_bridge *bridge)
{
	unsigned stopped;

	/* The flag the close sets. */
	stopped = __atomic_load_n(&bridge->stop, __ATOMIC_ACQUIRE);
	if (stopped != 0U)
		return 1;

	/* Not asked to stop. */
	return 0;
}

/*
 * Destroys what a bridge holds, whatever part of it was made, and frees it:
 * the device first waits until its work is done, then the slots, the stage
 * image, the swapchain and the surface go, the display's permission is given
 * back, and the device with them.  No thread of the bridge runs any more.
 */
static void
bridge_destroy(
	struct kwl_bridge *bridge)
{
	struct bridge_slot *slot;
	unsigned index;

	/* The device's work is finished before anything it uses is destroyed. */
	if (bridge->device != VK_NULL_HANDLE)
		(void)vkDeviceWaitIdle(bridge->device);

	/* Each slot's objects. */
	if (bridge->device != VK_NULL_HANDLE) {
		for (index = 0U; index < BRIDGE_SLOTS; index++) {
			slot = &bridge->slots[index];
			if (slot->upload_map != NULL)
				vkUnmapMemory(bridge->device, slot->upload_memory);
			if (slot->upload != VK_NULL_HANDLE)
				vkDestroyBuffer(bridge->device, slot->upload, NULL);
			if (slot->upload_memory != VK_NULL_HANDLE)
				vkFreeMemory(bridge->device, slot->upload_memory, NULL);
			if (slot->fence != VK_NULL_HANDLE)
				vkDestroyFence(bridge->device, slot->fence, NULL);
			if (slot->acquire != VK_NULL_HANDLE)
				vkDestroySemaphore(bridge->device, slot->acquire, NULL);
		}

		/* The command pool frees the command buffers. */
		if (bridge->pool != VK_NULL_HANDLE)
			vkDestroyCommandPool(bridge->device, bridge->pool, NULL);

		/* The present semaphores. */
		if (bridge->present != NULL) {
			for (index = 0U; index < bridge->output.image_count; index++) {
				if (bridge->present[index] != VK_NULL_HANDLE)
					vkDestroySemaphore(bridge->device, bridge->present[index], NULL);
			}
		}

		/* The stage image. */
		if (bridge->stage != VK_NULL_HANDLE)
			vkDestroyImage(bridge->device, bridge->stage, NULL);
		if (bridge->stage_memory != VK_NULL_HANDLE)
			vkFreeMemory(bridge->device, bridge->stage_memory, NULL);
	}

	/* The swapchain and the surface (also made in part), then the display's permission. */
	vkdemo_display_close(bridge->instance, bridge->device, &bridge->output);
	if (bridge->claimed)
		kwl_os_display_release(bridge->server, bridge->physical, bridge->display);

	/* The device goes after everything made on it. */
	if (bridge->device != VK_NULL_HANDLE) {
		vkDestroyDevice(bridge->device, NULL);
		bridge->device = VK_NULL_HANDLE;
	}

	/* The host memory. */
	for (index = 0U; index < 3U; index++)
		free(bridge->frames[index]);
	free(bridge->snapshot);
	free(bridge->present);
	free(bridge->modes);
	free(bridge->arrow);
	if (bridge->lock_ready)
		pthread_mutex_destroy(&bridge->frame_lock);
	free(bridge);
}

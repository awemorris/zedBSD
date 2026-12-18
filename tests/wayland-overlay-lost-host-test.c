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
 * It checks that the loss drops the overlay's state without the refusal's
 * latch, draws the whole output, and schedules a hiding with the next
 * frame; that the buffer the output showed is then composed (a paused
 * video stays on screen) while the next buffer goes to the overlay again;
 * that a schedule reporting the loss (VK_SUBOPTIMAL_KHR) is no refusal
 * while one reporting a refusal still latches the surface composed; and
 * that the state still goes with the frame drawn after the pass.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland tests/wayland-overlay-lost-host-test.c -o <out> && <out>
 */

#include "userland/desktop/wayland/overlay.c"

#include <stdlib.h>

/* The simulated overlay plane's counts: schedules seen through commits, and the overlay commits. */
static unsigned commits;

/* The case's server, compositor state, surface, buffers and their imports. */
static struct kwl_server *server;
static struct kwl_compose *compose;
static struct kwl_object surface;
static struct kwl_object buffer_a;
static struct kwl_object buffer_b;
static struct kwl_import import_a;
static struct kwl_import import_b;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void test_reset(void);
static void test_buffer(struct kwl_object *buffer, struct kwl_import *import, uint64_t handle);
static void case_lost_composes_again(void);
static void case_suboptimal_is_no_refusal(void);
static void case_lost_without_overlay(void);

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

	/* Reports the tally. */
	printf("wayland-overlay-lost-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/*
 * The loss drops the state without the latch, draws the whole output and
 * hides the plane with the next frame; the shown buffer is composed, the
 * next one goes to the overlay.
 */
static void
case_lost_composes_again(
	void)
{
	struct kwl_frame_slot *slot;
	int fast;

	/* The video on the overlay, the frame that carried it done. */
	test_reset();
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && server->overlay_active == 1U, "lost: on the overlay");
	slot = &compose->slots[0];
	kwl_overlay_frame_take(server, slot);
	check(slot->overlay_valid && slot->overlay.shown == 1U, "lost: the frame carries the state");
	kwl_overlay_frame_done(server, slot, VK_SUCCESS);
	server->dirty = 0U;

	/* The output takes it off by itself. */
	kwl_overlay_lost(server);
	check(server->overlay_active == 0U, "lost: the overlay's state goes");
	check(surface.overlay_refused == 0U, "lost: not refused");
	check(server->dirty == 1U, "lost: the whole output is drawn");
	check(server->overlay_lost_handle == 11U, "lost: the shown buffer is kept composed");
	kwl_overlay_frame_take(server, slot);
	check(slot->overlay_valid && slot->overlay.shown == 0U, "lost: the next frame hides the plane");
	kwl_overlay_frame_done(server, slot, VK_SUBOPTIMAL_KHR);
	check(surface.overlay_refused == 0U, "lost: the hiding's report is no refusal");

	/* A pass with the same buffer composes it. */
	server->dirty = 0U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && server->overlay_active == 0U, "lost: the same buffer is composed");
	check(!compose->overlay_pending_valid, "lost: no state for it");

	/* The next buffer goes to the overlay again. */
	surface.current = &buffer_b;
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && server->overlay_active == 1U, "lost: the next buffer is on the overlay");
	check(server->overlay_lost_handle == 0U, "lost: composed no longer");
	check(compose->overlay_pending_valid && compose->overlay_pending.handle == 12U, "lost: its state waits for the frame");
}

/* A schedule reporting the loss is no refusal; one reporting a refusal latches the surface composed. */
static void
case_suboptimal_is_no_refusal(
	void)
{
	struct kwl_frame_slot *slot;
	int fast;

	/* The video on the overlay; its frame's schedule reports a loss. */
	test_reset();
	fast = kwl_overlay_pass(server, &surface, 0U);
	check(fast == 0 && server->overlay_active == 1U, "suboptimal: on the overlay");
	slot = &compose->slots[0];
	kwl_overlay_frame_take(server, slot);
	kwl_overlay_frame_done(server, slot, VK_SUBOPTIMAL_KHR);
	check(surface.overlay_refused == 0U && server->overlay_active == 1U, "suboptimal: still on the overlay");

	/* A refusal is as before: the surface is composed from then on. */
	server->overlay_active = 0U;
	fast = kwl_overlay_pass(server, &surface, 0U);
	kwl_overlay_frame_take(server, slot);
	kwl_overlay_frame_done(server, slot, VK_ERROR_OUT_OF_DATE_KHR);
	check(surface.overlay_refused == 1U, "suboptimal: a refusal still latches");
	check(server->overlay_active == 0U, "suboptimal: the refused one is composed");
	(void)fast;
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
	surface.current = &buffer_a;
	commits = 0U;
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

/* Nothing to destroy. */
void
kl_backend_gpu_overlay_destroy(
	VkSwapchainKHR swapchain,
	uint64_t handle)
{
	(void)swapchain;
	(void)handle;
}

/* A commit is counted. */
VkResult
kl_backend_gpu_overlay_commit(
	VkSwapchainKHR swapchain,
	const struct kl_backend_gpu_overlay_state *state)
{
	(void)swapchain;
	(void)state;

	/* Committed. */
	commits++;
	return VK_SUCCESS;
}

/* The output reads no buffer. */
int
kl_backend_gpu_overlay_in_use(
	VkSwapchainKHR swapchain,
	uint64_t handle)
{
	(void)swapchain;
	(void)handle;

	/* Free. */
	return 0;
}

/* The surface's size: the output's. */
void
kwl_surface_size(
	const struct kwl_object *object,
	uint32_t *width,
	uint32_t *height)
{
	(void)object;

	/* Full screen. */
	*width = 1920U;
	*height = 1080U;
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

/* Buffer holds are not counted. */
void
kwl_buffer_get(
	struct kwl_object *buffer)
{
	(void)buffer;
}

/* Buffer holds are not counted. */
void
kwl_buffer_put(
	struct kwl_object *buffer)
{
	(void)buffer;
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

/* The clock stands. */
uint64_t
kwl_milliseconds(
	void)
{
	/* Always the same time. */
	return 1000U;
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

/* No timers run. */
void
kwl_timer_set(
	struct kwl_server *owner,
	struct kwl_timer *timer,
	uint64_t at_ms)
{
	(void)owner;
	(void)timer;
	(void)at_ms;
}

/* No timers run. */
void
kwl_timer_disarm(
	struct kwl_timers *timers,
	struct kwl_timer *timer)
{
	(void)timers;
	(void)timer;
}

/* The loop is not woken. */
void
kwl_thread_wake(
	int descriptor)
{
	(void)descriptor;
}

/* No glass. */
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
	(void)object;
	*x = 0;
	*y = 0;
	*width = 1920U;
	*height = 1080U;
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
kwl_ime_popup_showing(
	const struct kwl_server *owner)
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

/* Nothing covers the video. */
int
kwl_menu_is_open(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_shot_waiting(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_screenshot_waiting(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_admin_ask_showing(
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

/* Nothing covers the video. */
int
kwl_bluetooth_is_open(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_network_is_open(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_volume_is_open(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_status_panel_is_open(
	void)
{
	/* Not shown. */
	return 0;
}

/* Nothing covers the video. */
int
kwl_power_menu_is_open(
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

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the compositor tells its clients about the
 * overlay plane (userland/desktop/wayland/overlay.c, the overlay_caps event
 * of kl_gpu_buffer_v1), on a simulated backend overlay plane
 * (kl_backend_gpu_overlay_*) with two clients, each with one bound factory.
 *
 * It checks that a factory bound before the output's capabilities are
 * known is told nothing; that the first pass on a usable output tells
 * every factory the NV12 overlay, below the primary, with its largest
 * source and destination, and that later passes tell nothing again; that
 * an output unusable for the overlay (turned), or closed, is told as
 * nothing and the usable output again as the overlay; that a surface the
 * overlay refused changes nothing that any client is told, also while the
 * capability is asked again after long refusals; and that an output without
 * NV12 is told as nothing.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland tests/wayland-overlay-caps-host-test.c \
 *    userland/desktop/wayland/client-units.c -o <out> -lm && <out>
 */

#include "userland/desktop/wayland/overlay.c"
#include "userland/desktop/wayland/overlay-state.c"

#include <stdlib.h>

/* The most events recorded in one case. */
#define TOLD_MAX	16U

/* One event a factory was told. */
struct told_event {
	struct kwl_object *factory;
	struct kl_backend_gpu_overlay_caps caps;
};

/* The simulated overlay plane's counts and answers: commits, an output without NV12, a refused import. */
static unsigned commits;
static int none_nv12;
static int import_refused;
static VkResult query_result;
static uint64_t clock_ms;

/* The events the factories were told, in order, and how many. */
static struct told_event told[TOLD_MAX];
static unsigned told_count;

/* The case's server, compositor state, clients, their factories, the video surface and its buffer. */
static struct kwl_server *server;
static struct kwl_compose *compose;
static struct kwl_client client_a;
static struct kwl_client client_b;
static struct kwl_object factory_a;
static struct kwl_object factory_b;
static struct kwl_object factory_a2;
static struct kwl_object surface;
static struct kwl_object buffer;
static struct kwl_import import;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void test_reset(void);
static int told_nv12(const struct told_event *event);
static int told_nothing(const struct told_event *event);
static void case_bind_then_known(void);
static void case_unusable_and_closed(void);
static void case_refused_client(void);
static void case_no_nv12(void);

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The cases, each from a fresh output. */
	case_bind_then_known();
	case_unusable_and_closed();
	case_refused_client();
	case_no_nv12();

	/* Reports the tally. */
	printf("wayland-overlay-caps-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* A factory bound before the capabilities are known is told nothing; the first pass tells every factory once. */
static void
case_bind_then_known(
	void)
{
	/* Bound before any pass. */
	test_reset();
	kwl_overlay_caps_bind(server, &factory_a);
	check(told_count == 1U && told[0].factory == &factory_a && told_nothing(&told[0]), "bind: told nothing before the output is known");

	/* The first pass on the usable output. */
	told_count = 0U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(told_count == 2U, "known: both factories told");
	check(told_count >= 2U && told_nv12(&told[0]) && told_nv12(&told[1]), "known: the NV12 overlay below the primary");
	check(told[0].caps.max_src_width == 4096U && told[0].caps.max_src_height == 4320U &&
	      told[0].caps.max_dst_width == 1920U && told[0].caps.max_dst_height == 1080U, "known: the largest source and destination");

	/* A later pass tells nothing new. */
	told_count = 0U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(told_count == 0U, "known: not told again");

	/* A factory bound now is told what the others were. */
	kwl_overlay_caps_bind(server, &factory_b);
	check(told_count == 1U && told[0].factory == &factory_b && told_nv12(&told[0]), "bind: told the overlay once known");
}

/* An output unusable for the overlay, then usable again, then closed. */
static void
case_unusable_and_closed(
	void)
{
	/* Known first. */
	test_reset();
	(void)kwl_overlay_pass(server, &surface, 0U);

	/* Turned: unusable for the overlay. */
	told_count = 0U;
	compose->rotation = 90U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(told_count == 2U && told_nothing(&told[0]) && told_nothing(&told[1]), "turned: told nothing");

	/* Back. */
	told_count = 0U;
	compose->rotation = 0U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(told_count == 2U && told_nv12(&told[0]) && told_nv12(&told[1]), "back: told the overlay");

	/* Closed. */
	told_count = 0U;
	kwl_overlay_output_closed(server);
	check(told_count == 2U && told_nothing(&told[0]) && told_nothing(&told[1]), "closed: told nothing");
}

/* The overlay refuses a surface: no client is told anything, then or later. */
static void
case_refused_client(
	void)
{
	/* Known and watched, then the video's import is refused. */
	test_reset();
	(void)kwl_overlay_pass(server, &surface, 0U);
	told_count = 0U;
	import_refused = 1;
	buffer.overlay_handle = 0U;
	surface.overlay_pictures++;
	clock_ms += 33U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_machine.state == KWL_OVERLAY_BACKOFF && surface.overlay_memory.wait_ms == 1000U, "refused: it waits");
	check(told_count == 0U, "refused: the caps are unchanged");

	/* A factory bound later is told what the others were. */
	memset(&factory_a2, 0, sizeof(factory_a2));
	factory_a2.id = 9U;
	factory_a2.kind = KWL_FACTORY;
	factory_a2.client = &client_a;
	kwl_overlay_caps_bind(server, &factory_a2);
	check(told_count == 1U && told_nv12(&told[0]), "refused: a later binding told the overlay");

	/* The wait at its limit asks the output again; while it cannot say, nothing is told. */
	told_count = 0U;
	surface.overlay_memory.wait_ms = 16000U;
	clock_ms += 1100U;
	(void)kwl_overlay_pass(server, &surface, 0U);
	clock_ms += 33U;
	surface.overlay_pictures++;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(surface.overlay_memory.wait_ms == 32000U && server->overlay_caps_ask == 1U, "refused: asked again at 32 s");
	query_result = VK_NOT_READY;
	(void)kwl_overlay_pass(server, &surface, 0U);
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_caps_ask == 1U && server->overlay_caps_valid == 1U, "refused: the old caps kept while asking");
	query_result = VK_SUCCESS;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(server->overlay_caps_ask == 0U && told_count == 0U, "refused: nothing told for the same caps");
}

/* An output whose overlay has no NV12 is told as nothing. */
static void
case_no_nv12(
	void)
{
	/* The first pass on such an output. */
	test_reset();
	none_nv12 = 1;
	(void)kwl_overlay_pass(server, &surface, 0U);
	check(told_count == 2U && told_nothing(&told[0]) && told_nothing(&told[1]), "no NV12: told nothing");
	none_nv12 = 0;
}

/* Reports whether an event told the NV12 overlay, below the primary. */
static int
told_nv12(
	const struct told_event *event)
{
	/* NV12 and below. */
	if ((event->caps.formats & KL_BACKEND_GPU_OVERLAY_FORMAT_NV12) == 0U)
		return 0;
	if ((event->caps.flags & KL_BACKEND_GPU_OVERLAY_BELOW) == 0U)
		return 0;

	/* Told. */
	return 1;
}

/* Reports whether an event told that nothing can be shown. */
static int
told_nothing(
	const struct told_event *event)
{
	/* Every field zero. */
	if (event->caps.formats != 0U || event->caps.flags != 0U)
		return 0;
	if (event->caps.max_src_width != 0U || event->caps.max_dst_width != 0U)
		return 0;

	/* Nothing. */
	return 1;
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

/* Starts a 1080p output, two clients each with a factory, and client A's full-screen NV12 surface. */
static void
test_reset(
	void)
{
	/* The server and its compositor state (never freed: one case at a time). */
	server = calloc(1U, sizeof(*server));
	compose = calloc(1U, sizeof(*compose));
	if (server == NULL || compose == NULL) {
		printf("wayland-overlay-caps-host-test: no memory\n");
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

	/* The clients, each with a factory; A also has the surface. */
	memset(&client_a, 0, sizeof(client_a));
	memset(&client_b, 0, sizeof(client_b));
	memset(&factory_a, 0, sizeof(factory_a));
	memset(&factory_b, 0, sizeof(factory_b));
	memset(&surface, 0, sizeof(surface));
	client_a.server = server;
	client_b.server = server;
	client_a.next = &client_b;
	server->clients = &client_a;
	factory_a.id = 3U;
	factory_a.kind = KWL_FACTORY;
	factory_a.client = &client_a;
	factory_b.id = 3U;
	factory_b.kind = KWL_FACTORY;
	factory_b.client = &client_b;
	surface.id = 7U;
	surface.kind = KWL_SURFACE;
	surface.client = &client_a;
	surface.mapped = 1U;
	surface.fullscreen = 1U;
	factory_a.next = &surface;
	client_a.objects = &factory_a;
	client_b.objects = &factory_b;

	/* The surface's buffer, already imported. */
	memset(&buffer, 0, sizeof(buffer));
	memset(&import, 0, sizeof(import));
	import.width = 1920U;
	import.height = 1080U;
	import.nv12 = 1U;
	buffer.import = &import;
	buffer.has_scanout_desc = 1U;
	buffer.scanout_size = 64U;
	buffer.scanout_fd = 3;
	buffer.overlay_handle = 11U;
	surface.current = &buffer;
	commits = 0U;
	import_refused = 0;
	none_nv12 = 0;
	told_count = 0U;
	query_result = VK_SUCCESS;
	clock_ms = 1000U;
}

/* The output's overlay: NV12 (unless none_nv12), the output's size, below the primary. */
VkResult
kl_backend_gpu_overlay_query(
	VkSwapchainKHR swapchain,
	struct kl_backend_gpu_overlay_caps *caps)
{
	(void)swapchain;

	/* The case's answer. */
	if (query_result != VK_SUCCESS)
		return query_result;

	/* One plane. */
	caps->formats = none_nv12 ? 0U : KL_BACKEND_GPU_OVERLAY_FORMAT_NV12;
	caps->flags = KL_BACKEND_GPU_OVERLAY_BELOW;
	caps->max_src_width = 4096U;
	caps->max_src_height = 4320U;
	caps->max_dst_width = 1920U;
	caps->max_dst_height = 1080U;
	return VK_SUCCESS;
}

/* An import: refused when import_refused, else a new handle. */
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
	if (import_refused) {
		*handle = 0U;
		return VK_ERROR_FEATURE_NOT_PRESENT;
	}

	/* Imported. */
	*handle = 21U;
	return VK_SUCCESS;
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

/* Nothing is scheduled, so nothing waits for an answer. */
VkResult
kl_backend_gpu_overlay_answer(
	VkSwapchainKHR swapchain)
{
	(void)swapchain;
	return VK_SUCCESS;
}

/* The pass's counters read no clock here. */
uint64_t
kwl_cycles(
	void)
{
	return 0U;
}

/* No timer is armed. */
int
kwl_timer_armed(
	const struct kwl_timer *timer)
{
	(void)timer;
	return 0;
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

/* No frame is still to be shown. */
int
kwl_compose_showing(
	const struct kwl_server *owner)
{
	(void)owner;
	return 0;
}

/* The clock stands. */
uint64_t
kwl_milliseconds(
	void)
{
	/* The case's clock. */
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
kwl_power_dialog_showing(
	struct kwl_server *owner)
{
	(void)owner;

	/* Not shown. */
	return 0;
}

/* No other output. */
unsigned
kwl_outputs(
	struct kwl_server *owner,
	struct kwl_plane_rect *outputs)
{
	(void)owner;
	memset(outputs, 0, KWL_PLANE_SLOTS * sizeof(outputs[0]));

	/* Every slot, none shown. */
	return KWL_PLANE_SLOTS;
}

/* No solid look, no blur's reach and no box of any of the compositor's UI. */
int
kwl_glass_solid(
	const struct kwl_server *owner)
{
	(void)owner;

	/* Glass. */
	return 0;
}

uint32_t
kwl_backdrop_reach(
	void)
{
	/* None. */
	return 0U;
}

int
kwl_menu_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_network_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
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
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_power_menu_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_volume_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_status_panel_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_arrange_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_apps_bar_popup_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_titlebar_suggestions_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_ime_popup_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_popup_box(
	struct kwl_server *owner,
	struct kwl_overlay_box *box)
{
	(void)owner;
	(void)box;

	/* Not shown. */
	return 0;
}

int
kwl_compose_cursor_box(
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

/* Records what a factory is told. */
int
kl_backend_gpu_overlay_caps(
	const struct kl_backend_protocol_host *host,
	struct kl_backend_resource *factory,
	const struct kl_backend_gpu_overlay_caps *caps)
{
	(void)host;

	/* The next record, if there is room. */
	if (told_count < TOLD_MAX) {
		told[told_count].factory = (struct kwl_object *)factory;
		told[told_count].caps = *caps;
	}
	told_count++;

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

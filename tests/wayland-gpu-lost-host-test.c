/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the compositor's finding of a GPU loss
 * (userland/desktop/wayland/gpu-lost.c) and of the state it follows.
 *
 * It checks that a call naming the loss records it once with its site and
 * wakes the event loop, that a failure the frame fences show to be a loss
 * is one while any other failure is not, that a loss already being
 * answered explains every later failure, and that nothing is asked
 * without a device.
 *
 * It then checks the let-go of the GPU (kwl_gpu_release): the order of the
 * steps, that each GPU buffer's image and overlay hold go while the
 * buffer stays, that a surface showing a wl_shm buffer is marked to be
 * copied again while another is not, that the output is marked not open,
 * and that every configured toplevel and the desktop are configured again
 * while a failed client's windows are not, and that every buffer's count of
 * the drawings that read it starts again.
 *
 * It last checks the device's return (kwl_gpu_tick): that the first
 * question is asked at once, that an answer of no device waits 250 ms and
 * then longer up to 2 s, that a device found builds the compositor again
 * (the device, the capture and the network displays) and configures the
 * windows, that a device that cannot be opened is let go of and asked
 * about again, and that a device away for 60 s ends the compositor.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland tests/wayland-gpu-lost-host-test.c -o <out> && <out>
 */

#include "userland/desktop/wayland/gpu-lost.c"

#include <stdlib.h>
#include <string.h>

/* The result the stubbed fences report, and how many times the stubs were reached. */
static VkResult stub_fence_status;
static unsigned stub_status_calls;
static unsigned stub_wakes;
static int stub_wake_descriptor;

/* The steps the let-go took, in order, as letters (see the stubs). */
static char steps[64];
static unsigned step_count;

/* The configures sent, the desktop's among them. */
static unsigned configures_sent;
static unsigned desktop_configures;

/* The images and overlay holds let go. */
static unsigned imports_destroyed;
static unsigned overlays_released;
static unsigned shm_images_destroyed;

/* The clock the stubs share, how far each look at it moves it, and the waits made. */
static uint64_t stub_clock_now;
static uint64_t stub_clock_step = 10U;
static unsigned long stub_sleeps[64];
static unsigned stub_sleep_count;

/* The start's wait: whether the system names a reason, the opens' answers in order (the last repeats), whether a failed open leaves a compositor, and when the stop request comes. */
static int stub_reason_known;
static int stub_open_answers[16];
static unsigned stub_open_answer_count;
static int stub_open_leaves;
static unsigned stub_stop_at;
static unsigned stub_stop_after_opens;
static unsigned stub_opens;
static int stub_clock_fails;
static unsigned stub_stopped_calls;
static unsigned stub_closes;

/* The case's server and compositor. */
static struct kwl_server *server;
static struct kwl_compose *compose;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static int site_is(const char *name);
static void test_reset(void);
static void case_named_loss(void);
static void case_loss_recorded_once(void);
static void case_fence_confirms(void);
static void case_other_failure(void);
static void case_loss_explains_later_failures(void);
static void case_without_device(void);
static void case_release_order(void);
static void case_release_clients(void);
static void case_probe_asked_at_once(void);
static void case_probe_backoff(void);
static void case_probe_restores(void);
static void case_restore_fails(void);
static void case_probe_limit(void);
static void case_start_found_first(void);
static void case_start_backoff(void);
static void case_start_limit(void);
static void case_start_not_waited(void);
static void case_start_other_error(void);
static void case_start_stopped(void);
static void case_start_leftover(void);
static void case_start_stop_at_limit(void);
static void case_start_clock_fails(void);
static void start_reset(void);
static void released(uint64_t at);
static void step(char letter);

/*
 * Reports a stubbed fence's state.
 */
VkResult
vkGetFenceStatus(
	VkDevice device,
	VkFence fence)
{
	(void)device;
	(void)fence;

	/* The count of fences looked at, and what they say. */
	stub_status_calls++;
	return stub_fence_status;
}

/*
 * Counts a wake of the event loop.
 */
void
kwl_thread_wake(
	int descriptor)
{
	/* The descriptor the wake was written to, and one wake more. */
	stub_wake_descriptor = descriptor;
	stub_wakes++;
}

/*
 * Reports a time that moves on with each call.
 */
uint64_t
kwl_milliseconds(
	void)
{
	/* A clock that fails, as the real one does when clock_gettime fails. */
	if (stub_clock_fails != 0)
		return UINT64_MAX;

	/* A clock that moves, so that the loss's time is not zero. */
	stub_clock_now += stub_clock_step;
	return stub_clock_now;
}

/*
 * A wait that only moves the clock and notes its length.
 */
int
nanosleep(
	const struct timespec *length,
	struct timespec *remaining)
{
	unsigned long milliseconds;

	(void)remaining;
	milliseconds = (unsigned long)length->tv_sec * 1000UL + (unsigned long)length->tv_nsec / 1000000UL;
	stub_clock_now += milliseconds;
	if (stub_sleep_count < sizeof(stub_sleeps) / sizeof(stub_sleeps[0]))
		stub_sleeps[stub_sleep_count] = milliseconds;
	stub_sleep_count++;
	return 0;
}

/*
 * The reason for the lack of a GPU the system gives, when the case sets one.
 */
int
kl_backend_gpu_unavailable_reason(
	char *text,
	size_t size)
{
	if (stub_reason_known == 0)
		return -1;
	(void)snprintf(text, size, "the GPU is held back");
	return 0;
}

/*
 * Whether the compositor was asked to end: from the call numbered stub_stop_at (1 is the first) on.
 */
static int
stub_stopped(
	void)
{
	stub_stopped_calls++;
	if (stub_stop_after_opens != 0U && stub_opens >= stub_stop_after_opens)
		return 1;
	return stub_stop_at != 0U && stub_stopped_calls >= stub_stop_at;
}

/*
 * Notes a step of the let-go.
 */
static void
step(
	char letter)
{
	/* The letter, while there is room. */
	if (step_count + 1U < sizeof(steps)) {
		steps[step_count] = letter;
		step_count++;
		steps[step_count] = '\0';
	}
}

/*
 * Stubs of the steps the let-go takes in other files; each notes itself.
 */
void
kwl_compose_quiesce(
	struct kwl_server *server_given)
{
	(void)server_given;
	step('q');
}

void
kwl_shot_close(
	struct kwl_server *server_given)
{
	(void)server_given;
	step('s');
}

void
kwl_screenshot_close(
	struct kwl_server *server_given)
{
	(void)server_given;
	step('p');
}

void
kwl_record_gpu_gone(
	struct kwl_server *server_given)
{
	(void)server_given;
}

void
kwl_retire_flush(
	struct kwl_server *server_given)
{
	(void)server_given;
	step('r');
}

void
kwl_netdisp_stop(
	struct kwl_server *server_given)
{
	(void)server_given;
	step('n');
}

void
kwl_compose_close(
	struct kwl_server *server_given)
{
	/* The compositor goes with its instance. */
	step('c');
	stub_closes++;
	free(server_given->compose);
	server_given->compose = NULL;
}

void
kwl_overlay_buffer_release(
	struct kwl_server *server_given,
	struct kwl_object *buffer)
{
	(void)server_given;
	(void)buffer;
	overlays_released++;
}

void
kwl_import_destroy(
	struct kwl_object *buffer)
{
	/* The image goes; the buffer stays. */
	free(buffer->import);
	buffer->import = NULL;
	imports_destroyed++;
}

void
kwl_shm_image_destroy(
	struct kwl_server *server_given,
	struct kwl_object *surface)
{
	(void)server_given;
	(void)surface;
	shm_images_destroyed++;
}

int
kwl_window_send_configure(
	struct kwl_object *surface)
{
	(void)surface;
	configures_sent++;
	return 0;
}

void
kwl_desktop_reconfigure(
	struct kwl_server *server_given)
{
	(void)server_given;
	desktop_configures++;
	step('d');
}


/*
 * Stubs of the questions the thread asks and of the start's opens: the
 * thread runs where it is started, and the instance reports the devices the
 * case sets.
 */
static unsigned stub_devices;
static VkResult stub_instance_result;
static unsigned stub_threads_started;
static unsigned stub_instances_made;
static unsigned stub_instances_destroyed;
static int stub_thread_run;
static int stub_open_error;
static unsigned stub_shots_opened;
static unsigned stub_netdisps_started;
static unsigned stub_fatals;
static uint64_t stub_timer_at;
static unsigned stub_timer_sets;

VkResult
vkCreateInstance(
	const VkInstanceCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkInstance *instance)
{
	(void)info;
	(void)allocator;
	if (stub_instance_result == VK_SUCCESS) {
		*instance = (VkInstance)(uintptr_t)0x3000U;
		stub_instances_made++;
	}
	return stub_instance_result;
}

VkResult
vkEnumeratePhysicalDevices(
	VkInstance instance,
	uint32_t *count,
	VkPhysicalDevice *devices)
{
	(void)instance;
	(void)devices;
	*count = stub_devices;
	return VK_SUCCESS;
}

void
vkDestroyInstance(
	VkInstance instance,
	const VkAllocationCallbacks *allocator)
{
	(void)instance;
	(void)allocator;
	stub_instances_destroyed++;
}

int
kwl_thread_start_detached(
	const char *name,
	void *(*run)(void *),
	void *argument)
{
	(void)name;

	/* The thread's work is done where it is started; a case may make the start fail. */
	stub_threads_started++;
	if (stub_thread_run == 0)
		return EAGAIN;
	(void)run(argument);
	return 0;
}

void
kwl_thread_ended(
	const char *name)
{
	(void)name;
}

int
kwl_compose_open(
	struct kwl_server *server_given)
{
	unsigned index;
	int answer;

	/* The start's wait gives a list of answers; more opens than any case needs is a loop that does not end. */
	stub_opens++;
	if (stub_opens > 100U) {
		printf("FAIL open guard: more than 100 opens\n");
		exit(2);
	}
	if (stub_open_answer_count != 0U) {
		index = stub_opens - 1U;
		if (index >= stub_open_answer_count)
			index = stub_open_answer_count - 1U;
		answer = stub_open_answers[index];
		server_given->compose = NULL;
		if (answer == 0 || stub_open_leaves != 0) {
			server_given->compose = calloc(1U, sizeof(*server_given->compose));
			if (server_given->compose == NULL)
				exit(2);
		}
		return answer;
	}

	/* What an open that fails leaves behind: a compositor made in part, which the let-go must close. */
	server_given->compose = calloc(1U, sizeof(*server_given->compose));
	if (server_given->compose == NULL)
		exit(2);
	return stub_open_error;
}

void
kwl_shot_open(
	struct kwl_server *server_given)
{
	(void)server_given;
	stub_shots_opened++;
}

void
kwl_netdisp_start(
	struct kwl_server *server_given)
{
	(void)server_given;
	stub_netdisps_started++;
}

void
kwl_fatal(
	const char *format,
	...)
{
	(void)format;
	stub_fatals++;
}

void
kwl_timer_wake_at(
	struct kwl_server *server_given,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server_given;
	(void)timer;
	(void)name;
	stub_timer_at = at_ms;
	stub_timer_sets++;
}

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The cases, each from a fresh server. */
	case_named_loss();
	case_loss_recorded_once();
	case_fence_confirms();
	case_other_failure();
	case_loss_explains_later_failures();
	case_without_device();
	case_release_order();
	case_release_clients();
	case_probe_asked_at_once();
	case_probe_backoff();
	case_probe_restores();
	case_restore_fails();
	case_probe_limit();
	case_start_found_first();
	case_start_backoff();
	case_start_limit();
	case_start_not_waited();
	case_start_other_error();
	case_start_stopped();
	case_start_leftover();
	case_start_stop_at_limit();
	case_start_clock_fails();

	/* The result. */
	printf("wayland-gpu-lost-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/*
 * Counts a check and reports a failed one.
 */
static void
check(
	int condition,
	const char *name)
{
	/* One check more. */
	checks++;

	/* A failed one is told by its name. */
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
}

/*
 * Tells whether the loss was recorded with the site given.
 */
static int
site_is(
	const char *name)
{
	/* A loss never recorded has no site. */
	if (server->gpu_lost_site == NULL)
		return 0;

	/* Succeeded: whether the recorded site is the one asked. */
	return strcmp(server->gpu_lost_site, name) == 0;
}

/*
 * Makes a fresh server and compositor with a device and its frame fences.
 */
static void
test_reset(void)
{
	unsigned index;

	/* The previous case's records go; the new ones start empty. */
	free(server);
	free(compose);
	server = calloc(1U, sizeof(*server));
	compose = calloc(1U, sizeof(*compose));
	if (server == NULL || compose == NULL)
		exit(2);

	/* A device and a fence in every slot; the descriptor of the wake pipe's write end. */
	compose->device = (VkDevice)(uintptr_t)0x1000U;
	for (index = 0U; index < KWL_FRAME_SLOTS; index++)
		compose->slots[index].fence = (VkFence)(uintptr_t)(0x2000U + index);
	server->compose = compose;
	server->wake[1] = 7;

	/* The stubs' counts start again, and the fences are healthy. */
	stub_fence_status = VK_SUCCESS;
	stub_status_calls = 0U;
	stub_wakes = 0U;
	stub_wake_descriptor = -1;

	/* The question's stubs: a device present, instances that are made, threads that run. */
	stub_devices = 1U;
	stub_instance_result = VK_SUCCESS;
	stub_threads_started = 0U;
	stub_instances_made = 0U;
	stub_instances_destroyed = 0U;
	stub_thread_run = 1;
	stub_open_error = 0;
	stub_opens = 0U;
	stub_shots_opened = 0U;
	stub_netdisps_started = 0U;
	stub_fatals = 0U;
	stub_timer_at = 0U;
	stub_timer_sets = 0U;
	configures_sent = 0U;
	desktop_configures = 0U;
}

/*
 * A call that names the loss records it and wakes the event loop.
 */
static void
case_named_loss(void)
{
	int lost;

	/* A fresh server whose call reports VK_ERROR_DEVICE_LOST. */
	test_reset();
	lost = kwl_gpu_lost_check(server, "present", VK_ERROR_DEVICE_LOST);

	/* The loss is told, recorded with its site, and the loop is woken on its pipe. */
	check(lost == 1, "named loss: check reports a loss");
	check(server->gpu_state == KWL_GPU_LOST_PENDING, "named loss: state is lost-pending");
	check(site_is("present"), "named loss: site recorded");
	check(server->gpu_lost_result == (int)VK_ERROR_DEVICE_LOST, "named loss: result recorded");
	check(server->gpu_lost_count == 1U, "named loss: counted once");
	check(server->gpu_lost_ms != 0U, "named loss: time recorded");
	check(stub_wakes == 1U, "named loss: loop woken once");
	check(stub_wake_descriptor == 7, "named loss: woken on the wake pipe");
	check(stub_status_calls == 0U, "named loss: fences not asked");
}

/*
 * A second loss while the first is answered changes nothing.
 */
static void
case_loss_recorded_once(void)
{
	/* The first loss, then a second naming another site. */
	test_reset();
	kwl_gpu_lost(server, "acquire", VK_ERROR_DEVICE_LOST);
	kwl_gpu_lost(server, "submit", VK_ERROR_DEVICE_LOST);

	/* Only the first is kept and only one wake went out. */
	check(site_is("acquire"), "recorded once: first site kept");
	check(server->gpu_lost_count == 1U, "recorded once: counted once");
	check(stub_wakes == 1U, "recorded once: one wake");
}

/*
 * A failure with another result is a loss when a fence names one.
 */
static void
case_fence_confirms(void)
{
	int lost;

	/* A submit that failed with the memory error the library lists, with the fences naming a loss. */
	test_reset();
	stub_fence_status = VK_ERROR_DEVICE_LOST;
	lost = kwl_gpu_lost_check(server, "submit", VK_ERROR_OUT_OF_DEVICE_MEMORY);

	/* The failure was the loss; the result the call gave is what the log keeps. */
	check(lost == 1, "fence confirms: check reports a loss");
	check(server->gpu_state == KWL_GPU_LOST_PENDING, "fence confirms: state is lost-pending");
	check(server->gpu_lost_result == (int)VK_ERROR_OUT_OF_DEVICE_MEMORY, "fence confirms: result kept");
	check(site_is("submit"), "fence confirms: site recorded");
}

/*
 * A failure that no fence calls a loss is the caller's own failure.
 */
static void
case_other_failure(void)
{
	int lost;

	/* A submit that failed with healthy fences. */
	test_reset();
	lost = kwl_gpu_lost_check(server, "submit", VK_ERROR_OUT_OF_DEVICE_MEMORY);

	/* Not a loss: the state is untouched, every slot's fence was asked, and nothing woke the loop. */
	check(lost == 0, "other failure: check reports no loss");
	check(server->gpu_state == KWL_GPU_RUNNING, "other failure: state stays running");
	check(server->gpu_lost_count == 0U, "other failure: nothing counted");
	check(stub_status_calls == KWL_FRAME_SLOTS, "other failure: every slot's fence asked");
	check(stub_wakes == 0U, "other failure: loop not woken");
}

/*
 * After a loss every later failure is a part of it, whatever the result.
 */
static void
case_loss_explains_later_failures(void)
{
	int lost;

	/* A loss found, then an unrelated-looking failure with healthy fences. */
	test_reset();
	kwl_gpu_lost(server, "hotplug", VK_ERROR_DEVICE_LOST);
	stub_status_calls = 0U;
	lost = kwl_gpu_lost_check(server, "task", VK_ERROR_OUT_OF_HOST_MEMORY);

	/* It is explained by the loss, without asking the fences or recording another. */
	check(lost == 1, "later failure: explained by the loss");
	check(stub_status_calls == 0U, "later failure: fences not asked");
	check(server->gpu_lost_count == 1U, "later failure: not counted again");
	check(site_is("hotplug"), "later failure: first site kept");
}

/*
 * Without a compositor or a device nothing is asked and nothing is lost.
 */
static void
case_without_device(void)
{
	int lost;
	int confirmed;

	/* A compositor whose device is gone. */
	test_reset();
	compose->device = VK_NULL_HANDLE;
	stub_fence_status = VK_ERROR_DEVICE_LOST;
	confirmed = kwl_gpu_lost_confirm(compose);
	lost = kwl_gpu_lost_check(server, "task", VK_ERROR_UNKNOWN);

	/* No fence is asked, so no loss is found. */
	check(confirmed == 0, "no device: confirm reports no loss");
	check(lost == 0, "no device: check reports no loss");
	check(stub_status_calls == 0U, "no device: no fence asked");

	/* No compositor at all. */
	confirmed = kwl_gpu_lost_confirm(NULL);
	check(confirmed == 0, "no compositor: confirm reports no loss");

	/* A slot whose fence was never made is skipped. */
	test_reset();
	compose->slots[0].fence = VK_NULL_HANDLE;
	stub_fence_status = VK_SUCCESS;
	confirmed = kwl_gpu_lost_confirm(compose);
	check(confirmed == 0, "unmade fence: confirm reports no loss");
	check(stub_status_calls == KWL_FRAME_SLOTS - 1U, "unmade fence: skipped");
}

/*
 * The let-go takes its steps in the order that keeps the device valid for
 * each: the frame in flight, the captures, the clients' images, the
 * retiring buffers, the network displays, and the compositor last.
 */
static void
case_release_order(void)
{
	/* A lost GPU with no clients. */
	test_reset();
	step_count = 0U;
	steps[0] = '\0';
	desktop_configures = 0U;
	server->windowed = 1U;
	server->dirty = 1;
	server->damaged = 1;
	kwl_gpu_lost(server, "present", VK_ERROR_DEVICE_LOST);
	kwl_gpu_release(server);

	/* quiesce, shot, screenshot, retire flush, netdisp, compositor, then the desktop is configured. */
	check(strcmp(steps, "qsprncd") == 0, "release order: steps in order");
	check(server->compose == NULL, "release order: compositor closed");
	check(server->gpu_state == KWL_GPU_RELEASED, "release order: state is released");
	check(server->windowed == 0U, "release order: output not open");
	check(server->dirty == 0 && server->damaged == 0, "release order: no frame owed");
	check(desktop_configures == 1U, "release order: desktop configured");

	/* The stub freed the compositor: the next reset must not free it again. */
	compose = NULL;
}

/*
 * The clients keep their buffers and surfaces; only the images go.
 */
static void
case_release_clients(void)
{
	struct kwl_client client;
	struct kwl_client failed_client;
	struct kwl_object gpu_buffer;
	struct kwl_object shm_buffer;
	struct kwl_object shm_surface;
	struct kwl_object gpu_surface;
	struct kwl_object dead_surface;
	struct kwl_object toplevel;
	struct kwl_object popup;
	struct kwl_object role_toplevel;
	struct kwl_object role_popup;
	struct kwl_object failed_surface;
	struct kwl_object failed_role;
	struct kwl_shm_buffer shm_info;

	/* The objects start empty. */
	test_reset();
	memset(&client, 0, sizeof(client));
	memset(&failed_client, 0, sizeof(failed_client));
	memset(&gpu_buffer, 0, sizeof(gpu_buffer));
	memset(&shm_buffer, 0, sizeof(shm_buffer));
	memset(&shm_surface, 0, sizeof(shm_surface));
	memset(&gpu_surface, 0, sizeof(gpu_surface));
	memset(&dead_surface, 0, sizeof(dead_surface));
	memset(&toplevel, 0, sizeof(toplevel));
	memset(&popup, 0, sizeof(popup));
	memset(&role_toplevel, 0, sizeof(role_toplevel));
	memset(&role_popup, 0, sizeof(role_popup));
	memset(&failed_surface, 0, sizeof(failed_surface));
	memset(&failed_role, 0, sizeof(failed_role));
	memset(&shm_info, 0, sizeof(shm_info));

	/* The GPU buffer has an image; the wl_shm buffer is described by its pool place. */
	gpu_buffer.kind = KWL_BUFFER;
	gpu_buffer.import = calloc(1U, sizeof(*gpu_buffer.import));
	shm_buffer.kind = KWL_BUFFER;
	shm_buffer.shm = &shm_info;

	/* Both were read by many drawings of the compositor that goes. */
	gpu_buffer.read_drawing = 5000U;
	shm_buffer.read_drawing = 7U;

	/* A surface showing the wl_shm buffer, one showing the GPU buffer, a dead one. */
	shm_surface.kind = KWL_SURFACE;
	shm_surface.current = &shm_buffer;
	gpu_surface.kind = KWL_SURFACE;
	gpu_surface.current = &gpu_buffer;
	dead_surface.kind = KWL_SURFACE;
	dead_surface.dead = 1U;

	/* A toplevel's surface and a popup's, each with the role object that names its top. */
	toplevel.kind = KWL_TOPLEVEL;
	popup.kind = KWL_POPUP;
	role_toplevel.top = &toplevel;
	role_popup.top = &popup;
	shm_surface.role = &role_toplevel;
	shm_surface.configured = 1U;
	gpu_surface.role = &role_popup;
	gpu_surface.configured = 1U;

	/* The client's objects, linked in a list. */
	client.objects = &gpu_buffer;
	gpu_buffer.next = &shm_buffer;
	shm_buffer.next = &shm_surface;
	shm_surface.next = &gpu_surface;
	gpu_surface.next = &dead_surface;
	server->clients = &client;

	/* A failed client with a toplevel that must hear nothing. */
	failed_client.fatal = 1U;
	failed_surface.kind = KWL_SURFACE;
	failed_surface.role = &failed_role;
	failed_surface.configured = 1U;
	failed_role.top = &toplevel;
	failed_client.objects = &failed_surface;
	client.next = &failed_client;

	/* The let-go. */
	imports_destroyed = 0U;
	overlays_released = 0U;
	shm_images_destroyed = 0U;
	configures_sent = 0U;
	kwl_gpu_lost(server, "acquire", VK_ERROR_DEVICE_LOST);
	kwl_gpu_release(server);

	/* The GPU buffer's image went and the buffer stayed. */
	check(imports_destroyed == 1U, "clients: one image destroyed");
	check(overlays_released == 1U, "clients: one overlay hold released");
	check(gpu_buffer.import == NULL, "clients: the buffer has no image");
	check(client.objects == &gpu_buffer, "clients: buffers stay in the list");

	/* The count of drawings that read each buffer starts again, with or without an image. */
	check(gpu_buffer.read_drawing == 0U, "clients: GPU buffer's read count reset");
	check(shm_buffer.read_drawing == 0U, "clients: wl_shm buffer's read count reset");

	/* Every surface of every client lost its copy, a failed client's and a dead surface included. */
	check(shm_images_destroyed == 4U, "clients: each surface's copy destroyed");

	/* The wl_shm surface is copied again later; the GPU buffer's surface and the dead one are not. */
	check(shm_surface.shm_upload == 1U, "clients: wl_shm surface owes its copy");
	check(gpu_surface.shm_upload == 0U, "clients: GPU surface owes no copy");
	check(dead_surface.shm_upload == 0U, "clients: dead surface owes no copy");

	/* Only the live client's configured toplevel is configured again, not the popup's. */
	check(configures_sent == 1U, "clients: one toplevel configured");

	/* The failed client's objects were not touched. */
	check(failed_client.objects == &failed_surface, "clients: failed client untouched");

	/* The stack objects must not outlive the server's list; the stub freed the compositor. */
	server->clients = NULL;
	compose = NULL;
}

/*
 * Puts a server in the state the let-go leaves it in: released at a time,
 * with the first question due at once.
 */
static void
released(
	uint64_t at)
{
	/* A lost GPU, let go of; the clock of the let-go is the one given. */
	test_reset();
	kwl_gpu_lost(server, "present", VK_ERROR_DEVICE_LOST);
	kwl_gpu_release(server);
	compose = NULL;
	server->gpu_released_ms = at;
	server->gpu_probe_ms = at;
	server->gpu_lost_ms = at;
	step_count = 0U;
	steps[0] = '\0';
	desktop_configures = 0U;
}

/*
 * The first question is asked on the pass after the let-go, and is the
 * state PROBING until its answer is taken.
 */
static void
case_probe_asked_at_once(void)
{
	/* Nothing is asked while the GPU runs or is only found lost. */
	released(1000U);
	server->gpu_state = KWL_GPU_RUNNING;
	kwl_gpu_tick(server, 1000U);
	check(stub_threads_started == 0U, "probe: not asked while running");

	/* The pass after the let-go asks; the thread here runs at once and finds the device. */
	server->gpu_state = KWL_GPU_RELEASED;
	stub_thread_run = 0;
	kwl_gpu_tick(server, 1000U);
	check(stub_threads_started == 1U, "probe: asked at once");
	check(server->gpu_state == KWL_GPU_PROBING, "probe: state is probing while asking");

	/* The thread has not answered: nothing happens, and no second question starts. */
	stub_threads_started = 0U;
	stub_thread_run = 1;
	kwl_gpu_tick(server, 1100U);
	check(stub_threads_started == 0U, "probe: not asked twice");
}

/*
 * An answer of no device waits 250 ms, then 500, 1000 and 2000, and stays
 * at 2000.
 */
static void
case_probe_backoff(void)
{
	uint64_t now;
	unsigned waits[6];
	unsigned index;
	uint64_t asked;

	/* The device is not there: each question answers none. */
	released(1000U);
	stub_devices = 0U;
	now = 1000U;
	for (index = 0U; index < 6U; index++) {
		/* The question, and its answer taken on the next pass. */
		kwl_gpu_tick(server, now);
		now += 1U;
		kwl_gpu_tick(server, now);

		/* The wait after the answer is the time to the next question. */
		waits[index] = (unsigned)(server->gpu_probe_ms - now);
		check(server->gpu_state == KWL_GPU_RELEASED, "backoff: released again after an answer of none");

		/* A pass before the question is due asks nothing. */
		asked = stub_threads_started;
		kwl_gpu_tick(server, now + 1U);
		check(stub_threads_started == asked, "backoff: not asked before it is due");

		/* The time of the next question. */
		now = server->gpu_probe_ms;
	}

	/* 250, 500, 1000, 2000, 2000, 2000. */
	check(waits[0] == 250U, "backoff: first wait 250");
	check(waits[1] == 500U, "backoff: second wait 500");
	check(waits[2] == 1000U, "backoff: third wait 1000");
	check(waits[3] == 2000U, "backoff: fourth wait 2000");
	check(waits[4] == 2000U, "backoff: stays at 2000");
	check(waits[5] == 2000U, "backoff: stays at 2000 later");
	check(stub_instances_made == stub_instances_destroyed, "backoff: every instance destroyed");
	check(stub_opens == 0U, "backoff: no device is built on none");
}

/*
 * A device found builds the compositor again and configures the windows.
 */
static void
case_probe_restores(void)
{
	/* A question that finds the device. */
	released(1000U);
	server->handed_over = 1;
	kwl_gpu_tick(server, 1000U);
	check(stub_instances_made == 1U && stub_instances_destroyed == 1U, "restore: the instance is made and destroyed");
	check(server->gpu_state == KWL_GPU_PROBING, "restore: answer waits for the next pass");

	/* The answer is taken: the compositor is built the way the start built it. */
	server->dirty = 0;
	server->damaged = 0;
	kwl_gpu_tick(server, 1500U);
	check(stub_opens == 1U, "restore: the device is opened");
	check(stub_shots_opened == 1U, "restore: the capture is opened");
	check(stub_netdisps_started == 1U, "restore: the network displays start");
	check(server->gpu_state == KWL_GPU_RUNNING, "restore: state is running");
	check(server->dirty == 1 && server->damaged == 1, "restore: a whole frame is owed");
	check(server->windowed == 0U, "restore: the output opens at the next pass");
	check(desktop_configures == 1U, "restore: the desktop is configured");
	check(server->gpu_backoff_ms == 250U, "restore: the wait starts again");

	/* A greeter or a headless compositor has no network displays. */
	released(1000U);
	server->greeter = 1;
	kwl_gpu_tick(server, 1000U);
	kwl_gpu_tick(server, 1100U);
	check(stub_netdisps_started == 0U, "restore: no network displays for a greeter");
	check(stub_shots_opened == 1U, "restore: the greeter's capture is opened");
}

/*
 * A device that is found but cannot be opened is let go of and asked
 * about again after the wait.
 */
static void
case_restore_fails(void)
{
	/* The question finds the device; the open fails. */
	released(1000U);
	stub_open_error = EIO;
	kwl_gpu_tick(server, 1000U);
	kwl_gpu_tick(server, 1100U);
	check(stub_opens == 1U, "restore fails: the open was tried");
	check(server->compose == NULL, "restore fails: what was made is closed");
	check(server->gpu_state == KWL_GPU_RELEASED, "restore fails: released again");
	check(server->gpu_probe_ms == 1100U + 250U, "restore fails: asked again after the wait");
	check(stub_shots_opened == 0U && stub_netdisps_started == 0U, "restore fails: nothing else opened");
	check(stub_fatals == 0U, "restore fails: not fatal before the limit");

	/* A thread that cannot be made counts as none, and the question is asked again. */
	released(1000U);
	stub_thread_run = 0;
	kwl_gpu_tick(server, 1000U);
	kwl_gpu_tick(server, 1100U);
	check(server->gpu_state == KWL_GPU_RELEASED, "no thread: released again");
	check(stub_opens == 0U, "no thread: nothing opened");
}

/*
 * A device away for the limit ends the compositor, and one away for less
 * does not.
 */
static void
case_probe_limit(void)
{
	/* Just under the limit: still asking. */
	released(1000U);
	stub_devices = 0U;
	kwl_gpu_tick(server, 1000U + 59999U);
	check(stub_fatals == 0U && !server->failed, "limit: not before 60 s");

	/* At the limit. */
	kwl_gpu_tick(server, 1000U + 60000U);
	check(stub_fatals == 1U, "limit: fatal at 60 s");
	check(server->failed == 1U, "limit: the compositor fails");

	/* The wake is armed for the limit while a question is asked. */
	released(1000U);
	stub_devices = 0U;
	stub_thread_run = 0;
	kwl_gpu_tick(server, 1000U);
	check(stub_timer_at == 1000U + 60000U, "limit: the loop wakes at the limit while asking");
}

/*
 * A fresh server for the start's wait: sessiond's greeter, a clock that
 * moves only by the waits, no reason known, no stop request.
 */
static void
start_reset(void)
{
	test_reset();
	server->greeter = 1U;
	server->control_fd = -1;
	stub_clock_now = 1000U;
	stub_clock_step = 0U;
	stub_sleep_count = 0U;
	stub_reason_known = 0;
	stub_open_answer_count = 0U;
	stub_open_leaves = 0;
	stub_stop_at = 0U;
	stub_stopped_calls = 0U;
	stub_stop_after_opens = 0U;
	stub_clock_fails = 0;
	stub_closes = 0U;
	stub_opens = 0U;
	server->compose = NULL;
}

/*
 * A device that is there at the first question ends the wait with one wait.
 */
static void
case_start_found_first(void)
{
	int error;

	start_reset();
	stub_open_answers[0] = 0;
	stub_open_answer_count = 1U;
	error = kwl_gpu_start_wait(server, stub_stopped);
	check(error == 0, "start: found at the first question");
	check(stub_sleep_count == 1U && stub_sleeps[0] == 250UL, "start: one wait of 250 ms");
	check(stub_opens == 1U, "start: one open");
	check(server->compose != NULL, "start: the compositor is open");
	start_reset();
}

/*
 * A session's start (a control descriptor) waits with a doubling wait.
 */
static void
case_start_backoff(void)
{
	int error;

	start_reset();
	server->greeter = 0U;
	server->control_fd = 3;
	stub_open_answers[0] = ENODEV;
	stub_open_answers[1] = ENODEV;
	stub_open_answers[2] = ENODEV;
	stub_open_answers[3] = 0;
	stub_open_answer_count = 4U;
	error = kwl_gpu_start_wait(server, stub_stopped);
	check(error == 0, "backoff: found at the fourth question");
	check(stub_sleep_count == 4U, "backoff: four waits");
	check(stub_sleeps[0] == 250UL && stub_sleeps[1] == 500UL && stub_sleeps[2] == 1000UL && stub_sleeps[3] == 2000UL, "backoff: 250, 500, 1000, 2000 ms");
	check(stub_opens == 4U, "backoff: four opens");
	start_reset();
}

/*
 * A device that never comes ends at the limit, with the waits adding up to it.
 */
static void
case_start_limit(void)
{
	unsigned long total;
	unsigned index;
	int error;

	start_reset();
	stub_open_answers[0] = ENODEV;
	stub_open_answer_count = 1U;
	error = kwl_gpu_start_wait(server, stub_stopped);
	check(error == ENODEV, "limit: ENODEV");
	total = 0UL;
	for (index = 0U; index < stub_sleep_count && index < 64U; index++)
		total += stub_sleeps[index];
	check(total == 15000UL, "limit: the waits add up to 15 s");
	check(stub_opens == 10U, "limit: ten opens");
	check(stub_sleeps[stub_sleep_count - 1U] == 1250UL, "limit: the last wait is cut short");
	start_reset();
}

/*
 * A headless compositor, one nobody started, and one with a known reason do not wait.
 */
static void
case_start_not_waited(void)
{
	start_reset();
	server->headless = 1U;
	check(kwl_gpu_start_wait(server, stub_stopped) == ENODEV, "headless: ENODEV");
	check(stub_opens == 0U && stub_sleep_count == 0U, "headless: no open, no wait");

	start_reset();
	server->greeter = 0U;
	server->control_fd = -1;
	check(kwl_gpu_start_wait(server, stub_stopped) == ENODEV, "by hand: ENODEV");
	check(stub_opens == 0U && stub_sleep_count == 0U, "by hand: no open, no wait");

	start_reset();
	stub_reason_known = 1;
	check(kwl_gpu_start_wait(server, stub_stopped) == ENODEV, "reason: ENODEV");
	check(stub_opens == 0U && stub_sleep_count == 0U, "reason: no open, no wait");
	start_reset();
}

/*
 * A failure that is not the lack of a device ends the wait at once.
 */
static void
case_start_other_error(void)
{
	int error;

	start_reset();
	stub_open_answers[0] = ENODEV;
	stub_open_answers[1] = EIO;
	stub_open_answer_count = 2U;
	error = kwl_gpu_start_wait(server, stub_stopped);
	check(error == EIO, "other error: EIO is returned");
	check(stub_opens == 2U, "other error: stops after two opens");
	start_reset();
}

/*
 * A request to end during the wait ends it.
 */
static void
case_start_stopped(void)
{
	int error;

	start_reset();
	stub_open_answers[0] = ENODEV;
	stub_open_answer_count = 1U;
	stub_stop_at = 2U;
	error = kwl_gpu_start_wait(server, stub_stopped);
	check(error == EINTR, "stopped: EINTR");
	check(stub_opens == 1U, "stopped: one open");
	start_reset();
}

/*
 * An open that leaves a compositor behind is closed before the next question.
 */
static void
case_start_leftover(void)
{
	int error;

	start_reset();
	stub_open_answers[0] = ENODEV;
	stub_open_answers[1] = 0;
	stub_open_answer_count = 2U;
	stub_open_leaves = 1;
	error = kwl_gpu_start_wait(server, stub_stopped);
	check(error == 0, "leftover: found");
	check(stub_closes == 1U, "leftover: the leftover compositor was closed once");

	/* The ordinary run leaves nothing to close. */
	start_reset();
	stub_open_answers[0] = ENODEV;
	stub_open_answers[1] = 0;
	stub_open_answer_count = 2U;
	(void)kwl_gpu_start_wait(server, stub_stopped);
	check(stub_closes == 0U, "leftover: nothing to close in the ordinary run");
	start_reset();
}

/*
 * A request to end that comes during the last open ends the start with
 * EINTR, not with the lack of a device: the limit is reached at the top of
 * the loop, and the request is looked at again there.
 */
static void
case_start_stop_at_limit(void)
{
	int error;

	start_reset();
	stub_open_answers[0] = ENODEV;
	stub_open_answer_count = 1U;
	stub_stop_after_opens = 10U;
	error = kwl_gpu_start_wait(server, stub_stopped);
	check(error == EINTR, "stop at the limit: EINTR, not ENODEV");
	check(stub_opens == 10U, "stop at the limit: the ten opens were made");

	/* Without the request the same run gives up. */
	start_reset();
	stub_open_answers[0] = ENODEV;
	stub_open_answer_count = 1U;
	check(kwl_gpu_start_wait(server, stub_stopped) == ENODEV, "stop at the limit: no request gives ENODEV");
	start_reset();
}

/*
 * A clock that fails (all looks give the same value) does not make the wait
 * endless: the number of questions has its own limit (32).
 */
static void
case_start_clock_fails(void)
{
	int error;

	start_reset();
	stub_clock_fails = 1;
	stub_open_answers[0] = ENODEV;
	stub_open_answer_count = 1U;
	error = kwl_gpu_start_wait(server, stub_stopped);
	check(error == ENODEV, "clock fails: ENODEV");
	check(stub_opens == 32U, "clock fails: 32 opens, then the wait ends");
	start_reset();
}

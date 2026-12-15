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
 * while a failed client's windows are not.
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
	static uint64_t now;

	/* A clock that moves, so that the loss's time is not zero. */
	now += 10U;
	return now;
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

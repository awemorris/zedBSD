/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compositor's answer to the loss of the GPU.
 *
 * The kernel resets a GPU only once every open of its node is closed, so a
 * compositor that keeps its device open through a reset holds the reset
 * back until the kernel gives up on it.  The compositor therefore lets go
 * of every GPU object and open when it finds the device lost, asks
 * whether the device is back, and builds the compositor's GPU state again
 * when it is.  The clients stay connected meanwhile, so the session goes
 * on.
 *
 * This file holds the finding of a loss (a failed call that names it, or a
 * failure that the frame fences show to be one) and the state the main
 * thread follows afterwards (enum kwl_gpu_state in kwl.h):
 *
 *   RUNNING -> LOST_PENDING -> RELEASED -> PROBING -> RUNNING
 *
 * Only the main thread finds a loss and moves the state.
 */

#include "kwl.h"
#include "compose.h"
#include "netdisp.h"
#include "desktop.h"

#include <stdio.h>

static void gpu_drop_client(struct kwl_server *server, struct kwl_client *client);
static void gpu_drop_surface(struct kwl_server *server, struct kwl_object *surface);
static void gpu_reconfigure(struct kwl_server *server);

/*
 * Records that the GPU was lost and wakes the event loop to let go of it.
 *
 * A loss found while the state is not RUNNING is already being answered
 * and changes nothing.  site names the call that found it and result is
 * what that call reported; both are only for the log.
 */
void
kwl_gpu_lost(
	struct kwl_server *server,
	const char *site,
	VkResult result)
{
	/* The loss already being answered is not found again. */
	if (server->gpu_state != KWL_GPU_RUNNING)
		return;

	/*
	 * LOST_PENDING asks the next pass of the event loop to let go of the
	 * device; the passes before it only stop using it.
	 */
	server->gpu_state = KWL_GPU_LOST_PENDING;
	server->gpu_lost_ms = kwl_milliseconds();
	server->gpu_lost_site = site;
	server->gpu_lost_result = (int)result;
	server->gpu_lost_count++;
	printf("KWL GPU lost site=%s result=%d\n", site, (int)result);

	/* The loop may be asleep in its poll; the let-go waits for a pass. */
	kwl_thread_wake(server->wake[1]);
}

/*
 * Tells whether the frame fences show the device lost: 1 when any frame
 * slot's fence reports VK_ERROR_DEVICE_LOST, otherwise 0.
 *
 * A call that fails after the loss may report an ordinary error (the
 * wrappers of libvulkan turn a loss into the error the command lists), so
 * the fences, which always name a loss, settle what such a failure was.
 */
int
kwl_gpu_lost_confirm(
	struct kwl_compose *compose)
{
	VkResult status;
	unsigned index;

	/* Without a device nothing can be asked. */
	if (compose == NULL || compose->device == VK_NULL_HANDLE)
		return 0;

	/* Each frame slot's fence in turn. */
	for (index = 0U; index < KWL_FRAME_SLOTS; index++) {
		/* A slot with no fence made has nothing to tell. */
		if (compose->slots[index].fence == VK_NULL_HANDLE)
			continue;

		/* The fence's state, without waiting. */
		status = vkGetFenceStatus(compose->device, compose->slots[index].fence);
		if (status == VK_ERROR_DEVICE_LOST)
			return 1;
	}

	/* Succeeded: no fence names a loss. */
	return 0;
}

/*
 * Tells whether a failed call was the GPU's loss, and records the loss
 * when it was: 1 for a loss (the caller does not fail the compositor), 0
 * for any other failure.
 *
 * A call that reported VK_ERROR_DEVICE_LOST is a loss at once; any other
 * result is a loss when the frame fences say so.  A loss already
 * recorded makes every later failure a part of it.
 */
int
kwl_gpu_lost_check(
	struct kwl_server *server,
	const char *site,
	VkResult result)
{
	int confirmed;

	/* A headless compositor's device is not reopened: its loss ends the compositor as any failure does. */
	if (server->headless)
		return 0;

	/* A loss being answered already explains every failure after it. */
	if (server->gpu_state != KWL_GPU_RUNNING)
		return 1;

	/* The call named the loss itself. */
	if (result == VK_ERROR_DEVICE_LOST) {
		kwl_gpu_lost(server, site, result);
		return 1;
	}

	/* Any other result is a loss only when the fences show one. */
	confirmed = kwl_gpu_lost_confirm(server->compose);
	if (confirmed) {
		kwl_gpu_lost(server, site, result);
		return 1;
	}

	/* Succeeded: the failure is not a loss. */
	return 0;
}

/*
 * Lets go of every GPU object and open the compositor holds, so that the
 * kernel may reset the device, and keeps the clients connected.
 *
 * It runs from the top of an event-loop pass while the state is
 * LOST_PENDING.  The frame in flight finishes first (its fence reports the
 * loss at once), then each client's images go, then the compositor's own
 * state with its Vulkan instance.  The clients' buffers stay as buffers
 * without an image; a wl_shm surface is copied again when the GPU is back.
 * The state is RELEASED when it returns, and every window is configured
 * again so that its client draws and finds its own GPU lost.
 */
void
kwl_gpu_release(
	struct kwl_server *server)
{
	struct kwl_client *client;
	uint64_t started;

	/* The let-go is timed from here. */
	started = kwl_milliseconds();

	/* The frame in flight completes (it fails at once on a lost device) before the clients' images it samples go. */
	kwl_compose_quiesce(server);

	/* The captures give back what they hold of the device. */
	kwl_shot_close(server);
	kwl_screenshot_close(server);

	/* Each client's images and copies of its wl_shm images go; the clients stay connected. */
	for (client = server->clients; client != NULL; client = client->next)
		gpu_drop_client(server, client);

	/* The gone clients' buffers still waiting are let go before the device. */
	kwl_retire_flush(server);

	/* The network displays' discovery ends, and the swapchain and the device go with their instance: no open of the GPU is left. */
	kwl_netdisp_stop(server);
	kwl_compose_close(server);

	/* Nothing is drawn until the device is back; the frame the loss left owed is not. */
	server->dirty = 0;
	server->damaged = 0;
	server->gpu_state = KWL_GPU_RELEASED;

	/* No output is open: the output the next opening makes is the first of a new device, and the desktop answers its callbacks meanwhile. */
	server->windowed = 0;
	printf("KWL GPU released ms=%llu\n", (unsigned long long)(kwl_milliseconds() - started));

	/* The windows are asked to draw, so that their clients present and find their own GPU lost. */
	gpu_reconfigure(server);
}

/*
 * Lets go of the images of every buffer and surface of a client.
 */
static void
gpu_drop_client(
	struct kwl_server *server,
	struct kwl_client *client)
{
	struct kwl_object *object;

	/* Each object of the client. */
	for (object = client->objects; object != NULL; object = object->next) {
		/* A GPU buffer's image and its overlay hold go; the buffer stays, without an image. */
		if (object->kind == KWL_BUFFER && object->import != NULL) {
			kwl_overlay_buffer_release(server, object);
			kwl_import_destroy(object);
		}

		/* A surface's copy of its wl_shm image goes. */
		if (object->kind == KWL_SURFACE)
			gpu_drop_surface(server, object);
	}
}

/*
 * Lets go of a surface's copy of its wl_shm image and marks the image to
 * be copied again from its buffer when the GPU is back.
 */
static void
gpu_drop_surface(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	/* The copy the frames sampled. */
	kwl_shm_image_destroy(server, surface);

	/* The committed buffer is the picture to copy again, when it is a wl_shm one. */
	if (surface->current != NULL && surface->current->shm != NULL)
		surface->shm_upload = 1;
}

/*
 * Sends every configured window its configure again.
 */
static void
gpu_reconfigure(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *top;
	int error;

	/* The desktop's surface has its own configure. */
	kwl_desktop_reconfigure(server);

	/* Each client that can hear. */
	for (client = server->clients; client != NULL; client = client->next) {
		/* A failed client hears nothing. */
		if (client->fatal)
			continue;

		/* Each of its configured windows. */
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			/* Only a configured toplevel's surface. */
			if (surface->kind != KWL_SURFACE || surface->dead || surface->role == NULL || !surface->configured)
				continue;
			top = surface->role->top;
			if (top == NULL || top->kind != KWL_TOPLEVEL)
				continue;

			/* The configure with the size the window has; a client that cannot take it is failed at its next request. */
			error = kwl_window_send_configure(surface);
			if (error != 0)
				printf("KWL GPU configure errno=%d\n", error);
		}
	}
}

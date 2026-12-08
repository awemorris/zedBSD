/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay probe's client run: a full-screen Wayland window showing the
 * video decoder's pictures through kl_gpu_buffer_v1 (the picture's scanout
 * capability and the description the kernel recorded for it), as a video
 * player would, so that the compositor puts them on the output's overlay.
 *
 * The first picture is shown; the run then waits lost_wait_ms, during
 * which the test takes the overlay off (the kernel built for the test does
 * it when the backlight is set to 1%) and the compositor composes the
 * picture again; then the tenth picture is shown, which the compositor
 * puts on the overlay again.  The compositor's log says what it did.
 */

#include "probe.h"

#include "userland/tests/wltest/wltest.h"
#include "userland/desktop/libwayland/keiland-gpu-buffer-v1-client-protocol.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* How long each picture stays before the next step, in milliseconds. */
#define CLIENT_SHOW_MS		3000U

static struct kl_gpu_buffer_v1 *client_factory(struct wl_display *display);
static void client_registry_global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version);
static void client_registry_remove(void *data, struct wl_registry *registry, uint32_t name);
static struct wl_buffer *client_buffer(struct kl_gpu_buffer_v1 *factory, const struct probe_picture *picture);
static void client_show(struct wltest_window *window, struct wl_buffer *buffer, const struct probe_picture *picture);
static void client_wait(struct wltest_window *window, unsigned milliseconds);

/* The registry listener that binds the buffer factory. */
static const struct wl_registry_listener client_registry_listener = {
	client_registry_global,
	client_registry_remove
};

/*
 * Runs the client: the first picture, the wait for the loss, the tenth
 * picture.  Returns 0 when every check held.
 */
int
probe_client_run(
	const char *video_path,
	unsigned lost_wait_ms)
{
	struct wltest_window window;
	struct probe_video video;
	struct kl_gpu_buffer_v1 *factory;
	struct wl_buffer *buffers[PROBE_DECODED_MAX];
	unsigned index;
	int status;
	int error;

	/* The decoder's two pictures. */
	memset(buffers, 0, sizeof(buffers));
	error = probe_video_open(video_path, PROBE_DECODED_MAX, &video);
	probe_check(error == 0, "client: two decoded pictures with scanout capabilities", error, (long long)video.count);
	if (error != 0) {
		probe_video_close(&video);
		return 1;
	}

	/* A full-screen window and the buffer factory. */
	status = wltest_window_open(&window, NULL, video.pictures[0].image.width, video.pictures[0].image.height, 1, 0, NULL, "overlay-probe");
	probe_check(status == 0, "client: full-screen window", status, errno);
	if (status != 0) {
		probe_video_close(&video);
		return 1;
	}
	factory = client_factory(window.display);
	probe_check(factory != NULL, "client: kl_gpu_buffer_v1", factory != NULL, 0);
	if (factory == NULL) {
		wltest_window_close(&window);
		probe_video_close(&video);
		return 1;
	}

	/* A buffer for each picture, with the kernel's description as its metadata. */
	for (index = 0U; index < video.count; index++) {
		buffers[index] = client_buffer(factory, &video.pictures[index]);
		probe_check(buffers[index] != NULL, "client: buffer of a decoded picture", (long long)video.pictures[index].image.tiling, (long long)video.pictures[index].image.stride);
	}

	/* The first picture, then the time the test takes the overlay off in. */
	client_show(&window, buffers[0], &video.pictures[0]);
	client_wait(&window, CLIENT_SHOW_MS);
	printf("OVERLAY client waiting %u ms for the overlay to be taken off\n", lost_wait_ms);
	fflush(stdout);
	client_wait(&window, lost_wait_ms);

	/* The tenth picture, which goes to the overlay again. */
	client_show(&window, buffers[1], &video.pictures[1]);
	client_wait(&window, CLIENT_SHOW_MS);

	/* The buffers, the window and the pictures go. */
	for (index = 0U; index < video.count; index++) {
		if (buffers[index] != NULL)
			wl_buffer_destroy(buffers[index]);
	}
	kl_gpu_buffer_v1_destroy(factory);
	wltest_window_close(&window);
	probe_video_close(&video);

	/* Reports the run. */
	if (probe_failures() != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Binds the compositor's kl_gpu_buffer_v1, or returns NULL. */
static struct kl_gpu_buffer_v1 *
client_factory(
	struct wl_display *display)
{
	struct kl_gpu_buffer_v1 *factory;
	struct wl_registry *registry;
	int status;

	/* A registry of the client's own, read once. */
	factory = NULL;
	registry = wl_display_get_registry(display);
	if (registry == NULL)
		return NULL;
	status = wl_registry_add_listener(registry, &client_registry_listener, &factory);
	if (status == 0)
		status = wl_display_roundtrip(display);
	wl_registry_destroy(registry);

	/* A failed round trip leaves no factory. */
	if (status < 0 && factory != NULL) {
		kl_gpu_buffer_v1_destroy(factory);
		factory = NULL;
	}

	/* The factory, if the compositor has one. */
	return factory;
}

/* Binds kl_gpu_buffer_v1 at its first revision, once. */
static void
client_registry_global(
	void *data,
	struct wl_registry *registry,
	uint32_t name,
	const char *interface,
	uint32_t version)
{
	struct kl_gpu_buffer_v1 **factory;
	int match;

	/* Only the factory. */
	factory = data;
	match = strcmp(interface, "kl_gpu_buffer_v1");
	if (match != 0 || version < 1U || *factory != NULL)
		return;

	/* Succeeded. */
	*factory = wl_registry_bind(registry, name, &kl_gpu_buffer_v1_interface, 1U);
}

/* Ignores a global's removal in this finite run. */
static void
client_registry_remove(
	void *data,
	struct wl_registry *registry,
	uint32_t name)
{
	/* Nothing is done. */
	(void)data;
	(void)registry;
	(void)name;
}

/* Makes a buffer of a picture's scanout capability with its description. */
static struct wl_buffer *
client_buffer(
	struct kl_gpu_buffer_v1 *factory,
	const struct probe_picture *picture)
{
	struct gpu_image_descriptor image;
	struct wl_array metadata;
	struct wl_buffer *buffer;

	/* The description, as the kernel recorded it. */
	image = picture->image;
	metadata.size = sizeof(image);
	metadata.alloc = sizeof(image);
	metadata.data = &image;

	/* Succeeded: the buffer, or NULL. */
	buffer = kl_gpu_buffer_v1_create_buffer(factory, picture->fd, &metadata);
	return buffer;
}

/* Shows a buffer on the whole window. */
static void
client_show(
	struct wltest_window *window,
	struct wl_buffer *buffer,
	const struct probe_picture *picture)
{
	int status;

	/* The buffer on the surface, all of it damaged. */
	wl_surface_attach(window->surface, buffer, 0, 0);
	wl_surface_damage(window->surface, 0, 0, (int32_t)picture->image.width, (int32_t)picture->image.height);
	wl_surface_commit(window->surface);
	status = wl_display_roundtrip(window->display);
	probe_check(status >= 0, "client: picture shown", (long long)picture->image.tiling, status);
}

/* Dispatches the window's events for a time. */
static void
client_wait(
	struct wltest_window *window,
	unsigned milliseconds)
{
	struct pollfd descriptor;
	unsigned waited;
	int status;

	/* A tenth of a second at a time. */
	for (waited = 0U; waited < milliseconds; waited += 100U) {
		status = wl_display_dispatch_pending(window->display);
		if (status < 0)
			return;
		(void)wl_display_flush(window->display);
		descriptor.fd = wl_display_get_fd(window->display);
		descriptor.events = POLLIN;
		descriptor.revents = 0;
		status = poll(&descriptor, 1, 100);
		if (status > 0)
			(void)wl_display_dispatch(window->display);
	}
}

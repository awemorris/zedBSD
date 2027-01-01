/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that a sub-surface goes with the image of its parent's
 * commit (userland/desktop/wayland/subsurface.c, display.c): while the image
 * is being drawn (its acquire fence is not done) the scheduler keeps the
 * sub-surface's position, size and picture, and takes them in the pass that
 * takes the parent's image.  A commit without a fence, a commit of a
 * desynchronized sub-surface alone, and one that takes the picture away are
 * checked too.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-subsurface-fence-host-test.c \
 *    userland/desktop/wayland/subsurface.c userland/desktop/wayland/display.c \
 *    userland/desktop/wayland/viewport.c userland/desktop/wayland/client-units.c \
 *    -o <out> -lm && <out>
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/compose.h"
#include "userland/desktop/wayland/extras.h"
#include "userland/desktop/wayland/subsurface.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The requests of wl_subsurface the cases send. */
#define REQUEST_SET_POSITION	1U
#define REQUEST_SET_DESYNC	5U

/* The compositor, its window, the video under the window, and a surface under the video. */
static struct kwl_server server;
static struct kwl_client client;
static struct kwl_object window;
static struct kwl_object window_role;
static struct kwl_object window_top;
static struct kwl_object video;
static struct kwl_object video_role;
static struct kwl_object inner;
static struct kwl_object inner_role;

/* The images committed: two of the window's, two of the video's, one of the inner surface's. */
static struct kwl_object window_images[2];
static struct kwl_object video_images[2];
static struct kwl_object inner_image;

/* The fence of the window's image: its reading and its writing end. */
static int fence[2];

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void test_reset(void);
static void test_request(struct kwl_object *role, uint32_t opcode, int32_t x, int32_t y);
static void test_video_commit(struct kwl_object *surface, struct kwl_object *image, int attached);
static void test_window_commit(struct kwl_object *image, int fenced);
static void test_fence_done(void);
static void test_size(struct kwl_object *surface, int32_t width, int32_t height);
static void case_position_waits_for_the_image(void);
static void case_picture_waits_for_the_image(void);
static void case_no_fence_is_taken_at_once(void);
static void case_newest_position_is_taken(void);
static void case_alone_does_not_wait(void);
static void case_taken_away_waits(void);
static void case_under_a_sub_surface_waits(void);
static void case_size_waits_for_the_image(void);
static void case_size_alone_applies(void);

/* The clock stands still. */
uint64_t
kwl_milliseconds(
	void)
{
	return 1000U;
}

/* No cycles are counted. */
uint64_t
kwl_cycles(
	void)
{
	return 0U;
}

/* No line of a frame is printed. */
int
kwl_log_frames(
	struct kwl_server *called_server)
{
	(void)called_server;
	return 0;
}

/* No frame is being shown. */
int
kwl_compose_showing(
	const struct kwl_server *called_server)
{
	(void)called_server;
	return 0;
}

/* No sleep comes. */
void
kwl_sleep_tick(
	struct kwl_server *called_server)
{
	(void)called_server;
}

/* No display changes. */
void
kwl_displays_tick(
	struct kwl_server *called_server)
{
	(void)called_server;
}

/* The plain look has no bar here. */
void
kwl_plain_bar_tick(
	struct kwl_server *called_server)
{
	(void)called_server;
}

/* There is no desktop program. */
void
kwl_desktop_tick(
	struct kwl_server *called_server)
{
	(void)called_server;
}

/* There is one output, which no one is told of. */
void
kwl_surface_outputs_sync(
	struct kwl_server *called_server)
{
	(void)called_server;
}

/* The scale stays. */
void
kwl_fractional_scale_sync(
	struct kwl_server *called_server)
{
	(void)called_server;
}

/* No window is suspended. */
void
kwl_suspended_sync(
	struct kwl_server *called_server)
{
	(void)called_server;
}

/* There is no cursor plane: the held sleep ends the pass here, before anything is drawn. */
void
kwl_cursor_plane_hold(
	struct kwl_server *called_server)
{
	(void)called_server;
}

/* No output turns. */
void
kwl_output_rotate_committed(
	struct kwl_server *called_server,
	struct kwl_object *surface)
{
	(void)called_server;
	(void)surface;
}

/* No edge of a window is dragged. */
void
kwl_toplevel_committed(
	struct kwl_server *called_server,
	struct kwl_object *surface)
{
	(void)called_server;
	(void)surface;
}

/* No answer is measured. */
void
kwl_compose_answered(
	struct kwl_server *called_server,
	struct kwl_object *surface)
{
	(void)called_server;
	(void)surface;
}

/* No plane shows the video. */
void
kwl_overlay_replaced(
	struct kwl_server *called_server,
	struct kwl_object *surface,
	const struct kwl_object *previous)
{
	(void)called_server;
	(void)surface;
	(void)previous;
}

/* No damage is kept. */
void
kwl_damage_commit(
	struct kwl_server *called_server,
	struct kwl_object *surface,
	struct kwl_object *previous)
{
	(void)called_server;
	(void)surface;
	(void)previous;
}

/* The images are not counted. */
void
kwl_buffer_put(
	struct kwl_object *buffer)
{
	(void)buffer;
}

/* A commit of a surface applied now, as protocol.c queues it. */
int
kwl_surface_queue(
	struct kwl_object *surface)
{
	/* Its source and size go with it. */
	kwl_viewport_take(surface);

	/* The attached image, or the one there is. */
	if (surface->attached) {
		surface->queued = surface->pending;
		surface->pending = NULL;
	} else if (!surface->ready) {
		surface->queued = surface->current;
	}

	/* The commit is ready for the scheduler. */
	surface->attached = 0;
	surface->ready = 1;
	return 0;
}

/* Counts a check and says one that failed. */
static void
check(
	int condition,
	const char *name)
{
	/* One that holds says nothing. */
	checks++;
	if (condition)
		return;

	/* One that failed is counted and named. */
	failures++;
	printf("FAIL: %s\n", name);
}

/* The window shows its first image and the video its first at 10,20, with the inner surface under the video at 1,2. */
static void
test_reset(
	void)
{
	int status;

	/* A fence left from the case before is closed. */
	if (fence[1] != 0)
		close(fence[1]);

	/* Everything anew. */
	memset(fence, 0, sizeof(fence));
	memset(&server, 0, sizeof(server));
	memset(&client, 0, sizeof(client));
	memset(&window, 0, sizeof(window));
	memset(&window_role, 0, sizeof(window_role));
	memset(&window_top, 0, sizeof(window_top));
	memset(&video, 0, sizeof(video));
	memset(&video_role, 0, sizeof(video_role));
	memset(&inner, 0, sizeof(inner));
	memset(&inner_role, 0, sizeof(inner_role));

	/* The scheduler ends its pass after the commits are taken. */
	server.gpu_state = KWL_GPU_RUNNING;
	server.sleep_hold = 1U;
	server.clients = &client;
	client.server = &server;
	client.objects = &window;

	/* The window. */
	window.kind = KWL_SURFACE;
	window.client = &client;
	window.next = &video;
	window.role = &window_role;
	window.mapped = 1;
	window.current = &window_images[0];
	window.sub_children = &video;
	window_role.top = &window_top;
	window_top.kind = KWL_TOPLEVEL;

	/* The video. */
	video.kind = KWL_SURFACE;
	video.client = &client;
	video.next = &inner;
	video.sub_role = &video_role;
	video.sub_parent = &window;
	video.sub_children = &inner;
	video.sub_sync = 1;
	video.sub_x = 10;
	video.sub_y = 20;
	video.current = &video_images[0];
	video_role.kind = KWL_SUBSURFACE;
	video_role.surface = &video;

	/* The inner surface. */
	inner.kind = KWL_SURFACE;
	inner.client = &client;
	inner.sub_role = &inner_role;
	inner.sub_parent = &video;
	inner.sub_sync = 1;
	inner.sub_x = 1;
	inner.sub_y = 2;
	inner.current = &inner_image;
	inner_role.kind = KWL_SUBSURFACE;
	inner_role.surface = &inner;

	/* A fence that is not done. */
	status = pipe(fence);
	check(status == 0, "the fence is made");
}

/* Sends a request of wl_subsurface as its bytes. */
static void
test_request(
	struct kwl_object *role,
	uint32_t opcode,
	int32_t x,
	int32_t y)
{
	unsigned char bytes[8];
	size_t size;
	int error;

	/* The two words, in the host's order as the wire has them; only a position has them. */
	memcpy(bytes, &x, sizeof(x));
	memcpy(bytes + sizeof(x), &y, sizeof(y));
	size = 0U;
	if (opcode == REQUEST_SET_POSITION)
		size = sizeof(bytes);

	/* The request is taken as the protocol's reader gives it. */
	error = kwl_subsurface_request(role, opcode, bytes, size);
	check(error == 0, "the request is taken");
}

/* Commits a sub-surface, with an image (NULL takes the one shown away) or without attach. */
static void
test_video_commit(
	struct kwl_object *surface,
	struct kwl_object *image,
	int attached)
{
	int error;

	/* The attach, when there is one. */
	if (attached) {
		surface->pending = image;
		surface->attached = 1;
	}

	/* The source and the size set for it. */
	kwl_viewport_commit(surface);

	/* The commit, which is cached while the surface is synchronized. */
	error = kwl_subsurface_commit(surface);
	check(error == 0, "the commit is taken");
}

/* Commits the window's image, with the fence or without one, as protocol.c does. */
static void
test_window_commit(
	struct kwl_object *image,
	int fenced)
{
	/* The image is queued for the scheduler. */
	window.queued = image;
	window.ready = 1;

	/* It may still be being drawn. */
	if (fenced) {
		window.fences[0].fd = fence[0];
		window.fence_count = 1U;
	}

	/* The state of the sub-surfaces goes with the commit. */
	kwl_subsurface_applied(&window);
}

/* The window's image is drawn: its fence can be read (the scheduler closes that end). */
static void
test_fence_done(
	void)
{
	/* The writing end goes. */
	close(fence[1]);
	fence[1] = 0;
}

/* Sets a surface's size for its next commit, as wp_viewport.set_destination does. */
static void
test_size(
	struct kwl_object *surface,
	int32_t width,
	int32_t height)
{
	/* The pending size, which the next commit takes. */
	surface->pending_destination[0] = width;
	surface->pending_destination[1] = height;
	surface->viewport_changed = 1;
}

/* The position set for a window's commit stays away until the image of that commit is shown. */
static void
case_position_waits_for_the_image(
	void)
{
	/* The window and the video show their first images. */
	test_reset();

	/* The commits of the case. */
	test_request(&video_role, REQUEST_SET_POSITION, 10, 120);
	test_window_commit(&window_images[1], 1);
	kwl_schedule(&server);
	check(window.current == &window_images[0], "position: the window keeps its image while the new one is drawn");
	check(video.sub_x == 10 && video.sub_y == 20, "position: the video stays at the hole of the image shown");
	check(server.dirty == 0, "position: no frame is asked for the position alone");

	/* The image is drawn. */
	test_fence_done();
	kwl_schedule(&server);
	check(window.current == &window_images[1], "position: the window's new image is taken");
	check(video.sub_x == 10 && video.sub_y == 120, "position: the video moves with it");
	check(server.dirty != 0, "position: a frame is asked for both");
}

/* A synchronized video's picture that came with the window's commit waits for its image too. */
static void
case_picture_waits_for_the_image(
	void)
{
	/* The window and the video show their first images. */
	test_reset();

	/* The commits of the case. */
	test_request(&video_role, REQUEST_SET_POSITION, 10, 120);
	test_video_commit(&video, &video_images[1], 1);
	test_window_commit(&window_images[1], 1);
	kwl_schedule(&server);
	check(video.current == &video_images[0], "picture: the picture shown stays while the window's image is drawn");

	/* One shown by itself meanwhile waits as well: it replaces the one that waits. */
	test_request(&video_role, REQUEST_SET_DESYNC, 0, 0);
	test_video_commit(&video, &video_images[1], 1);
	kwl_schedule(&server);
	check(video.current == &video_images[0], "picture: a later one waits behind it");

	/* The image is drawn. */
	test_fence_done();
	kwl_schedule(&server);
	check(window.current == &window_images[1] && video.current == &video_images[1], "picture: both are taken in one pass");

	/* From now on the video goes by itself again. */
	test_video_commit(&video, &video_images[0], 1);
	kwl_schedule(&server);
	check(video.current == &video_images[0], "picture: the next one is shown by itself");
}

/* A window's commit without a fence is taken with its sub-surfaces in the next pass. */
static void
case_no_fence_is_taken_at_once(
	void)
{
	/* The window and the video show their first images. */
	test_reset();

	/* The commits of the case. */
	test_request(&video_role, REQUEST_SET_POSITION, 30, 40);
	test_video_commit(&video, &video_images[1], 1);
	test_window_commit(&window_images[1], 0);
	kwl_schedule(&server);
	check(window.current == &window_images[1], "no fence: the window's image is taken");
	check(video.current == &video_images[1], "no fence: the video's picture is taken");
	check(video.sub_x == 30 && video.sub_y == 40, "no fence: the video moves");
	close(fence[0]);
}

/* A position set after the window's commit belongs to its next one. */
static void
case_newest_position_is_taken(
	void)
{
	/* The window and the video show their first images. */
	test_reset();

	/* The commits of the case. */
	test_request(&video_role, REQUEST_SET_POSITION, 10, 120);
	test_window_commit(&window_images[1], 1);
	test_request(&video_role, REQUEST_SET_POSITION, 10, 220);
	test_fence_done();
	kwl_schedule(&server);
	check(video.sub_y == 120, "next: the position of the commit taken");
	test_window_commit(&window_images[0], 0);
	kwl_schedule(&server);
	check(video.sub_y == 220, "next: then the one set after it");
}

/* A desynchronized video's own commit does not wait for the window's image. */
static void
case_alone_does_not_wait(
	void)
{
	/* The window and the video show their first images. */
	test_reset();

	/* The commits of the case. */
	test_request(&video_role, REQUEST_SET_DESYNC, 0, 0);
	test_window_commit(&window_images[1], 1);
	test_video_commit(&video, &video_images[1], 1);
	kwl_schedule(&server);
	check(window.current == &window_images[0], "alone: the window's image is still drawn");
	check(video.current == &video_images[1], "alone: the video's picture is shown");
	close(fence[0]);
}

/* A picture taken away with a window's commit stays until the window's image without the hole is shown. */
static void
case_taken_away_waits(
	void)
{
	/* The window and the video show their first images. */
	test_reset();

	/* The commits of the case. */
	test_video_commit(&video, NULL, 1);
	test_window_commit(&window_images[1], 1);
	kwl_schedule(&server);
	check(video.current == &video_images[0], "away: the picture stays under the hole");
	test_fence_done();
	kwl_schedule(&server);
	check(video.current == NULL, "away: it goes with the window's image");
}

/* A surface under a sub-surface that waits waits too. */
static void
case_under_a_sub_surface_waits(
	void)
{
	/* The window and the video show their first images. */
	test_reset();

	/* The commits of the case. */
	test_request(&inner_role, REQUEST_SET_POSITION, 5, 6);
	test_video_commit(&inner, &video_images[1], 1);
	test_video_commit(&video, &video_images[1], 1);
	test_window_commit(&window_images[1], 1);
	kwl_schedule(&server);
	check(inner.current == &inner_image, "under: its picture waits");
	check(inner.sub_x == 1 && inner.sub_y == 2, "under: its position waits");
	test_fence_done();
	kwl_schedule(&server);
	kwl_schedule(&server);
	check(inner.current == &video_images[1], "under: its picture is taken");
	check(inner.sub_x == 5 && inner.sub_y == 6, "under: it moves");
}

/* The size a video's commit set waits for the window's image, and so does the one of the commit after it. */
static void
case_size_waits_for_the_image(
	void)
{
	/* The video is shown at 400 x 225. */
	test_reset();
	video.destination[0] = 400;
	video.destination[1] = 225;

	/* A smaller one is cached with the video's commit, and goes with the window's. */
	test_size(&video, 400, 180);
	test_video_commit(&video, &video_images[1], 1);
	check(video.destination[1] == 225, "size: it is kept with the commit");
	test_window_commit(&window_images[1], 1);

	/* A third one is cached while the window's image is still drawn. */
	test_size(&video, 400, 90);
	test_video_commit(&video, &video_images[0], 1);
	kwl_schedule(&server);
	check(video.destination[1] == 225, "size: the picture shown keeps its size");

	/* The image is drawn. */
	test_fence_done();
	kwl_schedule(&server);
	check(video.destination[1] == 180 && video.current == &video_images[1], "size: it is taken with the image");

	/* The third one goes with the window's next commit. */
	test_window_commit(&window_images[0], 0);
	kwl_schedule(&server);
	check(video.destination[1] == 90 && video.current == &video_images[0], "size: then the next one");
}

/* A window's own size and a desynchronized video's wait for no other surface. */
static void
case_size_alone_applies(
	void)
{
	/* The window's applies with its commit. */
	test_reset();
	test_size(&window, 800, 600);
	kwl_viewport_commit(&window);
	check(window.destination[0] == 800 && window.destination[1] == 600, "size alone: the window's applies with its commit");

	/* The video's applies with its picture, in the next pass. */
	test_request(&video_role, REQUEST_SET_DESYNC, 0, 0);
	test_size(&video, 320, 180);
	test_video_commit(&video, &video_images[1], 1);
	kwl_schedule(&server);
	check(video.destination[0] == 320 && video.destination[1] == 180, "size alone: the video's applies in the next pass");
	close(fence[0]);
}

/* Runs the cases and reports them. */
int
main(
	void)
{
	/* Runs each case from a fresh desktop. */
	case_position_waits_for_the_image();
	case_picture_waits_for_the_image();
	case_no_fence_is_taken_at_once();
	case_newest_position_is_taken();
	case_alone_does_not_wait();
	case_taken_away_waits();
	case_under_a_sub_surface_waits();
	case_size_waits_for_the_image();
	case_size_alone_applies();

	/* Says that a check failed. */
	if (failures != 0U) {
		printf("wayland-subsurface-fence-host-test: FAIL (%u checks, %u failed)\n", checks, failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("wayland-subsurface-fence-host-test: PASS (%u checks, 0 failed)\n", checks);
	return 0;
}

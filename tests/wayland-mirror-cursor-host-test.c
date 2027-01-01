/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of who shows the cursor while a display mirrors the
 * desktop (userland/desktop/wayland/cursor-plane.c, bridge.c, damage.c).
 *
 * The mirror's picture is a copy of the frames, so the frames must draw the
 * cursor for as long as a display shows the copy.  It checks that a single
 * display and an extended desktop keep the cursor on its plane, where a
 * pointer's move damages no frame; that the mirror with a display open
 * empties the plane, draws the frame again and damages a move's places; that
 * the plane comes back, with one more frame, when the mirror ends, when its
 * display is lost and when it closes; and that the bridge lays the cursor in
 * each of these but the mirror.
 */

#include "userland/desktop/wayland/cursor-plane.c"

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The compositor, its record, and the arrow the cursor is. */
static struct kwl_server server;
static struct kwl_compose compose;
static struct kwl_import arrow;

/* Whether the screen is recorded, played. */
static int recording;

/* Room for the arrow's pixels, which nothing reads here. */
static unsigned char arrow_pixels[32U * 32U * 4U];

static void check(int condition, const char *scene, const char *name);
static void pass(const char *scene, unsigned plane, unsigned redrawn);

int
main(
	void)
{
	int taken;

	/* An open plane, the arrow at a place of the anchor. */
	arrow.staging = (VkImage)(uintptr_t)1U;
	arrow.map = arrow_pixels;
	arrow.width = 32U;
	arrow.height = 32U;
	server.compose = &compose;
	server.arrow = &arrow;
	server.pointer_output = KWL_PLANE_ANCHOR;
	server.pointer_x = 300;
	server.pointer_y = 200;
	pthread_mutex_init(&server.cursor_box.lock, NULL);
	pthread_cond_init(&server.cursor_box.changed, NULL);
	compose.output_open = 1U;
	compose.cursor_plane.open = 1U;
	compose.cursor_plane.width = 64U;
	compose.cursor_plane.height = 64U;

	/* One display, in either mode: the plane. */
	compose.display_mode = KWL_DISPLAYS_EXTENDED;
	pass("one display", 1U, 1U);
	compose.display_mode = KWL_DISPLAYS_MIRROR;
	pass("mirror chosen, one display", 1U, 0U);

	/* A display plugged in while the mirror is chosen: the frames. */
	compose.heads[0].open = 1U;
	pass("mirror", 0U, 1U);
	pass("mirror goes on", 0U, 0U);

	/* The extended desktop and back. */
	compose.display_mode = KWL_DISPLAYS_EXTENDED;
	pass("extended", 1U, 1U);
	compose.display_mode = KWL_DISPLAYS_MIRROR;
	pass("mirror again", 0U, 1U);

	/* The display lost, then closed: the plane at once. */
	compose.heads[0].lost = 1U;
	pass("mirror's display lost", 1U, 1U);
	compose.heads[0].open = 0U;
	compose.heads[0].lost = 0U;
	pass("mirror's display closed", 1U, 0U);

	/* The bridge lays the cursor but in the mirror, whose copy is of the frames. */
	compose.cursor_plane.open = 0U;
	compose.bridge = (struct kwl_bridge *)&arrow;
	taken = kwl_bridge_cursor_takes(&server);
	check(taken == 1, "bridge, one display", "the bridge lays the cursor");
	compose.heads[1].open = 1U;
	taken = kwl_bridge_cursor_takes(&server);
	check(taken == 0, "bridge, mirror", "the frames draw the cursor");
	taken = kwl_cursor_plane_takes(&server);
	check(taken == 0, "bridge, mirror", "a move damages the frame");
	compose.display_mode = KWL_DISPLAYS_EXTENDED;
	taken = kwl_bridge_cursor_takes(&server);
	check(taken == 1, "bridge, extended", "the bridge lays the cursor");

	/* A recording's pictures are of the frames too. */
	recording = 1;
	taken = kwl_bridge_cursor_takes(&server);
	check(taken == 0, "bridge, recorded", "the frames draw the cursor");
	recording = 0;
	taken = kwl_bridge_cursor_takes(&server);
	check(taken == 1, "bridge, no longer recorded", "the bridge lays the cursor");

	/* The result. */
	printf("wayland-mirror-cursor-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts a check, and says one that failed. */
static void
check(
	int condition,
	const char *scene,
	const char *name)
{
	/* One more check. */
	checks++;
	if (condition)
		return;

	/* It failed. */
	failures++;
	printf("FAIL %s: %s\n", scene, name);
}

/*
 * Runs a move of the pointer and a pass of the event loop, and checks
 * whether the plane shows the cursor (plane) or the frames do, and whether
 * the pass asked for the whole frame again (redrawn).
 */
static void
pass(
	const char *scene,
	unsigned plane,
	unsigned redrawn)
{
	int32_t old_x;

	/* The move, before the pass as in the event loop. */
	server.dirty = 0;
	server.damaged = 0;
	old_x = server.pointer_x;
	server.pointer_x++;
	kwl_damage_pointer(&server, old_x, server.pointer_y);
	check((server.damaged == 0) == (plane != 0U), scene, "a move damages the frames only when they draw the cursor");

	/* The pass: the frame's own answer, the box of the cursor thread, and the frame asked for. */
	kwl_cursor_plane_update(&server);
	check(compose.cursor_plane.shown == plane, scene, "the frame leaves the cursor to the plane only when it shows it");
	check(server.cursor_box.show == plane, scene, "the plane shows the cursor or is empty");
	check((server.cursor_box.image != NULL) == (plane != 0U), scene, "the plane's image");
	check((server.dirty != 0) == (redrawn != 0U), scene, "a change draws the frame again");
}

/* The cursor of these cases is always the arrow. */
int
kwl_compose_cursor_source(
	struct kwl_server *owner,
	const struct kwl_import **image,
	int32_t *hotspot_x,
	int32_t *hotspot_y)
{
	/* Its tip at the pointer. */
	*image = owner->arrow;
	*hotspot_x = 0;
	*hotspot_y = 0;
	return 1;
}

/* Every image is in its layout. */
int
kwl_compose_task_ready(
	struct kwl_compose *owner,
	const struct kwl_import *import)
{
	(void)owner;
	(void)import;
	return 1;
}

/* Whether the screen is recorded. */
int
kwl_record_active(
	void)
{
	return recording;
}

/* The log says everything. */
int
kwl_log_quiet(
	struct kwl_server *owner)
{
	(void)owner;
	return 0;
}

/* The pointer's place is not a secret's. */
int
kwl_pointer_hidden(
	struct kwl_server *owner)
{
	(void)owner;
	return 0;
}

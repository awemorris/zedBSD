/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that the compositor gives every buffer of a sub-surface
 * back to its client, once and not while it is still shown or cached
 * (userland/desktop/wayland/subsurface.c with objects.c, protocol.c,
 * viewport.c and display.c).  A synchronized sub-surface keeps its commits in
 * a cache until its parent commits; a picture that a later one replaces
 * there, or whose sub-surface goes, is never shown, and its client may draw
 * into it again only after the release.
 *
 * The requests go through kwl_dispatch and the images are taken by
 * kwl_schedule.  Built and run by tests/wayland-subsurface-release-host-test.sh.
 */

#include "userland/desktop/wayland/kwl.h"
#include "userland/desktop/wayland/compose.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The objects of the client, by their numbers. */
#define ID_SUBCOMPOSITOR	1U
#define ID_WINDOW		2U
#define ID_VIDEO		3U
#define ID_SUBSURFACE		4U
#define ID_PICTURE		10U

/* How many pictures the client has: numbers ID_PICTURE and up. */
#define TEST_PICTURES		5U

/* The requests of wl_surface the cases send. */
#define SURFACE_DESTROY		0U
#define SURFACE_ATTACH		1U
#define SURFACE_COMMIT		6U

/* The request of wl_subcompositor that makes a sub-surface. */
#define GET_SUBSURFACE		1U

/* The requests of wl_subsurface the cases send. */
#define SUBSURFACE_DESTROY	0U
#define SUBSURFACE_SET_DESYNC	5U

/* The compositor and its client, anew in each case. */
static struct kwl_server server;
static struct kwl_client *client;

/* The pictures' images, which only say that the buffers have one. */
static struct kwl_import images[TEST_PICTURES];

/* How many releases each picture's buffer got in this case, and how many events went to a client that is gone. */
static unsigned releases[TEST_PICTURES];
static unsigned late_events;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void check_releases(unsigned first, unsigned second, unsigned third, const char *name);
static void test_reset(void);
static void test_end(void);
static void test_request(uint32_t id, uint32_t opcode, const uint32_t *words, unsigned count);
static void test_attach(unsigned picture);
static void test_attach_none(void);
static void test_video_commit(unsigned picture);
static void test_window_commit(void);
static void case_two_pictures(void);
static void case_three_pictures(void);
static void case_attach_alone_replaces_nothing(void);
static void case_subsurface_goes(void);
static void case_surface_goes(void);
static void case_desynchronized(void);
static void case_taken_away(void);
static void case_same_picture_again(void);
static void case_shown_picture_again(void);
static void case_destroyed_buffer(void);
static void case_client_goes(void);

/* Counts the releases the client is sent. */
int
kwl_emit(
	struct kwl_client *called_client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	unsigned picture;

	(void)payload;
	(void)size;

	/* A client that is going hears nothing any more. */
	if (called_client->fatal)
		late_events++;

	/* Only a picture's buffer has events here, of which release is the only one. */
	if (object < ID_PICTURE || object >= ID_PICTURE + TEST_PICTURES || opcode != 0U)
		return 0;

	/* The picture's count. */
	picture = object - ID_PICTURE;
	releases[picture]++;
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

/* Checks how many releases the pictures 1, 2 and 3 got so far. */
static void
check_releases(
	unsigned first,
	unsigned second,
	unsigned third,
	const char *name)
{
	int same;

	/* Each picture's own count. */
	same = 1;
	if (releases[1] != first)
		same = 0;
	if (releases[2] != second)
		same = 0;
	if (releases[3] != third)
		same = 0;

	/* The counts are told with a check that fails. */
	check(same, name);
	if (!same)
		printf("  releases %u/%u/%u, wanted %u/%u/%u\n", releases[1], releases[2], releases[3], first, second, third);
}

/* A window with a synchronized sub-surface that shows picture 0. */
static void
test_reset(
	void)
{
	struct kwl_object *created;
	uint32_t words[3];
	unsigned index;

	/* Nothing was released; the scheduler ends its pass once it took the images. */
	memset(releases, 0, sizeof(releases));
	late_events = 0U;
	memset(&server, 0, sizeof(server));
	server.gpu_state = KWL_GPU_RUNNING;
	server.sleep_hold = 1U;

	/* The client. */
	client = calloc(1, sizeof(*client));
	if (client == NULL)
		exit(2);
	client->server = &server;
	client->fd = -1;
	server.clients = client;

	/* Its surfaces and the object that makes a sub-surface. */
	(void)kwl_create(client, ID_SUBCOMPOSITOR, KWL_SUBCOMPOSITOR, 1U);
	(void)kwl_create(client, ID_WINDOW, KWL_SURFACE, 4U);
	(void)kwl_create(client, ID_VIDEO, KWL_SURFACE, 4U);

	/* Its pictures' buffers, each with an image. */
	for (index = 0U; index < TEST_PICTURES; index++) {
		created = kwl_create(client, ID_PICTURE + index, KWL_BUFFER, 1U);
		if (created == NULL)
			exit(2);
		images[index].width = 1280U;
		images[index].height = 720U;
		created->import = &images[index];
	}

	/* The video is a sub-surface of the window, synchronized as each starts. */
	words[0] = ID_SUBSURFACE;
	words[1] = ID_VIDEO;
	words[2] = ID_WINDOW;
	test_request(ID_SUBCOMPOSITOR, GET_SUBSURFACE, words, 3U);

	/* Picture 0 is shown. */
	test_video_commit(0U);
	test_window_commit();
	check(releases[0] == 0U, "the picture shown is not released");
}

/* The client goes, with all it has. */
static void
test_end(
	void)
{
	/* The objects are freed, which the address sanitizer checks. */
	kwl_client_destroy(client);
	client = NULL;

	/* The pictures wait for their turn to be let go of. */
	while (server.retiring != NULL)
		kwl_retire_tick(&server);

	/* None of it was told to the client. */
	check(late_events == 0U, "a client that is gone is sent nothing");
}

/* Sends a request of the client as its words on the wire. */
static void
test_request(
	uint32_t id,
	uint32_t opcode,
	const uint32_t *words,
	unsigned count)
{
	unsigned char bytes[16];
	int error;

	/* The words, in the host's order as the wire has them. */
	memset(bytes, 0, sizeof(bytes));
	if (count != 0U)
		memcpy(bytes, words, count * sizeof(words[0]));

	/* The request is taken. */
	error = kwl_dispatch(client, id, opcode, bytes, count * sizeof(words[0]));
	check(error == 0, "the request is taken");
}

/* Attaches a picture to the video. */
static void
test_attach(
	unsigned picture)
{
	uint32_t words[3];

	/* The picture, at no offset. */
	words[0] = ID_PICTURE + picture;
	words[1] = 0U;
	words[2] = 0U;
	test_request(ID_VIDEO, SURFACE_ATTACH, words, 3U);
}

/* Attaches no picture to the video, whose next commit takes the one shown away. */
static void
test_attach_none(
	void)
{
	static const uint32_t words[3] = {0U, 0U, 0U};

	/* No buffer. */
	test_request(ID_VIDEO, SURFACE_ATTACH, words, 3U);
}

/* Commits a picture to the video. */
static void
test_video_commit(
	unsigned picture)
{
	/* The picture and the commit that has it. */
	test_attach(picture);
	test_request(ID_VIDEO, SURFACE_COMMIT, NULL, 0U);
}

/* Commits the window, and has the scheduler take what came with it. */
static void
test_window_commit(
	void)
{
	/* The video's cached commit goes with it. */
	test_request(ID_WINDOW, SURFACE_COMMIT, NULL, 0U);
	kwl_schedule(&server);
}

/* Of two pictures before the window's commit, the first is never shown. */
static void
case_two_pictures(
	void)
{
	/* The second replaces the first. */
	test_reset();
	test_video_commit(1U);
	check_releases(0U, 0U, 0U, "two: a cached picture is kept");
	test_video_commit(2U);
	check_releases(1U, 0U, 0U, "two: the picture replaced is released");

	/* The window's commit shows the second. */
	test_window_commit();
	check(releases[0] == 1U, "two: the picture shown before is released");
	check_releases(1U, 0U, 0U, "two: the picture shown is not released");

	/* The next one replaces it. */
	test_video_commit(3U);
	test_window_commit();
	check_releases(1U, 1U, 0U, "two: each picture is released once");
	test_end();
}

/* Of three pictures before the window's commit, the first two are never shown. */
static void
case_three_pictures(
	void)
{
	/* Each replaces the one before. */
	test_reset();
	test_video_commit(1U);
	test_video_commit(2U);
	test_video_commit(3U);
	check_releases(1U, 1U, 0U, "three: the two pictures replaced are released");

	/* The window's commit shows the last. */
	test_window_commit();
	check_releases(1U, 1U, 0U, "three: the picture shown is not released");

	/* The next one replaces it. */
	test_video_commit(4U);
	test_window_commit();
	check_releases(1U, 1U, 1U, "three: each picture is released once");
	test_end();
}

/* A picture attached and not committed yet replaces nothing. */
static void
case_attach_alone_replaces_nothing(
	void)
{
	/* The first is cached while the second is only attached. */
	test_reset();
	test_video_commit(1U);
	test_attach(2U);
	check_releases(0U, 0U, 0U, "attach: the cached picture is kept");

	/* The window's commit shows the first. */
	test_window_commit();
	check_releases(0U, 0U, 0U, "attach: the picture shown is not released");
	test_end();
}

/* The sub-surface goes before the window commits. */
static void
case_subsurface_goes(
	void)
{
	/* The cached picture will not be shown. */
	test_reset();
	test_video_commit(1U);
	test_request(ID_SUBSURFACE, SUBSURFACE_DESTROY, NULL, 0U);
	check_releases(1U, 0U, 0U, "role gone: the cached picture is released");

	/* The window's commit finds nothing of it. */
	test_window_commit();
	check_releases(1U, 0U, 0U, "role gone: the cached picture is released once");
	test_end();
}

/* The video's surface goes before the window commits. */
static void
case_surface_goes(
	void)
{
	/* The cached picture and the one shown come back. */
	test_reset();
	test_video_commit(1U);
	test_request(ID_VIDEO, SURFACE_DESTROY, NULL, 0U);
	check_releases(1U, 0U, 0U, "surface gone: the cached picture is released");
	check(releases[0] == 1U, "surface gone: the picture shown is released");
	test_end();
}

/* The sub-surface is made desynchronized with a picture cached. */
static void
case_desynchronized(
	void)
{
	/* The cached picture shows at once. */
	test_reset();
	test_video_commit(1U);
	test_video_commit(2U);
	test_request(ID_SUBSURFACE, SUBSURFACE_SET_DESYNC, NULL, 0U);
	check_releases(1U, 0U, 0U, "desync: only the picture replaced is released");
	kwl_schedule(&server);
	check(releases[0] == 1U, "desync: the picture shown before is released");

	/* The next one shows without the window's commit. */
	test_video_commit(3U);
	check_releases(1U, 0U, 0U, "desync: the picture shown is kept until the next is taken");
	kwl_schedule(&server);
	check_releases(1U, 1U, 0U, "desync: each picture is released once");
	test_end();
}

/* A commit without a picture replaces a cached picture. */
static void
case_taken_away(
	void)
{
	/* The cached picture will not be shown. */
	test_reset();
	test_video_commit(1U);
	test_attach_none();
	test_request(ID_VIDEO, SURFACE_COMMIT, NULL, 0U);
	check_releases(1U, 0U, 0U, "taken away: the cached picture is released");
	check(releases[0] == 0U, "taken away: the picture shown stays until the window's commit");

	/* The window's commit takes the one shown away. */
	test_window_commit();
	check(releases[0] == 1U, "taken away: the picture shown is released");
	check_releases(1U, 0U, 0U, "taken away: the cached picture is released once");
	test_end();
}

/* The same picture is committed twice before the window commits. */
static void
case_same_picture_again(
	void)
{
	/* It replaces itself, and is kept. */
	test_reset();
	test_video_commit(1U);
	test_video_commit(1U);
	check_releases(0U, 0U, 0U, "same: the picture that is cached again is kept");
	test_window_commit();
	check_releases(0U, 0U, 0U, "same: the picture shown is not released");

	/* The next one replaces it. */
	test_video_commit(2U);
	test_window_commit();
	check_releases(1U, 0U, 0U, "same: the picture is released once");
	test_end();
}

/* The picture that is shown is committed again, and replaced in the cache. */
static void
case_shown_picture_again(
	void)
{
	/* It is shown until the window's commit, whatever the cache holds. */
	test_reset();
	test_video_commit(0U);
	test_video_commit(1U);
	check(releases[0] == 0U, "shown: the picture shown is not released while it is shown");

	/* The window's commit shows the next. */
	test_window_commit();
	check(releases[0] == 1U, "shown: the picture is released once");
	check_releases(0U, 0U, 0U, "shown: the new picture is not released");
	test_end();
}

/* A buffer the client destroyed is freed when the cache lets go of it, and is not told. */
static void
case_destroyed_buffer(
	void)
{
	/* The cached picture's buffer goes, and the next picture replaces it. */
	test_reset();
	test_video_commit(1U);
	test_request(ID_PICTURE + 1U, 0U, NULL, 0U);
	test_video_commit(2U);
	check_releases(0U, 0U, 0U, "destroyed: a buffer that is gone is not told");
	test_window_commit();
	check_releases(0U, 0U, 0U, "destroyed: the picture shown is not released");
	test_end();
}

/* The client goes with a picture cached and another replaced. */
static void
case_client_goes(
	void)
{
	/* What is left is freed with the client, which is told nothing. */
	test_reset();
	test_video_commit(1U);
	test_video_commit(2U);
	test_end();
	check_releases(1U, 0U, 0U, "client gone: only the picture replaced before was released");
}

/* Runs the cases and reports them. */
int
main(
	void)
{
	/* Runs each case with a compositor of its own. */
	case_two_pictures();
	case_three_pictures();
	case_attach_alone_replaces_nothing();
	case_subsurface_goes();
	case_surface_goes();
	case_desynchronized();
	case_taken_away();
	case_same_picture_again();
	case_shown_picture_again();
	case_destroyed_buffer();
	case_client_goes();

	/* Says that a check failed. */
	if (failures != 0U) {
		printf("wayland-subsurface-release-host-test: FAIL (%u checks, %u failed)\n", checks, failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("wayland-subsurface-release-host-test: PASS (%u checks, 0 failed)\n", checks);
	return 0;
}

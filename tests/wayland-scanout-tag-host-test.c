/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the tags of lent images
 * (userland/desktop/wayland/scanout.c, kwl_scanout_tag).
 *
 * A client draws into none of a lend's buffers before the compositor
 * releases it, so a buffer whose tag is not taken has to be released at
 * once.  It checks, for a tag that is taken and for each one that is not
 * (the lend withdrawn or replaced, no lend, another window's game object,
 * an index past the images, an image tagged already, a buffer tagged twice,
 * a size a pixel off), how many releases each buffer gets and what is left
 * of its holds.
 *
 * The holds and the releases are the compositor's own (objects.c); the
 * events sent are counted where they leave.
 */

#include "tests/wayland-scanout-host.h"

/* The protocol identities of the two buffers the client tags. */
#define TAG_FIRST_ID	100U
#define TAG_SECOND_ID	101U

/* The serial of the lend, and the images it lends. */
#define TAG_SERIAL	3U
#define TAG_IMAGES	3U

/* The client of the game, and the lend it is given; both set again by each case. */
static struct kwl_client client;
static struct kwl_game_chain chain;

/* The two buffers the client tags. */
static struct kwl_object first;
static struct kwl_object second;

/* Another window of the client, and its game object, which has no lend. */
static struct kwl_object other_window;
static struct kwl_object other_game;

/* The releases sent for each buffer since the case started, and those of any other object. */
static unsigned first_releases;
static unsigned second_releases;
static unsigned stray_releases;

/* The defects the compositor reported of itself, over the whole run. */
static unsigned fatals;

static void tag_start(void);
static void tag_buffer(struct kwl_object *buffer, uint32_t id);
static void tag_expect(const char *scene, const struct kwl_object *buffer, unsigned releases_wanted, unsigned holds_wanted, unsigned busy_wanted);
static void tag_image_return(uint32_t index);
static void tag_commit_and_replace(struct kwl_object *buffer);
static void case_taken(void);
static void case_withdrawn(void);
static void case_no_lend(void);
static void case_other_window(void);
static void case_index(void);
static void case_image_taken(void);
static void case_tagged_twice(void);
static void case_size(void);

int
main(
	void)
{
	/* A tag that is taken. */
	case_taken();

	/* Each tag that is not. */
	case_withdrawn();
	case_no_lend();
	case_other_window();
	case_index();
	case_image_taken();
	case_tagged_twice();
	case_size();

	/* No hold was dropped that was never taken, and no other object was released. */
	check(fatals == 0U, "the whole run", "no defect reported");

	/* The result. */
	printf("wayland-scanout-tag-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* Counts an event to the client: a wl_buffer.release is opcode 0 of a buffer, without arguments. */
int
kwl_emit(
	struct kwl_client *owner,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	(void)owner;
	(void)payload;

	/* Only releases are sent on these paths; anything else counts as stray. */
	if (opcode != 0U || size != 0U) {
		stray_releases++;
	} else if (object == TAG_FIRST_ID) {
		first_releases++;
	} else if (object == TAG_SECOND_ID) {
		second_releases++;
	} else {
		stray_releases++;
	}

	/* Succeeded: the client took it. */
	return 0;
}

/* The per-frame lines are not asked for. */
int
kwl_log_frames(
	struct kwl_server *owner)
{
	(void)owner;
	return 0;
}

/* No keyboard measurement waits for a release. */
void
kwl_keyboard_client_told(
	struct kwl_client *owner)
{
	(void)owner;
}

/* A defect of the compositor's own is counted and printed. */
void
kwl_fatal(
	const char *format,
	...)
{
	fatals++;
	printf("fatal: %s\n", format);
}

/* Sets a lend of the display's images to the game, and two buffers of the client that hold none. */
static void
tag_start(
	void)
{
	/* The compositor with its game, and the game object tied to its window. */
	scene_start();
	memset(&client, 0, sizeof(client));
	client.server = &server;
	window.client = &client;
	window.id = 1U;
	game.surface = &window;

	/* Two buffers of the images' size. */
	tag_buffer(&first, TAG_FIRST_ID);
	tag_buffer(&second, TAG_SECOND_ID);

	/* The lend, every image the client's to draw into. */
	memset(&chain, 0, sizeof(chain));
	chain.serial = TAG_SERIAL;
	chain.output.image_count = TAG_IMAGES;
	chain.output.width = 1920U;
	chain.output.height = 1080U;
	chain.flight = -1;
	chain.state[0] = KWL_GAME_FREE;
	chain.state[1] = KWL_GAME_FREE;
	chain.state[2] = KWL_GAME_FREE;

	/* The game mode, showing the window; no release of an earlier case's chain waits. */
	server.scanout = &chain;
	server.scanout_surface = &window;
	server.scanout_claim = 1U;
	scanout_closings = NULL;

	/* Nothing sent yet. */
	first_releases = 0U;
	second_releases = 0U;
	stray_releases = 0U;
}

/* Sets a GPU buffer of the client, of the images' size, that nothing holds. */
static void
tag_buffer(
	struct kwl_object *buffer,
	uint32_t id)
{
	/* The buffer as it was just imported. */
	memset(buffer, 0, sizeof(*buffer));
	buffer->client = &client;
	buffer->id = id;
	buffer->kind = KWL_BUFFER;
	buffer->gpu_width = 1920U;
	buffer->gpu_height = 1080U;
}

/* Checks a buffer's releases so far, its holds and its busy mark, and that nothing else was sent. */
static void
tag_expect(
	const char *scene,
	const struct kwl_object *buffer,
	unsigned releases_wanted,
	unsigned holds_wanted,
	unsigned busy_wanted)
{
	unsigned releases_seen;

	/* The count of this buffer. */
	releases_seen = first_releases;
	if (buffer == &second)
		releases_seen = second_releases;

	/* The releases, and what is left of the buffer. */
	if (releases_seen != releases_wanted || buffer->holds != holds_wanted || buffer->busy != busy_wanted) {
		printf("buffer %u: releases=%u (wanted %u) holds=%u (wanted %u) busy=%u (wanted %u)\n",
		    buffer->id, releases_seen, releases_wanted, buffer->holds, holds_wanted, buffer->busy, busy_wanted);
	}
	check(releases_seen == releases_wanted, scene, "the releases of the buffer");
	check(buffer->holds == holds_wanted, scene, "the holds of the buffer");
	check(buffer->busy == busy_wanted, scene, "the busy mark of the buffer");
	check(stray_releases == 0U, scene, "no other event");
}

/* The display gives an image back: the present thread's job returns having acquired it. */
static void
tag_image_return(
	uint32_t index)
{
	struct scanout_present *job;

	/* A job of the chain shown, which the taking frees. */
	job = calloc(1, sizeof(*job));
	if (job == NULL) {
		check(0, "an image comes back", "memory for the job");
		return;
	}

	/* It presented nothing and acquired the one image. */
	job->chain = &chain;
	job->claim = server.scanout_claim;
	job->result = VK_SUCCESS;
	job->acquired = 1U << index;
	scanout_present_done(&server, &job->lane);
}

/* The client commits the buffer as an ordinary one, and a later commit replaces it. */
static void
tag_commit_and_replace(
	struct kwl_object *buffer)
{
	/* The attach holds it and the commit marks it, as protocol.c does. */
	kwl_buffer_get(buffer);
	buffer->busy = 1U;

	/* Replaced: the surface's hold goes. */
	kwl_buffer_put(buffer);
}

/* A tag of the lend now, of an image free or held by the swapchain: taken, and released only as the image is the client's. */
static void
case_taken(
	void)
{
	/* The image is the client's: the buffer goes back to it at once, as the image's buffer. */
	tag_start();
	chain.state[1] = KWL_GAME_FREE;
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, 1U);
	tag_expect("a tag of a free image", &first, 1U, 0U, 0U);
	check(chain.buffers[1] == &first && first.lend_chain == &chain && first.lend_index == 1U, "a tag of a free image", "it is taken");

	/* The swapchain has the image: the buffer is held, not released. */
	tag_start();
	chain.state[1] = KWL_GAME_CHAIN;
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, 1U);
	tag_expect("a tag of a held image", &first, 0U, 1U, 1U);
	check(chain.buffers[1] == &first && chain.held[1] == 1U && first.lend_chain == &chain, "a tag of a held image", "it is taken");
}

/* A tag of a lend that ended: released once, and an ordinary buffer from then. */
static void
case_withdrawn(
	void)
{
	/* The lend is withdrawn before the client's buffer is tagged. */
	tag_start();
	kwl_scanout_leave(&server, KWL_SCANOUT_NO_WINDOW);
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, 0U);
	tag_expect("a tag after the withdrawal", &first, 1U, 0U, 0U);
	check(chain.buffers[0] == NULL && first.lend_chain == NULL, "a tag after the withdrawal", "it holds no image");

	/* Committed and replaced as any buffer: one more release. */
	tag_commit_and_replace(&first);
	tag_expect("the buffer committed after it", &first, 2U, 0U, 0U);

	/* A newer lend is on when the old lend's tag comes. */
	tag_start();
	chain.serial = TAG_SERIAL + 1U;
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, 0U);
	tag_expect("a tag of the lend before", &first, 1U, 0U, 0U);
	check(chain.buffers[0] == NULL && first.lend_chain == NULL, "a tag of the lend before", "it holds no image");
}

/* A tag while nothing is lent: released once. */
static void
case_no_lend(
	void)
{
	/* Nothing is lent yet: the window is one the game mode would enter. */
	tag_start();
	server.scanout = NULL;
	server.scanout_surface = NULL;
	pass("a tag without a lend", 1U);
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, 0U);
	tag_expect("a tag without a lend", &first, 1U, 0U, 0U);
	check(first.lend_chain == NULL, "a tag without a lend", "it holds no image");
}

/* A tag from the game object of a window that is not shown straight: released once. */
static void
case_other_window(
	void)
{
	/* The other window's game object names the lend's serial. */
	tag_start();
	other_window.id = 2U;
	other_game.surface = &other_window;
	kwl_scanout_tag(&server, &other_game, &first, TAG_SERIAL, 0U);
	tag_expect("a tag of another window", &first, 1U, 0U, 0U);
	check(chain.buffers[0] == NULL && first.lend_chain == NULL, "a tag of another window", "it holds no image");
}

/* A tag of an image the lend does not have: released once. */
static void
case_index(
	void)
{
	/* The first index past the images. */
	tag_start();
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, TAG_IMAGES);
	tag_expect("an index of the image count", &first, 1U, 0U, 0U);
	check(first.lend_chain == NULL, "an index of the image count", "it holds no image");

	/* An index far past them. */
	kwl_scanout_tag(&server, &game, &second, TAG_SERIAL, UINT32_MAX);
	tag_expect("an index far past the images", &second, 1U, 0U, 0U);
	check(second.lend_chain == NULL, "an index far past the images", "it holds no image");
}

/* A second buffer for an image that has one: the second is released once, the first stays as it was. */
static void
case_image_taken(
	void)
{
	/* The first buffer is held for an image the swapchain has. */
	tag_start();
	chain.state[2] = KWL_GAME_CHAIN;
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, 2U);

	/* The second names the same image. */
	kwl_scanout_tag(&server, &game, &second, TAG_SERIAL, 2U);
	tag_expect("the second buffer of an image", &second, 1U, 0U, 0U);
	check(second.lend_chain == NULL, "the second buffer of an image", "it holds no image");
	tag_expect("the first buffer of the image", &first, 0U, 1U, 1U);
	check(chain.buffers[2] == &first && chain.held[2] == 1U && first.lend_chain == &chain, "the first buffer of the image", "it keeps the image");
}

/* A buffer tagged twice: nothing is released by the second tag; the image coming back releases it once. */
static void
case_tagged_twice(
	void)
{
	/* Tagged, and tagged again, while the swapchain has the image. */
	tag_start();
	chain.state[0] = KWL_GAME_CHAIN;
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, 0U);
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, 0U);
	tag_expect("a buffer tagged twice", &first, 0U, 1U, 1U);
	check(chain.buffers[0] == &first && first.lend_chain == &chain, "a buffer tagged twice", "it keeps the image");

	/* The display gives the image back. */
	tag_image_return(0U);
	tag_expect("its image comes back", &first, 1U, 0U, 0U);

	/* Acquired once more: the buffer is not released again. */
	tag_image_return(0U);
	tag_expect("its image comes back again", &first, 1U, 0U, 0U);
}

/* A buffer a pixel off the image's size: released once. */
static void
case_size(
	void)
{
	/* A pixel narrower. */
	tag_start();
	first.gpu_width = 1919U;
	kwl_scanout_tag(&server, &game, &first, TAG_SERIAL, 0U);
	tag_expect("a buffer a pixel narrower", &first, 1U, 0U, 0U);
	check(chain.buffers[0] == NULL && first.lend_chain == NULL, "a buffer a pixel narrower", "it holds no image");

	/* A pixel higher. */
	second.gpu_height = 1081U;
	kwl_scanout_tag(&server, &game, &second, TAG_SERIAL, 0U);
	tag_expect("a buffer a pixel higher", &second, 1U, 0U, 0U);
	check(chain.buffers[0] == NULL && second.lend_chain == NULL, "a buffer a pixel higher", "it holds no image");
}

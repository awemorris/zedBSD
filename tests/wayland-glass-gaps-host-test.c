/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what shows between a window's glass cards
 * (userland/desktop/wayland/panels.c, glass.c): the blurred scene, never
 * whitened, over dark wallpapers and bright ones, in both appearances.
 *
 * Two cards with a gap between them, as Settings has, are drawn by
 * kwl_panels_draw with the compositor's own shaders over a scene of one grey,
 * and the pixels in the middle of the gap and of a card are read.  In the
 * light appearance the gap is the scene as it is; in the dark one it is no
 * brighter than the scene, and no brighter than dark glass is let be.  Glass
 * of no colour by itself (what Wiseview blurs its ground with) follows the
 * same rule.  The appearance changes back and forth between the drawings, as
 * a user changes it with the window open.
 *
 *   glass-gaps
 *   glass-gaps SCENE BLURRED FRAME DARK PANEL... > PICTURE
 *
 * The second form draws a picture to look at instead: SCENE and BLURRED are
 * the wallpaper sharp and blurred and FRAME an application's frame, all of
 * the test's size, four bytes a pixel, premultiplied; DARK is 0 or 1; a PANEL
 * is x,y,width,height,radius (tests/settings-host-render.c writes a frame and
 * its panels).  PICTURE has four bytes a pixel too.
 *
 * tests/wayland-glass-gaps-host-test.sh builds and runs it.
 */

#define TEST_WIDTH	1180U
#define TEST_HEIGHT	800U

/* The device, the pass, the pipelines and the pictures are the split test's. */
#define main split_main
#include "tests/wayland-glass-split-host-test.c"
#undef main

#include "userland/desktop/wayland/panels.h"

/* The most brightness dark glass has (the panel shader's GLASS_MOST_LUMA), in steps of a byte. */
#define GAP_DARK_MOST	38

/* A pixel in the middle of the gap, and one in the middle of the second card. */
#define GAP_X		254U
#define CARD_X		700U
#define MIDDLE_Y	400U

/* The surface whose panels are drawn, its client, and its panels. */
static struct kwl_client gap_client;
static struct kwl_object gap_surface;
static struct kwl_panels gap_panels;

/* What a drawing shows under the surface, blurred, and the pixels read back. */
static struct test_image gap_blurred;
static struct test_image gap_scene;
static struct test_image gap_frame;
static uint8_t gap_pixels[TEST_WIDTH * TEST_HEIGHT * 4U];

static void gap_open(void);
static void gap_grey(unsigned grey);
static void gap_draw(int plain, int framed);
static void gap_check(unsigned x, int least, int most, const char *what, unsigned grey);
static void gap_case(unsigned grey);
static int gap_picture(int argc, char **argv);
static void gap_read(const char *path, struct test_image *image);

int
main(
	int argc,
	char **argv)
{
	static const unsigned greys[] = { 0U, 10U, 26U, 38U, 60U, 90U, 128U, 200U, 255U };
	unsigned index;
	int error;

	/* The device, and the server whose whole picture is drawn. */
	gap_open();

	/* A picture to look at. */
	if (argc > 1) {
		error = gap_picture(argc, argv);
		return error;
	}

	/* Every grey behind the window. */
	for (index = 0U; index < sizeof(greys) / sizeof(greys[0]); index++)
		gap_case(greys[index]);

	/* What held. */
	printf("glass-gaps host test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	printf("PASS\n");
	return 0;
}

/* Opens the device and makes the surface: two cards of Settings' size, 8 apart. */
static void
gap_open(void)
{
	VkDescriptorPoolSize pool_size;
	VkDescriptorPoolCreateInfo pool;
	VkResult result;

	/* The split test's device and pipelines. */
	open_device();
	open_pass();
	open_pipelines();
	server.glass = 1U;
	server.compose = &compose;
	server.scale120 = KWL_SCALE_ONE;
	server.width = TEST_WIDTH;
	server.height = TEST_HEIGHT;
	server.pixel_width = TEST_WIDTH;
	server.pixel_height = TEST_HEIGHT;
	compose.scissor_now.extent.width = TEST_WIDTH;
	compose.scissor_now.extent.height = TEST_HEIGHT;

	/* Sets for this test's own pictures. */
	pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	pool_size.descriptorCount = 3U;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = 3U;
	pool.poolSizeCount = 1U;
	pool.pPoolSizes = &pool_size;
	result = vkCreateDescriptorPool(vulkan.device, &pool, NULL, &vulkan.sets);
	need(result == VK_SUCCESS, "a descriptor pool");

	/* The scene, the scene blurred (the glass samples it as a window's backdrop) and the frame. */
	image_create(&gap_scene, TEST_WIDTH, TEST_HEIGHT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	image_set(&gap_scene);
	image_create(&gap_blurred, TEST_WIDTH, TEST_HEIGHT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	image_set(&gap_blurred);
	image_create(&gap_frame, TEST_WIDTH, TEST_HEIGHT, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	image_set(&gap_frame);
	compose.backdrop_set = gap_blurred.set;

	/* The surface of a client that knows the appearance, and its two cards. */
	gap_client.server = &server;
	gap_client.theme_bound = 1U;
	gap_surface.client = &gap_client;
	gap_surface.panels = &gap_panels;
	gap_panels.count = 2U;
	gap_panels.current[0].width = 250;
	gap_panels.current[0].height = 800;
	gap_panels.current[0].radius = 16;
	gap_panels.current[1].x = 258;
	gap_panels.current[1].width = 922;
	gap_panels.current[1].height = 800;
	gap_panels.current[1].radius = 16;
}

/* Makes the scene, sharp and blurred, one grey. */
static void
gap_grey(
	unsigned grey)
{
	static uint8_t texels[TEST_WIDTH * TEST_HEIGHT * 4U];
	unsigned index;

	/* Every texel the grey, opaque. */
	for (index = 0U; index < TEST_WIDTH * TEST_HEIGHT; index++) {
		texels[index * 4U] = (uint8_t)grey;
		texels[index * 4U + 1U] = (uint8_t)grey;
		texels[index * 4U + 2U] = (uint8_t)grey;
		texels[index * 4U + 3U] = 255U;
	}

	/* Both pictures of it. */
	image_upload(&gap_scene, TEST_WIDTH, TEST_HEIGHT, texels);
	image_upload(&gap_blurred, TEST_WIDTH, TEST_HEIGHT, texels);
}

/*
 * Draws the scene and the surface's glass over it, or (plain) glass of no
 * colour over the whole output, then (framed) the application's frame, and
 * reads the pixels.
 */
static void
gap_draw(
	int plain,
	int framed)
{
	static const float place[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	struct glass_shape shape;
	VkRenderPassBeginInfo begin;
	VkClearValue clear;
	VkViewport viewport;
	VkBufferImageCopy copy;
	VkDeviceSize start;

	/* A new list, in the pass, over the whole target. */
	kwl_list_reset(&list);
	kwl_compose_bind_forget(&compose);
	compose.clip_scissor_valid = 0U;
	memset(&clear, 0, sizeof(clear));
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	begin.renderPass = compose.pass;
	begin.framebuffer = vulkan.framebuffer;
	begin.renderArea = compose.scissor_now;
	begin.clearValueCount = 1U;
	begin.pClearValues = &clear;
	kwl_list_begin_render_pass(&list, &begin, VK_SUBPASS_CONTENTS_INLINE);
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)TEST_WIDTH;
	viewport.height = (float)TEST_HEIGHT;
	viewport.maxDepth = 1.0f;
	kwl_list_set_viewport(&list, 0U, 1U, &viewport);
	kwl_list_set_scissor(&list, 0U, 1U, &compose.scissor_now);
	start = 0U;
	kwl_list_bind_vertex_buffers(&list, 0U, 1U, &vulkan.corners.buffer, &start);

	/* The scene, sharp. */
	glass_shape_init(&shape, 0.0f, 0.0f, (float)TEST_WIDTH, (float)TEST_HEIGHT);
	shape.mode = MODE_IMAGE;
	shape.opaque = 1.0f;
	shape.set = gap_scene.set;
	glass_shape_draw(&server, &list, &shape);

	/* The glass: of no colour over everything, or the surface's panels and gaps. */
	if (plain) {
		glass_shape_init(&shape, 0.0f, 0.0f, (float)TEST_WIDTH, (float)TEST_HEIGHT);
		shape.mode = MODE_GLASS;
		shape.soft = 1.0f;
		glass_shape_draw(&server, &list, &shape);
	} else {
		kwl_panels_draw(&server, &list, &gap_surface, place, 1.0f, 1U);
	}

	/* The application's frame over its glass. */
	if (framed) {
		glass_shape_init(&shape, 0.0f, 0.0f, (float)TEST_WIDTH, (float)TEST_HEIGHT);
		shape.mode = MODE_IMAGE;
		shape.set = gap_frame.set;
		glass_shape_draw(&server, &list, &shape);
	}

	/* The end of the list. */
	kwl_list_end_render_pass(&list);
	need(list.failed == 0U, "the display list");

	/* The target's pixels, copied out. */
	command_begin();
	kwl_list_replay(&list, vulkan.command);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = TEST_WIDTH;
	copy.imageExtent.height = TEST_HEIGHT;
	copy.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(vulkan.command, vulkan.target.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vulkan.readback.buffer, 1U, &copy);
	command_submit();
	memcpy(gap_pixels, vulkan.readback.bytes, sizeof(gap_pixels));
}

/* Checks that a pixel's green lies between two values, a step of rounding aside. */
static void
gap_check(
	unsigned x,
	int least,
	int most,
	const char *what,
	unsigned grey)
{
	int green;

	/* The pixel on the middle row. */
	checks++;
	green = (int)gap_pixels[((size_t)MIDDLE_Y * TEST_WIDTH + x) * 4U + 1U];
	if (green >= least - 1 && green <= most + 1)
		return;

	failures++;
	printf("FAIL: %s over a scene of %u: %d, not %d to %d\n", what, grey, green, least, most);
}

/* Checks the gap and the cards over a scene of one grey: light, dark, and light again. */
static void
gap_case(
	unsigned grey)
{
	int dark;

	/* What a gap is in the dark appearance: the scene, darkened to what dark glass is at most. */
	dark = (int)grey;
	if (dark > GAP_DARK_MOST)
		dark = GAP_DARK_MOST;
	gap_grey(grey);

	/* The light appearance: the scene alone between the cards (their shadows darken it a little), and light cards. */
	server.dark = 0;
	gap_draw(0, 0);
	gap_check(GAP_X, (int)grey * 3 / 4, (int)grey + 9, "a light window's gap", grey);
	gap_check(CARD_X, 216, 255, "a light window's card", grey);
	gap_draw(1, 0);
	gap_check(GAP_X, (int)grey, (int)grey, "the light appearance's blurred scene", grey);

	/* The dark one, taken with the window open: nothing light, in the gap or on a card. */
	server.dark = 1;
	gap_draw(0, 0);
	gap_check(GAP_X, dark * 3 / 4, dark + 9, "a dark window's gap", grey);
	gap_check(CARD_X, 0, GAP_DARK_MOST + 2, "a dark window's card", grey);
	gap_draw(1, 0);
	gap_check(GAP_X, dark, dark, "the dark appearance's blurred scene", grey);

	/* A client that does not know the appearance stays light in it. */
	gap_client.theme_bound = 0U;
	gap_draw(0, 0);
	gap_check(GAP_X, (int)grey * 3 / 4, (int)grey + 9, "a light client's gap in the dark appearance", grey);
	gap_client.theme_bound = 1U;
}

/* Draws the picture the arguments ask for and writes it to the standard output. */
static int
gap_picture(
	int argc,
	char **argv)
{
	struct kwl_panel *panel;
	size_t written;
	int fields;
	int index;

	/* The scene, blurred and sharp, the frame, and the appearance. */
	need(argc >= 5 && argc <= 5 + (int)KWL_PANELS_MAX, "a picture without its arguments");
	gap_read(argv[1], &gap_scene);
	gap_read(argv[2], &gap_blurred);
	gap_read(argv[3], &gap_frame);
	server.dark = atoi(argv[4]);

	/* The panels. */
	gap_panels.count = 0U;
	for (index = 5; index < argc; index++) {
		panel = &gap_panels.current[gap_panels.count];
		fields = sscanf(argv[index], "%d,%d,%d,%d,%d", &panel->x, &panel->y, &panel->width, &panel->height, &panel->radius);
		need(fields == 5, "a panel");
		gap_panels.count++;
	}

	/* The picture. */
	gap_draw(0, 1);
	written = fwrite(gap_pixels, 1U, sizeof(gap_pixels), stdout);
	need(written == sizeof(gap_pixels), "the picture's file");
	return 0;
}

/* Reads a picture of the test's size into an image. */
static void
gap_read(
	const char *path,
	struct test_image *image)
{
	static uint8_t texels[TEST_WIDTH * TEST_HEIGHT * 4U];
	FILE *file;
	size_t size;

	/* The whole file. */
	file = fopen(path, "rb");
	need(file != NULL, path);
	size = fread(texels, 1U, sizeof(texels), file);
	fclose(file);
	need(size == sizeof(texels), path);
	image_upload(image, TEST_WIDTH, TEST_HEIGHT, texels);
}

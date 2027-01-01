/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a GPU buffer's size after its image is let go
 * (kwl_buffer_size in userland/desktop/wayland/objects.c, kwl_import_adopt
 * and kwl_import_destroy_with in import.c) and of the damage of a commit
 * that replaces such a buffer (kwl_damage_commit in damage.c).
 *
 * When the GPU is lost the compositor lets go of the clients' images but the
 * buffers stay, as the surfaces' current buffers.  It checks that such a
 * buffer reports the size it was imported with, that a buffer never
 * imported reports 0 by 0, that a wl_shm buffer and a buffer with an image
 * keep their own sizes, that a surface showing such a buffer keeps its
 * size, and that a commit replacing it (or only acknowledging a configure,
 * so replacing it with itself), with no compositor, is damaged without
 * reading an image that is not there.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-buffer-size-lost-host-test.c userland/desktop/wayland/objects.c \
 *    userland/desktop/wayland/viewport.c \
 *    userland/desktop/wayland/client-units.c -o <out> -pthread -lm && <out>
 *
 * viewport.c calls floor and ceil.  --unresolved-symbols=ignore-all lets the
 * stubbed symbols go unresolved, so without -lm those calls would jump to
 * address 0; main() checks for that and stops with a message.
 */

#include "userland/desktop/wayland/damage.c"
#include "userland/desktop/wayland/import.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* The libm functions viewport.c needs; weak so that an unlinked one reads as NULL. */
extern double floor(double) __attribute__((weak));
extern double ceil(double) __attribute__((weak));
extern float floorf(float) __attribute__((weak));
extern float ceilf(float) __attribute__((weak));

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void check_size(const struct kwl_object *buffer, uint32_t width, uint32_t height, const char *name);
static struct kwl_object *make_object(enum kwl_kind kind);
static struct kwl_object *make_window(struct kwl_server *server, struct kwl_object *buffer);
static void case_imported_then_let_go(void);
static void case_never_imported(void);
static void case_shm_buffer(void);
static void case_buffer_with_image(void);
static void case_commit_replaces_imageless(void);
static void case_commit_acknowledges_only(void);
static void case_surface_size(void);
static void case_fullscreen_commit(void);

/*
 * Stubs of what the adoption of an image asks of the compositor and of
 * Vulkan; each succeeds.
 */
uint64_t
kwl_compose_generation(
	struct kwl_compose *compose)
{
	(void)compose;
	return 1U;
}

VkResult
vkCreateImageView(
	VkDevice device,
	const VkImageViewCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkImageView *view)
{
	(void)device;
	(void)info;
	(void)allocator;
	*view = (VkImageView)(uintptr_t)0x4000U;
	return VK_SUCCESS;
}

void
vkUpdateDescriptorSets(
	VkDevice device,
	uint32_t write_count,
	const VkWriteDescriptorSet *writes,
	uint32_t copy_count,
	const VkCopyDescriptorSet *copies)
{
	(void)device;
	(void)write_count;
	(void)writes;
	(void)copy_count;
	(void)copies;
}

VkResult
kwl_compose_set_get(
	struct kwl_compose *compose,
	VkDescriptorSet *result)
{
	(void)compose;
	*result = (VkDescriptorSet)(uintptr_t)0x5000U;
	return VK_SUCCESS;
}

VkResult
kwl_compose_linear_set(
	struct kwl_compose *compose,
	struct kwl_import *import)
{
	(void)compose;
	import->linear_set = (VkDescriptorSet)(uintptr_t)0x6000U;
	return VK_SUCCESS;
}

VkResult
kwl_compose_opaque_prepare(
	struct kwl_import *import,
	VkFormat format,
	VkSampler sampler)
{
	(void)import;
	(void)format;
	(void)sampler;
	return VK_SUCCESS;
}

/* The presses' log is not under test: the option alone decides a frame's line. */
int
kwl_log_frames(
	struct kwl_server *server)
{
	return server->log_frames != 0U;
}

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The build must have linked libm (see the top of this file). */
	void *volatile math[4] = { (void *)floor, (void *)ceil, (void *)floorf, (void *)ceilf };
	if (!math[0] || !math[1] || !math[2] || !math[3]) {
		fprintf(stderr, "wayland-buffer-size-lost-host-test: libm is not linked; build with -lm\n");
		return 2;
	}

	/* The buffer's size in each of its states. */
	case_imported_then_let_go();
	case_never_imported();
	case_shm_buffer();
	case_buffer_with_image();

	/* The commits and the surface that follow a GPU buffer that lost its image. */
	case_commit_replaces_imageless();
	case_commit_acknowledges_only();
	case_surface_size();
	case_fullscreen_commit();

	/* The result. */
	printf("wayland-buffer-size-lost-host-test: %u checks, %u failures\n", checks, failures);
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
 * Checks the size a buffer reports.
 */
static void
check_size(
	const struct kwl_object *buffer,
	uint32_t width,
	uint32_t height,
	const char *name)
{
	uint32_t got_width;
	uint32_t got_height;

	/* The size, as a poisoned pair would show a call that left it alone. */
	got_width = 0xdeadU;
	got_height = 0xbeefU;
	kwl_buffer_size(buffer, &got_width, &got_height);
	check(got_width == width && got_height == height, name);
}

/*
 * Makes an object of a kind with its own empty record.
 */
static struct kwl_object *
make_object(
	enum kwl_kind kind)
{
	struct kwl_object *object;

	/* Zeroed, as the compositor makes its objects. */
	object = calloc(1U, sizeof(*object));
	if (object == NULL)
		exit(2);
	object->kind = kind;

	/* Succeeded: the object. */
	return object;
}

/*
 * Makes a mapped toplevel's surface that shows a buffer, on a server that
 * has no compositor (the GPU is let go).
 */
static struct kwl_object *
make_window(
	struct kwl_server *server,
	struct kwl_object *buffer)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *role;
	struct kwl_object *top;

	/* The client of the server, and a toplevel's surface with its role. */
	client = calloc(1U, sizeof(*client));
	if (client == NULL)
		exit(2);
	client->server = server;
	surface = make_object(KWL_SURFACE);
	role = make_object(KWL_XDG_SURFACE);
	top = make_object(KWL_TOPLEVEL);
	surface->client = client;
	surface->role = role;
	role->top = top;

	/* Mapped, at a place, showing the buffer. */
	surface->mapped = 1U;
	surface->x = 40;
	surface->y = 30;
	surface->current = buffer;
	buffer->client = client;

	/* Succeeded: the window. */
	return surface;
}

/*
 * A buffer imported at 800 by 600 whose image was then let go reports 800
 * by 600 still.
 */
static void
case_imported_then_let_go(void)
{
	struct kwl_server *server;
	struct kwl_client *client;
	struct kwl_object *buffer;
	VkResult status;

	/* A compositor with a device, and a GPU buffer of a client of it. */
	server = calloc(1U, sizeof(*server));
	if (server == NULL)
		exit(2);
	server->compose = calloc(1U, sizeof(*server->compose));
	client = calloc(1U, sizeof(*client));
	if (server->compose == NULL || client == NULL)
		exit(2);
	server->compose->device = (VkDevice)(uintptr_t)0x1000U;
	client->server = server;
	buffer = make_object(KWL_BUFFER);
	buffer->client = client;

	/* Before its image it is 0 by 0. */
	check_size(buffer, 0U, 0U, "imported: no size before its image");

	/* Adopted, it has its image and its size. */
	status = kwl_import_adopt(buffer, (VkImage)(uintptr_t)0x7000U, (VkDeviceMemory)(uintptr_t)0x7100U, 800U, 600U, VK_FORMAT_B8G8R8A8_UNORM);
	check(status == VK_SUCCESS && buffer->import != NULL, "imported: the image adopted");
	check_size(buffer, 800U, 600U, "imported: the image's size");

	/* The image goes with the GPU (no compositor to hand it to), and the buffer keeps its size. */
	kwl_import_destroy_with(NULL, buffer);
	check(buffer->import == NULL, "imported: the image is gone");
	check_size(buffer, 800U, 600U, "imported: 800x600 after the image is let go");
}

/*
 * A GPU buffer that was never imported is 0 by 0.
 */
static void
case_never_imported(void)
{
	struct kwl_object *buffer;

	/* No image, no size. */
	buffer = make_object(KWL_BUFFER);
	check_size(buffer, 0U, 0U, "never imported: 0x0");
}

/*
 * A wl_shm buffer's size is its pool's, whatever else is set.
 */
static void
case_shm_buffer(void)
{
	struct kwl_object *buffer;
	struct kwl_shm_buffer shm;

	/* A wl_shm buffer of 320 by 200. */
	memset(&shm, 0, sizeof(shm));
	shm.width = 320U;
	shm.height = 200U;
	buffer = make_object(KWL_BUFFER);
	buffer->shm = &shm;
	check_size(buffer, 320U, 200U, "shm: the pool's size");

	/* A GPU size does not shadow it. */
	buffer->gpu_width = 800U;
	buffer->gpu_height = 600U;
	check_size(buffer, 320U, 200U, "shm: the pool's size, not the GPU size");
}

/*
 * A buffer with an image reports the image's size, whatever size it kept.
 */
static void
case_buffer_with_image(void)
{
	struct kwl_object *buffer;
	struct kwl_import import;

	/* An image of 640 by 480, and a kept size that differs. */
	memset(&import, 0, sizeof(import));
	import.width = 640U;
	import.height = 480U;
	buffer = make_object(KWL_BUFFER);
	buffer->import = &import;
	buffer->gpu_width = 800U;
	buffer->gpu_height = 600U;
	check_size(buffer, 640U, 480U, "image: the image's size");
}

/*
 * A commit that replaces a window's imageless GPU buffer with a wl_shm
 * buffer of another size damages the whole output, without a compositor.
 */
static void
case_commit_replaces_imageless(void)
{
	struct kwl_server *server;
	struct kwl_object *previous;
	struct kwl_object *current;
	struct kwl_object *surface;
	struct kwl_shm_buffer shm;

	/* A window that showed an 800 by 600 GPU buffer which lost its image. */
	server = calloc(1U, sizeof(*server));
	if (server == NULL)
		exit(2);
	previous = make_object(KWL_BUFFER);
	previous->gpu_width = 800U;
	previous->gpu_height = 600U;
	surface = make_window(server, previous);

	/* Its client's next buffer is a wl_shm one of 1000 by 700, adopted by the commit. */
	memset(&shm, 0, sizeof(shm));
	shm.width = 1000U;
	shm.height = 700U;
	current = make_object(KWL_BUFFER);
	current->shm = &shm;
	surface->current = current;

	/* The damage of the commit: another size, so the whole output. */
	kwl_damage_commit(server, surface, previous);
	check(server->dirty == 1U, "replace: the whole output is damaged");
}

/*
 * A commit that only acknowledges a configure (the surface's buffer is the
 * one it showed) damages the window's rectangle.
 */
static void
case_commit_acknowledges_only(void)
{
	struct kwl_server *server;
	struct kwl_object *buffer;
	struct kwl_object *surface;

	/* A window that shows an 800 by 600 GPU buffer which lost its image. */
	server = calloc(1U, sizeof(*server));
	if (server == NULL)
		exit(2);
	buffer = make_object(KWL_BUFFER);
	buffer->gpu_width = 800U;
	buffer->gpu_height = 600U;
	surface = make_window(server, buffer);

	/* Committed again with no new buffer: previous and current are the same. */
	kwl_damage_commit(server, surface, buffer);
	check(server->dirty == 0U, "acknowledge: not the whole output");
	check(server->damaged == 1U && server->damage_count == 1U, "acknowledge: one rectangle damaged");
	check(server->damage[0][0] == 40 && server->damage[0][1] == 30, "acknowledge: the window's corner");
	check(server->damage[0][2] == 840 && server->damage[0][3] == 630, "acknowledge: the window's size");
}

/*
 * A surface that shows such a buffer keeps its size (so do its place and
 * what is found by it).
 */
static void
case_surface_size(void)
{
	struct kwl_server *server;
	struct kwl_object *buffer;
	struct kwl_object *surface;
	uint32_t width;
	uint32_t height;

	/* A surface of scale 1 with no viewport, showing an imageless 800 by 600 buffer. */
	server = calloc(1U, sizeof(*server));
	if (server == NULL)
		exit(2);
	buffer = make_object(KWL_BUFFER);
	buffer->gpu_width = 800U;
	buffer->gpu_height = 600U;
	surface = make_window(server, buffer);
	width = 0U;
	height = 0U;
	kwl_surface_size(surface, &width, &height);
	check(width == 800U && height == 600U, "surface: 800x600");

	/* At scale 2 it is a quarter of the area. */
	surface->buffer_scale = 2U;
	kwl_surface_size(surface, &width, &height);
	check(width == 400U && height == 300U, "surface: 400x300 at scale 2");
}

/*
 * A fullscreen window's commit that names damage and keeps its size is
 * narrowed to the damage, through the same sizes.
 */
static void
case_fullscreen_commit(void)
{
	struct kwl_server *server;
	struct kwl_object *previous;
	struct kwl_object *current;
	struct kwl_object *surface;

	/* A fullscreen window whose imageless 800 by 600 buffer is replaced by another of its size. */
	server = calloc(1U, sizeof(*server));
	if (server == NULL)
		exit(2);
	previous = make_object(KWL_BUFFER);
	previous->gpu_width = 800U;
	previous->gpu_height = 600U;
	current = make_object(KWL_BUFFER);
	current->gpu_width = 800U;
	current->gpu_height = 600U;
	surface = make_window(server, previous);
	surface->current = current;
	surface->fullscreen = 1U;
	surface->committed_damaged = 1U;
	surface->committed_damage[0] = 10;
	surface->committed_damage[1] = 20;
	surface->committed_damage[2] = 110;
	surface->committed_damage[3] = 120;

	/* The damage is the part the client named, at the window's place. */
	kwl_damage_commit(server, surface, previous);
	check(server->dirty == 0U, "fullscreen: not the whole output");
	check(server->damaged == 1U && server->damage_count == 1U, "fullscreen: one rectangle damaged");
	check(server->damage[0][0] == 50 && server->damage[0][1] == 50, "fullscreen: the damage's corner");
	check(server->damage[0][2] == 150 && server->damage[0][3] == 150, "fullscreen: the damage's size");
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * wl_shm, the secondary path for client images, and the compositor's own
 * cursor image.
 *
 * A pool is the client's shared memory file, mapped read-only at creation and
 * again at resize.  A surface showing a wl_shm buffer has a linear,
 * host-visible Vulkan image of the buffer's size that window mode samples;
 * after a commit the rows the client damaged are copied into it with the CPU,
 * once no drawing given still copies that image's staging (a drawing's
 * completion wakes the event loop to try again), and the buffer is then
 * released at once: the client can draw its next frame without waiting for
 * the GPU.  An image made anew (a new size) waits for nothing in flight, as
 * it uses the queue.  The GPU path (kl_gpu_buffer_v1) is not touched by any
 * of this.
 *
 * A file that does not hold the rows to show is that client's error: the
 * size is looked at before each copy, and a fault of the mapping while the
 * rows are copied is answered (kwl_shm_guard_open) so that the copy ends and
 * reports it.
 *
 * A new image there is no memory for is not the client's fault: the buffer
 * stays with the compositor and the image is tried again later, at waits
 * that double up to a second.
 */

#include "compose.h"
#include "extras.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__linux__)
#include <linux/magic.h>
#include <sys/vfs.h>
#endif

/* The compositor's arrow: its size and hotspot. */
#define ARROW_WIDTH	12U
#define ARROW_HEIGHT	19U

/* The widest buffer a surface shows when the device gives no bound of its images, or a wider one. */
#define SHM_WIDTH_MOST		65536U

#if !defined(__linux__)
/* The names tried for the stand-in object, when earlier ones are taken. */
#define SHM_NAME_TRIES		16
#endif

/* The waits between tries of an image there is no memory for: the first, doubled up to the longest (ms). */
#define SHM_RETRY_FIRST_MS	100U
#define SHM_RETRY_MOST_MS	1000U

/*
 * The timer that brings the pass for the earliest wl_shm image that waits
 * for memory: kwl_shm_upload arms it for that try and disarms it while none
 * waits.  It only wakes the event loop; the main thread is its only user.
 */
static struct kwl_timer shm_retry_timer;

/*
 * The stand-in pages a fault of a pool's mapping is answered with: a shared
 * object of zeros as long as the widest row and two pages, made at the start
 * and held for the run.  -1 when there is none, and then no fault is
 * answered.  A shared object, so that putting it in place takes no memory from
 * the system.
 */
static int shm_spare_fd = -1;

/* The bytes of the stand-in object, a whole number of pages. */
static size_t shm_spare_size;

/* The size of a page, set with the stand-in object. */
static size_t shm_page_size;

/*
 * The widest wl_shm buffer a surface shows, set once at the start from the
 * device's largest image.  0 until then: nothing bounds it, and nothing is
 * copied without a device either.
 */
static uint32_t shm_width_most;

/* The thread that copies (the main thread), recorded once at the start. */
static pthread_t shm_guard_thread;

/* The actions the faults had before, which take what the handler does not answer. */
static struct sigaction shm_previous_bus;
static struct sigaction shm_previous_segv;

/*
 * The one range the fault handler answers for: the pages of the row being
 * copied.  Armed for each row and disarmed after the last, on the copying
 * thread, so one record is enough and no lock is needed.  faulted is set by
 * the handler, which answers one fault in a copy.
 */
static volatile uintptr_t shm_guard_start;
static volatile size_t shm_guard_length;
static volatile sig_atomic_t shm_guard_armed;
static volatile sig_atomic_t shm_guard_faulted;

static int pool_create(struct kwl_object *shm, const unsigned char *bytes, size_t size);
static int pool_file_check(int descriptor);
static int pool_copy_rows(const struct kwl_shm_buffer *shm, int32_t first, int32_t last, unsigned char *target, size_t row_pitch);
static int pool_buffer(struct kwl_object *pool, const unsigned char *bytes, size_t size);
static int pool_resize(struct kwl_object *pool, const unsigned char *bytes, size_t size);
static int surface_upload(struct kwl_server *server, struct kwl_object *surface);
static void shm_wait_memory(struct kwl_server *server, struct kwl_object *surface, VkResult result);
static void shm_image_drop(struct kwl_server *server, struct kwl_object *surface);
static VkResult image_create(struct kwl_compose *compose, uint32_t width, uint32_t height, VkSampler sampler, struct kwl_import *import);
static VkResult image_layout(struct kwl_compose *compose, VkImage image, VkImageLayout old_layout);
static VkResult image_layout_record(VkCommandBuffer command, VkImage image, VkImageLayout old_layout);
static void image_copy_record(VkCommandBuffer command, const struct kwl_list_copy *copy);
static void image_release(struct kwl_compose *compose, struct kwl_import *import);
static void image_unlink(struct kwl_compose *compose, struct kwl_import *import);
static int shm_spare_object(size_t size);
static void shm_guard_fault(int number, siginfo_t *information, void *context);
static void shm_guard_begin(void);
static int shm_guard_row(const unsigned char *source, size_t row);
static int shm_guard_end(void);
static uint32_t word(const unsigned char *bytes, size_t offset);
static uint32_t kwl_row_sum(const unsigned char *row, uint32_t width);

/*
 * Tells a new wl_shm binding the two formats it may use.
 */
int
kwl_shm_bind(
	struct kwl_object *shm)
{
	uint32_t format;
	int error;

	/* ARGB8888, then XRGB8888. */
	format = KWL_SHM_ARGB8888;
	error = kwl_emit(shm->client, shm->id, 0, &format, sizeof(format));
	if (error != 0)
		return error;
	format = KWL_SHM_XRGB8888;
	error = kwl_emit(shm->client, shm->id, 0, &format, sizeof(format));
	return error;
}

/*
 * Handles the requests of wl_shm (create_pool) and wl_shm_pool
 * (create_buffer, destroy, resize).
 */
int
kwl_shm_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	int error;

	/* wl_shm has one request. */
	if (object->kind == KWL_SHM) {
		if (opcode != 0U)
			return EPROTO;
		error = pool_create(object, bytes, size);
		return error;
	}

	/* A pool's three requests. */
	switch (opcode) {
	case 0:
		error = pool_buffer(object, bytes, size);
		break;
	case 1:
		/* The pool's memory stays for the buffers made from it. */
		if (size != 0)
			return EPROTO;
		kwl_object_destroy(object);
		error = 0;
		break;
	case 2:
		error = pool_resize(object, bytes, size);
		break;
	default:
		error = EPROTO;
		break;
	}

	/* Succeeded, or the protocol error. */
	return error;
}

/*
 * Drops a reference to a pool's memory; the last one unmaps it and closes its
 * file.
 */
void
kwl_pool_put(
	struct kwl_pool *pool)
{
	/* Other holders keep the mapping. */
	if (pool == NULL)
		return;
	pool->references--;
	if (pool->references != 0)
		return;

	/* The mapping and the fd go with the last. */
	(void)munmap(pool->map, pool->size);
	close(pool->fd);
	free(pool);
}

/*
 * Copies the damaged rows of every surface's new wl_shm image into the
 * image window mode samples, and releases the buffers.  A surface's copy
 * waits while a drawing given still copies its image's staging (or, for
 * an image to be made anew, while anything is in flight); a drawing's
 * completion brings the next try.  An image there was no memory for is
 * brought back by the retry timer.
 */
int
kwl_shm_upload(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	uint64_t mark;
	uint64_t now;
	uint64_t earliest;
	int error;

	/* Without window mode nothing is copied. */
	if (server->compose == NULL)
		return 0;

	/* The copies and the images made for them are the main thread's work outside a walk (KWL PERF pass, ws213-p004). */
	mark = kwl_cycles();

	/* The earliest try of an image that waits for memory, none yet. */
	now = kwl_milliseconds();
	earliest = UINT64_MAX;

	/* Each surface whose committed wl_shm image has not been copied. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE || surface->dead || !surface->shm_upload)
				continue;

			/* A surface that cannot be copied is the client's protocol error. */
			error = surface_upload(server, surface);
			if (error != 0) {
				(void)kwl_error(client, surface->id, "wl_shm image could not be copied");
				surface->shm_upload = 0;
				surface->shm_retries = 0U;

				/* The client is ending: its other surfaces are not copied. */
				break;
			}

			/* A try still to come; one whose time has passed waits for a drawing's completion. */
			if (surface->shm_upload &&
			    surface->shm_retries != 0U &&
			    surface->shm_retry_ms > now &&
			    surface->shm_retry_ms < earliest)
				earliest = surface->shm_retry_ms;
		}
	}

	/* The pass at that try, or none while nothing waits for memory. */
	kwl_timer_wake_at(server, &shm_retry_timer, "shm-retry", earliest);

	/* The time of the copies. */
	kwl_perf_vk_outside(server, kwl_cycles() - mark);

	/* Succeeded. */
	return 0;
}

/*
 * Prepares the copying of clients' pools: the widest row a surface shows
 * (width_most, the device's largest image; 0 or more than SHM_WIDTH_MOST is
 * taken as that), stand-in pages for a row a pool's mapping can no longer
 * give, and the handler that puts them in place while a row is copied.  The
 * main thread calls it once, at the start, before any client can connect.
 * Without the stand-in pages the faults keep their former actions, and one
 * line says so.
 */
void
kwl_shm_guard_open(
	uint32_t width_most)
{
	struct sigaction action;
	sigset_t faults;
	size_t size;
	long page;
	int descriptor;
	int status;

	/* The widest buffer shown. */
	if (width_most == 0U || width_most > SHM_WIDTH_MOST)
		width_most = SHM_WIDTH_MOST;

	/* surface_upload refuses a wider one. */
	shm_width_most = width_most;

	/* The size of a page. */
	page = sysconf(_SC_PAGESIZE);
	if (page <= 0) {
		printf("KWL SHM_GUARD unavailable errno=%d\n", errno);
		return;
	}

	/* One row of the widest buffer, on the pages it lies across. */
	size = ((size_t)width_most * 4U + 3U * (size_t)page - 1U) & ~((size_t)page - 1U);

	/* The pages that stand in. */
	descriptor = shm_spare_object(size);
	if (descriptor < 0) {
		printf("KWL SHM_GUARD unavailable errno=%d\n", errno);
		return;
	}
	shm_page_size = (size_t)page;
	shm_spare_size = size;
	shm_guard_thread = pthread_self();

	/* The one handler of both faults; one of the file's end is SIGBUS, a lack of memory may be SIGSEGV. */
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = shm_guard_fault;
	action.sa_flags = SA_SIGINFO;
	(void)sigemptyset(&action.sa_mask);
	status = sigaction(SIGBUS, &action, &shm_previous_bus);
	if (status != 0) {
		printf("KWL SHM_GUARD unavailable errno=%d\n", errno);
		close(descriptor);
		return;
	}
	status = sigaction(SIGSEGV, &action, &shm_previous_segv);
	if (status != 0) {
		printf("KWL SHM_GUARD unavailable errno=%d\n", errno);
		(void)sigaction(SIGBUS, &shm_previous_bus, NULL);
		close(descriptor);
		return;
	}

	/* An ignored fault would take the same instruction for ever: what is put back is the default. */
	if ((shm_previous_bus.sa_flags & SA_SIGINFO) == 0 && shm_previous_bus.sa_handler == SIG_IGN)
		shm_previous_bus.sa_handler = SIG_DFL;

	/* The same for the other fault. */
	if ((shm_previous_segv.sa_flags & SA_SIGINFO) == 0 && shm_previous_segv.sa_handler == SIG_IGN)
		shm_previous_segv.sa_handler = SIG_DFL;

	/* A blocked fault is not taken by a handler. */
	(void)sigemptyset(&faults);
	(void)sigaddset(&faults, SIGBUS);
	(void)sigaddset(&faults, SIGSEGV);
	(void)pthread_sigmask(SIG_UNBLOCK, &faults, NULL);

	/* The copies are guarded from now on. */
	shm_spare_fd = descriptor;
}

/*
 * Releases a surface's wl_shm image: now when nothing given before may
 * still use it, otherwise after that, with no wait.  No frame takes its
 * staging from now on, and a wait for memory for a new one ends (the
 * surface goes, or the GPU was lost).
 */
void
kwl_shm_image_destroy(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	/* Nothing waits for memory for it any more. */
	surface->shm_retries = 0U;

	/* The image it has, if any. */
	shm_image_drop(server, surface);
}

/*
 * Makes the compositor's arrow cursor at the output's scale (kwl_arrow_make):
 * the cursor shapes are made at the same scale (cursor.c).  Returns 0, or
 * the errno value of the image.
 */
int
kwl_arrow_create(
	struct kwl_server *server)
{
	unsigned scale;
	int error;

	/* The scale the cursor's images are drawn at. */
	scale = server->scale120;
	if (scale == 0U)
		scale = KWL_SCALE_ONE;
	server->cursor_scale120 = scale;

	/* Succeeded or not: the arrow at it. */
	error = kwl_arrow_make(server, scale, &server->arrow);
	return error;
}

/*
 * Makes the compositor's arrow cursor at a scale into *made: white with a
 * black edge, its tip the hotspot at (0, 0), each pixel taking the logical
 * unit its middle lies in (so the arrow keeps its square steps).  Returns
 * 0, ENOMEM or EIO (*made untouched).
 */
int
kwl_arrow_make(
	struct kwl_server *server,
	unsigned scale120,
	struct kwl_import **made)
{
	struct kwl_import *arrow;
	uint32_t *pixels;
	uint32_t *row;
	uint32_t width;
	uint32_t height;
	uint32_t y;
	int error;
	VkResult result;

	/* The arrow's size at the scale (the size is told even when no pixels fit). */
	width = 0U;
	height = 0U;
	(void)kwl_arrow_pixels(scale120, NULL, 0U, &width, &height);

	/* The pixels, made in memory before any image exists. */
	pixels = malloc((size_t)width * (size_t)height * sizeof(*pixels));
	if (pixels == NULL)
		return ENOMEM;
	error = kwl_arrow_pixels(scale120, pixels, width * height, &width, &height);
	if (error != 0) {
		free(pixels);
		return EIO;
	}

	/* A linear, host-visible image the CPU writes once. */
	arrow = calloc(1, sizeof(*arrow));
	if (arrow == NULL) {
		free(pixels);
		return ENOMEM;
	}
	result = image_create(server->compose, width, height, server->compose->sampler, arrow);
	if (result != VK_SUCCESS) {
		kwl_host_image_release(server->compose, arrow);
		free(arrow);
		free(pixels);
		return EIO;
	}

	/* Writes the pixels row by row into the image, whose rows may be padded. */
	for (y = 0; y < height; y++) {
		row = (uint32_t *)((unsigned char *)arrow->map + y * arrow->row_pitch);
		memcpy(row, pixels + (size_t)y * (size_t)width, (size_t)width * sizeof(*pixels));
	}
	free(pixels);

	/* Succeeded: drawn with alpha (the other cursor shapes are made when first asked for, cursor.c). */
	arrow->draw = KWL_DRAW_ALPHA;
	*made = arrow;
	return 0;
}

/*
 * Makes the arrow's pixels (0xAARRGGBB, premultiplied, rows packed) at a
 * scale: the values are 0xff000000 for the edge, 0xffffffff inside and 0
 * outside.  scale120 is in 120ths (KWL_SCALE_ONE is 100 %).
 *
 * *width and *height are always set to the arrow's size at the scale.
 * Returns 0, or ENOBUFS when capacity (in pixels) is smaller than
 * width * height, in which case no pixel is written.  pixels may be NULL
 * when capacity is 0.
 */
int
kwl_arrow_pixels(
	unsigned scale120,
	uint32_t *pixels,
	uint32_t capacity,
	uint32_t *width,
	uint32_t *height)
{
	static const char *const shape[ARROW_HEIGHT] = {
		"X           ",
		"XX          ",
		"X.X         ",
		"X..X        ",
		"X...X       ",
		"X....X      ",
		"X.....X     ",
		"X......X    ",
		"X.......X   ",
		"X........X  ",
		"X.........X ",
		"X......XXXXX",
		"X...X..X    ",
		"X..XX..X    ",
		"X.X  X..X   ",
		"XX   X..X   ",
		"X     X..X  ",
		"      X..X  ",
		"       XX   "
	};
	uint32_t arrow_width;
	uint32_t arrow_height;
	uint32_t x;
	uint32_t y;
	uint32_t unit_x;
	uint32_t unit_y;
	char drawn;

	/* The arrow's pixels at the scale. */
	arrow_width = (uint32_t)kwl_scale_snap((int32_t)ARROW_WIDTH, scale120);
	arrow_height = (uint32_t)kwl_scale_snap((int32_t)ARROW_HEIGHT, scale120);
	*width = arrow_width;
	*height = arrow_height;

	/* Too small a buffer gets nothing written. */
	if ((uint64_t)arrow_width * (uint64_t)arrow_height > (uint64_t)capacity)
		return ENOBUFS;

	/* Black edge, white inside, transparent elsewhere (B, G, R, A in memory), each pixel from its unit. */
	for (y = 0; y < arrow_height; y++) {
		unit_y = ((2U * y + 1U) * ARROW_HEIGHT) / (2U * arrow_height);
		for (x = 0; x < arrow_width; x++) {
			unit_x = ((2U * x + 1U) * ARROW_WIDTH) / (2U * arrow_width);
			drawn = shape[unit_y][unit_x];
			if (drawn == 'X')
				pixels[y * arrow_width + x] = 0xff000000U;
			else if (drawn == '.')
				pixels[y * arrow_width + x] = 0xffffffffU;
			else
				pixels[y * arrow_width + x] = 0x00000000U;
		}
	}

	/* Succeeded: the arrow is in pixels. */
	return 0;
}

/*
 * Releases the arrow cursor.
 */
void
kwl_arrow_destroy(
	struct kwl_server *server)
{
	/* No arrow was made. */
	if (server->arrow == NULL || server->compose == NULL)
		return;

	/* The shapes' images first (cursor.c). */
	kwl_cursor_images_destroy(server);

	/* Its Vulkan objects, then the record. */
	kwl_host_image_release(server->compose, server->arrow);
	free(server->arrow);
	server->arrow = NULL;
}

/*
 * Creates a host-written image for the compositor's own drawing (the glass look),
 * sampled with the given sampler.
 */
VkResult
kwl_host_image_create(
	struct kwl_compose *compose,
	uint32_t width,
	uint32_t height,
	VkSampler sampler,
	struct kwl_import *import)
{
	VkResult result;

	/* The same image as a wl_shm copy's. */
	result = image_create(compose, width, height, sampler, import);
	return result;
}

/*
 * Lets go of a host image (kwl_host_image_create, a wl_shm copy, the
 * arrow): no frame takes its staging from now on, and its objects go now
 * when nothing given before may still use them, otherwise once that has
 * completed, with no wait (kwl_compose_bury).  The record is cleared and
 * may be used again or freed at once.
 */
void
kwl_host_image_release(
	struct kwl_compose *compose,
	struct kwl_import *import)
{
	/* Out of the list the next frames copy from, then let go. */
	image_unlink(compose, import);
	kwl_compose_bury(compose, import, image_release);
}

/*
 * Moves a host image's record to another place (an image made aside before
 * it takes the place of one released, WS217): the list the frames copy from
 * follows it, and the old place is left empty.  The destination holds no
 * image.
 */
void
kwl_host_image_move(
	struct kwl_compose *compose,
	struct kwl_import *from,
	struct kwl_import *to)
{
	struct kwl_import **position;

	/* The list's link to the record points to its new place. */
	for (position = &compose->host_images; *position != NULL; position = &(*position)->host_next) {
		/* The link to this exact record. */
		if (*position == from) {
			*position = to;
			break;
		}
	}

	/* The record itself, with its own link onward; the old place holds nothing. */
	*to = *from;
	memset(from, 0, sizeof(*from));
}

/*
 * Marks a host image's staging as written, so the next frame copies it into the sampled image.
 */
void
kwl_host_image_written(
	struct kwl_import *import)
{
	/* Every row. */
	kwl_host_image_written_rows(import, 0U, import->height);
}

/*
 * Marks rows first to last (excluded) of a host image's staging as
 * written, so the next frame copies them into the sampled image.
 */
void
kwl_host_image_written_rows(
	struct kwl_import *import,
	uint32_t first,
	uint32_t last)
{
	/* The rows within the image; none is nothing to copy. */
	if (last > import->height)
		last = import->height;
	if (first >= last)
		return;

	/* Joined with the rows written before and not yet taken. */
	if (import->dirty_first >= import->dirty_last) {
		import->dirty_first = first;
		import->dirty_last = last;
	} else {
		if (first < import->dirty_first)
			import->dirty_first = first;
		if (last > import->dirty_last)
			import->dirty_last = last;
	}

	/* The next kwl_host_images_take gives this image to its frame and clears the mark; copies elsewhere see a new version. */
	import->written = 1U;
	import->version++;
}

/*
 * Gives every written host image to the list a drawing has just written,
 * whose frame copies its staging into its sampled image first; the
 * images' marks are cleared (ws213-p003, p001 4.4).  A log_frame other than
 * 0 (the number of the frame the copies belong to, with --log-frames) has
 * each copy told with the bytes it moves (KWL COPY).
 */
void
kwl_host_images_take(
	struct kwl_compose *compose,
	struct kwl_list *list,
	uint64_t log_frame)
{
	struct kwl_list_copy copy;
	struct kwl_import *import;

	/* Each written image, once, in the order of the list of host images. */
	for (import = compose->host_images; import != NULL; import = import->host_next) {
		/* An unchanged staging has nothing new to copy. */
		if (!import->written)
			continue;

		/* The frame copies the rows written since the last take; a later write marks it for the next frame. */
		copy.staging = import->staging;
		copy.image = import->image;
		copy.width = import->width;
		copy.first = import->dirty_first;
		copy.last = import->dirty_last;
		kwl_list_add_copy(list, &copy);
		import->written = 0U;

		/* What the copy moves, told with --log-frames: its rows and the bytes of them (4 a pixel). */
		if (log_frame != 0U)
			printf("KWL COPY frame=%llu image=%ux%u rows=%u..%u bytes=%llu\n", (unsigned long long)log_frame, import->width, import->height, copy.first, copy.last, copy.first < copy.last ? (unsigned long long)(copy.last - copy.first) * (unsigned long long)import->width * 4ULL : 0ULL);

		/* The drawing being written copies the staging: it is not written again until that drawing has completed. */
		import->copy_drawing = compose->drawings_given + compose->drawing_open;
		import->dirty_first = 0U;
		import->dirty_last = 0U;
	}
}

/*
 * Records the copies of the host images a list took into their sampled
 * images, for a command buffer that runs before the frame's; returns how
 * many.
 */
unsigned
kwl_host_images_record(
	const struct kwl_list *list,
	VkCommandBuffer command)
{
	unsigned index;

	/* Each image the list took, in its order. */
	for (index = 0U; index < list->copy_count; index++)
		image_copy_record(command, &list->copies[index]);

	/* The number of copies recorded. */
	return list->copy_count;
}

/*
 * Starts recording the start's host images' layout moves into one command
 * buffer (ws035-p131), submitted by kwl_host_image_batch_end.
 */
void
kwl_host_image_batch_begin(
	struct kwl_compose *compose)
{
	/* The next images' moves wait in setup_command. */
	compose->setup_batching = 1;
}

/*
 * Submits the layout moves recorded since kwl_host_image_batch_begin and
 * waits for them once, before the first frame samples those images.
 * While the render thread runs (an output turning), the moves went into
 * the task being recorded instead, which is given to it now and not
 * waited for: the frames given after it come after it in the queue.
 */
VkResult
kwl_host_image_batch_end(
	struct kwl_compose *compose)
{
	VkSubmitInfo submit;
	VkCommandBuffer command;
	VkResult result;

	/* Later images are moved one by one again. */
	compose->setup_batching = 0;

	/* The render thread submits the moves. */
	if (compose->render_started) {
		kwl_compose_task_flush(compose);
		return VK_SUCCESS;
	}

	/* The start's command buffer, made by its first image. */
	command = compose->setup_command;
	compose->setup_command = VK_NULL_HANDLE;
	if (command == VK_NULL_HANDLE)
		return VK_SUCCESS;

	/* The recorded moves, submitted together. */
	result = vkEndCommandBuffer(command);
	if (result == VK_SUCCESS) {
		memset(&submit, 0, sizeof(submit));
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.commandBufferCount = 1U;
		submit.pCommandBuffers = &command;
		kwl_queue_lock(compose);
		result = vkQueueSubmit(compose->queue, 1U, &submit, VK_NULL_HANDLE);

		/* One wait for all of them, before the first frame (under the queue's lock: the start, before the render and cursor threads). */
		if (result == VK_SUCCESS)
			result = vkQueueWaitIdle(compose->queue);
		kwl_queue_unlock(compose);
	}

	/* The command buffer is not kept. */
	vkFreeCommandBuffers(compose->device, compose->pool, 1U, &command);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: every image of the start is in the general layout. */
	return VK_SUCCESS;
}

/* Maps a client's fd as a new pool (wl_shm.create_pool). */
static int
pool_create(
	struct kwl_object *shm,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_object *object;
	struct kwl_pool *pool;
	uint32_t id;
	int32_t length;
	int descriptor;
	int error;

	/* new_id and size on the wire; the fd travels beside them. */
	if (size != 8U)
		return EPROTO;
	id = word(bytes, 0);
	length = (int32_t)word(bytes, 4);
	if (length <= 0)
		return EPROTO;
	descriptor = kwl_take_fd(shm->client);
	if (descriptor < 0)
		return EAGAIN;

	/* Only a regular file that may be read is taken. */
	error = pool_file_check(descriptor);
	if (error != 0) {
		close(descriptor);
		return error;
	}

	/* The memory. */
	pool = calloc(1, sizeof(*pool));
	if (pool == NULL) {
		close(descriptor);
		return ENOMEM;
	}

	/* Mapped once, read-only. */
	pool->fd = descriptor;
	pool->size = (size_t)length;
	pool->map = mmap(NULL, pool->size, PROT_READ, MAP_SHARED, descriptor, 0);
	if (pool->map == MAP_FAILED) {
		close(descriptor);
		free(pool);
		return EPROTO;
	}

	/* The pool object holds the first reference. */
	object = kwl_create(shm->client, id, KWL_SHM_POOL, 1);
	if (object == NULL) {
		(void)munmap(pool->map, pool->size);
		close(descriptor);
		free(pool);
		return EPROTO;
	}

	/* Succeeded: the object holds the memory. */
	pool->references = 1;
	object->pool = pool;

	/* Succeeded. */
	return 0;
}

/*
 * Takes only a regular file that may be read: its mapping is read on the event
 * loop, which no other kind of descriptor may hold up.  Returns 0, or EPROTO.
 */
static int
pool_file_check(
	int descriptor)
{
	struct stat status;
#if defined(__linux__)
	struct statfs filesystem;
#endif
	int result;
	int flags;
	int regular;

	/* What kind of thing the descriptor names. */
	result = fstat(descriptor, &status);
	if (result != 0)
		return EPROTO;

	/* Only a regular file. */
	regular = S_ISREG(status.st_mode);
	if (!regular)
		return EPROTO;

	/* How it was opened. */
	flags = fcntl(descriptor, F_GETFL);
	if (flags < 0)
		return EPROTO;

	/* A descriptor that cannot be read is of no use. */
	if ((flags & O_ACCMODE) == O_WRONLY)
		return EPROTO;

#if defined(__linux__)
	/* Which file system holds it. */
	result = fstatfs(descriptor, &filesystem);
	if (result != 0)
		return EPROTO;

	/* A file of huge pages is not taken: the stand-in pages cannot be put in the middle of one. */
	if ((uint32_t)filesystem.f_type == (uint32_t)HUGETLBFS_MAGIC)
		return EPROTO;
#endif

	/* Succeeded. */
	return 0;
}

/*
 * Copies rows first to last (excluded) of a buffer from its pool's mapping
 * into an image whose rows are row_pitch bytes apart.  Returns 0, or EIO when
 * the file does not hold the rows or a row is too long to be guarded.  A
 * fault while copying marks the pool unusable.
 */
static int
pool_copy_rows(
	const struct kwl_shm_buffer *shm,
	int32_t first,
	int32_t last,
	unsigned char *target,
	size_t row_pitch)
{
	struct stat status;
	const unsigned char *source;
	const unsigned char *line;
	uint64_t end;
	size_t row;
	int32_t y;
	int result;
	int faulted;
	int error;

	/* Nothing to copy. */
	if (first >= last)
		return 0;

	/* The last byte the copy reads is in the file now (the padding after it is not read). */
	row = (size_t)shm->width * 4U;
	end = (uint64_t)shm->offset + (uint64_t)(last - 1) * (uint64_t)shm->stride + (uint64_t)row;
	result = fstat(shm->pool->fd, &status);
	if (result != 0)
		return EIO;
	if ((uint64_t)status.st_size < end)
		return EIO;

	/*
	 * Only here is the mapping read.  A system call given an address in it
	 * would answer EFAULT, which would be the same error.
	 */
	source = (const unsigned char *)shm->pool->map + shm->offset;

	/* The rows, one at a time, each under its own range, so that a fault stops the copy at once. */
	shm_guard_begin();
	error = 0;
	for (y = first; y < last; y++) {
		/* The row's range is armed before any read of it. */
		line = source + (size_t)y * shm->stride;
		error = shm_guard_row(line, row);
		if (error != 0)
			break;

		/* The row, into the image's. */
		memcpy(target + (size_t)y * row_pitch, line, row);
		portable_atomic_signal_fence(PORTABLE_SEQ_CST);

		/* An answered fault ends the copy here. */
		if (shm_guard_faulted != 0)
			break;
	}
	faulted = shm_guard_end();

	/* A copy that was answered holds the stand-in pages' zeros: it is not shown, nor the pool used again. */
	if (faulted) {
		shm->pool->broken = 1U;
		return EIO;
	}

	/* A row that was not guarded was not read. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Makes a wl_buffer of part of a pool (wl_shm_pool.create_buffer). */
static int
pool_buffer(
	struct kwl_object *pool,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_shm_buffer *shm;
	struct kwl_object *buffer;
	uint64_t end;
	int32_t offset;
	int32_t width;
	int32_t height;
	int32_t stride;
	uint32_t format;

	/* new_id, offset, width, height, stride and format. */
	if (size != 24U)
		return EPROTO;
	offset = (int32_t)word(bytes, 4);
	width = (int32_t)word(bytes, 8);
	height = (int32_t)word(bytes, 12);
	stride = (int32_t)word(bytes, 16);
	format = word(bytes, 20);

	/* A known format, a positive size, rows of whole pixels, inside the pool. */
	if (format != KWL_SHM_ARGB8888 && format != KWL_SHM_XRGB8888)
		return EPROTO;
	if (offset < 0 || width <= 0 || height <= 0 || stride <= 0)
		return EPROTO;

	/* The width is bounded first, so that four bytes of each pixel do not overflow. */
	if (width > INT32_MAX / 4)
		return EPROTO;
	if (stride < width * 4)
		return EPROTO;
	end = (uint64_t)offset + (uint64_t)stride * (uint64_t)(height - 1) + (uint64_t)width * 4U;
	if (end > pool->pool->size)
		return EPROTO;

	/* The buffer, which holds the pool's memory. */
	shm = calloc(1, sizeof(*shm));
	if (shm == NULL)
		return ENOMEM;
	buffer = kwl_create(pool->client, word(bytes, 0), KWL_BUFFER, 1);
	if (buffer == NULL) {
		free(shm);
		return EPROTO;
	}

	/* Where its pixels are. */
	shm->pool = pool->pool;
	shm->offset = (uint32_t)offset;
	shm->width = (uint32_t)width;
	shm->height = (uint32_t)height;
	shm->stride = (uint32_t)stride;
	shm->format = format;
	pool->pool->references++;
	buffer->shm = shm;

	/* Succeeded: never scanned out, copied into window mode's image. */
	return 0;
}

/* Maps a pool again at its new, larger size (wl_shm_pool.resize). */
static int
pool_resize(
	struct kwl_object *pool,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_pool *memory;
	int32_t length;
	void *map;

	/* A pool may only grow. */
	if (size != 4U)
		return EPROTO;
	length = (int32_t)word(bytes, 0);
	memory = pool->pool;
	if (length <= 0 || (size_t)length < memory->size)
		return EPROTO;

	/* The new mapping replaces the old one (an unusable pool stays so). */
	map = mmap(NULL, (size_t)length, PROT_READ, MAP_SHARED, memory->fd, 0);
	if (map == MAP_FAILED)
		return EPROTO;
	(void)munmap(memory->map, memory->size);
	memory->map = map;
	memory->size = (size_t)length;

	/* Succeeded. */
	return 0;
}

/*
 * Copies a surface's committed wl_shm image, the damaged rows or all of it
 * into a new image, and releases the buffer.
 */
static int
surface_upload(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	int logged;
	const struct kwl_shm_buffer *shm;
	struct kwl_object *buffer;
	struct kwl_import *image;
	struct kwl_import *made;
	unsigned char *target;
	uint64_t mark;
	uint64_t now;
	uint32_t sum;
	int32_t first;
	int32_t last;
	int32_t y;
	VkResult result;
	int writable;
	int remake;
	int error;

	/* The committed buffer, if it is still a wl_shm one. */
	buffer = surface->current;
	if (buffer == NULL || buffer->shm == NULL) {
		surface->shm_upload = 0;
		surface->shm_retries = 0U;
		return 0;
	}

	/* Its pool's place. */
	shm = buffer->shm;

	/* A pool that could not be copied from once is not read again. */
	if (shm->pool->broken != 0U)
		return EIO;

	/* A buffer wider than any image cannot be shown: the error of an image that cannot be made. */
	if (shm_width_most != 0U && shm->width > shm_width_most)
		return EIO;

	/*
	 * Whether the copy may go now: an image of another size is made again
	 * (which uses the queue: nothing in flight), the same one is written
	 * once no drawing given still copies its staging.  Otherwise it waits
	 * for a later pass, which a drawing's completion brings.
	 */
	image = surface->shm_image;
	remake = 0;
	if (image == NULL || image->width != shm->width || image->height != shm->height)
		remake = 1;

	/* An image there was no memory for is not tried again before its time. */
	if (remake && surface->shm_retries != 0U) {
		now = kwl_milliseconds();
		if (now < surface->shm_retry_ms)
			return 0;
	}

	/* Nothing in flight may be using what is written. */
	if (remake) {
		writable = kwl_compose_host_writable(server);
	} else {
		writable = kwl_compose_host_image_writable(server->compose, image);
	}

	/* Not yet: the upload stays asked for. */
	if (!writable)
		return 0;

	/* An image of another size is made again, and then filled completely. */
	first = 0;
	last = (int32_t)shm->height;
	if (remake) {
		/* The new one is made aside: the old picture stays shown if it cannot be. */
		result = VK_ERROR_OUT_OF_HOST_MEMORY;
		made = calloc(1, sizeof(*made));
		if (made != NULL)
			result = image_create(server->compose, shm->width, shm->height, server->compose->sampler, made);
		if (result != VK_SUCCESS && made != NULL) {
			kwl_host_image_release(server->compose, made);
			free(made);
		}

		/* A lack of memory is waited out; the upload stays asked for and the buffer busy. */
		if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY) {
			shm_wait_memory(server, surface, result);
			return 0;
		}

		/* Any other failure is the client's protocol error, as the caller reports. */
		if (result != VK_SUCCESS) {
			printf("KWL VULKAN_ERROR operation=shm_image result=%d\n", (int)result);
			return EIO;
		}

		/* The surface keeps it until its size changes. */
		shm_image_drop(server, surface);
		surface->shm_image = made;
		image = made;
	} else if (surface->committed_damaged && surface->shm_retries == 0U) {
		/* Otherwise only the damaged rows (all of it after a wait, whose image is older than the damage). */
		first = surface->committed_damage[1];
		last = surface->committed_damage[3];
		if (first < 0)
			first = 0;
		if (last > (int32_t)shm->height)
			last = (int32_t)shm->height;
	}

	/* The copy goes ahead from here. */
	surface->shm_upload = 0;

	/* A picture that waited for memory is drawn now: the commit's own frame went without it. */
	if (surface->shm_retries != 0U) {
		printf("KWL SHM_IMAGE ready client=%llu surface=%u failures=%u\n", (unsigned long long)surface->client->number, surface->id, surface->shm_retries);
		surface->shm_retries = 0U;
		server->dirty = 1;
		server->compose->scene.changed = 1U;
	}

	/* XRGB8888's unused byte is not alpha. */
	image->draw = KWL_DRAW_ALPHA;
	if (shm->format == KWL_SHM_XRGB8888)
		image->draw = KWL_DRAW_OPAQUE;

	/* The rows, from the pool into the image (same byte order: B, G, R, A). */
	mark = kwl_cycles();
	target = image->map;
	error = pool_copy_rows(shm, first, last, target, (size_t)image->row_pitch);
	if (error != 0) {
		/* No half-written picture is kept; the caller ends the client. */
		shm_image_drop(server, surface);
		return error;
	}
	kwl_host_image_written_rows(image, (uint32_t)first, (uint32_t)last);
	server->perf.shm_copies++;
	server->perf.shm_copy_cycles += kwl_cycles() - mark;
	surface->committed_damaged = 0;

	/* The commit that brought the image marked what is drawn again (damage.c); the log follows. */
	logged = kwl_log_frames(server);
	if (logged) {
		/* With the sum of every sixteenth row copied, so that changing pictures can be told from still ones. */
		sum = 2166136261U;
		for (y = first; y < last; y += 16)
			sum = (sum ^ kwl_row_sum(target + (size_t)y * image->row_pitch, shm->width)) * 16777619U;
		printf("KWL SHM_COPY client=%llu surface=%u buffer=%u rows=%d-%d sum=%08x\n", (unsigned long long)surface->client->number, surface->id,
		       buffer->id, first, last, (unsigned)sum);
	}

	/* The copy is done: the client may reuse the buffer now. */
	if (buffer->busy) {
		buffer->busy = 0;
		if (!buffer->dead && !buffer->client->fatal) {
			error = kwl_emit(buffer->client, buffer->id, 0, NULL, 0);
			if (error != 0) {
				kwl_client_fail(buffer->client);
			}
		}
	}

	/* Succeeded. */
	return 0;
}

/*
 * Puts off a surface's new image that the device or the host has no memory
 * for.  The client stays, its buffer busy and its damage owed, and the
 * image is tried again after a wait that doubles up to SHM_RETRY_MOST_MS.
 * The image of the old size stays shown after the first failure; the second
 * lets go of it, as the new one may need its memory.
 */
static void
shm_wait_memory(
	struct kwl_server *server,
	struct kwl_object *surface,
	VkResult result)
{
	uint64_t now;

	/* The first failure is told and starts the short wait; each later one waits twice as long. */
	if (surface->shm_retries == 0U) {
		printf("KWL VULKAN_ERROR operation=shm_image result=%d\n", (int)result);
		surface->shm_retry_wait_ms = SHM_RETRY_FIRST_MS;
	} else {
		surface->shm_retry_wait_ms *= 2U;
		if (surface->shm_retry_wait_ms > SHM_RETRY_MOST_MS)
			surface->shm_retry_wait_ms = SHM_RETRY_MOST_MS;
	}

	/* When the next try is due. */
	now = kwl_milliseconds();
	surface->shm_retries++;
	surface->shm_retry_ms = now + surface->shm_retry_wait_ms;

	/* The old picture is given up, and the screen drawn without it. */
	if (surface->shm_retries >= 2U && surface->shm_image != NULL) {
		shm_image_drop(server, surface);
		server->dirty = 1;
		server->compose->scene.changed = 1U;
	}
}

/*
 * Lets go of a surface's wl_shm image, if it has one, leaving a wait for
 * memory as it is.
 */
static void
shm_image_drop(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	struct kwl_compose *compose;

	/* A surface without an image has nothing to release. */
	compose = server->compose;
	if (surface->shm_image == NULL || compose == NULL)
		return;

	/* Let go, then the record. */
	kwl_host_image_release(compose, surface->shm_image);
	free(surface->shm_image);
	surface->shm_image = NULL;
}

/*
 * Creates a host-written BGRA image: a linear staging image in host-visible,
 * coherent memory, mapped for good, and an optimal sampled image that the
 * frame fills from it (kwl_host_images_take), with its view and
 * descriptor set; both in the general layout.
 */
static VkResult
image_create(
	struct kwl_compose *compose,
	uint32_t width,
	uint32_t height,
	VkSampler sampler,
	struct kwl_import *import)
{
	VkPhysicalDeviceMemoryProperties memory;
	VkImageCreateInfo create;
	VkMemoryRequirements requirements;
	VkImageSubresource subresource;
	VkSubresourceLayout layout;
	VkMemoryAllocateInfo allocate;
	VkImageViewCreateInfo view;
	VkDescriptorImageInfo image_info;
	VkWriteDescriptorSet write;
	VkMemoryPropertyFlags wanted;
	uint32_t index;
	VkResult result;

	/* The staging image the CPU writes. */
	import->width = width;
	import->height = height;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = VK_FORMAT_B8G8R8A8_UNORM;
	create.extent.width = width;
	create.extent.height = height;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_LINEAR;
	create.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
	result = vkCreateImage(compose->device, &create, NULL, &import->staging);
	if (result != VK_SUCCESS)
		return result;

	/* A host-visible, coherent memory type it can use. */
	vkGetImageMemoryRequirements(compose->device, import->staging, &requirements);
	vkGetPhysicalDeviceMemoryProperties(compose->physical, &memory);
	wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	for (index = 0; index < memory.memoryTypeCount; index++) {
		if ((requirements.memoryTypeBits & (1U << index)) != 0U &&
		    (memory.memoryTypes[index].propertyFlags & wanted) == wanted)
			break;
	}

	/* Without one the image cannot be written by the CPU. */
	if (index == memory.memoryTypeCount)
		return VK_ERROR_FORMAT_NOT_SUPPORTED;

	/* The staging memory, bound and mapped for good. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = index;
	result = vkAllocateMemory(compose->device, &allocate, NULL, &import->staging_memory);
	if (result != VK_SUCCESS)
		return result;
	result = vkBindImageMemory(compose->device, import->staging, import->staging_memory, 0U);
	if (result != VK_SUCCESS)
		return result;
	result = vkMapMemory(compose->device, import->staging_memory, 0U, VK_WHOLE_SIZE, 0U, &import->map);
	if (result != VK_SUCCESS)
		return result;

	/* Where each row starts in that memory. */
	memset(&subresource, 0, sizeof(subresource));
	subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	vkGetImageSubresourceLayout(compose->device, import->staging, &subresource, &layout);
	import->map = (unsigned char *)import->map + layout.offset;
	import->row_pitch = layout.rowPitch;

	/* The sampled image, which no CPU maps. */
	create.tiling = VK_IMAGE_TILING_OPTIMAL;
	create.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(compose->device, &create, NULL, &import->image);
	if (result != VK_SUCCESS)
		return result;

	/* Device-local memory when the device has it, else any type the image accepts. */
	vkGetImageMemoryRequirements(compose->device, import->image, &requirements);
	for (index = 0; index < memory.memoryTypeCount; index++) {
		if ((requirements.memoryTypeBits & (1U << index)) != 0U &&
		    (memory.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0U)
			break;
	}
	if (index == memory.memoryTypeCount) {
		/* Falls back to the first type the image accepts. */
		for (index = 0; index < memory.memoryTypeCount; index++) {
			if ((requirements.memoryTypeBits & (1U << index)) != 0U)
				break;
		}
	}

	/* Without one the image cannot be sampled. */
	if (index == memory.memoryTypeCount)
		return VK_ERROR_FORMAT_NOT_SUPPORTED;

	/* The sampled memory, bound. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = index;
	result = vkAllocateMemory(compose->device, &allocate, NULL, &import->memory);
	if (result != VK_SUCCESS)
		return result;
	result = vkBindImageMemory(compose->device, import->image, import->memory, 0U);
	if (result != VK_SUCCESS)
		return result;

	/* The view the shader samples. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = import->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = VK_FORMAT_B8G8R8A8_UNORM;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(compose->device, &view, NULL, &import->view);
	if (result != VK_SUCCESS)
		return result;

	/* What its view for drawing it opaque is made from, when it is. */
	result = kwl_compose_opaque_prepare(import, view.format, sampler);
	if (result != VK_SUCCESS)
		return result;

	/* The general layout for both: the CPU writes the staging image, copies fill the sampled one. */
	result = image_layout(compose, import->staging, VK_IMAGE_LAYOUT_PREINITIALIZED);
	if (result != VK_SUCCESS)
		return result;

	/* The task that moves them, if any, which the image is let go after. */
	import->task = kwl_compose_task_current(compose);
	result = image_layout(compose, import->image, VK_IMAGE_LAYOUT_UNDEFINED);
	if (result != VK_SUCCESS)
		return result;

	/* Its own number, which tells it apart from an earlier image at the same address (ws213-p003). */
	import->generation = kwl_compose_generation(compose);

	/* The first frame copies whatever the creator writes before it: every row. */
	import->written = 1U;
	import->version = 1U;
	import->dirty_first = 0U;
	import->dirty_last = height;
	import->host_next = compose->host_images;
	compose->host_images = import;

	/* Its descriptor set (a spare one when there is one). */
	result = kwl_compose_set_get(compose, &import->set);
	if (result != VK_SUCCESS)
		return result;
	memset(&image_info, 0, sizeof(image_info));
	image_info.sampler = sampler;
	image_info.imageView = import->view;
	image_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
	memset(&write, 0, sizeof(write));
	write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
	write.dstSet = import->set;
	write.dstBinding = 0U;
	write.descriptorCount = 1U;
	write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	write.pImageInfo = &image_info;
	vkUpdateDescriptorSets(compose->device, 1U, &write, 0U, NULL);

	/* And the same image sampled linearly. */
	result = kwl_compose_linear_set(compose, import);
	return result;
}

/*
 * Moves a new host-written image to the general layout, keeping what the
 * host wrote: recorded into the task being recorded while the render
 * thread runs (it is given at the next flush, after the host's writes of
 * this pass), into the start's batch while there is one, or submitted
 * and waited for alone.
 */
static VkResult
image_layout(
	struct kwl_compose *compose,
	VkImage image,
	VkImageLayout old_layout)
{
	VkCommandBufferAllocateInfo allocate;
	VkCommandBufferBeginInfo begin;
	VkSubmitInfo submit;
	VkCommandBuffer command;
	VkResult result;

	/* The render thread submits it as a task, ahead of the frames that sample the image. */
	if (compose->render_started) {
		result = kwl_compose_task_record(compose, &command);
		if (result != VK_SUCCESS)
			return result;
		result = image_layout_record(command, image, old_layout);
		return result;
	}

	/* The start's batch: its command buffer made and begun by the first image. */
	if (compose->setup_batching && compose->setup_command != VK_NULL_HANDLE) {
		result = image_layout_record(compose->setup_command, image, old_layout);
		return result;
	}

	/* A command buffer, the batch's or a one-time one (before the render thread, which records from the same pool). */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = compose->pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(compose->device, &allocate, &command);
	if (result != VK_SUCCESS)
		return result;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(command, &begin);

	/* The move, recorded. */
	if (result == VK_SUCCESS)
		result = image_layout_record(command, image, old_layout);

	/* In the batch, the command buffer waits for the others (kwl_host_image_batch_end). */
	if (result == VK_SUCCESS && compose->setup_batching) {
		compose->setup_command = command;
		return VK_SUCCESS;
	}

	/* Alone: submitted and finished before the image is first drawn. */
	if (result == VK_SUCCESS)
		result = vkEndCommandBuffer(command);
	if (result == VK_SUCCESS) {
		memset(&submit, 0, sizeof(submit));
		submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submit.commandBufferCount = 1U;
		submit.pCommandBuffers = &command;
		kwl_queue_lock(compose);
		result = vkQueueSubmit(compose->queue, 1U, &submit, VK_NULL_HANDLE);

		/* The barrier is done before the first frame samples the image (the cursor's thread waits for the queue's lock meanwhile). */
		if (result == VK_SUCCESS)
			result = vkQueueWaitIdle(compose->queue);
		kwl_queue_unlock(compose);
	}

	/* The command buffer is not kept. */
	vkFreeCommandBuffers(compose->device, compose->pool, 1U, &command);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: the image is in the general layout. */
	return VK_SUCCESS;
}

/* Records one image's move to general: from preinitialized keeping the host's writes, or from undefined. */
static VkResult
image_layout_record(
	VkCommandBuffer command,
	VkImage image,
	VkImageLayout old_layout)
{
	VkImageMemoryBarrier barrier;

	/* The host's writes, before and after this, are seen by later copies and the fragment shader. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = old_layout;
	barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);

	/* Succeeded: the move is recorded. */
	return VK_SUCCESS;
}

/* Takes an image out of the list of host images, so that no later frame copies its staging. */
static void
image_unlink(
	struct kwl_compose *compose,
	struct kwl_import *import)
{
	struct kwl_import **position;

	/* The link to this exact record, if it is still listed. */
	for (position = &compose->host_images; *position != NULL; position = &(*position)->host_next) {
		if (*position == import) {
			*position = import->host_next;
			import->host_next = NULL;
			break;
		}
	}
}

/* Destroys what image_create made, whatever part of it was made. */
static void
image_release(
	struct kwl_compose *compose,
	struct kwl_import *import)
{
	/* Each object, in the reverse order of its making. */
	if (import->set != VK_NULL_HANDLE)
		kwl_compose_set_put(compose, import->set);
	if (import->linear_set != VK_NULL_HANDLE)
		kwl_compose_set_put(compose, import->linear_set);
	kwl_compose_opaque_release(compose, import);
	if (import->view != VK_NULL_HANDLE)
		vkDestroyImageView(compose->device, import->view, NULL);
	if (import->image != VK_NULL_HANDLE)
		vkDestroyImage(compose->device, import->image, NULL);
	if (import->memory != VK_NULL_HANDLE)
		vkFreeMemory(compose->device, import->memory, NULL);
	if (import->staging != VK_NULL_HANDLE)
		vkDestroyImage(compose->device, import->staging, NULL);
	if (import->staging_memory != VK_NULL_HANDLE)
		vkFreeMemory(compose->device, import->staging_memory, NULL);
	memset(import, 0, sizeof(*import));
}

/* Reads one little-endian wire word. */
static uint32_t
word(
	const unsigned char *bytes,
	size_t offset)
{
	uint32_t value;

	/* The wire is in the host's byte order. */
	memcpy(&value, bytes + offset, sizeof(value));
	return value;
}

/* Returns a sum of a row's pixels (for the frame log). */
static uint32_t
kwl_row_sum(
	const unsigned char *row,
	uint32_t width)
{
	uint32_t sum;
	uint32_t pixel;
	uint32_t x;

	/* Each pixel into the sum. */
	sum = 0U;
	for (x = 0U; x < width; x++) {
		memcpy(&pixel, row + (size_t)x * 4U, sizeof(pixel));
		sum = sum * 31U + pixel;
	}

	/* The sum. */
	return sum;
}

/* Records one host image's copy from its staging into its sampled image (the rows taken), between the frames' reads. */
static void
image_copy_record(
	VkCommandBuffer command,
	const struct kwl_list_copy *copy)
{
	VkImageMemoryBarrier barriers[2];
	VkImageCopy region;

	/* The host's writes reach the copy, and earlier frames' sampling ends before it overwrites. */
	memset(barriers, 0, sizeof(barriers));
	barriers[0].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barriers[0].srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
	barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	barriers[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	barriers[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
	barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barriers[0].image = copy->staging;
	barriers[0].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barriers[0].subresourceRange.levelCount = 1U;
	barriers[0].subresourceRange.layerCount = 1U;
	barriers[1] = barriers[0];
	barriers[1].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
	barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barriers[1].image = copy->image;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 2U, barriers);

	/* The rows taken, staging to sampled (the whole image when every row was written, q1534). */
	if (copy->first < copy->last) {
		memset(&region, 0, sizeof(region));
		region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		region.srcSubresource.layerCount = 1U;
		region.dstSubresource = region.srcSubresource;
		region.srcOffset.y = (int32_t)copy->first;
		region.dstOffset.y = (int32_t)copy->first;
		region.extent.width = copy->width;
		region.extent.height = copy->last - copy->first;
		region.extent.depth = 1U;
		vkCmdCopyImage(command, copy->staging, VK_IMAGE_LAYOUT_GENERAL, copy->image, VK_IMAGE_LAYOUT_GENERAL, 1U, &region);
	}

	/* The copy reaches the fragment shader of this frame and the next ones. */
	barriers[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barriers[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barriers[1]);
}

/*
 * Makes the pages that stand in for lost ones of a pool: a shared object of
 * size bytes of zeros whose memory is taken now, so that mapping it later
 * takes none.  Returns its descriptor, closed on exec, or -1 with errno.
 */
static int
shm_spare_object(
	size_t size)
{
#if !defined(__linux__)
	char name[64];
	int attempt;
#endif
	unsigned char *zeros;
	void *trial;
	ssize_t written;
	int descriptor;
	int status;
	int error;

	/* The object, with no name left behind. */
#if defined(__linux__)
	descriptor = memfd_create("kwl-shm-page", MFD_CLOEXEC | MFD_ALLOW_SEALING);
#else
	/* A name that is already taken is left alone, and the next number tried. */
	descriptor = -1;
	for (attempt = 0; attempt < SHM_NAME_TRIES; attempt++) {
		/* A name of this process. */
		(void)snprintf(name, sizeof(name), "/kwl-shm-page-%ld-%d", (long)getpid(), attempt);
		descriptor = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
		if (descriptor >= 0 || errno != EEXIST)
			break;
	}

	/* The object made keeps no name. */
	if (descriptor >= 0)
		(void)shm_unlink(name);
#endif
	if (descriptor < 0)
		return -1;

	/* Its size. */
	status = ftruncate(descriptor, (off_t)size);
	if (status != 0) {
		error = errno;
		close(descriptor);
		errno = error;
		return -1;
	}

	/* The zeros. */
	zeros = calloc(1, size);
	if (zeros == NULL) {
		close(descriptor);
		errno = ENOMEM;
		return -1;
	}

	/* Written whole, so that its memory is held from now on. */
	written = write(descriptor, zeros, size);
	error = errno;
	free(zeros);

	/* A write that stopped short tells no error of its own: there is no room. */
	if (written >= 0 && written != (ssize_t)size)
		error = ENOSPC;

	/* The object is of no use unless it is whole. */
	if (written != (ssize_t)size) {
		close(descriptor);
		errno = error;
		return -1;
	}

#if defined(__linux__)
	/* No size or byte of it changes again. */
	status = fcntl(descriptor, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL);
	if (status != 0) {
		error = errno;
		close(descriptor);
		errno = error;
		return -1;
	}
#endif

	/* It can be mapped as the handler will map it. */
	trial = mmap(NULL, size, PROT_READ, MAP_SHARED, descriptor, 0);
	if (trial == MAP_FAILED) {
		error = errno;
		close(descriptor);
		errno = error;
		return -1;
	}
	(void)munmap(trial, size);

	/* Succeeded. */
	return descriptor;
}

/*
 * The handler of SIGBUS and SIGSEGV.  A fault of reading the armed row, on
 * the copying thread, puts the stand-in pages where the row's pages were, all
 * of them at once, and the read goes on; the copy sees the mark and gives up.
 * Any other fault, a second one in a copy, and any signal sent to the program
 * go to the action set before.  It only calls pthread_self, pthread_equal,
 * mmap, sigaction and raise, and it walks no list and takes no lock.
 */
static void
shm_guard_fault(
	int number,
	siginfo_t *information,
	void *context)
{
	const struct sigaction *previous;
	uintptr_t address;
	void *mapped;
	pthread_t self;
	int code;
	int named;
	int ours;
	int fault;
	int same;
	int saved;

	/* The interrupted code keeps its errno. */
	(void)context;
	saved = errno;
	code = information->si_code;

	/* A read that the mapping can no longer give: Linux, FreeBSD and zedBSD name it so. */
	named = 0;
	if (number == SIGBUS && code == BUS_ADRERR)
		named = 1;

#ifdef BUS_OBJERR
	/* The other name such a read may have. */
	if (number == SIGBUS && code == BUS_OBJERR)
		named = 1;
#endif

	/* A page that could not be had may be told as no mapping at all. */
	if (number == SIGSEGV && code == SEGV_MAPERR)
		named = 1;

	/* Only in the armed pages, on the copying thread, and once in a copy. */
	ours = 0;
	address = (uintptr_t)information->si_addr;
	if (named && shm_guard_armed != 0 && shm_guard_faulted == 0) {
		self = pthread_self();
		same = pthread_equal(self, shm_guard_thread);
		if (same && address - shm_guard_start < shm_guard_length)
			ours = 1;
	}

	/* The stand-in pages take the place of the row's. */
	if (ours) {
		mapped = mmap((void *)shm_guard_start, shm_guard_length, PROT_READ, MAP_SHARED | MAP_FIXED, shm_spare_fd, 0);
		if (mapped != MAP_FAILED) {
			shm_guard_faulted = 1;
			errno = saved;
			return;
		}
	}

	/* Not answered: the former action is put back. */
	previous = &shm_previous_bus;
	if (number == SIGSEGV)
		previous = &shm_previous_segv;

	/* Put back before the signal comes again. */
	(void)sigaction(number, previous, NULL);

	/* Whether an instruction raised it. */
	fault = 0;
	if (number == SIGBUS && (code == BUS_ADRALN || code == BUS_ADRERR))
		fault = 1;

#ifdef BUS_OBJERR
	/* The other name a lost page may have. */
	if (number == SIGBUS && code == BUS_OBJERR)
		fault = 1;
#endif

	/* The faults of an address that cannot be reached. */
	if (number == SIGSEGV && (code == SEGV_MAPERR || code == SEGV_ACCERR))
		fault = 1;

	/* A fault comes again from the same instruction; a sent signal is sent again. */
	if (!fault)
		(void)raise(number);
	errno = saved;
}

/* Starts a copy's guard: no fault has been answered and no row is armed. */
static void
shm_guard_begin(
	void)
{
	shm_guard_armed = 0;
	shm_guard_faulted = 0;
	portable_atomic_signal_fence(PORTABLE_SEQ_CST);
}

/*
 * Arms the fault handler for the pages a row of row bytes at source lies on,
 * before the row is read.  memcpy may read the end of a row before its start,
 * so a fault anywhere in them is answered for all of them.  Returns 0, or EIO
 * for a row the stand-in object cannot cover, which is then not to be read.
 * Without the stand-in object nothing is armed, and 0 is returned.
 */
static int
shm_guard_row(
	const unsigned char *source,
	size_t row)
{
	uintptr_t start;
	uintptr_t end;

	/* No stand-in pages. */
	if (shm_spare_fd < 0)
		return 0;

	/* The pages the row lies on, which are in the pool's mapping as the row is. */
	start = (uintptr_t)source & ~(uintptr_t)(shm_page_size - 1U);
	end = ((uintptr_t)source + row + shm_page_size - 1U) & ~(uintptr_t)(shm_page_size - 1U);

	/* The former row's range goes first. */
	shm_guard_armed = 0;
	if (end - start > shm_spare_size)
		return EIO;

	/* The range, armed last and before any read of the row. */
	shm_guard_start = start;
	shm_guard_length = end - start;
	shm_guard_armed = 1;
	portable_atomic_signal_fence(PORTABLE_SEQ_CST);

	/* Succeeded. */
	return 0;
}

/* Disarms the fault handler after a copy's last read; returns whether a fault was answered. */
static int
shm_guard_end(
	void)
{
	int faulted;

	/* The reads of the copy are over before the range goes. */
	portable_atomic_signal_fence(PORTABLE_SEQ_CST);
	shm_guard_armed = 0;

	/* What the handler marked. */
	faulted = 0;
	if (shm_guard_faulted != 0)
		faulted = 1;

	/* Whether the copy was answered. */
	return faulted;
}

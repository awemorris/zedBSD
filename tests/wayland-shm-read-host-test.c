/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of how a wl_shm buffer's rows reach the compositor's image
 * (userland/desktop/wayland/shm.c).  The rows are read from the pool's file:
 * a file that holds every row of the buffer is copied, whatever the padding
 * after its last row; one that is shorter is the client's protocol error and
 * leaves no image; a descriptor that is not a readable regular file is not
 * taken as a pool.
 *
 * The image is plain memory here, and what the copy calls of the compositor
 * is stood in for.
 *
 * tests/wayland-shm-read-host-test.sh builds and runs it.
 */

#include "userland/desktop/wayland/shm.c"

#include <stdint.h>
#include <sys/mman.h>

/* The bytes an image's row is apart from the next, beyond its pixels. */
#define TEST_IMAGE_PADDING	64U

/* What an image holds where nothing was copied. */
#define TEST_UNWRITTEN		0xa5U

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/* The protocol errors and buffer releases the compositor's calls told. */
static unsigned errors_told;
static unsigned releases_told;

static void need(int holds, const char *what);
static unsigned char file_byte(uint64_t offset);
static int file_make(uint64_t length);
static void copy_case(const char *name, uint32_t offset, uint32_t width, uint32_t height, uint32_t stride, int32_t first, int32_t last, uint64_t short_by, int expected);
static void upload_case(const char *name, uint64_t short_by);
static void check_case(void);

/* Stands in for the compositor's calls that the copy makes. */
int
kwl_compose_host_image_writable(
	struct kwl_compose *compose,
	const struct kwl_import *image)
{
	(void)compose;
	(void)image;
	return 1;
}

/* No time passes in this test. */
uint64_t
kwl_cycles(
	void)
{
	return 0U;
}

/* No time passes in this test. */
uint64_t
kwl_milliseconds(
	void)
{
	return 0U;
}

/* No timer runs in this test. */
void
kwl_timer_wake_at(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;
	(void)at_ms;
}

/* The time of the copies is not measured. */
void
kwl_perf_vk_outside(
	struct kwl_server *server,
	uint64_t cycles)
{
	(void)server;
	(void)cycles;
}

/* No frame log. */
int
kwl_log_frames(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

/* Counts the buffer releases told. */
int
kwl_emit(
	struct kwl_client *client,
	uint32_t object,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	(void)client;
	(void)object;
	(void)opcode;
	(void)payload;
	(void)size;
	releases_told++;
	return 0;
}

/* Counts the protocol errors told. */
int
kwl_error(
	struct kwl_client *client,
	uint32_t object,
	const char *reason)
{
	(void)client;
	(void)object;
	(void)reason;
	errors_told++;
	return 0;
}

/* The image of this test has no Vulkan objects to bury. */
void
kwl_compose_bury(
	struct kwl_compose *compose,
	struct kwl_import *import,
	kwl_grave_destroy_fn *destroy)
{
	(void)compose;
	(void)import;
	(void)destroy;
}

/* Runs the cases. */
int
main(
	void)
{
	/* Rows with padding between them, the last row's padding not in the file. */
	copy_case("padded", 16U, 100U, 40U, 512U, 0, 40, 0U, 0);

	/* One byte of the last row missing. */
	copy_case("padded, a byte short", 16U, 100U, 40U, 512U, 0, 40, 1U, EIO);

	/* More rows than one read takes. */
	copy_case("many rows", 0U, 100U, 500U, 512U, 0, 500, 0U, 0);

	/* Only some rows asked for: the others stay as they were. */
	copy_case("some rows", 8U, 100U, 500U, 512U, 37, 301, 0U, 0);

	/* Rows farther apart than one read holds. */
	copy_case("wide stride", 4U, 4U, 3U, 70000U, 0, 3, 0U, 0);

	/* A row wider than one read holds. */
	copy_case("wide row", 0U, 16385U, 2U, 65540U, 0, 2, 0U, 0);
	copy_case("wide row, a byte short", 0U, 16385U, 2U, 65540U, 0, 2, 1U, EIO);

	/* The whole way from a committed buffer to the image and the release. */
	upload_case("whole file", 0U);
	upload_case("short file", 1U);

	/* What is taken as a pool. */
	check_case();

	/* The count. */
	printf("wayland-shm-read: %u checks, %u failed\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Records a check, and tells one that failed. */
static void
need(
	int holds,
	const char *what)
{
	/* Each check is counted. */
	checks++;
	if (holds)
		return;

	/* The failed one is told. */
	failures++;
	printf("FAIL %s\n", what);
}

/* The byte a pool's file holds at an offset. */
static unsigned char
file_byte(
	uint64_t offset)
{
	return (unsigned char)(offset * 31U + offset / 251U);
}

/* Makes a file of length bytes of the pattern. */
static int
file_make(
	uint64_t length)
{
	unsigned char *bytes;
	uint64_t offset;
	ssize_t written;
	int descriptor;

	/* The file. */
	descriptor = memfd_create("pool", 0);
	if (descriptor < 0)
		return -1;

	/* Its bytes, made in memory and written at once. */
	bytes = malloc((size_t)length + 1U);
	if (bytes == NULL)
		return -1;
	for (offset = 0U; offset < length; offset++)
		bytes[offset] = file_byte(offset);
	written = write(descriptor, bytes, (size_t)length);
	free(bytes);
	if (written != (ssize_t)length)
		return -1;

	/* Succeeded. */
	return descriptor;
}

/*
 * Copies rows first to last of a buffer whose file is short_by bytes shorter
 * than the buffer needs (the pixels of its last row end it) and checks what
 * came of it.
 */
static void
copy_case(
	const char *name,
	uint32_t offset,
	uint32_t width,
	uint32_t height,
	uint32_t stride,
	int32_t first,
	int32_t last,
	uint64_t short_by,
	int expected)
{
	struct kwl_pool pool;
	struct kwl_shm_buffer shm;
	unsigned char *image;
	unsigned char *row;
	unsigned char byte;
	uint64_t needed;
	size_t pitch;
	uint32_t y;
	uint32_t x;
	int copied;
	int wrong;
	int error;

	/* The file ends with the last row's pixels, or short of them. */
	needed = (uint64_t)offset + (uint64_t)stride * (height - 1U) + (uint64_t)width * 4U;
	memset(&pool, 0, sizeof(pool));
	pool.fd = file_make(needed - short_by);
	pool.size = (size_t)needed;
	need(pool.fd >= 0, name);

	/* The buffer in it. */
	shm.pool = &pool;
	shm.offset = offset;
	shm.width = width;
	shm.height = height;
	shm.stride = stride;
	shm.format = KWL_SHM_ARGB8888;

	/* An image whose rows are padded too. */
	pitch = (size_t)width * 4U + TEST_IMAGE_PADDING;
	image = malloc(pitch * height);
	need(image != NULL, name);
	memset(image, TEST_UNWRITTEN, pitch * height);

	/* The copy. */
	error = pool_copy_rows(&shm, first, last, image, pitch);
	need(error == expected, name);

	/* On success the rows asked for hold the file's bytes, and nothing else was written. */
	if (expected == 0) {
		wrong = 0;
		for (y = 0U; y < height; y++) {
			row = image + (size_t)y * pitch;

			/* Whether this row was asked for. */
			copied = 0;
			if ((int32_t)y >= first && (int32_t)y < last)
				copied = 1;

			/* Its bytes: the file's where copied, unwritten elsewhere. */
			for (x = 0U; x < pitch; x++) {
				byte = TEST_UNWRITTEN;
				if (copied && x < width * 4U)
					byte = file_byte((uint64_t)offset + (uint64_t)y * stride + x);
				if (row[x] != byte)
					wrong = 1;
			}
		}
		need(!wrong, name);
	}

	/* The case is done with. */
	free(image);
	close(pool.fd);
}

/*
 * Commits a buffer whose file is short_by bytes short and checks that a whole
 * one is copied and released and a short one ends the client with no image.
 */
static void
upload_case(
	const char *name,
	uint64_t short_by)
{
	static struct kwl_server server;
	static struct kwl_compose compose;
	static struct kwl_client client;
	static struct kwl_object surface;
	static struct kwl_object buffer;
	static struct kwl_shm_buffer shm;
	static struct kwl_pool pool;
	struct kwl_import *image;
	unsigned char *map;
	int error;

	/* A 64 by 32 buffer whose rows are its pixels. */
	memset(&server, 0, sizeof(server));
	memset(&compose, 0, sizeof(compose));
	memset(&client, 0, sizeof(client));
	memset(&surface, 0, sizeof(surface));
	memset(&buffer, 0, sizeof(buffer));
	memset(&pool, 0, sizeof(pool));
	pool.fd = file_make(64U * 4U * 32U - short_by);
	pool.size = 64U * 4U * 32U;
	need(pool.fd >= 0, name);
	shm.pool = &pool;
	shm.offset = 0U;
	shm.width = 64U;
	shm.height = 32U;
	shm.stride = 64U * 4U;
	shm.format = KWL_SHM_ARGB8888;

	/* The image the surface already shows, of the buffer's size. */
	image = calloc(1, sizeof(*image));
	need(image != NULL, name);
	map = calloc(32U, 64U * 4U);
	need(map != NULL, name);
	image->map = map;
	image->row_pitch = 64U * 4U;
	image->width = 64U;
	image->height = 32U;

	/* The surface that committed the buffer. */
	server.compose = &compose;
	server.clients = &client;
	client.objects = &surface;
	surface.kind = KWL_SURFACE;
	surface.client = &client;
	surface.shm_upload = 1;
	surface.shm_image = image;
	surface.current = &buffer;
	buffer.kind = KWL_BUFFER;
	buffer.client = &client;
	buffer.shm = &shm;
	buffer.busy = 1;

	/* The pass that copies. */
	errors_told = 0U;
	releases_told = 0U;
	error = kwl_shm_upload(&server);
	need(error == 0, name);
	need(surface.shm_upload == 0, name);

	/* A whole file: copied, released, shown.  A short one: the error, and no image left. */
	if (short_by == 0U) {
		need(errors_told == 0U, name);
		need(releases_told == 1U, name);
		need(buffer.busy == 0, name);
		need(surface.shm_image == image, name);
		need(map[0] == file_byte(0U), name);
		need(map[64U * 4U * 32U - 1U] == file_byte(64U * 4U * 32U - 1U), name);
		free(image);
	} else {
		need(errors_told == 1U, name);
		need(releases_told == 0U, name);
		need(surface.shm_image == NULL, name);
	}

	/* The case is done with. */
	free(map);
	close(pool.fd);
}

/* Checks which descriptors are taken as pools. */
static void
check_case(
	void)
{
	char path[64];
	int ends[2];
	int descriptor;
	int only_written;
	int result;

	/* A readable regular file. */
	descriptor = file_make(16U);
	need(descriptor >= 0, "regular file");
	result = pool_file_check(descriptor);
	need(result == 0, "regular file taken");

	/* The same file opened for writing only. */
	(void)snprintf(path, sizeof(path), "/proc/self/fd/%d", descriptor);
	only_written = open(path, O_WRONLY);
	need(only_written >= 0, "write-only open");
	result = pool_file_check(only_written);
	need(result == EPROTO, "write-only refused");
	close(only_written);
	close(descriptor);

	/* A pipe. */
	result = pipe(ends);
	need(result == 0, "pipe made");
	result = pool_file_check(ends[0]);
	need(result == EPROTO, "pipe refused");
	close(ends[0]);
	close(ends[1]);
}

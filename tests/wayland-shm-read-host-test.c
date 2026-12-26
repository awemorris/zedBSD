/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of how a wl_shm buffer's rows reach the compositor's image
 * (userland/desktop/wayland/shm.c).  The rows are copied from the pool's
 * mapping: a file that holds every row of the buffer is copied, whatever the
 * padding after its last row, also one that grew after the pool was made; one
 * that is shorter is the client's protocol error and leaves no image; one that
 * gets shorter while the rows are copied is answered once, ends the copy and
 * makes the pool unusable; a fault that is not the copy's, and a signal sent
 * to the program, end it as before; a descriptor that is not a readable
 * regular file is not taken as a pool.
 *
 * The image is plain memory here, and what the copy calls of the compositor
 * is stood in for.  The size check is followed by a cut of the file when a
 * case asks, and the handler's replacements of pages are counted.
 *
 * tests/wayland-shm-read-host-test.sh builds and runs it.
 */

#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int test_fstat(int descriptor, struct stat *status);
static void *test_mmap(void *address, size_t length, int prot, int flags, int descriptor, off_t offset);

#define fstat(descriptor, status)	test_fstat(descriptor, status)
#define mmap(address, length, prot, flags, descriptor, offset)	test_mmap(address, length, prot, flags, descriptor, offset)

#include "userland/desktop/wayland/shm.c"

#undef fstat
#undef mmap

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

/* The pages replaced by the handler (its calls of mmap), and the length the next size check cuts the file to (cut_asked). */
static volatile sig_atomic_t replaced;
static uint64_t cut_to;
static int cut_asked;

static void need(int holds, const char *what);
static unsigned char file_byte(uint64_t offset);
static int file_make(uint64_t length);
static void pool_make(struct kwl_pool *pool, uint64_t file_length, size_t size, const char *name);
static void pool_done(struct kwl_pool *pool);
static void copy_case(const char *name, uint32_t offset, uint32_t width, uint32_t height, uint32_t stride, int32_t first, int32_t last, uint64_t short_by, int expected);
static void cut_case(const char *name, uint32_t width, uint32_t height, uint64_t cut_length, uint32_t rows_whole);
static void grow_case(void);
static void upload_case(const char *name, uint32_t width, uint64_t short_by, int broken, int expected_error);
static void resize_case(void);
static void check_case(void);
static void signal_case(const char *name, int kind, int expected_signal, int expected_status);
static void signal_child(int kind);
static void fault_own(int number);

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
	/* Faults that are not a copy's end as they did before, checked in children before this program sets its own guard. */
	signal_case("a fault outside a copy", 0, SIGBUS, 0);
	signal_case("a sent signal", 1, SIGBUS, 0);
	signal_case("a former handler", 2, 0, 42);

	/* The guard, with a widest row that lets the wide cases through. */
	kwl_shm_guard_open(32768U);
	need(shm_spare_fd >= 0, "guard opened");

	/* Rows with padding between them, the last row's padding not in the file. */
	copy_case("padded", 16U, 100U, 40U, 512U, 0, 40, 0U, 0);

	/* One byte of the last row missing, and everything from the first row on. */
	copy_case("padded, a byte short", 16U, 100U, 40U, 512U, 0, 40, 1U, EIO);
	copy_case("padded, only the offset", 16U, 100U, 40U, 512U, 0, 40, 40U * 512U - 112U, EIO);

	/* Many rows, only some asked for, rows far apart, a wide row. */
	copy_case("many rows", 0U, 100U, 500U, 512U, 0, 500, 0U, 0);
	copy_case("some rows", 8U, 100U, 500U, 512U, 37, 301, 0U, 0);
	copy_case("wide stride", 4U, 4U, 3U, 70000U, 0, 3, 0U, 0);
	copy_case("wide row", 0U, 16385U, 2U, 65540U, 0, 2, 0U, 0);
	copy_case("wide row, a byte short", 0U, 16385U, 2U, 65540U, 0, 2, 1U, EIO);

	/* A file that grew after the pool was made. */
	grow_case();

	/* The file cut after its size was looked at: at a row's end, in its middle and all of it. */
	cut_case("cut, the end of a row", 3000U, 4U, 4096U, 0U);
	cut_case("cut, after two rows", 1024U, 8U, 2U * 4096U, 2U);
	cut_case("cut, the whole file", 3000U, 4U, 0U, 0U);

	/* The whole way from a committed buffer to the image and the release. */
	upload_case("whole file", 64U, 0U, 0, 0);
	upload_case("short file", 64U, 1U, 0, 1);
	upload_case("unusable pool", 64U, 0U, 1, 1);
	upload_case("too wide", 32769U, 0U, 0, 1);

	/* A pool grown with resize, and what is taken as one. */
	resize_case();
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

/* The size check, followed by the cut a case asked for. */
static int
test_fstat(
	int descriptor,
	struct stat *status)
{
	int result;
	int cut;

	/* The real check, whose answer is the size before the cut. */
	result = fstat(descriptor, status);
	if (cut_asked) {
		cut_asked = 0;
		cut = ftruncate(descriptor, (off_t)cut_to);
		if (cut != 0)
			result = -1;
	}

	/* What the copy sees. */
	return result;
}

/* Counts the pages the handler puts in place. */
static void *
test_mmap(
	void *address,
	size_t length,
	int prot,
	int flags,
	int descriptor,
	off_t offset)
{
	void *mapped;

	/* Only the handler maps at a fixed address. */
	if ((flags & MAP_FIXED) != 0)
		replaced++;
	mapped = mmap(address, length, prot, flags, descriptor, offset);
	return mapped;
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
	pool_make(&pool, needed - short_by, (size_t)needed, name);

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
	pool_done(&pool);
}

/* Makes a pool of size bytes, mapped, whose file holds file_length bytes of the pattern. */
static void
pool_make(
	struct kwl_pool *pool,
	uint64_t file_length,
	size_t size,
	const char *name)
{
	/* The file and the mapping. */
	memset(pool, 0, sizeof(*pool));
	pool->fd = file_make(file_length);
	need(pool->fd >= 0, name);
	pool->size = size;
	pool->map = mmap(NULL, size, PROT_READ, MAP_SHARED, pool->fd, 0);
	need(pool->map != MAP_FAILED, name);
}

/* Lets a pool go. */
static void
pool_done(
	struct kwl_pool *pool)
{
	(void)munmap(pool->map, pool->size);
	close(pool->fd);
}

/*
 * Copies a buffer of rows of width pixels whose file is cut to cut_length bytes
 * after its size was looked at.  The rows_whole rows before the cut are copied,
 * the copy ends at the next with one replacement, and the pool is unusable.
 */
static void
cut_case(
	const char *name,
	uint32_t width,
	uint32_t height,
	uint64_t cut_length,
	uint32_t rows_whole)
{
	struct kwl_pool pool;
	struct kwl_shm_buffer shm;
	struct timespec before;
	struct timespec after;
	unsigned char *image;
	uint64_t needed;
	size_t pitch;
	uint32_t stride;
	uint32_t y;
	uint32_t x;
	double milliseconds;
	int untouched;
	int wrong;
	int error;

	/* A whole file, rows one after another. */
	stride = width * 4U;
	needed = (uint64_t)stride * height;
	pool_make(&pool, needed, (size_t)needed, name);
	shm.pool = &pool;
	shm.offset = 0U;
	shm.width = width;
	shm.height = height;
	shm.stride = stride;
	shm.format = KWL_SHM_ARGB8888;
	pitch = (size_t)stride + TEST_IMAGE_PADDING;
	image = malloc(pitch * height);
	need(image != NULL, name);
	memset(image, TEST_UNWRITTEN, pitch * height);

	/* The copy, the file cut after the check. */
	cut_to = cut_length;
	cut_asked = 1;
	replaced = 0;
	(void)clock_gettime(CLOCK_MONOTONIC, &before);
	error = pool_copy_rows(&shm, 0, (int32_t)height, image, pitch);
	(void)clock_gettime(CLOCK_MONOTONIC, &after);
	milliseconds = (double)(after.tv_sec - before.tv_sec) * 1000.0 + (double)(after.tv_nsec - before.tv_nsec) / 1000000.0;
	printf("     %s: %.3f ms, %d replacement(s)\n", name, milliseconds, (int)replaced);

	/* One fault answered, the error, the pool unusable. */
	need(error == EIO, name);
	need(replaced == 1, name);
	need(pool.broken == 1U, name);

	/* The rows before the cut hold the file's bytes, those after the faulted one were not touched. */
	wrong = 0;
	for (y = 0U; y < rows_whole; y++) {
		for (x = 0U; x < stride; x++) {
			if (image[(size_t)y * pitch + x] != file_byte((uint64_t)y * stride + x))
				wrong = 1;
		}
	}
	need(!wrong, name);
	untouched = 1;
	for (y = rows_whole + 1U; y < height; y++) {
		if (image[(size_t)y * pitch] != TEST_UNWRITTEN)
			untouched = 0;
	}
	need(untouched, name);

	/* The case is done with. */
	free(image);
	pool_done(&pool);
}

/* A file shorter than the pool when the pool was made, grown before the copy, is copied. */
static void
grow_case(
	void)
{
	struct kwl_pool pool;
	struct kwl_shm_buffer shm;
	unsigned char *image;
	unsigned char byte;
	uint64_t offset;
	ssize_t written;
	int error;

	/* A pool of 32 rows of 64 pixels whose file is empty. */
	pool_make(&pool, 0U, 64U * 4U * 32U, "grown");

	/* The file grows. */
	for (offset = 0U; offset < 64U * 4U * 32U; offset++) {
		byte = file_byte(offset);
		written = pwrite(pool.fd, &byte, 1U, (off_t)offset);
		if (written != 1)
			break;
	}
	need(offset == 64U * 4U * 32U, "grown");

	/* The copy takes it. */
	shm.pool = &pool;
	shm.offset = 0U;
	shm.width = 64U;
	shm.height = 32U;
	shm.stride = 64U * 4U;
	shm.format = KWL_SHM_ARGB8888;
	image = calloc(32U, 64U * 4U);
	need(image != NULL, "grown");
	error = pool_copy_rows(&shm, 0, 32, image, 64U * 4U);
	need(error == 0, "grown");
	need(image[64U * 4U * 32U - 1U] == file_byte(64U * 4U * 32U - 1U), "grown");

	/* The case is done with. */
	free(image);
	pool_done(&pool);
}

/*
 * Commits a buffer of width by 32 pixels whose file is short_by bytes short,
 * from a pool already unusable when broken, and checks that a whole one is
 * copied and released and any other ends the client with no image.
 */
static void
upload_case(
	const char *name,
	uint32_t width,
	uint64_t short_by,
	int broken,
	int expected_error)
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
	uint64_t bytes;
	int error;

	/* A buffer whose rows are its pixels. */
	memset(&server, 0, sizeof(server));
	memset(&compose, 0, sizeof(compose));
	memset(&client, 0, sizeof(client));
	memset(&surface, 0, sizeof(surface));
	memset(&buffer, 0, sizeof(buffer));
	bytes = (uint64_t)width * 4U * 32U;
	pool_make(&pool, bytes - short_by, (size_t)bytes, name);
	pool.broken = (unsigned)broken;
	shm.pool = &pool;
	shm.offset = 0U;
	shm.width = width;
	shm.height = 32U;
	shm.stride = width * 4U;
	shm.format = KWL_SHM_ARGB8888;

	/* The image the surface already shows, of the buffer's size. */
	image = calloc(1, sizeof(*image));
	need(image != NULL, name);
	map = calloc(32U, (size_t)width * 4U);
	need(map != NULL, name);
	image->map = map;
	image->row_pitch = (VkDeviceSize)width * 4U;
	image->width = width;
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

	/* A whole file: copied, released, shown.  Any other: the error, nothing released. */
	if (!expected_error) {
		need(errors_told == 0U, name);
		need(releases_told == 1U, name);
		need(buffer.busy == 0, name);
		need(surface.shm_image == image, name);
		need(map[0] == file_byte(0U), name);
		need(map[bytes - 1U] == file_byte(bytes - 1U), name);
		free(image);
	} else {
		need(errors_told == 1U, name);
		need(releases_told == 0U, name);
		need(map[0] == 0U, name);
		if (surface.shm_image == image)
			free(image);
	}

	/* The case is done with. */
	free(map);
	pool_done(&pool);
}

/* A pool grown with resize is copied from its new mapping, and an unusable one stays so. */
static void
resize_case(
	void)
{
	static struct kwl_object object;
	static struct kwl_pool pool;
	struct kwl_shm_buffer shm;
	unsigned char *image;
	unsigned char byte;
	uint64_t offset;
	uint32_t length;
	ssize_t written;
	int error;

	/* A pool of 4096 bytes, then a file of 8192 and a resize to it. */
	pool_make(&pool, 4096U, 4096U, "resize");
	pool.broken = 1U;
	for (offset = 4096U; offset < 8192U; offset++) {
		byte = file_byte(offset);
		written = pwrite(pool.fd, &byte, 1U, (off_t)offset);
		if (written != 1)
			break;
	}
	need(offset == 8192U, "resize");
	memset(&object, 0, sizeof(object));
	object.pool = &pool;
	length = 8192U;
	error = pool_resize(&object, (const unsigned char *)&length, sizeof(length));
	need(error == 0, "resize");
	need(pool.size == 8192U, "resize");
	need(pool.broken == 1U, "resize keeps unusable");

	/* A buffer in the new part. */
	shm.pool = &pool;
	shm.offset = 4096U;
	shm.width = 64U;
	shm.height = 16U;
	shm.stride = 64U * 4U;
	shm.format = KWL_SHM_ARGB8888;
	image = calloc(16U, 64U * 4U);
	need(image != NULL, "resize");
	error = pool_copy_rows(&shm, 0, 16, image, 64U * 4U);
	need(error == 0, "resize copy");
	need(image[0] == file_byte(4096U), "resize copy");
	need(image[64U * 4U * 16U - 1U] == file_byte(8191U), "resize copy");

	/* The case is done with. */
	free(image);
	pool_done(&pool);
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

/*
 * Runs signal_child(kind) in a child and checks that it ends by expected_signal,
 * or, when that is 0, exits with expected_status.
 */
static void
signal_case(
	const char *name,
	int kind,
	int expected_signal,
	int expected_status)
{
	pid_t child;
	pid_t waited;
	int status;

	/* The child, which ends by a signal or an exit of its own. */
	child = fork();
	if (child == 0) {
		signal_child(kind);
		_exit(1);
	}
	need(child > 0, name);
	if (child <= 0)
		return;
	waited = waitpid(child, &status, 0);
	need(waited == child, name);

	/* How it ended. */
	if (expected_signal != 0)
		need(WIFSIGNALED(status) && WTERMSIG(status) == expected_signal, name);
	else
		need(WIFEXITED(status) && WEXITSTATUS(status) == expected_status, name);
}

/*
 * A process with the guard open and no copy under way: kind 0 reads a mapping
 * past its file's end, 1 sends itself SIGBUS, 2 reads as 0 with a handler of
 * its own set before the guard.
 */
static void
signal_child(
	int kind)
{
	const volatile unsigned char *map;
	unsigned char byte;
	int descriptor;

	/* A child that does not end ends by this. */
	(void)alarm(10U);

	/* The former action: the default, or a handler of its own. */
	(void)signal(SIGBUS, SIG_DFL);
	(void)signal(SIGSEGV, SIG_DFL);
	if (kind == 2)
		(void)signal(SIGBUS, fault_own);
	kwl_shm_guard_open(1024U);
	if (shm_spare_fd < 0)
		_exit(3);

	/* The signal sent. */
	if (kind == 1) {
		(void)raise(SIGBUS);
		_exit(4);
	}

	/* The read past the end of an empty file. */
	descriptor = memfd_create("empty", 0);
	if (descriptor < 0)
		_exit(5);
	map = mmap(NULL, 4096U, PROT_READ, MAP_SHARED, descriptor, 0);
	if (map == MAP_FAILED)
		_exit(6);
	byte = map[0];
	_exit(7 + byte);
}

/* A handler the program had before the guard. */
static void
fault_own(
	int number)
{
	(void)number;
	_exit(42);
}

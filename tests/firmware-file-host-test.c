/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the firmware file functions of src/kern/vfs/file.c on the host.
 *
 * The tail of file.c that holds kern_firmware_file_open(), _pread(), _close()
 * and _read() is compiled as it is (tests/firmware-file-host-test.sh cuts it
 * out and passes its path in FIRMWARE_TEST_SOURCE).  What it calls outside
 * that tail -- the root mount, the working directory, the open, the content
 * lease and the allocator -- is replaced here by stubs that can be told to
 * fail and that count what they were asked.
 *
 * The file the stubs serve is made of bytes whose value is a rule of this
 * test, byte(i) = (i * 7 + 3) mod 256, so an expected image is computed
 * here without calling the code under test.  Each case states its expected
 * value from the contract in kern/firmware-file.h.
 *
 * Build and run: sh tests/firmware-file-host-test.sh
 * The last line is "firmware-file-host-test: PASS".
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kern/file.h"
#include "kern/firmware-file.h"
#include "kern/kcrt.h"
#include "kern/kmem.h"
#include "kern/mount.h"
#include "kern/namei.h"
#include <uapi/errno.h>
#include <uapi/fcntl.h>

#ifndef FIRMWARE_TEST_SOURCE
#error FIRMWARE_TEST_SOURCE names the extracted tail of file.c
#endif

/*
 * What the stubs are told, and what they saw.  A case sets the first group
 * and reads the second.
 */
static struct mount stub_mount;
static struct inode stub_root_inode;
static int stub_have_root;
static int stub_open_error;
static int stub_lease_error;
static int stub_close_error;
static long stub_size;
static unsigned stub_chunk;
static int stub_pread_error;
static unsigned stub_pread_error_call;
static unsigned stub_eof_call;
static int stub_overlong;
static unsigned stub_malloc_fail_call;

static unsigned seen_open_calls;
static char seen_path[128];
static int seen_open_flags;
static struct mount *seen_cwd_mount;
static unsigned seen_cwd_destroy;
static unsigned seen_mount_release;
static unsigned seen_lease_end;
static unsigned seen_close;
static unsigned seen_pread_calls;
static size_t seen_pread_length;
static unsigned seen_malloc_calls;
static int live_allocations;
static struct file stub_file;

/* The byte the stub file holds at a position: this test's own rule. */
static unsigned char
expected_byte(size_t position)
{
	return (unsigned char)((position * 7U + 3U) & 0xFFU);
}

struct mount *
mount_root_get_ref(void)
{
	if (!stub_have_root)
		return NULL;
	return &stub_mount;
}

void
mount_release(struct mount *mount)
{
	(void)mount;
	seen_mount_release++;
}

void
path_init(struct path *path)
{
	path->p_mount = NULL;
	path->p_inode = NULL;
}

void
path_set(struct path *path, struct mount *mount, struct inode *inode)
{
	path->p_mount = mount;
	path->p_inode = inode;
}

void
path_release(struct path *path)
{
	(void)path;
}

int
cwdinfo_init(struct cwdinfo *context, const struct path *root)
{
	memset(context, 0, sizeof(*context));
	context->root = *root;
	seen_cwd_mount = root->p_mount;
	return 0;
}

void
cwdinfo_destroy(struct cwdinfo *context)
{
	(void)context;
	seen_cwd_destroy++;
}

int
file_openat(struct cwdinfo *context, const char *path, int flags, mode_t mode, struct file **result)
{
	(void)context;
	(void)mode;
	seen_open_calls++;
	snprintf(seen_path, sizeof(seen_path), "%s", path);
	seen_open_flags = flags;
	if (stub_open_error != 0)
		return stub_open_error;
	*result = &stub_file;
	return 0;
}

int
file_close(struct file *file)
{
	(void)file;
	seen_close++;
	return stub_close_error;
}

int
file_content_lease_begin(struct file *file, struct file_content_lease *lease)
{
	(void)file;
	memset(lease, 0, sizeof(*lease));
	if (stub_lease_error != 0)
		return stub_lease_error;
	lease->size = stub_size;
	return 0;
}

void
file_content_lease_end(struct file_content_lease *lease)
{
	(void)lease;
	seen_lease_end++;
}

/* Serves at most stub_chunk bytes a call, from the rule, and can fail or end early. */
ssize_t
file_content_lease_pread(struct file_content_lease *lease, void *buffer, size_t length, off_t offset)
{
	unsigned char *bytes;
	size_t count;
	size_t i;

	seen_pread_calls++;
	seen_pread_length = length;
	if (stub_pread_error != 0 && seen_pread_calls == stub_pread_error_call)
		return stub_pread_error;
	if (stub_eof_call != 0 && seen_pread_calls >= stub_eof_call)
		return 0;
	if (stub_overlong)
		return (ssize_t)length + 1;
	count = length;
	if (count > stub_chunk)
		count = stub_chunk;
	if ((long)offset + (long)count > lease->size)
		count = (size_t)(lease->size - (long)offset);
	bytes = buffer;
	for (i = 0; i < count; i++)
		bytes[i] = expected_byte((size_t)offset + i);
	return (ssize_t)count;
}

void *
kern_malloc(size_t size)
{
	seen_malloc_calls++;
	if (stub_malloc_fail_call != 0 && seen_malloc_calls == stub_malloc_fail_call)
		return NULL;
	live_allocations++;
	return calloc(1, size == 0 ? 1 : size);
}

void
kern_free(void *pointer)
{
	if (pointer == NULL)
		return;
	live_allocations--;
	free(pointer);
}

static int firmware_file_finish(struct kern_firmware_file *file);

#include FIRMWARE_TEST_SOURCE

static int failures;

static void
check(int condition, const char *what)
{
	if (!condition) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* Puts the stubs in the state of a mounted root and a 10-byte file served 4 bytes a call. */
static void
reset(void)
{
	memset(&stub_mount, 0, sizeof(stub_mount));
	stub_mount.m_root = &stub_root_inode;
	stub_have_root = 1;
	stub_open_error = 0;
	stub_lease_error = 0;
	stub_close_error = 0;
	stub_size = 10;
	stub_chunk = 4;
	stub_pread_error = 0;
	stub_pread_error_call = 0;
	stub_eof_call = 0;
	stub_overlong = 0;
	stub_malloc_fail_call = 0;
	seen_open_calls = 0;
	seen_path[0] = '\0';
	seen_open_flags = -1;
	seen_cwd_mount = NULL;
	seen_cwd_destroy = 0;
	seen_mount_release = 0;
	seen_lease_end = 0;
	seen_close = 0;
	seen_pread_calls = 0;
	seen_pread_length = 0;
	seen_malloc_calls = 0;
	live_allocations = 0;
}

/* Compares an image with the rule over its first count bytes. */
static int
image_matches(const void *image, size_t count)
{
	const unsigned char *bytes;
	size_t i;

	bytes = image;
	for (i = 0; i < count; i++) {
		if (bytes[i] != expected_byte(i))
			return 0;
	}
	return 1;
}

/* An open refuses what the contract refuses, and touches nothing when it does. */
static void
test_open_refusals(void)
{
	struct kern_firmware_file *file;
	uint64_t size;

	reset();
	file = (struct kern_firmware_file *)1;
	size = 99;

	/* Missing arguments are EINVAL. */
	check(kern_firmware_file_open(NULL, 0, &file, &size) == EINVAL, "NULL path is EINVAL");
	check(kern_firmware_file_open("/a", 0, NULL, &size) == EINVAL, "NULL result is EINVAL");
	check(kern_firmware_file_open("/a", 0, &file, NULL) == EINVAL, "NULL size is EINVAL");

	/* A flag other than NOFOLLOW is EINVAL, and the outputs are emptied once they can be. */
	check(kern_firmware_file_open("/a", 0x4U, &file, &size) == EINVAL, "unknown flag is EINVAL");
	check(file == NULL && size == 0, "a refused flag empties the outputs");
	check(kern_firmware_file_open("/a", KERN_FIRMWARE_FILE_EXACT, &file, &size) == EINVAL, "EXACT is not an open flag");

	/* A relative path is EINVAL. */
	check(kern_firmware_file_open("lib/a", 0, &file, &size) == EINVAL, "relative path is EINVAL");
	check(kern_firmware_file_open("", 0, &file, &size) == EINVAL, "empty path is EINVAL");
	check(seen_open_calls == 0, "no refusal reaches the file system");
	check(live_allocations == 0, "no refusal allocates");
}

/* Without a mounted root every open is ENOENT. */
static void
test_open_no_root(void)
{
	struct kern_firmware_file *file;
	uint64_t size;

	reset();
	stub_have_root = 0;
	file = (struct kern_firmware_file *)1;
	size = 99;

	check(kern_firmware_file_open("/lib/firmware/x", 0, &file, &size) == ENOENT, "no root is ENOENT");
	check(file == NULL && size == 0, "no root empties the outputs");
	check(seen_open_calls == 0, "no root never opens");
}

/* An open roots its own directory at the mount, passes the path and flags, and reports the size. */
static void
test_open_and_close(void)
{
	struct kern_firmware_file *file;
	uint64_t size;
	int error;

	/* Without NOFOLLOW the open is a plain read-only open. */
	reset();
	error = kern_firmware_file_open("/lib/firmware/x", 0, &file, &size);
	check(error == 0, "open succeeds");
	check(file != NULL, "open gives a handle");
	check(size == 10, "open reports the leased size");
	check(strcmp(seen_path, "/lib/firmware/x") == 0, "the path is passed as given");
	check(seen_open_flags == O_RDONLY, "plain open is read-only");
	check(seen_cwd_mount == &stub_mount, "the directory is rooted at the mounted root");
	check(seen_cwd_destroy == 1, "the directory is dropped once the open is made");
	check(seen_mount_release == 1, "the root reference is given back");
	check(seen_close == 0, "an open file is not closed yet");
	check(live_allocations == 1, "the handle is one allocation");
	kern_firmware_file_close(file);
	check(seen_lease_end == 1, "close ends the lease");
	check(seen_close == 1, "close closes the file");
	check(live_allocations == 0, "close frees the handle");

	/* With NOFOLLOW the open refuses a final link. */
	reset();
	error = kern_firmware_file_open("/lib/firmware/x", KERN_FIRMWARE_FILE_NOFOLLOW, &file, &size);
	check(error == 0, "NOFOLLOW open succeeds");
	check(seen_open_flags == (O_RDONLY | O_NOFOLLOW), "NOFOLLOW is passed on");
	kern_firmware_file_close(file);

	/* Closing nothing does nothing. */
	reset();
	kern_firmware_file_close(NULL);
	check(seen_close == 0 && seen_lease_end == 0, "close of NULL does nothing");
}

/* The open's failures give back everything they took. */
static void
test_open_failures(void)
{
	struct kern_firmware_file *file;
	uint64_t size;

	/* A file that cannot be opened is reported as it is; nothing is left. */
	reset();
	stub_open_error = ELOOP;
	check(kern_firmware_file_open("/x", 0, &file, &size) == ELOOP, "open error is returned");
	check(file == NULL && size == 0, "open error empties the outputs");
	check(seen_close == 0, "a file that never opened is not closed");
	check(live_allocations == 0, "open error frees the handle");
	check(seen_cwd_destroy == 1, "open error still drops the directory");

	/* A file that cannot be leased is closed and reported. */
	reset();
	stub_lease_error = EOPNOTSUPP;
	check(kern_firmware_file_open("/x", 0, &file, &size) == EOPNOTSUPP, "lease error is returned");
	check(file == NULL && size == 0, "lease error empties the outputs");
	check(seen_close == 1, "a leaseless file is closed");
	check(seen_lease_end == 0, "a lease that did not begin is not ended");
	check(live_allocations == 0, "lease error frees the handle");

	/* A handle that cannot be allocated is ENOMEM and nothing is opened. */
	reset();
	stub_malloc_fail_call = 1;
	check(kern_firmware_file_open("/x", 0, &file, &size) == ENOMEM, "allocation failure is ENOMEM");
	check(seen_open_calls == 0, "no allocation, no open");
	check(seen_cwd_destroy == 1, "allocation failure drops the directory");

	/* A negative leased size is not a file. */
	reset();
	stub_size = -1;
	check(kern_firmware_file_open("/x", 0, &file, &size) == EIO, "negative size is EIO");
	check(seen_lease_end == 1 && seen_close == 1, "negative size ends the lease and closes");
	check(live_allocations == 0, "negative size frees the handle");
}

/* A read stays inside the size fixed at the open. */
static void
test_pread(void)
{
	struct kern_firmware_file *file;
	unsigned char buffer[32];
	uint64_t size;
	ssize_t count;

	reset();
	check(kern_firmware_file_open("/x", 0, &file, &size) == 0, "open for pread");

	/* A read inside the file gives what the stub gives. */
	memset(buffer, 0, sizeof(buffer));
	count = kern_firmware_file_pread(file, buffer, 4, 2);
	check(count == 4, "read of 4 at 2 gives 4");
	check(buffer[0] == expected_byte(2) && buffer[3] == expected_byte(5), "read gives the bytes at the offset");

	/* A read past the end is cut to the 2 bytes left at offset 8. */
	seen_pread_length = 0;
	count = kern_firmware_file_pread(file, buffer, 100, 8);
	check(count == 2, "read of 100 at 8 gives the 2 left");
	check(seen_pread_length == 2, "the request to the file is cut to the size");

	/* A read at or after the end gives 0 and does not ask the file. */
	seen_pread_calls = 0;
	check(kern_firmware_file_pread(file, buffer, 4, 10) == 0, "read at the size gives 0");
	check(kern_firmware_file_pread(file, buffer, 4, 1000) == 0, "read past the size gives 0");
	check(kern_firmware_file_pread(file, buffer, 4, (uint64_t)1 << 63) == 0, "a huge offset gives 0");
	check(kern_firmware_file_pread(file, buffer, 0, 3) == 0, "a length of 0 gives 0");
	check(seen_pread_calls == 0, "none of those asks the file");

	/* Bad arguments. */
	check(kern_firmware_file_pread(NULL, buffer, 4, 0) == -EINVAL, "no handle is -EINVAL");
	check(kern_firmware_file_pread(file, NULL, 4, 0) == -EINVAL, "no buffer is -EINVAL");

	/* A failing file and an over-long answer. */
	stub_pread_error = -EBUSY;
	stub_pread_error_call = seen_pread_calls + 1;
	check(kern_firmware_file_pread(file, buffer, 4, 0) == -EBUSY, "the file's error is returned");
	stub_pread_error = 0;
	stub_overlong = 1;
	check(kern_firmware_file_pread(file, buffer, 4, 0) == -EIO, "an over-long read is -EIO");
	stub_overlong = 0;

	kern_firmware_file_close(file);
	check(live_allocations == 0, "pread test leaves nothing allocated");
}

/* A whole read gives the bytes, or nothing and no leak. */
static void
test_read(void)
{
	void *image;
	size_t size;
	int error;

	/* A 10-byte file read 4 bytes at a time: 4 + 4 + 2 is 3 calls. */
	reset();
	error = kern_firmware_file_read("/x", 0, 100, &image, &size);
	check(error == 0, "whole read succeeds");
	check(size == 10, "whole read gives the size");
	check(image != NULL && image_matches(image, 10), "whole read gives the bytes");
	check(seen_pread_calls == 3, "4-byte chunks take 3 reads for 10 bytes");
	check(seen_lease_end == 1 && seen_close == 1, "the read closes what it opened");
	check(live_allocations == 1, "only the image stays allocated");
	kern_free(image);
	check(live_allocations == 0, "freeing the image leaves nothing");

	/* The limit is inclusive: a file of exactly max_size is read. */
	reset();
	error = kern_firmware_file_read("/x", 0, 10, &image, &size);
	check(error == 0 && size == 10, "a file of max_size is read");
	kern_free(image);

	/* One byte over the limit is EFBIG with nothing left. */
	reset();
	error = kern_firmware_file_read("/x", 0, 9, &image, &size);
	check(error == EFBIG, "a file over max_size is EFBIG");
	check(image == NULL && size == 0, "EFBIG empties the outputs");
	check(seen_pread_calls == 0, "EFBIG reads nothing");
	check(seen_close == 1 && live_allocations == 0, "EFBIG closes and leaks nothing");

	/* An empty file is EINVAL. */
	reset();
	stub_size = 0;
	error = kern_firmware_file_read("/x", 0, 9, &image, &size);
	check(error == EINVAL, "an empty file is EINVAL");
	check(seen_close == 1 && live_allocations == 0, "an empty file closes and leaks nothing");

	/* A limit of 0 is EINVAL and never opens. */
	reset();
	check(kern_firmware_file_read("/x", 0, 0, &image, &size) == EINVAL, "max_size 0 is EINVAL");
	check(seen_open_calls == 0, "max_size 0 does not open");

	/* A flag the read does not know is EINVAL; so are missing arguments. */
	reset();
	check(kern_firmware_file_read("/x", 0x8U, 10, &image, &size) == EINVAL, "unknown flag is EINVAL");
	check(kern_firmware_file_read(NULL, 0, 10, &image, &size) == EINVAL, "NULL path is EINVAL");
	check(kern_firmware_file_read("/x", 0, 10, NULL, &size) == EINVAL, "NULL image is EINVAL");
	check(kern_firmware_file_read("/x", 0, 10, &image, NULL) == EINVAL, "NULL size is EINVAL");
	check(seen_open_calls == 0, "refusals do not open");

	/* No root is ENOENT with the outputs emptied. */
	reset();
	stub_have_root = 0;
	image = (void *)1;
	size = 5;
	check(kern_firmware_file_read("/x", 0, 10, &image, &size) == ENOENT, "no root is ENOENT");
	check(image == NULL && size == 0, "no root empties the outputs");
}

/* EXACT accepts only the size asked for, whatever its direction. */
static void
test_read_exact(void)
{
	void *image;
	size_t size;
	int error;

	/* Exactly 10 for a 10-byte file is read, and NOFOLLOW goes through. */
	reset();
	error = kern_firmware_file_read("/x", KERN_FIRMWARE_FILE_EXACT | KERN_FIRMWARE_FILE_NOFOLLOW, 10, &image, &size);
	check(error == 0 && size == 10 && image_matches(image, 10), "exact size is read");
	check(seen_open_flags == (O_RDONLY | O_NOFOLLOW), "NOFOLLOW reaches the open");
	kern_free(image);

	/* EXACT is not passed to the open as a flag of the file. */
	reset();
	error = kern_firmware_file_read("/x", KERN_FIRMWARE_FILE_EXACT, 10, &image, &size);
	check(error == 0 && seen_open_flags == O_RDONLY, "EXACT alone opens plainly");
	kern_free(image);

	/* A larger limit is not an exact match: EINVAL (a file of 10 for 11). */
	reset();
	error = kern_firmware_file_read("/x", KERN_FIRMWARE_FILE_EXACT, 11, &image, &size);
	check(error == EINVAL, "a smaller file than asked is EINVAL");
	check(image == NULL && size == 0, "EXACT mismatch empties the outputs");
	check(seen_pread_calls == 0 && live_allocations == 0, "EXACT mismatch reads and leaks nothing");

	/* A smaller limit is EINVAL, not EFBIG (a file of 10 for 9). */
	reset();
	error = kern_firmware_file_read("/x", KERN_FIRMWARE_FILE_EXACT, 9, &image, &size);
	check(error == EINVAL, "a larger file than asked is EINVAL under EXACT");

	/* An empty file is EINVAL under EXACT too. */
	reset();
	stub_size = 0;
	error = kern_firmware_file_read("/x", KERN_FIRMWARE_FILE_EXACT, 5, &image, &size);
	check(error == EINVAL, "an empty file is EINVAL under EXACT");
}

/* The read's failures after the open all give back the buffer and the file. */
static void
test_read_failures(void)
{
	void *image;
	size_t size;
	int error;

	/* The file ends early: the third call, at 8, returns 0 for a 10-byte file. */
	reset();
	stub_eof_call = 3;
	error = kern_firmware_file_read("/x", 0, 100, &image, &size);
	check(error == EIO, "a file that ends early is EIO");
	check(image == NULL && size == 0, "a short read empties the outputs");
	check(seen_close == 1 && seen_lease_end == 1 && live_allocations == 0, "a short read closes and frees");

	/* A read longer than asked is EIO. */
	reset();
	stub_overlong = 1;
	error = kern_firmware_file_read("/x", 0, 100, &image, &size);
	check(error == EIO, "an over-long read is EIO");
	check(live_allocations == 0, "an over-long read frees");

	/* A failing read returns the file's error, not EIO. */
	reset();
	stub_pread_error = -EBUSY;
	stub_pread_error_call = 2;
	error = kern_firmware_file_read("/x", 0, 100, &image, &size);
	check(error == EBUSY, "the file's read error is returned");
	check(seen_close == 1 && live_allocations == 0, "a read error closes and frees");

	/* The buffer's allocation fails: the second allocation, after the handle's. */
	reset();
	stub_malloc_fail_call = 2;
	error = kern_firmware_file_read("/x", 0, 100, &image, &size);
	check(error == ENOMEM, "buffer allocation failure is ENOMEM");
	check(seen_close == 1 && live_allocations == 0, "ENOMEM closes and leaks nothing");

	/* A failed close refuses a good read, with its error, and frees the buffer. */
	reset();
	stub_close_error = EIO;
	error = kern_firmware_file_read("/x", 0, 100, &image, &size);
	check(error == EIO, "a failed close is its errno");
	check(image == NULL && size == 0, "a failed close empties the outputs");
	check(live_allocations == 0, "a failed close frees the buffer");

	/* A read error wins over a close error. */
	reset();
	stub_close_error = EIO;
	stub_pread_error = -EBUSY;
	stub_pread_error_call = 1;
	error = kern_firmware_file_read("/x", 0, 100, &image, &size);
	check(error == EBUSY, "the read error is kept over the close error");
}

int
main(void)
{
	test_open_refusals();
	test_open_no_root();
	test_open_and_close();
	test_open_failures();
	test_pread();
	test_read();
	test_read_exact();
	test_read_failures();

	if (failures != 0) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}

	printf("firmware-file-host-test: PASS\n");
	return 0;
}

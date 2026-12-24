/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of small fixes in the C library: fgets, remove, strdup, fileno,
 * reallocf, ftok, mbrtoc32, c32rtomb and getspnam_r.
 *
 * tests/libc-small-fixes-host-test.sh cuts each function out of its source
 * file in src/libc and includes it here with its name changed to
 * zed_<name>, over the zedBSD stream structure (src/libc/stdio-internal.h).
 * What the functions call (the system calls, getc, the heap) is replaced by
 * the stand-ins below, so that the host's C library is left alone and each
 * result can be set by the test.  The expected values come from POSIX and
 * the C standard, not from what the code returns.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <shadow.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <uchar.h>
#include <unistd.h>
#include <wchar.h>

#include "stdio-internal.h"

#undef getc
#undef feof
#undef ferror
#undef fileno
#define FILE struct __stdio_file
#define fgets zed_fgets
#define getc zed_getc
#define feof zed_feof
#define fileno zed_fileno
#define remove zed_remove
#define unlink zed_unlink
#define rmdir zed_rmdir
#define lstat zed_lstat
#define strdup zed_strdup
#define reallocf zed_reallocf
#define realloc zed_realloc
#define free zed_free
#define ftok zed_ftok
#define mbrtoc32 zed_mbrtoc32
#define c32rtomb zed_c32rtomb
#define getspnam_r zed_getspnam_r
#define fopen zed_fopen
#define fclose zed_fclose
#define ferror zed_ferror
#define funopen zed_funopen
#define fmemopen zed_fmemopen
#define open_memstream zed_open_memstream
#define open_wmemstream zed_open_wmemstream
#define heap_strdup_active zed_heap_strdup_active

#define ACCOUNT_LINE_MAX 512

/* How many checks failed. */
static int failures;

#define CHECK(cond)							\
	do {								\
		if (!(cond)) {						\
			printf("FAIL line %d: %s\n", __LINE__, #cond);	\
			failures++;					\
		}							\
	} while (0)

/* Stand-ins for what the functions under test call. */
static int zed_getc(FILE *stream);
static int zed_ferror(FILE *stream);
static int zed_feof(FILE *stream);
static void stream_enter(FILE *stream, int *cancel_state);
static void stream_leave(FILE *stream, int cancel_state);
static void stream_register(FILE *stream);
static int zed_unlink(const char *path);
static int zed_rmdir(const char *path);
static int zed_lstat(const char *path, struct stat *status);
static char *zed_heap_strdup_active(const char *string);
static void *zed_realloc(void *pointer, size_t size);
static void zed_free(void *pointer);
static FILE *zed_fopen(const char *path, const char *mode);
int zed_fclose(FILE *stream);
int zed_setvbuf(FILE *stream, char *buffer, int mode, size_t size);
int zed_fseek(FILE *stream, long offset, int whence);
int zed_fwide(FILE *stream, int mode);
static int shadow_parse(const char *line, struct spwd *entry, char *buffer, size_t size);
extern void *__libc_internal_mbstate(unsigned which);
FILE *zed_funopen(const void *, int (*)(void *, char *, int), int (*)(void *, const char *, int), fpos_t (*)(void *, fpos_t, int), int (*)(void *));
FILE *zed_fmemopen(void *, size_t, const char *);
FILE *zed_open_memstream(char **, size_t *);
FILE *zed_open_wmemstream(wchar_t **, size_t *);

#include FUNCTIONS_INC

/* The names the stand-ins below and the test itself take from the host. */
#undef realloc
#undef free
#undef unlink
#undef rmdir
#undef lstat
#undef remove

/* A string a stream reads from. */
struct source {
	const char *at;
};

static int enter_count;
static int leave_count;

static int
zed_getc(FILE *stream)
{
	struct source *source;

	source = stream->context;
	return *source->at != '\0' ? (unsigned char)*source->at++ : EOF;
}

static int
zed_ferror(FILE *stream)
{
	return stream->error;
}

static int
zed_feof(FILE *stream)
{
	struct source *source;

	/* The string has ended when there is nothing left of it. */
	source = stream->context;
	return *source->at == '\0';
}

static void
stream_enter(FILE *stream, int *cancel_state)
{
	(void)stream;
	*cancel_state = 0;
	enter_count++;
}

static void
stream_leave(FILE *stream, int cancel_state)
{
	(void)stream;
	(void)cancel_state;
	leave_count++;
}

static void
stream_register(FILE *stream)
{
	(void)stream;
}

/* Makes a stream that reads a string. */
static FILE *
string_stream(struct source *source, const char *text)
{
	FILE *stream;

	source->at = text;
	stream = calloc(1, sizeof(*stream));
	CHECK(stream != NULL);
	stream->context = source;
	return stream;
}

/* What the system call stand-ins of remove do. */
static int unlink_error;	/* errno of a failing unlink, 0 for success */
static int rmdir_error;
static int rmdir_calls;
static int lstat_calls;
static int lstat_fails;
static mode_t lstat_mode;

static int
zed_unlink(const char *path)
{
	(void)path;
	if (unlink_error != 0) {
		errno = unlink_error;
		return -1;
	}
	return 0;
}

static int
zed_rmdir(const char *path)
{
	(void)path;
	rmdir_calls++;
	if (rmdir_error != 0) {
		errno = rmdir_error;
		return -1;
	}
	return 0;
}

/* Changes errno on purpose, as any system call may. */
static int
zed_lstat(const char *path, struct stat *status)
{
	(void)path;
	lstat_calls++;
	errno = ENOENT;
	if (lstat_fails)
		return -1;
	memset(status, 0, sizeof(*status));
	status->st_mode = lstat_mode;
	return 0;
}

/* What the heap stand-in of strdup does. */
static int strdup_fails;

static char *
zed_heap_strdup_active(const char *string)
{
	char *copy;
	size_t length;

	if (string == NULL || strdup_fails)
		return NULL;
	length = strlen(string) + 1U;
	copy = malloc(length);
	if (copy != NULL)
		memcpy(copy, string, length);
	return copy;
}

/* What the allocator stand-ins of reallocf do. */
static int realloc_fails;
static int free_calls;

static void *
zed_realloc(void *pointer, size_t size)
{
	void *result;

	if (realloc_fails)
		return NULL;

	/* The size 0 of zedBSD's realloc releases the block and returns a minimal one. */
	if (size == 0) {
		free(pointer);
		return malloc(1);
	}
	result = realloc(pointer, size);
	return result;
}

static void
zed_free(void *pointer)
{
	free_calls++;
	free(pointer);
}

/* What account.c's file reading stand-ins do. */
static const char *shadow_text;
static struct source shadow_source;

static FILE *
zed_fopen(const char *path, const char *mode)
{
	FILE *stream;

	(void)path;
	(void)mode;
	if (shadow_text == NULL) {
		errno = ENOENT;
		return NULL;
	}
	shadow_source.at = shadow_text;
	stream = calloc(1, sizeof(*stream));
	if (stream != NULL)
		stream->context = &shadow_source;
	return stream;
}

int
zed_fclose(FILE *stream)
{
	if (stream->cookie_close != NULL)
		(void)stream->cookie_close(stream->context);
	free(stream);
	return 0;
}

/* The errno of the zedBSD headers is the host's. */
int *
__libc_errno_location(void)
{
	return &errno;
}

/* The stream functions memstream.c calls, which do nothing here. */
int
zed_setvbuf(FILE *stream, char *buffer, int mode, size_t size)
{
	(void)stream;
	(void)buffer;
	(void)mode;
	(void)size;
	return 0;
}

int
zed_fseek(FILE *stream, long offset, int whence)
{
	(void)stream;
	(void)offset;
	(void)whence;
	return 0;
}

int
zed_fwide(FILE *stream, int mode)
{
	(void)stream;
	return mode;
}

/* Copies the name up to the first colon and fails for a line that starts with "bad". */
static int
shadow_parse(const char *line, struct spwd *entry, char *buffer, size_t size)
{
	size_t length;

	if (strncmp(line, "bad", 3) == 0)
		return EINVAL;
	length = strcspn(line, ":");
	if (length + 1U > size)
		return ERANGE;
	memcpy(buffer, line, length);
	buffer[length] = '\0';
	memset(entry, 0, sizeof(*entry));
	entry->sp_namp = buffer;
	return 0;
}

/* The states mbrtoc32 and c32rtomb keep, and which ones they asked for. */
static mbstate_t states[4];
static unsigned asked_mask;

void *
__libc_internal_mbstate(unsigned which)
{
	asked_mask |= 1U << which;
	return which < 4U ? &states[which] : NULL;
}

/* Reads a stream with fgets in the sizes given. */
static void
test_fgets(void)
{
	struct source source;
	FILE *stream;
	char buffer[16];
	char one[1];
	char *result;

	stream = string_stream(&source, "ab\ncdef");

	/* A buffer of one byte holds the empty string and reads nothing. */
	one[0] = 'x';
	result = zed_fgets(one, 1, stream);
	CHECK(result == one);
	CHECK(one[0] == '\0');
	CHECK(zed_getc(stream) == 'a');
	source.at = "ab\ncdef";

	/* A line is cut at the newline, which is kept. */
	result = zed_fgets(buffer, (int)sizeof(buffer), stream);
	CHECK(result == buffer);
	CHECK(strcmp(buffer, "ab\n") == 0);

	/* A buffer of three bytes takes two characters. */
	result = zed_fgets(buffer, 3, stream);
	CHECK(result == buffer);
	CHECK(strcmp(buffer, "cd") == 0);

	/* The rest comes without a newline. */
	result = zed_fgets(buffer, (int)sizeof(buffer), stream);
	CHECK(result == buffer);
	CHECK(strcmp(buffer, "ef") == 0);

	/* At the end of the input no character is read: NULL. */
	buffer[0] = 'x';
	result = zed_fgets(buffer, (int)sizeof(buffer), stream);
	CHECK(result == NULL);
	CHECK(buffer[0] == 'x');
	result = zed_fgets(buffer, 2, stream);
	CHECK(result == NULL);

	/* Arguments that cannot work. */
	CHECK(zed_fgets(buffer, 0, stream) == NULL);
	CHECK(zed_fgets(buffer, -1, stream) == NULL);
	CHECK(zed_fgets(NULL, 4, stream) == NULL);
	CHECK(zed_fgets(buffer, 4, NULL) == NULL);

	/* The stream was entered and left the same number of times. */
	CHECK(enter_count == leave_count);
	free(stream);
}

/* Runs remove over the outcomes of unlink, lstat and rmdir. */
static void
run_remove(int unlink_errno, int stat_fails, mode_t mode, int rmdir_errno,
	   int *result, int *error)
{
	unlink_error = unlink_errno;
	lstat_fails = stat_fails;
	lstat_mode = mode;
	rmdir_error = rmdir_errno;
	rmdir_calls = 0;
	lstat_calls = 0;
	errno = 0;
	*result = zed_remove("x");
	*error = errno;
}

static void
test_remove(void)
{
	int result;
	int error;

	/* A file that unlink removes needs nothing else. */
	run_remove(0, 0, S_IFREG, 0, &result, &error);
	CHECK(result == 0);
	CHECK(lstat_calls == 0 && rmdir_calls == 0);

	/* A directory that unlink refuses is removed with rmdir (EPERM, EISDIR). */
	run_remove(EPERM, 0, S_IFDIR, 0, &result, &error);
	CHECK(result == 0);
	CHECK(rmdir_calls == 1);
	run_remove(EISDIR, 0, S_IFDIR, 0, &result, &error);
	CHECK(result == 0);
	CHECK(rmdir_calls == 1);

	/* The error of rmdir is the error of remove when rmdir fails. */
	run_remove(EISDIR, 0, S_IFDIR, ENOTEMPTY, &result, &error);
	CHECK(result == -1);
	CHECK(error == ENOTEMPTY);

	/* A file unlink refuses with EPERM is not a directory: its own error stays. */
	run_remove(EPERM, 0, S_IFREG, ENOTDIR, &result, &error);
	CHECK(result == -1);
	CHECK(error == EPERM);
	CHECK(rmdir_calls == 0);

	/* The same when lstat fails. */
	run_remove(EPERM, 1, 0, 0, &result, &error);
	CHECK(result == -1);
	CHECK(error == EPERM);
	CHECK(rmdir_calls == 0);

	/* Other errors of unlink are not retried and keep their errno. */
	run_remove(ENOENT, 0, S_IFDIR, 0, &result, &error);
	CHECK(result == -1 && error == ENOENT);
	CHECK(lstat_calls == 0 && rmdir_calls == 0);
	run_remove(EACCES, 0, S_IFDIR, 0, &result, &error);
	CHECK(result == -1 && error == EACCES);
	CHECK(lstat_calls == 0 && rmdir_calls == 0);
	run_remove(EBUSY, 0, S_IFREG, 0, &result, &error);
	CHECK(result == -1 && error == EBUSY);
	CHECK(rmdir_calls == 0);
	unlink_error = 0;
}

static void
test_strdup(void)
{
	char *copy;

	/* The copy is equal and errno is not touched. */
	errno = EINTR;
	copy = zed_strdup("abc");
	CHECK(copy != NULL && strcmp(copy, "abc") == 0);
	CHECK(errno == EINTR);
	free(copy);

	/* An allocation that fails is ENOMEM. */
	strdup_fails = 1;
	errno = 0;
	copy = zed_strdup("abc");
	CHECK(copy == NULL);
	CHECK(errno == ENOMEM);
	strdup_fails = 0;

	/* A null argument is no memory failure. */
	errno = 0;
	copy = zed_strdup(NULL);
	CHECK(copy == NULL);
	CHECK(errno == 0);
}

/* fileno gives the descriptor of a stream on one and fails with EBADF for the others. */
static int
cookie_read(void *cookie, char *buffer, int count)
{
	(void)cookie;
	(void)buffer;
	(void)count;
	return 0;
}

static int
cookie_write(void *cookie, const char *buffer, int count)
{
	(void)cookie;
	(void)buffer;
	return count;
}

static fpos_t
cookie_seek(void *cookie, fpos_t offset, int whence)
{
	(void)cookie;
	(void)whence;
	return offset;
}

static int
cookie_close(void *cookie)
{
	(void)cookie;
	return 0;
}

static void
check_no_descriptor(FILE *stream, int line)
{
	int result;

	errno = 0;
	result = zed_fileno(stream);
	if (result != -1 || errno != EBADF) {
		printf("FAIL line %d: fileno gave %d, errno %d\n", line, result, errno);
		failures++;
	}
}

static void
test_fileno(void)
{
	FILE file;
	FILE *stream;
	char text[8];
	char *memory;
	size_t memory_size;
	wchar_t *wide;
	size_t wide_size;

	/* A stream on a descriptor gives the descriptor (context is the number plus one). */
	memset(&file, 0, sizeof(file));
	file.context = (void *)(intptr_t)(7 + 1);
	errno = 0;
	CHECK(zed_fileno(&file) == 7);
	CHECK(errno == 0);
	file.context = (void *)(intptr_t)(0 + 1);
	CHECK(zed_fileno(&file) == 0);

	/* No stream, and no descriptor behind it. */
	check_no_descriptor(NULL, __LINE__);
	file.context = NULL;
	check_no_descriptor(&file, __LINE__);

	/* A stream on functions, whichever function it has. */
	file.context = (void *)(intptr_t)(7 + 1);
	file.cookie_read = cookie_read;
	check_no_descriptor(&file, __LINE__);
	file.cookie_read = NULL;
	file.cookie_write = cookie_write;
	check_no_descriptor(&file, __LINE__);
	file.cookie_write = NULL;
	file.cookie_seek = cookie_seek;
	check_no_descriptor(&file, __LINE__);
	file.cookie_seek = NULL;
	file.cookie_close = cookie_close;
	check_no_descriptor(&file, __LINE__);

	/* The streams on memory are streams on functions. */
	strcpy(text, "abc");
	stream = zed_fmemopen(text, sizeof(text), "r");
	CHECK(stream != NULL);
	check_no_descriptor(stream, __LINE__);
	(void)zed_fclose(stream);
	stream = zed_fmemopen(NULL, 16, "w+");
	CHECK(stream != NULL);
	check_no_descriptor(stream, __LINE__);
	(void)zed_fclose(stream);
	stream = zed_open_memstream(&memory, &memory_size);
	CHECK(stream != NULL);
	check_no_descriptor(stream, __LINE__);
	(void)zed_fclose(stream);
	free(memory);
	stream = zed_open_wmemstream(&wide, &wide_size);
	CHECK(stream != NULL);
	check_no_descriptor(stream, __LINE__);
	(void)zed_fclose(stream);
	free(wide);

	/* funopen gives the same. */
	stream = zed_funopen(NULL, cookie_read, NULL, NULL, NULL);
	CHECK(stream != NULL);
	check_no_descriptor(stream, __LINE__);
	free(stream);
	stream = zed_funopen(NULL, NULL, cookie_write, NULL, cookie_close);
	CHECK(stream != NULL);
	check_no_descriptor(stream, __LINE__);
	free(stream);
}

/* realloc to size 0 leaves a block, and reallocf must not free the block twice. */
static void
test_reallocf(void)
{
	char *block;
	char *result;

	/* The block of realloc(p, 0) is released by realloc, so reallocf frees nothing more. */
	block = malloc(16);
	CHECK(block != NULL);
	free_calls = 0;
	result = zed_reallocf(block, 0);
	CHECK(result != NULL);
	CHECK(free_calls == 0);
	free(result);

	/* A growing realloc that fails frees the block. */
	block = malloc(16);
	CHECK(block != NULL);
	realloc_fails = 1;
	free_calls = 0;
	result = zed_reallocf(block, 32);
	CHECK(result == NULL);
	CHECK(free_calls == 1);

	/* A size 0 that fails leaves the block to the caller. */
	block = malloc(16);
	CHECK(block != NULL);
	free_calls = 0;
	result = zed_reallocf(block, 0);
	CHECK(result == NULL);
	CHECK(free_calls == 0);
	realloc_fails = 0;
	free(block);
}

/* The key is made of the project id, the device and the inode, in the 8, 8 and 16 bits the formula gives. */
static void
test_ftok(void)
{
	char path[256];
	const char *directory;
	struct stat status;
	int descriptor;
	int project;
	key_t key;
	uint32_t expected;
	uint32_t device_bits;
	uint32_t inode_bits;

	directory = getenv("TMPDIR");
	if (directory == NULL)
		directory = ".";
	snprintf(path, sizeof(path), "%s/ftok-XXXXXX", directory);
	descriptor = mkstemp(path);
	CHECK(descriptor >= 0);
	CHECK(stat(path, &status) == 0);
	device_bits = (uint32_t)(status.st_dev & 0xffU);
	inode_bits = (uint32_t)(status.st_ino & 0xffffU);

	/* Project ids from 0 to 0xff, including the ones whose top bit is set. */
	for (project = 0; project <= 0xff; project++) {
		key = zed_ftok(path, project);
		expected = (uint32_t)project << 24 | device_bits << 16 | inode_bits;
		CHECK((uint32_t)key == expected);
	}

	/* Only the low 8 bits of the project id count. */
	CHECK(zed_ftok(path, 0x1ff) == zed_ftok(path, 0xff));
	CHECK(zed_ftok(path, 0x41) == zed_ftok(path, 0x41));
	CHECK(zed_ftok(path, 0x41) != zed_ftok(path, 0x42));

	/* A path that does not exist. */
	CHECK(zed_ftok("/nonexistent-ftok-path", 1) == (key_t)-1);
	(void)close(descriptor);
	(void)unlink(path);
}

static void
test_mbrtoc32(void)
{
	mbstate_t state;
	char32_t out;
	wchar_t wide;
	char bytes[8];
	size_t result;

	CHECK(setlocale(LC_ALL, "C.UTF-8") != NULL);

	/* A null string pointer resets the state and stores nothing. */
	out = 0x1234;
	memset(&state, 0, sizeof(state));
	result = zed_mbrtoc32(&out, NULL, 1, &state);
	CHECK(result == 0);
	CHECK(out == 0x1234);

	/* An error or an incomplete character stores nothing. */
	out = 0x1234;
	memset(&state, 0, sizeof(state));
	result = zed_mbrtoc32(&out, "\xff", 1, &state);
	CHECK(result == (size_t)-1);
	CHECK(out == 0x1234);
	memset(&state, 0, sizeof(state));
	result = zed_mbrtoc32(&out, "\xe3", 1, &state);
	CHECK(result == (size_t)-2);
	CHECK(out == 0x1234);

	/* A character is stored; the null character gives 0 and stores 0. */
	memset(&state, 0, sizeof(state));
	result = zed_mbrtoc32(&out, "A", 1, &state);
	CHECK(result == 1 && out == 'A');
	result = zed_mbrtoc32(&out, "", 1, &state);
	CHECK(result == 0 && out == 0);

	/* Without a state, the function keeps one of its own, apart from mbrtowc's. */
	wide = 0;
	CHECK(mbrtowc(&wide, "\xe3", 1, NULL) == (size_t)-2);
	out = 0;
	result = zed_mbrtoc32(&out, "A", 1, NULL);
	CHECK(result == 1 && out == 'A');
	CHECK((asked_mask & 8U) != 0);
	CHECK((asked_mask & 7U) == 0);

	/* The own state carries a character split over calls. */
	result = zed_mbrtoc32(&out, "\xe3", 1, NULL);
	CHECK(result == (size_t)-2);
	result = zed_mbrtoc32(&out, "\x81", 1, NULL);
	CHECK(result == (size_t)-2);
	result = zed_mbrtoc32(&out, "\x82", 1, NULL);
	CHECK(result == 1 && out == 0x3042);

	/* c32rtomb uses the state of its own too, and checks the code point. */
	asked_mask = 0;
	memset(bytes, 0, sizeof(bytes));
	result = zed_c32rtomb(bytes, 0x3042, NULL);
	CHECK(result == 3);
	CHECK(memcmp(bytes, "\xe3\x81\x82", 3) == 0);
	CHECK((asked_mask & 8U) != 0);
	CHECK((asked_mask & 7U) == 0);
	errno = 0;
	CHECK(zed_c32rtomb(bytes, 0x110000, NULL) == (size_t)-1 && errno == EILSEQ);
	errno = 0;
	CHECK(zed_c32rtomb(bytes, 0xd800, NULL) == (size_t)-1 && errno == EILSEQ);
}

static void
test_getspnam_r(void)
{
	struct spwd entry;
	struct spwd *result;
	char buffer[128];

	/* No result pointer: EINVAL without storing through it. */
	CHECK(zed_getspnam_r("root", &entry, buffer, sizeof(buffer), NULL) == EINVAL);

	/* The other arguments are checked too. */
	result = &entry;
	CHECK(zed_getspnam_r(NULL, &entry, buffer, sizeof(buffer), &result) == EINVAL);
	CHECK(zed_getspnam_r("root", NULL, buffer, sizeof(buffer), &result) == EINVAL);
	CHECK(zed_getspnam_r("root", &entry, NULL, sizeof(buffer), &result) == EINVAL);

	/* A file that cannot be opened leaves the result null and returns the error. */
	shadow_text = NULL;
	result = &entry;
	CHECK(zed_getspnam_r("root", &entry, buffer, sizeof(buffer), &result) == ENOENT);
	CHECK(result == NULL);

	/* A name in the file is found; one that is not leaves the result null. */
	shadow_text = "root:x:1\nbad line\ndaemon:y:2\n";
	result = NULL;
	CHECK(zed_getspnam_r("daemon", &entry, buffer, sizeof(buffer), &result) == 0);
	CHECK(result == &entry);
	CHECK(result != NULL && strcmp(result->sp_namp, "daemon") == 0);
	result = &entry;
	CHECK(zed_getspnam_r("nobody", &entry, buffer, sizeof(buffer), &result) == 0);
	CHECK(result == NULL);
	shadow_text = NULL;
}

int
main(void)
{
	test_fgets();
	test_remove();
	test_strdup();
	test_fileno();
	test_reallocf();
	test_ftok();
	test_mbrtoc32();
	test_getspnam_r();
	if (failures != 0) {
		printf("libc-small-fixes-host-test: %d checks failed\n", failures);
		return 1;
	}
	printf("libc-small-fixes-host-test: all passed\n");
	return 0;
}

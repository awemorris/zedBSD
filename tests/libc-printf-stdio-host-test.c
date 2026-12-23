/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stdio printf functions of src/libc with a text of more than INT_MAX
 * bytes: each returns a negative value with EOVERFLOW, and the ones that write
 * to a stream, a descriptor or new memory write nothing.
 *
 * The program is compiled with the headers of the host and calls the library
 * under its zed_ names (see libc-printf-stdio-host-test.sh).  A zedBSD FILE is
 * only passed around, so it is a void pointer here.  With the argument
 * "large" it also runs the cases that write INT_MAX bytes.
 */

#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tests/libc-longdouble/stub.h"

/* zedBSD's EOVERFLOW, whose value differs from the host's (include/uapi/errno.h). */
#define ZED_EOVERFLOW 10

/* The bytes of standard output that are kept to look at. */
#define KEPT_SIZE 16

extern void *zed_stdout;

int zed_printf(const char *format, ...);
int zed_fprintf(void *stream, const char *format, ...);
int zed_vprintf(const char *format, va_list arguments);
int zed_vfprintf(void *stream, const char *format, va_list arguments);
int zed_asprintf(char **result, const char *format, ...);
int zed_vasprintf(char **result, const char *format, va_list arguments);
int zed_dprintf(int descriptor, const char *format, ...);
int zed_vdprintf(int descriptor, const char *format, va_list arguments);
int zed_sprintf(char *buffer, const char *format, ...);
int zed_vsprintf(char *buffer, const char *format, va_list arguments);
int zed_snprintf(char *buffer, size_t size, const char *format, ...);

/* The functions under test, one at a time. */
enum entry {
	ENTRY_PRINTF,
	ENTRY_FPRINTF,
	ENTRY_VPRINTF,
	ENTRY_VFPRINTF,
	ENTRY_ASPRINTF,
	ENTRY_VASPRINTF,
	ENTRY_DPRINTF,
	ENTRY_VDPRINTF,
	ENTRY_COUNT
};

static const char *const entry_names[ENTRY_COUNT] = {
	"printf", "fprintf", "vprintf", "vfprintf", "asprintf", "vasprintf", "dprintf", "vdprintf"
};

/* What has reached standard output: its bytes and the first of them. */
static size_t written_bytes;
static char written_head[KEPT_SIZE];

/* The descriptor dprintf writes to, and its end that is read back. */
static int pipe_ends[2];

/* How many checks ran and failed. */
static unsigned int checks;
static unsigned int failures;

size_t zed___stdio_console_write(const char *bytes, size_t length);
void __libc_run_exit_handlers(void);

static void check(int good, const char *what, const char *name, long long got);
static int call(enum entry entry, char **result, const char *format, ...);
static size_t pipe_bytes(void);
static void check_overflow(enum entry entry);
static void check_short(enum entry entry);
static void check_buffers(void);
static void check_large(enum entry entry);
static void check_large_buffer(void);

/*
 * Runs every check.
 */
int
main(int argc, char **argv)
{
	int entry;
	int large;
	int flags;

	/* A pipe that never blocks, to see what dprintf writes. */
	if (pipe(pipe_ends) != 0)
		return 2;
	flags = fcntl(pipe_ends[0], F_GETFL);
	(void)fcntl(pipe_ends[0], F_SETFL, flags | O_NONBLOCK);

	/* The cases that write INT_MAX bytes run only when asked. */
	large = 0;
	if (argc > 1 && strcmp(argv[1], "large") == 0)
		large = 1;

	for (entry = 0; entry < ENTRY_COUNT; entry++) {
		check_short((enum entry)entry);
		check_overflow((enum entry)entry);
		if (large)
			check_large((enum entry)entry);
	}

	check_buffers();
	if (large)
		check_large_buffer();

	printf("libc-printf-stdio%s: %u checks, %u failed\n", large ? " (large)" : "", checks, failures);
	return failures == 0U ? 0 : 1;
}

/*
 * Keeps what zedBSD's stdout sends to the console.
 */
size_t
zed___stdio_console_write(
	const char *bytes,
	size_t length)
{
	size_t index;

	/* The head, and the count of everything. */
	for (index = 0U; index < length && written_bytes + index < KEPT_SIZE; index++)
		written_head[written_bytes + index] = bytes[index];
	written_bytes += length;
	return length;
}

/* The library's exit calls this; no test exits through it. */
void
__libc_run_exit_handlers(void)
{
}

/* Counts a check, and prints the one that failed. */
static void
check(
	int good,
	const char *what,
	const char *name,
	long long got)
{
	checks++;
	if (good)
		return;
	failures++;
	printf("FAIL: %s: %s (got %lld, errno %d)\n", name, what, got, zed_errno);
}

/*
 * Calls one function with a format and its arguments.  result receives the
 * memory asprintf and vasprintf give; the others leave it alone.
 */
static int
call(
	enum entry entry,
	char **result,
	const char *format,
	...)
{
	va_list arguments;
	va_list copy;
	int width;
	int precision;
	const char *first;
	const char *second;
	int length;

	va_start(arguments, format);
	va_copy(copy, arguments);
	length = -100;
	switch (entry) {
	case ENTRY_VPRINTF:
		length = zed_vprintf(format, arguments);
		break;
	case ENTRY_VFPRINTF:
		length = zed_vfprintf(zed_stdout, format, arguments);
		break;
	case ENTRY_VASPRINTF:
		length = zed_vasprintf(result, format, arguments);
		break;
	case ENTRY_VDPRINTF:
		length = zed_vdprintf(pipe_ends[1], format, arguments);
		break;
	default:
		/* The variadic forms: every format used here takes these four. */
		width = va_arg(copy, int);
		first = va_arg(copy, const char *);
		precision = va_arg(copy, int);
		second = va_arg(copy, const char *);
		if (entry == ENTRY_PRINTF)
			length = zed_printf(format, width, first, precision, second);
		else if (entry == ENTRY_FPRINTF)
			length = zed_fprintf(zed_stdout, format, width, first, precision, second);
		else if (entry == ENTRY_ASPRINTF)
			length = zed_asprintf(result, format, width, first, precision, second);
		else
			length = zed_dprintf(pipe_ends[1], format, width, first, precision, second);
		break;
	}
	va_end(copy);
	va_end(arguments);
	return length;
}

/* Takes what is waiting in the pipe and returns how many bytes it was. */
static size_t
pipe_bytes(void)
{
	char buffer[512];
	size_t total;
	ssize_t got;

	total = 0U;
	for (;;) {
		got = read(pipe_ends[0], buffer, sizeof(buffer));
		if (got <= 0)
			break;
		total += (size_t)got;
	}

	return total;
}

/* Checks a short text, which shows that each function reaches its place. */
static void
check_short(
	enum entry entry)
{
	const char *name;
	char *result;
	size_t piped;
	int length;

	name = entry_names[entry];
	result = NULL;
	written_bytes = 0U;
	zed_reset();
	length = call(entry, &result, "%*s|%*s", 3, "ab", 2, "c");
	piped = pipe_bytes();
	check(length == 6, "a short text's length", name, length);
	check(zed_errno == -77, "a short text leaves errno", name, zed_errno);
	if (entry == ENTRY_ASPRINTF || entry == ENTRY_VASPRINTF) {
		check(result != NULL && strcmp(result, " ab| c") == 0, "a short text's memory", name, length);
		free(result);
	} else if (entry == ENTRY_DPRINTF || entry == ENTRY_VDPRINTF) {
		check(piped == 6U, "a short text's bytes", name, (long long)piped);
	} else {
		check(written_bytes == 6U && memcmp(written_head, " ab| c", 6U) == 0, "a short text's bytes", name, (long long)written_bytes);
	}
}

/*
 * Checks texts past INT_MAX: by one byte, and far past it, with a head long
 * enough that a partial write would show.
 */
static void
check_overflow(
	enum entry entry)
{
	static const int widths[][2] = { { INT_MAX, 0 }, { INT_MAX, INT_MAX }, { 1000, INT_MAX } };
	const char *name;
	unsigned int index;
	char *result;
	size_t piped;
	int length;

	name = entry_names[entry];
	for (index = 0U; index < 3U; index++) {
		result = (char *)&result;
		written_bytes = 0U;
		zed_reset();
		length = call(entry, &result, "%*s|%*s", widths[index][0], "", widths[index][1], "");
		piped = pipe_bytes();
		check(length < 0, "a text past INT_MAX returns a negative value", name, length);
		check(zed_errno == ZED_EOVERFLOW, "a text past INT_MAX gives EOVERFLOW", name, zed_errno);
		check(written_bytes == 0U, "nothing reaches standard output", name, (long long)written_bytes);
		check(piped == 0U, "nothing reaches the descriptor", name, (long long)piped);
		if (entry == ENTRY_ASPRINTF || entry == ENTRY_VASPRINTF)
			check(result == NULL, "no memory is given", name, length);
	}
}

/* Checks snprintf and sprintf, which write into the caller's buffer, with short texts. */
static void
check_buffers(void)
{
	char buffer[KEPT_SIZE];
	int length;

	/* A size past INT_MAX is a size like any other. */
	zed_reset();
	length = zed_snprintf(buffer, (size_t)-1, "x%d", 1);
	check(length == 2 && strcmp(buffer, "x1") == 0, "the largest size", "snprintf", length);
	zed_reset();
	length = zed_sprintf(buffer, "x%d", 2);
	check(length == 2 && strcmp(buffer, "x2") == 0, "a short text", "sprintf", length);
	check(zed_errno == -77, "a short text leaves errno", "sprintf", zed_errno);

	/* A text past INT_MAX leaves snprintf's buffer with the head and a null. */
	zed_reset();
	length = zed_snprintf(buffer, sizeof(buffer), "ab%*s", INT_MAX, "");
	check(length == -1 && zed_errno == ZED_EOVERFLOW, "a text past INT_MAX", "snprintf", length);
	check(strlen(buffer) == sizeof(buffer) - 1U && memcmp(buffer, "ab  ", 4U) == 0, "the head is kept", "snprintf", length);
}

/*
 * Checks a text of exactly INT_MAX bytes, the longest that succeeds: the
 * second pass of each function writes it whole.
 */
static void
check_large(
	enum entry entry)
{
	const char *name;
	char *result;
	int length;
	int saved;
	int sink;

	/* What dprintf writes goes to the null device, which takes it all. */
	name = entry_names[entry];
	saved = pipe_ends[1];
	sink = -1;
	if (entry == ENTRY_DPRINTF || entry == ENTRY_VDPRINTF) {
		sink = open("/dev/null", O_WRONLY);
		pipe_ends[1] = sink;
	}

	result = NULL;
	written_bytes = 0U;
	zed_reset();
	length = call(entry, &result, "%*s%*s", INT_MAX - 2, "a", 2, "bc");
	check(length == INT_MAX, "a text of INT_MAX bytes", name, length);
	check(zed_errno == -77, "a text of INT_MAX bytes leaves errno", name, zed_errno);
	if (entry == ENTRY_ASPRINTF || entry == ENTRY_VASPRINTF) {
		check(result != NULL && memcmp(result + INT_MAX - 3, "abc", 4U) == 0, "the end of the memory", name, length);
		free(result);
	} else if (sink < 0) {
		check(written_bytes == (size_t)INT_MAX, "every byte reaches standard output", name, (long long)written_bytes);
	}

	if (sink >= 0) {
		(void)close(sink);
		pipe_ends[1] = saved;
	}
}

/* Checks sprintf with a buffer of more than INT_MAX bytes. */
static void
check_large_buffer(void)
{
	char *buffer;
	size_t size;
	int length;

	size = (size_t)INT_MAX + 16U;
	buffer = malloc(size);
	if (buffer == NULL) {
		check(0, "memory for the case", "sprintf", 0);
		return;
	}

	/* One byte too many: INT_MAX bytes of it are written, then the null. */
	memset(buffer, 'z', size);
	zed_reset();
	length = zed_sprintf(buffer, "%*s|", INT_MAX, "a");
	check(length < 0, "a text past INT_MAX returns a negative value", "sprintf", length);
	check(zed_errno == ZED_EOVERFLOW, "a text past INT_MAX gives EOVERFLOW", "sprintf", zed_errno);
	check(buffer[INT_MAX - 1] == 'a' && buffer[INT_MAX] == '\0' && buffer[(size_t)INT_MAX + 1U] == 'z', "INT_MAX bytes and a null are written", "sprintf", length);
	free(buffer);
}

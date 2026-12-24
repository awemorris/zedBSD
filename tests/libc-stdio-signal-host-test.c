/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests what the streams of src/libc do when a signal cuts a read short.
 *
 * The library is built by the shell script beside this file with every public
 * name changed to zed_<name>.  Below it is a stand-in kernel whose terminal
 * gives a list of steps one after another (a byte, an end of file, an error or
 * an interruption by a signal) and whose regular file takes writes, of which
 * the first ones can be interrupted.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "uapi/syscall.h"

/* The error numbers of zedBSD, which are not the host's. */
#define KERNEL_EIO 5
#define KERNEL_EINTR 7
#define KERNEL_ESPIPE 49
#define KERNEL_EILSEQ 61

/* The buffering modes of the library's stdio.h. */
#define LIBRARY_IOFBF 0
#define LIBRARY_IONBF 2

/* The descriptors of the stand-in kernel. */
#define TERMINAL_FD 5
#define REGULAR_FD 6

/* The steps of the terminal that are not a byte. */
#define STEP_END (-1)
#define STEP_ERROR (-2)
#define STEP_INTERRUPT (-3)

/* How many functions that read are tried. */
#define READER_COUNT 15

/* The functions that give a line. */
#define LINE_GETLINE 0
#define LINE_GETDELIM 1
#define LINE_FGETS 2
#define LINE_FGETLN 3
#define LINE_FGETWS 4
#define LINE_COUNT 5

/* A stream of the library. */
struct __stdio_file;

/* One function that reads a stream: gives 1 when it gave data, and 0 otherwise. */
struct reader {
	const char *name;
	int (*read_one)(struct __stdio_file *stream);
};

/* The library under test. */
extern struct __stdio_file *zed_stdin;
int *zed___libc_errno_location(void);
struct __stdio_file *zed_fdopen(int descriptor, const char *mode);
int zed_setvbuf(struct __stdio_file *stream, char *buffer, int mode, size_t size);
int zed_fclose(struct __stdio_file *stream);
int zed_fflush(struct __stdio_file *stream);
size_t zed_fread(void *buffer, size_t size, size_t count, struct __stdio_file *stream);
size_t zed_fwrite(const void *buffer, size_t size, size_t count, struct __stdio_file *stream);
int zed_getc(struct __stdio_file *stream);
int zed_fgetc(struct __stdio_file *stream);
int zed_getc_unlocked(struct __stdio_file *stream);
int zed_getchar(void);
int zed_getchar_unlocked(void);
char *zed_fgets(char *buffer, int size, struct __stdio_file *stream);
char *zed_fgetln(struct __stdio_file *stream, size_t *length);
ssize_t zed_getline(char **line, size_t *capacity, struct __stdio_file *stream);
ssize_t zed_getdelim(char **line, size_t *capacity, int delimiter, struct __stdio_file *stream);
int zed_fscanf(struct __stdio_file *stream, const char *format, ...);
int zed_sscanf(const char *string, const char *format, ...);
wint_t zed_fgetwc(struct __stdio_file *stream);
wint_t zed_getwc(struct __stdio_file *stream);
wint_t zed_getwchar(void);
wchar_t *zed_fgetws(wchar_t *buffer, int size, struct __stdio_file *stream);
int zed_feof(struct __stdio_file *stream);
int zed_ferror(struct __stdio_file *stream);
void zed_clearerr(struct __stdio_file *stream);

/* What the library asks of the test. */
intptr_t __syscall6(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f);
int pthread_setcancelstate(int state, int *old_state);
size_t zed_mb_cur_max(void);
int zed_mbsinit(const void *state);
size_t zed_mbrtowc(wchar_t *result, const char *bytes, size_t count, void *state);

static int read_with_fread(struct __stdio_file *stream);
static int read_with_getc(struct __stdio_file *stream);
static int read_with_fgetc(struct __stdio_file *stream);
static int read_with_getc_unlocked(struct __stdio_file *stream);
static int read_with_getchar(struct __stdio_file *stream);
static int read_with_getchar_unlocked(struct __stdio_file *stream);
static int read_with_fgets(struct __stdio_file *stream);
static int read_with_fgetln(struct __stdio_file *stream);
static int read_with_getline(struct __stdio_file *stream);
static int read_with_getdelim(struct __stdio_file *stream);
static int read_with_fscanf(struct __stdio_file *stream);
static int read_with_fgetwc(struct __stdio_file *stream);
static int read_with_getwc(struct __stdio_file *stream);
static int read_with_getwchar(struct __stdio_file *stream);
static int read_with_fgetws(struct __stdio_file *stream);

/* Every function that reads. */
static const struct reader readers[READER_COUNT] = {
	{ "fread", read_with_fread },
	{ "getc", read_with_getc },
	{ "fgetc", read_with_fgetc },
	{ "getc_unlocked", read_with_getc_unlocked },
	{ "getchar", read_with_getchar },
	{ "getchar_unlocked", read_with_getchar_unlocked },
	{ "fgets", read_with_fgets },
	{ "fgetln", read_with_fgetln },
	{ "getline", read_with_getline },
	{ "getdelim", read_with_getdelim },
	{ "fscanf", read_with_fscanf },
	{ "fgetwc", read_with_fgetwc },
	{ "getwc", read_with_getwc },
	{ "getwchar", read_with_getwchar },
	{ "fgetws", read_with_fgetws },
};

/* The names of the functions that give a line, in the order of the LINE_ values. */
static const char *line_names[LINE_COUNT] = {
	"getline",
	"getdelim",
	"fgets",
	"fgetln",
	"fgetws",
};

/* What the reads of the terminal give, one step for each read. */
static const int *terminal_steps;
static size_t terminal_count;
static size_t terminal_next;

/* What the regular file holds, and how many of the next writes are interrupted. */
static char regular_data[64];
static size_t regular_size;
static int write_interrupts;

/* How often the library has read and written. */
static int read_calls;
static int write_calls;

/* The buffering of the streams of the running round, and the case that runs. */
static int buffering;
static const char *case_name;

/* The checks made and the checks failed. */
static int total;
static int failed;

/* Compares a value with what it should be and counts a failure. */
static void
check(
	long got,
	long expected,
	const char *what)
{
	total++;
	if (got == expected)
		return;

	/* Says which check of which case failed. */
	failed++;
	printf("FAIL %s, buffering %d, %s: expected %ld got %ld\n", case_name, buffering, what, expected, got);
}

/* Gives the next step of the terminal. */
static long
terminal_read(
	char *buffer,
	size_t length)
{
	int step;

	/* Counts the call; past the last step there is only the end. */
	read_calls++;
	if (terminal_next == terminal_count || length == 0)
		return 0;
	step = terminal_steps[terminal_next];
	terminal_next++;

	/* An end of file, an error and a signal give no byte. */
	if (step == STEP_END)
		return 0;
	if (step == STEP_ERROR)
		return -KERNEL_EIO;
	if (step == STEP_INTERRUPT)
		return -KERNEL_EINTR;

	/* Succeeded: one byte. */
	buffer[0] = (char)step;
	return 1;
}

/* Takes bytes into the regular file, after the interruptions that are due. */
static long
regular_write(
	const char *buffer,
	size_t length)
{
	/* A signal cuts this write before it moves anything. */
	write_calls++;
	if (write_interrupts > 0) {
		write_interrupts--;
		return -KERNEL_EINTR;
	}

	/* The file has a fixed room. */
	if (length > sizeof(regular_data) - regular_size)
		return -KERNEL_EIO;

	/* Succeeded: the file holds the bytes. */
	memcpy(regular_data + regular_size, buffer, length);
	regular_size += length;
	return (long)length;
}

/* The system calls stdio makes on the two descriptors; every other gives 0. */
intptr_t
__syscall6(
	uint32_t number,
	uintptr_t a,
	uintptr_t b,
	uintptr_t c,
	uintptr_t d,
	uintptr_t e,
	uintptr_t f)
{
	long result;

	(void)d;
	(void)e;
	(void)f;

	/* The calls whose result a case depends on. */
	result = 0;
	if (number == KERN_SYS_read && a == TERMINAL_FD)
		result = terminal_read((char *)b, c);
	else if (number == KERN_SYS_write && a == REGULAR_FD)
		result = regular_write((const char *)b, c);
	else if (number == KERN_SYS_lseek)
		result = -KERNEL_ESPIPE;

	/* Succeeded: the result, or an error number below zero. */
	return result;
}

/* Cancellation has no part in the cases. */
int
pthread_setcancelstate(
	int state,
	int *old_state)
{
	(void)state;

	/* Succeeded: cancellation was enabled. */
	if (old_state != NULL)
		*old_state = 0;
	return 0;
}

/* The locale of the cases has characters of one and of two bytes. */
size_t
zed_mb_cur_max(void)
{
	return 2;
}

/* A state holds the first byte of a character that is half read, or 0. */
int
zed_mbsinit(
	const void *state)
{
	const unsigned char *pending;

	pending = state;
	if (*pending != 0)
		return 0;

	/* No character is half read. */
	return 1;
}

/*
 * Converts one byte.  A byte of 0xc0 or above begins a character of two bytes,
 * whose value is the two bytes put together.
 */
size_t
zed_mbrtowc(
	wchar_t *result,
	const char *bytes,
	size_t count,
	void *state)
{
	unsigned char *pending;
	unsigned char byte;

	(void)count;
	pending = state;
	byte = (unsigned char)bytes[0];

	/* The second byte ends the character. */
	if (*pending != 0) {
		*result = (wchar_t)((unsigned int)*pending << 8 | byte);
		*pending = 0;
		return 1;
	}

	/* The first byte of two is kept for the next call. */
	if (byte >= 0xc0) {
		*pending = byte;
		return (size_t)-2;
	}

	/* Succeeded: the byte is the character. */
	*result = (wchar_t)byte;
	return 1;
}

/* Sets what the terminal gives from now on, and forgets the calls so far. */
static void
set_terminal(
	const int *steps,
	size_t count)
{
	terminal_steps = steps;
	terminal_count = count;
	terminal_next = 0;
	read_calls = 0;
}

/* Gives the errno of the library, which is not the host's. */
static int
library_errno(void)
{
	return *zed___libc_errno_location();
}

/* Forgets the errno of the library. */
static void
clear_library_errno(void)
{
	*zed___libc_errno_location() = 0;
}

/* Opens a stream on a descriptor with the buffering of the round. */
static struct __stdio_file *
open_stream(
	int descriptor,
	const char *mode)
{
	struct __stdio_file *stream;
	int status;

	/* Without a stream no case can run. */
	stream = zed_fdopen(descriptor, mode);
	if (stream == NULL) {
		printf("FAIL cannot open a stream\n");
		exit(1);
	}

	/* Succeeded: the stream, with its buffering. */
	status = zed_setvbuf(stream, NULL, buffering, 0);
	check(status, 0, "setvbuf");
	return stream;
}

/*
 * Reads a line with one of the functions that give one and copies it as bytes.
 * Gives the length, or -1 when no line was given.
 */
static long
read_line(
	int which,
	struct __stdio_file *stream,
	char *text,
	size_t room)
{
	wchar_t wide[16];
	char buffer[16];
	char *line;
	char *allocated;
	size_t capacity;
	size_t length;
	size_t index;
	ssize_t count;

	text[0] = '\0';
	allocated = NULL;
	capacity = 0;

	/* The two functions that allocate the line. */
	if (which == LINE_GETLINE || which == LINE_GETDELIM) {
		if (which == LINE_GETLINE)
			count = zed_getline(&allocated, &capacity, stream);
		else
			count = zed_getdelim(&allocated, &capacity, ':', stream);
		if (count >= 0 && (size_t)count < room)
			memcpy(text, allocated, (size_t)count + 1);
		free(allocated);
		return count;
	}

	/* fgets gives a line of bytes. */
	if (which == LINE_FGETS) {
		line = zed_fgets(buffer, (int)sizeof(buffer), stream);
		if (line == NULL)
			return -1;
		strncpy(text, buffer, room - 1);
		return (long)strlen(text);
	}

	/* fgetln gives a length and no terminator. */
	if (which == LINE_FGETLN) {
		line = zed_fgetln(stream, &length);
		if (line == NULL || length >= room)
			return -1;
		memcpy(text, line, length);
		text[length] = '\0';
		return (long)length;
	}

	/* fgetws gives wide characters, which here are bytes. */
	if (zed_fgetws(wide, 16, stream) == NULL)
		return -1;
	for (index = 0; wide[index] != 0 && index + 1 < room; index++)
		text[index] = (char)wide[index];
	text[index] = '\0';
	return (long)index;
}

/* Every function that reads fails on a signal, and reads again afterwards. */
static void
test_readers(void)
{
	static const int steps[] = { STEP_INTERRUPT, '7', STEP_END };
	struct __stdio_file *stream;
	size_t index;

	/* Each function has a stream of its own. */
	for (index = 0; index < READER_COUNT; index++) {
		case_name = readers[index].name;
		set_terminal(steps, 3);
		stream = open_stream(TERMINAL_FD, "r");
		zed_stdin = stream;
		clear_library_errno();

		/* The interrupted read is not retried. */
		check(readers[index].read_one(stream), 0, "the call fails");
		check(library_errno(), KERNEL_EINTR, "errno");
		check(zed_ferror(stream) != 0, 1, "the error indicator");
		check(zed_feof(stream), 0, "the end-of-file indicator");
		check(read_calls, 1, "one read");

		/* After clearerr the next call reads the data. */
		zed_clearerr(stream);
		check(readers[index].read_one(stream), 1, "the data after clearerr");
		zed_fclose(stream);
	}
}

/* fread gives the bytes before the signal, and the rest in the next call. */
static void
test_cut_fread(void)
{
	static const int steps[] = { 'h', 'a', STEP_INTERRUPT, 'l', 'f', '\n' };
	struct __stdio_file *stream;
	char block[8];

	/* The first call stops at the signal. */
	case_name = "fread cut by a signal";
	set_terminal(steps, 6);
	stream = open_stream(TERMINAL_FD, "r");
	clear_library_errno();
	memset(block, 0, sizeof(block));
	check((long)zed_fread(block, 1, 6, stream), 2, "the short count");
	check(memcmp(block, "ha", 2), 0, "the bytes");
	check(library_errno(), KERNEL_EINTR, "errno");
	check(zed_ferror(stream) != 0, 1, "the error indicator");
	check(zed_feof(stream), 0, "the end-of-file indicator");
	check(read_calls, 3, "reads up to the signal");

	/* The next one reads on. */
	check((long)zed_fread(block, 1, 6, stream), 3, "the rest");
	check(memcmp(block, "lf\n", 3), 0, "the rest's bytes");
	zed_fclose(stream);
}

/* A line that a signal or an error cuts is not given. */
static void
test_cut_lines(void)
{
	static const int interrupted[] = { 'h', 'a', STEP_INTERRUPT, 'l', 'f', '\n' };
	static const int failing[] = { 'h', 'a', STEP_ERROR };
	struct __stdio_file *stream;
	char text[16];
	int which;

	/* Each function in turn. */
	for (which = 0; which < LINE_COUNT; which++) {
		/* A signal cuts the line. */
		case_name = line_names[which];
		set_terminal(interrupted, 6);
		stream = open_stream(TERMINAL_FD, "r");
		clear_library_errno();
		check(read_line(which, stream, text, sizeof(text)), -1, "a line cut by a signal");
		check(library_errno(), KERNEL_EINTR, "errno of the signal");
		check(zed_ferror(stream) != 0, 1, "the error indicator");
		check(zed_feof(stream), 0, "the end-of-file indicator");
		check(read_calls, 3, "reads up to the signal");

		/* The rest of the input comes with the next call. */
		check(read_line(which, stream, text, sizeof(text)), 3, "the rest");
		check(strcmp(text, "lf\n"), 0, "the rest's text");
		zed_fclose(stream);

		/* Any other error cuts it the same way. */
		set_terminal(failing, 3);
		stream = open_stream(TERMINAL_FD, "r");
		clear_library_errno();
		check(read_line(which, stream, text, sizeof(text)), -1, "a line cut by an error");
		check(library_errno(), KERNEL_EIO, "errno of the error");
		check(zed_ferror(stream) != 0, 1, "the error indicator of the error");
		zed_fclose(stream);
	}
}

/* The last line of an input is given, even with an error indicator left from before. */
static void
test_last_line(void)
{
	static const int plain[] = { 'h', 'a', STEP_END };
	static const int after_error[] = { STEP_ERROR, 'h', 'a', STEP_END };
	struct __stdio_file *stream;
	char text[16];
	int which;

	/* Each function in turn. */
	for (which = 0; which < LINE_COUNT; which++) {
		/* A line without a newline at the end of the input. */
		case_name = line_names[which];
		set_terminal(plain, 3);
		stream = open_stream(TERMINAL_FD, "r");
		check(read_line(which, stream, text, sizeof(text)), 2, "the last line");
		check(strcmp(text, "ha"), 0, "its text");
		check(zed_feof(stream), 1, "the end-of-file indicator");
		check(zed_ferror(stream), 0, "no error");
		zed_fclose(stream);

		/* The error indicator that an earlier read left does not count. */
		set_terminal(after_error, 4);
		stream = open_stream(TERMINAL_FD, "r");
		check(zed_getc(stream), EOF, "the earlier error");
		check(read_line(which, stream, text, sizeof(text)), 2, "the last line after an error");
		check(strcmp(text, "ha"), 0, "its text after an error");
		check(zed_feof(stream), 1, "the end-of-file indicator after an error");
		check(zed_ferror(stream) != 0, 1, "the error indicator stays");
		zed_fclose(stream);
	}
}

/* A formatted read that is cut before its first item gives EOF with errno EINTR. */
static void
test_scan(void)
{
	static const int steps[] = { STEP_INTERRUPT, '1', STEP_END };
	struct __stdio_file *stream;
	int number;

	/* The signal comes before the number. */
	case_name = "fscanf";
	set_terminal(steps, 3);
	stream = open_stream(TERMINAL_FD, "r");
	clear_library_errno();
	number = 0;
	check(zed_fscanf(stream, "%d", &number), EOF, "the result");
	check(library_errno(), KERNEL_EINTR, "errno");
	check(zed_ferror(stream) != 0, 1, "the error indicator");
	zed_fclose(stream);
}

/* A character of two bytes that is cut: a signal keeps EINTR, the end gives EILSEQ. */
static void
test_wide(void)
{
	static const int interrupted[] = { 0xc3, STEP_INTERRUPT };
	static const int ended[] = { 0xc3, STEP_END };
	static const int whole[] = { 0xc3, 0xa9, STEP_END };
	struct __stdio_file *stream;
	wchar_t character;

	/* fgetwc cut by a signal. */
	case_name = "fgetwc cut by a signal";
	set_terminal(interrupted, 2);
	stream = open_stream(TERMINAL_FD, "r");
	clear_library_errno();
	check(zed_fgetwc(stream) == WEOF, 1, "WEOF");
	check(library_errno(), KERNEL_EINTR, "errno");
	check(zed_ferror(stream) != 0, 1, "the error indicator");
	check(zed_feof(stream), 0, "the end-of-file indicator");
	zed_fclose(stream);

	/* fgetwc at an end inside a character. */
	case_name = "fgetwc at an end inside a character";
	set_terminal(ended, 2);
	stream = open_stream(TERMINAL_FD, "r");
	clear_library_errno();
	check(zed_fgetwc(stream) == WEOF, 1, "WEOF");
	check(library_errno(), KERNEL_EILSEQ, "errno");
	check(zed_feof(stream), 1, "the end-of-file indicator");
	zed_fclose(stream);

	/* A whole character. */
	case_name = "fgetwc of two bytes";
	set_terminal(whole, 3);
	stream = open_stream(TERMINAL_FD, "r");
	check(zed_fgetwc(stream), 0xc3a9, "the character");
	zed_fclose(stream);

	/* %lc cut by a signal. */
	case_name = "%lc cut by a signal";
	set_terminal(interrupted, 2);
	stream = open_stream(TERMINAL_FD, "r");
	clear_library_errno();
	check(zed_fscanf(stream, "%lc", &character), EOF, "the result");
	check(library_errno(), KERNEL_EINTR, "errno");
	zed_fclose(stream);

	/* %lc at an end inside a character. */
	case_name = "%lc at an end inside a character";
	set_terminal(ended, 2);
	stream = open_stream(TERMINAL_FD, "r");
	clear_library_errno();
	check(zed_fscanf(stream, "%lc", &character), EOF, "the result");
	check(library_errno(), KERNEL_EILSEQ, "errno");
	zed_fclose(stream);

	/* A string that ends inside a character. */
	case_name = "%lc of a string";
	clear_library_errno();
	check(zed_sscanf("\xc3", "%lc", &character), EOF, "the result");
	check(library_errno(), KERNEL_EILSEQ, "errno");
}

/* A write that a signal cuts is still retried. */
static void
test_write(void)
{
	struct __stdio_file *stream;

	/* One interruption, and then the bytes go out. */
	case_name = "write cut by a signal";
	regular_size = 0;
	write_calls = 0;
	write_interrupts = 1;
	stream = open_stream(REGULAR_FD, "w");
	check((long)zed_fwrite("ab", 1, 2, stream), 2, "fwrite");
	check(zed_fflush(stream), 0, "fflush");
	check(zed_ferror(stream), 0, "no error");
	check((long)regular_size, 2, "the bytes in the file");
	check(write_calls, 2, "the writes");
	zed_fclose(stream);
}

/* Reads with fread. */
static int
read_with_fread(
	struct __stdio_file *stream)
{
	char byte;

	return (int)zed_fread(&byte, 1, 1, stream);
}

/* Reads with getc. */
static int
read_with_getc(
	struct __stdio_file *stream)
{
	return zed_getc(stream) != EOF;
}

/* Reads with fgetc. */
static int
read_with_fgetc(
	struct __stdio_file *stream)
{
	return zed_fgetc(stream) != EOF;
}

/* Reads with getc_unlocked. */
static int
read_with_getc_unlocked(
	struct __stdio_file *stream)
{
	return zed_getc_unlocked(stream) != EOF;
}

/* Reads with getchar; the caller made the stream the standard input. */
static int
read_with_getchar(
	struct __stdio_file *stream)
{
	(void)stream;
	return zed_getchar() != EOF;
}

/* Reads with getchar_unlocked. */
static int
read_with_getchar_unlocked(
	struct __stdio_file *stream)
{
	(void)stream;
	return zed_getchar_unlocked() != EOF;
}

/* Reads with fgets. */
static int
read_with_fgets(
	struct __stdio_file *stream)
{
	char line[8];

	return zed_fgets(line, sizeof(line), stream) != NULL;
}

/* Reads with fgetln. */
static int
read_with_fgetln(
	struct __stdio_file *stream)
{
	size_t length;

	return zed_fgetln(stream, &length) != NULL;
}

/* Reads with getline. */
static int
read_with_getline(
	struct __stdio_file *stream)
{
	char *line;
	size_t capacity;
	ssize_t length;

	/* The line is of no more use once it was read. */
	line = NULL;
	capacity = 0;
	length = zed_getline(&line, &capacity, stream);
	free(line);
	return length > 0;
}

/* Reads with getdelim. */
static int
read_with_getdelim(
	struct __stdio_file *stream)
{
	char *line;
	size_t capacity;
	ssize_t length;

	/* The text is of no more use once it was read. */
	line = NULL;
	capacity = 0;
	length = zed_getdelim(&line, &capacity, ':', stream);
	free(line);
	return length > 0;
}

/* Reads with fscanf. */
static int
read_with_fscanf(
	struct __stdio_file *stream)
{
	int number;

	return zed_fscanf(stream, "%d", &number) == 1;
}

/* Reads with fgetwc. */
static int
read_with_fgetwc(
	struct __stdio_file *stream)
{
	return zed_fgetwc(stream) != WEOF;
}

/* Reads with getwc. */
static int
read_with_getwc(
	struct __stdio_file *stream)
{
	return zed_getwc(stream) != WEOF;
}

/* Reads with getwchar. */
static int
read_with_getwchar(
	struct __stdio_file *stream)
{
	(void)stream;
	return zed_getwchar() != WEOF;
}

/* Reads with fgetws. */
static int
read_with_fgetws(
	struct __stdio_file *stream)
{
	wchar_t line[8];

	return zed_fgetws(line, 8, stream) != NULL;
}

/* Runs every case on streams with a buffer and on streams without one. */
int
main(void)
{
	static const int modes[2] = { LIBRARY_IOFBF, LIBRARY_IONBF };
	int index;

	/* One round for each buffering. */
	for (index = 0; index < 2; index++) {
		buffering = modes[index];
		test_readers();
		test_cut_fread();
		test_cut_lines();
		test_last_line();
		test_scan();
		test_wide();
		test_write();
	}

	/* Reports the outcome. */
	printf("%d checks, %d failed\n", total, failed);
	if (failed != 0)
		return 1;
	return 0;
}

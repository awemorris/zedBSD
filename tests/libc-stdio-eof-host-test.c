/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests what the streams of src/libc do once their end-of-file indicator is
 * set.
 *
 * The library is built by the shell script beside this file with every public
 * name changed to zed_<name>.  Below it is a stand-in kernel that counts the
 * read calls.  It has a terminal, whose reads give a list of steps one after
 * another (a byte, an end of file or an error) and which cannot seek, and a
 * regular file that can grow.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "uapi/syscall.h"

/* The error numbers of zedBSD, which are not the host's. */
#define KERNEL_EIO 5
#define KERNEL_ESPIPE 49

/* The buffering modes of the library's stdio.h. */
#define LIBRARY_IOFBF 0
#define LIBRARY_IONBF 2

/* The descriptors of the stand-in kernel. */
#define TERMINAL_FD 5
#define REGULAR_FD 6

/* The steps of the terminal that are not a byte. */
#define STEP_END (-1)
#define STEP_ERROR (-2)

/* How many functions that read are tried. */
#define READER_COUNT 15

/* A stream of the library. */
struct __stdio_file;

/* One function that reads a stream: gives 1 when it gave data, and 0 at the end. */
struct reader {
	const char *name;
	int (*read_one)(struct __stdio_file *stream);
};

/* The library under test. */
extern struct __stdio_file *zed_stdin;
struct __stdio_file *zed_fdopen(int descriptor, const char *mode);
struct __stdio_file *zed_freopen(const char *path, const char *mode, struct __stdio_file *stream);
struct __stdio_file *zed_fmemopen(void *buffer, size_t size, const char *mode);
struct __stdio_file *zed_funopen(const void *cookie, int (*readfn)(void *, char *, int), int (*writefn)(void *, const char *, int), long (*seekfn)(void *, long, int), int (*closefn)(void *));
int zed_setvbuf(struct __stdio_file *stream, char *buffer, int mode, size_t size);
int zed_fclose(struct __stdio_file *stream);
int zed_fflush(struct __stdio_file *stream);
int zed_fpurge(struct __stdio_file *stream);
void zed___fpurge(struct __stdio_file *stream);
size_t zed_fread(void *buffer, size_t size, size_t count, struct __stdio_file *stream);
size_t zed_fwrite(const void *buffer, size_t size, size_t count, struct __stdio_file *stream);
int zed_getc(struct __stdio_file *stream);
int zed_fgetc(struct __stdio_file *stream);
int zed_getc_unlocked(struct __stdio_file *stream);
int zed_getchar(void);
int zed_getchar_unlocked(void);
int zed_ungetc(int character, struct __stdio_file *stream);
char *zed_fgets(char *buffer, int size, struct __stdio_file *stream);
char *zed_fgetln(struct __stdio_file *stream, size_t *length);
ssize_t zed_getline(char **line, size_t *capacity, struct __stdio_file *stream);
ssize_t zed_getdelim(char **line, size_t *capacity, int delimiter, struct __stdio_file *stream);
int zed_fscanf(struct __stdio_file *stream, const char *format, ...);
wint_t zed_fgetwc(struct __stdio_file *stream);
wint_t zed_getwc(struct __stdio_file *stream);
wint_t zed_getwchar(void);
wchar_t *zed_fgetws(wchar_t *buffer, int size, struct __stdio_file *stream);
int zed_feof(struct __stdio_file *stream);
int zed_ferror(struct __stdio_file *stream);
void zed_clearerr(struct __stdio_file *stream);
int zed_fseek(struct __stdio_file *stream, long offset, int whence);
int zed_fseeko(struct __stdio_file *stream, off_t offset, int whence);
int zed_fgetpos(struct __stdio_file *stream, long *position);
int zed_fsetpos(struct __stdio_file *stream, const long *position);
void zed_rewind(struct __stdio_file *stream);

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

/* What the reads of the terminal give, one step for each read. */
static const int *terminal_steps;
static size_t terminal_count;
static size_t terminal_next;

/* The regular file. */
static char regular_data[64];
static size_t regular_size;
static size_t regular_position;

/* How often the library has read, from the kernel or from a cookie. */
static int read_calls;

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

/* Gives the next step of the terminal, as a read or as a cookie's read function. */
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

	/* An end of file and an error give no byte. */
	if (step == STEP_END)
		return 0;
	if (step == STEP_ERROR)
		return -KERNEL_EIO;

	/* Succeeded: one byte. */
	buffer[0] = (char)step;
	return 1;
}

/* Gives bytes of the regular file from its position on. */
static long
regular_read(
	char *buffer,
	size_t length)
{
	size_t left;

	/* Counts the call and takes no more than there is. */
	read_calls++;
	left = 0;
	if (regular_position < regular_size)
		left = regular_size - regular_position;
	if (length > left)
		length = left;

	/* Succeeded: the bytes, or none at the end. */
	memcpy(buffer, regular_data + regular_position, length);
	regular_position += length;
	return (long)length;
}

/* Puts bytes into the regular file at its position. */
static long
regular_write(
	const char *buffer,
	size_t length)
{
	/* The file has a fixed room. */
	if (length > sizeof(regular_data) - regular_position)
		return -KERNEL_EIO;

	/* Succeeded: the file holds the bytes. */
	memcpy(regular_data + regular_position, buffer, length);
	regular_position += length;
	if (regular_position > regular_size)
		regular_size = regular_position;
	return (long)length;
}

/* Moves the position of the regular file. */
static long
regular_seek(
	long offset,
	int whence)
{
	long base;

	/* Counts from the start, the position or the end. */
	base = 0;
	if (whence == SEEK_CUR)
		base = (long)regular_position;
	if (whence == SEEK_END)
		base = (long)regular_size;

	/* Succeeded: the new position. */
	regular_position = (size_t)(base + offset);
	return (long)regular_position;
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
	else if (number == KERN_SYS_read)
		result = regular_read((char *)b, c);
	else if (number == KERN_SYS_write && a == REGULAR_FD)
		result = regular_write((const char *)b, c);
	else if (number == KERN_SYS_lseek && a == TERMINAL_FD)
		result = -KERNEL_ESPIPE;
	else if (number == KERN_SYS_lseek)
		result = regular_seek((long)b, (int)c);
	else if (number == KERN_SYS_open)
		result = REGULAR_FD;
	else if (number == KERN_SYS_dup3)
		result = (long)b;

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

/* The conversion of the C locale: every byte is a character. */
size_t
zed_mb_cur_max(void)
{
	return 1;
}

/* No character of the C locale is ever half read. */
int
zed_mbsinit(
	const void *state)
{
	(void)state;
	return 1;
}

/* Converts one byte. */
size_t
zed_mbrtowc(
	wchar_t *result,
	const char *bytes,
	size_t count,
	void *state)
{
	(void)count;
	(void)state;

	/* Succeeded: the byte is the character. */
	*result = (wchar_t)(unsigned char)bytes[0];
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

/* Sets the contents of the regular file, and forgets the calls so far. */
static void
set_regular(
	const char *text)
{
	regular_size = strlen(text);
	memcpy(regular_data, text, regular_size);
	regular_position = 0;
	read_calls = 0;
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

/* Every function stops at the indicator, and reads again once it is cleared. */
static void
test_readers(void)
{
	static const int steps[] = { '7', STEP_END, '8', STEP_END };
	struct __stdio_file *stream;
	size_t index;

	/* Each function has a stream of its own. */
	for (index = 0; index < READER_COUNT; index++) {
		case_name = readers[index].name;
		set_terminal(steps, 4);
		stream = open_stream(TERMINAL_FD, "r");
		zed_stdin = stream;

		/* The byte and the end take two reads. */
		check(readers[index].read_one(stream), 1, "the data");
		check(readers[index].read_one(stream), 0, "the end");
		check(zed_feof(stream), 1, "the indicator is set");
		check(read_calls, 2, "reads up to the end");

		/* The end stays without a read. */
		check(readers[index].read_one(stream), 0, "the end again");
		check(readers[index].read_one(stream), 0, "the end a third time");
		check(zed_feof(stream), 1, "the indicator stays set");
		check(zed_ferror(stream), 0, "the end is no error");
		check(read_calls, 2, "no read past the end");

		/* clearerr lets the stream go on. */
		zed_clearerr(stream);
		check(readers[index].read_one(stream), 1, "the data after clearerr");
		check(readers[index].read_one(stream), 0, "the second end");
		check(read_calls, 4, "reads after clearerr");
		zed_fclose(stream);
	}
}

/* A call that is cut short by the end leaves nothing for the next one to read. */
static void
test_short(void)
{
	static const int steps[] = { 'a', 'b', STEP_END, 'c' };
	struct __stdio_file *stream;
	char block[8];
	char *line;

	/* fread gives the two bytes, then none. */
	case_name = "short fread";
	set_terminal(steps, 4);
	stream = open_stream(TERMINAL_FD, "r");
	check((long)zed_fread(block, 1, sizeof(block), stream), 2, "the short count");
	check((long)zed_fread(block, 1, sizeof(block), stream), 0, "nothing after it");
	check(read_calls, 3, "reads");
	zed_fclose(stream);

	/* fgets gives the line that has no newline, then the end. */
	case_name = "short fgets";
	set_terminal(steps, 4);
	stream = open_stream(TERMINAL_FD, "r");
	line = zed_fgets(block, sizeof(block), stream);
	check(line == block && strcmp(block, "ab") == 0, 1, "the last line");
	line = zed_fgets(block, sizeof(block), stream);
	check(line == NULL, 1, "the end after it");
	check(read_calls, 3, "reads");
	zed_fclose(stream);
}

/* A character pushed back at the end clears the indicator and comes first. */
static void
test_ungetc(void)
{
	static const int steps[] = { STEP_END, 'b' };
	struct __stdio_file *stream;

	/* The end. */
	case_name = "ungetc";
	set_terminal(steps, 2);
	stream = open_stream(TERMINAL_FD, "r");
	check(zed_getc(stream), EOF, "the end");

	/* Pushing back EOF is no push back. */
	check(zed_ungetc(EOF, stream), EOF, "ungetc of EOF");
	check(zed_feof(stream), 1, "the indicator after ungetc of EOF");

	/* The character comes without a read, and the next byte with one. */
	check(zed_ungetc('u', stream), 'u', "ungetc");
	check(zed_feof(stream), 0, "the indicator after ungetc");
	check(zed_getc(stream), 'u', "the character pushed back");
	check(read_calls, 1, "reads for it");
	check(zed_getc(stream), 'b', "the byte after it");
	check(read_calls, 2, "reads for that");
	zed_fclose(stream);
}

/* A seek clears the indicator when it succeeds and leaves it when it fails. */
static void
test_seek(void)
{
	static const int steps[] = { STEP_END, 'b' };
	struct __stdio_file *stream;
	long position;
	int reads;

	/* The end of a file that then grows stays the end. */
	case_name = "seek";
	set_regular("a");
	stream = open_stream(REGULAR_FD, "r");
	check(zed_getc(stream), 'a', "the only byte");
	check(zed_getc(stream), EOF, "the end");
	regular_data[1] = 'b';
	regular_size = 2;
	reads = read_calls;
	check(zed_getc(stream), EOF, "the end of the file that grew");
	check(zed_fflush(stream), 0, "fflush");
	check(zed_getc(stream), EOF, "the end after fflush");
	check(read_calls, reads, "no read past the end");

	/* fseek to where the stream is reads on. */
	check(zed_fseek(stream, 0L, SEEK_CUR), 0, "fseek");
	check(zed_feof(stream), 0, "the indicator after fseek");
	check(zed_getc(stream), 'b', "the byte that was added");
	check(zed_getc(stream), EOF, "the second end");

	/* fsetpos, fseeko and rewind clear it too. */
	check(zed_fgetpos(stream, &position), 0, "fgetpos");
	position = 1;
	check(zed_fsetpos(stream, &position), 0, "fsetpos");
	check(zed_getc(stream), 'b', "the byte after fsetpos");
	check(zed_getc(stream), EOF, "the third end");
	check(zed_fseeko(stream, 0, SEEK_SET), 0, "fseeko");
	check(zed_getc(stream), 'a', "the byte after fseeko");
	check(zed_getc(stream), 'b', "the last byte");
	check(zed_getc(stream), EOF, "the fourth end");
	zed_rewind(stream);
	check(zed_getc(stream), 'a', "the byte after rewind");
	zed_fclose(stream);

	/* A terminal cannot seek. */
	case_name = "seek that fails";
	set_terminal(steps, 2);
	stream = open_stream(TERMINAL_FD, "r");
	check(zed_getc(stream), EOF, "the end");
	check(zed_fseek(stream, 0L, SEEK_CUR), -1, "fseek");
	check(zed_feof(stream), 1, "the indicator stays set");
	check(zed_getc(stream), EOF, "still the end");
	check(read_calls, 1, "reads");
	zed_fclose(stream);
}

/* The error indicator does not stop a read. */
static void
test_error(void)
{
	static const int steps[] = { STEP_ERROR, 'a', STEP_END, 'b' };
	struct __stdio_file *stream;

	/* An error is no end. */
	case_name = "error";
	set_terminal(steps, 4);
	stream = open_stream(TERMINAL_FD, "r");
	check(zed_getc(stream), EOF, "the error");
	check(zed_ferror(stream), 1, "the error indicator");
	check(zed_feof(stream), 0, "the end-of-file indicator");

	/* The next call reads, and the error indicator stays. */
	check(zed_getc(stream), 'a', "the byte after the error");
	check(zed_ferror(stream), 1, "the error indicator stays");
	check(read_calls, 2, "reads");

	/* The end after it stays the end. */
	check(zed_getc(stream), EOF, "the end");
	check(zed_getc(stream), EOF, "the end again");
	check(read_calls, 3, "reads up to the end");
	zed_fclose(stream);
}

/* The other functions that touch a stream: which clear the indicator and which do not. */
static void
test_others(void)
{
	static const int steps[] = { STEP_END, 'b' };
	struct __stdio_file *stream;

	/* fpurge clears it. */
	case_name = "fpurge";
	set_terminal(steps, 2);
	stream = open_stream(TERMINAL_FD, "r");
	check(zed_getc(stream), EOF, "the end");
	check(zed_fpurge(stream), 0, "fpurge");
	check(zed_getc(stream), 'b', "the byte after fpurge");
	zed_fclose(stream);

	/* __fpurge leaves it. */
	case_name = "__fpurge";
	set_terminal(steps, 2);
	stream = open_stream(TERMINAL_FD, "r");
	check(zed_getc(stream), EOF, "the end");
	zed___fpurge(stream);
	check(zed_getc(stream), EOF, "still the end");
	check(read_calls, 1, "reads");
	zed_fclose(stream);

	/* freopen makes the stream anew; it takes the terminal's descriptor. */
	case_name = "freopen";
	set_terminal(steps, 2);
	stream = open_stream(TERMINAL_FD, "r");
	check(zed_getc(stream), EOF, "the end");
	stream = zed_freopen("any", "r", stream);
	check(stream != NULL, 1, "freopen");
	check(zed_feof(stream), 0, "the indicator after freopen");
	check(zed_getc(stream), 'b', "the byte after freopen");
	zed_fclose(stream);

	/* A write at the end goes out, and the indicator still stands for the next read. */
	case_name = "write at the end";
	set_regular("a");
	stream = open_stream(REGULAR_FD, "r+");
	check(zed_getc(stream), 'a', "the only byte");
	check(zed_getc(stream), EOF, "the end");
	check((long)zed_fwrite("b", 1, 1, stream), 1, "the write");
	check(zed_fflush(stream), 0, "fflush");
	check((long)regular_size, 2, "the file has grown");
	check(zed_getc(stream), EOF, "still the end");
	check(zed_fseek(stream, -1L, SEEK_END), 0, "fseek");
	check(zed_getc(stream), 'b', "the byte written");
	zed_fclose(stream);
}

/* A cookie's read function, which gives the steps of the terminal. */
static int
cookie_read(
	void *cookie,
	char *buffer,
	int length)
{
	long result;

	(void)cookie;

	/* Succeeded: what the terminal gives. */
	result = terminal_read(buffer, (size_t)length);
	return (int)result;
}

/* Streams without a descriptor obey the indicator too. */
static void
test_cookies(void)
{
	static const int steps[] = { 'a', STEP_END, 'b' };
	struct __stdio_file *stream;
	char memory[] = "m";

	/* funopen. */
	case_name = "funopen";
	set_terminal(steps, 3);
	stream = zed_funopen(NULL, cookie_read, NULL, NULL, NULL);
	check(stream != NULL, 1, "funopen");
	check(zed_setvbuf(stream, NULL, buffering, 0), 0, "setvbuf");
	check(zed_getc(stream), 'a', "the byte");
	check(zed_getc(stream), EOF, "the end");
	check(zed_getc(stream), EOF, "the end again");
	check(read_calls, 2, "reads");
	zed_clearerr(stream);
	check(zed_getc(stream), 'b', "the byte after clearerr");
	zed_fclose(stream);

	/* fmemopen. */
	case_name = "fmemopen";
	stream = zed_fmemopen(memory, 1, "r");
	check(stream != NULL, 1, "fmemopen");
	check(zed_getc(stream), 'm', "the byte");
	check(zed_getc(stream), EOF, "the end");
	check(zed_getc(stream), EOF, "the end again");
	zed_rewind(stream);
	check(zed_getc(stream), 'm', "the byte after rewind");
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
		test_short();
		test_ungetc();
		test_seek();
		test_error();
		test_others();
		test_cookies();
	}

	/* Reports the outcome. */
	printf("%d checks, %d failed\n", total, failed);
	if (failed != 0)
		return 1;
	return 0;
}

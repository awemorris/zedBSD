/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests that getdelim, fgetwc, fgetws and fgetln hold the stream lock across
 * their read loop and feof check, and preserve errno across unlocking.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "uapi/syscall.h"

#define KERNEL_EIO 5
#define KERNEL_EILSEQ 61
#define KERNEL_ESPIPE 49
#define LIBRARY_IONBF 2
#define TERMINAL_FD 5

#define STEP_END (-1)
#define STEP_ERROR (-2)

struct __stdio_file;

extern int *zed___libc_errno_location(void);
struct __stdio_file *zed_fdopen(int descriptor, const char *mode);
int zed_setvbuf(struct __stdio_file *stream, char *buffer, int mode, size_t size);
int zed_fclose(struct __stdio_file *stream);
int zed_fgetc(struct __stdio_file *stream);
ssize_t zed_getdelim(char **line, size_t *capacity, int delimiter, struct __stdio_file *stream);
char *zed_fgetln(struct __stdio_file *stream, size_t *length);
wint_t zed_fgetwc(struct __stdio_file *stream);
wchar_t *zed_fgetws(wchar_t *buffer, int size, struct __stdio_file *stream);
int zed_feof(struct __stdio_file *stream);
int zed_ferror(struct __stdio_file *stream);

intptr_t __syscall6(uint32_t number, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f);
uintptr_t __stdio_thread_token(void);
void __stdio_lock_wait(volatile uint32_t *word);
void __stdio_lock_wake(volatile uint32_t *word);
size_t zed_mb_cur_max(void);
int zed_mbsinit(const void *state);
size_t zed_mbrtowc(wchar_t *result, const char *bytes, size_t count, void *state);

static pthread_mutex_t lock_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t lock_cond = PTHREAD_COND_INITIALIZER;

static pthread_mutex_t race_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t race_cond = PTHREAD_COND_INITIALIZER;

static const int *terminal_steps;
static size_t terminal_count;
static size_t terminal_next;
static int step_error_reached;
static int waiter_entered;
static int reader2_done;
static int race_active;
static pthread_t reader1_thread;
static struct __stdio_file *shared_stream;
static int total;
static int failed;
static const char *case_name;

/* Records one check outcome. */
static void
check(
	long got,
	long expected,
	const char *what)
{
	total++;
	if (got == expected)
		return;

	failed++;
	printf("FAIL %s, %s: expected %ld got %ld\n", case_name, what, expected, got);
}

/* Identifies each pthread as a non-zero stream lock owner token. */
uintptr_t
__stdio_thread_token(void)
{
	return (uintptr_t)pthread_self();
}

/* Waits until the stream lock word clears, announcing entry to the race test. */
void
__stdio_lock_wait(
	volatile uint32_t *word)
{
	pthread_mutex_lock(&race_mutex);
	waiter_entered = 1;
	pthread_cond_broadcast(&race_cond);
	pthread_mutex_unlock(&race_mutex);

	pthread_mutex_lock(&lock_mutex);
	while (__atomic_load_n(word, __ATOMIC_ACQUIRE) != 0)
		pthread_cond_wait(&lock_cond, &lock_mutex);
	pthread_mutex_unlock(&lock_mutex);
}

/* Wakes any waiter on the stream lock and lets the second reader finish first. */
void
__stdio_lock_wake(
	volatile uint32_t *word)
{
	(void)word;

	pthread_mutex_lock(&lock_mutex);
	pthread_cond_broadcast(&lock_cond);
	pthread_mutex_unlock(&lock_mutex);

	/*
	 * When the race hook is armed, wait until thread 2 drains the stream to
	 * EOF before thread 1 continues.  With outer locking, this fires only
	 * after the outer reader finishes its feof check and unlocks.
	 */
	pthread_mutex_lock(&race_mutex);
	if (race_active != 0 && pthread_equal(pthread_self(), reader1_thread)) {
		while (reader2_done == 0)
			pthread_cond_wait(&race_cond, &race_mutex);
	}
	pthread_mutex_unlock(&race_mutex);
}

/* Implements the terminal read steps and pauses on error until thread 2 blocks. */
static long
terminal_read(
	char *buffer,
	size_t length)
{
	int step;

	if (terminal_next == terminal_count || length == 0)
		return 0;
	step = terminal_steps[terminal_next];
	terminal_next++;

	if (step == STEP_END)
		return 0;
	if (step == STEP_ERROR) {
		pthread_mutex_lock(&race_mutex);
		if (race_active != 0) {
			step_error_reached = 1;
			pthread_cond_broadcast(&race_cond);
			while (waiter_entered == 0)
				pthread_cond_wait(&race_cond, &race_mutex);
		}
		pthread_mutex_unlock(&race_mutex);
		return -KERNEL_EIO;
	}

	buffer[0] = (char)step;
	return 1;
}

/* Stand-in kernel system calls for the unbuffered terminal stream. */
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
	(void)d;
	(void)e;
	(void)f;

	if (number == KERN_SYS_read && a == TERMINAL_FD)
		return terminal_read((char *)b, c);
	if (number == KERN_SYS_lseek)
		return -KERNEL_ESPIPE;
	return 0;
}

/* Supports two-byte characters so fgetwc can fail mid-character. */
size_t
zed_mb_cur_max(void)
{
	return 2;
}

/* Checks whether the test mbstate holds no pending lead byte. */
int
zed_mbsinit(
	const void *state)
{
	const unsigned char *pending;

	pending = state;
	return *pending == 0 ? 1 : 0;
}

/* Decodes single bytes or a two-byte sequence beginning with >= 0xc0. */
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

	if (*pending != 0) {
		*result = (wchar_t)(((unsigned int)*pending << 8) | byte);
		*pending = 0;
		return 1;
	}
	if (byte >= 0xc0) {
		*pending = byte;
		return (size_t)-2;
	}
	*result = (wchar_t)byte;
	return 1;
}

/* Second thread: reads the stream until EOF, setting stream->eof. */
static void *
reader2_main(
	void *argument)
{
	(void)argument;

	pthread_mutex_lock(&race_mutex);
	while (step_error_reached == 0)
		pthread_cond_wait(&race_cond, &race_mutex);
	pthread_mutex_unlock(&race_mutex);

	while (zed_fgetc(shared_stream) != EOF) {
	}

	pthread_mutex_lock(&race_mutex);
	reader2_done = 1;
	pthread_cond_broadcast(&race_cond);
	pthread_mutex_unlock(&race_mutex);
	return NULL;
}

/* Prepares the stream and launches the second thread for one race case. */
static struct __stdio_file *
start_race(
	const char *name,
	const int *steps,
	size_t count,
	pthread_t *thread)
{
	struct __stdio_file *stream;

	case_name = name;
	terminal_steps = steps;
	terminal_count = count;
	terminal_next = 0;

	stream = zed_fdopen(TERMINAL_FD, "r");
	if (stream == NULL) {
		printf("FAIL %s: fdopen returned NULL\n", name);
		exit(1);
	}
	check(zed_setvbuf(stream, NULL, LIBRARY_IONBF, 0), 0, "setvbuf");

	*zed___libc_errno_location() = 0;

	pthread_mutex_lock(&race_mutex);
	step_error_reached = 0;
	waiter_entered = 0;
	reader2_done = 0;
	race_active = 1;
	reader1_thread = pthread_self();
	shared_stream = stream;
	pthread_mutex_unlock(&race_mutex);

	if (pthread_create(thread, NULL, reader2_main, NULL) != 0) {
		printf("FAIL %s: pthread_create failed\n", name);
		exit(1);
	}

	return stream;
}

/* Joins thread 2 and tears down the stream after a race case. */
static void
finish_race(
	struct __stdio_file *stream,
	pthread_t thread)
{
	pthread_join(thread, NULL);

	pthread_mutex_lock(&race_mutex);
	race_active = 0;
	shared_stream = NULL;
	pthread_mutex_unlock(&race_mutex);

	zed_fclose(stream);
}

/* Verifies getdelim rejects a cut line when another thread reads EOF concurrently. */
static void
test_getdelim(void)
{
	static const int steps[] = { 'a', STEP_ERROR, STEP_END };
	struct __stdio_file *stream;
	pthread_t thread;
	char *line;
	size_t capacity;
	ssize_t length;

	stream = start_race("getdelim", steps, 3, &thread);
	line = NULL;
	capacity = 0;
	length = zed_getdelim(&line, &capacity, '\n', stream);
	check((long)length, -1, "return value on cut line");
	check(*zed___libc_errno_location(), KERNEL_EIO, "errno preserved");
	free(line);
	finish_race(stream, thread);
}

/* Verifies fgetln rejects a cut line when another thread reads EOF concurrently. */
static void
test_fgetln(void)
{
	static const int steps[] = { 'a', STEP_ERROR, STEP_END };
	struct __stdio_file *stream;
	pthread_t thread;
	size_t length;
	char *line;

	stream = start_race("fgetln", steps, 3, &thread);
	length = 99;
	line = zed_fgetln(stream, &length);
	check(line == NULL ? 1 : 0, 1, "NULL on cut line");
	check(*zed___libc_errno_location(), KERNEL_EIO, "errno preserved");
	finish_race(stream, thread);
}

/* Verifies fgetwc preserves read error errno rather than setting EILSEQ. */
static void
test_fgetwc(void)
{
	static const int steps[] = { 0xc3, STEP_ERROR, STEP_END };
	struct __stdio_file *stream;
	pthread_t thread;
	wint_t result;

	stream = start_race("fgetwc", steps, 3, &thread);
	result = zed_fgetwc(stream);
	check(result == WEOF ? 1 : 0, 1, "WEOF on cut sequence");
	check(*zed___libc_errno_location(), KERNEL_EIO, "errno not overwritten by EILSEQ");
	finish_race(stream, thread);
}

/* Verifies fgetwc marks the stream when the input ends inside a character. */
static void
test_fgetwc_cut(void)
{
	static const int steps[] = { 0xc3, STEP_END };
	struct __stdio_file *stream;
	wint_t result;

	/* One thread reads alone here, so the race hooks stay off. */
	case_name = "fgetwc-cut";
	terminal_steps = steps;
	terminal_count = 2;
	terminal_next = 0;
	stream = zed_fdopen(TERMINAL_FD, "r");
	check(zed_setvbuf(stream, NULL, LIBRARY_IONBF, 0), 0, "setvbuf");

	result = zed_fgetwc(stream);
	check(result == WEOF ? 1 : 0, 1, "WEOF on a character cut by the end");
	check(*zed___libc_errno_location(), KERNEL_EILSEQ, "EILSEQ on a cut character");
	check(zed_ferror(stream) != 0 ? 1 : 0, 1, "error indicator on a cut character");
	zed_fclose(stream);
}

/* Verifies fgetws rejects a cut line when another thread reads EOF concurrently. */
static void
test_fgetws(void)
{
	static const int steps[] = { 'a', STEP_ERROR, STEP_END };
	struct __stdio_file *stream;
	pthread_t thread;
	wchar_t buffer[16];
	wchar_t *result;

	stream = start_race("fgetws", steps, 3, &thread);
	result = zed_fgetws(buffer, 16, stream);
	check(result == NULL ? 1 : 0, 1, "NULL on cut wide line");
	check(*zed___libc_errno_location(), KERNEL_EIO, "errno preserved");
	finish_race(stream, thread);
}

int
main(void)
{
	test_getdelim();
	test_fgetln();
	test_fgetwc();
	test_fgetwc_cut();
	test_fgetws();

	printf("%d checks, %d failed\n", total, failed);
	return failed != 0 ? 1 : 0;
}

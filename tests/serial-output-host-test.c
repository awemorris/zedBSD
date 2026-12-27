/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the serial console's output routing on the host.
 *
 * It checks that the console's characters go to the hardware layer's
 * console until a board gives its send function, that they go to that
 * function afterwards and never to the hardware layer's console again,
 * that the kernel's character path is published only when nobody else has
 * published one, and that a second or a missing send function changes
 * nothing.  It also checks what reaches the line: terminal output goes to
 * the board's function byte for byte, an escape sequence and a NUL
 * included, and a newline of the kernel's own gets one carriage return.
 *
 * The console keeps its state in the file, so every case runs in a process
 * of its own, and the case's exit status is the number of checks that
 * failed.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -Isrc -Iinclude \
 *      src/drivers/generic/serial-console.c \
 *      tests/serial-output-host-test.c -o build/tmp/serial-output-host-test
 *   build/tmp/serial-output-host-test
 */

#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <drivers/generic/serial-console.h>
#include <kern/klog.h>
#include <kern/platform.h>
#include <kern/text-display.h>
#include <kern/tty.h>

/*
 * The HAL's character path, which publishing a console sets; the same
 * variable the hardware layer defines.  The routine a console published
 * to draw with is kept apart, as the log keeps it.
 */
void (*kernel_putc)(int c);
static kern_log_console_fn published_draw;

/*
 * The text operations the console registered, kept so the cases can write
 * through them as /dev/console does.
 */
static const struct kern_text_ops *registered_ops;

/*
 * The last character each destination received, or -1 for none, and how
 * many it received.
 */
static int early_last = -1;
static unsigned early_count;
static int first_last = -1;
static unsigned first_count;
static int second_last = -1;
static unsigned second_count;

/* Every character the first function received, in order, as far as it holds. */
static unsigned char first_bytes[64];

/*
 * The number of checks that failed in this process.
 *
 * Every check adds to it on failure; a case returns it as its exit status.
 */
static unsigned test_failures;

static void test_expect(int condition, const char *what);
static void first_output(int character);
static void second_output(int character);
static void other_kernel_putc(int character);
static void log_hal_putc(int character);
static void test_prepare(void);
static unsigned test_before_set(void);
static unsigned test_after_set(void);
static unsigned test_published_before(void);
static unsigned test_second_set(void);
static unsigned test_missing_function(void);
static unsigned test_fatal_before_set(void);
static unsigned test_fatal_after_set(void);
static unsigned test_line_write_before_set(void);
static unsigned test_line_write_after_set(void);
static unsigned test_newlines(void);
static unsigned test_newline_before_set(void);
static void test_expect_line(const char *expected, size_t length, const char *what);
static int test_run_case(unsigned (*body)(void), const char *name);

/*
 * Stands for the hardware layer's console: records the character.
 */
void
kern_console_early_putc(
	int character)
{
	/* Remembers what the hardware layer's console was asked to write. */
	early_last = character;
	early_count++;
}

/*
 * Stands for the text layer's character path the console publishes.
 */
void
kern_text_kernel_putc(
	int character)
{
	/* The cases never write through it; they compare its address. */
	(void)character;
}

/*
 * Stands for the text layer's character path for the HAL's characters.
 */
void
kern_text_kernel_putc_try(
	int character)
{
	/* The cases never write through it. */
	(void)character;
}

/*
 * Stands for the log's publication: keeps the routine and sets the HAL's path.
 */
void
kern_log_console_publish(
	kern_log_console_fn draw,
	kern_log_console_fn draw_hal)
{
	(void)draw_hal;

	/* Ignores a missing routine, as the log does. */
	if (draw == NULL)
		return;

	/* The routine comes first, then the path the HAL prints through. */
	published_draw = draw;
	kernel_putc = log_hal_putc;
}

/*
 * Stands for the log's report of the published routine.
 */
kern_log_console_fn
kern_log_console_current(
	void)
{
	/* The routine a console published, if any. */
	return published_draw;
}

/*
 * Stands for the text layer's registration: keeps the operations.
 */
void
kern_text_register(
	const struct kern_text_ops *ops)
{
	/* Keeps the table so a case can write through it. */
	registered_ops = ops;
}

/*
 * Stands for the line discipline's input: nothing is typed in these cases.
 */
void
tty_console_input_byte_status(
	uint8_t byte,
	enum tty_line_error error)
{
	/* The cases only write. */
	(void)byte;
	(void)error;
}

/*
 * Runs every case and reports the outcome.
 */
int
main(
	void)
{
	int passed;
	int cases;

	/* Runs each case in a process of its own. */
	passed = 0;
	cases = 0;
	passed += test_run_case(test_before_set, "before a board gives its function");
	passed += test_run_case(test_after_set, "after a board gives its function");
	passed += test_run_case(test_published_before, "another console published first");
	passed += test_run_case(test_second_set, "a second function");
	passed += test_run_case(test_missing_function, "a missing function");
	passed += test_run_case(test_fatal_before_set, "a panic character before a board gives its function");
	passed += test_run_case(test_fatal_after_set, "a panic character after a board gives its function");
	passed += test_run_case(test_line_write_before_set, "terminal output before a board gives its function");
	passed += test_run_case(test_line_write_after_set, "terminal output after a board gives its function");
	passed += test_run_case(test_newlines, "the kernel's newlines on the line");
	passed += test_run_case(test_newline_before_set, "a newline before a board gives its function");
	cases = 11;

	/* Reports a failed case. */
	if (passed != cases) {
		printf("serial-output-host-test: FAIL %d of %d cases\n", cases - passed, cases);
		return 1;
	}

	/* Reports that every case held. */
	printf("serial-output-host-test: PASS %d\n", passed);
	return 0;
}

/* Reports a failed check and counts it. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* A check that holds needs no report. */
	if (condition)
		return;

	/* Names the failed check. */
	printf("FAIL: %s\n", what);
	test_failures++;
}

/* Stands for a board's UART send function. */
static void
first_output(
	int character)
{
	/* Remembers what the board's function was asked to write. */
	if (first_count < sizeof(first_bytes))
		first_bytes[first_count] = (unsigned char)character;
	first_last = character;
	first_count++;
}

/* Stands for a second board's UART send function. */
static void
second_output(
	int character)
{
	/* Remembers what the second function was asked to write. */
	second_last = character;
	second_count++;
}

/* Stands for another console's character path, published before the serial console's. */
static void
other_kernel_putc(
	int character)
{
	/* The cases never write through it; they compare its address. */
	(void)character;
}

/* Stands for the log's entry the HAL prints through. */
static void
log_hal_putc(
	int character)
{
	/* The cases never write through it; they compare its address. */
	(void)character;
}

/* Publishes the console as a board's start-up does, so its operations are known. */
static void
test_prepare(
	void)
{
	/* Registers the console's text operations. */
	drv_serial_console_init();
}

/* Checks that the hardware layer's console takes the characters until a board gives a function. */
static unsigned
test_before_set(
	void)
{
	/* Writes one character through the console's operations. */
	test_prepare();
	test_expect(registered_ops != NULL, "the console registered its operations");
	registered_ops->putc('a');

	/* The hardware layer's console has it and the kernel's path is not published. */
	test_expect(early_count == 1U && early_last == 'a', "the hardware layer's console got the character");
	test_expect(first_count == 0U, "no board function was called");
	test_expect(kernel_putc == NULL, "the kernel's path is not published yet");
	test_expect(kern_log_console_current() == NULL, "no routine is published yet");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that a board's function takes the characters and the kernel's path is published. */
static unsigned
test_after_set(
	void)
{
	/* Gives the board's function and writes one character. */
	test_prepare();
	drv_serial_console_set_output(first_output);
	registered_ops->putc('b');

	/* The board's function has it and the hardware layer's console does not. */
	test_expect(first_count == 1U && first_last == 'b', "the board's function got the character");
	test_expect(early_count == 0U, "the hardware layer's console was not called");

	/* The kernel's own characters are the text layer's path. */
	test_expect(kern_log_console_current() == kern_text_kernel_putc, "the published routine is the text layer's");
	test_expect(kernel_putc == log_hal_putc, "the HAL prints through the log");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that a path another console published first is left alone. */
static unsigned
test_published_before(
	void)
{
	/* Publishes another console first, then gives the board's function. */
	test_prepare();
	kern_log_console_publish(other_kernel_putc, NULL);
	drv_serial_console_set_output(first_output);
	registered_ops->putc('c');

	/* The other console keeps the kernel's path; the console's characters still go to the board. */
	test_expect(kern_log_console_current() == other_kernel_putc, "the other console's routine was kept");
	test_expect(first_count == 1U && first_last == 'c', "the board's function got the character");
	test_expect(early_count == 0U, "the hardware layer's console was not called");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that a second function is ignored, including its publication. */
static unsigned
test_second_set(
	void)
{
	/* Gives the first function, then takes the published path away as another owner might. */
	test_prepare();
	drv_serial_console_set_output(first_output);
	kernel_putc = NULL;
	published_draw = NULL;

	/* Gives a second function. */
	drv_serial_console_set_output(second_output);
	registered_ops->putc('d');

	/* The first function stays, and nothing is published again. */
	test_expect(first_count == 1U && first_last == 'd', "the first function kept the characters");
	test_expect(second_count == 0U, "the second function was not called");
	test_expect(kernel_putc == NULL && kern_log_console_current() == NULL, "the second call published nothing");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that a missing function changes nothing. */
static unsigned
test_missing_function(
	void)
{
	/* Gives no function and writes one character. */
	test_prepare();
	drv_serial_console_set_output(NULL);
	registered_ops->putc('e');

	/* The hardware layer's console still has it and nothing is published. */
	test_expect(early_count == 1U && early_last == 'e', "the hardware layer's console got the character");
	test_expect(kernel_putc == NULL, "nothing was published");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that a panic report's character reaches the hardware layer's console before a board gives a function. */
static unsigned
test_fatal_before_set(
	void)
{
	/* The console has the fatal operation panic_puts() writes through. */
	test_prepare();
	test_expect(registered_ops != NULL && registered_ops->putc_fatal != NULL,
		    "the console has a putc_fatal operation");
	if (registered_ops == NULL || registered_ops->putc_fatal == NULL)
		return test_failures;

	/* Writes one character of a report. */
	registered_ops->putc_fatal('f');
	test_expect(early_count == 1U && early_last == 'f', "the hardware layer's console got the character");
	test_expect(first_count == 0U, "no board function was called");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that a panic report's character reaches the board's function and nothing else. */
static unsigned
test_fatal_after_set(
	void)
{
	/* Gives the board's function; the kernel's path is the text layer's, as panic_puts() tests. */
	test_prepare();
	drv_serial_console_set_output(first_output);
	test_expect(kern_log_console_current() == kern_text_kernel_putc, "panic_puts() takes the putc_fatal path");
	test_expect(registered_ops != NULL && registered_ops->putc_fatal != NULL,
		    "the console has a putc_fatal operation");
	if (registered_ops == NULL || registered_ops->putc_fatal == NULL)
		return test_failures;

	/* Writes one character of a report. */
	registered_ops->putc_fatal('g');
	test_expect(first_count == 1U && first_last == 'g', "the board's function got the character");
	test_expect(early_count == 0U, "the hardware layer's console was not called");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that terminal output is not taken before a board gives a function. */
static unsigned
test_line_write_before_set(
	void)
{
	int line_only;

	/* The operation exists and reports that the characters take the ordinary path. */
	test_prepare();
	test_expect(registered_ops != NULL && registered_ops->line_write != NULL,
		    "the console has a line_write operation");
	if (registered_ops == NULL || registered_ops->line_write == NULL)
		return test_failures;
	line_only = registered_ops->line_write("x\r\n", 3);

	/* Nothing was sent anywhere. */
	test_expect(line_only == 0, "line_write reports 0 before the send function");
	test_expect(early_count == 0U && first_count == 0U, "nothing was sent");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that terminal output reaches the board's function as it is. */
static unsigned
test_line_write_after_set(
	void)
{
	static const char sent[] = "a\033[1D\r\n\0\nzz";
	int line_only;

	/* Gives the board's function. */
	test_prepare();
	drv_serial_console_set_output(first_output);
	test_expect(registered_ops != NULL && registered_ops->line_write != NULL,
		    "the console has a line_write operation");
	if (registered_ops == NULL || registered_ops->line_write == NULL)
		return test_failures;

	/* Sends all but the last two bytes: the length, not a NUL, ends the run. */
	line_only = registered_ops->line_write(sent, sizeof(sent) - 3U);

	/* The line is the whole console and has exactly those bytes. */
	test_expect(line_only == 1, "line_write reports the line is the whole console");
	test_expect_line("a\033[1D\r\n\0\n", 9, "the escape sequence, CR LF, NUL and a lone LF are unchanged");
	test_expect(early_count == 0U, "the hardware layer's console was not called");
	test_expect(registered_ops->draw == NULL, "a line console has no draw operation");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that a newline of the kernel's own, a panic's included, gets one carriage return. */
static unsigned
test_newlines(
	void)
{
	/* Gives the board's function and writes through both character operations. */
	test_prepare();
	drv_serial_console_set_output(first_output);
	registered_ops->putc('h');
	registered_ops->putc('\n');
	registered_ops->putc_fatal('i');
	registered_ops->putc_fatal('\n');

	/* Each newline is one carriage return and one line feed. */
	test_expect_line("h\r\ni\r\n", 6, "each of the kernel's newlines is CR LF");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that the hardware layer's console, which adds its own return, gets the bare newline. */
static unsigned
test_newline_before_set(
	void)
{
	/* Writes a newline before there is a send function. */
	test_prepare();
	registered_ops->putc('\n');

	/* The hardware layer's console got the newline and nothing else. */
	test_expect(early_count == 1U && early_last == '\n', "the hardware layer's console got only the newline");

	/* Reports how many checks failed. */
	return test_failures;
}

/* Checks that the first function received exactly the expected bytes. */
static void
test_expect_line(
	const char *expected,
	size_t length,
	const char *what)
{
	int same;

	/* The count first, so that the comparison stays inside what was recorded. */
	same = 0;
	if (first_count == length && memcmp(first_bytes, expected, length) == 0)
		same = 1;
	test_expect(same, what);
}

/* Runs one case in a process of its own and reports whether it passed. */
static int
test_run_case(
	unsigned (*body)(void),
	const char *name)
{
	pid_t child;
	pid_t waited;
	int status;
	int exited;
	int exit_code;
	unsigned failures;

	/* Flushes output so the child does not repeat it. */
	fflush(stdout);

	/* Starts the process the case runs in. */
	child = fork();
	if (child < 0) {
		printf("FAIL: %s: fork failed\n", name);
		return 0;
	}

	/* The child runs the case and exits with the number of failed checks. */
	if (child == 0) {
		failures = body();
		fflush(stdout);

		/* Keeps the status within what a process can report. */
		if (failures > 100U)
			failures = 100U;

		/* Ends the case's process with the number of failed checks. */
		_exit((int)failures);
	}

	/* Waits for the case to end. */
	waited = waitpid(child, &status, 0);
	if (waited != child) {
		printf("FAIL: %s: wait failed\n", name);
		return 0;
	}

	/* A case that crashed fails. */
	exited = WIFEXITED(status);
	if (!exited) {
		printf("FAIL: case: %s\n", name);
		return 0;
	}

	/* A case that failed a check fails. */
	exit_code = WEXITSTATUS(status);
	if (exit_code != 0) {
		printf("FAIL: case: %s\n", name);
		return 0;
	}

	/* Succeeded: every check of the case held. */
	return 1;
}

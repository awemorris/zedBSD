/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what sysinst writes about its work: the sentences for a person
 * and the lines that other programs read.  The expected text is written out
 * here from the description of the two forms, and each call is made with the
 * standard output and the standard error turned to a file each.  The line of a
 * download is checked on a terminal, a pseudo-terminal whose width the test
 * sets and whose output processing it turns off.
 *
 *   sh tests/sysinst-output-host-test.sh
 *
 * It prints "sysinst-output-host-test: PASS" at the end.
 */

#include "../userland/base/sysinst/report.c"

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

/* The longest text one check writes. */
#define OUTPUT_TEXT_MAX		4096

/* The two files the standard streams are turned to while a call is made. */
static FILE *captured_output;
static FILE *captured_error;

/* The real standard streams, kept to be put back. */
static int saved_output;
static int saved_error;

/* The number of checks that did not hold. */
static int failures;

/* The two ends of the pseudo-terminal the progress of a download is written to. */
static int terminal_master;
static int terminal_slave;

static void capture_start(void);
static void capture_read(FILE *file, char *text, size_t capacity);
static void capture_check(const char *what, const char *output, const char *error);
static void check_size(uint64_t size, const char *expected);
static void check_steps_machine(void);
static void check_steps_person(void);
static void check_messages_machine(void);
static void check_messages_person(void);
static void check_plan_machine(void);
static void check_plan_person(void);
static void terminal_open(void);
static void terminal_width(unsigned columns);
static void terminal_start(void);
static void terminal_check(const char *what, const char *expected);
static void terminal_show(const char *text);
static void check_progress_machine(void);
static void check_progress_pipe(void);
static void check_progress_terminal(void);
static void check_packages_machine(void);
static void check_packages_person(void);
static void check_rows_pipe(void);
static void check_rows_terminal(void);
static void rows_of_the_example(void);

int
main(
	void)
{
	/* The files the streams are turned to. */
	captured_output = tmpfile();
	captured_error = tmpfile();
	if (captured_output == NULL || captured_error == NULL) {
		perror("tmpfile");
		return 1;
	}

	/* The lines for a program. */
	report_set_machine(1);
	check_steps_machine();
	check_messages_machine();
	check_plan_machine();
	check_progress_machine();
	check_packages_machine();

	/* The sentences for a person. */
	report_set_machine(0);
	check_steps_person();
	check_messages_person();
	check_plan_person();
	check_progress_pipe();
	check_packages_person();
	check_rows_pipe();
	terminal_open();
	check_progress_terminal();
	check_rows_terminal();

	/* The sizes. */
	check_size(0, "0 bytes");
	check_size(1, "1 byte");
	check_size(999, "999 bytes");
	check_size(1000, "1.0 KB");
	check_size(14700000, "14.7 MB");
	check_size(2100000000, "2.1 GB");

	/* Reports how the checks ended. */
	if (failures != 0) {
		printf("sysinst-output-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("sysinst-output-host-test: PASS\n");
	return 0;
}

/* Turns the standard output and the standard error to the two files, emptied. */
static void
capture_start(
	void)
{
	/* What was written before stays on the real streams. */
	fflush(stdout);
	fflush(stderr);

	/* Empties the files and puts them in the streams' places. */
	rewind(captured_output);
	rewind(captured_error);
	if (ftruncate(fileno(captured_output), 0) != 0 || ftruncate(fileno(captured_error), 0) != 0) {
		perror("ftruncate");
		exit(1);
	}
	saved_output = dup(1);
	saved_error = dup(2);
	if (saved_output < 0 || saved_error < 0 || dup2(fileno(captured_output), 1) < 0 || dup2(fileno(captured_error), 2) < 0) {
		exit(1);
	}
}

/* Reads what one of the two files holds. */
static void
capture_read(
	FILE *file,
	char *text,
	size_t capacity)
{
	ssize_t length;

	/* From the start of the file. */
	length = pread(fileno(file), text, capacity - 1, 0);
	if (length < 0)
		length = 0;
	text[length] = '\0';
}

/* Puts the real streams back and compares what was written with what was expected. */
static void
capture_check(
	const char *what,
	const char *output,
	const char *error)
{
	char written_output[OUTPUT_TEXT_MAX];
	char written_error[OUTPUT_TEXT_MAX];
	int difference_output;
	int difference_error;

	/* Puts the streams back. */
	fflush(stdout);
	fflush(stderr);
	dup2(saved_output, 1);
	dup2(saved_error, 2);
	close(saved_output);
	close(saved_error);

	/* Compares both. */
	capture_read(captured_output, written_output, sizeof(written_output));
	capture_read(captured_error, written_error, sizeof(written_error));
	difference_output = strcmp(written_output, output);
	difference_error = strcmp(written_error, error);
	if (difference_output != 0 || difference_error != 0) {
		printf("FAIL %s\n  stdout: [%s]\n  wanted: [%s]\n  stderr: [%s]\n  wanted: [%s]\n", what, written_output, output, written_error, error);
		failures++;
	}
}

/* Compares the text of a size. */
static void
check_size(
	uint64_t size,
	const char *expected)
{
	char text[64];
	int difference;

	/* Writes the size and compares. */
	report_size_text(size, text, sizeof(text));
	difference = strcmp(text, expected);
	if (difference != 0) {
		printf("FAIL size %llu: [%s], wanted [%s]\n", (unsigned long long)size, text, expected);
		failures++;
	}
}

/* The steps, as a program reads them. */
static void
check_steps_machine(
	void)
{
	/* Each step is one line with its word. */
	capture_start();
	report_step(REPORT_STEP_UPDATE);
	report_step(REPORT_STEP_STAGING);
	report_step(REPORT_STEP_APPLYING);
	report_step(REPORT_STEP_KERNEL);
	report_step(REPORT_STEP_LOADER);
	report_step(REPORT_STEP_PRUNING);
	report_step(REPORT_STEP_DEFAULTS);
	report_step(REPORT_STEP_PACKAGES);
	capture_check("machine steps",
		      "STEP update\nSTEP staging\nSTEP applying\nSTEP kernel\nSTEP loader\nSTEP pruning\nSTEP defaults\nSTEP packages\n",
		      "");

	/* A download is a step that names what it downloads. */
	capture_start();
	report_download("kernel", "r2701-uat-22", 14700000);
	capture_check("machine download", "STEP download kernel r2701-uat-22\n", "");
}

/* The steps, as a person reads them. */
static void
check_steps_person(
	void)
{
	/* Each step is a sentence. */
	capture_start();
	report_step(REPORT_STEP_UPDATE);
	report_step(REPORT_STEP_STAGING);
	report_step(REPORT_STEP_APPLYING);
	report_step(REPORT_STEP_KERNEL);
	report_step(REPORT_STEP_LOADER);
	report_step(REPORT_STEP_PRUNING);
	report_step(REPORT_STEP_DEFAULTS);
	report_step(REPORT_STEP_PACKAGES);
	capture_check("person steps",
		      "Checking for updates...\nUnpacking and checking the files...\nReplacing the system files...\nInstalling the kernel...\n"
		      "Updating the boot loader...\nRemoving old files...\nChecking the default packages...\nUpdating the packages...\n",
		      "");

	/* A download tells the size. */
	capture_start();
	report_download("kernel", "r2701-uat-22", 14700000);
	capture_check("person download", "Downloading kernel r2701-uat-22 (14.7 MB)...\n", "");
}

/* The warnings, the notes, the parts and the endings, as a program reads them. */
static void
check_messages_machine(
	void)
{
	/* A warning is a WARN line on the standard output. */
	capture_start();
	report_warning("the kernel was not upgraded");
	report_warning("default packages not installed: %s (run sysinst install %s)", "mozc", "mozc");
	capture_check("machine warnings", "WARN the kernel was not upgraded\nWARN default packages not installed: mozc (run sysinst install mozc)\n", "");

	/* The boot loader's notes. */
	capture_start();
	report_loader_kept("no ESP at /boot/efi");
	report_loader_updated("EFI/BOOT/BOOTX64.EFI");
	report_loader_not_kept("not enough room in the ESP");
	report_loader_advice("Copy the loader of the release by hand.");
	capture_check("machine loader",
		      "NOTE loader-not-updated: no ESP at /boot/efi\nNOTE loader-updated: EFI/BOOT/BOOTX64.EFI\n"
		      "NOTE loader-not-kept: not enough room in the ESP\n"
		      "NOTE loader-advice: Copy the loader of the release by hand.\n",
		      "");

	/* A part that stays, and the parts and packages that have nothing to say. */
	capture_start();
	report_part_current("kernel", "r2701-uat-22");
	report_part_absent("rootfs");
	report_packages_current();
	report_unchanged();
	capture_check("machine current", "kernel is at r2701-uat-22\nevery installed package is up to date\n", "");

	/* The endings: the two that restart are written the same way. */
	capture_start();
	report_ending(REPORT_ENDING_CURRENT);
	capture_check("machine ending current", "DONE up-to-date\n", "");
	capture_start();
	report_ending(REPORT_ENDING_UPGRADED);
	capture_check("machine ending upgraded", "DONE upgraded\n", "");
	capture_start();
	report_ending(REPORT_ENDING_RESTART);
	capture_check("machine ending restart", "Upgrade complete. Please reboot to run the new kernel.\nDONE reboot-required\n", "");
	capture_start();
	report_ending(REPORT_ENDING_RESTART_PARTIAL);
	capture_check("machine ending partial", "Upgrade complete. Please reboot to run the new kernel.\nDONE reboot-required\n", "");
}

/* The warnings, the notes, the parts and the endings, as a person reads them. */
static void
check_messages_person(
	void)
{
	/* A warning goes to the standard error. */
	capture_start();
	report_warning("the kernel was not upgraded");
	capture_check("person warning", "", "sysinst: warning: the kernel was not upgraded\n");

	/* The boot loader. */
	capture_start();
	report_loader_kept("no ESP at /boot/efi");
	report_loader_updated("EFI/BOOT/BOOTX64.EFI");
	report_loader_not_kept("not enough room in the ESP");
	report_loader_advice("Copy the loader of the release by hand.");
	capture_check("person loader",
		      "The boot loader was not updated: no ESP at /boot/efi.\nUpdated the boot loader (EFI/BOOT/BOOTX64.EFI).\n"
		      "The previous boot loader was not kept: not enough room in the ESP.\n"
		      "Copy the loader of the release by hand.\n",
		      "");

	/* A part that stays, one that no release has, and the packages. */
	capture_start();
	report_part_current("kernel", "r2701-uat-22");
	report_part_absent("rootfs");
	report_packages_current();
	capture_check("person current",
		      "kernel is up to date (r2701-uat-22).\nNo release has the rootfs for this machine.\nEvery installed package is up to date.\n", "");

	/* A failure that changed nothing. */
	capture_start();
	report_unchanged();
	capture_check("person unchanged", "", "sysinst: nothing was changed\n");

	/* The endings. */
	capture_start();
	report_ending(REPORT_ENDING_CURRENT);
	capture_check("person ending current", "The system is up to date.\n", "");
	capture_start();
	report_ending(REPORT_ENDING_UPGRADED);
	capture_check("person ending upgraded", "The upgrade is complete. No restart is needed.\n", "");
	capture_start();
	report_ending(REPORT_ENDING_RESTART);
	capture_check("person ending restart", "The upgrade is complete. Restart the computer to use it (reboot).\n", "");
	capture_start();
	report_ending(REPORT_ENDING_RESTART_PARTIAL);
	capture_check("person ending partial",
		      "The system was changed, but not every step worked; see the messages above.\nRestart the computer (reboot), then run sysinst upgrade again.\n", "");
}

/* The plan, as a program reads it. */
static void
check_plan_machine(
	void)
{
	/* A line for each thing; the end of the plan says nothing. */
	capture_start();
	report_plan_part("kernel", "r2701-uat-21", "r2701-uat-22", "zedbsd-kernel-x86_64.tar", 14700000, 0);
	report_plan_default("mozc");
	report_plan_package("chromium", "156.0.1", "156.0.2", 98200000);
	report_plan_end(1);
	capture_check("machine plan", "PLAN kernel r2701-uat-22 zedbsd-kernel-x86_64.tar\nPLAN default mozc\nPLAN package chromium-156.0.2\n", "");
}

/* The plan, as a person reads it. */
static void
check_plan_person(
	void)
{
	/* The plan of the description's example: a part, a default package, an update and a new package. */
	capture_start();
	report_plan_part("kernel", "r2701-uat-21", "r2701-uat-22", "zedbsd-kernel-x86_64.tar", 14700000, 0);
	report_plan_default("mozc");
	report_plan_package("chromium", "156.0.1", "156.0.2", 98200000);
	report_plan_package("libbase", NULL, "2.0", 1200000);
	report_packages_current();
	report_plan_end(1);
	capture_check("person plan",
		      "These will be changed:\n"
		      "  kernel        r2701-uat-21 -> r2701-uat-22, 14.7 MB\n"
		      "  mozc          a default package, to be installed\n"
		      "  chromium      156.0.1 -> 156.0.2, 98.2 MB\n"
		      "  libbase       new: 2.0, 1.2 MB\n"
		      "Total: 114.1 MB.\n"
		      "Nothing was changed (-n).\n",
		      "");

	/* The plan is over: the packages are told again, and an end with nothing before it says nothing was to be done. */
	capture_start();
	report_packages_current();
	report_plan_end(1);
	capture_check("person plan over", "Every installed package is up to date.\nThere is nothing to change.\n", "");
	capture_start();
	report_plan_end(0);
	capture_check("person plan empty", "", "");

	/* The same release again, and a part whose version is not known. */
	capture_start();
	report_plan_part("kernel", "r2701-uat-22", "r2701-uat-22", "zedbsd-kernel-x86_64.tar", 14700000, 0);
	report_plan_part("kernel", "unknown", "r2701-uat-22", "zedbsd-kernel-x86_64.tar", 14700000, 0);
	report_plan_end(0);
	capture_check("person plan again",
		      "These will be changed:\n"
		      "  kernel        r2701-uat-22 again, 14.7 MB\n"
		      "  kernel        unknown -> r2701-uat-22, 14.7 MB\n"
		      "Total: 29.4 MB.\n",
		      "");

	/* Two parts from one file are counted once. */
	capture_start();
	report_plan_part("kernel", "r2701-uat-21", "r2701-uat-22", "zedbsd-system-x86_64.tar", 14700000, 0);
	report_plan_part("rootfs", "r2701-uat-21", "r2701-uat-22", "zedbsd-system-x86_64.tar", 14700000, 1);
	report_plan_end(0);
	capture_check("person plan shared",
		      "These will be changed:\n"
		      "  kernel        r2701-uat-21 -> r2701-uat-22, 14.7 MB\n"
		      "  rootfs        r2701-uat-21 -> r2701-uat-22, in the same file\n"
		      "Total: 14.7 MB.\n",
		      "");

	/* A plan with no size has no total, and a long name is written whole. */
	capture_start();
	report_plan_default("averylongpackagename");
	report_plan_end(1);
	capture_check("person plan default",
		      "These will be changed:\n"
		      "  averylongpackagename  a default package, to be installed\n"
		      "Nothing was changed (-n).\n",
		      "");
}

/* Opens the pseudo-terminal, with no processing of what is written to it. */
static void
terminal_open(
	void)
{
	struct termios settings;
	const char *name;

	/* The two ends. */
	terminal_master = posix_openpt(O_RDWR | O_NOCTTY);
	if (terminal_master < 0 || grantpt(terminal_master) != 0 || unlockpt(terminal_master) != 0) {
		perror("pty");
		exit(1);
	}
	name = ptsname(terminal_master);
	if (name == NULL) {
		perror("ptsname");
		exit(1);
	}
	terminal_slave = open(name, O_RDWR | O_NOCTTY);
	if (terminal_slave < 0) {
		perror(name);
		exit(1);
	}

	/* A newline that is written is read as it is. */
	if (tcgetattr(terminal_slave, &settings) != 0) {
		perror("tcgetattr");
		exit(1);
	}
	settings.c_oflag &= (tcflag_t)~OPOST;
	if (tcsetattr(terminal_slave, TCSANOW, &settings) != 0) {
		perror("tcsetattr");
		exit(1);
	}
}

/* Sets the width the terminal tells. */
static void
terminal_width(
	unsigned columns)
{
	struct winsize size;

	/* Only the columns matter. */
	memset(&size, 0, sizeof(size));
	size.ws_row = 24;
	size.ws_col = (unsigned short)columns;
	if (ioctl(terminal_slave, TIOCSWINSZ, &size) != 0) {
		perror("TIOCSWINSZ");
		exit(1);
	}
}

/* Turns the standard output to the terminal. */
static void
terminal_start(
	void)
{
	/* What was written before stays on the real stream. */
	fflush(stdout);
	saved_output = dup(1);
	if (saved_output < 0 || dup2(terminal_slave, 1) < 0)
		exit(1);
}

/* Writes a text with its carriage returns and newlines made visible. */
static void
terminal_show(
	const char *text)
{
	const char *cursor;

	/* Each byte, the two controls as words. */
	for (cursor = text; *cursor != '\0'; cursor++) {
		if (*cursor == '\r')
			fputs("\\r", stdout);
		else if (*cursor == '\n')
			fputs("\\n", stdout);
		else
			fputc(*cursor, stdout);
	}
}

/* Puts the real stream back and compares what reached the terminal with what was expected. */
static void
terminal_check(
	const char *what,
	const char *expected)
{
	struct pollfd watched;
	char written[OUTPUT_TEXT_MAX];
	size_t used;
	ssize_t count;
	int ready;
	int difference;

	/* Puts the stream back. */
	fflush(stdout);
	dup2(saved_output, 1);
	close(saved_output);

	/* Reads until nothing more comes for a while. */
	used = 0;
	for (;;) {
		watched.fd = terminal_master;
		watched.events = POLLIN;
		watched.revents = 0;
		ready = poll(&watched, 1, 100);
		if (ready <= 0)
			break;
		count = read(terminal_master, written + used, sizeof(written) - 1 - used);
		if (count <= 0)
			break;
		used += (size_t)count;
	}
	written[used] = '\0';

	/* Shows what was received, and compares. */
	printf("terminal %s: ", what);
	terminal_show(written);
	printf("\n");
	difference = strcmp(written, expected);
	if (difference != 0) {
		printf("FAIL terminal %s, wanted: ", what);
		terminal_show(expected);
		printf("\n");
		failures++;
	}
}

/* The progress of a download, and the line of a package, as a program reads them. */
static void
check_progress_machine(
	void)
{
	/* The download writes nothing of its own; the package's name is told. */
	capture_start();
	report_progress_begin("a 1.0", 1000);
	report_progress(500);
	report_progress_end(1);
	report_package_fetch("a", "1.0");
	capture_check("machine progress", "fetching a-1.0\n", "");
}

/* The progress of a download when what is written is not a terminal. */
static void
check_progress_pipe(
	void)
{
	int terminal;

	/* One line at the start, and no carriage return. */
	capture_start();
	terminal = report_on_terminal();
	report_progress_begin("kernel r2701-uat-22", 14700000);
	report_progress(4200000);
	report_progress_end(1);
	report_package_fetch("a", "1.0");
	capture_check("person progress in a pipe", "Downloading kernel r2701-uat-22 (14.7 MB)...\n", "");
	if (terminal != 0) {
		printf("FAIL a file is not a terminal\n");
		failures++;
	}
}

/* The line of a download on a terminal. */
static void
check_progress_terminal(
	void)
{
	/* A download from the start to the end; a step that comes at once is not written. */
	terminal_width(80);
	terminal_start();
	report_download("kernel", "r2701-uat-22", 14700000);
	report_progress(1000000);
	usleep(250000);
	report_progress(4200000);
	report_progress(4200001);
	report_progress(14700000);
	report_progress_end(1);
	terminal_check("whole download",
		       "\rDownloading kernel r2701-uat-22: 0 bytes of 14.7 MB (0%)"
		       "\rDownloading kernel r2701-uat-22: 4.2 MB of 14.7 MB (28%)"
		       "\rDownloading kernel r2701-uat-22: 14.7 MB of 14.7 MB (100%)"
		       "\rDownloading kernel r2701-uat-22: 14.7 MB of 14.7 MB (100%)\n");

	/* A shorter line has blanks over what the longer one left. */
	terminal_start();
	report_progress_begin("kernel r2701-uat-22", 14700000);
	usleep(250000);
	report_progress(999999);
	usleep(250000);
	report_progress(1000000);
	report_progress_end(0);
	terminal_check("shorter line",
		       "\rDownloading kernel r2701-uat-22: 0 bytes of 14.7 MB (0%)"
		       "\rDownloading kernel r2701-uat-22: 1000.0 KB of 14.7 MB (6%)"
		       "\rDownloading kernel r2701-uat-22: 1.0 MB of 14.7 MB (6%)   \n");

	/* A failure in the middle leaves the last line written and ends it. */
	terminal_start();
	report_progress_begin("kernel r2701-uat-22", 14700000);
	usleep(250000);
	report_progress(4200000);
	report_progress_end(0);
	terminal_check("failure in the middle",
		       "\rDownloading kernel r2701-uat-22: 0 bytes of 14.7 MB (0%)"
		       "\rDownloading kernel r2701-uat-22: 4.2 MB of 14.7 MB (28%)\n");

	/* A width of 40 holds the sizes alone; the blanks reach no further than the width. */
	terminal_start();
	report_progress_begin("kernel r2701-uat-22", 14700000);
	terminal_width(40);
	usleep(250000);
	report_progress(4200000);
	report_progress_end(0);
	terminal_check("width 40",
		       "\rDownloading kernel r2701-uat-22: 0 bytes of 14.7 MB (0%)"
		       "\r4.2 MB of 14.7 MB (28%)                \n");

	/* A width of 10 holds the percentage alone. */
	terminal_width(10);
	terminal_start();
	report_progress_begin("kernel r2701-uat-22", 14700000);
	report_progress_end(0);
	terminal_check("width 10", "\r0%\n");

	/* A terminal that does not tell its width is taken to be 80 columns. */
	terminal_width(0);
	terminal_start();
	report_progress_begin("kernel r2701-uat-22", 14700000);
	report_progress_end(0);
	terminal_check("width unknown", "\rDownloading kernel r2701-uat-22: 0 bytes of 14.7 MB (0%)\n");

	/* More than the whole is not told. */
	terminal_width(80);
	terminal_start();
	report_progress_begin("kernel r2701-uat-22", 14700000);
	report_progress(20000000);
	report_progress_end(0);
	terminal_check("more than the whole",
		       "\rDownloading kernel r2701-uat-22: 0 bytes of 14.7 MB (0%)"
		       "\rDownloading kernel r2701-uat-22: 14.7 MB of 14.7 MB (100%)\n");

	/* A download of nothing is whole. */
	terminal_start();
	report_progress_begin("x 1", 0);
	report_progress_end(1);
	terminal_check("nothing to download",
		       "\rDownloading x 1: 0 bytes of 0 bytes (100%)"
		       "\rDownloading x 1: 0 bytes of 0 bytes (100%)\n");

	/* The line of a package's fetch is the program's; a person is told by the progress. */
	terminal_start();
	report_package_fetch("a", "1.0");
	terminal_check("package fetch", "");
}

/* The package commands, update, clean and list, as a program reads them. */
static void
check_packages_machine(
	void)
{
	/* The lines of the package commands. */
	capture_start();
	report_package_present("a", "1.0");
	report_package_current("a", "1.0");
	report_package_begin("a", NULL, "1.0");
	report_package_begin("a", "1.0", "1.1");
	report_package_done("a", NULL, "1.0");
	report_package_done("a", "1.0", "1.1");
	report_package_removed("a", "1.1");
	capture_check("machine packages",
		      "a-1.0 is already installed\na-1.0 is up to date\ninstalled a-1.0\nupdated a 1.0 -> 1.1\nremoved a-1.1\n", "");

	/* What update found and what clean removed; one is written as many are. */
	capture_start();
	report_found_releases(1);
	report_found_packages(1);
	report_cleaned(0);
	report_cleaned(3);
	capture_check("machine counts", "releases: 1 for this machine\nindex: 1 packages\nremoved 0 files\nremoved 3 files\n", "");

	/* A row of list is its four fields, a tab or line end in the comment a blank, and the end says nothing. */
	capture_start();
	report_row("kernel", "r2701-uat-21", "r2701-uat-22", "zedBSD kernel");
	report_row("a", "1.0", "-", "two\tfields\nand a line");
	report_rows_end();
	capture_check("machine rows", "kernel\tr2701-uat-21\tr2701-uat-22\tzedBSD kernel\na\t1.0\t-\ttwo fields and a line\n", "");
}

/* The package commands, update and clean, as a person reads them. */
static void
check_packages_person(
	void)
{
	/* The sentences of the package commands. */
	capture_start();
	report_package_present("a", "1.0");
	report_package_current("a", "1.0");
	report_package_begin("libbase", NULL, "2.0");
	report_package_done("libbase", NULL, "2.0");
	report_package_begin("chromium", "156.0.1", "156.0.2");
	report_package_done("chromium", "156.0.1", "156.0.2");
	report_package_removed("mozc", "2.30");
	capture_check("person packages",
		      "a 1.0 is already installed.\na 1.0 is up to date.\nInstalling libbase 2.0...\nInstalled libbase 2.0.\n"
		      "Updating chromium 156.0.1 -> 156.0.2...\nUpdated chromium 156.0.1 -> 156.0.2.\nRemoved mozc 2.30.\n",
		      "");

	/* One, and more than one. */
	capture_start();
	report_found_releases(1);
	report_found_releases(2);
	report_found_packages(1);
	report_found_packages(250);
	report_cleaned(0);
	report_cleaned(1);
	report_cleaned(3);
	capture_check("person counts",
		      "Found 1 release for this machine.\nFound 2 releases for this machine.\n"
		      "Found 1 package in the repository.\nFound 250 packages in the repository.\n"
		      "There was nothing to remove.\nRemoved 1 downloaded file.\nRemoved 3 downloaded files.\n",
		      "");
}

/* The rows of list when what is written is not a terminal. */
static void
check_rows_pipe(
	void)
{
	/* The same lines a program reads, and no end. */
	capture_start();
	report_row("kernel", "r2701-uat-21", "r2701-uat-22", "zedBSD kernel");
	report_row("mozc", "2.30", "?", "Japanese input method");
	report_rows_end();
	capture_check("person rows in a pipe", "kernel\tr2701-uat-21\tr2701-uat-22\tzedBSD kernel\nmozc\t2.30\t?\tJapanese input method\n", "");
}

/* The four rows of the description's example. */
static void
rows_of_the_example(
	void)
{
	/* Two with a newer version, one newest, one not known. */
	report_row("kernel", "r2701-uat-21", "r2701-uat-22", "zedBSD kernel");
	report_row("rootfs", "r2701-uat-22", "-", "zedBSD root file system");
	report_row("chromium", "156.0.1", "156.0.2", "Web browser");
	report_row("mozc", "2.30", "?", "Japanese input method");
}

/* The table of list on a terminal. */
static void
check_rows_terminal(
	void)
{
	/* 80 columns: the comment is cut to the width. */
	terminal_width(80);
	terminal_start();
	rows_of_the_example();
	report_rows_end();
	terminal_check("list at 80",
		       "NAME                 INSTALLED         AVAILABLE         COMMENT\n"
		       "kernel               r2701-uat-21      r2701-uat-22      zedBSD kernel\n"
		       "rootfs               r2701-uat-22      up to date        zedBSD root file syste\n"
		       "chromium             156.0.1           156.0.2           Web browser\n"
		       "mozc                 2.30              not known         Japanese input method\n"
		       "2 updates are available (sysinst upgrade).\n"
		       "Some are not known; sysinst list -u asks the repositories.\n");

	/* 60 columns have no room for the comment's column, head and all. */
	terminal_width(60);
	terminal_start();
	rows_of_the_example();
	report_rows_end();
	terminal_check("list at 60",
		       "NAME                 INSTALLED         AVAILABLE\n"
		       "kernel               r2701-uat-21      r2701-uat-22\n"
		       "rootfs               r2701-uat-22      up to date\n"
		       "chromium             156.0.1           156.0.2\n"
		       "mozc                 2.30              not known\n"
		       "2 updates are available (sysinst upgrade).\n"
		       "Some are not known; sysinst list -u asks the repositories.\n");

	/* The narrowest width with a comment (10 bytes), and the one below it; a single update. */
	terminal_width(68);
	terminal_start();
	report_row("chromium", "156.0.1", "156.0.2", "Web browser");
	report_rows_end();
	terminal_check("list at 68",
		       "NAME                 INSTALLED         AVAILABLE         COMMENT\n"
		       "chromium             156.0.1           156.0.2           Web browse\n"
		       "1 update is available (sysinst upgrade).\n");
	terminal_width(67);
	terminal_start();
	report_row("chromium", "156.0.1", "-", "Web browser");
	report_rows_end();
	terminal_check("list at 67",
		       "NAME                 INSTALLED         AVAILABLE\n"
		       "chromium             156.0.1           up to date\n"
		       "Everything is up to date.\n");

	/* A comment of characters of three bytes is not cut inside one: 11 bytes of room hold three. */
	terminal_width(69);
	terminal_start();
	report_row("a", "1.0", "?", "\343\201\202\343\201\202\343\201\202\343\201\202\343\201\202\343\201\202");
	report_rows_end();
	terminal_check("list cut in UTF-8",
		       "NAME                 INSTALLED         AVAILABLE         COMMENT\n"
		       "a                    1.0               not known         \343\201\202\343\201\202\343\201\202\n"
		       "Some are not known; sysinst list -u asks the repositories.\n");

	/* No row, no head and no end. */
	terminal_width(80);
	terminal_start();
	report_rows_end();
	terminal_check("list of nothing", "");
}

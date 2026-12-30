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
 * standard output and the standard error turned to a file each.
 *
 *   sh tests/sysinst-output-host-test.sh
 *
 * It prints "sysinst-output-host-test: PASS" at the end.
 */

#include "../userland/base/sysinst/report.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

	/* The sentences for a person. */
	report_set_machine(0);
	check_steps_person();
	check_messages_person();
	check_plan_person();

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
		      "Updating the boot loader and the logo...\nRemoving old files...\nChecking the default packages...\nUpdating the packages...\n",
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
	capture_check("machine loader", "NOTE loader-not-updated: no ESP at /boot/efi\nNOTE loader-updated: EFI/BOOT/BOOTX64.EFI\n", "");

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
	capture_check("person loader", "The boot loader was not updated: no ESP at /boot/efi.\nUpdated the boot loader (EFI/BOOT/BOOTX64.EFI).\n", "");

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

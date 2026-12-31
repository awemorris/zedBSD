/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of how the installer's probe tells a start by UEFI, and which
 * disk it marks as live for the partition the loader came from.
 *
 * It compiles userland/desktop/installer/admin/probe.c into itself with
 * sysctl(2) replaced by the values the kernel gives after each kind of start
 * (src/kern/boot.c: "unavailable" and no match without the UEFI loader's
 * record).  No device of the host is opened.
 */

#include <stddef.h>

static int fake_sysctl(const int *name, unsigned int length, void *value, size_t *size, const void *wanted, size_t wanted_size);

#define sysctl fake_sysctl

#include "userland/desktop/installer/admin/probe.c"

/* The selector and the count the kernel of the running case gives. */
static const char *test_selector;
static uint64_t test_matches;

/* Count of failed checks. */
static int test_failures;

static void test_case(const char *what, const char *selector, uint64_t matches, int uefi, int live);

/*
 * Runs each kind of start.
 */
int
main(
	void)
{
	/* The three starts the kernel's record tells apart, and a record that names no device here. */
	test_case("BIOS", "unavailable", 0U, 0, 0);
	test_case("UEFI from a GPT disk", "PARTUUID=0d7e0002-0000-4000-8000-000000000002", 1U, 1, 1);
	test_case("UEFI from an MBR disk", "unavailable", 1U, 1, 0);
	test_case("UEFI from a disk that is gone", "PARTUUID=0d7e0002-0000-4000-8000-000000000009", 2U, 1, 0);

	/* Reports a failed check. */
	if (test_failures != 0) {
		printf("installer-probe-firmware-host-test: FAIL (%d)\n", test_failures);
		return 1;
	}

	/* Succeeded: every start was told. */
	printf("installer-probe-firmware-host-test: PASS\n");
	return 0;
}

/* Marks a scan of one disk with an ESP for one kind of start, and compares what it reports. */
static void
test_case(
	const char *what,
	const char *selector,
	uint64_t matches,
	int uefi,
	int live)
{
	static struct probe_scan scan;
	int answer;

	/* A disk, and its partition with a PARTUUID. */
	memset(&scan, 0, sizeof(scan));
	scan.count = 2U;
	scan.device[0].info.device = 1U;
	scan.device[1].info.device = 2U;
	scan.device[1].info.parent_device = 1U;
	scan.device[1].info.flags = KERN_BLOCK_PARTITION;
	scan.device[1].has_identity = 1;
	scan.device[1].identity.flags = KERN_BLKID_PARTUUID;
	snprintf(scan.device[1].identity.partuuid, sizeof(scan.device[1].identity.partuuid), "%s", "0d7e0002-0000-4000-8000-000000000002");

	/* What the probe makes of the kernel's record. */
	test_selector = selector;
	test_matches = matches;
	answer = -1;
	probe_mark_firmware(&scan, &answer);

	/* The firmware, and whether the disk is one the system lives on. */
	if (answer != uefi || scan.device[0].live != live) {
		printf("FAIL %s: uefi %d (expected %d), live %d (expected %d)\n", what, answer, uefi, scan.device[0].live, live);
		test_failures++;
		return;
	}

	/* Succeeded: as expected. */
	printf("ok   %s\n", what);
}

/* Gives the two values of the loader's record as the kernel does. */
static int
fake_sysctl(
	const int *name,
	unsigned int length,
	void *value,
	size_t *size,
	const void *wanted,
	size_t wanted_size)
{
	const void *source;
	size_t needed;

	(void)wanted;
	(void)wanted_size;

	/* Only the loader's record is asked for. */
	if (length != 2U || name[0] != CTL_KERN)
		return -1;
	if (name[1] == KERN_BOOT_FIRMWARE) {
		source = test_selector;
		needed = strlen(test_selector) + 1U;
	} else if (name[1] == KERN_BOOT_CONFIG_MATCHES) {
		source = &test_matches;
		needed = sizeof(test_matches);
	} else {
		return -1;
	}

	/* The value, when it fits. */
	if (*size < needed)
		return -1;
	memcpy(value, source, needed);
	*size = needed;

	/* Succeeded: the value is the caller's. */
	return 0;
}

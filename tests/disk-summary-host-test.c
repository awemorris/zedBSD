/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the one line that tells what a whole disk is
 * (src/kern/vfs/disk-summary.c): its name, its size, its model and its
 * partitions.
 *
 * Every expected line is worked out by hand from the block counts: a size is
 * the bytes in units of 1024, with one decimal rounded half up and no ".0".
 * Build and run it with tests/disk-summary-host-test.sh.  The last line is
 * "disk-summary: PASS".
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <uapi/errno.h>

#include "disk-summary.h"

/* The entries a scan can fill. */
#define ENTRIES 16

/* The disk, its entries and the disks of the entries of the case at hand. */
static struct disk disk;
static struct disk child;
static struct partition entries[ENTRIES];

/* How many cases ran and how many did not hold. */
static unsigned checks;
static unsigned failures;

static void start(const char *name, uint64_t blocks, uint32_t block_size, const char *vendor, const char *model);
static void entry(int slot, unsigned index, uint64_t blocks);
static void expect(const char *table, int count, const char *line);
static void expect_cut(size_t capacity, const char *line);
static void sizes(void);
static void tables(void);
static void failed_scans(void);
static void models(void);
static void counts(void);
static void folds(void);
static void cuts(void);

/*
 * Runs every case.
 */
int
main(
	void)
{
	/* Runs the groups of cases. */
	sizes();
	tables();
	failed_scans();
	models();
	counts();
	folds();
	cuts();

	/* Says how the run ended. */
	if (failures != 0U) {
		printf("disk-summary: FAIL (%u of %u)\n", failures, checks);
		return 1;
	}

	/* Succeeded: every line was the expected one. */
	printf("disk-summary: %u checks\n", checks);
	printf("disk-summary: PASS\n");
	return 0;
}

/* Starts a case with a disk of these blocks and names, without entries. */
static void
start(
	const char *name,
	uint64_t blocks,
	uint32_t block_size,
	const char *vendor,
	const char *model)
{
	/* Forgets the disk and the entries of the last case. */
	memset(&disk, 0, sizeof(disk));
	memset(entries, 0, sizeof(entries));

	/* Names the disk and gives it its blocks. */
	(void)snprintf(disk.d_name, sizeof(disk.d_name), "%s", name);
	disk.d_block_count = blocks;
	disk.d_block_size = block_size;
	(void)snprintf(disk.d_vendor, sizeof(disk.d_vendor), "%s", vendor);
	(void)snprintf(disk.d_model, sizeof(disk.d_model), "%s", model);
}

/* Fills one entry: partition number index + 1, published. */
static void
entry(
	int slot,
	unsigned index,
	uint64_t blocks)
{
	entries[slot].p_index = index;
	entries[slot].p_block_count = blocks;
	entries[slot].p_disk = &child;
}

/* Writes the summary of the case and compares it with the line. */
static void
expect(
	const char *table,
	int count,
	const char *line)
{
	char text[VFS_DISK_SUMMARY_MAX];

	/* Writes the summary into a buffer of the size the kernel gives it. */
	vfs_disk_summary(text, sizeof(text), &disk, table, entries, count);

	/* Compares it. */
	checks++;
	if (strcmp(text, line) == 0)
		return;
	failures++;
	printf("FAIL: expected \"%s\"\n      got      \"%s\"\n", line, text);
}

/* Writes the summary into a buffer of capacity bytes, no more, and compares it. */
static void
expect_cut(
	size_t capacity,
	const char *line)
{
	char *text;

	/* Takes a buffer of exactly the capacity, so that a write past it is seen. */
	text = malloc(capacity);
	if (text == NULL) {
		failures++;
		printf("FAIL: no memory\n");
		return;
	}

	vfs_disk_summary(text, capacity, &disk, "", entries, 0);

	/* Compares it; strcmp needs the NUL inside the buffer. */
	checks++;
	if (strcmp(text, line) != 0) {
		failures++;
		printf("FAIL: capacity %u: expected \"%s\", got \"%s\"\n", (unsigned)capacity, line, text);
	}

	free(text);
}

/* The way a size is written. */
static void
sizes(
	void)
{
	/* Half a KiB. */
	start("d0", 1U, 512U, "", "");
	expect("", 0, "d0: 0.5 KiB, no partitions");

	/* 34 blocks are 17 KiB, which has no decimal. */
	start("d0", 34U, 512U, "", "");
	expect("", 0, "d0: 17 KiB, no partitions");

	/* 1440 KiB are 1.40625 MiB. */
	start("d0", 2880U, 512U, "", "");
	expect("", 0, "d0: 1.4 MiB, no partitions");

	/* 1023.9995 MiB round up to the next unit. */
	start("d0", 2097151U, 512U, "", "");
	expect("", 0, "d0: 1 GiB, no partitions");

	/* 238.47 GiB. */
	start("d0", 500118192U, 512U, "", "");
	expect("", 0, "d0: 238.5 GiB, no partitions");

	/* 221.97 GiB round to a whole number. */
	start("d0", 465510400U, 512U, "", "");
	expect("", 0, "d0: 222 GiB, no partitions");

	/* Blocks of 4096 bytes. */
	start("d0", 244190646U, 4096U, "", "");
	expect("", 0, "d0: 931.5 GiB, no partitions");

	/* TiB is the last unit. */
	start("d0", 3907029168U, 512U, "", "");
	expect("", 0, "d0: 1.8 TiB, no partitions");

	/* 2 PiB stay in TiB. */
	start("d0", 4398046511104ULL, 512U, "", "");
	expect("", 0, "d0: 2048 TiB, no partitions");
}

/* The kinds of table and the partitions of each. */
static void
tables(
	void)
{
	/* A GPT disk with three partitions. */
	start("nvme0n1", 500118192U, 512U, "", "ACME SSD 256G");
	entry(0, 0U, 0x100000U);
	entry(1, 1U, 0x2000000U);
	entry(2, 2U, 0x1bbf2000U);
	expect("gpt", 3, "nvme0n1: 238.5 GiB (ACME SSD 256G), GPT: p1 512 MiB, p2 16 GiB, p3 222 GiB");

	/* An MBR disk; the names are padded with spaces. */
	start("sda", 976773168U, 512U, "WDC     ", "WD5000          ");
	entry(0, 0U, 1048576U);
	entry(1, 1U, 975804826U);
	expect("dos", 4, "sda: 465.8 GiB (WDC WD5000), MBR: p1 512 MiB, p2 465.3 GiB");

	/* Sun, Apple and a kind the summary does not know. */
	start("sda", 2880U, 512U, "", "");
	entry(0, 0U, 2048U);
	expect("sun", 1, "sda: 1.4 MiB, Sun: p1 1 MiB");
	expect("mac", 1, "sda: 1.4 MiB, Apple: p1 1 MiB");
	expect("zz", 1, "sda: 1.4 MiB, zz: p1 1 MiB");

	/* A scan that records no kind still names its partitions. */
	expect("", 1, "sda: 1.4 MiB, partitions: p1 1 MiB");

	/* A table that is there but holds nothing. */
	start("sda", 2880U, 512U, "", "");
	expect("gpt", 0, "sda: 1.4 MiB, GPT: no partitions");

	/* Neither a table nor a partition: a volume written on the disk itself. */
	start("sdb", 60063744U, 512U, "SanDisk ", "Ultra           ");
	expect("", 0, "sdb: 28.6 GiB (SanDisk Ultra), no partitions");
	expect("", 4, "sdb: 28.6 GiB (SanDisk Ultra), no partitions");

	/* An entry without blocks and one that was not published are left out. */
	start("sda", 2880U, 512U, "", "");
	entry(0, 0U, 2048U);
	entry(1, 1U, 0U);
	entry(2, 4U, 100U);
	entries[2].p_disk = NULL;
	entry(3, 6U, 34U);
	expect("gpt", 4, "sda: 1.4 MiB, GPT: p1 1 MiB, p7 17 KiB");

	/* Nothing left to name. */
	start("sda", 2880U, 512U, "", "");
	entry(0, 0U, 2048U);
	entries[0].p_disk = NULL;
	expect("gpt", 1, "sda: 1.4 MiB, GPT: no partitions");
	expect("", 1, "sda: 1.4 MiB, no partitions");

	/* A partition of a disk of 4096-byte blocks. */
	start("sda", 244190646U, 4096U, "", "");
	entry(0, 0U, 131072U);
	expect("gpt", 1, "sda: 931.5 GiB, GPT: p1 512 MiB");

	/* A drive without a medium, with and without a model. */
	start("sr0", 0U, 512U, "", "");
	expect("", 0, "sr0: no medium");
	expect("", -EIO, "sr0: no medium");
	start("sr0", 0U, 512U, "ACME", "DVD");
	expect("", -1, "sr0: no medium (ACME DVD)");
}

/* A scan that did not read a table says why. */
static void
failed_scans(
	void)
{
	start("sda", 2880U, 512U, "", "");
	expect("", -1, "sda: 1.4 MiB, no usable partition table");
	expect("", -EINVAL, "sda: 1.4 MiB, no usable partition table");
	expect("", -EIO, "sda: 1.4 MiB, partition table not read (I/O error)");
	expect("", -ENOMEM, "sda: 1.4 MiB, partition table not read (error 4)");

	/* The model comes before the reason. */
	start("sda", 2880U, 512U, "ACME", "Disk");
	expect("", -1, "sda: 1.4 MiB (ACME Disk), no usable partition table");
}

/* The names of the hardware. */
static void
models(
	void)
{
	/* Names of spaces only leave no parentheses. */
	start("sda", 2880U, 512U, "        ", "                ");
	expect("", 0, "sda: 1.4 MiB, no partitions");

	/* Spaces around a name are dropped, those inside stay. */
	start("sda", 2880U, 512U, "", "  Blue  Disk   ");
	expect("", 0, "sda: 1.4 MiB (Blue  Disk), no partitions");

	/* A byte that is not printable ASCII is a question mark. */
	start("sda", 2880U, 512U, "", "A\tB\x80" "C\x7f");
	expect("", 0, "sda: 1.4 MiB (A?B?C?), no partitions");

	/* A vendor without a model. */
	start("sda", 2880U, 512U, "ACME    ", "");
	expect("", 0, "sda: 1.4 MiB (ACME), no partitions");

	/* The longest names both fit: 11 and 47 bytes. */
	start("sda", 2880U, 512U, "VVVVVVVVVVV", "MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM");
	expect("", 0, "sda: 1.4 MiB (VVVVVVVVVVV MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM),\n    no partitions");
}

/* How many partitions are named. */
static void
counts(
	void)
{
	int slot;

	/* One. */
	start("sda", 2880U, 512U, "", "");
	entry(0, 0U, 2048U);
	expect("gpt", 1, "sda: 1.4 MiB, GPT: p1 1 MiB");

	/* Eight are all named. */
	for (slot = 0; slot < 8; slot++)
		entry(slot, (unsigned)slot, 2048U);
	expect("gpt", 8,
	    "sda: 1.4 MiB, GPT: p1 1 MiB, p2 1 MiB, p3 1 MiB, p4 1 MiB, p5 1 MiB, p6 1 MiB,\n"
	    "    p7 1 MiB, p8 1 MiB");

	/* The ninth is only counted. */
	entry(8, 8U, 2048U);
	expect("gpt", 9,
	    "sda: 1.4 MiB, GPT: p1 1 MiB, p2 1 MiB, p3 1 MiB, p4 1 MiB, p5 1 MiB, p6 1 MiB,\n"
	    "    p7 1 MiB, p8 1 MiB and 1 more");

	/* Sixteen. */
	for (slot = 0; slot < ENTRIES; slot++)
		entry(slot, (unsigned)slot, 2048U);
	expect("gpt", ENTRIES,
	    "sda: 1.4 MiB, GPT: p1 1 MiB, p2 1 MiB, p3 1 MiB, p4 1 MiB, p5 1 MiB, p6 1 MiB,\n"
	    "    p7 1 MiB, p8 1 MiB and 8 more");

	/* A count past the table is not followed. */
	expect("gpt", 100,
	    "sda: 1.4 MiB, GPT: p1 1 MiB, p2 1 MiB, p3 1 MiB, p4 1 MiB, p5 1 MiB, p6 1 MiB,\n"
	    "    p7 1 MiB, p8 1 MiB and 8 more");
}

/* A line longer than a row of the console goes on at a whole item. */
static void
folds(
	void)
{
	/* The last partition does not fit, and goes to the next line whole. */
	start("nvme0n1", 11114905U, 512U, "", "QEMU NVMe Ctrl");
	entry(0, 0U, 131072U);
	entry(1, 1U, 524288U);
	entry(2, 2U, 8388608U);
	entry(3, 3U, 2097152U);
	expect("gpt", 4,
	    "nvme0n1: 5.3 GiB (QEMU NVMe Ctrl), GPT: p1 64 MiB, p2 256 MiB, p3 4 GiB,\n"
	    "    p4 1 GiB");

	/* A line of 79 characters stays one, and one of 80 does not: the 80th would move the cursor on. */
	start("sda", 2880U, 512U, "", "MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM");
	entry(0, 0U, 2048U);
	entry(1, 1U, 2048U);
	expect("gpt", 2, "sda: 1.4 MiB (MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM), GPT: p1 1 MiB, p2 1 MiB");
	entry(1, 99999U, 2048U);
	entry(0, 9U, 2048U);
	expect("gpt", 2, "sda: 1.4 MiB (MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM), GPT: p10 1 MiB, p100000 1 MiB");
	entry(0, 99U, 2048U);
	expect("gpt", 2, "sda: 1.4 MiB (MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM), GPT: p100 1 MiB,\n    p100000 1 MiB");

	/* The kind of table goes with the first partition, and the reason of a failed scan stays whole. */
	start("nvme0n1", 3907029168U, 512U, "VVVVVVVVVVV", "MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM");
	entry(0, 0U, 2048U);
	expect("gpt", 1, "nvme0n1: 1.8 TiB (VVVVVVVVVVV MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM),\n    GPT: p1 1 MiB");
	expect("", -1, "nvme0n1: 1.8 TiB (VVVVVVVVVVV MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM),\n    no usable partition table");
	expect("", -ENOMEM, "nvme0n1: 1.8 TiB (VVVVVVVVVVV MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM),\n    partition table not read (error 4)");
}

/* A buffer too small for the line cuts it. */
static void
cuts(
	void)
{
	char one;

	/* "sda: 1.4 MiB, no partitions" is 27 bytes long. */
	start("sda", 2880U, 512U, "", "");
	expect_cut(1U, "");
	expect_cut(20U, "sda: 1.4 MiB, no pa");
	expect_cut(27U, "sda: 1.4 MiB, no partition");
	expect_cut(28U, "sda: 1.4 MiB, no partitions");

	/* A buffer of nothing is not touched. */
	one = 'x';
	vfs_disk_summary(&one, 0U, &disk, "", entries, 0);
	checks++;
	if (one != 'x') {
		failures++;
		printf("FAIL: capacity 0 wrote a byte\n");
	}
}

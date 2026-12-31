/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the rows of the boot loader command line's lists of disks and
 * partitions (bootloader/common/ok-list.c), linked as it is built.
 *
 * The tables are written by hand and the expected rows are worked out from
 * the rules of the columns, not taken from what the code answers.
 *
 * tests/ok-list-host-test.sh builds and runs it.  The last line is "PASS"
 * or "FAIL".
 */

#include "bootloader/common/ok-list.h"

#include <stdio.h>
#include <string.h>

/* The widest row a list is asked to keep to. */
#define SCREEN_COLUMNS 80U

/* One mebibyte, gibibyte and tebibyte. */
#define MIB (UINT64_C(1) << 20)
#define GIB (UINT64_C(1) << 30)
#define TIB (UINT64_C(1) << 40)

/* The texts of the example's partitions. */
#define UUID_EFI "fdd8ab0a-1b55-4ab7-b016-f16ad1f38733"
#define UUID_ROOT "9a5d327a-15ff-4947-b156-c3f9c9a7965a"

/* How many checks failed. */
static int failures;

/* How many checks ran. */
static int checks;

/* The table of the disks, which is too large for a stack. */
static struct zbl_ok_devices devices;

static void expect(int condition, const char *what);
static void devices_clear(void);
static void disk_add(const char *path, unsigned controller_length, uint32_t target, uint32_t unit, uint64_t size, const char *model);
static void partition_add(uint32_t number, uint64_t start, uint64_t size, enum zbl_ok_partition_type type, const char *uuid, const char *label);
static void text_copy(char *destination, size_t room, const char *source);
static struct zbl_ok_list_request request_of(enum zbl_ok_list list);
static void expect_rows(const struct zbl_ok_list_request *request, const char *const *rows, unsigned count, const char *what);
static void example(void);
static void test_partitions(void);
static void test_partition(void);
static void test_names(void);
static void test_tree(void);
static void test_probe(void);
static void test_empty(void);
static void test_notes(void);
static void test_unnamed(void);
static void test_groups(void);
static void test_widths(void);
static void test_labels(void);
static void test_long_names(void);
static void test_bad_calls(void);

/*
 * Runs every check and says whether all of them passed.
 */
int
main(void)
{
	/* Checks each list and then the edges. */
	test_partitions();
	test_partition();
	test_names();
	test_tree();
	test_probe();
	test_empty();
	test_notes();
	test_unnamed();
	test_groups();
	test_widths();
	test_labels();
	test_long_names();
	test_bad_calls();

	/* Reports the result. */
	printf("%d checks, %d failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");

	/* Succeeded: every check passed. */
	return 0;
}

/* Counts a check and prints it when it failed. */
static void
expect(
	int condition,
	const char *what)
{
	/* Counts the check. */
	checks++;

	/* Reports a failed one. */
	if (!condition) {
		failures++;
		printf("failed: %s\n", what);
	}
}

/* Empties the table. */
static void
devices_clear(void)
{
	/* Every field of the table starts at nothing. */
	memset(&devices, 0, sizeof(devices));
}

/* Adds a disk whose partitions are the ones added next; a disk of 512 byte blocks. */
static void
disk_add(
	const char *path,
	unsigned controller_length,
	uint32_t target,
	uint32_t unit,
	uint64_t size,
	const char *model)
{
	struct zbl_ok_disk *disk;

	/* Takes the next place of the table. */
	disk = &devices.disks[devices.disk_count];
	devices.disk_count++;

	/* Writes what the list shows of it. */
	text_copy(disk->path.text, sizeof(disk->path.text), path);
	disk->path.controller_length = controller_length;
	disk->path.target = target;
	disk->path.unit = unit;
	disk->size = size;
	disk->block_size = 512U;
	text_copy(disk->model, sizeof(disk->model), model);
	disk->partition_first = devices.partition_count;
}

/* Adds a partition to the last disk added. */
static void
partition_add(
	uint32_t number,
	uint64_t start,
	uint64_t size,
	enum zbl_ok_partition_type type,
	const char *uuid,
	const char *label)
{
	struct zbl_ok_partition *partition;

	/* Takes the next place of the table. */
	partition = &devices.partitions[devices.partition_count];
	devices.partition_count++;
	devices.disks[devices.disk_count - 1U].partition_count++;

	/* Writes what the list shows of it. */
	partition->number = number;
	partition->start = start;
	partition->size = size;
	partition->type = type;
	text_copy(partition->uuid, sizeof(partition->uuid), uuid);
	text_copy(partition->label, sizeof(partition->label), label);
}

/* Copies a text into its room, cut to it. */
static void
text_copy(
	char *destination,
	size_t room,
	const char *source)
{
	size_t length;

	/* Keeps the last place for the NUL. */
	length = strlen(source);
	if (length >= room)
		length = room - 1U;
	memcpy(destination, source, length);
	destination[length] = '\0';
}

/* A request for a list with nothing narrowed or marked. */
static struct zbl_ok_list_request
request_of(
	enum zbl_ok_list list)
{
	struct zbl_ok_list_request request;

	/* No disk is chosen and no partition is marked. */
	request.list = list;
	request.disk = ZBL_OK_DISK_MAX;
	request.partition = 0;
	request.marked = ZBL_OK_PARTITION_MAX;

	/* Succeeded: the request. */
	return request;
}

/* Checks every row of a list and that it ends after the last one. */
static void
expect_rows(
	const struct zbl_ok_list_request *request,
	const char *const *rows,
	unsigned count,
	const char *what)
{
	char text[ZBL_OK_LIST_ROW_SIZE];
	unsigned index;
	int given;
	int same;

	/* Compares one row after another. */
	for (index = 0; index < count; index++) {
		memset(text, 0x55, sizeof(text));
		given = zbl_ok_list_row(&devices, request, index, text);
		expect(given != 0, what);

		/* A row that is not there is told once. */
		if (given == 0) {
			printf("  %s: row %u is missing\n", what, index);
			return;
		}

		/* The row must be the one expected. */
		same = strcmp(text, rows[index]);
		expect(same == 0, what);
		if (same != 0)
			printf("  %s: row %u is \"%s\", not \"%s\"\n", what, index, text, rows[index]);
	}

	/* No row follows the last one, however far it is asked. */
	for (index = count; index < count + 4U; index++) {
		given = zbl_ok_list_row(&devices, request, index, text);
		expect(given == 0, what);
	}
	given = zbl_ok_list_row(&devices, request, 10000U, text);
	expect(given == 0, what);
}

/* The machine of the design's example: an NVMe disk with two partitions and a USB stick. */
static void
example(void)
{
	/* Starts from an empty table. */
	devices_clear();

	/* The disk the loader started from. */
	disk_add("/pci@0/pci@1d/nvme@0/disk", 20U, 0, 1U, 238U * GIB, "SAMSUNG MZVL2256HCHQ-00B00 GXA7401Q");
	partition_add(1U, 1048576U, 512U * MIB, ZBL_OK_PARTITION_EFI, UUID_EFI, "EFI system");
	partition_add(3U, UINT64_C(17717788672), 222U * GIB, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_ROOT, "zedBSD");

	/* A stick that can be pulled out. */
	disk_add("/pci@0/usb@14/storage@d/disk", 13U, 0xdU, 0, 57U * GIB, "SanDisk Ultra 1.00");
	devices.disks[1].removable = 1;
}

/* The list of partitions, of all disks and of one. */
static void
test_partitions(void)
{
	static const char *const all[] = {
		"disk0  238 GB  /pci@0/pci@1d/nvme@0/disk  SAMSUNG MZVL2256HCHQ-00B00 GXA7401Q",
		"  disk0:1    512 MB  EFI System  " UUID_EFI " EFI system",
		"* disk0:3    222 GB  zedBSD UFS  " UUID_ROOT " zedBSD",
		"disk1   57 GB  /pci@0/usb@14/storage@d/disk  SanDisk Ultra 1.00"
	};
	static const char *const one[] = {
		"  disk0:1    512 MB  EFI System  " UUID_EFI " EFI system",
		"  disk0:3    222 GB  zedBSD UFS  " UUID_ROOT " zedBSD"
	};
	static const char *const none[] = {
		"No partitions were found on disk1."
	};
	struct zbl_ok_list_request request;

	/* All disks, with the partition of the next start marked. */
	example();
	request = request_of(ZBL_OK_LIST_PARTITIONS);
	request.marked = 1U;
	expect_rows(&request, all, 4U, "partitions of all disks");

	/* One disk has no heading, and no mark when none is marked. */
	request = request_of(ZBL_OK_LIST_PARTITIONS);
	request.disk = 0;
	expect_rows(&request, one, 2U, "partitions of disk0");

	/* A disk without partitions says so. */
	request.disk = 1U;
	expect_rows(&request, none, 1U, "partitions of disk1");
}

/* The list of one partition. */
static void
test_partition(void)
{
	static const char *const root[] = {
		"name        disk0:3",
		"path        /pci@0/pci@1d/nvme@0/disk:3",
		"size        222 GB (238370684928 bytes)",
		"start       17717788672 bytes",
		"type        zedBSD UFS",
		("partuuid    " UUID_ROOT),
		"label       zedBSD"
	};
	static const char *const bare[] = {
		"name        disk0:2",
		"size        16 GB (17179869184 bytes)",
		"start       0 bytes",
		"type        unknown",
		"partuuid    (none)",
		"label       (none)"
	};
	struct zbl_ok_list_request request;

	/* The partition of the example that the machine starts from. */
	example();
	request = request_of(ZBL_OK_LIST_PARTITION);
	request.partition = 1U;
	expect_rows(&request, root, 7U, "partition disk0:3");

	/* A partition that is not in the table has no rows. */
	request.partition = 2U;
	expect_rows(&request, root, 0, "partition past the table");
	request.partition = ZBL_OK_PARTITION_MAX;
	expect_rows(&request, root, 0, "partition not chosen");

	/* A partition with no uuid and label, on a disk with no path. */
	devices_clear();
	disk_add("", 0, 0, 0, 58U * GIB, "");
	partition_add(2U, 0, 16U * GIB, ZBL_OK_PARTITION_UNKNOWN, "", "");
	request.partition = 0;
	expect_rows(&request, bare, 6U, "partition with nothing");
}

/* The lists of the disks by their short names and paths. */
static void
test_names(void)
{
	static const char *const show[] = {
		"a) /pci@0/pci@1d/nvme@0/disk  SAMSUNG MZVL2256HCHQ-00B00 GXA7401Q",
		"b) /pci@0/usb@14/storage@d/disk  SanDisk Ultra 1.00",
		"q) NO SELECTION"
	};
	static const char *const aliases[] = {
		"disk0     /pci@0/pci@1d/nvme@0/disk",
		"disk1     /pci@0/usb@14/storage@d/disk",
		"disk      /pci@0/pci@1d/nvme@0/disk"
	};
	struct zbl_ok_list_request request;

	/* The letters go with the disks in their order. */
	example();
	request = request_of(ZBL_OK_LIST_SHOW_DISKS);
	expect_rows(&request, show, 3U, "show-disks");

	/* The short name disk is another of disk0. */
	request = request_of(ZBL_OK_LIST_ALIASES);
	expect_rows(&request, aliases, 3U, "devalias");
}

/* The tree of the paths. */
static void
test_tree(void)
{
	static const char *const tree[] = {
		"/pci@0",
		"/pci@0/pci@1d",
		"/pci@0/pci@1d/nvme@0",
		"/pci@0/pci@1d/nvme@0/disk",
		"/pci@0/usb@14",
		"/pci@0/usb@14/storage@d",
		"/pci@0/usb@14/storage@d/disk"
	};
	static const char *const near[] = {
		"/pci@0",
		"/pci@0/pci@1d",
		"/pci@0/pci@1d/disk",
		"/pci@0/pci@1",
		"/pci@0/pci@1/disk"
	};
	struct zbl_ok_list_request request;

	/* Each part is written once, however many disks go through it. */
	example();
	request = request_of(ZBL_OK_LIST_DEVICES);
	expect_rows(&request, tree, 7U, "show-devs");

	/* A part that only starts like another is another part. */
	devices_clear();
	disk_add("/pci@0/pci@1d/disk", 13U, 0, 0, GIB, "");
	disk_add("/pci@0/pci@1/disk", 12U, 0, 0, GIB, "");
	expect_rows(&request, near, 5U, "show-devs of near names");
}

/* The list of the disks by what they hang on. */
static void
test_probe(void)
{
	static const char *const probe[] = {
		"/pci@0/pci@1d/nvme@0",
		"Target 0",
		"  Unit 1   Disk   SAMSUNG MZVL2256HCHQ-00B00 GXA7401Q   238 GB  disk0",
		"",
		"/pci@0/usb@14",
		"Target d",
		"  Unit 0   Removable Disk   SanDisk Ultra 1.00   57 GB  disk1",
		""
	};
	static const char *const kinds[] = {
		"/pci@0/sata@17",
		"Target 1",
		"  Unit 0   Read Only device   650 MB  disk0",
		"Target 2",
		"  Unit 0   Removable Disk   650 MB  disk1",
		"Target 3",
		"  Unit 0   Disk   650 MB  disk2",
		""
	};
	struct zbl_ok_list_request request;

	/* The example has two controllers. */
	example();
	request = request_of(ZBL_OK_LIST_PROBE);
	expect_rows(&request, probe, 8U, "probe-scsi");

	/* A disk that cannot be written of 2048 byte blocks is a read only one. */
	devices_clear();
	disk_add("/pci@0/sata@17/disk@1", 14U, 1U, 0, 650U * MIB, "");
	disk_add("/pci@0/sata@17/disk@2", 14U, 2U, 0, 650U * MIB, "");
	disk_add("/pci@0/sata@17/disk@3", 14U, 3U, 0, 650U * MIB, "");
	devices.disks[0].block_size = 2048U;
	devices.disks[0].read_only = 1;
	devices.disks[0].removable = 1;
	devices.disks[1].block_size = 2048U;
	devices.disks[1].removable = 1;
	devices.disks[2].read_only = 1;
	expect_rows(&request, kinds, 8U, "probe-scsi kinds");
}

/* A table with no disk. */
static void
test_empty(void)
{
	static const char *const none[] = {
		"No disks were found."
	};
	struct zbl_ok_list_request request;
	unsigned list;

	/* Every list but the one of a partition says so, and no more. */
	devices_clear();
	devices.cut = 1;
	devices.incomplete = 1;
	for (list = 0; list <= (unsigned)ZBL_OK_LIST_DEVICES; list++) {
		/* The list of a partition has no such row. */
		if (list == (unsigned)ZBL_OK_LIST_PARTITION)
			continue;
		request = request_of((enum zbl_ok_list)list);
		expect_rows(&request, none, 1U, "no disks");
	}
	request = request_of(ZBL_OK_LIST_PARTITION);
	expect_rows(&request, none, 0, "no disks, one partition");
}

/* The notes that a table is not whole. */
static void
test_notes(void)
{
	static const char *const show[] = {
		"a) /pci@0/pci@1d/nvme@0/disk  SAMSUNG MZVL2256HCHQ-00B00 GXA7401Q",
		"b) /pci@0/usb@14/storage@d/disk  SanDisk Ultra 1.00",
		"q) NO SELECTION",
		"More disks or partitions are not shown.",
		"Some of the disks could not be read."
	};
	static const char *const cut[] = {
		"No partitions were found on disk1.",
		"More disks or partitions are not shown."
	};
	static const char *const unread[] = {
		"No partitions were found on disk1.",
		"Some of the disks could not be read."
	};
	static const char *const tail[] = {
		"/pci@0/usb@14",
		"Target d",
		"  Unit 0   Removable Disk   SanDisk Ultra 1.00   57 GB  disk1",
		"",
		"Some of the disks could not be read."
	};
	struct zbl_ok_list_request request;
	char text[ZBL_OK_LIST_ROW_SIZE];
	unsigned index;
	int given;

	/* Both notes follow the list, the cut one first. */
	example();
	devices.cut = 1;
	devices.incomplete = 1;
	request = request_of(ZBL_OK_LIST_SHOW_DISKS);
	expect_rows(&request, show, 5U, "notes of show-disks");

	/* Each note stands alone too, also after a disk without partitions. */
	devices.incomplete = 0;
	request = request_of(ZBL_OK_LIST_PARTITIONS);
	request.disk = 1U;
	expect_rows(&request, cut, 2U, "cut note");
	devices.cut = 0;
	devices.incomplete = 1;
	expect_rows(&request, unread, 2U, "incomplete note");

	/* The blank line of the last group stands before the note. */
	request = request_of(ZBL_OK_LIST_PROBE);
	for (index = 0; index < 5U; index++) {
		given = zbl_ok_list_row(&devices, &request, index + 4U, text);
		expect(given != 0 && strcmp(text, tail[index]) == 0, "note after probe");
	}
	given = zbl_ok_list_row(&devices, &request, 9U, text);
	expect(given == 0, "probe ends after the note");

	/* One partition has no notes. */
	request = request_of(ZBL_OK_LIST_PARTITION);
	devices.cut = 1;
	given = zbl_ok_list_row(&devices, &request, 0, text);
	expect(given != 0 && strcmp(text, "name        disk0:1") == 0, "partition first row");
	given = zbl_ok_list_row(&devices, &request, 7U, text);
	expect(given == 0, "no note after a partition");
}

/* Disks with no path. */
static void
test_unnamed(void)
{
	static const char *const partitions[] = {
		"disk0   58 GB  disk0",
		"disk1   58 GB  disk1  SanDisk",
		"disk2   58 GB  /pci@0/pci@2/disk"
	};
	static const char *const show[] = {
		"a) disk0",
		"b) disk1  SanDisk",
		"c) /pci@0/pci@2/disk",
		"q) NO SELECTION"
	};
	static const char *const aliases[] = {
		"disk2     /pci@0/pci@2/disk"
	};
	static const char *const tree[] = {
		"disk0",
		"disk1",
		"/pci@0",
		"/pci@0/pci@2",
		"/pci@0/pci@2/disk"
	};
	static const char *const probe[] = {
		"(unnamed)",
		"Target 0",
		"  Unit 0   Disk   58 GB  disk0",
		"",
		"(unnamed)",
		"Target 0",
		"  Unit 0   Disk   SanDisk   58 GB  disk1",
		"",
		"/pci@0/pci@2",
		"Target 0",
		"  Unit 0   Disk   58 GB  disk2",
		""
	};
	struct zbl_ok_list_request request;

	/* The short name stands where the path would, and a path that is missing gives no alias. */
	devices_clear();
	disk_add("", 0, 0, 0, 58U * GIB, "");
	disk_add("", 0, 0, 0, 58U * GIB, "SanDisk");
	disk_add("/pci@0/pci@2/disk", 12U, 0, 0, 58U * GIB, "");
	request = request_of(ZBL_OK_LIST_PARTITIONS);
	expect_rows(&request, partitions, 3U, "unnamed partitions");
	request = request_of(ZBL_OK_LIST_SHOW_DISKS);
	expect_rows(&request, show, 4U, "unnamed show-disks");
	request = request_of(ZBL_OK_LIST_ALIASES);
	expect_rows(&request, aliases, 1U, "unnamed devalias");
	request = request_of(ZBL_OK_LIST_DEVICES);
	expect_rows(&request, tree, 5U, "unnamed show-devs");
	request = request_of(ZBL_OK_LIST_PROBE);
	expect_rows(&request, probe, 12U, "unnamed probe-scsi");
}

/* Disks on one controller. */
static void
test_groups(void)
{
	static const char *const same[] = {
		"/pci@0/scsi@2",
		"Target 0",
		"  Unit 0   Disk   1024 MB  disk0",
		"  Unit 1   Disk   1024 MB  disk1",
		""
	};
	static const char *const gap[] = {
		"/pci@0/nvme@0",
		"Target 0",
		"  Unit 1   Disk   1024 MB  disk0",
		"  Unit 2   Disk   1024 MB  disk2",
		"",
		"/pci@0/usb@14",
		"Target d",
		"  Unit 0   Disk   1024 MB  disk1",
		""
	};
	static const char *const differ[] = {
		"/pci@0/sata@17",
		"Target 0",
		"  Unit 0   Disk   1024 MB  disk0",
		"Target 1",
		"  Unit 0   Disk   1024 MB  disk1",
		"Target 0",
		"  Unit 0   Disk   1024 MB  disk2",
		""
	};
	struct zbl_ok_list_request request;

	/* One target with two units has one target line. */
	devices_clear();
	disk_add("/pci@0/scsi@2/disk@0", 13U, 0, 0, GIB, "");
	disk_add("/pci@0/scsi@2/disk@0,1", 13U, 0, 1U, GIB, "");
	request = request_of(ZBL_OK_LIST_PROBE);
	expect_rows(&request, same, 5U, "probe same target");

	/* A disk of the first controller may follow another one in the table. */
	devices_clear();
	disk_add("/pci@0/nvme@0/disk", 13U, 0, 1U, GIB, "");
	disk_add("/pci@0/usb@14/storage@d/disk", 13U, 0xdU, 0, GIB, "");
	disk_add("/pci@0/nvme@0/disk@2", 13U, 0, 2U, GIB, "");
	expect_rows(&request, gap, 9U, "probe with a gap");

	/* The target line is written again when the target changes back. */
	devices_clear();
	disk_add("/pci@0/sata@17/disk@0", 14U, 0, 0, GIB, "");
	disk_add("/pci@0/sata@17/disk@1", 14U, 1U, 0, GIB, "");
	disk_add("/pci@0/sata@17/disk@0,1", 14U, 0, 0, GIB, "");
	expect_rows(&request, differ, 8U, "probe targets");
}

/* A model that just fits on a row of the screen, and one that does not. */
static void
test_widths(void)
{
	static const char model38[] = "MODEL-6789012345678901234567890123456X";
	static const char model39[] = "MODEL-6789012345678901234567890123456XY";
	static const char model50[] = "MODEL-67890123456789012345678901234567890123456789";
	static const char model51[] = "MODEL-67890123456789012345678901234567890123456789X";
	static const char long_path[] = "/pci@0/pci@1/pci@2/pci@3/pci@4/pci@5/pci@6/pci@7/pci@8/pci@9/pci@a/pci@b/disk000";
	static char expected[ZBL_OK_LIST_ROW_SIZE];
	struct zbl_ok_list_request request;
	char text[ZBL_OK_LIST_ROW_SIZE];
	int given;

	/* The heading of 80 characters holds the model. */
	devices_clear();
	disk_add("/pci@0/pci@1d/nvme@0/disk", 20U, 0, 1U, 238U * GIB, model38);
	request = request_of(ZBL_OK_LIST_PARTITIONS);
	snprintf(expected, sizeof(expected), "disk0  238 GB  /pci@0/pci@1d/nvme@0/disk  %s", model38);
	expect(strlen(model38) == 38U && strlen(expected) == SCREEN_COLUMNS, "the model of 80");
	given = zbl_ok_list_row(&devices, &request, 0, text);
	expect(given != 0 && strcmp(text, expected) == 0, "heading of 80");

	/* One more byte drops the model. */
	text_copy(devices.disks[0].model, sizeof(devices.disks[0].model), model39);
	given = zbl_ok_list_row(&devices, &request, 0, text);
	expect(given != 0 && strcmp(text, "disk0  238 GB  /pci@0/pci@1d/nvme@0/disk") == 0, "heading of 81");

	/* The row of show-disks holds the model up to 80 too. */
	request = request_of(ZBL_OK_LIST_SHOW_DISKS);
	text_copy(devices.disks[0].model, sizeof(devices.disks[0].model), model50);
	snprintf(expected, sizeof(expected), "a) /pci@0/pci@1d/nvme@0/disk  %s", model50);
	expect(strlen(model50) == 50U && strlen(expected) == SCREEN_COLUMNS, "the show-disks model of 80");
	given = zbl_ok_list_row(&devices, &request, 0, text);
	expect(given != 0 && strcmp(text, expected) == 0, "show-disks of 80");
	text_copy(devices.disks[0].model, sizeof(devices.disks[0].model), model51);
	given = zbl_ok_list_row(&devices, &request, 0, text);
	expect(given != 0 && strcmp(text, "a) /pci@0/pci@1d/nvme@0/disk") == 0, "show-disks of 81");

	/* A long path is written whole, without the model. */
	devices_clear();
	disk_add(long_path, 72U, 0, 0, 238U * GIB, "SanDisk");
	expect(strlen(long_path) == 80U, "a path of 80");
	request = request_of(ZBL_OK_LIST_PARTITIONS);
	snprintf(expected, sizeof(expected), "disk0  238 GB  %s", long_path);
	given = zbl_ok_list_row(&devices, &request, 0, text);
	expect(given != 0 && strcmp(text, expected) == 0, "long path heading");
	request = request_of(ZBL_OK_LIST_ALIASES);
	snprintf(expected, sizeof(expected), "disk0     %s", long_path);
	given = zbl_ok_list_row(&devices, &request, 0, text);
	expect(given != 0 && strcmp(text, expected) == 0, "long path alias");
	request = request_of(ZBL_OK_LIST_SHOW_DISKS);
	snprintf(expected, sizeof(expected), "a) %s", long_path);
	given = zbl_ok_list_row(&devices, &request, 0, text);
	expect(given != 0 && strcmp(text, expected) == 0, "long path show");
}

/* The labels and the uuid column. */
static void
test_labels(void)
{
	static const char *const rows[] = {
		"  disk0:1     16 GB  zedBSD swap",
		"  disk0:2     16 GB  zedBSD swap                                      swap",
		"  disk0:3     16 GB  Basic data  " UUID_ROOT " abcdefghij",
		"  disk0:4     16 GB  Basic data  " UUID_ROOT " abcdefghij",
		"  disk0:5     16 GB  MBR 83      12345678-05                          data"
	};
	struct zbl_ok_list_request request;

	/* No uuid and no label leave no spaces at the end; a label is cut to ten. */
	devices_clear();
	disk_add("/pci@0/pci@1/disk", 12U, 0, 0, 58U * GIB, "");
	partition_add(1U, 0, 16U * GIB, ZBL_OK_PARTITION_ZEDBSD_SWAP, "", "");
	partition_add(2U, 0, 16U * GIB, ZBL_OK_PARTITION_ZEDBSD_SWAP, "", "swap");
	partition_add(3U, 0, 16U * GIB, ZBL_OK_PARTITION_BASIC_DATA, UUID_ROOT, "abcdefghij");
	partition_add(4U, 0, 16U * GIB, ZBL_OK_PARTITION_BASIC_DATA, UUID_ROOT, "abcdefghijklmnopqrstuvwxyz0123456789");
	partition_add(5U, 0, 16U * GIB, ZBL_OK_PARTITION_MBR, "12345678-05", "data");
	devices.partitions[4].mbr_type = 0x83U;
	request = request_of(ZBL_OK_LIST_PARTITIONS);
	request.disk = 0;
	expect_rows(&request, rows, 5U, "labels and uuid");
}

/* Names and sizes that are longer than their columns. */
static void
test_long_names(void)
{
	static const char *const named[] = {
		"  disk15:128  222 GB  zedBSD UFS  " UUID_ROOT " abcdefghi",
		"  disk15:129 10000 TB  zedBSD UFS  " UUID_ROOT " abcdefgh",
		"  disk15:12 10000 TB  zedBSD UFS  " UUID_ROOT " abcdefghi",
		"  disk15:1 10000 TB  zedBSD UFS  " UUID_ROOT " abcdefghij"
	};
	struct zbl_ok_list_request request;
	char text[ZBL_OK_LIST_ROW_SIZE];
	unsigned index;
	int given;

	/* The sixteenth disk's partitions, which a number of up to three digits names. */
	devices_clear();
	for (index = 0; index < 15U; index++)
		disk_add("", 0, 0, 0, GIB, "");
	disk_add("/pci@0/pci@1/disk", 12U, 0, 0, 58U * GIB, "");
	partition_add(128U, 0, 222U * GIB, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_ROOT, "abcdefghijklmnopqrstuvwxyz0123456789");
	partition_add(129U, 0, 10000U * TIB, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_ROOT, "abcdefghijklmnopqrstuvwxyz0123456789");
	partition_add(12U, 0, 10000U * TIB, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_ROOT, "abcdefghijklmnopqrstuvwxyz0123456789");
	partition_add(1U, 0, 10000U * TIB, ZBL_OK_PARTITION_ZEDBSD_UFS, UUID_ROOT, "abcdefghijklmnopqrstuvwxyz0123456789");
	request = request_of(ZBL_OK_LIST_PARTITIONS);
	request.disk = 15U;
	expect_rows(&request, named, 4U, "long names");

	/* Each of those rows is 80 characters. */
	for (index = 0; index < 4U; index++) {
		given = zbl_ok_list_row(&devices, &request, index, text);
		expect(given != 0 && strlen(text) == SCREEN_COLUMNS, "a long name keeps to the screen");
	}
}

/* Calls that lack something. */
static void
test_bad_calls(void)
{
	struct zbl_ok_list_request request;
	char text[ZBL_OK_LIST_ROW_SIZE];
	int given;

	/* Nothing is written without a table, a request or a room. */
	example();
	request = request_of(ZBL_OK_LIST_PARTITIONS);
	given = zbl_ok_list_row(0, &request, 0, text);
	expect(given == 0, "no table");
	given = zbl_ok_list_row(&devices, 0, 0, text);
	expect(given == 0, "no request");
	given = zbl_ok_list_row(&devices, &request, 0, 0);
	expect(given == 0, "no room");

	/* A list that is none of the lists has no rows. */
	request.list = (enum zbl_ok_list)99;
	given = zbl_ok_list_row(&devices, &request, 0, text);
	expect(given == 0, "unknown list");
}

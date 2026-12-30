/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check for an installation into a free range: the request's grammar
 * (and the requests it no longer has), the plan's checks, and the partitions laid out and written into a table
 * on a sparse file (in the directory given), with 512 and 4096 byte
 * sectors.  No device is opened.
 */

#include "userland/desktop/installer/admin/layout.h"
#include "userland/desktop/installer/admin/plan.h"

#include <uapi/gpt-type.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The request's text before the layout: a disk of 512 byte sectors. */
#define TEST_HEAD \
	"install disk 7 nvme0n1 512 2000409264 " \
	"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa "

/* The request's text after the layout. */
#define TEST_TAIL \
	" units 2 base desktop user 5:alice fullname 7:Alice A password 8:pa ss wd " \
	"root-password 7:se:cret autologin yes hostname 6:zedbsd\n"

/* A PARTUUID a tuple of the test names. */
#define TEST_UUID	"11111111-2222-4333-8444-555555555555"

/* The PARTUUIDs of the three partitions a layout makes. */
#define TEST_ESP_UUID	"eeeeeeee-2222-4333-8444-555555555551"
#define TEST_SWAP_UUID	"eeeeeeee-2222-4333-8444-555555555552"
#define TEST_ROOT_UUID	"eeeeeeee-2222-4333-8444-555555555553"

/* The GUID of the test's disks. */
#define TEST_DISK_UUID	"99999999-2222-4333-8444-555555555555"

/* The size of the test's disk, 72 GiB of sparse file. */
#define TEST_DISK_MIB	73728ULL

/* The writes of a cut run so far, the one that fails and whether half of it lands. */
static unsigned test_writes;
static unsigned test_cut_step;
static int test_cut_half;

/* The disk file of a test, its geometry and the file descriptor on it. */
struct test_disk {
	int fd;
	uint32_t sector_bytes;
	uint64_t sectors;
};

/* One partition a test's table starts with. */
struct test_part {
	unsigned slot;
	uint64_t start_mib;
	uint64_t mib;
	const char *type;
	const char *name;
	uint64_t attributes;
};

/* A table as Windows leaves a disk: free space between its two data partitions. */
static const struct test_part test_windows[] = {
	{ 1U, 1U, 100U, KERN_GPT_TYPE_EFI_SYSTEM, "EFI system partition", 0x8000000000000000ULL },
	{ 2U, 101U, 16U, KERN_GPT_TYPE_MICROSOFT_RESERVED, "Microsoft reserved partition", 0x8000000000000000ULL },
	{ 3U, 117U, 20480U, KERN_GPT_TYPE_BASIC_DATA, "Basic data partition", 0U },
	{ 4U, 61557U, 8192U, KERN_GPT_TYPE_BASIC_DATA, "Data", 0U },
	{ 5U, 69749U, 750U, KERN_GPT_TYPE_WINDOWS_RECOVERY, "Recovery", 0x8000000000000001ULL },
};

/* Where the free space of the Windows table starts and how long it is, in MiB. */
#define TEST_FREE_MIB		20597ULL
#define TEST_FREE_SIZE_MIB	40960ULL

/* The directory the disk files are made in. */
static const char *test_directory;

/* Count of failed checks the run reports. */
static int test_failures;

static void test_check(int condition, const char *what);
static int test_read(const char *layout, struct plan_request *request, size_t *consumed);
static void test_grammar(void);
static void test_grammar_refusals(void);
static void test_removed_requests(void);
static void test_prefixes(void);
static void test_plan_fill(uint32_t sector_bytes, struct plan_disk *disk, struct install_plan *plan);
static int test_plan_check(const struct plan_disk *disk, const struct install_plan *plan);
static void test_plan_checks(uint32_t sector_bytes);
static int test_disk_open(struct test_disk *disk, uint32_t sector_bytes);
static int test_disk_table(struct test_disk *disk, const struct test_part *parts, unsigned count);
static int test_disk_windows(struct test_disk *disk, uint32_t sector_bytes);
static void test_disk_close(struct test_disk *disk);
static int test_read_at(void *context, uint64_t offset, void *data, size_t size);
static int test_write_at(void *context, uint64_t offset, const void *data, size_t size);
static int test_flush(void *context);
static void test_io(struct test_disk *disk, struct dp_io *io);
static int test_load(struct test_disk *disk, struct dp_table *table);
static void test_mark(struct test_disk *disk, uint64_t sector);
static void test_marks(struct test_disk *disk, const struct test_part *parts, unsigned count);
static uint64_t test_digest(const struct test_disk *disk, int skip_tables);
static void test_fill_plan(const struct test_disk *disk, uint64_t start_mib, uint64_t mib, struct plan_disk *request_disk, struct install_plan *plan);
static void test_delete(const struct test_disk *disk, struct install_plan *plan, const struct test_part *part);
static void test_layout_uuids(struct layout_free *layout);
static int test_make(struct test_disk *disk, const struct plan_disk *request_disk, const struct install_plan *plan, struct layout_free *layout);
static void test_refused(struct test_disk *disk, const struct plan_disk *request_disk, const struct install_plan *plan, int expected, const char *what);
static void test_entries(struct test_disk *disk, uint8_t *primary, uint8_t *backup);
static void test_written(struct test_disk *disk, const struct plan_disk *request_disk, const struct install_plan *plan, const unsigned *slots, const char *what);
static void test_digest_sees(uint32_t sector_bytes);
static void test_images(uint32_t sector_bytes);
static void test_image_refusals(uint32_t sector_bytes);
static void test_slots(uint32_t sector_bytes);
static void test_example(uint32_t sector_bytes);
static void test_check_refusals(uint32_t sector_bytes);
static void test_protective_maximum(uint32_t sector_bytes);
static const char *test_word(struct test_disk *disk);
static void test_words(uint32_t sector_bytes);
static int test_write_cut(void *context, uint64_t offset, const void *data, size_t size);
static void test_cut(uint32_t sector_bytes, unsigned step, int half, const char *word, unsigned restrictions);
static void test_cuts(uint32_t sector_bytes);
static void test_leftover_slot(uint32_t sector_bytes, int high);
static void test_changed_after_look(uint32_t sector_bytes);
static void test_same_partition(void);
static void test_diskpart_failed(void);

int
main(
	int argc,
	char **argv)
{
	/* The disk files go in the directory given. */
	if (argc != 2) {
		fprintf(stderr, "usage: installer-layout-host-test DIRECTORY\n");
		return 2;
	}
	test_directory = argv[1];

	/* Runs the checks of the grammar and of the plan, both sector sizes. */
	test_grammar();
	test_grammar_refusals();
	test_removed_requests();
	test_prefixes();
	test_plan_checks(512U);
	test_plan_checks(4096U);

	/* The comparison the checks below rest on notices a byte changed anywhere. */
	test_digest_sees(512U);
	test_digest_sees(4096U);

	/* Lays partitions out and writes them, on files of both sector sizes. */
	test_images(512U);
	test_images(4096U);
	test_image_refusals(512U);
	test_image_refusals(4096U);
	test_slots(512U);
	test_slots(4096U);
	test_example(512U);
	test_example(4096U);
	test_check_refusals(512U);
	test_check_refusals(4096U);
	test_protective_maximum(512U);
	test_protective_maximum(4096U);

	/* What the probe calls each kind of table, and what a cut write leaves. */
	test_words(512U);
	test_words(4096U);
	test_cuts(512U);
	test_cuts(4096U);

	/* A slot with bytes left in it, and a table changed after it was looked at. */
	test_leftover_slot(512U, 0);
	test_leftover_slot(4096U, 0);
	test_leftover_slot(512U, 1);
	test_leftover_slot(4096U, 1);
	test_changed_after_look(512U);
	test_changed_after_look(4096U);

	/* A device opened now against the partition looked at. */
	test_same_partition();

	/* What a failed diskpart run is taken for. */
	test_diskpart_failed();

	/* Reports the run's result. */
	printf("installer-layout-host-test: %s (%d failures)\n", test_failures == 0 ? "PASS" : "FAIL", test_failures);
	if (test_failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Records one check and prints it. */
static void
test_check(
	int condition,
	const char *what)
{
	/* Prints and counts a failed check. */
	if (!condition) {
		printf("fail %s\n", what);
		test_failures++;
		return;
	}
	printf("ok %s\n", what);
}

/* Reads a request with a layout, the rest of it fixed. */
static int
test_read(
	const char *layout,
	struct plan_request *request,
	size_t *consumed)
{
	char text[PLAN_REQUEST_MAX];
	int error;

	/* The whole request's line. */
	snprintf(text, sizeof(text), "%s%s%s", TEST_HEAD, layout, TEST_TAIL);

	/* Reads it. */
	error = plan_request_read(text, strlen(text), request, consumed);
	if (error != 0)
		return error;

	/* Succeeded: the request is read. */
	return 0;
}

/* Checks what a free layout's request reads to. */
static void
test_grammar(void)
{
	static struct plan_request request;
	char layout[4096];
	size_t consumed;
	size_t used;
	unsigned i;
	int error;

	/* A worked example: 200 GiB of free space, one partition deleted. */
	error = test_read("free 629147648 419430400 536870912 17179869184 delete 1 "
			  "7:1048578048:943718400:" TEST_UUID, &request, &consumed);
	test_check(error == 0, "the free request reads");
	test_check(request.install.layout == PLAN_FREE, "its layout is free");
	test_check(request.install.free.start == 629147648ULL && request.install.free.sectors == 419430400ULL, "its range");
	test_check(request.install.free_esp_bytes == 536870912ULL, "its ESP size");
	test_check(request.install.free_swap_bytes == 17179869184ULL, "its swap size");
	test_check(request.install.delete_count == 1U, "one delete");
	test_check(request.install.deleted[0].disk == 7ULL && request.install.deleted[0].start == 1048578048ULL &&
		   request.install.deleted[0].sectors == 943718400ULL, "the deleted range");
	test_check(strcmp(request.install.deleted[0].partuuid, TEST_UUID) == 0, "the deleted PARTUUID");
	test_check(request.install.unit_count == 2U, "the units after the layout");
	error = plan_install_check(&request.disk, &request.install);
	test_check(error == 0, "the example passes the plan check");

	/* No delete. */
	error = test_read("free 2048 67108864 536870912 17179869184 delete 0", &request, &consumed);
	test_check(error == 0 && request.install.delete_count == 0U, "delete 0 reads");

	/* Sixteen deletes, each another partition. */
	used = (size_t)snprintf(layout, sizeof(layout), "free 2048 67108864 536870912 17179869184 delete 16");
	for (i = 0; i < 16U; i++)
		used += (size_t)snprintf(layout + used, sizeof(layout) - used, " 7:%u:2048:%s", 4096U + i * 2048U, TEST_UUID);
	error = test_read(layout, &request, &consumed);
	test_check(error == 0 && request.install.delete_count == 16U, "delete 16 reads");
}

/* Checks the requests the grammar refuses. */
static void
test_grammar_refusals(void)
{
	static struct plan_request request;
	char layout[4096];
	size_t consumed;
	size_t used;
	unsigned i;
	int error;

	/* Seventeen deletes. */
	used = (size_t)snprintf(layout, sizeof(layout), "free 2048 67108864 536870912 17179869184 delete 17");
	for (i = 0; i < 17U; i++)
		used += (size_t)snprintf(layout + used, sizeof(layout) - used, " 7:%u:2048:%s", 4096U + i * 2048U, TEST_UUID);
	error = test_read(layout, &request, &consumed);
	test_check(error == EINVAL, "delete 17 is refused");

	/* Words and numbers that are not the grammar's. */
	error = test_read("free 2048 67108864 536870912 17179869184 remove 0", &request, &consumed);
	test_check(error == EINVAL, "another word than delete is refused");
	error = test_read("free 2048 67108864 536870912 17179869184 delete x", &request, &consumed);
	test_check(error == EINVAL, "a count that is not a number is refused");
	error = test_read("free 2048 67108864 536870912 delete 0", &request, &consumed);
	test_check(error == EINVAL, "a size left out is refused");
	error = test_read("free x 67108864 536870912 17179869184 delete 0", &request, &consumed);
	test_check(error == EINVAL, "a start that is not a number is refused");
	error = test_read("free 2048 67108864 536870912 17179869184 delete 1 7:4096:2048:nope", &request, &consumed);
	test_check(error == EINVAL, "a PARTUUID that is not one is refused");
	error = test_read("free 2048 67108864 536870912 17179869184 delete 2 7:4096:2048:" TEST_UUID, &request, &consumed);
	test_check(error == EINVAL, "a delete left out is refused");
}

/*
 * Checks the requests the helper does not take: a change of the table, a
 * layout in chosen partitions and a whole disk without a swap partition.
 */
static void
test_removed_requests(void)
{
	static const char *const edit[] = {
		"edit delete disk 7 nvme0n1 512 2000409264 "
		"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa "
		"part 7:4096:2048:" TEST_UUID "\n",
		"edit create disk 7 nvme0n1 512 2000409264 "
		"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa "
		"new 2048 2048\n",
		"edit create-with-esp disk 7 nvme0n1 512 2000409264 "
		"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa "
		"esp 2048 1048576 new 1050624 2048\n"
	};
	static struct plan_request request;
	size_t consumed;
	unsigned i;
	int error;

	/* Each change of the table is no request at all. */
	for (i = 0; i < sizeof(edit) / sizeof(edit[0]); i++) {
		error = plan_request_read(edit[i], strlen(edit[i]), &request, &consumed);
		test_check(error == EINVAL, "an edit request is refused");
	}

	/* Chosen partitions, with a swap file or a swap partition. */
	error = test_read("chosen esp 7:2048:1048576:" TEST_UUID " root 7:1050624:2048:" TEST_UUID " swap none",
			  &request, &consumed);
	test_check(error == EINVAL, "a chosen layout without a swap partition is refused");
	error = test_read("chosen esp 7:2048:1048576:" TEST_UUID " root 7:1050624:2048:" TEST_UUID
			  " swap 7:1052672:2048:" TEST_UUID, &request, &consumed);
	test_check(error == EINVAL, "a chosen layout with a swap partition is refused");

	/* The whole disk always has a swap partition. */
	error = test_read("whole 536870912 17179869184", &request, &consumed);
	test_check(error == 0 && request.install.layout == PLAN_WHOLE, "a whole disk with a swap partition reads");
	test_check(plan_install_check(&request.disk, &request.install) == 0, "and passes the plan check");
	error = test_read("whole 536870912 0", &request, &consumed);
	test_check(error == 0, "a whole disk without a swap partition reads");
	test_check(plan_install_check(&request.disk, &request.install) == EINVAL, "and is refused by the plan check");
}

/* Checks that every prefix of a request is not yet whole. */
static void
test_prefixes(void)
{
	static struct plan_request request;
	char text[PLAN_REQUEST_MAX];
	size_t consumed;
	size_t length;
	size_t i;
	unsigned wrong;
	int error;

	/* The request with one delete. */
	snprintf(text, sizeof(text), "%sfree 2048 67108864 536870912 17179869184 delete 1 7:4096:2048:%s%s",
		 TEST_HEAD, TEST_UUID, TEST_TAIL);
	length = strlen(text);

	/* Each shorter part of it. */
	wrong = 0U;
	for (i = 0; i < length; i++) {
		error = plan_request_read(text, i, &request, &consumed);
		if (error != EAGAIN)
			wrong++;
	}
	test_check(wrong == 0U, "every prefix is EAGAIN");

	/* The whole of it. */
	error = plan_request_read(text, length, &request, &consumed);
	test_check(error == 0 && consumed == length, "the whole request reads");
}

/* Fills a plan that passes: a range of 32 GiB from 1 MiB of a large disk. */
static void
test_plan_fill(
	uint32_t sector_bytes,
	struct plan_disk *disk,
	struct install_plan *plan)
{
	uint64_t grid;

	/* A disk of 1 TiB. */
	memset(disk, 0, sizeof(*disk));
	disk->registration = 7U;
	disk->sector_bytes = sector_bytes;
	disk->sectors = (1ULL << 40) / sector_bytes;

	/* The free range and the sizes. */
	grid = PLAN_ALIGN_BYTES / sector_bytes;
	memset(plan, 0, sizeof(*plan));
	plan->layout = PLAN_FREE;
	plan->free.start = grid;
	plan->free.sectors = (32ULL << 30) / sector_bytes;
	plan->free_esp_bytes = 512ULL << 20;
	plan->free_swap_bytes = 16ULL << 30;

	/* Something to install and its person. */
	plan->unit_count = 1U;
	strcpy(plan->unit[0], "base");
	strcpy(plan->user, "alice");
	strcpy(plan->password, "pass word");
	strcpy(plan->root_password, "root word");
	strcpy(plan->hostname, "zedbsd");
}

/* Reports what the plan check says. */
static int
test_plan_check(
	const struct plan_disk *disk,
	const struct install_plan *plan)
{
	int error;

	/* The helper's check of a plan. */
	error = plan_install_check(disk, plan);

	/* Reports its answer. */
	return error;
}

/* Checks the refusals of the request alone: the range, the sizes, the deletes. */
static void
test_plan_checks(
	uint32_t sector_bytes)
{
	struct plan_disk disk;
	struct install_plan plan;
	uint64_t grid;
	uint64_t swap;
	int error;

	/* The plan that passes. */
	grid = PLAN_ALIGN_BYTES / sector_bytes;
	test_plan_fill(sector_bytes, &disk, &plan);
	error = test_plan_check(&disk, &plan);
	test_check(error == 0, "the plan passes");

	/* The range: off the grid, into the first or the last MiB, empty. */
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free.start += 1U;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "a start off the grid");
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free.sectors += 1U;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "a size off the grid");
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free.start = 0U;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "a range in the first MiB");
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free.start = disk.sectors - plan.free.sectors;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "a range into the last MiB");
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free.sectors = 0U;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "an empty range");

	/* The sizes. */
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free_esp_bytes -= PLAN_ALIGN_BYTES;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "an ESP under 512 MiB");
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free_esp_bytes += 4096U;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "an ESP of no whole MiB");
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free_swap_bytes = 0U;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "no swap partition");
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free_swap_bytes += 4096U;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "a swap of no whole MiB");

	/* The ESP, the swap and 1 MiB have to fit. */
	test_plan_fill(sector_bytes, &disk, &plan);
	swap = plan.free_swap_bytes;
	plan.free.sectors = (plan.free_esp_bytes + swap) / sector_bytes;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "no room for a root");
	plan.free.sectors += grid;
	test_check(test_plan_check(&disk, &plan) == 0, "a root of 1 MiB fits");
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.free_esp_bytes = 1ULL << 63;
	plan.free_swap_bytes = 1ULL << 63;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "sizes whose sum wraps");

	/* The deletes. */
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.delete_count = PLAN_DELETES_MAX + 1U;
	test_check(test_plan_check(&disk, &plan) == EINVAL, "seventeen deletes");
	test_plan_fill(sector_bytes, &disk, &plan);
	plan.delete_count = 1U;
	plan.deleted[0].disk = 8U;
	plan.deleted[0].start = grid * 2U;
	plan.deleted[0].sectors = grid;
	strcpy(plan.deleted[0].partuuid, TEST_UUID);
	test_check(test_plan_check(&disk, &plan) == EINVAL, "another disk's partition");
	plan.deleted[0].disk = 7U;
	test_check(test_plan_check(&disk, &plan) == 0, "this disk's partition");
	plan.delete_count = 2U;
	plan.deleted[1] = plan.deleted[0];
	test_check(test_plan_check(&disk, &plan) == EINVAL, "the same partition twice");
	plan.deleted[1].start += grid;
	test_check(test_plan_check(&disk, &plan) == 0, "two partitions");
}

/* Makes an empty sparse disk file of the test's size. */
static int
test_disk_open(
	struct test_disk *disk,
	uint32_t sector_bytes)
{
	char path[512];
	int error;

	/* The file, emptied if a check before left it. */
	snprintf(path, sizeof(path), "%s/disk%u.img", test_directory, sector_bytes);
	disk->sector_bytes = sector_bytes;
	disk->sectors = TEST_DISK_MIB * (PLAN_ALIGN_BYTES / sector_bytes);
	disk->fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (disk->fd < 0)
		return errno;

	/* Its size, without any block. */
	error = ftruncate(disk->fd, (off_t)(TEST_DISK_MIB * PLAN_ALIGN_BYTES));
	if (error != 0)
		return errno;

	/* Succeeded: the disk is empty. */
	return 0;
}

/* Writes a new GPT with the partitions given to the disk file. */
static int
test_disk_table(
	struct test_disk *disk,
	const struct test_part *parts,
	unsigned count)
{
	struct dp_table table;
	struct dp_io io;
	char uuid[PLAN_GUID_TEXT + 1U];
	uint64_t grid;
	unsigned i;
	int started;
	int error;

	/* A new, empty GPT. */
	test_io(disk, &io);
	error = dp_initialize_gpt(&table, &io, TEST_DISK_UUID);
	if (error != 0)
		return error;

	/* Each partition, its PARTUUID made from its slot. */
	grid = PLAN_ALIGN_BYTES / disk->sector_bytes;
	for (i = 0; i < count; i++) {
		snprintf(uuid, sizeof(uuid), "cccccccc-2222-4333-8444-%012u", parts[i].slot);
		error = dp_add(&table, parts[i].slot, parts[i].start_mib * grid, parts[i].mib * grid, parts[i].type, uuid, parts[i].name);
		if (error != 0)
			break;

		/* The attributes, which dp_add leaves clear. */
		if (parts[i].attributes != 0U) {
			error = dp_modify(&table, parts[i].slot, parts[i].type, uuid, parts[i].name, parts[i].attributes);
			if (error != 0)
				break;
		}
	}

	/* The write. */
	if (error == 0)
		error = dp_write(&table, &started);
	dp_free(&table);

	/* Reports why the table was not written. */
	if (error != 0)
		return error;

	/* Succeeded: the file holds the table. */
	return 0;
}

/* Makes a disk as Windows leaves it, with marks in its partitions and its free space. */
static int
test_disk_windows(
	struct test_disk *disk,
	uint32_t sector_bytes)
{
	unsigned count;
	int error;

	/* The empty file and the table. */
	error = test_disk_open(disk, sector_bytes);
	if (error != 0)
		return error;
	count = sizeof(test_windows) / sizeof(test_windows[0]);
	error = test_disk_table(disk, test_windows, count);
	if (error != 0)
		return error;

	/* Marks where a write outside the table would be seen. */
	test_marks(disk, test_windows, count);

	/* Succeeded: the disk is ready. */
	return 0;
}

/* Closes a disk file. */
static void
test_disk_close(
	struct test_disk *disk)
{
	/* The file stays for a look after a failed run. */
	close(disk->fd);
}

/* Reads from the disk file. */
static int
test_read_at(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	ssize_t count;

	/* The bytes at the offset. */
	count = pread(*(int *)context, data, size, (off_t)offset);
	if (count < 0)
		return errno;
	if ((size_t)count != size)
		return EIO;

	/* Succeeded: all of them were read. */
	return 0;
}

/* Writes to the disk file. */
static int
test_write_at(
	void *context,
	uint64_t offset,
	const void *data,
	size_t size)
{
	ssize_t count;

	/* The bytes at the offset. */
	count = pwrite(*(int *)context, data, size, (off_t)offset);
	if (count < 0)
		return errno;
	if ((size_t)count != size)
		return EIO;

	/* Succeeded: all of them were written. */
	return 0;
}

/* Flushes the disk file, which needs nothing here. */
static int
test_flush(
	void *context)
{
	/* The test's file is read back through the same cache. */
	(void)context;

	/* Succeeded. */
	return 0;
}

/* Describes a disk file to the table codec. */
static void
test_io(
	struct test_disk *disk,
	struct dp_io *io)
{
	/* The file behind the calls, and its geometry. */
	memset(io, 0, sizeof(*io));
	io->context = &disk->fd;
	io->sectors = disk->sectors;
	io->sector_size = disk->sector_bytes;
	io->read = test_read_at;
	io->write = test_write_at;
	io->flush = test_flush;
}

/* Reads a disk file's table. */
static int
test_load(
	struct test_disk *disk,
	struct dp_table *table)
{
	struct dp_io io;
	int error;

	/* The table of the file. */
	test_io(disk, &io);
	error = dp_load(table, &io);
	if (error != 0)
		return error;

	/* Succeeded: the table is loaded. */
	return 0;
}

/* Writes a mark at a sector. */
static void
test_mark(
	struct test_disk *disk,
	uint64_t sector)
{
	char mark[32];
	int error;

	/* A text that names the sector. */
	memset(mark, 0, sizeof(mark));
	snprintf(mark, sizeof(mark), "mark at %llu", (unsigned long long)sector);
	error = test_write_at(&disk->fd, sector * disk->sector_bytes, mark, sizeof(mark));
	test_check(error == 0, "a mark is written");
}

/* Marks the first and the last sector of each partition, and places of the free space. */
static void
test_marks(
	struct test_disk *disk,
	const struct test_part *parts,
	unsigned count)
{
	uint64_t grid;
	unsigned i;

	/* Each partition's head and tail. */
	grid = PLAN_ALIGN_BYTES / disk->sector_bytes;
	for (i = 0; i < count; i++) {
		test_mark(disk, parts[i].start_mib * grid);
		test_mark(disk, (parts[i].start_mib + parts[i].mib) * grid - 1U);
	}

	/* The head, the middle and the tail of the free space. */
	test_mark(disk, TEST_FREE_MIB * grid);
	test_mark(disk, (TEST_FREE_MIB + TEST_FREE_SIZE_MIB / 2U) * grid);
	test_mark(disk, (TEST_FREE_MIB + TEST_FREE_SIZE_MIB) * grid - 1U);
}

/*
 * Digests every byte that is not zero with its place, looking only at the
 * parts of the file that have blocks.  With skip_tables, the protective MBR
 * and both copies of the GPT are left out.
 */
static uint64_t
test_digest(
	const struct test_disk *disk,
	int skip_tables)
{
	static uint8_t buffer[65536];
	uint64_t digest;
	uint64_t table_bytes;
	uint64_t end;
	uint64_t at;
	uint64_t offset;
	off_t data;
	off_t hole;
	ssize_t got;
	ssize_t i;

	/* The bytes of the GPT at each end, beside the MBR: the header and the 16 KiB of entries. */
	table_bytes = disk->sector_bytes + 16384U;
	end = disk->sectors * disk->sector_bytes;
	digest = 1469598103934665603ULL;

	/* Each part of the file that has blocks. */
	for (data = lseek(disk->fd, 0, SEEK_DATA); data >= 0; data = lseek(disk->fd, hole, SEEK_DATA)) {
		hole = lseek(disk->fd, data, SEEK_HOLE);
		if (hole < 0)
			break;

		/* Its bytes, piece by piece. */
		for (at = (uint64_t)data; at < (uint64_t)hole; at += (uint64_t)got) {
			got = pread(disk->fd, buffer, sizeof(buffer), (off_t)at);
			if (got <= 0)
				return 0U;

			/* Each byte that is not zero, with its place. */
			for (i = 0; i < got && at + (uint64_t)i < (uint64_t)hole; i++) {
				offset = at + (uint64_t)i;
				if (buffer[i] == 0U)
					continue;
				if (skip_tables && (offset < disk->sector_bytes + table_bytes || offset >= end - table_bytes))
					continue;
				digest = (digest ^ offset) * 1099511628211ULL;
				digest = (digest ^ buffer[i]) * 1099511628211ULL;
			}
		}
	}

	/* The digest of the file. */
	return digest;
}

/* Fills a request's disk and a plan into the range given, without deletes. */
static void
test_fill_plan(
	const struct test_disk *disk,
	uint64_t start_mib,
	uint64_t mib,
	struct plan_disk *request_disk,
	struct install_plan *plan)
{
	uint64_t grid;

	/* The disk as the request names it. */
	test_plan_fill(disk->sector_bytes, request_disk, plan);
	request_disk->sectors = disk->sectors;

	/* The range, in sectors. */
	grid = PLAN_ALIGN_BYTES / disk->sector_bytes;
	plan->free.start = start_mib * grid;
	plan->free.sectors = mib * grid;
}

/* Adds a partition of a test's table to a plan's deletes. */
static void
test_delete(
	const struct test_disk *disk,
	struct install_plan *plan,
	const struct test_part *part)
{
	struct plan_tuple *tuple;
	uint64_t grid;

	/* The tuple the screen would send. */
	grid = PLAN_ALIGN_BYTES / disk->sector_bytes;
	tuple = &plan->deleted[plan->delete_count];
	tuple->disk = 7U;
	tuple->start = part->start_mib * grid;
	tuple->sectors = part->mib * grid;
	snprintf(tuple->partuuid, sizeof(tuple->partuuid), "cccccccc-2222-4333-8444-%012u", part->slot);
	plan->delete_count++;
}

/* Sets the three PARTUUIDs a layout's caller sets. */
static void
test_layout_uuids(
	struct layout_free *layout)
{
	/* Clears the layout, then names the three. */
	memset(layout, 0, sizeof(*layout));
	strcpy(layout->esp.partuuid, TEST_ESP_UUID);
	strcpy(layout->swap.partuuid, TEST_SWAP_UUID);
	strcpy(layout->root.partuuid, TEST_ROOT_UUID);
}

/* Plans a layout on a disk's table as the helper does: the plan first, then the table. */
static int
test_make(
	struct test_disk *disk,
	const struct plan_disk *request_disk,
	const struct install_plan *plan,
	struct layout_free *layout)
{
	struct dp_table table;
	int error;

	/* The request's own checks. */
	error = plan_install_check(request_disk, plan);
	if (error != 0)
		return error;

	/* Then the table's. */
	error = test_load(disk, &table);
	if (error != 0)
		return error;
	test_layout_uuids(layout);
	error = layout_free_make(&table, request_disk, plan, layout);
	dp_free(&table);
	if (error != 0)
		return error;

	/* Succeeded: the layout is planned. */
	return 0;
}

/* Checks that a plan is refused with an errno and that the disk is untouched. */
static void
test_refused(
	struct test_disk *disk,
	const struct plan_disk *request_disk,
	const struct install_plan *plan,
	int expected,
	const char *what)
{
	struct layout_free layout;
	uint64_t before;
	uint64_t after;
	int error;

	/* The disk before, the refusal and the disk after. */
	before = test_digest(disk, 0);
	error = test_make(disk, request_disk, plan, &layout);
	after = test_digest(disk, 0);
	test_check(error == expected, what);
	test_check(before == after, "the refusal changes no byte");
}

/* Reads both copies of the 128 entries of 128 bytes. */
static void
test_entries(
	struct test_disk *disk,
	uint8_t *primary,
	uint8_t *backup)
{
	uint64_t blocks;
	int error;

	/* The primary after the header, the backup before the last sector. */
	blocks = 16384U / disk->sector_bytes;
	error = test_read_at(&disk->fd, 2U * (uint64_t)disk->sector_bytes, primary, 16384U);
	test_check(error == 0, "the primary entries read");
	error = test_read_at(&disk->fd, (disk->sectors - 1U - blocks) * disk->sector_bytes, backup, 16384U);
	test_check(error == 0, "the backup entries read");
}

/*
 * Plans a layout, writes it and reads it back: the table passes the check,
 * nothing outside the GPT and the MBR changed, every kept entry's 128 bytes
 * stand in both copies, and the three partitions took the slots given.
 */
static void
test_written(
	struct test_disk *disk,
	const struct plan_disk *request_disk,
	const struct install_plan *plan,
	const unsigned *slots,
	const char *what)
{
	static uint8_t before_primary[16384];
	static uint8_t before_backup[16384];
	static uint8_t after_primary[16384];
	static uint8_t after_backup[16384];
	struct layout_free layout;
	struct dp_table table;
	uint64_t outside_before;
	uint64_t outside_after;
	unsigned i;
	size_t at;
	int same;
	int differs;
	int started;
	int error;

	/* What the disk holds before. */
	printf("case %s (%u byte sectors)\n", what, disk->sector_bytes);
	test_entries(disk, before_primary, before_backup);
	outside_before = test_digest(disk, 1);

	/* The layout, on the table as the helper loads it. */
	error = plan_install_check(request_disk, plan);
	test_check(error == 0, "the plan passes");
	error = test_load(disk, &table);
	test_check(error == 0, "the table loads");
	if (error != 0)
		return;
	test_layout_uuids(&layout);
	error = layout_free_make(&table, request_disk, plan, &layout);
	test_check(error == 0, "the layout is planned");

	/* The write, as diskpart does it. */
	if (error == 0)
		error = dp_write(&table, &started);
	test_check(error == 0, "the table is written");
	dp_free(&table);

	/* The slots. */
	test_check(layout.esp_slot == slots[0] && layout.swap_slot == slots[1] && layout.root_slot == slots[2], "the slots");

	/* The table read back is the planned one. */
	error = test_load(disk, &table);
	test_check(error == 0, "the written table loads");
	if (error != 0)
		return;
	error = layout_free_check(&table, &layout);
	test_check(error == 0, "the written table passes the check");
	dp_free(&table);

	/* Nothing outside the table changed. */
	outside_after = test_digest(disk, 1);
	test_check(outside_before == outside_after, "no byte outside the table changed");

	/* Every kept entry's bytes, in both copies. */
	test_entries(disk, after_primary, after_backup);
	same = 1;
	for (i = 0; i < layout.kept_count; i++) {
		at = (size_t)(layout.kept[i].slot - 1U) * 128U;
		differs = memcmp(before_primary + at, after_primary + at, 128U);
		if (differs != 0)
			same = 0;
		differs = memcmp(before_backup + at, after_backup + at, 128U);
		if (differs != 0)
			same = 0;
	}
	test_check(same, "the kept entries' records stand");
}

/* Checks that the digest changes for a byte changed in a partition, in the free space and, unless skipped, in the table. */
static void
test_digest_sees(
	uint32_t sector_bytes)
{
	struct test_disk disk;
	uint64_t grid;
	uint64_t whole;
	uint64_t outside;
	int error;

	/* The Windows disk and both its digests. */
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the Windows disk is made");
	grid = PLAN_ALIGN_BYTES / sector_bytes;
	whole = test_digest(&disk, 0);
	outside = test_digest(&disk, 1);

	/* A byte in the table is seen only by the whole digest. */
	test_mark(&disk, 1U);
	test_check(test_digest(&disk, 0) != whole, "the digest sees the table");
	test_check(test_digest(&disk, 1) == outside, "the outside digest leaves the table out");

	/* A byte in the free space and one in a partition are seen by both. */
	test_mark(&disk, (TEST_FREE_MIB + 1U) * grid);
	test_check(test_digest(&disk, 1) != outside, "the digest sees the free space");
	outside = test_digest(&disk, 1);
	test_mark(&disk, 120U * grid);
	test_check(test_digest(&disk, 1) != outside, "the digest sees a partition");
	test_disk_close(&disk);
}

/* Writes layouts with no delete, one and two into the Windows disk. */
static void
test_images(
	uint32_t sector_bytes)
{
	const unsigned slots[3] = { 6U, 7U, 8U };
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	int error;

	/* No delete: the free space between the partitions; the highest slot kept is 5. */
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the Windows disk is made");
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_written(&disk, &request_disk, &plan, slots, "no delete");
	test_disk_close(&disk);

	/* One delete: the data partition after the free space, whose range is taken too. */
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the Windows disk is made");
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB + 8192U, &request_disk, &plan);
	test_delete(&disk, &plan, &test_windows[3]);
	test_written(&disk, &request_disk, &plan, slots, "one delete");
	test_disk_close(&disk);

	/* Two deletes: both data partitions and the free space between them. */
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the Windows disk is made");
	test_fill_plan(&disk, 117U, 61557U - 117U + 8192U, &request_disk, &plan);
	test_delete(&disk, &plan, &test_windows[2]);
	test_delete(&disk, &plan, &test_windows[3]);
	test_written(&disk, &request_disk, &plan, slots, "two deletes");
	test_disk_close(&disk);
}

/* Checks every refusal on real tables, each leaving the disk as it was. */
static void
test_image_refusals(
	uint32_t sector_bytes)
{
	struct test_part many[17];
	struct test_part edge;
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	struct layout_free layout;
	struct dp_table table;
	uint8_t mbr[4096];
	uint64_t grid;
	uint64_t before;
	uint64_t after;
	unsigned i;
	int started;
	int error;

	/* The request's own faults: refused before the table is looked at. */
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the Windows disk is made");
	grid = PLAN_ALIGN_BYTES / sector_bytes;
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	plan.free.start += 1U;
	test_refused(&disk, &request_disk, &plan, EINVAL, "a range off the grid is refused");
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	plan.free_swap_bytes = 0U;
	test_refused(&disk, &request_disk, &plan, EINVAL, "a request without swap is refused");
	test_fill_plan(&disk, TEST_FREE_MIB, 16896U, &request_disk, &plan);
	test_refused(&disk, &request_disk, &plan, EINVAL, "a range with no room for a root is refused");
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_delete(&disk, &plan, &test_windows[3]);
	test_delete(&disk, &plan, &test_windows[3]);
	test_refused(&disk, &request_disk, &plan, EINVAL, "the same delete twice is refused");

	/* A delete that names another range or PARTUUID than the table's. */
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_delete(&disk, &plan, &test_windows[3]);
	plan.deleted[0].start += grid;
	test_refused(&disk, &request_disk, &plan, ESTALE, "a delete with another start is stale");
	plan.deleted[0].start -= grid;
	plan.deleted[0].sectors -= grid;
	test_refused(&disk, &request_disk, &plan, ESTALE, "a delete with another size is stale");
	plan.deleted[0].sectors += grid;
	strcpy(plan.deleted[0].partuuid, TEST_UUID);
	test_refused(&disk, &request_disk, &plan, ESTALE, "a delete with another PARTUUID is stale");

	/* A range that takes a partition not deleted. */
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB + 8192U, &request_disk, &plan);
	test_refused(&disk, &request_disk, &plan, EEXIST, "the range takes a kept partition");
	test_fill_plan(&disk, TEST_FREE_MIB - 1U, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_refused(&disk, &request_disk, &plan, EEXIST, "the range starts in a kept partition");

	/* A degraded GPT, its backup header spoiled. */
	memset(mbr, 0, sizeof(mbr));
	error = test_write_at(&disk.fd, (disk.sectors - 1U) * sector_bytes, mbr, sector_bytes);
	test_check(error == 0, "the backup header is spoiled");
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_refused(&disk, &request_disk, &plan, EOPNOTSUPP, "a degraded table is refused");
	test_disk_close(&disk);

	/* A range outside the sectors an empty table uses, its limits moved in memory. */
	error = test_disk_open(&disk, sector_bytes);
	test_check(error == 0, "an empty disk is made");
	error = test_disk_table(&disk, NULL, 0U);
	test_check(error == 0, "an empty table is written");
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	before = test_digest(&disk, 0);
	error = test_load(&disk, &table);
	test_check(error == 0, "the table loads");
	table.copy[table.selected].last = (TEST_FREE_MIB + 100U) * grid;
	test_layout_uuids(&layout);
	error = layout_free_make(&table, &request_disk, &plan, &layout);
	test_check(error == EINVAL, "a range past the last usable sector");
	dp_free(&table);
	error = test_load(&disk, &table);
	test_check(error == 0, "the table loads");
	table.copy[table.selected].first = TEST_FREE_MIB * grid + 1U;
	error = layout_free_make(&table, &request_disk, &plan, &layout);
	test_check(error == EINVAL, "a range before the first usable sector");
	dp_free(&table);
	after = test_digest(&disk, 0);
	test_check(before == after, "the refusals change no byte");
	test_disk_close(&disk);

	/* An MBR, with one partition of type 7. */
	error = test_disk_open(&disk, sector_bytes);
	test_check(error == 0, "an empty disk is made");
	memset(mbr, 0, sizeof(mbr));
	mbr[446 + 4] = 0x07;
	mbr[446 + 9] = 0x08;
	mbr[446 + 13] = 0x10;
	mbr[510] = 0x55;
	mbr[511] = 0xaa;
	error = test_write_at(&disk.fd, 0U, mbr, sector_bytes);
	test_check(error == 0, "an MBR is written");
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_refused(&disk, &request_disk, &plan, EOPNOTSUPP, "an MBR is refused");
	test_disk_close(&disk);

	/* Fourteen partitions leave no room for three more; seventeen are more than a table may have. */
	for (i = 0; i < 17U; i++) {
		many[i].slot = i + 1U;
		many[i].start_mib = 1U + i * 2U;
		many[i].mib = 1U;
		many[i].type = KERN_GPT_TYPE_BASIC_DATA;
		many[i].name = "part";
		many[i].attributes = 0U;
	}
	error = test_disk_open(&disk, sector_bytes);
	test_check(error == 0, "an empty disk is made");
	error = test_disk_table(&disk, many, 14U);
	test_check(error == 0, "fourteen partitions are written");
	test_fill_plan(&disk, 1000U, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_refused(&disk, &request_disk, &plan, ENOSPC, "fourteen kept partitions leave no room");
	test_delete(&disk, &plan, &many[13]);
	error = test_make(&disk, &request_disk, &plan, &layout);
	test_check(error == 0 && layout.kept_count == 13U, "thirteen kept partitions fit");
	error = test_disk_table(&disk, many, 17U);
	test_check(error == 0, "seventeen partitions are written");
	test_fill_plan(&disk, 1000U, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_refused(&disk, &request_disk, &plan, ENOSPC, "seventeen partitions leave no room");

	/* Overlap to the sector: a partition that ends or begins one sector inside the range. */
	edge.slot = 1U;
	edge.start_mib = 999U;
	edge.mib = 1U;
	edge.type = KERN_GPT_TYPE_BASIC_DATA;
	edge.name = "edge";
	edge.attributes = 0U;
	error = test_disk_table(&disk, &edge, 1U);
	test_check(error == 0, "a partition before the range is written");
	error = test_load(&disk, &table);
	test_check(error == 0, "the table loads");
	error = dp_delete(&table, 1U);
	if (error == 0)
		error = dp_add(&table, 1U, 999U * grid, grid + 1U, KERN_GPT_TYPE_BASIC_DATA, TEST_UUID, "edge");
	if (error == 0)
		error = dp_write(&table, &started);
	test_check(error == 0, "it is one sector into the range");
	dp_free(&table);
	test_fill_plan(&disk, 1000U, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_refused(&disk, &request_disk, &plan, EEXIST, "one sector shared at the start");
	error = test_load(&disk, &table);
	test_check(error == 0, "the table loads");
	error = dp_delete(&table, 1U);
	if (error == 0)
		error = dp_add(&table, 1U, (1000U + TEST_FREE_SIZE_MIB) * grid - 1U, grid, KERN_GPT_TYPE_BASIC_DATA, TEST_UUID, "edge");
	if (error == 0)
		error = dp_write(&table, &started);
	test_check(error == 0, "it begins at the range's last sector");
	dp_free(&table);
	test_refused(&disk, &request_disk, &plan, EEXIST, "one sector shared at the end");
	test_disk_close(&disk);
}

/* Checks the slots the three partitions take. */
static void
test_slots(
	uint32_t sector_bytes)
{
	static const unsigned highest[3] = { 125U, 126U, 127U };
	const unsigned after[3] = { 126U, 127U, 128U };
	const unsigned lowest[3] = { 3U, 4U, 6U };
	const unsigned *slots;
	struct test_part parts[4];
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	unsigned i;
	unsigned j;
	int error;

	/* Slots 1, 2 and 5, and one higher: after the highest when it fits, else the lowest free. */
	for (i = 0; i < 3U; i++) {
		for (j = 0; j < 4U; j++) {
			parts[j].start_mib = 1U + j * 2U;
			parts[j].mib = 1U;
			parts[j].type = KERN_GPT_TYPE_BASIC_DATA;
			parts[j].name = "part";
			parts[j].attributes = 0U;
		}

		/* The slots of the four, the last one the highest. */
		parts[0].slot = 1U;
		parts[1].slot = 2U;
		parts[2].slot = 5U;
		parts[3].slot = highest[i];
		error = test_disk_open(&disk, sector_bytes);
		test_check(error == 0, "an empty disk is made");
		error = test_disk_table(&disk, parts, 4U);
		test_check(error == 0, "the partitions are written");
		test_fill_plan(&disk, 1000U, TEST_FREE_SIZE_MIB, &request_disk, &plan);
		slots = lowest;
		if (highest[i] == 125U)
			slots = after;
		test_written(&disk, &request_disk, &plan, slots, "slots");
		test_disk_close(&disk);
	}
}

/* Checks a worked example: 32 GiB from 1 MiB, of which 512 MiB of ESP and 16 GiB of swap. */
static void
test_example(
	uint32_t sector_bytes)
{
	struct test_part after;
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	struct layout_free layout;
	int error;

	/* A partition after the range, which stays. */
	after.slot = 1U;
	after.start_mib = 32769U;
	after.mib = 100U;
	after.type = KERN_GPT_TYPE_BASIC_DATA;
	after.name = "after";
	after.attributes = 0U;
	error = test_disk_open(&disk, sector_bytes);
	test_check(error == 0, "an empty disk is made");
	error = test_disk_table(&disk, &after, 1U);
	test_check(error == 0, "a partition after the range is written");
	test_fill_plan(&disk, 1U, 32768U, &request_disk, &plan);
	error = test_make(&disk, &request_disk, &plan, &layout);
	test_check(error == 0, "the example is planned");

	/* The sectors worked out by hand, in 512 and in 4096 byte sectors. */
	if (sector_bytes == 512U) {
		test_check(layout.esp.start == 2048U && layout.esp.sectors == 1048576U, "the ESP's sectors");
		test_check(layout.swap.start == 1050624U && layout.swap.sectors == 33554432U, "the swap's sectors");
		test_check(layout.root.start == 34605056U && layout.root.sectors == 32505856U, "the root's sectors");
	} else {
		test_check(layout.esp.start == 256U && layout.esp.sectors == 131072U, "the ESP's sectors");
		test_check(layout.swap.start == 131328U && layout.swap.sectors == 4194304U, "the swap's sectors");
		test_check(layout.root.start == 4325632U && layout.root.sectors == 4063232U, "the root's sectors");
	}
	test_check(layout.esp.disk == 7U && layout.swap.disk == 7U && layout.root.disk == 7U, "the disk of each");
	test_disk_close(&disk);
}

/* Checks that a table other than the planned one fails the check after a write. */
static void
test_check_refusals(
	uint32_t sector_bytes)
{
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	struct layout_free layout;
	struct layout_free other;
	struct dp_table table;
	int started;
	int error;

	/* A written layout on the Windows disk. */
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the Windows disk is made");
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	error = test_load(&disk, &table);
	test_check(error == 0, "the table loads");
	test_layout_uuids(&layout);
	error = layout_free_make(&table, &request_disk, &plan, &layout);
	test_check(error == 0, "the layout is planned");
	error = dp_write(&table, &started);
	test_check(error == 0, "the table is written");
	dp_free(&table);

	/* The check passes on the table and fails on any difference from the plan. */
	error = test_load(&disk, &table);
	test_check(error == 0, "the table loads again");
	test_check(layout_free_check(&table, &layout) == 0, "the written table passes");
	other = layout;
	strcpy(other.root.partuuid, TEST_UUID);
	test_check(layout_free_check(&table, &other) == EIO, "another PARTUUID of a new partition fails");
	other = layout;
	other.swap.sectors -= 1U;
	test_check(layout_free_check(&table, &other) == EIO, "another size of a new partition fails");
	other = layout;
	other.kept[2].attributes ^= 1U;
	test_check(layout_free_check(&table, &other) == EIO, "a changed attribute of a kept entry fails");
	other = layout;
	other.kept[3].name[0] = 'X';
	test_check(layout_free_check(&table, &other) == EIO, "a changed name of a kept entry fails");
	other = layout;
	other.kept_count--;
	test_check(layout_free_check(&table, &other) == EIO, "an entry too many fails");
	error = dp_delete(&table, 5U);
	test_check(error == 0 && layout_free_check(&table, &layout) == EIO, "a kept entry gone fails");
	dp_free(&table);
	test_disk_close(&disk);
}

/*
 * A protective record of the largest size, which some tools write whatever
 * the disk's size is, is edited like any other table, and the edit leaves
 * every byte of the record's sector as it was.  Another wrong size is still
 * not edited.
 */
static void
test_protective_maximum(
	uint32_t sector_bytes)
{
	static uint8_t before[4096];
	static uint8_t after[4096];
	static const uint8_t maximum[4] = { 0xffU, 0xffU, 0xffU, 0xffU };
	static const uint8_t wrong[4] = { 0x00U, 0x10U, 0x00U, 0x00U };
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	struct layout_free layout;
	struct dp_table table;
	int same;
	int started;
	int error;

	/* A Windows disk whose protective record has the largest size. */
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the disk is made");
	if (error != 0)
		return;
	error = test_write_at(&disk.fd, 446U + 12U, maximum, sizeof(maximum));
	test_check(error == 0, "the size is made the largest");
	error = test_read_at(&disk.fd, 0U, before, disk.sector_bytes);
	test_check(error == 0, "the record's sector reads");

	/* The table is loaded without a restriction, and the layout is written. */
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	error = test_load(&disk, &table);
	test_check(error == 0 && table.restrictions == 0U, "the largest size is no restriction");
	if (error != 0) {
		test_disk_close(&disk);
		return;
	}
	test_layout_uuids(&layout);
	error = layout_free_make(&table, &request_disk, &plan, &layout);
	if (error == 0)
		error = dp_write(&table, &started);
	test_check(error == 0, "the table with it is written");
	dp_free(&table);

	/* The record's sector as it was. */
	error = test_read_at(&disk.fd, 0U, after, disk.sector_bytes);
	test_check(error == 0, "the record's sector reads again");
	same = memcmp(before, after, disk.sector_bytes);
	test_check(same == 0, "the protective record keeps every byte");

	/* A size that is neither the disk's nor the largest. */
	error = test_write_at(&disk.fd, 446U + 12U, wrong, sizeof(wrong));
	test_check(error == 0, "the size is made wrong");
	error = test_load(&disk, &table);
	test_check(error == 0 && table.restrictions == DP_UNSUPPORTED, "another size is not edited");
	if (error == 0)
		dp_free(&table);
	test_disk_close(&disk);
}

/* The word the probe gives the disk file's table. */
static const char *
test_word(
	struct test_disk *disk)
{
	struct dp_table table;
	struct dp_io io;
	const char *word;
	int marked;
	int error;

	/* The table, and the marks of one that did not load. */
	test_io(disk, &io);
	error = dp_load(&table, &io);
	marked = 0;
	if (error != 0)
		marked = layout_gpt_marked(&io);
	word = layout_table_format(&table, error, marked);
	if (error == 0)
		dp_free(&table);

	/* Reports the word. */
	return word;
}

/*
 * The words for a blank disk, a good GPT, the GPTs that cannot be read (a
 * boot flag on the protective record, two protective records, no record at
 * all), an MBR, and the ones that are read but not edited (a hybrid record,
 * a broken primary copy).
 */
static void
test_words(
	uint32_t sector_bytes)
{
	static uint8_t zero_sector[4096];
	static uint8_t record[16];
	static uint8_t signature[2] = { 0x55U, 0xaaU };
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	struct dp_table table;
	uint64_t last;
	int error;

	/* A disk of zeros. */
	error = test_disk_open(&disk, sector_bytes);
	test_check(error == 0, "a blank disk is made");
	if (error != 0)
		return;
	test_check(strcmp(test_word(&disk), "none") == 0, "a blank disk has no table");
	test_disk_close(&disk);

	/* The Windows disk. */
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the disk is made");
	if (error != 0)
		return;
	test_check(strcmp(test_word(&disk), "gpt") == 0, "a good GPT");
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);

	/* A boot flag on the protective record. */
	record[0] = 0x80U;
	error = test_write_at(&disk.fd, 446U, record, 1U);
	test_check(error == 0 && strcmp(test_word(&disk), "damaged") == 0, "a flagged protective record is damaged");
	record[0] = 0U;
	error = test_write_at(&disk.fd, 446U, record, 1U);
	test_check(error == 0 && strcmp(test_word(&disk), "gpt") == 0, "the flag taken back");

	/* A second protective record. */
	error = test_read_at(&disk.fd, 446U, record, sizeof(record));
	if (error == 0)
		error = test_write_at(&disk.fd, 446U + 16U, record, sizeof(record));
	test_check(error == 0 && strcmp(test_word(&disk), "damaged") == 0, "two protective records are damaged");

	/* A hybrid record: the second one a partition of another type. */
	record[4] = 0x07U;
	error = test_write_at(&disk.fd, 446U + 16U, record, sizeof(record));
	test_check(error == 0 && strcmp(test_word(&disk), "gpt") == 0, "a hybrid record still reads");
	test_refused(&disk, &request_disk, &plan, EOPNOTSUPP, "a hybrid record is not edited");
	memset(record, 0, sizeof(record));
	error = test_write_at(&disk.fd, 446U + 16U, record, sizeof(record));
	test_check(error == 0, "the second record taken back");

	/* The primary header broken: the backup one is read, and not edited. */
	error = test_write_at(&disk.fd, (uint64_t)sector_bytes + 16U, signature, sizeof(signature));
	test_check(error == 0 && strcmp(test_word(&disk), "gpt") == 0, "a broken primary header still reads");
	error = test_load(&disk, &table);
	test_check(error == 0 && table.restrictions == DP_DEGRADED, "and is degraded");
	if (error == 0)
		dp_free(&table);
	test_refused(&disk, &request_disk, &plan, EOPNOTSUPP, "a degraded table is not edited");

	/* No record: the headers alone show it, then the backup one alone, then neither. */
	error = test_write_at(&disk.fd, 0U, zero_sector, sector_bytes);
	test_check(error == 0 && strcmp(test_word(&disk), "damaged") == 0, "headers without a record are damaged");
	error = test_write_at(&disk.fd, sector_bytes, zero_sector, sector_bytes);
	test_check(error == 0 && strcmp(test_word(&disk), "damaged") == 0, "the backup header alone is damaged");
	last = (disk.sectors - 1U) * sector_bytes;
	error = test_write_at(&disk.fd, last, zero_sector, sector_bytes);
	test_check(error == 0 && strcmp(test_word(&disk), "none") == 0, "no mark is no table");

	/* A primary MBR with one partition. */
	memset(record, 0, sizeof(record));
	record[4] = 0x83U;
	record[9] = 0x08U;
	record[13] = 0x08U;
	error = test_write_at(&disk.fd, 446U, record, sizeof(record));
	if (error == 0)
		error = test_write_at(&disk.fd, 510U, signature, sizeof(signature));
	test_check(error == 0 && strcmp(test_word(&disk), "mbr") == 0, "a primary MBR");
	test_disk_close(&disk);
}

/* Writes to the disk file until the write that is cut, which fails with or without half of it written. */
static int
test_write_cut(
	void *context,
	uint64_t offset,
	const void *data,
	size_t size)
{
	int error;

	/* The write that is cut. */
	test_writes++;
	if (test_writes == test_cut_step) {
		if (test_cut_half) {
			error = test_write_at(context, offset, data, size / 2U);
			test_check(error == 0, "half of the cut write lands");
		}

		/* Reports the failure the device would. */
		return EIO;
	}

	/* Any other one. */
	error = test_write_at(context, offset, data, size);
	if (error != 0)
		return error;

	/* Succeeded: written. */
	return 0;
}

/*
 * Cuts the write of a layout that deletes one partition at one of its four
 * writes (the backup entries, the backup header, the primary entries, the
 * primary header) and checks what the disk then reads as: the word the probe
 * gives, the restrictions of a table that loads, every kept entry's 128
 * bytes in both copies and nothing outside the table changed.
 */
static void
test_cut(
	uint32_t sector_bytes,
	unsigned step,
	int half,
	const char *word,
	unsigned restrictions)
{
	static uint8_t before_primary[16384];
	static uint8_t before_backup[16384];
	static uint8_t after_primary[16384];
	static uint8_t after_backup[16384];
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	struct layout_free layout;
	struct dp_table table;
	uint64_t outside_before;
	unsigned i;
	size_t at;
	int same;
	int differs;
	int started;
	int error;

	/* The Windows disk, with the second data partition to delete. */
	printf("case write %u cut%s (%u byte sectors)\n", step, half ? " in half" : "", sector_bytes);
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the disk is made");
	if (error != 0)
		return;
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_delete(&disk, &plan, &test_windows[3]);
	test_entries(&disk, before_primary, before_backup);
	outside_before = test_digest(&disk, 1);

	/* The write, cut. */
	error = test_load(&disk, &table);
	test_check(error == 0, "the table loads");
	if (error != 0) {
		test_disk_close(&disk);
		return;
	}
	test_layout_uuids(&layout);
	error = layout_free_make(&table, &request_disk, &plan, &layout);
	test_check(error == 0, "the layout is planned");
	table.io.write = test_write_cut;
	test_writes = 0U;
	test_cut_step = step;
	test_cut_half = half;
	error = dp_write(&table, &started);
	test_check(error == EIO && started == 1, "the write fails partway");
	dp_free(&table);

	/* What the disk reads as now. */
	test_check(strcmp(test_word(&disk), word) == 0, word);
	error = test_load(&disk, &table);
	if (strcmp(word, "gpt") == 0) {
		test_check(error == 0 && table.restrictions == restrictions, "the restrictions of the table left");
		if (error == 0)
			dp_free(&table);
	} else {
		test_check(error != 0, "the table does not load");
		if (error == 0)
			dp_free(&table);
	}

	/* Every kept entry's record in both copies, and the data. */
	test_entries(&disk, after_primary, after_backup);
	same = 1;
	for (i = 0; i < layout.kept_count; i++) {
		at = (size_t)(layout.kept[i].slot - 1U) * 128U;
		differs = memcmp(before_primary + at, after_primary + at, 128U);
		if (differs != 0)
			same = 0;
		differs = memcmp(before_backup + at, after_backup + at, 128U);
		if (differs != 0)
			same = 0;
	}
	test_check(same == 1, "the kept entries stay in both copies");
	test_check(test_digest(&disk, 1) == outside_before, "nothing outside the table changed");
	test_disk_close(&disk);
}

/* Cuts the write at each of its places. */
static void
test_cuts(
	uint32_t sector_bytes)
{
	/* Nothing landed: the table as it was. */
	test_cut(sector_bytes, 1U, 0, "gpt", 0U);

	/* Half the backup entries: the primary copy alone reads. */
	test_cut(sector_bytes, 1U, 1, "gpt", DP_DEGRADED);

	/* The backup entries without their header. */
	test_cut(sector_bytes, 2U, 0, "gpt", DP_DEGRADED);

	/* The backup copy new, the primary old: two good copies that disagree. */
	test_cut(sector_bytes, 3U, 0, "damaged", 0U);

	/* Half the primary entries, or all of them without the header: the new backup copy alone reads. */
	test_cut(sector_bytes, 3U, 1, "gpt", DP_DEGRADED);
	test_cut(sector_bytes, 4U, 0, "gpt", DP_DEGRADED);
}

/*
 * A record with no type and other bytes is not written over: the new
 * partitions take other slots, after the entries that stay or, when the
 * table does not go that far, the lowest ones, and the bytes stay.
 */
static void
test_leftover_slot(
	uint32_t sector_bytes,
	int high)
{
	static uint8_t before_primary[16384];
	static uint8_t before_backup[16384];
	struct test_part parts[6];
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	struct dp_table table;
	unsigned slots[3];
	unsigned count;
	int started;
	int error;

	/* The Windows table, with another partition in slot 127 when the case asks. */
	error = test_disk_open(&disk, sector_bytes);
	test_check(error == 0, "the disk is made");
	if (error != 0)
		return;
	memcpy(parts, test_windows, sizeof(test_windows));
	count = sizeof(test_windows) / sizeof(test_windows[0]);
	if (high) {
		parts[count] = test_windows[4];
		parts[count].slot = 127U;
		parts[count].start_mib = 71000U;
		count++;
	}
	error = test_disk_table(&disk, parts, count);
	test_check(error == 0, "the table is made");

	/* A start sector left in slot 6, which has no type. */
	error = test_load(&disk, &table);
	test_check(error == 0, "the table loads");
	if (error != 0) {
		test_disk_close(&disk);
		return;
	}
	table.edited[5U * 128U + 32U] = 1U;
	table.changed = 1;
	error = dp_write(&table, &started);
	test_check(error == 0, "the bytes are left in slot 6");
	dp_free(&table);
	test_entries(&disk, before_primary, before_backup);

	/* The new partitions go after it. */
	slots[0] = 7U;
	slots[1] = 8U;
	slots[2] = 9U;
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	test_written(&disk, &request_disk, &plan, slots, "bytes left in a slot");
	test_entries(&disk, before_backup, before_primary);
	test_check(before_backup[5U * 128U + 32U] == 1U && before_primary[5U * 128U + 32U] == 1U, "the bytes stay in slot 6");
	test_disk_close(&disk);
}

/*
 * A table that changed after it was looked at and before it is written is
 * not written: the codec compares what it read with what is there.
 */
static void
test_changed_after_look(
	uint32_t sector_bytes)
{
	struct test_disk disk;
	struct plan_disk request_disk;
	struct install_plan plan;
	struct layout_free layout;
	struct dp_table table;
	struct dp_table other;
	uint64_t before;
	int started;
	int error;

	/* The disk as it was looked at. */
	error = test_disk_windows(&disk, sector_bytes);
	test_check(error == 0, "the disk is made");
	if (error != 0)
		return;
	test_fill_plan(&disk, TEST_FREE_MIB, TEST_FREE_SIZE_MIB, &request_disk, &plan);
	error = test_load(&disk, &table);
	test_check(error == 0, "the table loads");
	if (error != 0) {
		test_disk_close(&disk);
		return;
	}
	test_layout_uuids(&layout);
	error = layout_free_make(&table, &request_disk, &plan, &layout);
	test_check(error == 0, "the layout is planned");

	/* Another writer renames a partition. */
	error = test_load(&disk, &other);
	test_check(error == 0, "the other writer loads it");
	if (error == 0) {
		error = dp_modify(&other, 3U, KERN_GPT_TYPE_BASIC_DATA, "cccccccc-2222-4333-8444-000000000003", "Renamed", 0U);
		if (error == 0)
			error = dp_write(&other, &started);
		test_check(error == 0, "the other writer writes");
		dp_free(&other);
	}

	/* The first write is refused and writes nothing. */
	before = test_digest(&disk, 0);
	error = dp_write(&table, &started);
	test_check(error == EBUSY && started == 0, "the write is refused before it begins");
	test_check(test_digest(&disk, 0) == before, "no byte is written");
	dp_free(&table);
	test_disk_close(&disk);
}

/* Only the same registration, disk, range and sector size is the partition looked at. */
static void
test_same_partition(void)
{
	struct kern_block_info seen;
	struct kern_block_info opened;

	/* A partition as it was looked at. */
	memset(&seen, 0, sizeof(seen));
	seen.device = 12U;
	seen.parent_device = 7U;
	seen.sector_size = 512U;
	seen.sector_count = 2048U;
	seen.parent_offset = 4096U;

	/* The same, then each field changed. */
	opened = seen;
	test_check(layout_same_partition(&seen, &opened) == 1, "the same partition");
	opened.device = 13U;
	test_check(layout_same_partition(&seen, &opened) == 0, "another registration");
	opened = seen;
	opened.parent_device = 8U;
	test_check(layout_same_partition(&seen, &opened) == 0, "another disk");
	opened = seen;
	opened.parent_offset = 6144U;
	test_check(layout_same_partition(&seen, &opened) == 0, "another first sector");
	opened = seen;
	opened.sector_count = 4096U;
	test_check(layout_same_partition(&seen, &opened) == 0, "another size");
	opened = seen;
	opened.sector_size = 4096U;
	test_check(layout_same_partition(&seen, &opened) == 0, "another sector size");
	opened = seen;
	opened.parent_device = 0U;
	seen.parent_device = 0U;
	test_check(layout_same_partition(&seen, &opened) == 0, "a whole disk");
}

/*
 * A table that changed under a failed run is EIO and partly written, not a
 * disk that was stale before; only an unchanged one is tried again.
 */
static void
test_diskpart_failed(void)
{
	int partly;

	/* Unchanged, with runs left and with none. */
	test_check(layout_diskpart_failed(0, 1, 0, 2U, &partly) == 0 && partly == 0, "an unchanged table is tried again");
	test_check(layout_diskpart_failed(0, 1, 0, 0U, &partly) == EIO && partly == 0, "until no run is left");

	/* Changed: strict or not, whether the disk reads as stale or not. */
	test_check(layout_diskpart_failed(ESTALE, 1, 1, 2U, &partly) == EIO && partly == 1, "a changed table under strict is partly written");
	test_check(layout_diskpart_failed(ESTALE, 0, 1, 2U, &partly) == EIO && partly == 1, "and without strict");
	test_check(layout_diskpart_failed(0, 0, 1, 2U, &partly) == EIO && partly == 1, "and on a disk that reads as before");

	/* Stale by another field, the table unchanged. */
	test_check(layout_diskpart_failed(ESTALE, 1, 0, 2U, &partly) == ESTALE && partly == 0, "an unchanged table on another disk is stale");
	test_check(layout_diskpart_failed(ESTALE, 0, 0, 2U, &partly) == 0 && partly == 0, "which is accepted without strict");

	/* A disk that could not be looked at. */
	test_check(layout_diskpart_failed(ENODEV, 1, 1, 2U, &partly) == ENODEV && partly == 0, "a disk that is gone");
	test_check(layout_diskpart_failed(EBUSY, 0, 0, 2U, &partly) == EBUSY && partly == 0, "a disk in use");
}

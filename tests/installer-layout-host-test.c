/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check for an installation into a free range: the request's grammar
 * and the plan's checks, with 512 and 4096 byte sectors.
 */

#include "userland/desktop/installer/admin/plan.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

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

/* Count of failed checks the run reports. */
static int test_failures;

static void test_check(int condition, const char *what);
static int test_read(const char *layout, struct plan_request *request, size_t *consumed);
static void test_grammar(void);
static void test_grammar_refusals(void);
static void test_prefixes(void);
static void test_plan_fill(uint32_t sector_bytes, struct plan_disk *disk, struct install_plan *plan);
static int test_plan_check(const struct plan_disk *disk, const struct install_plan *plan);
static void test_plan_checks(uint32_t sector_bytes);

int
main(void)
{
	/* Runs the checks of the grammar and of the plan, both sector sizes. */
	test_grammar();
	test_grammar_refusals();
	test_prefixes();
	test_plan_checks(512U);
	test_plan_checks(4096U);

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

	/* The design's example: 200 GiB of free space, one partition deleted. */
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
	test_check(request.install.has_swap_partition == 1, "a swap partition");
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
	plan->has_swap_partition = 1;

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

/* Checks the refusals of rows 1 to 4: the range, the sizes, the deletes. */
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

	/* Row 1: off the grid, into the first or the last MiB, empty. */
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

	/* Row 2: the sizes. */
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

	/* Row 3: the ESP, the swap and 1 MiB have to fit. */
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

	/* Row 4: the deletes. */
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

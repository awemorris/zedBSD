/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the order USB mass storage commands are given to the
 * device (include/drivers/usb/usb-storage-sched.h): a read always goes; a
 * write or a flush waits while a read is pending; it goes at once when no
 * read is pending; it goes when it has waited for the limit or when enough
 * reads have gone past it; a second write waits while one is admitted; and
 * a read counts as pending until its command ends, which the counters are
 * followed through step by step.
 *
 * cc -std=gnu99 -Wall -Wextra -Werror -Iinclude \
 *    tests/usb-storage-sched-host-test.c -o <out> && <out>
 */

#include <stdint.h>
#include <stdio.h>

#include <drivers/usb/usb-storage-sched.h>

static int failures;

/* Records one check and reports it when it fails. */
static void
check(
	const char *name,
	int condition)
{
	if (condition == 0) {
		printf("FAIL: %s\n", name);
		failures++;
	}
}

/* Asks whether a write goes with the queue as the counters say it is. */
static int
write_may_go(
	const struct drv_usb_storage_sched *sched,
	uint64_t waited_ms)
{
	return drv_usb_storage_may_dispatch(0, sched->reads_pending,
					    sched->write_admitted, waited_ms,
					    sched->reads_in_row);
}

/* A read goes whatever the queue looks like. */
static void
test_read_always_goes(void)
{
	check("read, nothing waiting",
	      drv_usb_storage_may_dispatch(1, 0U, 0U, 0U, 0U) != 0);
	check("read, reads pending",
	      drv_usb_storage_may_dispatch(1, 5U, 0U, 0U, 0U) != 0);
	check("read, a write admitted",
	      drv_usb_storage_may_dispatch(1, 5U, 1U, 0U, 31U) != 0);
}

/* A pending read holds a write back. */
static void
test_pending_read_blocks_write(void)
{
	check("write held, one read pending",
	      drv_usb_storage_may_dispatch(0, 1U, 0U, 0U, 0U) == 0);
	check("write held, many reads pending",
	      drv_usb_storage_may_dispatch(0, 100U, 0U, 100U, 10U) == 0);
}

/* With no read pending, a write goes at once. */
static void
test_no_reads_lets_write_go(void)
{
	check("write goes, no reads, no wait",
	      drv_usb_storage_may_dispatch(0, 0U, 0U, 0U, 0U) != 0);
	check("write goes, no reads, some wait",
	      drv_usb_storage_may_dispatch(0, 0U, 0U, 300U, 5U) != 0);
}

/* A write that waited for the limit goes though a read is pending. */
static void
test_wait_limit(void)
{
	check("write held, one ms below the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 0U,
		      DRV_USB_STORAGE_WRITE_WAIT_MS - 1U, 0U) == 0);
	check("write goes, at the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 0U,
		      DRV_USB_STORAGE_WRITE_WAIT_MS, 0U) != 0);
	check("write goes, past the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 0U,
		      DRV_USB_STORAGE_WRITE_WAIT_MS + 1000U, 0U) != 0);
	check("limit is 500 ms", DRV_USB_STORAGE_WRITE_WAIT_MS == 500U);
}

/* A write that watched enough reads go past goes though a read is pending. */
static void
test_reads_in_row_limit(void)
{
	check("write held, one read below the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 0U, 0U,
		      DRV_USB_STORAGE_READS_IN_ROW - 1U) == 0);
	check("write goes, at the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 0U, 0U,
		      DRV_USB_STORAGE_READS_IN_ROW) != 0);
	check("write goes, past the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 0U, 0U,
		      DRV_USB_STORAGE_READS_IN_ROW + 10U) != 0);
	check("limit is 32 reads", DRV_USB_STORAGE_READS_IN_ROW == 32U);
}

/*
 * A flush is told from a read the same way a write is: the driver passes
 * is_read as zero for both, so a flush must be held and released alike.
 */
static void
test_flush_is_like_write(void)
{
	check("flush held, read pending",
	      drv_usb_storage_may_dispatch(0, 2U, 0U, 10U, 3U) == 0);
	check("flush goes, no read pending",
	      drv_usb_storage_may_dispatch(0, 0U, 0U, 0U, 0U) != 0);
	check("flush goes, waited the limit",
	      drv_usb_storage_may_dispatch(0, 2U, 0U,
		      DRV_USB_STORAGE_WRITE_WAIT_MS, 0U) != 0);
	check("flush goes, reads in a row at the limit",
	      drv_usb_storage_may_dispatch(0, 2U, 0U, 0U,
		      DRV_USB_STORAGE_READS_IN_ROW) != 0);
}

/* A second write waits while one is admitted, whatever else is true. */
static void
test_one_write_at_a_time(void)
{
	check("second write held, no reads",
	      drv_usb_storage_may_dispatch(0, 0U, 1U, 0U, 0U) == 0);
	check("second write held, waited past the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 1U,
		      DRV_USB_STORAGE_WRITE_WAIT_MS + 1000U, 0U) == 0);
	check("second write held, reads in a row past the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 1U, 0U,
		      DRV_USB_STORAGE_READS_IN_ROW + 10U) == 0);
	check("second flush held, no reads",
	      drv_usb_storage_may_dispatch(0, 0U, 1U, 0U, 0U) == 0);
}

/* Follows the counters of a write let through, and of a second one. */
static void
test_admitted_write_lifetime(void)
{
	struct drv_usb_storage_sched sched = {0U, 0U, 0U, 0U};

	/* The first write goes at once and becomes the admitted one. */
	drv_usb_storage_sched_write_wait(&sched);
	check("first write goes", write_may_go(&sched, 0U) != 0);
	drv_usb_storage_sched_write_admit(&sched);
	check("a write is admitted", sched.write_admitted == 1U);
	check("none waits after admission", sched.writes_waiting == 0U);

	/* A second write waits while the first runs. */
	drv_usb_storage_sched_write_wait(&sched);
	check("second write waits for the first",
	      write_may_go(&sched, 0U) == 0);

	/* It may go once the first has ended. */
	drv_usb_storage_sched_write_finish(&sched);
	check("second write goes when the first ended",
	      write_may_go(&sched, 0U) != 0);
	drv_usb_storage_sched_write_admit(&sched);
	check("the second is admitted now", sched.write_admitted == 1U);
}

/*
 * A read stays pending from its arrival to the end of its command, so a
 * write that looks while the read runs, or between a read that ended and
 * one that was already queued, is held.
 */
static void
test_read_pending_until_it_ends(void)
{
	struct drv_usb_storage_sched sched = {0U, 0U, 0U, 0U};

	drv_usb_storage_sched_write_wait(&sched);

	/* Two reads arrive back to back and the first gets the device. */
	drv_usb_storage_sched_read_arrive(&sched);
	drv_usb_storage_sched_read_arrive(&sched);
	drv_usb_storage_sched_read_granted(&sched);
	check("write held while a read runs", write_may_go(&sched, 0U) == 0);

	/* The first ends; the second is still queued. */
	drv_usb_storage_sched_read_finish(&sched);
	check("write held between two back-to-back reads",
	      write_may_go(&sched, 0U) == 0);

	/* The second runs and ends; nothing is pending. */
	drv_usb_storage_sched_read_granted(&sched);
	check("write held while the second read runs",
	      write_may_go(&sched, 0U) == 0);
	drv_usb_storage_sched_read_finish(&sched);
	check("write goes when no read is pending",
	      write_may_go(&sched, 0U) != 0);
}

/* The reads that went past a waiting write are counted until it goes. */
static void
test_reads_in_row_counting(void)
{
	struct drv_usb_storage_sched sched = {0U, 0U, 0U, 0U};
	unsigned index;

	/* A read with no write waiting is not counted. */
	drv_usb_storage_sched_read_arrive(&sched);
	drv_usb_storage_sched_read_granted(&sched);
	drv_usb_storage_sched_read_finish(&sched);
	check("read with no write waiting is not counted",
	      sched.reads_in_row == 0U);

	/* With a write waiting, the reads pile up to the limit and it goes. */
	drv_usb_storage_sched_write_wait(&sched);
	for (index = 0U; index < DRV_USB_STORAGE_READS_IN_ROW; index++) {
		drv_usb_storage_sched_read_arrive(&sched);
		check("write held before the limit of reads",
		      write_may_go(&sched, 0U) == 0);
		drv_usb_storage_sched_read_granted(&sched);
		drv_usb_storage_sched_read_finish(&sched);
	}
	drv_usb_storage_sched_read_arrive(&sched);
	check("write goes after the limit of reads",
	      write_may_go(&sched, 0U) != 0);
	drv_usb_storage_sched_write_admit(&sched);
	check("the count starts again", sched.reads_in_row == 0U);
}

int
main(void)
{
	test_read_always_goes();
	test_pending_read_blocks_write();
	test_no_reads_lets_write_go();
	test_wait_limit();
	test_reads_in_row_limit();
	test_flush_is_like_write();
	test_one_write_at_a_time();
	test_admitted_write_lifetime();
	test_read_pending_until_it_ends();
	test_reads_in_row_counting();

	if (failures != 0) {
		printf("usb-storage-sched-host-test: %d failures\n", failures);
		return 1;
	}
	printf("usb-storage-sched-host-test: all tests passed\n");
	return 0;
}

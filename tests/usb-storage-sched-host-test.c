/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the order USB mass storage commands are given to the
 * device (include/drivers/usb/usb-storage-sched.h): a read always goes; a
 * write or a flush waits while a read waits; it goes at once when no read
 * waits; it goes when it has waited for the limit or when enough reads
 * have gone past it.  The limits are tried one below, at and above.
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

/* A read goes whatever the queue looks like. */
static void
test_read_always_goes(void)
{
	check("read, nothing waiting",
	      drv_usb_storage_may_dispatch(1, 0U, 0U, 0U) != 0);
	check("read, reads waiting",
	      drv_usb_storage_may_dispatch(1, 5U, 0U, 0U) != 0);
	check("read, reads waiting, fresh write limits",
	      drv_usb_storage_may_dispatch(1, 5U, 0U, 31U) != 0);
}

/* A waiting read holds a write back. */
static void
test_waiting_read_blocks_write(void)
{
	check("write held, one read waiting",
	      drv_usb_storage_may_dispatch(0, 1U, 0U, 0U) == 0);
	check("write held, many reads waiting",
	      drv_usb_storage_may_dispatch(0, 100U, 100U, 10U) == 0);
}

/* With no read waiting, a write goes at once. */
static void
test_no_reads_lets_write_go(void)
{
	check("write goes, no reads, no wait",
	      drv_usb_storage_may_dispatch(0, 0U, 0U, 0U) != 0);
	check("write goes, no reads, some wait",
	      drv_usb_storage_may_dispatch(0, 0U, 300U, 5U) != 0);
}

/* A write that waited for the limit goes though a read waits. */
static void
test_wait_limit(void)
{
	check("write held, one ms below the limit",
	      drv_usb_storage_may_dispatch(0, 1U,
		      DRV_USB_STORAGE_WRITE_WAIT_MS - 1U, 0U) == 0);
	check("write goes, at the limit",
	      drv_usb_storage_may_dispatch(0, 1U,
		      DRV_USB_STORAGE_WRITE_WAIT_MS, 0U) != 0);
	check("write goes, past the limit",
	      drv_usb_storage_may_dispatch(0, 1U,
		      DRV_USB_STORAGE_WRITE_WAIT_MS + 1000U, 0U) != 0);
	check("limit is 500 ms", DRV_USB_STORAGE_WRITE_WAIT_MS == 500U);
}

/* A write that watched enough reads go past goes though a read waits. */
static void
test_reads_in_row_limit(void)
{
	check("write held, one read below the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 0U,
		      DRV_USB_STORAGE_READS_IN_ROW - 1U) == 0);
	check("write goes, at the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 0U,
		      DRV_USB_STORAGE_READS_IN_ROW) != 0);
	check("write goes, past the limit",
	      drv_usb_storage_may_dispatch(0, 1U, 0U,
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
	check("flush held, read waiting",
	      drv_usb_storage_may_dispatch(0, 2U, 10U, 3U) == 0);
	check("flush goes, no read waiting",
	      drv_usb_storage_may_dispatch(0, 0U, 0U, 0U) != 0);
	check("flush goes, waited the limit",
	      drv_usb_storage_may_dispatch(0, 2U,
		      DRV_USB_STORAGE_WRITE_WAIT_MS, 0U) != 0);
	check("flush goes, reads in a row at the limit",
	      drv_usb_storage_may_dispatch(0, 2U, 0U,
		      DRV_USB_STORAGE_READS_IN_ROW) != 0);
}

int
main(void)
{
	test_read_always_goes();
	test_waiting_read_blocks_write();
	test_no_reads_lets_write_go();
	test_wait_limit();
	test_reads_in_row_limit();
	test_flush_is_like_write();

	if (failures != 0) {
		printf("usb-storage-sched-host-test: %d failures\n", failures);
		return 1;
	}
	printf("usb-storage-sched-host-test: all tests passed\n");
	return 0;
}

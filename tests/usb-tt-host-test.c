/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the transaction translator buffer clearing decisions on the host.
 *
 * The expected values below are worked out by hand from USB 2.0 Table 11-16
 * and Table 11-17: the endpoint number is bits 3..0 of wValue, the device
 * address bits 10..4, the endpoint type bits 12..11 (control 0, bulk 2) and
 * the direction bit 15 (IN set); wIndex is the translator number.  They are
 * not taken from the output of the functions.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Iinclude tests/usb-tt-host-test.c -o build/tmp/usb-tt-host-test
 *   build/tmp/usb-tt-host-test
 *
 * The last line is "usb-tt-host-test: PASS".
 */

#include <drivers/pci/pci-xhci-control.h>
#include <drivers/usb/usb-tt.h>

#include <stdio.h>

/* The checks run and failed. */
static unsigned checks;
static unsigned failures;

/* Records one check of the table below. */
static void
check(
	const char *name,
	unsigned long got,
	unsigned long want)
{
	checks++;
	if (got == want)
		return;

	failures++;
	printf("FAIL %s: got %lu want %lu\n", name, got, want);
}

/*
 * T1: the wValue.
 *
 * (5, 0x81, bulk): endpoint 1, address 5 -> 0x50, bulk 2 << 11 = 0x1000,
 * IN -> 0x8000; the sum is 0x9051.
 * (127, 0x02, bulk): 2 + 0x7f0 + 0x1000 = 0x17f2.
 * (3, 0x80, control): endpoint 0, 0x30, control 0, IN 0x8000 = 0x8030.
 * (3, 0x00, control): 0x0030.
 * An address above 127 keeps only its low seven bits: (0x85, 0x01, bulk)
 * is endpoint 1, address 5, bulk = 0x1051.
 */
static void
test_clear_value(void)
{
	check("value bulk in", drv_usb_tt_clear_value(5, 0x81, 0), 0x9051);
	check("value bulk out max address",
	      drv_usb_tt_clear_value(127, 0x02, 0), 0x17f2);
	check("value control in", drv_usb_tt_clear_value(3, 0x80, 1), 0x8030);
	check("value control out", drv_usb_tt_clear_value(3, 0x00, 1), 0x0030);
	check("value address masked", drv_usb_tt_clear_value(0x85, 0x01, 0),
	      0x1051);
}

/* T2: the wIndex is the port for a multiple-TT hub and 1 for a single TT. */
static void
test_clear_index(void)
{
	check("index single", drv_usb_tt_clear_index(0, 4), 1);
	check("index multi", drv_usb_tt_clear_index(1, 4), 4);
	check("index multi port 1", drv_usb_tt_clear_index(1, 1), 1);
}

/*
 * T3: the clear is wanted only for a slow device behind a translator whose
 * bulk or control endpoint the host controller stopped on a transfer error.
 */
static void
test_clear_wanted(void)
{
	check("wanted error", drv_usb_tt_clear_wanted(1, 1, 1,
	      DRV_USB_HALT_ERROR), 1);
	check("not wanted stall", drv_usb_tt_clear_wanted(1, 1, 1,
	      DRV_USB_HALT_STALL), 0);
	check("not wanted none", drv_usb_tt_clear_wanted(1, 1, 1,
	      DRV_USB_HALT_NONE), 0);
	check("not wanted interrupt", drv_usb_tt_clear_wanted(1, 1, 0,
	      DRV_USB_HALT_ERROR), 0);
	check("not wanted high speed", drv_usb_tt_clear_wanted(0, 1, 1,
	      DRV_USB_HALT_ERROR), 0);
	check("not wanted no tt", drv_usb_tt_clear_wanted(1, 0, 1,
	      DRV_USB_HALT_ERROR), 0);
}

/*
 * T4: the nearest high-speed ancestor, counted from the parent.
 * [HS] -> 0; [FS, HS] -> 1; [HS, HS] -> 0 (the nearest); [] and [FS] and
 * [FS, FS] -> none.
 */
static void
test_locate(void)
{
	unsigned hs[] = {1};
	unsigned fs_hs[] = {0, 1};
	unsigned hs_hs[] = {1, 1};
	unsigned fs[] = {0};
	unsigned fs_fs[] = {0, 0};
	unsigned fs_fs_hs[] = {0, 0, 1};
	unsigned index;

	index = 99;
	check("locate hs found", drv_usb_tt_locate(hs, 1, &index), 1);
	check("locate hs index", index, 0);

	index = 99;
	check("locate fs hs found", drv_usb_tt_locate(fs_hs, 2, &index), 1);
	check("locate fs hs index", index, 1);

	index = 99;
	check("locate hs hs found", drv_usb_tt_locate(hs_hs, 2, &index), 1);
	check("locate hs hs index", index, 0);

	index = 99;
	check("locate fs fs hs found",
	      drv_usb_tt_locate(fs_fs_hs, 3, &index), 1);
	check("locate fs fs hs index", index, 2);

	index = 99;
	check("locate empty", drv_usb_tt_locate(hs, 0, &index), 0);
	check("locate empty keeps index", index, 99);
	check("locate fs", drv_usb_tt_locate(fs, 1, &index), 0);
	check("locate fs fs", drv_usb_tt_locate(fs_fs, 2, &index), 0);
	check("locate none keeps index", index, 99);
}

/* T5: a STALL beats an error, an error beats nothing. */
static void
test_latch_for(void)
{
	check("latch stall", drv_usb_halt_latch_for(1, 0), DRV_USB_HALT_STALL);
	check("latch stall and halted", drv_usb_halt_latch_for(1, 1),
	      DRV_USB_HALT_STALL);
	check("latch error", drv_usb_halt_latch_for(0, 1), DRV_USB_HALT_ERROR);
	check("latch none", drv_usb_halt_latch_for(0, 0), DRV_USB_HALT_NONE);
	check("latch stall value", DRV_USB_HALT_STALL, 1);
	check("latch error value", DRV_USB_HALT_ERROR, 2);
}

/* T6: the request numbers (USB 2.0 Table 11-16). */
static void
test_constants(void)
{
	check("request type", DRV_USB_HUB_REQUEST_TYPE_PORT, 0x23);
	check("request", DRV_USB_HUB_CLEAR_TT_BUFFER, 8);
}

/*
 * T7: the address in a slot context's last word.
 *
 * The slot state is bits 31..27 (xHCI 1.2 Table 6-8: 0 disabled or enabled,
 * 1 default, 2 addressed, 3 configured, 4 and up reserved) and the address is
 * the low byte.  Word 3 of a configured slot at address 0x2a is
 * 3 << 27 | 0x2a = 0x1800002a.
 */
static void
test_slot_address(void)
{
	unsigned address;

	address = 0;
	check("slot configured", (unsigned long)drv_xhci_slot_usb_address(
	      0x1800002aU, &address), 1);
	check("slot configured address", address, 0x2a);

	address = 0;
	check("slot default", (unsigned long)drv_xhci_slot_usb_address(
	      0x0800007fU, &address), 1);
	check("slot default address", address, 0x7f);

	address = 0;
	check("slot addressed", (unsigned long)drv_xhci_slot_usb_address(
	      0x10000005U, &address), 1);
	check("slot addressed address", address, 5);

	/* Only the low byte is the address; the upper bits are the state. */
	address = 0;
	check("slot ignores middle bits", (unsigned long)
	      drv_xhci_slot_usb_address(0x1aa5a52aU, &address), 1);
	check("slot ignores middle bits address", address, 0x2a);

	address = 99;
	check("slot disabled", (unsigned long)drv_xhci_slot_usb_address(
	      0x0000002aU, &address), 0);
	check("slot disabled keeps address", address, 99);
	check("slot reserved state", (unsigned long)drv_xhci_slot_usb_address(
	      0x2000002aU, &address), 0);
	check("slot reserved state keeps address", address, 99);
}

int
main(void)
{
	test_clear_value();
	test_clear_index();
	test_clear_wanted();
	test_locate();
	test_latch_for();
	test_constants();
	test_slot_address();

	printf("usb-tt-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("usb-tt-host-test: FAIL\n");
		return 1;
	}

	printf("usb-tt-host-test: PASS\n");

	return 0;
}

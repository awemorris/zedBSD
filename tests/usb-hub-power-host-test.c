/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the hub port power supervision decisions on the host.
 *
 * The expected values below are worked out by hand from USB 2.0 Table 11-21:
 * wPortStatus bit 3 is the over-current bit and bit 8 the power bit (bit 9 is
 * the low speed bit of a USB 2.0 hub).  They are not taken from the output of
 * the function.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Iinclude tests/usb-hub-power-host-test.c -o build/tmp/usb-hub-power-host-test
 *   build/tmp/usb-hub-power-host-test
 *
 * The last line is "usb-hub-power-host-test: PASS".
 */

#include <drivers/usb/usb-hub-power.h>

#include <stdio.h>
#include <string.h>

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
 * T1: a port with power needs nothing and its state does not change.
 * 0x0103 is power (0x0100), enabled (0x0002) and connected (0x0001).
 */
static void
test_powered(void)
{
	struct usb_hub_port_power port;

	memset(&port, 0, sizeof(port));
	check("powered none", usb_hub_power_step(&port, 0x0103U),
	      USB_HUB_POWER_NONE);
	check("powered tries", port.tries, 0);
	check("powered held", port.held, 0);
	check("powered told", port.over_current_told, 0);
	check("powered given up", port.given_up, 0);
}

/*
 * T2: over-current without power (0x00080008: the change bit 19 and the
 * status bit 3) is reported once and then left alone.
 */
static void
test_over_current(void)
{
	struct usb_hub_port_power port;

	memset(&port, 0, sizeof(port));
	check("over-current first", usb_hub_power_step(&port, 0x00080008U),
	      USB_HUB_POWER_OVER_CURRENT);
	check("over-current second", usb_hub_power_step(&port, 0x00000008U),
	      USB_HUB_POWER_NONE);
	check("over-current third", usb_hub_power_step(&port, 0x00000008U),
	      USB_HUB_POWER_NONE);
	check("over-current no tries", port.tries, 0);
}

/*
 * T3: a port without power and without over-current is turned on five
 * times, given up on the sixth look, and then left alone.
 */
static void
test_give_up(void)
{
	struct usb_hub_port_power port;
	unsigned look;

	memset(&port, 0, sizeof(port));
	for (look = 1; look <= 5; look++) {
		check("no power on", usb_hub_power_step(&port, 0x0000U),
		      USB_HUB_POWER_ON);
		check("no power tries", port.tries, look);
	}
	check("no power give up", usb_hub_power_step(&port, 0x0000U),
	      USB_HUB_POWER_GIVE_UP);
	check("no power seventh", usb_hub_power_step(&port, 0x0000U),
	      USB_HUB_POWER_NONE);
	check("no power eighth", usb_hub_power_step(&port, 0x0000U),
	      USB_HUB_POWER_NONE);
}

/*
 * T4: the tries are forgotten only after the power was seen on five times
 * in a row; four looks leave them, the fifth clears them, and the next loss
 * is try 1 again.
 */
static void
test_held(void)
{
	struct usb_hub_port_power port;
	unsigned look;

	memset(&port, 0, sizeof(port));
	check("held on", usb_hub_power_step(&port, 0x0000U), USB_HUB_POWER_ON);
	for (look = 1; look <= 4; look++)
		check("held none", usb_hub_power_step(&port, 0x0100U),
		      USB_HUB_POWER_NONE);
	check("held kept tries", port.tries, 1);
	check("held count four", port.held, 4);
	check("held fifth", usb_hub_power_step(&port, 0x0100U),
	      USB_HUB_POWER_NONE);
	check("held cleared tries", port.tries, 0);
	check("held cleared count", port.held, 0);
	check("held next loss", usb_hub_power_step(&port, 0x0000U),
	      USB_HUB_POWER_ON);
	check("held next tries", port.tries, 1);
}

/* A look without power between lookings with power restarts the count. */
static void
test_held_broken(void)
{
	struct usb_hub_port_power port;
	unsigned look;

	memset(&port, 0, sizeof(port));
	check("broken on", usb_hub_power_step(&port, 0x0000U),
	      USB_HUB_POWER_ON);
	for (look = 1; look <= 4; look++)
		(void)usb_hub_power_step(&port, 0x0100U);
	check("broken loss", usb_hub_power_step(&port, 0x0000U),
	      USB_HUB_POWER_ON);
	check("broken tries", port.tries, 2);
	check("broken held", port.held, 0);
	for (look = 1; look <= 4; look++)
		(void)usb_hub_power_step(&port, 0x0100U);
	check("broken still tries", port.tries, 2);
}

/*
 * T5: over-current, then power, then over-current again is reported again.
 */
static void
test_over_current_again(void)
{
	struct usb_hub_port_power port;

	memset(&port, 0, sizeof(port));
	check("again first", usb_hub_power_step(&port, 0x0008U),
	      USB_HUB_POWER_OVER_CURRENT);
	check("again power", usb_hub_power_step(&port, 0x0103U),
	      USB_HUB_POWER_NONE);
	check("again second", usb_hub_power_step(&port, 0x0008U),
	      USB_HUB_POWER_OVER_CURRENT);
}

/*
 * T6: 0x0201 is a connected low speed device whose port has no power: bit 9
 * is the low speed bit, so the port is still without power.
 */
static void
test_low_speed_bit(void)
{
	struct usb_hub_port_power port;

	memset(&port, 0, sizeof(port));
	check("low speed", usb_hub_power_step(&port, 0x0201U),
	      USB_HUB_POWER_ON);
}

/* T7: a give-up ends when the power comes back, so a later loss starts again. */
static void
test_given_up_recovers(void)
{
	struct usb_hub_port_power port;
	unsigned look;

	memset(&port, 0, sizeof(port));
	for (look = 0; look < 6; look++)
		(void)usb_hub_power_step(&port, 0x0000U);
	check("recover given up", port.given_up, 1);
	check("recover power", usb_hub_power_step(&port, 0x0100U),
	      USB_HUB_POWER_NONE);
	check("recover cleared", port.given_up, 0);
}

int
main(void)
{
	test_powered();
	test_over_current();
	test_give_up();
	test_held();
	test_held_broken();
	test_over_current_again();
	test_low_speed_bit();
	test_given_up_recovers();

	printf("%u checks, %u failed\n", checks, failures);
	printf("usb-hub-power-host-test: %s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

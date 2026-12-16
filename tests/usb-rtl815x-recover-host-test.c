/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the decision of the RTL815x worker after a failed try to start the
 * device again on the host.
 *
 * A device that is quarantined or gone (ENODEV) ends the tries at once; any
 * other failure is tried again, five seconds apart, until the sixth try,
 * which asks the USB core to attach the device again.  When the core cannot
 * (ENOTSUP behind a hub, EBUSY once it left the device out of use) the tries
 * go on, a minute apart.  The expected values are written from those rules,
 * not taken from the output of the function.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Iinclude tests/usb-rtl815x-recover-host-test.c \
 *      -o build/tmp/usb-rtl815x-recover-host-test
 *   build/tmp/usb-rtl815x-recover-host-test
 *
 * The last line is "usb-rtl815x-recover-host-test: PASS".
 */

#include <drivers/usb/usb-rtl815x.h>

#include <errno.h>
#include <limits.h>
#include <stdio.h>

#define RETRY DRV_USB_RTL815X_RECOVER_RETRY
#define STOP_GONE DRV_USB_RTL815X_RECOVER_STOP_GONE
#define RELINK DRV_USB_RTL815X_RECOVER_RELINK

static unsigned checks;
static unsigned failures;

/* Records one check. */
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

/* T1: the limit is six tries. */
static void
test_limit(void)
{
	check("limit value", DRV_USB_RTL815X_RECOVER_MAX_TRIES, 6);
}

/* T2: a device that is gone ends the tries at any count. */
static void
test_gone(void)
{
	unsigned tries;

	for (tries = 1; tries <= 10; tries++)
		check("gone", drv_usb_rtl815x_recover_decide(ENODEV, tries), STOP_GONE);
	check("gone first", drv_usb_rtl815x_recover_decide(ENODEV, 1), STOP_GONE);
	check("gone max", drv_usb_rtl815x_recover_decide(ENODEV, UINT_MAX), STOP_GONE);
}

/* T3: another failure is tried again up to the fifth try, and the sixth asks for a relink. */
static void
test_retry_and_relink(void)
{
	const int errors[] = {EIO, ETIMEDOUT, EBUSY, ENOMEM, EPIPE};
	unsigned index;
	unsigned tries;

	for (index = 0; index < sizeof(errors) / sizeof(errors[0]); index++) {
		for (tries = 1; tries <= 5; tries++)
			check("retry", drv_usb_rtl815x_recover_decide(errors[index], tries), RETRY);
		check("relink 6", drv_usb_rtl815x_recover_decide(errors[index], 6), RELINK);
		check("relink 7", drv_usb_rtl815x_recover_decide(errors[index], 7), RELINK);
		check("relink max", drv_usb_rtl815x_recover_decide(errors[index], UINT_MAX), RELINK);
	}
}

/* T4: the first try that fails with EIO is tried again. */
static void
test_first_eio(void)
{
	check("first eio", drv_usb_rtl815x_recover_decide(EIO, 1), RETRY);
	check("zero tries", drv_usb_rtl815x_recover_decide(EIO, 0), RETRY);
}

/* T5: the result of the request to the core: only zero ends the recovery as asked; ENODEV ends it as gone. */
static void
test_relink_result(void)
{
	const int refused[] = {ENOTSUP, EBUSY, EINVAL, EIO};
	unsigned index;

	check("relink asked", drv_usb_rtl815x_relink_decide(0), DRV_USB_RTL815X_RELINK_ASKED);
	check("relink gone", drv_usb_rtl815x_relink_decide(ENODEV), DRV_USB_RTL815X_RELINK_GONE);
	for (index = 0; index < sizeof(refused) / sizeof(refused[0]); index++)
		check("relink refused", drv_usb_rtl815x_relink_decide(refused[index]), DRV_USB_RTL815X_RELINK_REFUSED);
	check("relink negative", drv_usb_rtl815x_relink_decide(-1), DRV_USB_RTL815X_RELINK_REFUSED);
	check("relink negative enodev", drv_usb_rtl815x_relink_decide(-ENODEV), DRV_USB_RTL815X_RELINK_REFUSED);
}

/* T6: five seconds apart while the tries last, a minute apart after. */
static void
test_interval(void)
{
	unsigned tries;

	check("interval fast value", DRV_USB_RTL815X_RECOVER_MS, 5000);
	check("interval slow value", DRV_USB_RTL815X_RECOVER_SLOW_MS, 60000);
	check("interval zero", drv_usb_rtl815x_recover_interval_ms(0), 5000);
	for (tries = 1; tries < DRV_USB_RTL815X_RECOVER_MAX_TRIES; tries++)
		check("interval fast", drv_usb_rtl815x_recover_interval_ms(tries), 5000);
	check("interval at the limit", drv_usb_rtl815x_recover_interval_ms(DRV_USB_RTL815X_RECOVER_MAX_TRIES), 60000);
	check("interval after", drv_usb_rtl815x_recover_interval_ms(DRV_USB_RTL815X_RECOVER_MAX_TRIES + 1), 60000);
	check("interval max", drv_usb_rtl815x_recover_interval_ms(UINT_MAX), 60000);
}

int
main(void)
{
	test_limit();
	test_gone();
	test_retry_and_relink();
	test_first_eio();
	test_relink_result();
	test_interval();

	printf("usb-rtl815x-recover-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0) {
		printf("usb-rtl815x-recover-host-test: FAIL\n");
		return 1;
	}
	printf("usb-rtl815x-recover-host-test: PASS\n");
	return 0;
}

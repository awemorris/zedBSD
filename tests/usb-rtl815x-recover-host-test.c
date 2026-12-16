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
 * which asks the USB core to attach the device again.  The expected values
 * are written from those rules, not taken from the output of the function.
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

int
main(void)
{
	test_limit();
	test_gone();
	test_retry_and_relink();
	test_first_eio();

	printf("usb-rtl815x-recover-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0) {
		printf("usb-rtl815x-recover-host-test: FAIL\n");
		return 1;
	}
	printf("usb-rtl815x-recover-host-test: PASS\n");
	return 0;
}

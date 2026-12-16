/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the xHCI sleep decisions on the host.
 *
 * A sleep waits for the control transfers and the bulk sends to finish; a
 * bulk receive and any interrupt transfer stay.  While the sleep waits, a
 * submission of a transfer it waits for rings its doorbell, so that a TD
 * queued after the gates closed finishes; any other submission, and every
 * one after the wait decided or once the controller is halted, is left
 * for the wake.  The first of the counts that is not zero is what the log
 * says kept the sleep waiting.  The expected values below are written from
 * those rules, not taken from the output of the functions.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Iinclude tests/xhci-suspend-host-test.c -o build/tmp/xhci-suspend-host-test
 *   build/tmp/xhci-suspend-host-test
 *
 * The last line is "xhci-suspend-host-test: PASS".
 */

#include <drivers/pci/pci-xhci-suspend.h>

#include <limits.h>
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

/* Records a string check. */
static void
check_string(
	const char *name,
	const char *got,
	const char *want)
{
	checks++;
	if (strcmp(got, want) == 0)
		return;

	failures++;
	printf("FAIL %s: got \"%s\" want \"%s\"\n", name, got, want);
}

/* T1: which transfers the sleep waits for. */
static void
test_waits_for(void)
{
	/* Arguments: interrupt, bulk, input. */
	check("bulk out", drv_xhci_suspend_waits_for(0, 1, 0), 1);
	check("bulk in", drv_xhci_suspend_waits_for(0, 1, 1), 0);
	check("interrupt in", drv_xhci_suspend_waits_for(1, 0, 1), 0);
	check("interrupt out", drv_xhci_suspend_waits_for(1, 0, 0), 0);
	check("control out", drv_xhci_suspend_waits_for(0, 0, 0), 1);
	check("control in", drv_xhci_suspend_waits_for(0, 0, 1), 1);
	check("isochronous out", drv_xhci_suspend_waits_for(0, 0, 0), 1);
	check("isochronous in", drv_xhci_suspend_waits_for(0, 0, 1), 1);
}

/* T2: every one of the sixteen inputs of the doorbell decision. */
static void
test_submit_rings(void)
{
	unsigned gated;
	unsigned halted;
	unsigned idle_wait;
	unsigned waited_for;
	unsigned want;
	char name[64];

	for (gated = 0; gated < 2; gated++) {
		for (halted = 0; halted < 2; halted++) {
			for (idle_wait = 0; idle_wait < 2; idle_wait++) {
				for (waited_for = 0; waited_for < 2;
				     waited_for++) {
					/* Rings outside a sleep, and a waited for transfer in the wait of a gated one. */
					want = 0;
					if (!gated && !halted)
						want = 1;
					if (gated && !halted && idle_wait &&
					    waited_for)
						want = 1;

					snprintf(name, sizeof(name),
						 "rings g%u h%u w%u f%u", gated,
						 halted, idle_wait, waited_for);
					check(name,
					      drv_xhci_submit_rings(gated,
								    halted,
								    idle_wait,
								    waited_for),
					      want);
				}
			}
		}
	}

	/* The explicit cases the rules name. */
	check("rings outside a sleep", drv_xhci_submit_rings(0, 0, 0, 0), 1);
	check("rings a send in the wait", drv_xhci_submit_rings(1, 0, 1, 1), 1);
	check("not a receive in the wait", drv_xhci_submit_rings(1, 0, 1, 0), 0);
	check("not a send after the wait", drv_xhci_submit_rings(1, 0, 0, 1), 0);
	check("not a send when halted", drv_xhci_submit_rings(0, 1, 1, 1), 0);
}

/* T3: what kept the sleep waiting. */
static void
test_idle_busy(void)
{
	struct drv_xhci_idle_counts counts;

	memset(&counts, 0, sizeof(counts));
	check("nothing", drv_xhci_idle_busy(&counts), DRV_XHCI_IDLE_BUSY_NONE);

	/* Each count alone. */
	memset(&counts, 0, sizeof(counts));
	counts.transfer = 1;
	check("transfer", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_TRANSFER);
	memset(&counts, 0, sizeof(counts));
	counts.operations = 1;
	check("operations", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_OPERATION);
	memset(&counts, 0, sizeof(counts));
	counts.commands = 1;
	check("commands", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_COMMAND);
	memset(&counts, 0, sizeof(counts));
	counts.recoveries = 1;
	check("recoveries", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_RECOVERY);
	memset(&counts, 0, sizeof(counts));
	counts.completions = 1;
	check("completions", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_COMPLETION);
	memset(&counts, 0, sizeof(counts));
	counts.isoch = 1;
	check("isoch", drv_xhci_idle_busy(&counts), DRV_XHCI_IDLE_BUSY_ISOCH);

	/* The earlier one of two wins. */
	memset(&counts, 0, sizeof(counts));
	counts.transfer = 1;
	counts.operations = 1;
	check("transfer over operations", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_TRANSFER);
	memset(&counts, 0, sizeof(counts));
	counts.operations = 1;
	counts.commands = 1;
	check("operations over commands", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_OPERATION);
	memset(&counts, 0, sizeof(counts));
	counts.commands = 1;
	counts.recoveries = 1;
	check("commands over recoveries", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_COMMAND);
	memset(&counts, 0, sizeof(counts));
	counts.recoveries = 1;
	counts.completions = 1;
	check("recoveries over completions", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_RECOVERY);
	memset(&counts, 0, sizeof(counts));
	counts.completions = 1;
	counts.isoch = 1;
	check("completions over isoch", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_COMPLETION);

	/* A large count is not zero. */
	memset(&counts, 0, sizeof(counts));
	counts.isoch = UINT_MAX;
	check("large isoch", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_ISOCH);
	memset(&counts, 0, sizeof(counts));
	counts.transfer = UINT_MAX;
	check("large transfer", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_TRANSFER);
	memset(&counts, 0, sizeof(counts));
	counts.operations = UINT_MAX;
	counts.commands = UINT_MAX;
	counts.recoveries = UINT_MAX;
	counts.completions = UINT_MAX;
	check("large operations", drv_xhci_idle_busy(&counts),
	      DRV_XHCI_IDLE_BUSY_OPERATION);
}

/* T4: the names in the log. */
static void
test_names(void)
{
	check_string("name none",
		     drv_xhci_idle_busy_name(DRV_XHCI_IDLE_BUSY_NONE),
		     "nothing");
	check_string("name transfer",
		     drv_xhci_idle_busy_name(DRV_XHCI_IDLE_BUSY_TRANSFER),
		     "a transfer");
	check_string("name operation",
		     drv_xhci_idle_busy_name(DRV_XHCI_IDLE_BUSY_OPERATION),
		     "an operation");
	check_string("name command",
		     drv_xhci_idle_busy_name(DRV_XHCI_IDLE_BUSY_COMMAND),
		     "a command");
	check_string("name recovery",
		     drv_xhci_idle_busy_name(DRV_XHCI_IDLE_BUSY_RECOVERY),
		     "an endpoint recovery");
	check_string("name completion",
		     drv_xhci_idle_busy_name(DRV_XHCI_IDLE_BUSY_COMPLETION),
		     "a completion dispatch");
	check_string("name isoch",
		     drv_xhci_idle_busy_name(DRV_XHCI_IDLE_BUSY_ISOCH),
		     "the isochronous work");
	check_string("name out of range",
		     drv_xhci_idle_busy_name((enum drv_xhci_idle_busy)99),
		     "unknown");
}

/*
 * Models one bulk endpoint ring: a TD queued after the gates closed
 * finishes at the next look when its doorbell was rung and never when it
 * was not.  Returns how many of the looks of the wait found it still
 * running.
 */
static unsigned
model_wait(
	unsigned idle_wait,
	unsigned waited_for)
{
	unsigned looks_busy;
	unsigned rung;
	unsigned active;
	unsigned look;

	/* The gates are closed and the TD is queued behind a stopped ring. */
	active = 1;
	rung = (unsigned)drv_xhci_submit_rings(1, 0, idle_wait, waited_for);

	/* The wait looks 100 times. */
	looks_busy = 0;
	for (look = 0; look < 100; look++) {
		if (rung)
			active = 0;
		if (active)
			looks_busy++;
	}

	return looks_busy;
}

/* T5: the stuck ring of the failure. */
static void
test_model(void)
{
	unsigned want_waited;
	unsigned want_other;

	/* A send queued in the wait is rung and the wait finds nothing. */
	want_waited = 0;
	check("send queued in the wait finishes",
	      model_wait(1, drv_xhci_suspend_waits_for(0, 1, 0)), want_waited);

	/* One queued after the wait decided is not rung: it stays for the wake. */
	want_other = 100;
	check("send queued after the wait stays",
	      model_wait(0, drv_xhci_suspend_waits_for(0, 1, 0)), want_other);

	/* A receive is not rung, and the sleep does not wait for it either. */
	check("receive is not waited for",
	      drv_xhci_suspend_waits_for(0, 1, 1), 0);
	check("receive queued in the wait is not rung",
	      model_wait(1, drv_xhci_suspend_waits_for(0, 1, 1)), want_other);
}

int
main(void)
{
	test_waits_for();
	test_submit_rings();
	test_idle_busy();
	test_names();
	test_model();

	printf("xhci-suspend-host-test: %u checks, %u failed\n", checks,
	       failures);
	if (failures != 0) {
		printf("xhci-suspend-host-test: FAIL\n");
		return 1;
	}
	printf("xhci-suspend-host-test: PASS\n");

	return 0;
}

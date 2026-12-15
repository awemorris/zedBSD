/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the xHCI recovery decisions of a halted bulk or interrupt endpoint
 * on the host.
 *
 * A Transaction Error is run again with Reset Endpoint and TSP up to three
 * times in a row; the fourth, and every Babble, Split, Stall, stream, TT and
 * quirk case, halts the endpoint for the class driver.  A transfer that
 * succeeded starts the count again.  The expected values below are written
 * from those rules and from the register layout of the xHCI specification,
 * not taken from the output of the functions.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *      -Iinclude tests/xhci-retry-host-test.c -o build/tmp/xhci-retry-host-test
 *   build/tmp/xhci-retry-host-test
 *
 * The last line is "xhci-retry-host-test: PASS".
 */

#include <drivers/pci/pci-xhci-retry.h>

#include <limits.h>
#include <stdio.h>

/* The completion codes the rules name. */
#define SUCCESS 1U
#define DATA_BUFFER 2U
#define BABBLE 3U
#define TRANSACTION 4U
#define STALL 6U
#define SHORT_PACKET 13U
#define SPLIT 36U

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

/* Builds the input of a plain bulk endpoint on a retry-capable controller. */
static struct drv_xhci_error_input
bulk(
	unsigned code,
	unsigned errors)
{
	struct drv_xhci_error_input input;

	input.code = code;
	input.state = DRV_XHCI_ENDPOINT_RUNNING;
	input.bulk_or_interrupt = 1;
	input.streams = 0;
	input.tt = 0;
	input.no_soft_retry = 0;
	input.worker_ready = 1;
	input.stopping = 0;
	input.errors = errors;

	return input;
}

/* T1: the action table. */
static void
test_error_action(void)
{
	struct drv_xhci_error_input input;
	unsigned errors;

	/* Transaction Error: soft retry for 0, 1 and 2 in a row, halt at 3. */
	for (errors = 0; errors < 3; errors++) {
		input = bulk(TRANSACTION, errors);
		check("transaction soft", drv_xhci_error_action(&input),
		      DRV_XHCI_ERROR_SOFT_RETRY);
	}
	input = bulk(TRANSACTION, 3);
	check("transaction 3 in a row", drv_xhci_error_action(&input),
	      DRV_XHCI_ERROR_HALT);
	input = bulk(TRANSACTION, 100);
	check("transaction 100 in a row", drv_xhci_error_action(&input),
	      DRV_XHCI_ERROR_HALT);

	/* Each reason that forbids the soft retry halts. */
	input = bulk(TRANSACTION, 0);
	input.streams = 1;
	check("streams", drv_xhci_error_action(&input), DRV_XHCI_ERROR_HALT);
	input = bulk(TRANSACTION, 0);
	input.tt = 1;
	check("tt", drv_xhci_error_action(&input), DRV_XHCI_ERROR_HALT);
	input = bulk(TRANSACTION, 0);
	input.no_soft_retry = 1;
	check("quirk", drv_xhci_error_action(&input), DRV_XHCI_ERROR_HALT);
	input = bulk(TRANSACTION, 0);
	input.worker_ready = 0;
	check("no worker", drv_xhci_error_action(&input), DRV_XHCI_ERROR_HALT);
	input = bulk(TRANSACTION, 0);
	input.stopping = 1;
	check("stopping", drv_xhci_error_action(&input), DRV_XHCI_ERROR_HALT);

	/* The other halting codes are never retried. */
	input = bulk(BABBLE, 0);
	check("babble", drv_xhci_error_action(&input), DRV_XHCI_ERROR_HALT);
	input = bulk(STALL, 0);
	check("stall", drv_xhci_error_action(&input), DRV_XHCI_ERROR_HALT);
	input = bulk(SPLIT, 0);
	check("split", drv_xhci_error_action(&input), DRV_XHCI_ERROR_HALT);

	/* A transfer that succeeded needs nothing. */
	input = bulk(SUCCESS, 0);
	check("success", drv_xhci_error_action(&input), DRV_XHCI_ERROR_NONE);
	input = bulk(SHORT_PACKET, 0);
	check("short packet", drv_xhci_error_action(&input),
	      DRV_XHCI_ERROR_NONE);

	/* An error that leaves the endpoint Running is not recovered. */
	input = bulk(DATA_BUFFER, 0);
	check("data buffer running", drv_xhci_error_action(&input),
	      DRV_XHCI_ERROR_NONE);

	/* The same error with the endpoint Halted is a halt. */
	input = bulk(DATA_BUFFER, 0);
	input.state = DRV_XHCI_ENDPOINT_HALTED;
	check("data buffer halted", drv_xhci_error_action(&input),
	      DRV_XHCI_ERROR_HALT);

	/* A control or isochronous endpoint is left alone. */
	input = bulk(TRANSACTION, 0);
	input.bulk_or_interrupt = 0;
	check("not bulk", drv_xhci_error_action(&input), DRV_XHCI_ERROR_NONE);
}

/* T2: the count of errors in a row. */
static void
test_errors_next(void)
{
	check("next 0 to 1",
	      drv_xhci_errors_next(0, TRANSACTION, DRV_XHCI_ERROR_SOFT_RETRY),
	      1);
	check("next 1 to 2",
	      drv_xhci_errors_next(1, TRANSACTION, DRV_XHCI_ERROR_SOFT_RETRY),
	      2);
	check("next 2 to 3",
	      drv_xhci_errors_next(2, TRANSACTION, DRV_XHCI_ERROR_SOFT_RETRY),
	      3);
	check("next halt resets",
	      drv_xhci_errors_next(3, TRANSACTION, DRV_XHCI_ERROR_HALT), 0);
	check("next success resets",
	      drv_xhci_errors_next(2, SUCCESS, DRV_XHCI_ERROR_NONE), 0);
	check("next short packet resets",
	      drv_xhci_errors_next(2, SHORT_PACKET, DRV_XHCI_ERROR_NONE), 0);
	check("next running error keeps",
	      drv_xhci_errors_next(2, DATA_BUFFER, DRV_XHCI_ERROR_NONE), 2);
	check("next saturates",
	      drv_xhci_errors_next(UINT_MAX, TRANSACTION,
				   DRV_XHCI_ERROR_SOFT_RETRY),
	      UINT_MAX);
}

/* Runs one event through the action and the count, as the driver does. */
static enum drv_xhci_error_action
step(
	unsigned code,
	unsigned *errors)
{
	struct drv_xhci_error_input input;
	enum drv_xhci_error_action action;

	input = bulk(code, *errors);
	action = drv_xhci_error_action(&input);
	*errors = drv_xhci_errors_next(*errors, code, action);

	return action;
}

/* T3: a series of events. */
static void
test_sequence(void)
{
	unsigned errors;

	/* Four errors in a row: three retries and then a halt. */
	errors = 0;
	check("seq a1", step(TRANSACTION, &errors), DRV_XHCI_ERROR_SOFT_RETRY);
	check("seq a2", step(TRANSACTION, &errors), DRV_XHCI_ERROR_SOFT_RETRY);
	check("seq a3", step(TRANSACTION, &errors), DRV_XHCI_ERROR_SOFT_RETRY);
	check("seq a4", step(TRANSACTION, &errors), DRV_XHCI_ERROR_HALT);
	check("seq a count", errors, 0);

	/* A success between the errors starts the count again. */
	errors = 0;
	check("seq b1", step(TRANSACTION, &errors), DRV_XHCI_ERROR_SOFT_RETRY);
	check("seq b2", step(SUCCESS, &errors), DRV_XHCI_ERROR_NONE);
	check("seq b3", step(TRANSACTION, &errors), DRV_XHCI_ERROR_SOFT_RETRY);
	check("seq b4", step(TRANSACTION, &errors), DRV_XHCI_ERROR_SOFT_RETRY);
	check("seq b5", step(TRANSACTION, &errors), DRV_XHCI_ERROR_SOFT_RETRY);
	check("seq b count", errors, 3);
}

/* Builds a PORTSC value: connected, enabled, the link state and extra bits. */
static uint32_t
portsc(
	unsigned link,
	uint32_t extra)
{
	uint32_t value;

	value = DRV_XHCI_RETRY_PORTSC_CCS | DRV_XHCI_RETRY_PORTSC_PED;
	value |= (uint32_t)link << DRV_XHCI_RETRY_PORTSC_PLS_SHIFT;
	value |= extra;

	return value;
}

/* T4: the port check. */
static void
test_retry_port(void)
{
	unsigned link;

	/* The controller is gone. */
	check("port all ones", drv_xhci_retry_port(0xffffffffU, 0),
	      DRV_XHCI_RETRY_PORT_GONE);

	/* A forced connection change. */
	check("port forced", drv_xhci_retry_port(portsc(DRV_XHCI_LINK_U0, 0), 1),
	      DRV_XHCI_RETRY_PORT_GONE);

	/* No device connected. */
	check("port not connected",
	      drv_xhci_retry_port(DRV_XHCI_RETRY_PORTSC_PED, 0),
	      DRV_XHCI_RETRY_PORT_GONE);

	/* A connection change not yet seen. */
	check("port csc",
	      drv_xhci_retry_port(portsc(DRV_XHCI_LINK_U0,
					 DRV_XHCI_RETRY_PORTSC_CSC), 0),
	      DRV_XHCI_RETRY_PORT_GONE);

	/* A port that is not enabled. */
	check("port not enabled",
	      drv_xhci_retry_port(DRV_XHCI_RETRY_PORTSC_CCS, 0),
	      DRV_XHCI_RETRY_PORT_GONE);

	/* The link states that carry the TD. */
	check("port u0", drv_xhci_retry_port(portsc(DRV_XHCI_LINK_U0, 0), 0),
	      DRV_XHCI_RETRY_PORT_OK);
	check("port u1", drv_xhci_retry_port(portsc(DRV_XHCI_LINK_U1, 0), 0),
	      DRV_XHCI_RETRY_PORT_OK);
	check("port u2", drv_xhci_retry_port(portsc(DRV_XHCI_LINK_U2, 0), 0),
	      DRV_XHCI_RETRY_PORT_OK);
	check("port recovery",
	      drv_xhci_retry_port(portsc(DRV_XHCI_LINK_RECOVERY, 0), 0),
	      DRV_XHCI_RETRY_PORT_OK);

	/* The link states that do not. */
	check("port u3", drv_xhci_retry_port(portsc(DRV_XHCI_LINK_U3, 0), 0),
	      DRV_XHCI_RETRY_PORT_BROKEN);
	check("port inactive",
	      drv_xhci_retry_port(portsc(DRV_XHCI_LINK_INACTIVE, 0), 0),
	      DRV_XHCI_RETRY_PORT_BROKEN);
	check("port compliance",
	      drv_xhci_retry_port(portsc(DRV_XHCI_LINK_COMPLIANCE, 0), 0),
	      DRV_XHCI_RETRY_PORT_BROKEN);
	check("port rxdetect",
	      drv_xhci_retry_port(portsc(DRV_XHCI_LINK_RXDETECT, 0), 0),
	      DRV_XHCI_RETRY_PORT_BROKEN);
	check("port polling",
	      drv_xhci_retry_port(portsc(DRV_XHCI_LINK_POLLING, 0), 0),
	      DRV_XHCI_RETRY_PORT_BROKEN);
	check("port disabled",
	      drv_xhci_retry_port(portsc(DRV_XHCI_LINK_DISABLED, 0), 0),
	      DRV_XHCI_RETRY_PORT_BROKEN);

	/* The link state values are the specification's. */
	link = DRV_XHCI_LINK_RESUME;
	check("link resume value", link, 15);
	check("link inactive value", DRV_XHCI_LINK_INACTIVE, 6);
	check("link recovery value", DRV_XHCI_LINK_RECOVERY, 8);
}

/* T5: the quirk table. */
static void
test_no_soft_retry(void)
{
	check("quirk 1b6f:7023", drv_xhci_no_soft_retry(0x1b6f, 0x7023), 1);
	check("quirk 1b6f:7052", drv_xhci_no_soft_retry(0x1b6f, 0x7052), 1);
	check("quirk 1022:43b9", drv_xhci_no_soft_retry(0x1022, 0x43b9), 1);
	check("quirk 1022:43bb", drv_xhci_no_soft_retry(0x1022, 0x43bb), 1);
	check("no quirk 8086:461e", drv_xhci_no_soft_retry(0x8086, 0x461e), 0);
	check("no quirk 8086:7ae0", drv_xhci_no_soft_retry(0x8086, 0x7ae0), 0);
	check("no quirk 1b6f:7024", drv_xhci_no_soft_retry(0x1b6f, 0x7024), 0);
	check("no quirk 1022:43ba", drv_xhci_no_soft_retry(0x1022, 0x43ba), 0);
}

/* T6: the Reset Endpoint control word. */
static void
test_reset_control(void)
{
	/* Type 14 in bits 10-15, DCI in 16-20, slot in 24-31, TSP bit 9. */
	check("reset tsp", drv_xhci_reset_endpoint_control(5, 3, 1),
	      0x05033A00UL);
	check("reset plain", drv_xhci_reset_endpoint_control(5, 3, 0),
	      0x05033800UL);
	check("tsp bit", DRV_XHCI_TRB_TSP, 0x200UL);
}

/* T7: every combination of the submit refusal. */
static void
test_submit_refusal(void)
{
	static const enum drv_xhci_endpoint_state states[] = {
		DRV_XHCI_ENDPOINT_DISABLED,
		DRV_XHCI_ENDPOINT_RUNNING,
		DRV_XHCI_ENDPOINT_HALTED,
		DRV_XHCI_ENDPOINT_STOPPED,
		DRV_XHCI_ENDPOINT_ERROR
	};
	unsigned halt;
	unsigned retry;
	unsigned index;
	enum drv_xhci_submit_refusal want;

	/* Walks every halt, retry and state. */
	for (halt = 0; halt < 2; halt++) {
		for (retry = 0; retry < 2; retry++) {
			for (index = 0; index < 5; index++) {
				if (halt)
					want = DRV_XHCI_SUBMIT_HALTED;
				else if (retry)
					want = DRV_XHCI_SUBMIT_BUSY;
				else if (states[index] != DRV_XHCI_ENDPOINT_RUNNING)
					want = DRV_XHCI_SUBMIT_NOT_RUNNING;
				else
					want = DRV_XHCI_SUBMIT_GO;
				check("submit refusal",
				      drv_xhci_submit_refusal(halt, retry,
							      states[index]),
				      want);
			}
		}
	}
}

/* T8: the eight combinations of the retry gate. */
static void
test_retry_may_run(void)
{
	check("gate 000", drv_xhci_retry_may_run(0, 0, 0), 1);
	check("gate 001", drv_xhci_retry_may_run(0, 0, 1), 1);
	check("gate 010", drv_xhci_retry_may_run(0, 1, 0), 0);
	check("gate 011", drv_xhci_retry_may_run(0, 1, 1), 0);
	check("gate 100", drv_xhci_retry_may_run(1, 0, 0), 0);
	check("gate 101", drv_xhci_retry_may_run(1, 0, 1), 1);
	check("gate 110", drv_xhci_retry_may_run(1, 1, 0), 0);
	check("gate 111", drv_xhci_retry_may_run(1, 1, 1), 1);
}

/* T9: the limit. */
static void
test_limit(void)
{
	check("retry max", DRV_XHCI_SOFT_RETRY_MAX, 3);
}

int
main(void)
{
	test_error_action();
	test_errors_next();
	test_sequence();
	test_retry_port();
	test_no_soft_retry();
	test_reset_control();
	test_submit_refusal();
	test_retry_may_run();
	test_limit();

	printf("xhci-retry-host-test: %u checks, %u failed\n", checks,
	       failures);
	if (failures != 0) {
		printf("xhci-retry-host-test: FAIL\n");
		return 1;
	}

	printf("xhci-retry-host-test: PASS\n");

	return 0;
}

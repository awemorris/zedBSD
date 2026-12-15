/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PCI xHCI recovery decisions for a bulk or interrupt endpoint that a USB
 * Transaction Error halted
 *
 * The controller halts a bulk or interrupt endpoint when a transfer ends in
 * Babble Detected, USB Transaction Error, Stall or Split Transaction Error
 * (xHCI 1.2 section 4.10.2).  A Transaction Error is usually a short bus
 * disturbance, so the controller driver first runs the same TD again: Reset
 * Endpoint with Transfer State Preserve set keeps the transfer ring and the
 * data toggle, and the host's sequence stays equal to the device's (xHCI 1.2
 * section 4.6.8).  When the retries are used up, or the error is of a kind
 * that retrying cannot cure, the endpoint stays halted and the USB core is
 * told, so the class driver clears it with the host and the device reset as
 * a pair.  These helpers hold no lock and touch no hardware; the controller
 * driver calls them under its own lock.
 */

#ifndef KERN_DRIVERS_PCI_XHCI_RETRY_H
#define KERN_DRIVERS_PCI_XHCI_RETRY_H

#include <stdint.h>

#include <drivers/pci/pci-xhci-queue.h>

/*
 * How many Transaction Errors in a row one endpoint may have run again.
 * Each run again is already three bus attempts by the controller (the error
 * count of the endpoint context), so the class driver sees an error only
 * after up to twelve failed attempts on the bus.
 */
#define DRV_XHCI_SOFT_RETRY_MAX 3U

/*
 * The Transfer State Preserve bit of a Reset Endpoint command TRB (xHCI 1.2
 * section 6.4.3.7): the endpoint keeps its dequeue pointer and its data
 * toggle, and runs the same TD again.
 */
#define DRV_XHCI_TRB_TSP 0x00000200U

/*
 * The port link states of the PORTSC register (xHCI 1.2 Table 5-27), the
 * values of its Port Link State field.
 */
#define DRV_XHCI_LINK_U0 0
#define DRV_XHCI_LINK_U1 1
#define DRV_XHCI_LINK_U2 2
#define DRV_XHCI_LINK_U3 3
#define DRV_XHCI_LINK_DISABLED 4
#define DRV_XHCI_LINK_RXDETECT 5
#define DRV_XHCI_LINK_INACTIVE 6
#define DRV_XHCI_LINK_POLLING 7
#define DRV_XHCI_LINK_RECOVERY 8
#define DRV_XHCI_LINK_HOT_RESET 9
#define DRV_XHCI_LINK_COMPLIANCE 10
#define DRV_XHCI_LINK_TEST 11
#define DRV_XHCI_LINK_RESUME 15

/*
 * The bits of PORTSC the retry decision reads (xHCI 1.2 section 5.4.8): the
 * connection, the enable, the Port Link State field and the connect status
 * change.
 */
#define DRV_XHCI_RETRY_PORTSC_CCS 0x00000001U
#define DRV_XHCI_RETRY_PORTSC_PED 0x00000002U
#define DRV_XHCI_RETRY_PORTSC_PLS_SHIFT 5
#define DRV_XHCI_RETRY_PORTSC_PLS_MASK 0x000001e0U
#define DRV_XHCI_RETRY_PORTSC_CSC 0x00020000U

/* What the controller driver does with a transfer that ended in error. */
enum drv_xhci_error_action {
	/* Nothing special: the transfer ends as it always did. */
	DRV_XHCI_ERROR_NONE = 0,

	/* The endpoint is reset with TSP set and the same TD runs again. */
	DRV_XHCI_ERROR_SOFT_RETRY,

	/* The endpoint stays halted and the USB core latches the halt. */
	DRV_XHCI_ERROR_HALT
};

/*
 * What is known about one finished transfer.  Every flag is 0 or 1.
 */
struct drv_xhci_error_input {
	/* The completion code of the Transfer Event. */
	unsigned code;

	/* The Endpoint State of the output context. */
	enum drv_xhci_endpoint_state state;

	/* The endpoint is neither the default control endpoint nor isochronous. */
	unsigned bulk_or_interrupt;

	/* The endpoint has streams. */
	unsigned streams;

	/* The device sits below a transaction translator. */
	unsigned tt;

	/* The controller is one whose quirk forbids the soft retry. */
	unsigned no_soft_retry;

	/* The thread that runs the retries exists. */
	unsigned worker_ready;

	/* The device or the controller is being stopped. */
	unsigned stopping;

	/* The Transaction Errors in a row before this event. */
	unsigned errors;
};

/* What the retry decision finds on the port a device hangs from. */
enum drv_xhci_retry_port {
	/* The link is up: a retry may be issued. */
	DRV_XHCI_RETRY_PORT_OK = 0,

	/* The device is gone or going: the request stays for the core to cancel. */
	DRV_XHCI_RETRY_PORT_GONE,

	/* The link is down but the device is still there: end the request now. */
	DRV_XHCI_RETRY_PORT_BROKEN
};

/* Why a submit to a bulk or interrupt endpoint is not taken. */
enum drv_xhci_submit_refusal {
	/* The submit may go on. */
	DRV_XHCI_SUBMIT_GO = 0,

	/* The endpoint is halted and the core has not yet latched it. */
	DRV_XHCI_SUBMIT_HALTED,

	/* A retry of the endpoint's TD is waiting to run. */
	DRV_XHCI_SUBMIT_BUSY,

	/* The endpoint is not Running for another reason. */
	DRV_XHCI_SUBMIT_NOT_RUNNING
};

/*
 * Decides what a transfer that ended with this completion code is followed
 * by.
 *
 * The result is NONE for an endpoint that is not bulk or interrupt, for a
 * transfer that succeeded (codes 1 and 13) and for an error that leaves the
 * endpoint Running: only a halted endpoint needs recovery, and resetting a
 * running one would restart only one side of the data toggle.  A Transaction
 * Error (code 4) is retried while the retries in a row are fewer than
 * DRV_XHCI_SOFT_RETRY_MAX and nothing forbids it: streams, a transaction
 * translator, a quirk controller, a missing worker and a stopping device or
 * controller each forbid it.  Every other halting error is HALT.
 */
static inline enum drv_xhci_error_action
drv_xhci_error_action(
	const struct drv_xhci_error_input *input)
{
	int halts;

	/* Only bulk and interrupt endpoints are recovered here. */
	if (!input->bulk_or_interrupt)
		return DRV_XHCI_ERROR_NONE;

	/* A transfer that succeeded needs no recovery. */
	if (input->code == 1U)
		return DRV_XHCI_ERROR_NONE;
	if (input->code == 13U)
		return DRV_XHCI_ERROR_NONE;

	/* Asks whether this error stopped the endpoint. */
	halts = drv_xhci_queue_completion_halts(input->code, input->state);

	/* An error that leaves the endpoint Running is not recovered here. */
	if (!halts)
		return DRV_XHCI_ERROR_NONE;

	/* Only a Transaction Error is retried. */
	if (input->code != DRV_XHCI_COMPLETION_TRANSACTION)
		return DRV_XHCI_ERROR_HALT;

	/* A stream endpoint is recovered by the class driver. */
	if (input->streams)
		return DRV_XHCI_ERROR_HALT;

	/* A transaction translator may hold the data, which a retry cannot clear. */
	if (input->tt)
		return DRV_XHCI_ERROR_HALT;

	/* A controller whose retry is known to fail does not try. */
	if (input->no_soft_retry)
		return DRV_XHCI_ERROR_HALT;

	/* Without the thread that issues the command there is no retry. */
	if (!input->worker_ready)
		return DRV_XHCI_ERROR_HALT;

	/* A device or controller being stopped is not retried. */
	if (input->stopping)
		return DRV_XHCI_ERROR_HALT;

	/* The retries in a row are used up. */
	if (input->errors >= DRV_XHCI_SOFT_RETRY_MAX)
		return DRV_XHCI_ERROR_HALT;

	/* Succeeded: the same TD runs again. */
	return DRV_XHCI_ERROR_SOFT_RETRY;
}

/*
 * Returns the Transaction Errors in a row after a transfer ended.
 *
 * A retry counts one more (and stays at the largest value), a transfer that
 * succeeded and a halt count none, and any other ending leaves the count as
 * it was.
 */
static inline unsigned
drv_xhci_errors_next(
	unsigned errors,
	unsigned code,
	enum drv_xhci_error_action action)
{
	/* A retry is one more error in a row, up to the largest count. */
	if (action == DRV_XHCI_ERROR_SOFT_RETRY) {
		if (errors == (unsigned)-1)
			return errors;

		/* Counts the retry. */
		return errors + 1U;
	}

	/* A halt ends the series: the class driver takes over. */
	if (action == DRV_XHCI_ERROR_HALT)
		return 0;

	/* A transfer that succeeded breaks the series. */
	if (code == 1U)
		return 0;
	if (code == 13U)
		return 0;

	/* Any other ending leaves the series as it was. */
	return errors;
}

/*
 * Judges the port a device hangs from before a retry is issued.
 *
 * GONE: the register reads all ones (the controller is gone), the port's
 * connection was forced to change by a sleep, the device is not connected,
 * the connection has a change not yet seen by the USB core, or the port is
 * not enabled.  The core takes the device away, and its cancel ends the
 * request.  OK: the link is in U0, U1, U2 or Recovery.  BROKEN: any other
 * link state; nothing but the class driver can make progress, so the
 * request ends at once.
 */
static inline enum drv_xhci_retry_port
drv_xhci_retry_port(
	uint32_t portsc,
	unsigned forced)
{
	unsigned link;

	/* A register that reads all ones belongs to a controller that is gone. */
	if (portsc == 0xffffffffU)
		return DRV_XHCI_RETRY_PORT_GONE;

	/* A connection the sleep forced to change is not trusted. */
	if (forced)
		return DRV_XHCI_RETRY_PORT_GONE;

	/* A port with no device connected has nothing to retry. */
	if ((portsc & DRV_XHCI_RETRY_PORTSC_CCS) == 0)
		return DRV_XHCI_RETRY_PORT_GONE;

	/* A connection change the core has not handled means a new device. */
	if ((portsc & DRV_XHCI_RETRY_PORTSC_CSC) != 0)
		return DRV_XHCI_RETRY_PORT_GONE;

	/* A port that is not enabled cannot carry the retry. */
	if ((portsc & DRV_XHCI_RETRY_PORTSC_PED) == 0)
		return DRV_XHCI_RETRY_PORT_GONE;

	/* Reads the Port Link State field. */
	link = (portsc & DRV_XHCI_RETRY_PORTSC_PLS_MASK) >>
	    DRV_XHCI_RETRY_PORTSC_PLS_SHIFT;

	/* Choose by the link state. */
	switch (link) {
	case DRV_XHCI_LINK_U0:
	case DRV_XHCI_LINK_U1:
	case DRV_XHCI_LINK_U2:
	case DRV_XHCI_LINK_RECOVERY:
		/* The link can carry the TD. */
		return DRV_XHCI_RETRY_PORT_OK;
	default:
		/* Inactive, Compliance, U3, RxDetect and the like. */
		return DRV_XHCI_RETRY_PORT_BROKEN;
	}
}

/*
 * Tells whether a controller is one whose soft retry is known to fail.
 *
 * The listed PCI ids are two Etron controllers (1b6f:7023, 1b6f:7052) and
 * two AMD chipset controllers (1022:43b9, 1022:43bb), the ones whose
 * Reset Endpoint with TSP set is not relied on.
 */
static inline int
drv_xhci_no_soft_retry(
	uint16_t vendor,
	uint16_t device)
{
	/* Etron. */
	if (vendor == 0x1b6fU && device == 0x7023U)
		return 1;
	if (vendor == 0x1b6fU && device == 0x7052U)
		return 1;

	/* AMD. */
	if (vendor == 0x1022U && device == 0x43b9U)
		return 1;
	if (vendor == 0x1022U && device == 0x43bbU)
		return 1;

	/* Any other controller retries. */
	return 0;
}

/*
 * Builds the control word of a Reset Endpoint command TRB (xHCI 1.2
 * section 6.4.3.7): command type 14, the endpoint's device context index,
 * the slot, and, when preserve is non-zero, the Transfer State Preserve bit.
 */
static inline uint32_t
drv_xhci_reset_endpoint_control(
	unsigned slot,
	unsigned dci,
	unsigned preserve)
{
	uint32_t control;

	/* The command type, the endpoint and the slot. */
	control = (uint32_t)14U << 10;
	control |= (uint32_t)dci << 16;
	control |= (uint32_t)slot << 24;

	/* TSP keeps the transfer state. */
	if (preserve)
		control |= DRV_XHCI_TRB_TSP;

	/* The control word. */
	return control;
}

/*
 * Decides whether a new transfer may be put on a bulk or interrupt
 * endpoint.
 *
 * An endpoint whose halt is still being published to the USB core is
 * HALTED, so the class driver sees EPIPE; one with a retry waiting is BUSY;
 * one that is not Running for any other reason is NOT_RUNNING.
 */
static inline enum drv_xhci_submit_refusal
drv_xhci_submit_refusal(
	unsigned halt_publishing,
	unsigned retry_pending,
	enum drv_xhci_endpoint_state state)
{
	/* A halt not yet published is refused as a halt. */
	if (halt_publishing)
		return DRV_XHCI_SUBMIT_HALTED;

	/* A retry that has not run yet owns the ring. */
	if (retry_pending)
		return DRV_XHCI_SUBMIT_BUSY;

	/* An endpoint that is not Running takes no transfer. */
	if (state != DRV_XHCI_ENDPOINT_RUNNING)
		return DRV_XHCI_SUBMIT_NOT_RUNNING;

	/* Succeeded: the endpoint takes the transfer. */
	return DRV_XHCI_SUBMIT_GO;
}

/*
 * Tells whether the retry thread may run the retries now.
 *
 * Outside a sleep it may.  While the sleep is gating the controller it may
 * only while the sleep waits for the endpoints to go idle, so that the
 * retried TD can finish.  Once the controller is halted it does nothing.
 */
static inline int
drv_xhci_retry_may_run(
	unsigned gated,
	unsigned halted,
	unsigned idle_wait)
{
	/* No sleep is in progress. */
	if (!gated && !halted)
		return 1;

	/* The sleep waits for the transfers to finish, retries included. */
	if (gated && idle_wait)
		return 1;

	/* The controller is gated or halted. */
	return 0;
}

#endif /* KERN_DRIVERS_PCI_XHCI_RETRY_H */

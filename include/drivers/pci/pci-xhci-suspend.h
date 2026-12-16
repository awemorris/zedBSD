/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PCI xHCI decisions of a system sleep that waits for the transfers
 * running
 *
 * A sleep closes the gates of the controller, then waits until the
 * transfers that send or control have finished, because a stopped transfer
 * of that kind would be sent again after the wake.  A transfer a class
 * driver submits after the gates closed puts its TRBs on the ring; unless
 * the doorbell is rung, the controller does not take them, and the wait
 * would see a transfer that cannot finish.  So while the sleep waits, the
 * submissions of the transfers the sleep waits for ring the doorbell; the
 * others, and the ones after the wait decided, are left to the wake, which
 * rings every endpoint.  These helpers hold no lock and touch no hardware;
 * the controller driver calls them under its own lock.
 */

#ifndef KERN_DRIVERS_PCI_XHCI_SUSPEND_H
#define KERN_DRIVERS_PCI_XHCI_SUSPEND_H

/*
 * What kept the sleep from going on, in the order the controller driver
 * reports it: the first one of the list that is not zero.
 */
enum drv_xhci_idle_busy {
	DRV_XHCI_IDLE_BUSY_NONE = 0,
	DRV_XHCI_IDLE_BUSY_TRANSFER,
	DRV_XHCI_IDLE_BUSY_OPERATION,
	DRV_XHCI_IDLE_BUSY_COMMAND,
	DRV_XHCI_IDLE_BUSY_RECOVERY,
	DRV_XHCI_IDLE_BUSY_COMPLETION,
	DRV_XHCI_IDLE_BUSY_ISOCH
};

/* The counts of what runs, as the controller driver reads them under its lock. */
struct drv_xhci_idle_counts {
	unsigned transfer;
	unsigned operations;
	unsigned commands;
	unsigned recoveries;
	unsigned completions;
	unsigned isoch;
};

/*
 * Tells whether the sleep waits for the end of a transfer.  A transfer that
 * waits for data from the device (any interrupt transfer, a bulk receive)
 * may stay across the sleep: stopped, it runs on when the endpoint is
 * rung again.  A control transfer, a bulk send and an isochronous transfer
 * are waited for.
 */
static inline int
drv_xhci_suspend_waits_for(
	unsigned interrupt,
	unsigned bulk,
	unsigned input)
{
	if (interrupt)
		return 0;
	if (bulk && input)
		return 0;

	return 1;
}

/*
 * Tells whether a submission rings the doorbell of its endpoint.  Outside a
 * sleep it does.  While the sleep waits for the controller to go idle, it
 * does for a transfer the sleep waits for, so that the transfer finishes;
 * any other transfer is left on the ring for the wake.  After the wait
 * decided and once the controller is halted, none does.
 */
static inline int
drv_xhci_submit_rings(
	unsigned gated,
	unsigned halted,
	unsigned idle_wait,
	unsigned waited_for)
{
	if (!gated && !halted)
		return 1;
	if (gated && !halted && idle_wait && waited_for)
		return 1;

	return 0;
}

/* Tells which of the counts keeps the sleep waiting, or none. */
static inline enum drv_xhci_idle_busy
drv_xhci_idle_busy(
	const struct drv_xhci_idle_counts *counts)
{
	if (counts->transfer != 0U)
		return DRV_XHCI_IDLE_BUSY_TRANSFER;
	if (counts->operations != 0U)
		return DRV_XHCI_IDLE_BUSY_OPERATION;
	if (counts->commands != 0U)
		return DRV_XHCI_IDLE_BUSY_COMMAND;
	if (counts->recoveries != 0U)
		return DRV_XHCI_IDLE_BUSY_RECOVERY;
	if (counts->completions != 0U)
		return DRV_XHCI_IDLE_BUSY_COMPLETION;
	if (counts->isoch != 0U)
		return DRV_XHCI_IDLE_BUSY_ISOCH;

	return DRV_XHCI_IDLE_BUSY_NONE;
}

/* Names what kept the sleep waiting, for the log. */
static inline const char *
drv_xhci_idle_busy_name(
	enum drv_xhci_idle_busy busy)
{
	switch (busy) {
	case DRV_XHCI_IDLE_BUSY_NONE:
		return "nothing";
	case DRV_XHCI_IDLE_BUSY_TRANSFER:
		return "a transfer";
	case DRV_XHCI_IDLE_BUSY_OPERATION:
		return "an operation";
	case DRV_XHCI_IDLE_BUSY_COMMAND:
		return "a command";
	case DRV_XHCI_IDLE_BUSY_RECOVERY:
		return "an endpoint recovery";
	case DRV_XHCI_IDLE_BUSY_COMPLETION:
		return "a completion dispatch";
	case DRV_XHCI_IDLE_BUSY_ISOCH:
		return "the isochronous work";
	}

	return "unknown";
}

#endif /* KERN_DRIVERS_PCI_XHCI_SUSPEND_H */

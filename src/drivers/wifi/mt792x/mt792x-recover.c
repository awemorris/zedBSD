/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x fatal path and the device stop.
 *
 * Declared in mt792x-hw.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/net/net-device.h>

#include "mt792x-hw.h"
#include "mt792x-regs.h"

static void recover_log_counters(const struct mt792x_controller *controller);

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_recover_latch(
	struct mt792x_controller *controller,
	enum mt792x_fatal cause,
	int detail)
{
	(void)controller;
	(void)cause;
	(void)detail;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_recover_run(
	struct mt792x_controller *controller)
{
	(void)controller;

	return ENOSYS;
}

/*
 * Stops the device for any reason.
 *
 * The interrupts are masked at the chip and at the PCIe MAC, the DMA is
 * disabled and its logic reset, and the whole subsystem is reset, which is
 * what proves the chip no longer reads or writes the rings.  What the host
 * remembers of the epoch (tokens, the transport's waits and queue) is then
 * forgotten; the transport stays halted if it was.  The DMA memory is kept.
 * A DMA that does not go idle is logged and the reset is done anyway; only
 * a reset that cannot be confirmed fails.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/pci_mac.c (mt7921e_mac_reset) and mt792x_dma.c (mt792x_dma_disable).
 */
int
drv_mt792x_device_stop(
	struct mt792x_controller *controller)
{
	int dma_error;
	int error;

	/* Refuses a missing controller. */
	if (controller == NULL)
		return EINVAL;

	/* Says what the epoch counted, before the reset forgets the rest. */
	recover_log_counters(controller);

	/* Masks the interrupts so the chip raises no more. */
	drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_HOST_INT_ENABLE, 0U);
	drv_mt792x_mmio_write32(&controller->mmio, MT792X_REG_PCIE_MAC_INT_ENABLE, 0U);

	/* Stops the DMA; a busy engine is reset away below. */
	dma_error = drv_mt792x_dma_disable(controller, 1);
	if (dma_error != 0)
		kern_logf("mt792x: dma disable at stop failed error=%d\n", dma_error);

	/* Resets the whole subsystem. */
	error = drv_mt792x_wfsys_reset(controller);

	/* Forgets the host's side of the epoch whatever the reset said. */
	drv_mt792x_txrx_forget(controller);
	drv_mt792x_mcuq_reset(controller);

	/* A reset that cannot be confirmed leaves the chip possibly running. */
	if (error != 0) {
		kern_logf("mt792x: subsystem reset at stop failed error=%d\n", error);
		return EIO;
	}

	/* Succeeded: the chip is quiet. */
	return 0;
}

/*
 * Logs the counters the transport and the receive path kept, in one line,
 * when the device is stopped; they are what a test of the epoch reads.
 */
static void
recover_log_counters(
	const struct mt792x_controller *controller)
{
	char name[24];
	const struct mt792x_mcuq *mcuq;
	const struct mt792x_txrx_counts *counts;

	/* Names the interface, or the PCI function before there is one. */
	if (controller->net_device != NULL && controller->net_device->name[0] != '\0') {
		kern_snprintf(name, sizeof(name), "%s", controller->net_device->name);
	} else {
		kern_snprintf(name, sizeof(name), "%04x:%02x:%02x.%x",
			      (unsigned)controller->identity.segment,
			      (unsigned)controller->identity.bus,
			      (unsigned)controller->identity.device,
			      (unsigned)controller->identity.function);
	}

	mcuq = &controller->mcuq;
	counts = &controller->txrx_counts;

	kern_logf("mt792x: %s counters seq_exhausted=%u quiet_answers=%u unmatched_answers=%u "
		  "ignore_expired=%u events_dropped=%u events_malformed=%u "
		  "index_refusals=%u/%u/%u\n",
		  name, mcuq->seq_exhausted, mcuq->quiet_answers,
		  mcuq->unmatched_answers, mcuq->ignore_expired,
		  mcuq->events_dropped, mcuq->events_malformed,
		  (unsigned)controller->tx[MT792X_RING_TX_DATA].index_refusals,
		  (unsigned)controller->tx[MT792X_RING_TX_MCU].index_refusals,
		  (unsigned)controller->tx[MT792X_RING_TX_FWDL].index_refusals);
	kern_logf("mt792x: %s receive counters txfree_range=%u txfree_unused=%u txfree_stale=%u "
		  "complete_lost=%u rx_errors=%u rx_other=%u rx_undeliverable=%u "
		  "rx_dropped=%u rx_data_stops=%u high_token_seen=%u mcu_notices=%u\n",
		  name, counts->txfree_range, counts->txfree_unused,
		  counts->txfree_stale, counts->complete_lost, counts->rx_errors,
		  counts->rx_other, counts->rx_undeliverable, counts->rx_dropped,
		  counts->rx_data_stops, (unsigned)counts->high_token_seen,
		  controller->mcu_notices);
}

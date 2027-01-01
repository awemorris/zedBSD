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

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/net/wlan.h>

#include "mt792x-hw.h"
#include "mt792x-regs.h"

static void recover_log_counters(const struct mt792x_controller *controller);
static void recover_name(const struct mt792x_controller *controller, char *buffer, size_t capacity);
static const char *recover_cause_name(enum mt792x_fatal cause);

/*
 * Records a fatal cause and starts the recovery.
 *
 * Only the first cause of a recovery is kept.  The transport is halted at
 * once, so no command is written to the dead firmware and a command that is
 * waited for ends with EIO; the poll is scheduled so the recovery runs even
 * when the chip raises no interrupt.  A controller that is not running
 * (starting, stopping, already recovering, quarantined) ignores the call:
 * the firmware start reports its own failure, and a recovery in progress
 * already stops the device.  This may be called from inside a waited
 * command, from the receive service or from the poll, always with the
 * lifecycle lock held.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/pci_mac.c (mt7921e_mac_reset), which also fails the commands in
 * flight before it resets the chip.
 */
void
drv_mt792x_recover_latch(
	struct mt792x_controller *controller,
	enum mt792x_fatal cause,
	int detail)
{
	char name[24];

	/* Ignores a missing controller. */
	if (controller == NULL)
		return;

	/* Only a running firmware has a fatal state to latch. */
	if (controller->state != MT792X_STATE_RUNNING)
		return;

	/* The first cause of a recovery wins. */
	if (controller->recovering != 0U)
		return;

	controller->fatal = cause;
	controller->fatal_detail = detail;
	controller->recovering = 1U;

	/* No command is written to the dead firmware from now on. */
	drv_mt792x_mcuq_halt(controller);

	recover_name(controller, name, sizeof(name));
	kern_logf("mt792x: %s fatal cause=%s detail=%d epoch=%llu\n", name,
		  recover_cause_name(cause), detail,
		  (unsigned long long)controller->epoch);

	/* The recovery runs in the poll even when no interrupt comes. */
	if (controller->net_device != NULL)
		net_device_schedule_poll(controller->net_device);
}

/*
 * Runs the recovery a latch asked for.
 *
 * The device is stopped first (the chip's DMA ends with the subsystem reset),
 * so nothing the host forgets afterwards can still be read or written by
 * the chip, and no command is sent to the dead firmware at any point.  Then
 * the host forgets the epoch: the connection copy goes without commands and
 * a scan in progress is ended with an error.  The WLAN layer is told by a
 * link-loss report that the poll delivers with no lock held, directly
 * followed by the restart request; the inverse operations the layer then
 * runs (key and association removal) see the stopped session and return
 * success without a command.
 *
 * A device that cannot be confirmed reset leaves the controller
 * quarantined and arms the WLAN layer's retirement retry, which stops it
 * again.  That retry needs nothing from the firmware (the chip is already
 * driver-owned and a reset can be repeated), so it ends the quarantine as
 * soon as the reset can be confirmed, and the restart that was asked for
 * runs after it.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/pci_mac.c (mt7921e_mac_reset) and mt7921/mac.c
 * (mt7921_mac_reset_work).
 */
int
drv_mt792x_recover_run(
	struct mt792x_controller *controller)
{
	char name[24];
	unsigned long enabled;
	uint64_t generation;
	uint64_t scan_generation;
	int scan_running;
	int stop_error;

	/* Refuses a missing controller. */
	if (controller == NULL)
		return EINVAL;

	/* Nothing was latched. */
	if (controller->recovering == 0U)
		return 0;

	/* A latch left over from an epoch the controller is no longer in is dropped. */
	if (controller->state != MT792X_STATE_RUNNING) {
		controller->recovering = 0U;
		return 0;
	}

	recover_name(controller, name, sizeof(name));

	/* Keeps what the reports need before the host forgets the epoch. */
	generation = controller->connection.generation;
	scan_generation = controller->scan_generation;
	scan_running = controller->scan_active != 0U || controller->scan_outstanding != 0U;

	controller->state = MT792X_STATE_RECOVERING;

	/* The poll no longer opens the interrupts. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);
	controller->irq_enabled = 0U;
	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Stops the device; tokens and the transport's waits are forgotten with it. */
	stop_error = drv_mt792x_device_stop(controller);
	/* A stop that failed is told on the console. */
	if (stop_error != 0) {
		kern_logf("mt792x: %s device stopped result=%d\n", name, stop_error);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_NET, "mt792x: %s device stopped result=%d\n", name, stop_error);
	}

	/* Forgets the connection and the scan without commands. */
	drv_mt792x_radio_forget(controller);
	controller->recovering = 0U;
	controller->test_state = 0U;

	/* A scan that was running ends now instead of at its step deadline. */
	if (scan_running != 0 && controller->station_attached != 0U && controller->station != NULL)
		(void)wlan_station_report_scan_error(controller->station, scan_generation, EIO);

	/* Tells the WLAN layer; the poll delivers it and asks for the restart. */
	if (controller->reports != NULL)
		(void)drv_mt792x_report_link_loss(controller->reports, generation, EIO);
	controller->restart_pending = 1U;
	controller->restart_owed = 1U;

	/* A reset that could not be confirmed: the retirement retry stops the device again. */
	if (stop_error != 0) {
		controller->quarantined = 1U;
		controller->state = MT792X_STATE_QUARANTINED;
		kern_logf("mt792x: %s recovery could not stop the device, retirement retry armed\n", name);

		if (controller->station_attached != 0U && controller->station != NULL) {
			wlan_station_stop_request(controller->station);
			wlan_station_stop_complete(controller->station, stop_error);
		}

		return EIO;
	}

	/* Succeeded: the device is stopped and a restart is pending. */
	controller->session_stopped = 1U;
	controller->quarantined = 0U;
	controller->state = MT792X_STATE_STOPPED_FOR_RESTART;

	return 0;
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
	recover_name(controller, name, sizeof(name));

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
		  "rx_dropped=%u rx_data_stops=%u high_token_seen=%u mcu_notices=%u "
		  "rx_plain_mismatch=%u\n",
		  name, counts->txfree_range, counts->txfree_unused,
		  counts->txfree_stale, counts->complete_lost, counts->rx_errors,
		  counts->rx_other, counts->rx_undeliverable, counts->rx_dropped,
		  counts->rx_data_stops, (unsigned)counts->high_token_seen,
		  controller->mcu_notices, counts->rx_plain_mismatch);
}

/* Writes the interface's name, or the PCI function's address before there is one. */
static void
recover_name(
	const struct mt792x_controller *controller,
	char *buffer,
	size_t capacity)
{
	if (controller->net_device != NULL && controller->net_device->name[0] != '\0') {
		kern_snprintf(buffer, capacity, "%s", controller->net_device->name);
		return;
	}

	kern_snprintf(buffer, capacity, "%04x:%02x:%02x.%x",
		      (unsigned)controller->identity.segment,
		      (unsigned)controller->identity.bus,
		      (unsigned)controller->identity.device,
		      (unsigned)controller->identity.function);
}

/* Names a fatal cause for the log. */
static const char *
recover_cause_name(
	enum mt792x_fatal cause)
{
	switch (cause) {
	case MT792X_FATAL_MCU_ERROR:
		return "mcu_error";
	case MT792X_FATAL_COREDUMP:
		return "coredump";
	case MT792X_FATAL_COMMAND_TIMEOUT:
		return "command_timeout";
	case MT792X_FATAL_TX_STALL:
		return "tx_stall";
	case MT792X_FATAL_RING_INDEX:
		return "ring_index";
	case MT792X_FATAL_DMA_BUSY:
		return "dma_busy";
	case MT792X_FATAL_TEST:
		return "test";
	default:
		return "unknown";
	}
}

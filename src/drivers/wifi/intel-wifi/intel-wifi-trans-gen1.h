/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport (8000 and 9000 families).
 *
 * The host powers the device up, loads the firmware's sections through the
 * service DMA channel, feeds TFD rings the scheduler reads and takes packets
 * from 4 KiB receive buffers (intel-wifi-gen1-regs.h).  The power, ownership
 * and reset steps are the shared MMIO layer's (intel-wifi-mmio.c); this
 * transport adds what the two families need around them.  Every function runs
 * under the controller's lifecycle lock and none is called from the interrupt
 * handler.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_TRANS_GEN1_H
#define KERN_DRIVERS_INTEL_WIFI_TRANS_GEN1_H

#include "intel-wifi-devices.h"
#include "intel-wifi-gen1-regs.h"
#include "intel-wifi-mmio.h"
#include "intel-wifi-trans.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Why the last stop or start step failed, for the log: which wait ran out
 * (INTEL_WIFI_GEN1_WAIT_*) and the register it read last.
 */
#define INTEL_WIFI_GEN1_WAIT_NONE	0U
#define INTEL_WIFI_GEN1_WAIT_TX_IDLE	1U
#define INTEL_WIFI_GEN1_WAIT_RX_IDLE	2U
#define INTEL_WIFI_GEN1_WAIT_FW_CHUNK	3U

/* The first-generation transport of one controller. */
struct intel_wifi_trans_gen1 {
	struct intel_wifi_mmio *mmio;
	const struct intel_wifi_device *device;
	uint32_t last_wait;
	uint32_t last_register;
	uint8_t hardware_started;
	uint8_t rf_disabled;
	uint8_t failed;
};

/* Prepares the transport of a device on its MMIO layer. */
int drv_intel_wifi_trans_gen1_init(struct intel_wifi_trans_gen1 *gen1, struct intel_wifi_mmio *mmio, const struct intel_wifi_device *device);

/*
 * Powers the device up: ownership, the 9000 family's persistence bit, reset,
 * ownership again, the power-up, the 9000 family's MSI, interrupts off and
 * acknowledged, and the radio switch.  Reports FAILED when the switch turns
 * the radio off (rf_disabled) or the persistence bit is write-protected.
 */
int drv_intel_wifi_trans_gen1_start_hw(struct intel_wifi_trans_gen1 *gen1);

/*
 * Stops the device: the transmit FIFOs and channels, the receive DMA, the
 * interrupts, then the shared stop (master stop and reset).  Every stage runs
 * even after an earlier one failed; the first failure is reported.
 */
int drv_intel_wifi_trans_gen1_stop_device(struct intel_wifi_trans_gen1 *gen1);

#endif

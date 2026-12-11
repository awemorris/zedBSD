/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi transport backend adapter.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_TRANSPORT_BACKEND_H
#define KERN_DRIVERS_INTEL_WIFI_TRANSPORT_BACKEND_H

#include "intel-wifi-dma.h"
#include "intel-wifi-pci-mmio.h"
#include "intel-wifi-trans-gen2.h"

#include <stdint.h>

/* The results of the transport backend adapter. */
enum intel_wifi_transport_backend_result {
	INTEL_WIFI_TRANSPORT_BACKEND_OK = 0,
	INTEL_WIFI_TRANSPORT_BACKEND_INVALID = 1,
	INTEL_WIFI_TRANSPORT_BACKEND_NOT_READY = 2,
	INTEL_WIFI_TRANSPORT_BACKEND_NOT_COHERENT = 3
};

/*
 * The transport operations of one device, carried out on its BAR and DMA
 * memory.
 *
 * The owning controller must serialize ISR, runtime, reset, and MMIO access
 * to this object.  The adapter deliberately contains no independent lock:
 * both its monotonic-clock latch and the referenced MMIO ownership depth are
 * part of the controller's single hardware state machine.  All three
 * referenced objects and their BAR/DMA allocations must outlive the adapter.
 * Only coherent DMA is admitted; the current generic DMA API has no fallible
 * coherent-buffer subrange synchronization operation for a noncoherent port.
 */
struct intel_wifi_transport_backend {
	struct intel_wifi_mmio *mmio;
	struct intel_wifi_pci_mmio_backend *pci_mmio;
	struct intel_wifi_dma_resources *dma;
	uint64_t last_clock_us;
	uint8_t initialized;
	uint8_t clock_observed;
	uint8_t failed;
};

int
drv_intel_wifi_transport_backend_init(
	struct intel_wifi_transport_backend *backend,
	struct intel_wifi_mmio *mmio,
	struct intel_wifi_pci_mmio_backend *pci_mmio,
	struct intel_wifi_dma_resources *dma);

const struct intel_wifi_transport_ops *
drv_intel_wifi_transport_backend_ops(
	void);

/*
 * Builds a borrowed ring view transactionally.  On failure, memory is left
 * unchanged.  The DMA resources retain allocation and lifetime ownership.
 */
int
drv_intel_wifi_transport_backend_ring_memory(
	const struct intel_wifi_transport_backend *backend,
	struct intel_wifi_transport_ring_memory *memory);

#endif

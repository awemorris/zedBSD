/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi PCI BAR backend.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_PCI_MMIO_H
#define KERN_DRIVERS_INTEL_WIFI_PCI_MMIO_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-mmio.h"

/*
 * The mapped BAR0 of one device, and the counter that times the busy waits of
 * the MMIO layer.
 *
 * The counter's frequency and origin are fixed when the backend is bound; the
 * last counter reading and the last reported time only move forward, so the
 * clock the MMIO layer sees never goes back.  prph_address_mask is the part
 * of a periphery address the device's indirect window takes: 24 bits from
 * binding, 20 bits once the controller narrows it for an older family.
 */
struct intel_wifi_pci_mmio_backend {
	volatile uint8_t *registers;
	size_t mapping_size;
	uint64_t counter_frequency_hz;
	uint64_t counter_origin;
	uint64_t last_counter;
	uint64_t last_microseconds;
	uint32_t prph_address_mask;
	uint8_t counter_ready;
};

int
drv_intel_wifi_pci_mmio_backend_init(
	struct intel_wifi_pci_mmio_backend *backend,
	void *registers,
	size_t mapping_size);

/*
 * Narrows the periphery addresses a bound backend sends to the 20 bits of the
 * 8000 and 9000 families' window.
 */
int
drv_intel_wifi_pci_mmio_backend_narrow_prph(
	struct intel_wifi_pci_mmio_backend *backend);

const struct intel_wifi_mmio_ops *
drv_intel_wifi_pci_mmio_ops(
	void);

#ifdef INTEL_WIFI_PCI_MMIO_HOST_TEST
int
drv_intel_wifi_pci_mmio_host_ticks_for_us(
	uint64_t frequency_hz,
	uint64_t microseconds,
	uint64_t *ticks);

int
drv_intel_wifi_pci_mmio_host_ticks_to_us(
	uint64_t frequency_hz,
	uint64_t ticks,
	uint64_t *microseconds);
#endif

#endif

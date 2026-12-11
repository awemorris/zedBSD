/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi device table and its lookup.
 */

#include "intel-wifi-devices.h"
#include "intel-wifi-internal.h"

/*
 * The adapters the driver binds.
 *
 * The table is searched from the last row to the first, so a later row wins
 * over an earlier one that matches the same identity.  The AX211 row is the
 * one adapter the driver drives: the So and SoF silicon with the Garfield Peak
 * radio, on the 64-bit context-information transport with a unified firmware
 * image and a PNVM file.  The crystal latency, the latency-tolerance delay and
 * the low-latency flag are the platform tuning of the low-latency AX210-family
 * configurations.
 *
 * Values referenced: Linux v6.12.5
 * drivers/net/wireless/intel/iwlwifi/cfg/ax210.c (the So configuration with
 * the long-latency transport) and pcie/drv.c (the device table).
 */
static const struct intel_wifi_device intel_wifi_devices[] = {
	{
		/* name */
		"Intel Wi-Fi 6E AX211",
		/* pci_device, subvendor, subdevice, revision */
		INTEL_WIFI_PCI_DEVICE_ID,
		INTEL_WIFI_PCI_SUBVENDOR_ID,
		INTEL_WIFI_PCI_SUBDEVICE_ID,
		INTEL_WIFI_PCI_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_SILICON_SO,
		INTEL_WIFI_SILICON_SOF,
		INTEL_WIFI_RADIO_GF,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_AX210,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		1U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		"iwlwifi-so-a0-gf-a0",
		89U,
		89U,
		"iwlwifi-so-a0-gf-a0.pnvm",
		/* enabled */
		1U
	}
};

/*
 * Finds the row of a PCI identity.
 *
 * The identity is compared field by field against every enabled row, last row
 * first, and the first row that matches is returned.  The caller reads no
 * register to ask, so this is safe before BAR0 is mapped.
 */
const struct intel_wifi_device *
drv_intel_wifi_device_match(
	uint16_t vendor,
	uint16_t device,
	uint16_t subvendor,
	uint16_t subdevice,
	uint8_t revision)
{
	const struct intel_wifi_device *row;
	size_t count;
	size_t row_index;

	/* Refuses every vendor but Intel. */
	if (vendor != INTEL_WIFI_PCI_VENDOR_ID)
		return NULL;

	/* Walks the table from the last row, so a later row wins. */
	count = sizeof(intel_wifi_devices) / sizeof(intel_wifi_devices[0]);
	for (row_index = count; row_index > 0U; row_index--) {
		row = &intel_wifi_devices[row_index - 1U];

		/* Skips a row that is switched off. */
		if (row->enabled == 0U)
			continue;

		/* Skips a row of another device. */
		if (row->pci_device != device)
			continue;

		/* Skips a row of another subsystem vendor. */
		if (row->subvendor != INTEL_WIFI_ANY_SUBVENDOR &&
		    row->subvendor != subvendor) {
			continue;
		}

		/* Skips a row of another subsystem. */
		if (row->subdevice != INTEL_WIFI_ANY_SUBDEVICE &&
		    row->subdevice != subdevice) {
			continue;
		}

		/* Skips a row of another revision. */
		if (row->revision != INTEL_WIFI_ANY_REVISION &&
		    row->revision != revision) {
			continue;
		}

		/* The first row that matches wins. */
		return row;
	}

	/* No row matches. */
	return NULL;
}

/*
 * Reports whether the silicon and radio identity registers belong to a row:
 * 1 when they do, 0 when not.
 *
 * A wildcard in the row accepts every value of its register.  A row that
 * names a radio type is for a single-band radio, so a radio that can run two
 * bands at once is refused.
 */
int
drv_intel_wifi_device_hardware_check(
	const struct intel_wifi_device *row,
	uint32_t hardware_revision,
	uint32_t radio_identity)
{
	uint16_t mac_type;
	uint16_t radio_type;

	/* Refuses a missing row. */
	if (row == NULL)
		return 0;

	/* Takes the MAC and radio types out of their registers. */
	mac_type = drv_intel_wifi_device_mac_type(hardware_revision);
	radio_type = drv_intel_wifi_device_radio_type(radio_identity);

	/* Refuses another MAC. */
	if (row->mac_type != INTEL_WIFI_ANY && row->mac_type != mac_type) {
		if (row->mac_type_alternate == 0U ||
		    row->mac_type_alternate != mac_type) {
			return 0;
		}
	}

	/* Refuses another radio. */
	if (row->rf_type != INTEL_WIFI_ANY) {
		if (row->rf_type != radio_type)
			return 0;

		/* Refuses a radio with concurrent bands. */
		if ((radio_identity & INTEL_WIFI_DEVICE_RADIO_CONCURRENT_BANDS) !=
		    0U) {
			return 0;
		}
	}

	/* The registers belong to the row. */
	return 1;
}

/* Extracts the MAC type from the silicon revision register. */
uint16_t
drv_intel_wifi_device_mac_type(
	uint32_t hardware_revision)
{
	uint32_t mac_type;

	/* Takes bits 15:4 of the silicon revision register. */
	mac_type = (hardware_revision & INTEL_WIFI_DEVICE_MAC_TYPE_MASK) >>
		   INTEL_WIFI_DEVICE_MAC_TYPE_SHIFT;

	/* Reports the 12-bit MAC type. */
	return (uint16_t)mac_type;
}

/* Extracts the radio type from the radio identity register. */
uint16_t
drv_intel_wifi_device_radio_type(
	uint32_t radio_identity)
{
	uint32_t radio_type;

	/* Takes bits 23:12 of the radio identity register. */
	radio_type = (radio_identity & INTEL_WIFI_DEVICE_RADIO_TYPE_MASK) >>
		     INTEL_WIFI_DEVICE_RADIO_TYPE_SHIFT;

	/* Reports the 12-bit radio type. */
	return (uint16_t)radio_type;
}

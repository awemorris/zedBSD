/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi device table: which PCI functions the driver binds and how it
 * drives each of them.
 *
 * Everything that differs from one adapter to another lives in a row of the
 * table, so the rest of the driver asks the row instead of comparing a PCI
 * device number.  A row is chosen from the PCI identity alone, before any
 * register is read, and is checked against the silicon and radio identity
 * registers once BAR0 can be read.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_DEVICES_H
#define KERN_DRIVERS_INTEL_WIFI_DEVICES_H

#include <stddef.h>
#include <stdint.h>

/*
 * The PCI identity of the AX211 module this driver binds.
 *
 * The CNVio2 function was found at 8086:51f0 with subsystem 8086:4090 and
 * revision 01 on the test machines.  The row matches only an exact match of
 * all five values, so a different AX2xx part is left alone instead of being
 * driven with this firmware.
 *
 * Values referenced: the PCI ID database (vendor 8086, device 51f0).
 */
#define INTEL_WIFI_PCI_VENDOR_ID 0x8086U
#define INTEL_WIFI_PCI_DEVICE_ID 0x51f0U
#define INTEL_WIFI_PCI_SUBVENDOR_ID 0x8086U
#define INTEL_WIFI_PCI_SUBDEVICE_ID 0x4090U
#define INTEL_WIFI_PCI_REVISION 0x01U

/*
 * The PCI device number of the 8265 (and of the 8275, which shares it).
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/drv.c
 * (the 8265 entries of the PCI device table).
 */
#define INTEL_WIFI_PCI_DEVICE_ID_8265 0x24fdU

/*
 * The wildcards of a row.
 *
 * A field holding one of these matches every value of the identity it names.
 * The MAC type, the radio type and the subsystem are 16 bits wide in a row
 * and the PCI revision is 8 bits wide, so each wildcard is the all-ones value
 * of its field, which no real identity carries.
 */
#define INTEL_WIFI_ANY 0xffffU
#define INTEL_WIFI_ANY_SUBDEVICE 0xffffU
#define INTEL_WIFI_ANY_SUBVENDOR 0xffffU
#define INTEL_WIFI_ANY_REVISION 0xffU

/*
 * The fields of the silicon revision register and the radio identity
 * register the table compares against.
 *
 * The MAC type is bits 15:4 of the silicon revision register (0x37 for So and
 * 0x43 for SoF); the radio type is bits 23:12 of the radio identity register
 * (0x10d for Garfield Peak), and bit 28 of that register is set on a radio
 * that can run two bands at once.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (CSR_HW_REV_TYPE_MSK,
 * CSR_HW_RFID_TYPE and CSR_HW_RFID_IS_CDB) and iwl-config.h
 * (IWL_CFG_MAC_TYPE_SO, IWL_CFG_MAC_TYPE_SOF and IWL_CFG_RF_TYPE_GF).
 */
#define INTEL_WIFI_DEVICE_MAC_TYPE_MASK 0x0000fff0U
#define INTEL_WIFI_DEVICE_MAC_TYPE_SHIFT 4U
#define INTEL_WIFI_DEVICE_RADIO_TYPE_MASK 0x00fff000U
#define INTEL_WIFI_DEVICE_RADIO_TYPE_SHIFT 12U
#define INTEL_WIFI_DEVICE_RADIO_CONCURRENT_BANDS 0x10000000U

/*
 * The MAC types of the 9000 family: the integrated 9560 (Pulsar) and the
 * discrete 9260 (Thunder Peak).
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/iwl-config.h (IWL_CFG_MAC_TYPE_PU and
 * IWL_CFG_MAC_TYPE_TH).
 */
#define INTEL_WIFI_DEVICE_MAC_PU 0x31U
#define INTEL_WIFI_DEVICE_MAC_TH 0x32U

/*
 * The transport generations the table names.
 *
 * Generation 2 is the context-information transport (22000 and AX210 families).
 * Generation 1 is the transport that loads the firmware sections through the
 * service channel (8000 and 9000 families).
 */
enum intel_wifi_trans_generation {
	INTEL_WIFI_TRANS_GEN1 = 1,
	INTEL_WIFI_TRANS_GEN2 = 2
};

/* The way a device's firmware is brought up. */
enum intel_wifi_boot_flow {
	INTEL_WIFI_BOOT_SPLIT = 1,
	INTEL_WIFI_BOOT_UNIFIED_V1 = 2,
	INTEL_WIFI_BOOT_UNIFIED_GEN3 = 3
};

/* The receive descriptor format of a device. */
enum intel_wifi_rx_format {
	INTEL_WIFI_RX_SINGLE_QUEUE = 1,
	INTEL_WIFI_RX_MULTI_QUEUE = 2,
	INTEL_WIFI_RX_COMPLETION = 3
};

/* The way the NVM is read from the firmware. */
enum intel_wifi_nvm_method {
	INTEL_WIFI_NVM_ACCESS_SECTIONS = 1,
	INTEL_WIFI_NVM_GET_INFO = 2
};

/* The device families of the table. */
enum intel_wifi_family {
	INTEL_WIFI_FAMILY_8000 = 1,
	INTEL_WIFI_FAMILY_9000 = 2,
	INTEL_WIFI_FAMILY_22000 = 3,
	INTEL_WIFI_FAMILY_AX210 = 4
};

/*
 * One supported adapter: how to recognize it and how to drive it.
 *
 * A row lives in a static table for the whole life of the driver and is
 * never modified, so a controller keeps a pointer to the row it attached with.
 */
struct intel_wifi_device {
	/* The marketing name, for the log. */
	const char *name;

	/* The PCI identity.  The vendor is always 0x8086. */
	uint16_t pci_device;
	uint16_t subvendor;
	uint16_t subdevice;
	uint8_t revision;

	/*
	 * The silicon and radio types the registers must report.  A row that
	 * names a radio type is for a single-band radio, so a radio with the
	 * concurrent-bands bit set does not match it.  The alternate MAC type
	 * is a second silicon the same row accepts, or zero when there is none.
	 */
	uint16_t mac_type;
	uint16_t mac_type_alternate;
	uint16_t rf_type;

	/* The family and the way the transport and the firmware are driven. */
	uint8_t family;
	uint8_t transport;
	uint8_t boot_flow;
	uint8_t rx_format;
	uint8_t nvm_method;

	/* The width of the DMA addresses the device drives: 36 or 64. */
	uint8_t dma_bits;

	/* The device-specific steps of bringing the hardware up. */
	uint8_t integrated;
	uint8_t nic_config;
	uint8_t clear_persistence;
	uint8_t force_power_gating;
	uint8_t uses_pnvm;

	/* The sizes of the rings. */
	uint16_t rx_ring_size;
	uint16_t command_slots;

	/* The base the upper CPU's peripheral registers are offset by. */
	uint32_t umac_prph_offset;

	/* The platform tuning the firmware is told. */
	uint32_t xtal_latency_us;
	uint8_t ltr_delay;
	uint8_t low_latency_xtal;

	/* The firmware file name prefix and the API range it may carry. */
	const char *firmware_prefix;
	uint8_t api_min;
	uint8_t api_max;
	const char *pnvm_name;

	/* Zero keeps the row out of the match. */
	uint8_t enabled;
};

/*
 * Finds the row of a PCI identity.
 *
 * Returns NULL when no enabled row matches.
 */
const struct intel_wifi_device *drv_intel_wifi_device_match(uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice, uint8_t revision);

/*
 * Reports whether the silicon and radio identity registers belong to the row:
 * 1 when they do, 0 when not.
 */
int drv_intel_wifi_device_hardware_check(const struct intel_wifi_device *row, uint32_t hardware_revision, uint32_t radio_identity);

/* Extracts the MAC type from the silicon revision register. */
uint16_t drv_intel_wifi_device_mac_type(uint32_t hardware_revision);

/* Extracts the radio type from the radio identity register. */
uint16_t drv_intel_wifi_device_radio_type(uint32_t radio_identity);

#endif

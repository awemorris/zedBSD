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

#include <uapi/errno.h>

/*
 * The command queue slots of the first-generation transport.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/txq.h (IWL_CMD_QUEUE_SIZE).
 */
#define INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1 32U

/*
 * The adapters the driver binds.
 *
 * The table is searched from the last row to the first, so a later row wins
 * over an earlier one that matches the same identity.  The rows of the 9000
 * family are written out but switched off: their firmware bring-up is not
 * complete, so they never match.  The 8000 and 9000 rows take any subsystem and
 * revision and leave the radio type open, because their firmware does not
 * depend on it; the 9000 rows name the MAC type that chooses their firmware.
 * Their DMA reaches 36 address bits.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/pcie/drv.c (the PCI device table: the
 * 8265, 9260 and 9560 device numbers, 0x51f0 with the So long-latency
 * configuration), cfg/8000.c (IWL8265_FW_PRE and the 8265 API range),
 * cfg/9000.c (IWL9000_FW_PRE, IWL9260_FW_PRE, the API range, and the
 * integrated flag and xtal_latency of iwl9560_mac_cfg,
 * iwl9560_long_latency_mac_cfg and iwl9560_shared_clk_mac_cfg), cfg/ax210.c
 * (IWL_SO_A_GF_A_FW_PRE, the AX210 API range and iwl_so_long_latency_mac_cfg),
 * iwl-fh.h (RX_QUEUE_SIZE), iwl-config.h (IWL_NUM_RBDS_NON_HE) and
 * pcie/gen1_2/trans.c (the 36-bit TFD address size of the older transport).
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/cfg/ax210.c (mac_addr_from_csr of the
 * AX210 MAC configurations) and pcie/gen1_2/internal.h (struct
 * iwl_rx_completion_desc, the 32-byte completion of the AX210 family).
 */
static const struct intel_wifi_device intel_wifi_devices[] = {
	/*
	 * The 8265: the 8000 family's second silicon, on the single-queue
	 * receive ring.  Every subsystem shares the row; Linux names some of
	 * them 8275, which runs the same firmware.
	 */
	{
		/* name */
		"Intel Dual Band Wireless-AC 8265",
		/* pci_device, subvendor, subdevice, revision */
		0x24fdU,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_8000,
		INTEL_WIFI_TRANS_GEN1,
		INTEL_WIFI_BOOT_SPLIT,
		INTEL_WIFI_RX_SINGLE_QUEUE,
		INTEL_WIFI_NVM_ACCESS_SECTIONS,
		/* dma_bits */
		36U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		0U, 1U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		256U,
		INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1,
		/* umac_prph_offset */
		0U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		0U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		"iwlwifi-8265",
		22U,
		36U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_GEN1,
		0U,
		0U,
		0U,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/*
	 * The 9260: the discrete Thunder Peak MAC with a Jefferson Peak radio
	 * (either of its two radio types), on the multi-queue receive rings.
	 */
	{
		/* name */
		"Intel Wireless-AC 9260",
		/* pci_device, subvendor, subdevice, revision */
		0x2526U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_DEVICE_MAC_TH,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_9000,
		INTEL_WIFI_TRANS_GEN1,
		INTEL_WIFI_BOOT_SPLIT,
		INTEL_WIFI_RX_MULTI_QUEUE,
		INTEL_WIFI_NVM_ACCESS_SECTIONS,
		/* dma_bits */
		36U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		0U, 1U, 1U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		512U,
		INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1,
		/* umac_prph_offset */
		0U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		0U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		"iwlwifi-9260-th-b0-jf-b0",
		30U,
		46U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_GEN1,
		0U,
		0U,
		0U,
		NULL,
		0U,
		/* enabled */
		0U
	},
	/* The 9260 under another PCI device number. */
	{
		/* name */
		"Intel Wireless-AC 9260",
		/* pci_device, subvendor, subdevice, revision */
		0x271bU,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_DEVICE_MAC_TH,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_9000,
		INTEL_WIFI_TRANS_GEN1,
		INTEL_WIFI_BOOT_SPLIT,
		INTEL_WIFI_RX_MULTI_QUEUE,
		INTEL_WIFI_NVM_ACCESS_SECTIONS,
		/* dma_bits */
		36U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		0U, 1U, 1U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		512U,
		INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1,
		/* umac_prph_offset */
		0U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		0U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		"iwlwifi-9260-th-b0-jf-b0",
		30U,
		46U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_GEN1,
		0U,
		0U,
		0U,
		NULL,
		0U,
		/* enabled */
		0U
	},
	/* The 9260 under another PCI device number. */
	{
		/* name */
		"Intel Wireless-AC 9260",
		/* pci_device, subvendor, subdevice, revision */
		0x271cU,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_DEVICE_MAC_TH,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_9000,
		INTEL_WIFI_TRANS_GEN1,
		INTEL_WIFI_BOOT_SPLIT,
		INTEL_WIFI_RX_MULTI_QUEUE,
		INTEL_WIFI_NVM_ACCESS_SECTIONS,
		/* dma_bits */
		36U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		0U, 1U, 1U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		512U,
		INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1,
		/* umac_prph_offset */
		0U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		0U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		"iwlwifi-9260-th-b0-jf-b0",
		30U,
		46U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_GEN1,
		0U,
		0U,
		0U,
		NULL,
		0U,
		/* enabled */
		0U
	},
	/*
	 * The 9560: the integrated Pulsar MAC (CNVi) with a Jefferson Peak
	 * radio.  The platforms differ in the crystal's start-up latency.
	 */
	{
		/* name */
		"Intel Wireless-AC 9560",
		/* pci_device, subvendor, subdevice, revision */
		0x9df0U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_DEVICE_MAC_PU,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_9000,
		INTEL_WIFI_TRANS_GEN1,
		INTEL_WIFI_BOOT_SPLIT,
		INTEL_WIFI_RX_MULTI_QUEUE,
		INTEL_WIFI_NVM_ACCESS_SECTIONS,
		/* dma_bits */
		36U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 1U, 1U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		512U,
		INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1,
		/* umac_prph_offset */
		0U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		650U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		"iwlwifi-9000-pu-b0-jf-b0",
		30U,
		46U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_GEN1,
		0U,
		0U,
		0U,
		NULL,
		0U,
		/* enabled */
		0U
	},
	/* The 9560 of another platform with the same crystal latency. */
	{
		/* name */
		"Intel Wireless-AC 9560",
		/* pci_device, subvendor, subdevice, revision */
		0xa370U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_DEVICE_MAC_PU,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_9000,
		INTEL_WIFI_TRANS_GEN1,
		INTEL_WIFI_BOOT_SPLIT,
		INTEL_WIFI_RX_MULTI_QUEUE,
		INTEL_WIFI_NVM_ACCESS_SECTIONS,
		/* dma_bits */
		36U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 1U, 1U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		512U,
		INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1,
		/* umac_prph_offset */
		0U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		650U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		"iwlwifi-9000-pu-b0-jf-b0",
		30U,
		46U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_GEN1,
		0U,
		0U,
		0U,
		NULL,
		0U,
		/* enabled */
		0U
	},
	/* The 9560 of a platform whose crystal starts slowly. */
	{
		/* name */
		"Intel Wireless-AC 9560",
		/* pci_device, subvendor, subdevice, revision */
		0x30dcU,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_DEVICE_MAC_PU,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_9000,
		INTEL_WIFI_TRANS_GEN1,
		INTEL_WIFI_BOOT_SPLIT,
		INTEL_WIFI_RX_MULTI_QUEUE,
		INTEL_WIFI_NVM_ACCESS_SECTIONS,
		/* dma_bits */
		36U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 1U, 1U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		512U,
		INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1,
		/* umac_prph_offset */
		0U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		2820U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		"iwlwifi-9000-pu-b0-jf-b0",
		30U,
		46U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_GEN1,
		0U,
		0U,
		0U,
		NULL,
		0U,
		/* enabled */
		0U
	},
	/*
	 * The 9560 of a platform whose crystal is shared with the platform;
	 * the firmware must also be told of the shared clock, which the row
	 * does not carry yet.
	 */
	{
		/* name */
		"Intel Wireless-AC 9560",
		/* pci_device, subvendor, subdevice, revision */
		0x31dcU,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_DEVICE_MAC_PU,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_9000,
		INTEL_WIFI_TRANS_GEN1,
		INTEL_WIFI_BOOT_SPLIT,
		INTEL_WIFI_RX_MULTI_QUEUE,
		INTEL_WIFI_NVM_ACCESS_SECTIONS,
		/* dma_bits */
		36U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 1U, 1U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		512U,
		INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1,
		/* umac_prph_offset */
		0U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		670U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		"iwlwifi-9000-pu-b0-jf-b0",
		30U,
		46U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_GEN1,
		0U,
		0U,
		0U,
		NULL,
		0U,
		/* enabled */
		0U
	},
	/*
	 * The AX211: the So and SoF silicon with the Garfield Peak radio, on
	 * the 64-bit context-information transport with a unified firmware
	 * image and a PNVM file, and the platform tuning of the low-latency
	 * AX210-family configurations.
	 */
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
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_AX210,
		0U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_AX210,
		INTEL_WIFI_RX_COMPLETION_DESCRIPTOR_SIZE,
		NULL,
		0U,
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

/*
 * Reports whether a MAC type is one the firmware of a row or of a board
 * variant was built for.
 *
 * Not implemented yet: refuses every MAC type.
 */
int
drv_intel_wifi_device_mac_accepted(
	const struct intel_wifi_device *row,
	const struct intel_wifi_variant *variant,
	uint16_t mac_type)
{
	(void)row;
	(void)variant;
	(void)mac_type;

	/* Not implemented yet: no MAC type is accepted. */
	return 0;
}

/*
 * Reads the normalised MAC step of a device from its identity words.
 *
 * Not implemented yet: reports step A.
 */
uint8_t
drv_intel_wifi_device_mac_step(
	uint32_t hardware_revision,
	uint32_t cnv_id)
{
	(void)hardware_revision;
	(void)cnv_id;

	/* Not implemented yet: every device reads as step A. */
	return 0U;
}

/*
 * Reads the normalised radio step from the radio identity register.
 *
 * Not implemented yet: reports step A.
 */
uint8_t
drv_intel_wifi_device_radio_step(
	uint32_t radio_identity)
{
	(void)radio_identity;

	/* Not implemented yet: every radio reads as step A. */
	return 0U;
}

/*
 * Chooses the board variant of a device from its identity words.
 *
 * Not implemented yet: no board has a variant.
 */
const struct intel_wifi_variant *
drv_intel_wifi_variant_find(
	const struct intel_wifi_device *row,
	uint32_t hardware_revision,
	uint32_t cnv_id,
	uint32_t radio_identity)
{
	(void)row;
	(void)hardware_revision;
	(void)cnv_id;
	(void)radio_identity;

	/* Not implemented yet: the variant table is empty. */
	return NULL;
}

/*
 * Writes the firmware-name prefix a board would need, for the attach log.
 *
 * Not implemented yet.
 */
int
drv_intel_wifi_device_firmware_prefix(
	uint32_t hardware_revision,
	uint8_t mac_step,
	uint32_t radio_identity,
	char *buffer,
	size_t capacity)
{
	(void)hardware_revision;
	(void)mac_step;
	(void)radio_identity;
	(void)buffer;
	(void)capacity;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Writes the firmware image path of a board variant.
 *
 * Not implemented yet.
 */
int
drv_intel_wifi_variant_firmware_name(
	const struct intel_wifi_variant *variant,
	char *buffer,
	size_t capacity)
{
	(void)variant;
	(void)buffer;
	(void)capacity;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Writes the PNVM file path of a board variant.
 *
 * Not implemented yet.
 */
int
drv_intel_wifi_variant_pnvm_name(
	const struct intel_wifi_variant *variant,
	char *buffer,
	size_t capacity)
{
	(void)variant;
	(void)buffer;
	(void)capacity;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Reports the revision a device is driven with.
 *
 * Not implemented yet: reports the silicon revision unchanged.
 */
uint32_t
drv_intel_wifi_device_effective_revision(
	uint32_t hardware_revision,
	uint8_t mac_step)
{
	(void)mac_step;

	/* Not implemented yet: no step is folded into the revision. */
	return hardware_revision;
}

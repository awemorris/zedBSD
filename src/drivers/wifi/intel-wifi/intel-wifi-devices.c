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
#include "intel-wifi-trans-gen2.h"

#include <drivers/kapi/kcrt.h>
#include <uapi/errno.h>

/*
 * The command queue slots of the first-generation transport.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/txq.h (IWL_CMD_QUEUE_SIZE).
 */
#define INTEL_WIFI_DEVICE_COMMAND_SLOTS_GEN1 32U

/*
 * The subsystem device numbers the row of PCI device 0xa840 takes, in the
 * order Linux lists them.
 *
 * It lives as long as the table and is never modified; the row carries
 * INTEL_WIFI_DEVICE_A840_SUBDEVICE_COUNT of its entries.
 *
 * Value(s) referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/drv.c (iwl_hw_card_ids, the
 * 0xA840 entries).
 */
static const uint16_t intel_wifi_a840_subdevices[INTEL_WIFI_DEVICE_A840_SUBDEVICE_COUNT] = {
	0x0000U, 0x0090U, 0x0094U, 0x0098U, 0x009cU, 0x00c0U, 0x00c4U,
	0x00e0U, 0x00e4U, 0x00e8U, 0x00ecU, 0x0100U, 0x0110U, 0x0114U,
	0x0118U, 0x011cU, 0x0310U, 0x0314U, 0x0510U, 0x0a10U, 0x1671U,
	0x1672U, 0x1771U, 0x1772U, 0x1791U, 0x1792U, 0x4090U, 0x40c4U,
	0x40e0U, 0x4110U, 0x4314U, 0x1775U, 0x1776U, 0x1735U, 0x1736U
};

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
	 * The Bz CNVi family: the integrated MAC of the Meteor Lake and Lunar
	 * Lake platforms.  The board variant, not the row, names the firmware.
	 * PCI device 0xa840 takes the subsystems Linux lists for it; the other
	 * two device numbers take any subsystem.
	 *
	 * Value(s) referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/cfg/bz.c (iwl_bz_mac_cfg) and
	 * pcie/drv.c (iwl_hw_card_ids, the device numbers).
	 */
	{
		/* name */
		"Intel Wi-Fi (Bz CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0xa840U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_BZ,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		intel_wifi_a840_subdevices,
		INTEL_WIFI_DEVICE_A840_SUBDEVICE_COUNT,
		/* enabled */
		1U
	},
	/* The Bz CNVi under another PCI device number. */
	{
		/* name */
		"Intel Wi-Fi (Bz CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0x7740U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_BZ,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/* The Bz CNVi under another PCI device number. */
	{
		/* name */
		"Intel Wi-Fi (Bz CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0x4d40U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_BZ,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/*
	 * The Gl card: the discrete BE200 with the Bz register sequences.  It
	 * is not integrated and tells the firmware no LTR delay.
	 *
	 * Value(s) referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/cfg/bz.c (iwl_gl_mac_cfg) and
	 * pcie/drv.c (iwl_hw_card_ids, the device number).
	 */
	{
		/* name */
		"Intel Wi-Fi (Gl card)",
		/* pci_device, subvendor, subdevice, revision */
		0x272bU,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_BZ,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		0U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 0U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/*
	 * The Sc CNVi family: the integrated MAC after Bz, on the Bz register
	 * sequences.  Every subsystem shares a row.
	 *
	 * Value(s) referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/cfg/sc.c (iwl_sc_mac_cfg) and
	 * pcie/drv.c (iwl_hw_card_ids, the device numbers).
	 */
	{
		/* name */
		"Intel Wi-Fi (Sc CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0xe440U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_SC,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/* The Sc CNVi under another PCI device number. */
	{
		/* name */
		"Intel Wi-Fi (Sc CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0xe340U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_SC,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/* The Sc CNVi under another PCI device number. */
	{
		/* name */
		"Intel Wi-Fi (Sc CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0xd340U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_SC,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/* The Sc CNVi under another PCI device number. */
	{
		/* name */
		"Intel Wi-Fi (Sc CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0x6e70U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_SC,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/* The Sc CNVi under another PCI device number. */
	{
		/* name */
		"Intel Wi-Fi (Sc CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0xd240U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_SC,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/* The Sc CNVi under another PCI device number. */
	{
		/* name */
		"Intel Wi-Fi (Sc CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0x9327U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
		/* family, transport, boot_flow, rx_format, nvm_method */
		INTEL_WIFI_FAMILY_SC,
		INTEL_WIFI_TRANS_GEN2,
		INTEL_WIFI_BOOT_UNIFIED_GEN3,
		INTEL_WIFI_RX_COMPLETION,
		INTEL_WIFI_NVM_GET_INFO,
		/* dma_bits */
		64U,
		/* integrated, nic_config, clear_persistence, force_power_gating */
		1U, 0U, 0U, 0U,
		/* uses_pnvm */
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		12000U, 2U, 1U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_BZ,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ,
		INTEL_WIFI_TRANSPORT_RX_COMPLETION_SIZE_BZ,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/*
	 * The Ma CNVi: the Meteor Lake CNVi run as an AX210-family device, on
	 * the 32-byte completion descriptors and with no platform tuning.
	 *
	 * Value(s) referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/cfg/ax210.c (iwl_ma_mac_cfg) and
	 * pcie/drv.c (iwl_hw_card_ids, the device numbers).
	 */
	{
		/* name */
		"Intel Wi-Fi (Ma CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0x7e40U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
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
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		0U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_AX210,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_AX210,
		INTEL_WIFI_RX_COMPLETION_DESCRIPTOR_SIZE,
		NULL,
		0U,
		/* enabled */
		1U
	},
	/* The Ma CNVi under another PCI device number. */
	{
		/* name */
		"Intel Wi-Fi (Ma CNVi)",
		/* pci_device, subvendor, subdevice, revision */
		0x2729U,
		INTEL_WIFI_ANY_SUBVENDOR,
		INTEL_WIFI_ANY_SUBDEVICE,
		INTEL_WIFI_ANY_REVISION,
		/* mac_type, mac_type_alternate, rf_type */
		INTEL_WIFI_ANY,
		0U,
		INTEL_WIFI_ANY,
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
		0U,
		/* rx_ring_size, command_slots */
		INTEL_WIFI_RX_RING_SIZE,
		INTEL_WIFI_COMMAND_RING_SIZE,
		/* umac_prph_offset */
		0x300000U,
		/* xtal_latency_us, ltr_delay, low_latency_xtal */
		0U, 0U, 0U,
		/* firmware_prefix, api_min, api_max, pnvm_name */
		NULL,
		0U,
		0U,
		NULL,
		/*
		 * register_set, chooses_variant, mac_address_csr,
		 * rx_completion_bytes, subdevices, subdevice_count
		 */
		INTEL_WIFI_REGISTERS_AX210,
		1U,
		INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_AX210,
		INTEL_WIFI_RX_COMPLETION_DESCRIPTOR_SIZE,
		NULL,
		0U,
		/* enabled */
		1U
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
 * The board variants: one entry per MAC type and step and radio type and step
 * the firmware package holds an image for, in the order a search tries them.
 *
 * No two variants take the same board, so the order does not choose between
 * them.  Every variant is enabled.  GF radios take any radio step because
 * Linux always names them a0; the WH radio's A step is refused by Linux, so
 * the WH variants take step B only.  A radio with the concurrent-bands bit
 * never reaches the table.
 *
 * Value(s) referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-drv.c (iwl_drv_get_fwname_pre, the
 * file name prefix of each MAC and radio) and cfg/rf-gf.c (the API 100
 * image of a GF radio on the Bz and Sc MACs).
 * Value referenced: linux-firmware 20260410 (commit
 * dc85ccedc9c973682fbcf4d628ca61174bcc3120)
 * intel/iwlwifi/iwlwifi-ma-b0-gf-a0-89.ucode and
 * intel/iwlwifi/iwlwifi-ma-b0-gf-a0.pnvm.
 * Value referenced: linux-firmware 20261124 (commit
 * c46910a4cbd8332ac45205424c5383dfbcb99ac5)
 * intel/iwlwifi/iwlwifi-bz-b0-fm-c0-c107.ucode,
 * iwlwifi-bz-b0-wh-b0-c107.ucode, iwlwifi-bz-b0-gf-a0-100.ucode,
 * iwlwifi-gl-c0-fm-c0-c107.ucode, iwlwifi-sc-a0-fm-c0-c107.ucode,
 * iwlwifi-sc-a0-wh-b0-c107.ucode, iwlwifi-sc-a0-gf-a0-100.ucode and
 * iwlwifi-sc2-a0-wh-b0-c107.ucode.
 */
static const struct intel_wifi_variant intel_wifi_variants[] = {
	/* The Meteor Lake CNVi with a GF radio, on the API 89 image and a PNVM file. */
	{
		/* name */
		"Intel Wi-Fi 6E AX211 (Ma, GF)",
		/* family */
		INTEL_WIFI_FAMILY_AX210,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_MA,
		0U,
		INTEL_WIFI_DEVICE_STEP_B,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_GF,
		INTEL_WIFI_ANY_STEP,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-ma-b0-gf-a0",
		INTEL_WIFI_FIRMWARE_NAME_API,
		89U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_FILE,
		"iwlwifi-ma-b0-gf-a0.pnvm",
		/* enabled */
		1U
	},
	/* The Bz MAC (or Bz-W, which takes the same image) with an FM radio. */
	{
		/* name */
		"Intel Wi-Fi 7 (Bz, FM)",
		/* family */
		INTEL_WIFI_FAMILY_BZ,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_BZ,
		INTEL_WIFI_DEVICE_MAC_BZ_W,
		INTEL_WIFI_DEVICE_STEP_B,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_FM,
		INTEL_WIFI_DEVICE_STEP_C,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-bz-b0-fm-c0",
		INTEL_WIFI_FIRMWARE_NAME_CORE,
		107U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_EMBEDDED,
		NULL,
		/* enabled */
		1U
	},
	/* The Bz MAC with a WH radio; the A step of the radio is refused. */
	{
		/* name */
		"Intel Wi-Fi 7 (Bz, WH)",
		/* family */
		INTEL_WIFI_FAMILY_BZ,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_BZ,
		INTEL_WIFI_DEVICE_MAC_BZ_W,
		INTEL_WIFI_DEVICE_STEP_B,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_WH,
		INTEL_WIFI_DEVICE_STEP_B,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-bz-b0-wh-b0",
		INTEL_WIFI_FIRMWARE_NAME_CORE,
		107U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_EMBEDDED,
		NULL,
		/* enabled */
		1U
	},
	/* The Bz MAC with a GF radio, on the API 100 image. */
	{
		/* name */
		"Intel Wi-Fi 6E (Bz, GF)",
		/* family */
		INTEL_WIFI_FAMILY_BZ,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_BZ,
		INTEL_WIFI_DEVICE_MAC_BZ_W,
		INTEL_WIFI_DEVICE_STEP_B,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_GF,
		INTEL_WIFI_ANY_STEP,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-bz-b0-gf-a0",
		INTEL_WIFI_FIRMWARE_NAME_API,
		100U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_EMBEDDED,
		NULL,
		/* enabled */
		1U
	},
	/* The Gl card (BE200). */
	{
		/* name */
		"Intel Wi-Fi 7 BE200 (Gl, FM)",
		/* family */
		INTEL_WIFI_FAMILY_BZ,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_GL,
		0U,
		INTEL_WIFI_DEVICE_STEP_C,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_FM,
		INTEL_WIFI_DEVICE_STEP_C,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-gl-c0-fm-c0",
		INTEL_WIFI_FIRMWARE_NAME_CORE,
		107U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_EMBEDDED,
		NULL,
		/* enabled */
		1U
	},
	/* The Sc MAC with an FM radio. */
	{
		/* name */
		"Intel Wi-Fi 7 (Sc, FM)",
		/* family */
		INTEL_WIFI_FAMILY_SC,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_SC,
		0U,
		INTEL_WIFI_DEVICE_STEP_A,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_FM,
		INTEL_WIFI_DEVICE_STEP_C,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-sc-a0-fm-c0",
		INTEL_WIFI_FIRMWARE_NAME_CORE,
		107U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_EMBEDDED,
		NULL,
		/* enabled */
		1U
	},
	/* The Sc MAC with a WH radio; the A step of the radio is refused. */
	{
		/* name */
		"Intel Wi-Fi 7 (Sc, WH)",
		/* family */
		INTEL_WIFI_FAMILY_SC,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_SC,
		0U,
		INTEL_WIFI_DEVICE_STEP_A,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_WH,
		INTEL_WIFI_DEVICE_STEP_B,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-sc-a0-wh-b0",
		INTEL_WIFI_FIRMWARE_NAME_CORE,
		107U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_EMBEDDED,
		NULL,
		/* enabled */
		1U
	},
	/* The Sc MAC with a GF radio, on the API 100 image. */
	{
		/* name */
		"Intel Wi-Fi 6E (Sc, GF)",
		/* family */
		INTEL_WIFI_FAMILY_SC,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_SC,
		0U,
		INTEL_WIFI_DEVICE_STEP_A,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_GF,
		INTEL_WIFI_ANY_STEP,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-sc-a0-gf-a0",
		INTEL_WIFI_FIRMWARE_NAME_API,
		100U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_EMBEDDED,
		NULL,
		/* enabled */
		1U
	},
	/* The Sc2 MAC (or Sc2F, which takes the same image) with a WH radio. */
	{
		/* name */
		"Intel Wi-Fi 7 (Sc2, WH)",
		/* family */
		INTEL_WIFI_FAMILY_SC,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_SC2,
		INTEL_WIFI_DEVICE_MAC_SC2F,
		INTEL_WIFI_DEVICE_STEP_A,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_WH,
		INTEL_WIFI_DEVICE_STEP_B,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-sc2-a0-wh-b0",
		INTEL_WIFI_FIRMWARE_NAME_CORE,
		107U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_EMBEDDED,
		NULL,
		/* enabled */
		1U
	},
	/*
	 * The boards with an HR radio.  HR1 and HR2 take the same image, so
	 * each MAC has one variant for each radio; the radio step is any
	 * because Linux always names an HR radio b0.
	 *
	 * Value referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/iwl-drv.c (iwl_drv_get_fwname_pre,
	 * the hr-b0 name of both HR radios) and cfg/rf-hr.c (the API 100 range
	 * of an HR radio, which the Bz MACs take over the MAC's own).
	 * Value referenced: linux-firmware 20260410 (commit
	 * dc85ccedc9c973682fbcf4d628ca61174bcc3120)
	 * intel/iwlwifi/iwlwifi-ma-b0-hr-b0-89.ucode and
	 * intel/iwlwifi/iwlwifi-so-a0-hr-b0-89.ucode.
	 * Value referenced: linux-firmware 20261124 (commit
	 * c46910a4cbd8332ac45205424c5383dfbcb99ac5)
	 * intel/iwlwifi/iwlwifi-bz-b0-hr-b0-100.ucode.
	 */
	/* The Meteor Lake CNVi with an HR2 radio; the firmware takes no PNVM. */
	{
		/* name */
		"Intel Wi-Fi 6 AX201/AX203 (Ma, HR2)",
		/* family */
		INTEL_WIFI_FAMILY_AX210,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_MA,
		0U,
		INTEL_WIFI_DEVICE_STEP_B,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_HR2,
		INTEL_WIFI_ANY_STEP,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-ma-b0-hr-b0",
		INTEL_WIFI_FIRMWARE_NAME_API,
		89U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_NONE,
		NULL,
		/* enabled */
		1U
	},
	/* The Meteor Lake CNVi with an HR1 radio. */
	{
		/* name */
		"Intel Wi-Fi 6 AX101 (Ma, HR1)",
		/* family */
		INTEL_WIFI_FAMILY_AX210,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_MA,
		0U,
		INTEL_WIFI_DEVICE_STEP_B,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_HR1,
		INTEL_WIFI_ANY_STEP,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-ma-b0-hr-b0",
		INTEL_WIFI_FIRMWARE_NAME_API,
		89U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_NONE,
		NULL,
		/* enabled */
		1U
	},
	/* The Bz MAC (or Bz-W) with an HR2 radio; the image carries the PNVM. */
	{
		/* name */
		"Intel Wi-Fi 6 AX201/AX203 (Bz, HR2)",
		/* family */
		INTEL_WIFI_FAMILY_BZ,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_BZ,
		INTEL_WIFI_DEVICE_MAC_BZ_W,
		INTEL_WIFI_DEVICE_STEP_B,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_HR2,
		INTEL_WIFI_ANY_STEP,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-bz-b0-hr-b0",
		INTEL_WIFI_FIRMWARE_NAME_API,
		100U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_EMBEDDED,
		NULL,
		/* enabled */
		1U
	},
	/*
	 * The Bz MAC (or Bz-W) with an HR1 radio.  The image's PNVM has records
	 * for HR2 only, so the board takes none.
	 */
	{
		/* name */
		"Intel Wi-Fi 6 AX101 (Bz, HR1)",
		/* family */
		INTEL_WIFI_FAMILY_BZ,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_BZ,
		INTEL_WIFI_DEVICE_MAC_BZ_W,
		INTEL_WIFI_DEVICE_STEP_B,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_HR1,
		INTEL_WIFI_ANY_STEP,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-bz-b0-hr-b0",
		INTEL_WIFI_FIRMWARE_NAME_API,
		100U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_NONE,
		NULL,
		/* enabled */
		1U
	},
	/* The So and SoF MACs with an HR2 radio; any MAC step, named a0. */
	{
		/* name */
		"Intel Wi-Fi 6 AX201/AX203 (So, HR2)",
		/* family */
		INTEL_WIFI_FAMILY_AX210,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_SO,
		INTEL_WIFI_DEVICE_MAC_SOF,
		INTEL_WIFI_ANY_STEP,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_HR2,
		INTEL_WIFI_ANY_STEP,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-so-a0-hr-b0",
		INTEL_WIFI_FIRMWARE_NAME_API,
		89U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_NONE,
		NULL,
		/* enabled */
		1U
	},
	/* The So and SoF MACs with an HR1 radio. */
	{
		/* name */
		"Intel Wi-Fi 6 AX101 (So, HR1)",
		/* family */
		INTEL_WIFI_FAMILY_AX210,
		/* mac_type, mac_type_alternate, mac_step */
		INTEL_WIFI_DEVICE_MAC_SO,
		INTEL_WIFI_DEVICE_MAC_SOF,
		INTEL_WIFI_ANY_STEP,
		/* rf_type, rf_step */
		INTEL_WIFI_DEVICE_RF_HR1,
		INTEL_WIFI_ANY_STEP,
		/* firmware_prefix, name_scheme, number */
		"iwlwifi-so-a0-hr-b0",
		INTEL_WIFI_FIRMWARE_NAME_API,
		89U,
		/* pnvm_source, pnvm_name */
		INTEL_WIFI_PNVM_NONE,
		NULL,
		/* enabled */
		1U
	}
};

/* Reports whether a row takes a subsystem device number. */
static int iwifi_device_subdevice_accepted(const struct intel_wifi_device *row, uint16_t subdevice);

/* Reports whether a variant takes a board, whether or not it is enabled. */
static int iwifi_variant_matches(const struct intel_wifi_variant *variant, uint8_t family, uint16_t mac_type, uint8_t mac_step, uint16_t rf_type, uint8_t rf_step);

/* Searches a table of variants for the one a device takes. */
static const struct intel_wifi_variant *iwifi_variant_search(const struct intel_wifi_variant *table, size_t count, const struct intel_wifi_device *row, uint32_t hardware_revision, uint32_t cnv_id, uint32_t radio_identity);

/* Names a MAC type for a firmware file. */
static const char *iwifi_mac_name(uint16_t mac_type, uint8_t *forced_step);

/* Names a radio type for a firmware file. */
static const char *iwifi_rf_name(uint16_t rf_type, uint8_t *forced_step);

/* Writes a silicon step as the letter of a firmware file name. */
static char iwifi_step_letter(uint8_t step);

/* Judges what snprintf wrote into a name buffer. */
static int iwifi_name_finish(char *buffer, size_t capacity, int length);

/*
 * Finds the row of a PCI identity.
 *
 * The identity is compared field by field against every enabled row, last row
 * first, and the first row that matches is returned.  A row with a subsystem
 * list takes only the subsystem device numbers on it.  The caller reads no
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
	int accepted;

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

		/* Skips a row that does not take the subsystem. */
		accepted = iwifi_device_subdevice_accepted(row, subdevice);
		if (accepted == 0)
			continue;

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
 * With a variant the variant's MAC types decide; without one the row's own
 * MAC types do, and a row whose MAC type is a wildcard takes every MAC.
 */
int
drv_intel_wifi_device_mac_accepted(
	const struct intel_wifi_device *row,
	const struct intel_wifi_variant *variant,
	uint16_t mac_type)
{
	/* Refuses a missing row. */
	if (row == NULL)
		return 0;

	/* Takes the MAC types of the variant, when one was chosen. */
	if (variant != NULL) {
		if (mac_type == variant->mac_type)
			return 1;

		/* The alternate MAC type is zero when the variant has none. */
		if (variant->mac_type_alternate != 0U &&
		    mac_type == variant->mac_type_alternate) {
			return 1;
		}

		/* The MAC type is not one the variant's firmware serves. */
		return 0;
	}

	/* A row with a wildcard MAC type takes every MAC. */
	if (row->mac_type == INTEL_WIFI_ANY)
		return 1;

	/* Takes the row's own MAC type. */
	if (mac_type == row->mac_type)
		return 1;

	/* Takes the row's alternate MAC type, which is zero when it has none. */
	if (row->mac_type_alternate != 0U &&
	    mac_type == row->mac_type_alternate) {
		return 1;
	}

	/* The MAC type is not one the row's firmware serves. */
	return 0;
}

/*
 * Reads the normalised MAC step of a device from its identity words.
 *
 * The Bz-W MAC is always step B, and the Bz MAC keeps its step in the CNVi
 * word, not in the silicon revision; every other MAC keeps it in the low
 * nibble of the silicon revision.  The TC step is reported as A, the way
 * Linux names and matches it.
 */
uint8_t
drv_intel_wifi_device_mac_step(
	uint32_t hardware_revision,
	uint32_t cnv_id)
{
	uint16_t mac_type;
	uint32_t product;
	uint8_t step;

	/* Takes the MAC type, which decides where the step is read from. */
	mac_type = drv_intel_wifi_device_mac_type(hardware_revision);

	/* Reads the step from the place the MAC type keeps it. */
	if (mac_type == INTEL_WIFI_DEVICE_MAC_BZ_W) {
		/* The Bz-W MAC takes step B whatever the words say. */
		step = INTEL_WIFI_DEVICE_STEP_B;
	} else if (mac_type == INTEL_WIFI_DEVICE_MAC_BZ) {
		/* The Bz MAC keeps its step in the CNVi auxiliary chip word. */
		step = (uint8_t)((cnv_id & INTEL_WIFI_DEVICE_CNV_MAC_STEP_MASK) >>
				 INTEL_WIFI_DEVICE_CNV_MAC_STEP_SHIFT);

		/* The Bz-U product reads an A step as B. */
		product = cnv_id & INTEL_WIFI_DEVICE_CNV_PRODUCT_MASK;
		if (product == INTEL_WIFI_DEVICE_CNV_PRODUCT_BZ_U &&
		    step == INTEL_WIFI_DEVICE_STEP_A) {
			step = INTEL_WIFI_DEVICE_STEP_B;
		}
	} else {
		/* Every other MAC keeps its step in the silicon revision. */
		step = (uint8_t)(hardware_revision &
				 INTEL_WIFI_DEVICE_MAC_STEP_MASK);
	}

	/* The TC step is named and matched as A. */
	if (step == INTEL_WIFI_DEVICE_STEP_TC)
		step = INTEL_WIFI_DEVICE_STEP_A;

	/* Succeeded: the normalised MAC step, 0 to 0xf. */
	return step;
}

/*
 * Reads the normalised radio step from the radio identity register.
 *
 * The TC step is reported as A, the way Linux names and matches it.
 */
uint8_t
drv_intel_wifi_device_radio_step(
	uint32_t radio_identity)
{
	uint8_t step;

	/* Takes bits 11:8 of the radio identity register. */
	step = (uint8_t)((radio_identity & INTEL_WIFI_DEVICE_RADIO_STEP_MASK) >>
			 INTEL_WIFI_DEVICE_RADIO_STEP_SHIFT);

	/* The TC step is named and matched as A. */
	if (step == INTEL_WIFI_DEVICE_STEP_TC)
		step = INTEL_WIFI_DEVICE_STEP_A;

	/* Succeeded: the normalised radio step, 0 to 0xf. */
	return step;
}

/*
 * Chooses the board variant of a device from its identity words.
 *
 * Only a row that chooses its variant has one, and a radio that can run two
 * bands at once has none, since the package holds no image for it.
 */
const struct intel_wifi_variant *
drv_intel_wifi_variant_find(
	const struct intel_wifi_device *row,
	uint32_t hardware_revision,
	uint32_t cnv_id,
	uint32_t radio_identity)
{
	const struct intel_wifi_variant *variant;
	size_t count;

	/* Searches the table of the board variants. */
	count = sizeof(intel_wifi_variants) / sizeof(intel_wifi_variants[0]);
	variant = iwifi_variant_search(intel_wifi_variants,
				       count,
				       row,
				       hardware_revision,
				       cnv_id,
				       radio_identity);

	/* Succeeded: the variant, or NULL when the board has none. */
	return variant;
}

/*
 * Writes the firmware-name prefix a board would need, for the attach log.
 *
 * The text follows the rule Linux names its firmware files by, so a report
 * from a board without a variant says which file it would need.
 */
int
drv_intel_wifi_device_firmware_prefix(
	uint32_t hardware_revision,
	uint8_t mac_step,
	uint32_t radio_identity,
	char *buffer,
	size_t capacity)
{
	const char *mac_name;
	const char *rf_name;
	const char *concurrent;
	uint16_t mac_type;
	uint16_t rf_type;
	uint8_t mac_forced_step;
	uint8_t rf_forced_step;
	uint8_t rf_step;
	char mac_letter;
	char rf_letter;
	int length;
	int error;

	/* Refuses a missing buffer. */
	if (buffer == NULL)
		return EINVAL;

	/* Names the MAC, which may force its step. */
	mac_type = drv_intel_wifi_device_mac_type(hardware_revision);
	mac_name = iwifi_mac_name(mac_type, &mac_forced_step);
	if (mac_name == NULL) {
		/* An unknown MAC type is the whole name, with no prefix. */
		length = kern_snprintf(buffer, capacity, "unknown-mac");
		error = iwifi_name_finish(buffer, capacity, length);
		if (error != 0)
			return error;

		/* Succeeded: the name of an unknown MAC is in the buffer. */
		return 0;
	}

	/* Names the radio, which may force its step. */
	rf_type = drv_intel_wifi_device_radio_type(radio_identity);
	rf_name = iwifi_rf_name(rf_type, &rf_forced_step);
	if (rf_name == NULL) {
		/* An unknown radio type is the whole name, with no prefix. */
		length = kern_snprintf(buffer, capacity, "unknown-rf");
		error = iwifi_name_finish(buffer, capacity, length);
		if (error != 0)
			return error;

		/* Succeeded: the name of an unknown radio is in the buffer. */
		return 0;
	}

	/* Takes the MAC step from the caller unless the MAC forces one. */
	if (mac_forced_step != INTEL_WIFI_ANY_STEP)
		mac_step = mac_forced_step;
	mac_letter = iwifi_step_letter(mac_step);

	/* Takes the radio step from the register unless the radio forces one. */
	rf_step = drv_intel_wifi_device_radio_step(radio_identity);
	if (rf_forced_step != INTEL_WIFI_ANY_STEP)
		rf_step = rf_forced_step;
	rf_letter = iwifi_step_letter(rf_step);

	/* A radio with concurrent bands carries a 4 after its name. */
	concurrent = "";
	if ((radio_identity & INTEL_WIFI_DEVICE_RADIO_CONCURRENT_BANDS) != 0U)
		concurrent = "4";

	/* Writes the name in Linux's form. */
	length = kern_snprintf(buffer, capacity, "iwlwifi-%s-%c0-%s%s-%c0",
			       mac_name,
			       mac_letter,
			       rf_name,
			       concurrent,
			       rf_letter);
	error = iwifi_name_finish(buffer, capacity, length);
	if (error != 0)
		return error;

	/* Succeeded: the firmware-name prefix is in the buffer. */
	return 0;
}

/*
 * Writes the firmware image path of a board variant.
 *
 * The path is the directory of the Intel firmware, the variant's prefix and
 * the number the way its name scheme ends a file name.
 */
int
drv_intel_wifi_variant_firmware_name(
	const struct intel_wifi_variant *variant,
	char *buffer,
	size_t capacity)
{
	const char *infix;
	int length;
	int error;

	/* Refuses a missing variant, prefix or buffer. */
	if (variant == NULL || variant->firmware_prefix == NULL || buffer == NULL)
		return EINVAL;

	/* Chooses how the number is written after the prefix. */
	if (variant->name_scheme == INTEL_WIFI_FIRMWARE_NAME_API) {
		infix = "";
	} else if (variant->name_scheme == INTEL_WIFI_FIRMWARE_NAME_CORE) {
		infix = "c";
	} else {
		/* Refuses a name scheme the driver does not know. */
		return EINVAL;
	}

	/* Writes the path of the image. */
	length = kern_snprintf(buffer, capacity, "intel/iwlwifi/%s-%s%u.ucode",
			       variant->firmware_prefix,
			       infix,
			       (unsigned int)variant->number);
	error = iwifi_name_finish(buffer, capacity, length);
	if (error != 0)
		return error;

	/* Succeeded: the image path is in the buffer. */
	return 0;
}

/*
 * Writes the PNVM file path of a board variant.
 *
 * Only a variant whose platform data is a file has a path.
 */
int
drv_intel_wifi_variant_pnvm_name(
	const struct intel_wifi_variant *variant,
	char *buffer,
	size_t capacity)
{
	int length;
	int error;

	/* Refuses a missing variant or buffer. */
	if (variant == NULL || buffer == NULL)
		return EINVAL;

	/* Refuses a variant whose platform data is not a separate file. */
	if (variant->pnvm_source != INTEL_WIFI_PNVM_FILE ||
	    variant->pnvm_name == NULL) {
		return EINVAL;
	}

	/* Writes the path of the platform data file. */
	length = kern_snprintf(buffer, capacity, "intel/iwlwifi/%s",
			       variant->pnvm_name);
	error = iwifi_name_finish(buffer, capacity, length);
	if (error != 0)
		return error;

	/* Succeeded: the platform data path is in the buffer. */
	return 0;
}

/*
 * Reports the revision a device is driven with.
 *
 * The Bz and Bz-W MACs read their step from the CNVi word, so it is merged
 * into the silicon revision the firmware's scratch area is told; every other
 * MAC keeps the revision as read.
 */
uint32_t
drv_intel_wifi_device_effective_revision(
	uint32_t hardware_revision,
	uint8_t mac_step)
{
	uint16_t mac_type;

	/* Takes the MAC type, which says where the step was read from. */
	mac_type = drv_intel_wifi_device_mac_type(hardware_revision);

	/* Merges the step the CNVi word gave into the revision. */
	if (mac_type == INTEL_WIFI_DEVICE_MAC_BZ ||
	    mac_type == INTEL_WIFI_DEVICE_MAC_BZ_W) {
		return hardware_revision | mac_step;
	}

	/* Succeeded: the revision of every other MAC is unchanged. */
	return hardware_revision;
}

/*
 * Reports the widest channel the radio may use on this board.
 *
 * Only the HR radios are limited by the board.  Two Killer subsystems run an
 * HR radio at 160 MHz whatever else is set; an HR1 radio is otherwise limited
 * to 80 MHz, and an HR2 radio only when the subsystem number has the
 * width-limit bit.  Every other radio is reported at 160 MHz, and the family
 * rule of the caller decides its width.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/drv.c (the device information
 * table: the HR1 and HR2 lines and the Killer lines of subsystems 0x1651 and
 * 0x1652, which come last and so win; iwl_pci_find_dev_info, the search from
 * the end of the table) and iwl-config.h (IWL_SUBDEVICE_BW_LIM).
 */
uint16_t
drv_intel_wifi_device_radio_width_limit(
	uint16_t rf_type,
	uint16_t subdevice)
{
	/* Reports the full width for a radio the board does not limit. */
	if (rf_type != INTEL_WIFI_DEVICE_RF_HR1 &&
	    rf_type != INTEL_WIFI_DEVICE_RF_HR2) {
		return INTEL_WIFI_DEVICE_WIDTH_160_MHZ;
	}

	/* Reports the full width on the two Killer boards. */
	if (subdevice == INTEL_WIFI_DEVICE_SUBDEVICE_HR_KILLER_S ||
	    subdevice == INTEL_WIFI_DEVICE_SUBDEVICE_HR_KILLER_I) {
		return INTEL_WIFI_DEVICE_WIDTH_160_MHZ;
	}

	/* Limits an HR1 radio on every other board. */
	if (rf_type == INTEL_WIFI_DEVICE_RF_HR1)
		return INTEL_WIFI_DEVICE_WIDTH_80_MHZ;

	/* Limits an HR2 radio on a board with the width-limit bit. */
	if ((subdevice & INTEL_WIFI_DEVICE_SUBDEVICE_WIDTH_LIMITED) != 0U)
		return INTEL_WIFI_DEVICE_WIDTH_80_MHZ;

	/* Succeeded: an HR2 radio on any other board runs at full width. */
	return INTEL_WIFI_DEVICE_WIDTH_160_MHZ;
}

/*
 * Reports whether an error-table address of a family is one the driver reads:
 * 1 when it is, 0 when not.
 *
 * The AX210 family and the generations before it keep the table at or above
 * 0x400000; the Bz and Sc families place it at a lower address (an LMAC table
 * at 0x2f74a0 is valid there), so for them any aligned nonzero address is
 * read.  An address that is not a multiple of 4 is never read.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/dump.c (the error table is read from
 * the address the ALIVE gave, without a lower bound; a multiple of 4 and
 * nonzero are the only requirements).
 */
int
drv_intel_wifi_error_log_address_valid(
	uint8_t family,
	uint32_t address)
{
	/* Refuses an address that is zero or not a multiple of 4. */
	if (address == 0U || (address & 3U) != 0U)
		return 0;

	/* Reads any other address of the Bz and Sc families. */
	if (family == INTEL_WIFI_FAMILY_BZ || family == INTEL_WIFI_FAMILY_SC)
		return 1;

	/* Succeeded when the table lies at or above 0x400000. */
	if (address >= INTEL_WIFI_ERROR_LOG_MIN_ADDRESS)
		return 1;
	return 0;
}

/*
 * Reports whether a row takes a subsystem device number: 1 when it does, 0
 * when not.
 *
 * A row with a subsystem list takes only the numbers on the list; any other
 * row takes the one number in its subdevice field, or every number when that
 * field is the wildcard.
 */
static int
iwifi_device_subdevice_accepted(
	const struct intel_wifi_device *row,
	uint16_t subdevice)
{
	size_t index;

	/* Takes the subsystem numbers of the list, when the row has one. */
	if (row->subdevice_count > 0U) {
		/* A list that is missing takes nothing. */
		if (row->subdevices == NULL)
			return 0;

		/* Looks for the subsystem number on the list. */
		for (index = 0U;
		     index < row->subdevice_count;
		     index++) {
			if (row->subdevices[index] == subdevice)
				return 1;
		}

		/* The subsystem number is not on the list. */
		return 0;
	}

	/* A wildcard row takes every subsystem. */
	if (row->subdevice == INTEL_WIFI_ANY_SUBDEVICE)
		return 1;

	/* Any other row takes its own subsystem number only. */
	if (row->subdevice == subdevice)
		return 1;

	/* The subsystem number is another one. */
	return 0;
}

/*
 * Reports whether a variant takes a board: 1 when it does, 0 when not.
 *
 * It compares the identity of the board with the variant and looks at nothing
 * else, so it says nothing about whether the variant is enabled.
 */
static int
iwifi_variant_matches(
	const struct intel_wifi_variant *variant,
	uint8_t family,
	uint16_t mac_type,
	uint8_t mac_step,
	uint16_t rf_type,
	uint8_t rf_step)
{
	/* Refuses a variant of another family. */
	if (variant->family != family)
		return 0;

	/* Refuses a MAC type the variant does not serve. */
	if (mac_type != variant->mac_type &&
	    (variant->mac_type_alternate == 0U ||
	     mac_type != variant->mac_type_alternate)) {
		return 0;
	}

	/* Refuses another MAC step, unless the variant takes every step. */
	if (variant->mac_step != INTEL_WIFI_ANY_STEP &&
	    variant->mac_step != mac_step) {
		return 0;
	}

	/* Refuses another radio type. */
	if (variant->rf_type != rf_type)
		return 0;

	/* Refuses another radio step, unless the variant takes every step. */
	if (variant->rf_step != INTEL_WIFI_ANY_STEP &&
	    variant->rf_step != rf_step) {
		return 0;
	}

	/* The variant takes the board. */
	return 1;
}

/*
 * Searches a table of variants for the one a device takes.
 *
 * Only an enabled variant is a candidate, and the first one that takes the
 * board wins.
 */
static const struct intel_wifi_variant *
iwifi_variant_search(
	const struct intel_wifi_variant *table,
	size_t count,
	const struct intel_wifi_device *row,
	uint32_t hardware_revision,
	uint32_t cnv_id,
	uint32_t radio_identity)
{
	uint16_t mac_type;
	uint16_t rf_type;
	uint8_t mac_step;
	uint8_t rf_step;
	size_t index;
	int matches;

	/* Refuses a missing row and a row whose firmware is not a variant. */
	if (row == NULL || row->chooses_variant == 0U)
		return NULL;

	/* Refuses a radio with concurrent bands, which has no image. */
	if ((radio_identity & INTEL_WIFI_DEVICE_RADIO_CONCURRENT_BANDS) != 0U)
		return NULL;

	/* Reads the identity of the board out of its words. */
	mac_type = drv_intel_wifi_device_mac_type(hardware_revision);
	mac_step = drv_intel_wifi_device_mac_step(hardware_revision, cnv_id);
	rf_type = drv_intel_wifi_device_radio_type(radio_identity);
	rf_step = drv_intel_wifi_device_radio_step(radio_identity);

	/* Looks for the first enabled variant that takes the board. */
	for (index = 0U;
	     index < count;
	     index++) {
		if (table[index].enabled == 0U)
			continue;

		matches = iwifi_variant_matches(&table[index],
						row->family,
						mac_type,
						mac_step,
						rf_type,
						rf_step);
		if (matches != 0)
			return &table[index];
	}

	/* No variant takes the board. */
	return NULL;
}

/*
 * Names a MAC type for a firmware file: the name, or NULL for an unknown
 * type.
 *
 * *forced_step receives the step the name always carries, or
 * INTEL_WIFI_ANY_STEP when the file takes the device's own step.
 */
static const char *
iwifi_mac_name(
	uint16_t mac_type,
	uint8_t *forced_step)
{
	/* Most MACs name the step the device reports. */
	*forced_step = INTEL_WIFI_ANY_STEP;

	/* Names the MAC the way Linux names its firmware files. */
	switch (mac_type) {
	case INTEL_WIFI_DEVICE_MAC_SO:
	case INTEL_WIFI_DEVICE_MAC_SOF:
		*forced_step = INTEL_WIFI_DEVICE_STEP_A;
		return "so";
	case INTEL_WIFI_DEVICE_MAC_TY:
		*forced_step = INTEL_WIFI_DEVICE_STEP_A;
		return "ty";
	case INTEL_WIFI_DEVICE_MAC_MA:
		return "ma";
	case INTEL_WIFI_DEVICE_MAC_BZ:
	case INTEL_WIFI_DEVICE_MAC_BZ_W:
		return "bz";
	case INTEL_WIFI_DEVICE_MAC_GL:
		return "gl";
	case INTEL_WIFI_DEVICE_MAC_SC:
		return "sc";
	case INTEL_WIFI_DEVICE_MAC_SC2:
	case INTEL_WIFI_DEVICE_MAC_SC2F:
		return "sc2";
	case INTEL_WIFI_DEVICE_MAC_BR:
		return "br";
	case INTEL_WIFI_DEVICE_MAC_DR:
		return "dr";
	default:
		break;
	}

	/* The MAC type has no name. */
	return NULL;
}

/*
 * Names a radio type for a firmware file: the name, or NULL for an unknown
 * type.
 *
 * *forced_step receives the step the name always carries, or
 * INTEL_WIFI_ANY_STEP when the file takes the device's own step.
 */
static const char *
iwifi_rf_name(
	uint16_t rf_type,
	uint8_t *forced_step)
{
	/* Most radios name the step the device reports. */
	*forced_step = INTEL_WIFI_ANY_STEP;

	/* Names the radio the way Linux names its firmware files. */
	switch (rf_type) {
	case INTEL_WIFI_DEVICE_RF_JF1:
	case INTEL_WIFI_DEVICE_RF_JF2:
		*forced_step = INTEL_WIFI_DEVICE_STEP_B;
		return "jf";
	case INTEL_WIFI_DEVICE_RF_HR1:
	case INTEL_WIFI_DEVICE_RF_HR2:
		*forced_step = INTEL_WIFI_DEVICE_STEP_B;
		return "hr";
	case INTEL_WIFI_DEVICE_RF_GF:
		*forced_step = INTEL_WIFI_DEVICE_STEP_A;
		return "gf";
	case INTEL_WIFI_DEVICE_RF_FM:
		return "fm";
	case INTEL_WIFI_DEVICE_RF_WH:
		return "wh";
	case INTEL_WIFI_DEVICE_RF_PE:
		return "pe";
	default:
		break;
	}

	/* The radio type has no name. */
	return NULL;
}

/*
 * Writes a silicon step as the letter a firmware file name carries.
 *
 * Step 0 is a, the TC step is also a, and the Z step is z; the other steps
 * count up from a.  Only the four bits a step register holds are used.
 */
static char
iwifi_step_letter(
	uint8_t step)
{
	/* Keeps the four bits a step register holds. */
	step = (uint8_t)(step & INTEL_WIFI_DEVICE_MAC_STEP_MASK);

	/* The Z step is named z. */
	if (step == INTEL_WIFI_DEVICE_STEP_Z)
		return 'z';

	/* The TC step is named a. */
	if (step == INTEL_WIFI_DEVICE_STEP_TC)
		return 'a';

	/* Any other step counts up from a. */
	return (char)('a' + step);
}

/*
 * Judges what snprintf wrote into a name buffer: 0 when the text and its NUL
 * fit, ENOSPC when they did not.
 *
 * A text that did not fit leaves an empty string, never a cut-off name that
 * could be taken for a whole one.
 */
static int
iwifi_name_finish(
	char *buffer,
	size_t capacity,
	int length)
{
	/* Refuses a text the formatter could not measure. */
	if (length < 0) {
		if (capacity > 0U)
			buffer[0] = '\0';
		return ENOSPC;
	}

	/* Refuses a text that did not fit with its terminating NUL. */
	if ((size_t)length >= capacity) {
		if (capacity > 0U)
			buffer[0] = '\0';
		return ENOSPC;
	}

	/* Succeeded: the whole text and its NUL are in the buffer. */
	return 0;
}

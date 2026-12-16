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
 * The MAC types of the AX210 family and of the generations after it, as
 * bits 15:4 of the silicon revision register report them.
 *
 * - So and SoF (0x37, 0x43): the AX210 family's integrated MACs (the same
 *   values as INTEL_WIFI_SILICON_SO and INTEL_WIFI_SILICON_SOF).
 * - Ty (0x42): the AX210 card.  Ma (0x44): the Meteor Lake CNVi, run as an
 *   AX210-family device.
 * - Bz (0x46), Gl (0x47, the BE200 card) and Bz-W (0x4b): the Bz family.
 *   Bz-W takes the firmware of Bz.
 * - Sc (0x48), Sc2 (0x49) and Sc2F (0x4a): the Sc family.  Sc2F takes the
 *   firmware of Sc2.
 * - Br (0x4c) and Dr (0x4d): named only by the firmware-name rule of the
 *   attach log; no board variant serves them.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-config.h (IWL_CFG_MAC_TYPE_SO,
 * _SOF, _TY, _MA, _BZ, _GL, _SC, _SC2, _SC2F, _BZ_W, _BR and _DR) and
 * iwl-drv.c (iwl_drv_get_fwname_pre, the names of each MAC type).
 */
#define INTEL_WIFI_DEVICE_MAC_SO 0x37U
#define INTEL_WIFI_DEVICE_MAC_SOF 0x43U
#define INTEL_WIFI_DEVICE_MAC_TY 0x42U
#define INTEL_WIFI_DEVICE_MAC_MA 0x44U
#define INTEL_WIFI_DEVICE_MAC_BZ 0x46U
#define INTEL_WIFI_DEVICE_MAC_GL 0x47U
#define INTEL_WIFI_DEVICE_MAC_SC 0x48U
#define INTEL_WIFI_DEVICE_MAC_SC2 0x49U
#define INTEL_WIFI_DEVICE_MAC_SC2F 0x4aU
#define INTEL_WIFI_DEVICE_MAC_BZ_W 0x4bU
#define INTEL_WIFI_DEVICE_MAC_BR 0x4cU
#define INTEL_WIFI_DEVICE_MAC_DR 0x4dU

/*
 * The radio types, as bits 23:12 of the radio identity register report them.
 *
 * GF (0x10d, Garfield Peak; the same value as INTEL_WIFI_RADIO_GF), FM
 * (0x112) and WH (0x113) are the radios a board variant may name.  JF2, JF1,
 * HR2, HR1 and PE are named only by the firmware-name rule of the attach log.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-config.h (IWL_CFG_RF_TYPE_JF2,
 * _JF1, _HR2, _HR1, _GF, _FM, _WH and _PE).
 */
#define INTEL_WIFI_DEVICE_RF_JF2 0x105U
#define INTEL_WIFI_DEVICE_RF_JF1 0x108U
#define INTEL_WIFI_DEVICE_RF_HR2 0x10aU
#define INTEL_WIFI_DEVICE_RF_HR1 0x10cU
#define INTEL_WIFI_DEVICE_RF_GF 0x10dU
#define INTEL_WIFI_DEVICE_RF_FM 0x112U
#define INTEL_WIFI_DEVICE_RF_WH 0x113U
#define INTEL_WIFI_DEVICE_RF_PE 0x114U

/*
 * The step fields of the identity words.
 *
 * - The radio step is bits 11:8 of the radio identity register.
 * - The MAC step is bits 3:0 of the silicon revision register, from the
 *   8000 family on.
 * - On a Bz MAC the step is instead bits 27:24 of the CNVi auxiliary chip
 *   word, whose bits 11:0 are the product type; on the Bz-U product
 *   (0x930) an A step is taken as B.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (CSR_HW_RFID_STEP),
 * iwl-prph.h (CNVI_AUX_MISC_CHIP_MAC_STEP and
 * CNVI_AUX_MISC_CHIP_PROD_TYPE_BZ_U) and pcie/gen1_2/trans.c (get_crf_id and
 * the MAC step taken from hw_rev & 0xf).
 */
#define INTEL_WIFI_DEVICE_RADIO_STEP_MASK 0x00000f00U
#define INTEL_WIFI_DEVICE_RADIO_STEP_SHIFT 8U
#define INTEL_WIFI_DEVICE_MAC_STEP_MASK 0x0000000fU
#define INTEL_WIFI_DEVICE_CNV_MAC_STEP_MASK 0x0f000000U
#define INTEL_WIFI_DEVICE_CNV_MAC_STEP_SHIFT 24U
#define INTEL_WIFI_DEVICE_CNV_PRODUCT_MASK 0x00000fffU
#define INTEL_WIFI_DEVICE_CNV_PRODUCT_BZ_U 0x930U

/*
 * The silicon steps, and the wildcard of a step field.
 *
 * A step is named by the letter 'a' plus its value (0 is A, 1 is B, 2 is C).
 * The TC step (0xe) is named and matched as A; the Z step (0xf) is named z.
 * INTEL_WIFI_ANY_STEP is no step a device reports.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-csr.h (SILICON_A_STEP,
 * SILICON_B_STEP, SILICON_C_STEP, SILICON_TC_STEP and SILICON_Z_STEP) and
 * iwl-drv.c (iwl_drv_get_step).
 */
#define INTEL_WIFI_DEVICE_STEP_A 0U
#define INTEL_WIFI_DEVICE_STEP_B 1U
#define INTEL_WIFI_DEVICE_STEP_C 2U
#define INTEL_WIFI_DEVICE_STEP_TC 0xeU
#define INTEL_WIFI_DEVICE_STEP_Z 0xfU
#define INTEL_WIFI_ANY_STEP 0xffU

/*
 * The base of the four station-address words in the CSR space: the OTP
 * address at +0 and +4, the strap address at +8 and +0xc.  The AX210 family
 * keeps them at 0x380, the Bz and Sc families at 0x030.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/cfg/ax210.c, cfg/bz.c and cfg/sc.c
 * (mac_addr_from_csr of each MAC configuration) and iwl-csr.h (CSR_MAC_ADDR0_OTP, CSR_MAC_ADDR1_OTP,
 * CSR_MAC_ADDR0_STRAP and CSR_MAC_ADDR1_STRAP).
 */
#define INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_AX210 0x380U
#define INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_BZ 0x030U

/*
 * The size of a buffer that holds a firmware path or a firmware-name prefix
 * with its terminating NUL.
 *
 * The longest path a board variant names,
 * "intel/iwlwifi/iwlwifi-sc2-a0-wh-b0-c107.ucode", has 45 characters, and
 * the longest prefix the name rule writes,
 * "iwlwifi-unknown-mac-a0-unknown-rf4-a0", 37; 64 bytes hold either.
 */
#define INTEL_WIFI_DEVICE_FIRMWARE_NAME_MAX 64U

/*
 * The number of subsystem device numbers the row of PCI device 0xa840 takes.
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/drv.c (iwl_hw_card_ids, the 35
 * entries of device 0xA840).
 */
#define INTEL_WIFI_DEVICE_A840_SUBDEVICE_COUNT 35U

/*
 * The PCI subsystem device numbers that limit the channel width of an HR
 * radio, and the two widths drv_intel_wifi_device_radio_width_limit()
 * returns, in MHz.
 *
 * - SUBDEVICE_WIDTH_LIMITED: the subsystem bit that marks an HR2 board
 *   limited to 80 MHz.
 * - SUBDEVICE_HR_KILLER_S and _I: the two Killer boards whose HR radio runs
 *   at 160 MHz whatever the subsystem bit says.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-config.h (IWL_SUBDEVICE_BW_LIM) and
 * pcie/drv.c (iwl_dev_info_table, the HR RF lines and the Killer lines of
 * subsystems 0x1651 and 0x1652).
 */
#define INTEL_WIFI_DEVICE_SUBDEVICE_WIDTH_LIMITED 0x0200U
#define INTEL_WIFI_DEVICE_SUBDEVICE_HR_KILLER_S 0x1651U
#define INTEL_WIFI_DEVICE_SUBDEVICE_HR_KILLER_I 0x1652U
#define INTEL_WIFI_DEVICE_WIDTH_80_MHZ 80U
#define INTEL_WIFI_DEVICE_WIDTH_160_MHZ 160U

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

/* The lowest error-table address of the AX210 family and the generations before it. */
#define INTEL_WIFI_ERROR_LOG_MIN_ADDRESS 0x00400000U

/*
 * The device families of the table.
 *
 * AX210 covers the So, SoF, Ty and Ma MACs; BZ the Bz, Bz-W and Gl MACs; SC
 * the Sc, Sc2 and Sc2F MACs.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-config.h (enum iwl_device_family)
 * and cfg/ax210.c, cfg/bz.c and cfg/sc.c (the family of each MAC).
 */
enum intel_wifi_family {
	INTEL_WIFI_FAMILY_8000 = 1,
	INTEL_WIFI_FAMILY_9000 = 2,
	INTEL_WIFI_FAMILY_22000 = 3,
	INTEL_WIFI_FAMILY_AX210 = 4,
	INTEL_WIFI_FAMILY_BZ = 5,
	INTEL_WIFI_FAMILY_SC = 6
};

/*
 * Which register sequences the MMIO layer and the transport use for a row.
 *
 * AX210 is the context-information transport of the AX210 family; it is the
 * zero value, so a profile its callers or tests leave zero keeps meaning
 * AX210.  BZ is the context-information transport of the Bz and Sc families.
 * GEN1 is the 8000 and 9000 families, which the MMIO layer still recognises
 * by their family.
 */
enum intel_wifi_register_set {
	INTEL_WIFI_REGISTERS_AX210 = 0,
	INTEL_WIFI_REGISTERS_BZ = 1,
	INTEL_WIFI_REGISTERS_GEN1 = 2
};

/*
 * How a firmware file name ends after its prefix: "-<n>.ucode" (an API
 * number) or "-c<n>.ucode" (a core number).
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/iwl-drv.c (iwl_request_firmware, the
 * core-number names of the MLD images).
 */
enum intel_wifi_firmware_name_scheme {
	INTEL_WIFI_FIRMWARE_NAME_API = 0,
	INTEL_WIFI_FIRMWARE_NAME_CORE = 1
};

/*
 * Where a board's platform data (PNVM) comes from.
 *
 * NONE: the board has none.  FILE: a separate .pnvm file the variant names
 * (the AX210 family with a GF radio).  EMBEDDED: the PNVM payload record
 * (type 74) inside the firmware file (the Bz and Sc families).
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/pnvm.c (iwl_select_pnvm_source).
 */
enum intel_wifi_pnvm_source {
	INTEL_WIFI_PNVM_NONE = 0,
	INTEL_WIFI_PNVM_FILE = 1,
	INTEL_WIFI_PNVM_EMBEDDED = 2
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

	/*
	 * The register sequences of the row (enum intel_wifi_register_set):
	 * AX210 for the AX211 and Ma rows, BZ for the Bz, Gl and Sc rows, GEN1
	 * for the 8000 and 9000 rows.
	 */
	uint8_t register_set;

	/*
	 * 1 when the firmware is chosen from the board-variant table after the
	 * identity registers are read; the row's mac_type, mac_type_alternate,
	 * rf_type, firmware_prefix, api_min, api_max, pnvm_name and uses_pnvm
	 * are then unused and hold INTEL_WIFI_ANY, 0, INTEL_WIFI_ANY, NULL, 0,
	 * 0, NULL and 0.  0 when the row names its firmware itself.
	 */
	uint8_t chooses_variant;

	/*
	 * The base of the four station-address CSR words
	 * (INTEL_WIFI_DEVICE_MAC_ADDRESS_CSR_AX210 or _BZ), or 0 when the
	 * address is not read from CSR (8000 and 9000 rows).
	 */
	uint16_t mac_address_csr;

	/*
	 * The bytes of one receive completion descriptor: 32 for the AX210
	 * register set, 4 for the BZ set, 0 for GEN1 (no completion ring).
	 */
	uint16_t rx_completion_bytes;

	/*
	 * When subdevice_count is non-zero, the subsystem device numbers the
	 * row takes, with any subsystem vendor (the row's subdevice field is
	 * then INTEL_WIFI_ANY_SUBDEVICE); a static array that lives as long as
	 * the table.  NULL and 0 when the row's subdevice field decides alone.
	 */
	const uint16_t *subdevices;
	uint8_t subdevice_count;

	/* Zero keeps the row out of the match. */
	uint8_t enabled;
};

/*
 * A board variant: the MAC and radio a device reports, and the firmware the
 * package holds for them.
 *
 * A PCI row with chooses_variant set serves every board of its family; once
 * the identity registers are read, drv_intel_wifi_variant_find() picks the
 * variant, and the variant names the firmware image, its number and where
 * the PNVM comes from.  A variant lives in a static table for the whole life
 * of the driver and is never modified, so a controller keeps a pointer to it.
 *
 * - name: the marketing name, for the attach log.
 * - family: the enum intel_wifi_family of the PCI rows it serves.
 * - mac_type and mac_type_alternate: the MAC type (bits 15:4 of the silicon
 *   revision register) and a second MAC type that takes the same firmware,
 *   or 0 when there is none.
 * - mac_step: the normalised MAC step (drv_intel_wifi_device_mac_step()), or
 *   INTEL_WIFI_ANY_STEP.
 * - rf_type: the radio type (bits 23:12 of the radio identity register).  A
 *   radio with the concurrent-bands bit never matches a variant.
 * - rf_step: the normalised radio step (drv_intel_wifi_device_radio_step()),
 *   or INTEL_WIFI_ANY_STEP.
 * - firmware_prefix: the file name before the number, without directory,
 *   e.g. "iwlwifi-bz-b0-fm-c0".
 * - name_scheme and number: enum intel_wifi_firmware_name_scheme and the one
 *   API or core number the package holds (89, 100 or 107).
 * - pnvm_source: INTEL_WIFI_PNVM_FILE, INTEL_WIFI_PNVM_EMBEDDED or
 *   INTEL_WIFI_PNVM_NONE (a variant whose firmware takes no platform data:
 *   the AX210 family with an HR radio, and Bz with HR1); pnvm_name: the
 *   .pnvm file name without directory for FILE, NULL otherwise.
 * - enabled: zero keeps the variant out of the lookup.
 */
struct intel_wifi_variant {
	const char *name;
	uint8_t family;
	uint16_t mac_type;
	uint16_t mac_type_alternate;
	uint8_t mac_step;
	uint16_t rf_type;
	uint8_t rf_step;
	const char *firmware_prefix;
	uint8_t name_scheme;
	uint8_t number;
	uint8_t pnvm_source;
	const char *pnvm_name;
	uint8_t enabled;
};

/*
 * Finds the row of a PCI identity.
 *
 * Returns NULL when no enabled row matches.  The table is searched from its
 * last row, so a later row wins.  A row with a non-zero subdevice_count takes
 * only the subsystem device numbers of its list, with any subsystem vendor.
 */
const struct intel_wifi_device *drv_intel_wifi_device_match(uint16_t vendor, uint16_t device, uint16_t subvendor, uint16_t subdevice, uint8_t revision);

/*
 * Reports whether the silicon and radio identity registers belong to the row:
 * 1 when they do, 0 when not.  A row with chooses_variant set names MAC and
 * radio INTEL_WIFI_ANY, so it accepts every MAC and radio; the board variant
 * decides afterwards.
 */
int drv_intel_wifi_device_hardware_check(const struct intel_wifi_device *row, uint32_t hardware_revision, uint32_t radio_identity);

/* Extracts the MAC type from the silicon revision register. */
uint16_t drv_intel_wifi_device_mac_type(uint32_t hardware_revision);

/* Extracts the radio type from the radio identity register. */
uint16_t drv_intel_wifi_device_radio_type(uint32_t radio_identity);

/*
 * Reports whether a MAC type is one the firmware of a row or of a board
 * variant was built for.
 *
 * Input: row is the device row (NULL allowed); variant is the board variant
 * chosen for the device, or NULL before one is chosen or for a row that does
 * not choose one; mac_type is bits 15:4 of the silicon revision register, any
 * value.
 * Output: with a non-NULL variant, 1 when mac_type equals the variant's
 * mac_type or its non-zero mac_type_alternate.  With a NULL variant, the
 * row's rule: 1 when mac_type equals the row's mac_type or its non-zero
 * mac_type_alternate, or when the row's mac_type is INTEL_WIFI_ANY (so a row
 * with chooses_variant set takes every MAC here).  0 otherwise and for a NULL
 * row.
 * Preconditions: none.  Pure: reads only its arguments.
 * Errors: none (0 is the refusal).
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/drv.c
 * (iwl_dev_info_table, the MAC types of each configuration).
 * Untrusted input: any mac_type is compared, never used as an index.
 */
int drv_intel_wifi_device_mac_accepted(const struct intel_wifi_device *row, const struct intel_wifi_variant *variant, uint16_t mac_type);

/*
 * Reads the normalised MAC step of a device from its identity words.
 *
 * Input: hardware_revision is the silicon revision register (CSR 0x028);
 * cnv_id is the CNVi auxiliary chip word (0 when it was not read), any
 * values.
 * Output: for a Bz-W MAC (type 0x4b) INTEL_WIFI_DEVICE_STEP_B whatever the
 * words say.  For a Bz MAC (0x46) bits 27:24 of cnv_id, with an A step taken
 * as B when the product type (bits 11:0 of cnv_id) is
 * INTEL_WIFI_DEVICE_CNV_PRODUCT_BZ_U.  For any other MAC type bits 3:0 of
 * hardware_revision.  The TC step (0xe) is then returned as A; every other
 * value 0 to 0xf is returned as read.
 * Preconditions: none.  Pure.
 * Errors: none.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (get_crf_id and the MAC step of iwl_pci_gen1_2_probe) and iwl-drv.c
 * (iwl_drv_get_step).
 * Untrusted input: only masks and shifts; any word gives a value 0 to 0xf.
 */
uint8_t drv_intel_wifi_device_mac_step(uint32_t hardware_revision, uint32_t cnv_id);

/*
 * Reads the normalised radio step from the radio identity register.
 *
 * Input: radio_identity is CSR 0x09c, any value.
 * Output: bits 11:8, with the TC step (0xe) returned as A; a value 0 to 0xf.
 * Preconditions: none.  Pure.
 * Errors: none.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_HW_RFID_STEP) and iwl-drv.c (iwl_drv_get_step).
 * Untrusted input: only a mask and a shift.
 */
uint8_t drv_intel_wifi_device_radio_step(uint32_t radio_identity);

/*
 * Chooses the board variant of a device from its identity words.
 *
 * Input: row is the device row the PCI identity chose (NULL allowed);
 * hardware_revision, cnv_id and radio_identity are the identity words
 * (struct intel_wifi_mmio_identity), any values.
 * Output: the first enabled variant, in table order, whose family equals the
 * row's, whose mac_type or non-zero mac_type_alternate equals the MAC type,
 * whose mac_step is INTEL_WIFI_ANY_STEP or equals
 * drv_intel_wifi_device_mac_step(), whose rf_type equals the radio type and
 * whose rf_step is INTEL_WIFI_ANY_STEP or equals
 * drv_intel_wifi_device_radio_step().  NULL for a NULL row, a row with
 * chooses_variant 0, a radio with the concurrent-bands bit (bit 28), or no
 * such variant.
 * Preconditions: none.  Pure: reads only the static table.
 * Errors: none (NULL is the refusal).
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/drv.c
 * (iwl_dev_info_table and its lookup) and iwl-drv.c
 * (iwl_drv_get_fwname_pre).
 * Untrusted input: the words are only compared; the search is bounded by the
 * table's size.
 */
const struct intel_wifi_variant *drv_intel_wifi_variant_find(const struct intel_wifi_device *row, uint32_t hardware_revision, uint32_t cnv_id, uint32_t radio_identity);

/*
 * Writes the firmware-name prefix a board would need, for the attach log of
 * every board of a row that chooses a variant, supported or not.
 *
 * Input: hardware_revision and radio_identity are the identity words, any
 * values; mac_step is the value of drv_intel_wifi_device_mac_step(); buffer
 * receives the text (must not be NULL) and capacity is its size in bytes
 * (INTEL_WIFI_DEVICE_FIRMWARE_NAME_MAX is enough).
 * Output: 0 with buffer holding a NUL-terminated
 * "iwlwifi-<mac>-<mac step>0-<rf><4 when concurrent-bands>-<rf step>0".
 * mac: So and SoF "so" (step forced to a), Ty "ty" (a), Ma "ma", Bz and Bz-W
 * "bz", Gl "gl", Sc "sc", Sc2 and Sc2F "sc2", Br "br", Dr "dr".  rf: JF1 and
 * JF2 "jf" (step forced to b), HR1 and HR2 "hr" (b), GF "gf" (a), FM "fm",
 * WH "wh", PE "pe".  A step letter is 'a' plus the step for 0 to 13, "a" for
 * TC and "z" for Z.  Any other MAC type writes exactly "unknown-mac", and a
 * known MAC with any other radio type exactly "unknown-rf" (no "iwlwifi-"
 * and no steps).  On error buffer is left with nothing written at or past
 * capacity (an empty string when capacity is non-zero).
 * Preconditions: none.  Pure apart from writing buffer.
 * Errors: EINVAL for a NULL buffer; ENOSPC when the text and its NUL do not
 * fit in capacity.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/iwl-drv.c
 * (iwl_drv_get_fwname_pre and iwl_drv_get_step).
 * Untrusted input: every write is bounded by capacity; steps outside 0 to
 * 0xf cannot occur because the step fields are 4 bits wide.
 */
int drv_intel_wifi_device_firmware_prefix(uint32_t hardware_revision, uint8_t mac_step, uint32_t radio_identity, char *buffer, size_t capacity);

/*
 * Writes the firmware image path of a board variant, relative to the
 * firmware directory.
 *
 * Input: variant (must not be NULL, must have a firmware_prefix); buffer
 * (must not be NULL) and its capacity in bytes.
 * Output: 0 with buffer holding "intel/iwlwifi/" prefix "-" number ".ucode"
 * for INTEL_WIFI_FIRMWARE_NAME_API, or "intel/iwlwifi/" prefix "-c" number
 * ".ucode" for INTEL_WIFI_FIRMWARE_NAME_CORE, NUL-terminated, the number in
 * decimal.  On error nothing is written at or past capacity.
 * Preconditions: none.  Pure apart from writing buffer.
 * Errors: EINVAL for a NULL variant, a variant without prefix, an unknown
 * name_scheme or a NULL buffer; ENOSPC when the path and its NUL do not fit.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/iwl-drv.c
 * (iwl_request_firmware, the file names it builds).
 * Untrusted input: the variant is a static table entry; every write is
 * bounded by capacity.
 */
int drv_intel_wifi_variant_firmware_name(const struct intel_wifi_variant *variant, char *buffer, size_t capacity);

/*
 * Writes the PNVM file path of a board variant whose PNVM is a separate
 * file, relative to the firmware directory.
 *
 * Input: variant (must not be NULL); buffer (must not be NULL) and its
 * capacity in bytes.
 * Output: 0 with buffer holding "intel/iwlwifi/" pnvm_name, NUL-terminated,
 * when pnvm_source is INTEL_WIFI_PNVM_FILE.  On error nothing is written at
 * or past capacity.
 * Preconditions: none.  Pure apart from writing buffer.
 * Errors: EINVAL for a NULL variant, another pnvm_source, a NULL pnvm_name or
 * a NULL buffer; ENOSPC when the path and its NUL do not fit.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/pnvm.c
 * (iwl_pnvm_get_from_fs, the file name).
 * Untrusted input: every write is bounded by capacity.
 */
int drv_intel_wifi_variant_pnvm_name(const struct intel_wifi_variant *variant, char *buffer, size_t capacity);

/*
 * Reports the revision a device is driven with: the value written later as
 * the MAC id of the scratch area.
 *
 * Input: hardware_revision is the silicon revision register; mac_step is the
 * value of drv_intel_wifi_device_mac_step().
 * Output: hardware_revision | mac_step when the MAC type (bits 15:4) is Bz or
 * Bz-W (whose step is read from the CNVi word and lands in bits 3:0);
 * hardware_revision unchanged for any other MAC type.
 * Preconditions: none.  Pure.
 * Errors: none.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans.c
 * (get_crf_id, the step ORed into hw_rev) and pcie/ctxt-info-v2.c
 * (the scratch MAC id written from hw_rev).
 * Untrusted input: only bit operations.
 */
uint32_t drv_intel_wifi_device_effective_revision(uint32_t hardware_revision, uint8_t mac_step);

/*
 * Reports the widest channel the radio may use on this board, from the
 * radio type and the PCI subsystem device number.
 *
 * Input: rf_type is the radio type (bits 23:12 of the radio identity
 * register, drv_intel_wifi_device_radio_type()), any value; subdevice is the
 * PCI subsystem device number, any value.
 * Output: in MHz.  For INTEL_WIFI_DEVICE_RF_HR1 and INTEL_WIFI_DEVICE_RF_HR2:
 * INTEL_WIFI_DEVICE_WIDTH_160_MHZ when subdevice is
 * INTEL_WIFI_DEVICE_SUBDEVICE_HR_KILLER_S or _HR_KILLER_I; else
 * INTEL_WIFI_DEVICE_WIDTH_80_MHZ for HR1; else
 * INTEL_WIFI_DEVICE_WIDTH_80_MHZ for HR2 when
 * INTEL_WIFI_DEVICE_SUBDEVICE_WIDTH_LIMITED is set in subdevice; else
 * INTEL_WIFI_DEVICE_WIDTH_160_MHZ.  Every other radio type (GF, FM, WH,
 * INTEL_WIFI_ANY, an unknown value): INTEL_WIFI_DEVICE_WIDTH_160_MHZ (the
 * caller's family rule decides the width).
 * Preconditions: none.  Pure: reads only its arguments.
 * Errors: none (no error value).
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/pcie/drv.c
 * (iwl_pci_find_dev_info, which searches iwl_dev_info_table from its end and
 * takes the first match: the HR RF lines AX201 for HR2 without a limit,
 * AX101 for HR1 at 80 MHz and AX203 for HR2 with the limit bit at 80 MHz,
 * then the later Killer AX1650 lines of subsystems 0x1651 and 0x1652 for any
 * radio without a limit, which therefore win) and iwl-config.h
 * (IWL_SUBDEVICE_BW_LIM).
 * Untrusted input: both values are only compared and masked.
 */
uint16_t drv_intel_wifi_device_radio_width_limit(uint16_t rf_type, uint16_t subdevice);

/*
 * Reports whether the firmware error table of a family may be read at an
 * address.
 *
 * Input: family is an enum intel_wifi_family value (any other value is read
 * as the AX210 family's rule); address is the table's address with the
 * cache-control tag bits already cleared, any value.
 * Output: 1 when the address is a multiple of 4, is not 0 and, outside the
 * Bz and Sc families, is at least INTEL_WIFI_ERROR_LOG_MIN_ADDRESS; else 0.
 * Preconditions: none.  Pure: reads only its arguments.
 * Errors: none (no error value).
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/dump.c.
 * Untrusted input: the address is only compared and masked.
 */
int drv_intel_wifi_error_log_address_valid(uint8_t family, uint32_t address);

#endif

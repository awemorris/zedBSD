/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x device table.
 *
 * One row describes one chip of the family: its generation, the firmware
 * files it runs, where its rings and interrupt bits are and how its register
 * space is reached.  The rest of the driver reads everything that differs
 * between chips from the row and never compares device numbers.  The table
 * is constant data; rows a later stage has not brought up are present but
 * marked not enabled, so attach refuses them with a log line.
 */

#ifndef KERN_DRIVERS_MT792X_DEVICES_H
#define KERN_DRIVERS_MT792X_DEVICES_H

#include <stddef.h>
#include <stdint.h>

/*
 * The MediaTek PCI vendor number, and the second vendor of an MT7922 card.
 *
 * Values referenced: Linux 7.2 include/linux/pci_ids.h
 * (PCI_VENDOR_ID_MEDIATEK, PCI_VENDOR_ID_ITTIM).
 */
#define MT792X_PCI_VENDOR_MEDIATEK 0x14c3U
#define MT792X_PCI_VENDOR_SECOND 0x0b48U

/* A ring index that a chip does not use. */
#define MT792X_RING_NONE 0xffU

/* The longest log line drv_mt792x_devices_describe() writes, with its NUL. */
#define MT792X_DESCRIBE_MAX 256U

/* The two chip generations, which differ in descriptor and command formats. */
enum mt792x_gen {
	MT792X_GEN_CONNAC2 = 2,
	MT792X_GEN_CONNAC3 = 3
};

/* The chips of the family. */
enum mt792x_family {
	MT792X_FAMILY_MT7920 = 1,
	MT792X_FAMILY_MT7921 = 2,
	MT792X_FAMILY_MT7922 = 3,
	MT792X_FAMILY_MT7925 = 4,
	MT792X_FAMILY_MT7927 = 5
};

/* How the chip's Wi-Fi subsystem is reset (drv_mt792x_pci wfsys reset). */
enum mt792x_reset_kind {
	/* Clear and set bit 0 of wfsys_reset_register, wait for bit 4. */
	MT792X_RESET_WFSYS = 1,
	/*
	 * The MT7927 CBInfra sequence: pulse the WF subsystem reset, set the
	 * MCU own bit, wait for the ROM code to report idle.
	 */
	MT792X_RESET_COMBO_INFRA = 2
};

/*
 * How a chip numbers its hardware bands (the "band index" of DEV_INFO,
 * BSS_INFO, the scan request and TXD word 1, and the band field of RXD
 * word 1).
 *
 * SINGLE: one band, index 0 always (connac2).  AUTO: the index is
 * MT792X_BAND_INDEX_AUTO until a remain-on-channel grant names one, then
 * the grant's (MT7925).  DBDC: two bands run at once; 2.4 GHz is band 0
 * and 5 GHz band 1, and a grant's index replaces it (MT7927).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/main.c (mt7925_mac_link_bss_add, mt7925_assign_vif_chanctx),
 * mt7925/mcu.c (mt7925_mcu_roc_iter) and mt7925/mt7925.h
 * (mt7927_band_idx).
 */
enum mt792x_band_mode {
	MT792X_BAND_SINGLE = 0,
	MT792X_BAND_AUTO = 1,
	MT792X_BAND_DBDC = 2
};

/*
 * The band index that lets the firmware choose (MT792X_BAND_AUTO before a
 * grant).
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/main.c (mt7925_mac_link_bss_add, band_idx 0xff).
 */
#define MT792X_BAND_INDEX_AUTO 0xffU

/*
 * One fixed window of the logical register space.
 *
 * A logical address in [logical, logical + size] (the end included, as the
 * chip's reference driver does) is found at BAR offset bar + (address -
 * logical).
 */
struct mt792x_remap_window {
	uint32_t logical;
	uint32_t bar;
	uint32_t size;
};

/*
 * How one generation reaches its logical register space through BAR0.
 *
 * bar_size is the smallest BAR0 the layout fits (attach refuses a smaller
 * BAR); no translation yields an offset whose 4-byte access passes it.
 * Addresses below direct_limit are BAR offsets already.  Then the fixed
 * windows are searched in order.  Then, for an address inside one of the
 * l1_ranges ([start, end) pairs, an all-zero pair ends the list), the
 * address's bits 31:16 are written into the L1 remap register's field that
 * starts at bit l1_shift (16 bits wide) and the low 16 bits are read at
 * l1_window + low.  Connac3 also has an L2 remap (l2_register nonzero) for
 * every other address: the L1 field selects the L2 block whose base is
 * l2_window, l2_register (a BAR offset) receives the whole address, and the
 * word is read at l1_window (mt792x-remap.h).  l1_restore nonzero: every
 * remapped access, L1 or L2, puts the L1 remap register back to the value
 * it held before it, inside the same locked sequence (connac3), so it is
 * never cached.  The reference driver restores L1 before its next
 * translated access after an L1 access only; after an L2 access it writes
 * the saved L1 value into the L2 register and leaves L1 selecting the L2
 * block, which this driver does not copy.  The L2 register is only
 * written, never read or restored (the reference never reads it, and its
 * value matters only while the L1 field selects the L2 block).  Zero:
 * the L1 selection is cached and written only when it changes (connac2).
 * One instance is constant data owned by the device table.
 */
struct mt792x_remap_layout {
	uint32_t bar_size;
	uint32_t direct_limit;
	const struct mt792x_remap_window *windows;
	size_t window_count;
	uint32_t l1_register;
	uint32_t l1_window;
	uint8_t l1_shift;
	uint8_t reserved[3];
	uint32_t l1_ranges[3][2];
	uint32_t l2_register;
	uint32_t l2_window;
	uint8_t l1_restore;
	uint8_t reserved_restore[3];
};

/*
 * Where one chip's rings are and which interrupt bit each raises.
 *
 * Indexes are WFDMA0 ring numbers (MT792X_RING_NONE when absent); counts are
 * the descriptors this driver allocates; irq_* are masks (1U << bit) of the
 * host interrupt status and enable registers, 0 for an absent ring.  The
 * first prefetch_count entries of prefetch[] are written, in order, when
 * the DMA is enabled (register_offset is a logical register address).
 */
struct mt792x_ring_layout {
	uint8_t tx_data;
	uint8_t tx_mcu;
	uint8_t tx_fwdl;
	uint8_t rx_event;
	uint8_t rx_event2;
	uint8_t rx_data;
	uint8_t rx_data2;
	uint8_t prefetch_count;
	uint16_t tx_data_count;
	uint16_t tx_mcu_count;
	uint16_t tx_fwdl_count;
	uint16_t rx_event_count;
	uint16_t rx_event2_count;
	uint16_t rx_data_count;
	uint16_t rx_data2_count;
	uint16_t reserved;
	uint32_t irq_tx_data;
	uint32_t irq_tx_mcu;
	uint32_t irq_tx_fwdl;
	uint32_t irq_rx_event;
	uint32_t irq_rx_event2;
	uint32_t irq_rx_data;
	uint32_t irq_rx_data2;
	uint32_t irq_mcu_command;
	struct {
		uint32_t register_offset;
		uint32_t value;
	} prefetch[16];
};

/*
 * One firmware file a chip needs and the only bytes the driver accepts.
 *
 * path is relative to /lib/firmware/.  size and sha256 are the values the
 * firmware package verified; a row whose file
 * is not pinned yet has size 0, and loading it is refused.
 */
struct mt792x_firmware_file {
	const char *path;
	size_t size;
	uint8_t sha256[32];
};

/*
 * One chip of the family: a constant row of the device table.
 *
 * max_width_code (WLAN_LINK_WIDTH_*), ldpc and rx_stbc are what the radio
 * may advertise; the firmware's NIC capability answer can only narrow them.
 * band_mode is an enum mt792x_band_mode value (connac2 SINGLE, MT7925
 * AUTO, MT7927 DBDC).
 */
struct mt792x_device {
	enum mt792x_family family;
	enum mt792x_gen gen;
	uint16_t chip_id;
	uint8_t enabled;
	uint8_t max_width_code;
	uint8_t ldpc;
	uint8_t rx_stbc;
	uint8_t reserved[2];
	const char *name;
	enum mt792x_reset_kind reset_kind;
	uint32_t wfsys_reset_register;
	const struct mt792x_remap_layout *remap;
	struct mt792x_ring_layout rings;
	struct mt792x_firmware_file ram;
	struct mt792x_firmware_file patch;
	uint8_t band_mode;
	uint8_t reserved_band[3];
};

/*
 * What attach read from one function, for the log line.
 *
 * Filled by the PCI glue from config space and the chip ID registers.
 */
struct mt792x_identity {
	uint16_t segment;
	uint8_t bus;
	uint8_t device;
	uint8_t function;
	uint8_t revision;
	uint16_t vendor_id;
	uint16_t device_id;
	uint16_t subvendor_id;
	uint16_t subdevice_id;
	uint32_t chip_id_register;
	uint32_t hw_revision_register;
	uint32_t hw_bound_register;
};

/*
 * Finds the row a PCI function's vendor and device numbers name.
 *
 * Returns the row (enabled or not), or NULL when the pair is not a chip of
 * this family.  Pure.
 */
const struct mt792x_device *drv_mt792x_devices_lookup_pci(uint16_t vendor,
	uint16_t device);

/*
 * Chooses the row that describes the chip actually present.
 *
 * pci_row is the row drv_mt792x_devices_lookup_pci() returned.  The chip
 * number is the low 16 bits of chip_id_register; 0x7961 with bit 7 of
 * hw_bound_register set is an MT7920.  For any other row the row with that
 * chip number is chosen, so the chip ID register wins over the PCI number;
 * an MT7927 PCI row is kept whatever the register says (the reference driver
 * decides MT7927 from the PCI number).  *mismatch is set to 1 when the
 * chosen row is not pci_row and to 0 otherwise.
 *
 * Returns 0 with *result and *mismatch written; EINVAL when an argument is
 * NULL; ENODEV when the chip number is in no row (*result and *mismatch are
 * not written).
 */
int drv_mt792x_devices_resolve_chip(const struct mt792x_device *pci_row,
	uint32_t chip_id_register, uint32_t hw_bound_register,
	const struct mt792x_device **result, int *mismatch);

/*
 * Writes the attach log line for one function.
 *
 * Format (one line, no newline):
 *   "pci SSSS:BB:DD.F id VVVV:DDDD sub VVVV:DDDD rev RR chip 0xCCCC "
 *   "hwrev 0xHHHHHHHH family NAME gen connacG firmware PATH"
 * with " (pci row NAME)" appended when mismatch is nonzero.  chip is the
 * low 16 bits of chip_id_register.  The caller prefixes "mt792x: ".  The
 * unsupported-chip line is the caller's: "mt792x: pci SSSS:BB:DD.F chip
 * 0xCCCC not supported" or "... family NAME not enabled".  Hex digits are
 * lowercase.  Returns 0; EINVAL for a NULL argument; ENOBUFS when capacity
 * is smaller than the line and its NUL (buffer then holds an empty string
 * when capacity is nonzero).
 */
int drv_mt792x_devices_describe(const struct mt792x_device *row,
	const struct mt792x_identity *identity, const struct mt792x_device *pci_row,
	int mismatch, char *buffer, size_t capacity);

/*
 * The band index to use before any grant, for a channel of wlan_band
 * (WLAN_BAND_2GHZ or WLAN_BAND_5GHZ).
 *
 * SINGLE: 0.  AUTO: MT792X_BAND_INDEX_AUTO.  DBDC: 0 for 2.4 GHz, 1 for
 * 5 GHz.  Returns MT792X_BAND_INDEX_AUTO for NULL, an unknown band_mode
 * or (DBDC) an unknown wlan_band.  Pure.
 */
uint8_t drv_mt792x_devices_band_index(const struct mt792x_device *row,
	uint8_t wlan_band);

/*
 * The mask of hardware band indexes whose received frames belong to the
 * station (bit n for band n): 0x1 for SINGLE, 0x3 for AUTO and DBDC, 0
 * for NULL or an unknown band_mode.  AUTO accepts both bands because the
 * firmware chooses the hardware band (a scan or join with the automatic
 * band index may run on band 1); the reference driver does not filter
 * received frames by band.  Pure.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mac.c (mt7925_mac_fill_rx).
 */
uint32_t drv_mt792x_devices_rx_band_mask(const struct mt792x_device *row);

#endif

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
 * every other address, a two-register sequence that the connac3 stage adds;
 * until then such addresses are refused.  One instance is constant data
 * owned by the device table.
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

#endif

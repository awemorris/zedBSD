/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x device table and its lookup.
 *
 * Declared in mt792x-devices.h.  The table holds one row per chip of the
 * family; the register windows each generation uses are constant data owned
 * here and reached through the row.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/net/wlan-link.h>
#include <uapi/errno.h>

#include "mt792x-devices.h"
#include "mt792x-regs.h"

/*
 * The number the chip number register reads on every MT7921 and MT7920,
 * and the number an MT7920 is told apart from an MT7921 by.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7921/pci.c (mt7921_pci_probe).
 */
#define MT792X_CHIP_NUMBER_MT7961 0x7961U

/* The chip number of an MT7920, which the bound-option bit selects. */
#define MT792X_CHIP_NUMBER_MT7920 0x7920U

/* The part of a chip identification register that holds the chip number. */
#define MT792X_CHIP_NUMBER_MASK 0x0000ffffU

/*
 * The address of the Wi-Fi subsystem reset register of each generation.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7921/regs.h (MT_WFSYS_SW_RST_B) and
 * drivers/net/wireless/mediatek/mt76/mt7925/regs.h (MT_WFSYS_SW_RST_B).
 */
#define MT792X_WFSYS_RESET_CONNAC2 0x18000140U
#define MT792X_WFSYS_RESET_CONNAC3 0x7c000140U

/*
 * One PCI identification the driver binds and the chip row it names.
 *
 * The table of these is constant data; a function of this file reads it.
 */
struct mt792x_pci_id {
	uint16_t vendor;
	uint16_t device;
	enum mt792x_family family;
};

/*
 * The fixed register windows of connac2.
 *
 * Each row is the logical start, the BAR0 offset it maps to and the size;
 * an address is covered up to and including start + size.  The order is the
 * search order.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7921/pci.c (__mt7921_reg_addr, the
 * fixed_map table).
 */
static const struct mt792x_remap_window mt792x_windows_connac2[] = {
	{ 0x820d0000U, 0x00030000U, 0x00010000U },
	{ 0x820ed000U, 0x00024800U, 0x00000800U },
	{ 0x820e4000U, 0x00021000U, 0x00000400U },
	{ 0x820e7000U, 0x00021e00U, 0x00000200U },
	{ 0x820eb000U, 0x00024200U, 0x00000400U },
	{ 0x820e2000U, 0x00020800U, 0x00000400U },
	{ 0x820e3000U, 0x00020c00U, 0x00000400U },
	{ 0x820e5000U, 0x00021400U, 0x00000800U },
	{ 0x00400000U, 0x00080000U, 0x00010000U },
	{ 0x00410000U, 0x00090000U, 0x00010000U },
	{ 0x40000000U, 0x00070000U, 0x00010000U },
	{ 0x54000000U, 0x00002000U, 0x00001000U },
	{ 0x55000000U, 0x00003000U, 0x00001000U },
	{ 0x58000000U, 0x00006000U, 0x00001000U },
	{ 0x59000000U, 0x00007000U, 0x00001000U },
	{ 0x7c000000U, 0x000f0000U, 0x00010000U },
	{ 0x7c020000U, 0x000d0000U, 0x00010000U },
	{ 0x7c060000U, 0x000e0000U, 0x00010000U },
	{ 0x80020000U, 0x000b0000U, 0x00010000U },
	{ 0x81020000U, 0x000c0000U, 0x00010000U },
	{ 0x820c0000U, 0x00008000U, 0x00004000U },
	{ 0x820c8000U, 0x0000c000U, 0x00002000U },
	{ 0x820cc000U, 0x0000e000U, 0x00001000U },
	{ 0x820cd000U, 0x0000f000U, 0x00001000U },
	{ 0x74030000U, 0x00010000U, 0x00010000U },
	{ 0x820ce000U, 0x00021c00U, 0x00000200U },
	{ 0x820cf000U, 0x00022000U, 0x00001000U },
	{ 0x820e0000U, 0x00020000U, 0x00000400U },
	{ 0x820e1000U, 0x00020400U, 0x00000200U },
	{ 0x820e9000U, 0x00023400U, 0x00000200U },
	{ 0x820ea000U, 0x00024000U, 0x00000200U },
	{ 0x820ec000U, 0x00024600U, 0x00000200U },
	{ 0x820f0000U, 0x000a0000U, 0x00000400U },
	{ 0x820f1000U, 0x000a0600U, 0x00000200U },
	{ 0x820f2000U, 0x000a0800U, 0x00000400U },
	{ 0x820f3000U, 0x000a0c00U, 0x00000400U },
	{ 0x820f4000U, 0x000a1000U, 0x00000400U },
	{ 0x820f5000U, 0x000a1400U, 0x00000800U },
	{ 0x820f7000U, 0x000a1e00U, 0x00000200U },
	{ 0x820f9000U, 0x000a3400U, 0x00000200U },
	{ 0x820fa000U, 0x000a4000U, 0x00000200U },
	{ 0x820fb000U, 0x000a4200U, 0x00000400U },
	{ 0x820fc000U, 0x000a4600U, 0x00000200U },
	{ 0x820fd000U, 0x000a4800U, 0x00000800U },
};

/*
 * The fixed register windows of connac3, which cover more of the chip below
 * the larger direct limit.  The columns and the search order are the same.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7925/pci.c (__mt7925_reg_addr, the
 * fixed_map table).
 */
static const struct mt792x_remap_window mt792x_windows_connac3[] = {
	{ 0x830c0000U, 0x00000000U, 0x00001000U },
	{ 0x54000000U, 0x00002000U, 0x00001000U },
	{ 0x55000000U, 0x00003000U, 0x00001000U },
	{ 0x56000000U, 0x00004000U, 0x00001000U },
	{ 0x57000000U, 0x00005000U, 0x00001000U },
	{ 0x58000000U, 0x00006000U, 0x00001000U },
	{ 0x59000000U, 0x00007000U, 0x00001000U },
	{ 0x820c0000U, 0x00008000U, 0x00004000U },
	{ 0x820c8000U, 0x0000c000U, 0x00002000U },
	{ 0x820cc000U, 0x0000e000U, 0x00002000U },
	{ 0x74030000U, 0x00010000U, 0x00001000U },
	{ 0x820e0000U, 0x00020000U, 0x00000400U },
	{ 0x820e1000U, 0x00020400U, 0x00000200U },
	{ 0x820e2000U, 0x00020800U, 0x00000400U },
	{ 0x820e3000U, 0x00020c00U, 0x00000400U },
	{ 0x820e4000U, 0x00021000U, 0x00000400U },
	{ 0x820e5000U, 0x00021400U, 0x00000800U },
	{ 0x820ce000U, 0x00021c00U, 0x00000200U },
	{ 0x820e7000U, 0x00021e00U, 0x00000200U },
	{ 0x820cf000U, 0x00022000U, 0x00001000U },
	{ 0x820e9000U, 0x00023400U, 0x00000200U },
	{ 0x820ea000U, 0x00024000U, 0x00000200U },
	{ 0x820eb000U, 0x00024200U, 0x00000400U },
	{ 0x820ec000U, 0x00024600U, 0x00000200U },
	{ 0x820ed000U, 0x00024800U, 0x00000800U },
	{ 0x820ca000U, 0x00026000U, 0x00002000U },
	{ 0x820d0000U, 0x00030000U, 0x00010000U },
	{ 0x40000000U, 0x00070000U, 0x00010000U },
	{ 0x00400000U, 0x00080000U, 0x00010000U },
	{ 0x00410000U, 0x00090000U, 0x00010000U },
	{ 0x820f0000U, 0x000a0000U, 0x00000400U },
	{ 0x820f1000U, 0x000a0600U, 0x00000200U },
	{ 0x820f2000U, 0x000a0800U, 0x00000400U },
	{ 0x820f3000U, 0x000a0c00U, 0x00000400U },
	{ 0x820f4000U, 0x000a1000U, 0x00000400U },
	{ 0x820f5000U, 0x000a1400U, 0x00000800U },
	{ 0x820f7000U, 0x000a1e00U, 0x00000200U },
	{ 0x820f9000U, 0x000a3400U, 0x00000200U },
	{ 0x820fa000U, 0x000a4000U, 0x00000200U },
	{ 0x820fb000U, 0x000a4200U, 0x00000400U },
	{ 0x820fc000U, 0x000a4600U, 0x00000200U },
	{ 0x820fd000U, 0x000a4800U, 0x00000800U },
	{ 0x820c4000U, 0x000a8000U, 0x00004000U },
	{ 0x820b0000U, 0x000ae000U, 0x00001000U },
	{ 0x80020000U, 0x000b0000U, 0x00010000U },
	{ 0x81020000U, 0x000c0000U, 0x00010000U },
	{ 0x7c020000U, 0x000d0000U, 0x00010000U },
	{ 0x7c060000U, 0x000e0000U, 0x00010000U },
	{ 0x7c000000U, 0x000f0000U, 0x00010000U },
	{ 0x70020000U, 0x001f0000U, 0x00010000U },
	{ 0x7c500000U, 0x00060000U, 0x02000000U },
};

/*
 * How connac2 reaches its logical register space through BAR0.
 *
 * The first 1 MiB is direct.  The L1 remap register holds address bits 31:16
 * in its low 16 bits and opens the window at 0x40000; the three L1 ranges
 * are the blocks of the chip that only that window reaches.  Connac2 has no
 * L2 remap.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7921/pci.c (__mt7921_reg_addr, the
 * direct limit and the three L1 ranges), mt7921/regs.h (MT_HIF_REMAP_L1,
 * MT_HIF_REMAP_L1_MASK, MT_HIF_REMAP_BASE_L1) and mt7921/mt7921.h
 * (mt7921_reg_map_l1).
 */
static const struct mt792x_remap_layout mt792x_remap_connac2 = {
	/* bar_size, direct_limit */
	0x00100000U,
	0x00100000U,
	/* windows, window_count */
	mt792x_windows_connac2,
	sizeof(mt792x_windows_connac2) / sizeof(mt792x_windows_connac2[0]),
	/* l1_register, l1_window, l1_shift, reserved */
	MT792X_REG_REMAP_L1,
	MT792X_REMAP_L1_WINDOW,
	0U,
	{ 0U, 0U, 0U },
	/* l1_ranges */
	{
		{ 0x18000000U, 0x18c00000U },
		{ 0x70000000U, 0x78000000U },
		{ 0x7c000000U, 0x7c400000U }
	},
	/* l2_register, l2_window */
	0U,
	0U,
	/* l1_restore, reserved_restore */
	0U,
	{ 0U, 0U, 0U }
};

/*
 * How connac3 reaches its logical register space through BAR0.
 *
 * The first 2 MiB is direct.  The L1 remap register holds address bits
 * 31:16 in its high 16 bits and opens the window at 0x130000; the L1 ranges
 * are the same as connac2's.  Every other address goes through the L2 remap
 * register (mt792x-remap.h).
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7925/pci.c (__mt7925_reg_addr,
 * mt7925_reg_map_l1, mt7925_reg_map_l2) and mt7925/regs.h
 * (MT_HIF_REMAP_L1, MT_HIF_REMAP_L1_MASK, MT_HIF_REMAP_BASE_L1,
 * MT_HIF_REMAP_L2, MT_HIF_REMAP_BASE_L2).
 */
static const struct mt792x_remap_layout mt792x_remap_connac3 = {
	/* bar_size, direct_limit */
	0x00200000U,
	0x00200000U,
	/* windows, window_count */
	mt792x_windows_connac3,
	sizeof(mt792x_windows_connac3) / sizeof(mt792x_windows_connac3[0]),
	/* l1_register, l1_window, l1_shift, reserved */
	MT792X_REG_REMAP_L1_CONNAC3,
	MT792X_REMAP_L1_WINDOW_CONNAC3,
	16U,
	{ 0U, 0U, 0U },
	/* l1_ranges */
	{
		{ 0x18000000U, 0x18c00000U },
		{ 0x70000000U, 0x78000000U },
		{ 0x7c000000U, 0x7c400000U }
	},
	/* l2_register, l2_window */
	MT792X_REG_REMAP_L2_CONNAC3,
	MT792X_REMAP_L2_BASE_CONNAC3,
	/* l1_restore, reserved_restore */
	1U,
	{ 0U, 0U, 0U }
};

/*
 * The PCI identifications the driver binds.
 *
 * The second vendor number only appears with the MT7922.  A pair not listed
 * here is not a chip of the family.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7921/pci.c (mt7921_pci_device_table),
 * drivers/net/wireless/mediatek/mt76/mt7925/pci.c (mt7925_pci_device_table)
 * and include/linux/pci_ids.h (PCI_VENDOR_ID_MEDIATEK, PCI_VENDOR_ID_ITTIM).
 */
static const struct mt792x_pci_id mt792x_pci_ids[] = {
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x7961U, MT792X_FAMILY_MT7921 },
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x0608U, MT792X_FAMILY_MT7921 },
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x7922U, MT792X_FAMILY_MT7922 },
	{ MT792X_PCI_VENDOR_SECOND, 0x7922U, MT792X_FAMILY_MT7922 },
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x0616U, MT792X_FAMILY_MT7922 },
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x7920U, MT792X_FAMILY_MT7920 },
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x7925U, MT792X_FAMILY_MT7925 },
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x0717U, MT792X_FAMILY_MT7925 },
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x7927U, MT792X_FAMILY_MT7927 },
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x6639U, MT792X_FAMILY_MT7927 },
	{ MT792X_PCI_VENDOR_MEDIATEK, 0x0738U, MT792X_FAMILY_MT7927 }
};

/*
 * The ring layout every connac2 chip shares.
 *
 * Rings: data TX 0, MCU TX 17, firmware download TX 16, event RX 0 (before
 * the firmware starts), event RX 4 (after it starts, which also carries the
 * transmit completions) and data RX 2.  The interrupt bits are those of the
 * host status register.  The descriptor counts are smaller than the
 * reference driver's because one station and one flow are the target.  The
 * prefetch list is written in order when the DMA is enabled: five RX rings
 * followed by nine TX rings, all of depth 4, each buffer base 0x40 after the
 * last.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7921/mt7921.h (enum mt7921_txq_id,
 * enum mt7921_rxq_id), mt7921/regs.h (HOST_*_DONE_INT_ENA bits,
 * MT_INT_RX_DONE_*, MT_INT_TX_DONE_*), mt792x_regs.h (MCU2HOST_SW_INT_ENA,
 * MT_WFDMA0_TX_RINGn_EXT_CTRL, MT_WFDMA0_RX_RINGn_EXT_CTRL) and
 * mt792x_dma.c (mt792x_dma_prefetch, the default branch).
 */
#define MT792X_RINGS_CONNAC2 \
	{ \
		/* tx_data, tx_mcu, tx_fwdl */ \
		0U, 17U, 16U, \
		/* rx_event, rx_event2, rx_data, rx_data2 */ \
		0U, 4U, 2U, MT792X_RING_NONE, \
		/* prefetch_count */ \
		14U, \
		/* tx_data, tx_mcu, tx_fwdl descriptor counts */ \
		256U, 64U, 32U, \
		/* rx_event, rx_event2, rx_data, rx_data2 descriptor counts */ \
		8U, 128U, 256U, 0U, \
		/* reserved */ \
		0U, \
		/* irq: tx_data, tx_mcu, tx_fwdl */ \
		(1U << 4), (1U << 27), (1U << 26), \
		/* irq: rx_event, rx_event2, rx_data, rx_data2 */ \
		(1U << 0), (1U << 22), (1U << 2), 0U, \
		/* irq: mcu_command */ \
		(1U << 29), \
		/* prefetch: register, value (base in bits 31:16, depth below) */ \
		{ \
			{ MT792X_REG_RX_RING_PREFETCH(0U), 0x00000004U }, \
			{ MT792X_REG_RX_RING_PREFETCH(2U), 0x00400004U }, \
			{ MT792X_REG_RX_RING_PREFETCH(3U), 0x00800004U }, \
			{ MT792X_REG_RX_RING_PREFETCH(4U), 0x00c00004U }, \
			{ MT792X_REG_RX_RING_PREFETCH(5U), 0x01000004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(0U), 0x01400004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(1U), 0x01800004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(2U), 0x01c00004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(3U), 0x02000004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(4U), 0x02400004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(5U), 0x02800004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(6U), 0x02c00004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(16U), 0x03400004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(17U), 0x03800004U }, \
			{ 0U, 0U }, \
			{ 0U, 0U } \
		} \
	}

/*
 * The MT7925's ring layout.
 *
 * Rings: data TX 0, MCU TX 15, firmware download TX 16, event RX 0 (which
 * also carries the transmit completions) and data RX 2; there is no second
 * event ring.  The MCU TX ring raises two interrupt bits.  The prefetch list
 * is four RX rings of depth 4, four TX data rings of depth 16 and the MCU and
 * firmware download rings of depth 4.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7925/mt7925.h (enum mt7925_txq_id,
 * enum mt7925_rxq_id), mt7925/regs.h (MT_INT_TX_DONE_MCU_WM,
 * MT_INT_TX_DONE_FWDL), mt7925/pci.c (irq_map) and mt792x_dma.c
 * (mt7925_dma_prefetch_setup).
 */
#define MT792X_RINGS_MT7925 \
	{ \
		/* tx_data, tx_mcu, tx_fwdl */ \
		0U, 15U, 16U, \
		/* rx_event, rx_event2, rx_data, rx_data2 */ \
		0U, MT792X_RING_NONE, 2U, MT792X_RING_NONE, \
		/* prefetch_count */ \
		10U, \
		/* tx_data, tx_mcu, tx_fwdl descriptor counts */ \
		256U, 64U, 32U, \
		/* rx_event, rx_event2, rx_data, rx_data2 descriptor counts */ \
		128U, 0U, 256U, 0U, \
		/* reserved */ \
		0U, \
		/* irq: tx_data, tx_mcu, tx_fwdl */ \
		(1U << 4), ((1U << 25) | (1U << 27)), (1U << 26), \
		/* irq: rx_event, rx_event2, rx_data, rx_data2 */ \
		(1U << 0), 0U, (1U << 2), 0U, \
		/* irq: mcu_command */ \
		(1U << 29), \
		/* prefetch: register, value (base in bits 31:16, depth below) */ \
		{ \
			{ MT792X_REG_RX_RING_PREFETCH(0U), 0x00000004U }, \
			{ MT792X_REG_RX_RING_PREFETCH(1U), 0x00400004U }, \
			{ MT792X_REG_RX_RING_PREFETCH(2U), 0x00800004U }, \
			{ MT792X_REG_RX_RING_PREFETCH(3U), 0x00c00004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(0U), 0x01000010U }, \
			{ MT792X_REG_TX_RING_PREFETCH(1U), 0x02000010U }, \
			{ MT792X_REG_TX_RING_PREFETCH(2U), 0x03000010U }, \
			{ MT792X_REG_TX_RING_PREFETCH(3U), 0x04000010U }, \
			{ MT792X_REG_TX_RING_PREFETCH(15U), 0x05000004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(16U), 0x05400004U }, \
			{ 0U, 0U }, \
			{ 0U, 0U }, \
			{ 0U, 0U }, \
			{ 0U, 0U }, \
			{ 0U, 0U }, \
			{ 0U, 0U } \
		} \
	}

/*
 * The MT7927's ring layout.
 *
 * Rings: data TX 0, MCU TX 15, firmware download TX 16, event RX 6, data RX 4
 * and a second data RX ring 7 that carries the transmit completions.  The
 * receive interrupt bits are 12, 14 and 15; the device table keeps them per
 * ring so they never overlap the transmit bits.  The prefetch list begins
 * with the four shared configuration registers, whose values are fixed,
 * then the six ring registers.  The control register the reference driver
 * writes back with its own value is not listed, because a list of constant
 * values cannot express it.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7925/mt7925.h (enum mt7927_txq_id,
 * enum mt7927_rxq_id), mt7925/pci.c (mt7927_irq_map, mt7927_dma_layout),
 * mt792x_regs.h (MT7927_RX_DONE_INT_ENA4, MT7927_RX_DONE_INT_ENA6,
 * MT7927_RX_DONE_INT_ENA7) and mt792x_dma.c (mt7927_dma_prefetch_setup).
 */
#define MT792X_RINGS_MT7927 \
	{ \
		/* tx_data, tx_mcu, tx_fwdl */ \
		0U, 15U, 16U, \
		/* rx_event, rx_event2, rx_data, rx_data2 */ \
		6U, MT792X_RING_NONE, 4U, 7U, \
		/* prefetch_count */ \
		10U, \
		/* tx_data, tx_mcu, tx_fwdl descriptor counts */ \
		256U, 64U, 32U, \
		/* rx_event, rx_event2, rx_data, rx_data2 descriptor counts */ \
		128U, 0U, 256U, 128U, \
		/* reserved */ \
		0U, \
		/* irq: tx_data, tx_mcu, tx_fwdl */ \
		(1U << 4), ((1U << 25) | (1U << 27)), (1U << 26), \
		/* irq: rx_event, rx_event2, rx_data, rx_data2 */ \
		(1U << 14), 0U, (1U << 12), (1U << 15), \
		/* irq: mcu_command */ \
		(1U << 29), \
		/* prefetch: register, value */ \
		{ \
			{ MT792X_REG_PREFETCH_CONFIG0, 0x00660077U }, \
			{ MT792X_REG_PREFETCH_CONFIG1, 0x00001100U }, \
			{ MT792X_REG_PREFETCH_CONFIG2, 0x0030004fU }, \
			{ MT792X_REG_PREFETCH_CONFIG3, 0x00542200U }, \
			{ MT792X_REG_RX_RING_PREFETCH(4U), 0x00000008U }, \
			{ MT792X_REG_RX_RING_PREFETCH(6U), 0x00800008U }, \
			{ MT792X_REG_RX_RING_PREFETCH(7U), 0x01000004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(16U), 0x01400004U }, \
			{ MT792X_REG_TX_RING_PREFETCH(15U), 0x01800010U }, \
			{ MT792X_REG_TX_RING_PREFETCH(0U), 0x02800004U }, \
			{ 0U, 0U }, \
			{ 0U, 0U }, \
			{ 0U, 0U }, \
			{ 0U, 0U }, \
			{ 0U, 0U }, \
			{ 0U, 0U } \
		} \
	}

/*
 * The device table, one row per chip of the family.
 *
 * Rows are searched by family and by chip number.  Only the connac2 rows are
 * enabled; the MT7927 row carries a firmware size of zero (its files are
 * not pinned), and loading a row with size zero is refused.  The sizes and
 * SHA-256 digests of the other rows are those of the files of the
 * linux-firmware release 20260410 that the firmware package installs.
 * Every row advertises LDPC and one-stream receive STBC; the firmware's
 * answer can only narrow them.  The widest channel a row may advertise is
 * 80 MHz for the MT7920 and MT7921 and 160 MHz for the others.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x.h (the MT792x firmware and patch
 * names), mt7921/init.c (mt7921_register_device, the HT and VHT capability
 * bits and the 160 MHz bit that only MT7922 sets), mt7925/init.c
 * (mt7925_register_device, the same bits), mac80211.c (mt76_init_sband, the
 * receive STBC bits), mt792x_dma.c (mt792x_wfsys_reset_default and
 * mt7927_wfsys_reset, which reset register or sequence each generation
 * uses).
 */
static const struct mt792x_device mt792x_devices[] = {
	/* The MT7920: connac2, 80 MHz, firmware 1a of the MT7961 family. */
	{
		MT792X_FAMILY_MT7920,
		MT792X_GEN_CONNAC2,
		(uint16_t)MT792X_CHIP_NUMBER_MT7920,
		1U,
		(uint8_t)WLAN_LINK_WIDTH_80,
		1U,
		1U,
		{ 0U, 0U },
		"MT7920",
		MT792X_RESET_WFSYS,
		MT792X_WFSYS_RESET_CONNAC2,
		&mt792x_remap_connac2,
		MT792X_RINGS_CONNAC2,
		{
			"mediatek/WIFI_RAM_CODE_MT7961_1a.bin",
			802808U,
			{
				0x3eU, 0xdeU, 0xc7U, 0x4fU, 0xfeU, 0x34U, 0x1bU, 0x91U,
				0x7eU, 0x7fU, 0xa4U, 0xddU, 0xb2U, 0xb6U, 0x88U, 0x51U,
				0x41U, 0x1fU, 0x24U, 0x16U, 0x55U, 0x5fU, 0x10U, 0x61U,
				0x9aU, 0x59U, 0x00U, 0xfaU, 0x4bU, 0x14U, 0x1eU, 0x6cU
			}
		},
		{
			"mediatek/WIFI_MT7961_patch_mcu_1a_2_hdr.bin",
			100384U,
			{
				0xa7U, 0x66U, 0xc4U, 0xe3U, 0x98U, 0x15U, 0xe5U, 0x54U,
				0xc8U, 0x0cU, 0xe5U, 0xb1U, 0x59U, 0x60U, 0x95U, 0xffU,
				0x28U, 0x3aU, 0x60U, 0xdbU, 0x93U, 0x35U, 0x66U, 0x79U,
				0xfeU, 0xcdU, 0x64U, 0x94U, 0xf7U, 0x1cU, 0xeeU, 0x23U
			}
		},
		(uint8_t)MT792X_BAND_SINGLE,
		{ 0U, 0U, 0U }
	},
	/* The MT7921: connac2, 80 MHz. */
	{
		MT792X_FAMILY_MT7921,
		MT792X_GEN_CONNAC2,
		(uint16_t)MT792X_CHIP_NUMBER_MT7961,
		1U,
		(uint8_t)WLAN_LINK_WIDTH_80,
		1U,
		1U,
		{ 0U, 0U },
		"MT7921",
		MT792X_RESET_WFSYS,
		MT792X_WFSYS_RESET_CONNAC2,
		&mt792x_remap_connac2,
		MT792X_RINGS_CONNAC2,
		{
			"mediatek/WIFI_RAM_CODE_MT7961_1.bin",
			792036U,
			{
				0xb9U, 0x42U, 0x17U, 0xa9U, 0x51U, 0x51U, 0x8aU, 0x9cU,
				0x14U, 0x09U, 0x57U, 0x65U, 0xf3U, 0x67U, 0xbcU, 0x5dU,
				0xd7U, 0x69U, 0x8fU, 0x2dU, 0xc0U, 0x33U, 0x94U, 0x1dU,
				0x6fU, 0x18U, 0xfcU, 0x2eU, 0xbdU, 0x6aU, 0x2aU, 0xb9U
			}
		},
		{
			"mediatek/WIFI_MT7961_patch_mcu_1_2_hdr.bin",
			92192U,
			{
				0xa2U, 0x76U, 0xc0U, 0x6cU, 0x2bU, 0x77U, 0x2aU, 0xdbU,
				0x50U, 0xb8U, 0x66U, 0x39U, 0xd3U, 0x3cU, 0x82U, 0x82U,
				0x4fU, 0xf4U, 0xc2U, 0x1dU, 0x61U, 0x7fU, 0xebU, 0x78U,
				0xcaU, 0xeaU, 0x74U, 0xc0U, 0x40U, 0xb8U, 0x73U, 0xf6U
			}
		},
		(uint8_t)MT792X_BAND_SINGLE,
		{ 0U, 0U, 0U }
	},
	/* The MT7922: connac2, 160 MHz. */
	{
		MT792X_FAMILY_MT7922,
		MT792X_GEN_CONNAC2,
		0x7922U,
		1U,
		(uint8_t)WLAN_LINK_WIDTH_160,
		1U,
		1U,
		{ 0U, 0U },
		"MT7922",
		MT792X_RESET_WFSYS,
		MT792X_WFSYS_RESET_CONNAC2,
		&mt792x_remap_connac2,
		MT792X_RINGS_CONNAC2,
		{
			"mediatek/WIFI_RAM_CODE_MT7922_1.bin",
			1003092U,
			{
				0x12U, 0x26U, 0xf5U, 0xb3U, 0x05U, 0x31U, 0xb2U, 0xf0U,
				0x27U, 0x89U, 0x7aU, 0x4aU, 0x49U, 0x9fU, 0xb7U, 0x7cU,
				0x31U, 0xf4U, 0xa3U, 0x90U, 0x25U, 0xc9U, 0x8eU, 0x5aU,
				0x98U, 0x96U, 0x76U, 0x9aU, 0xaaU, 0x78U, 0x1fU, 0xdaU
			}
		},
		{
			"mediatek/WIFI_MT7922_patch_mcu_1_1_hdr.bin",
			137632U,
			{
				0x6dU, 0x04U, 0x98U, 0x8fU, 0x5fU, 0x44U, 0xfcU, 0x41U,
				0xe9U, 0x40U, 0x4aU, 0x49U, 0x22U, 0x91U, 0xa7U, 0xa5U,
				0x19U, 0xb3U, 0x8eU, 0x6aU, 0xeaU, 0x63U, 0x69U, 0xb2U,
				0xf9U, 0x39U, 0xcdU, 0x0cU, 0x70U, 0x76U, 0x5fU, 0x5aU
			}
		},
		(uint8_t)MT792X_BAND_SINGLE,
		{ 0U, 0U, 0U }
	},
	/* The MT7925: connac3, 160 MHz, disabled. */
	{
		MT792X_FAMILY_MT7925,
		MT792X_GEN_CONNAC3,
		0x7925U,
		0U,
		(uint8_t)WLAN_LINK_WIDTH_160,
		1U,
		1U,
		{ 0U, 0U },
		"MT7925",
		MT792X_RESET_WFSYS,
		MT792X_WFSYS_RESET_CONNAC3,
		&mt792x_remap_connac3,
		MT792X_RINGS_MT7925,
		{
			"mediatek/mt7925/WIFI_RAM_CODE_MT7925_1_1.bin",
			1246968U,
			{
				0xf1U, 0x56U, 0xcaU, 0x10U, 0x08U, 0xbcU, 0x1fU, 0x37U,
				0xc1U, 0x10U, 0xe3U, 0x02U, 0x84U, 0x50U, 0x81U, 0x9fU,
				0x3eU, 0x6fU, 0x52U, 0x26U, 0xd4U, 0xc5U, 0x7aU, 0x36U,
				0x58U, 0x2dU, 0xc9U, 0x5cU, 0x5aU, 0x21U, 0x45U, 0x1dU
			}
		},
		{
			"mediatek/mt7925/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin",
			197792U,
			{
				0x8bU, 0x68U, 0xc7U, 0x3dU, 0x37U, 0x5cU, 0xffU, 0x6dU,
				0xc2U, 0x1aU, 0x2dU, 0xd2U, 0xf2U, 0x9dU, 0x6fU, 0x36U,
				0x33U, 0xe8U, 0xa2U, 0xb0U, 0x87U, 0x52U, 0x55U, 0xc9U,
				0x15U, 0x86U, 0x60U, 0xfaU, 0xd3U, 0xabU, 0xeeU, 0xb3U
			}
		},
		(uint8_t)MT792X_BAND_AUTO,
		{ 0U, 0U, 0U }
	},
	/*
	 * The MT7927: connac3, advertised at 160 MHz although the chip reaches
	 * 320, disabled.  Its reset is the combined infrastructure sequence,
	 * which has no single reset register, so the register field is zero.
	 */
	{
		MT792X_FAMILY_MT7927,
		MT792X_GEN_CONNAC3,
		0x7927U,
		0U,
		(uint8_t)WLAN_LINK_WIDTH_160,
		1U,
		1U,
		{ 0U, 0U },
		"MT7927",
		MT792X_RESET_COMBO_INFRA,
		0U,
		&mt792x_remap_connac3,
		MT792X_RINGS_MT7927,
		{ "mediatek/mt7927/WIFI_RAM_CODE_MT6639_2_1.bin", 0U, { 0U } },
		{ "mediatek/mt7927/WIFI_MT6639_PATCH_MCU_2_1_hdr.bin", 0U, { 0U } },
		(uint8_t)MT792X_BAND_DBDC,
		{ 0U, 0U, 0U }
	}
};

static const struct mt792x_device *devices_row_by_family(enum mt792x_family family);
static const struct mt792x_device *devices_row_by_chip(uint16_t chip);
static int describe_fail(char *buffer, size_t capacity);

/*
 * Finds the row a PCI function's vendor and device numbers name.
 *
 * It returns NULL when the pair is not in the table of identifications.
 */
const struct mt792x_device *
drv_mt792x_devices_lookup_pci(
	uint16_t vendor,
	uint16_t device)
{
	const struct mt792x_device *row;
	size_t count;
	size_t i;

	/* Searches the identifications for the vendor and device pair. */
	count = sizeof(mt792x_pci_ids) / sizeof(mt792x_pci_ids[0]);
	for (i = 0; i < count; i++) {
		if (mt792x_pci_ids[i].vendor != vendor)
			continue;

		if (mt792x_pci_ids[i].device != device)
			continue;

		/* Finds the row the identification names. */
		row = devices_row_by_family(mt792x_pci_ids[i].family);

		/* Succeeded: the row, or NULL if the table has none. */
		return row;
	}

	/* The pair is not a chip of this family. */
	return NULL;
}

/*
 * Chooses the row that describes the chip actually present.
 *
 * The chip number register wins over the PCI number, except that an MT7927
 * PCI row is kept whatever the register says.
 */
int
drv_mt792x_devices_resolve_chip(
	const struct mt792x_device *pci_row,
	uint32_t chip_id_register,
	uint32_t hw_bound_register,
	const struct mt792x_device **result,
	int *mismatch)
{
	const struct mt792x_device *row;
	uint16_t chip;

	/* Refuses a missing argument. */
	if (pci_row == NULL)
		return EINVAL;
	if (result == NULL)
		return EINVAL;
	if (mismatch == NULL)
		return EINVAL;

	/*
	 * Keeps an MT7927 row: the reference driver decides the MT7927 from
	 * the PCI number, not from the register.
	 */
	if (pci_row->family == MT792X_FAMILY_MT7927) {
		*result = pci_row;
		*mismatch = 0;

		/* Succeeded: the MT7927 row is the chip. */
		return 0;
	}

	/* Takes the chip number out of the identification register. */
	chip = (uint16_t)(chip_id_register & MT792X_CHIP_NUMBER_MASK);

	/* An MT7921 number with the bound-option bit set is an MT7920. */
	if (chip == MT792X_CHIP_NUMBER_MT7961 &&
	    (hw_bound_register & MT792X_HW_BOUND_MT7920) != 0U)
		chip = (uint16_t)MT792X_CHIP_NUMBER_MT7920;

	/* Finds the row of the chip number. */
	row = devices_row_by_chip(chip);

	/* Refuses a chip number that is in no row. */
	if (row == NULL)
		return ENODEV;

	/* Reports the row and whether it differs from the PCI row. */
	*result = row;
	*mismatch = 0;
	if (row != pci_row)
		*mismatch = 1;

	/* Succeeded: the row of the chip actually present. */
	return 0;
}

/*
 * Writes the attach log line for one function.
 *
 * The line is built in the buffer; when it does not fit, the buffer is left
 * an empty string.
 */
int
drv_mt792x_devices_describe(
	const struct mt792x_device *row,
	const struct mt792x_identity *identity,
	const struct mt792x_device *pci_row,
	int mismatch,
	char *buffer,
	size_t capacity)
{
	int length;
	int tail_length;
	size_t used;

	/* Refuses a missing argument. */
	if (row == NULL)
		return EINVAL;
	if (identity == NULL)
		return EINVAL;
	if (pci_row == NULL)
		return EINVAL;
	if (buffer == NULL)
		return EINVAL;

	/* Refuses a buffer that cannot even hold the terminator. */
	if (capacity == 0U)
		return ENOBUFS;

	/* Formats the line from the identity, the chip registers and the row. */
	length = kern_snprintf(buffer, capacity,
			       "pci %04x:%02x:%02x.%x id %04x:%04x sub %04x:%04x rev %02x "
			       "chip 0x%04x hwrev 0x%08x family %s gen connac%u firmware %s",
			       (unsigned int)identity->segment,
			       (unsigned int)identity->bus,
			       (unsigned int)identity->device,
			       (unsigned int)identity->function,
			       (unsigned int)identity->vendor_id,
			       (unsigned int)identity->device_id,
			       (unsigned int)identity->subvendor_id,
			       (unsigned int)identity->subdevice_id,
			       (unsigned int)identity->revision,
			       (unsigned int)(identity->chip_id_register & MT792X_CHIP_NUMBER_MASK),
			       (unsigned int)identity->hw_revision_register,
			       row->name,
			       (unsigned int)row->gen,
			       row->ram.path);

	/* Refuses a line that was cut or could not be formatted. */
	if (length < 0)
		return describe_fail(buffer, capacity);
	if ((size_t)length >= capacity)
		return describe_fail(buffer, capacity);

	/* A matching PCI row needs no addition to the line. */
	if (mismatch == 0)
		return 0;

	/* Appends the PCI row the chip number overrode. */
	used = (size_t)length;
	tail_length = kern_snprintf(buffer + used, capacity - used,
				    " (pci row %s)",
				    pci_row->name);

	/* Refuses an addition that was cut or could not be formatted. */
	if (tail_length < 0)
		return describe_fail(buffer, capacity);
	if ((size_t)tail_length >= capacity - used)
		return describe_fail(buffer, capacity);

	/* Succeeded: the whole line is in the buffer. */
	return 0;
}

/* Finds the row of one family, or NULL when the table has none. */
static const struct mt792x_device *
devices_row_by_family(
	enum mt792x_family family)
{
	size_t count;
	size_t i;

	/* Searches the rows for the family. */
	count = sizeof(mt792x_devices) / sizeof(mt792x_devices[0]);
	for (i = 0; i < count; i++) {
		if (mt792x_devices[i].family == family)
			return &mt792x_devices[i];
	}

	/* No row has the family. */
	return NULL;
}

/* Finds the row of one chip number, or NULL when no row has it. */
static const struct mt792x_device *
devices_row_by_chip(
	uint16_t chip)
{
	size_t count;
	size_t i;

	/* Searches the rows for the chip number. */
	count = sizeof(mt792x_devices) / sizeof(mt792x_devices[0]);
	for (i = 0; i < count; i++) {
		if (mt792x_devices[i].chip_id == chip)
			return &mt792x_devices[i];
	}

	/* No row has the chip number. */
	return NULL;
}

/* Leaves the buffer an empty string and reports that the line did not fit. */
static int
describe_fail(
	char *buffer,
	size_t capacity)
{
	/* The caller has checked that the capacity is not zero. */
	if (capacity != 0U)
		buffer[0] = '\0';

	/* The line does not fit the buffer. */
	return ENOBUFS;
}

/*
 * The band index to use before any grant.
 *
 * SINGLE chips have one band, 0; AUTO chips let the firmware choose; DBDC
 * chips run 2.4 GHz as band 0 and 5 GHz as band 1.
 *
 * Value(s) referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/main.c (the band_idx an interface gets, 0xff for the MT7925) and
 * mt7925/mt7925.h (mt7927_band_idx).
 */
uint8_t
drv_mt792x_devices_band_index(
	const struct mt792x_device *row,
	uint8_t wlan_band)
{
	/* A missing row names no band mode. */
	if (row == NULL)
		return MT792X_BAND_INDEX_AUTO;

	/* A single-band chip always uses band 0. */
	if (row->band_mode == MT792X_BAND_SINGLE)
		return 0U;

	/* The firmware chooses the band of an automatic chip. */
	if (row->band_mode == MT792X_BAND_AUTO)
		return MT792X_BAND_INDEX_AUTO;

	/* A dual-band chip maps the bands to fixed indexes. */
	if (row->band_mode == MT792X_BAND_DBDC) {
		if (wlan_band == WLAN_BAND_2GHZ)
			return 0U;
		if (wlan_band == WLAN_BAND_5GHZ)
			return 1U;
	}

	/* An unknown band mode or band gets the automatic index. */
	return MT792X_BAND_INDEX_AUTO;
}

/*
 * The mask of hardware bands whose received frames belong to the station.
 *
 * A single-band chip receives band 0 only.  The automatic and dual-band
 * chips accept both: the reference driver does not filter received frames by
 * band.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mac.c (mt7925_mac_fill_rx).
 */
uint32_t
drv_mt792x_devices_rx_band_mask(
	const struct mt792x_device *row)
{
	/* A missing row receives nothing. */
	if (row == NULL)
		return 0U;

	/* A single-band chip has band 0 only. */
	if (row->band_mode == MT792X_BAND_SINGLE)
		return 0x1U;

	/* Both bands belong to the station. */
	if (row->band_mode == MT792X_BAND_AUTO)
		return 0x3U;
	if (row->band_mode == MT792X_BAND_DBDC)
		return 0x3U;

	/* An unknown band mode receives nothing. */
	return 0U;
}

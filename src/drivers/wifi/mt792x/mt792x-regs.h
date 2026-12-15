/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Register offsets and bit fields of the MediaTek MT792x Wi-Fi chips.
 *
 * Only the files that touch the hardware include this header.  The constants
 * are named for what the register does, and each definition's comment says
 * where its value comes from.
 *
 * An address is a logical address of the chip's register space (see
 * mt792x-remap.h) unless its comment says it is a BAR0 offset.  A mask is
 * the value of the bits in place; a shift is the position of the lowest bit
 * of the field.
 */

#ifndef KERN_DRIVERS_MT792X_REGS_H
#define KERN_DRIVERS_MT792X_REGS_H

#include <stdint.h>

/*
 * WFDMA0, the DMA engine that carries every ring of the host.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_WFDMA0_BASE).
 */
#define MT792X_WFDMA0_BASE 0x000d4000U

/*
 * The DMA reset register and its two reset bits.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_WFDMA0_RST,
 * MT_WFDMA0_RST_LOGIC_RST, MT_WFDMA0_RST_DMASHDL_ALL_RST).
 */
#define MT792X_REG_DMA_RESET 0x000d4100U
#define MT792X_DMA_RESET_LOGIC 0x00000010U
#define MT792X_DMA_RESET_SCHEDULER 0x00000020U

/*
 * The MCU notification registers.  The cause register is written by the MCU
 * and read by the host; the enable register chooses which causes interrupt.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_MCU_CMD,
 * MT_MCU_CMD_WAKE_RX_PCIE, MT_MCU_CMD_STOP_DMA_FW_RELOAD,
 * MT_MCU_CMD_STOP_DMA, MT_MCU_CMD_RESET_DONE, MT_MCU_CMD_RECOVERY_DONE,
 * MT_MCU_CMD_NORMAL_STATE, MT_MCU_CMD_ERROR_MASK, MT_MCU2HOST_SW_INT_ENA).
 */
#define MT792X_REG_MCU_TO_HOST 0x000d41f0U
#define MT792X_MCU_TO_HOST_WAKE_RX 0x00000001U
#define MT792X_MCU_TO_HOST_STOP_DMA_RELOAD 0x00000002U
#define MT792X_MCU_TO_HOST_STOP_DMA 0x00000004U
#define MT792X_MCU_TO_HOST_RESET_DONE 0x00000008U
#define MT792X_MCU_TO_HOST_RECOVERY_DONE 0x00000010U
#define MT792X_MCU_TO_HOST_NORMAL_STATE 0x00000020U
#define MT792X_MCU_TO_HOST_ERROR_MASK 0x0000003eU
#define MT792X_REG_MCU_TO_HOST_ENABLE 0x000d41f4U

/*
 * The host interrupt status and enable registers.  Each ring owns one bit
 * of both; the bit is a device-table value (mt792x-devices.h), not a
 * constant of this header, because it differs between chips.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_WFDMA0_HOST_INT_STA),
 * drivers/net/wireless/mediatek/mt76/mt7921/regs.h and
 * drivers/net/wireless/mediatek/mt76/mt7925/regs.h (MT_WFDMA0_HOST_INT_ENA).
 */
#define MT792X_REG_HOST_INT_STATUS 0x000d4200U
#define MT792X_REG_HOST_INT_ENABLE 0x000d4204U

/*
 * The interrupt bit the MCU notification raises, and the coherent-access
 * enable bits that sit in the same registers.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MCU2HOST_SW_INT_ENA,
 * HOST_RX_COHERENT_EN, HOST_TX_COHERENT_EN).
 */
#define MT792X_HOST_INT_MCU_COMMAND 0x20000000U
#define MT792X_HOST_INT_RX_COHERENT 0x00100000U
#define MT792X_HOST_INT_TX_COHERENT 0x00200000U

/*
 * The WFDMA0 global configuration register and its bits.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_WFDMA0_GLO_CFG and
 * the MT_WFDMA0_GLO_CFG_* bits TX_DMA_EN, TX_DMA_BUSY, RX_DMA_EN,
 * RX_DMA_BUSY, DMA_SIZE, TX_WB_DDONE, FW_DWLD_BYPASS_DMASHDL,
 * FIFO_DIS_CHECK, FIFO_LITTLE_ENDIAN, RX_WB_DDONE,
 * CSR_DISP_BASE_PTR_CHAIN_EN, CSR_LBK_RX_Q_SEL_EN, OMIT_RX_INFO_PFET2,
 * ADDR_EXT_EN, OMIT_RX_INFO, OMIT_TX_INFO, CLK_GAT_DIS).
 */
#define MT792X_REG_DMA_GLOBAL 0x000d4208U
#define MT792X_DMA_GLOBAL_TX_DMA_ENABLE 0x00000001U
#define MT792X_DMA_GLOBAL_TX_DMA_BUSY 0x00000002U
#define MT792X_DMA_GLOBAL_RX_DMA_ENABLE 0x00000004U
#define MT792X_DMA_GLOBAL_RX_DMA_BUSY 0x00000008U
#define MT792X_DMA_GLOBAL_DMA_SIZE_MASK 0x00000030U
#define MT792X_DMA_GLOBAL_DMA_SIZE_SHIFT 4U
#define MT792X_DMA_GLOBAL_TX_WRITEBACK_DONE 0x00000040U
#define MT792X_DMA_GLOBAL_FW_DOWNLOAD_BYPASS_SCHEDULER 0x00000200U
#define MT792X_DMA_GLOBAL_FIFO_NO_CHECK 0x00000800U
#define MT792X_DMA_GLOBAL_FIFO_LITTLE_ENDIAN 0x00001000U
#define MT792X_DMA_GLOBAL_RX_WRITEBACK_DONE 0x00002000U
#define MT792X_DMA_GLOBAL_DISPATCH_BASE_CHAIN 0x00008000U
#define MT792X_DMA_GLOBAL_LOOPBACK_RX_QUEUE_SELECT 0x00100000U
#define MT792X_DMA_GLOBAL_OMIT_RX_INFO_PREFETCH2 0x00200000U
#define MT792X_DMA_GLOBAL_ADDRESS_EXTENSION 0x04000000U
#define MT792X_DMA_GLOBAL_OMIT_RX_INFO 0x08000000U
#define MT792X_DMA_GLOBAL_OMIT_TX_INFO 0x10000000U
#define MT792X_DMA_GLOBAL_CLOCK_GATE_DISABLE 0x40000000U

/*
 * The registers that reset the ring indexes, the interrupt priority
 * registers of the chips that have them, the extended configuration
 * registers, and the delayed-interrupt configuration.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_WFDMA0_RST_DTX_PTR,
 * MT_WFDMA0_RST_DRX_PTR, MT_WFDMA0_INT_RX_PRI, MT_WFDMA0_INT_TX_PRI,
 * MT_WFDMA0_GLO_CFG_EXT0, MT_WFDMA0_CSR_TX_DMASHDL_ENABLE,
 * MT_WFDMA0_GLO_CFG_EXT1, MT_WFDMA0_PRI_DLY_INT_CFG0) and
 * drivers/net/wireless/mediatek/mt76/mt792x_dma.c (the bit set in the
 * extended configuration register 1 by mt7925_wfdma_setup).
 */
#define MT792X_REG_DMA_RESET_TX_INDEX 0x000d420cU
#define MT792X_REG_DMA_RESET_RX_INDEX 0x000d4280U
#define MT792X_REG_DMA_RX_PRIORITY 0x000d4298U
#define MT792X_REG_DMA_TX_PRIORITY 0x000d429cU
#define MT792X_REG_DMA_EXTENDED0 0x000d42b0U
#define MT792X_DMA_EXTENDED0_TX_SCHEDULER_ENABLE 0x00000040U
#define MT792X_REG_DMA_EXTENDED1 0x000d42b4U
#define MT792X_DMA_EXTENDED1_CONNAC3_SETUP 0x10000000U
#define MT792X_REG_DMA_DELAY_INTERRUPT 0x000d42f0U

/*
 * The values the connac3 stage writes to the priority registers.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_dma.c (mt7925_wfdma_setup).
 */
#define MT792X_DMA_RX_PRIORITY_CONNAC3 0x00000f00U
#define MT792X_DMA_TX_PRIORITY_CONNAC3 0x00007f00U

/*
 * The ring registers.  Each ring owns four registers 0x10 apart: the
 * descriptor base address, the descriptor count, the CPU index and the DMA
 * index.  TX rings start at 0x300 and RX rings at 0x500 above WFDMA0.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_TX_RING_BASE,
 * MT_RX_EVENT_RING_BASE), drivers/net/wireless/mediatek/mt76/dma.h
 * (MT_RING_SIZE) and drivers/net/wireless/mediatek/mt76/mt76.h
 * (the order of the fields of struct mt76_queue_regs).
 */
#define MT792X_REG_TX_RING_BASE(n) (0x000d4300U + ((uint32_t)(n) * 0x10U))
#define MT792X_REG_RX_RING_BASE(n) (0x000d4500U + ((uint32_t)(n) * 0x10U))
#define MT792X_RING_OFFSET_DESCRIPTORS 0x00U
#define MT792X_RING_OFFSET_COUNT 0x04U
#define MT792X_RING_OFFSET_CPU_INDEX 0x08U
#define MT792X_RING_OFFSET_DMA_INDEX 0x0cU

/*
 * The prefetch registers of the rings, four bytes apart.  The value is the
 * prefetch buffer base in the high 16 bits and its depth in the low bits.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h
 * (MT_WFDMA0_TX_RING0_EXT_CTRL, MT_WFDMA0_RX_RING0_EXT_CTRL and their
 * neighbours), drivers/net/wireless/mediatek/mt76/mt792x_dma.c
 * (the PREFETCH value layout).
 */
#define MT792X_REG_TX_RING_PREFETCH(n) (0x000d4600U + ((uint32_t)(n) * 4U))
#define MT792X_REG_RX_RING_PREFETCH(n) (0x000d4680U + ((uint32_t)(n) * 4U))

/*
 * The shared prefetch control registers of the MT7927, in the external CSR
 * block of WFDMA.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_WFDMA_EXT_CSR_BASE,
 * MT_WFDMA_PREFETCH_CTRL, MT_WFDMA_PREFETCH_CFG0 to CFG3).
 */
#define MT792X_REG_PREFETCH_CONTROL 0x000d7030U
#define MT792X_REG_PREFETCH_CONFIG0 0x000d70f0U
#define MT792X_REG_PREFETCH_CONFIG1 0x000d70f4U
#define MT792X_REG_PREFETCH_CONFIG2 0x000d70f8U
#define MT792X_REG_PREFETCH_CONFIG3 0x000d70fcU

/*
 * The DMA scheduler's software control register and the bit that bypasses
 * the scheduler.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_DMA_SHDL,
 * MT_DMASHDL_SW_CONTROL, MT_DMASHDL_DMASHDL_BYPASS).
 */
#define MT792X_REG_SCHEDULER_CONTROL 0x7c026004U
#define MT792X_SCHEDULER_BYPASS 0x10000000U

/*
 * The connac3 extended DMA configuration register that the unified WFDMA
 * block exposes.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_UWFDMA0,
 * MT_UWFDMA0_GLO_CFG_EXT1).
 */
#define MT792X_REG_UNIFIED_DMA_EXTENDED1 0x7c0242b4U

/*
 * The word the host sets for the MCU to learn that the DMA must be
 * initialized again after a reset.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_MCU_WPDMA0_BASE,
 * MT_WFDMA_DUMMY_CR, MT_WFDMA_NEED_REINIT).
 */
#define MT792X_REG_DMA_DUMMY 0x54000120U
#define MT792X_DMA_DUMMY_NEED_REINIT 0x00000002U

/*
 * The MCU's DMA event register, which the recovery sequence reads for the
 * MCU's reset progress.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_MCU_WFDMA1_BASE,
 * MT_MCU_INT_EVENT and its DMA_STOPPED, DMA_INIT, SER_TRIGGER, RESET_DONE
 * bits).
 */
#define MT792X_REG_MCU_EVENT 0x00003108U
#define MT792X_MCU_EVENT_DMA_STOPPED 0x00000001U
#define MT792X_MCU_EVENT_DMA_INIT 0x00000002U
#define MT792X_MCU_EVENT_ERROR_TRIGGER 0x00000004U
#define MT792X_MCU_EVENT_RESET_DONE 0x00000008U

/*
 * The power own register of the connected-infrastructure block and its three
 * bits.  Setting the set-own bit gives the chip to the firmware, setting the
 * clear-own bit takes it for the driver, and the sync bit says the last
 * change has settled.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_CONN_ON_LPCTL,
 * PCIE_LPCR_HOST_SET_OWN, PCIE_LPCR_HOST_CLR_OWN, PCIE_LPCR_HOST_OWN_SYNC).
 */
#define MT792X_REG_HOST_OWN_CTRL 0x7c060010U
#define MT792X_HOST_OWN_SET_OWN 0x00000001U
#define MT792X_HOST_OWN_CLEAR_OWN 0x00000002U
#define MT792X_HOST_OWN_SYNC 0x00000004U

/*
 * The connac2 driver own register in the top block and its two bits.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_TOP_BASE,
 * MT_TOP_LPCR_HOST_BAND0, MT_TOP_LPCR_HOST_FW_OWN,
 * MT_TOP_LPCR_HOST_DRV_OWN).
 */
#define MT792X_REG_TOP_HOST_LPCR 0x18060010U
#define MT792X_TOP_HOST_LPCR_FIRMWARE_OWN 0x00000001U
#define MT792X_TOP_HOST_LPCR_DRIVER_OWN 0x00000002U

/*
 * The firmware state register and the bits that tell a started firmware is
 * ready.  Both bits set mean the processor is ready.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_CONN_ON_MISC,
 * MT_TOP_MISC2_FW_PWR_ON, MT_TOP_MISC2_FW_N9_ON, MT_TOP_MISC2_FW_N9_RDY).
 */
#define MT792X_REG_FW_STATE 0x7c0600f0U
#define MT792X_FW_STATE_POWER_ON 0x00000001U
#define MT792X_FW_STATE_N9_ON 0x00000002U
#define MT792X_FW_STATE_N9_READY 0x00000003U

/*
 * The register that holds whether the patch download finished, and its bit.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_CONN_STATUS,
 * MT_WIFI_PATCH_DL_STATE).
 */
#define MT792X_REG_PATCH_STATE 0x7c053c10U
#define MT792X_PATCH_STATE_DOWNLOADED 0x00000001U

/*
 * The chip number, hardware revision and bound-option registers read at
 * attach.  The chip number is in the low 16 bits; bit 7 of the bound
 * register marks an MT7920 where the chip number says MT7921.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_HW_CHIPID, MT_HW_REV,
 * MT_HW_BOUND) and drivers/net/wireless/mediatek/mt76/mt7921/pci.c
 * (mt7921_pci_probe, the bound bit test).
 */
#define MT792X_REG_CHIP_ID 0x70010200U
#define MT792X_REG_HW_REVISION 0x70010204U
#define MT792X_REG_HW_BOUND 0x70010020U
#define MT792X_HW_BOUND_MT7920 0x00000080U

/*
 * The PCIe MAC registers: the interrupt enable of the MAC and the power
 * management register with its L0s disable bit.  Both are BAR0 offsets
 * below the direct limit, so they need no remap.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_PCIE_MAC_BASE,
 * MT_PCIE_MAC_INT_ENABLE, MT_PCIE_MAC_PM, MT_PCIE_MAC_PM_L0S_DIS).
 */
#define MT792X_REG_PCIE_MAC_INT_ENABLE 0x00010188U
#define MT792X_REG_PCIE_MAC_PM 0x00010194U
#define MT792X_PCIE_L0S_DISABLE 0x00000100U

/*
 * The word that selects the firmware's operating mode (0 is the normal
 * mode).
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_SWDEF_BASE,
 * MT_SWDEF_MODE, MT_SWDEF_NORMAL_MODE).
 */
#define MT792X_REG_SW_MODE 0x0041f23cU
#define MT792X_SW_MODE_NORMAL 0U

/*
 * The receive configuration of the data path: the register that holds the
 * de-aggregation and header translation enables, and the one that holds the
 * maximum receive length in bits 15:3, for connac2 and for connac3.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7921/regs.h (MT_MDP_BASE,
 * MT_MDP_DCR0, MT_MDP_DCR0_DAMSDU_EN, MT_MDP_DCR0_RX_HDR_TRANS_EN,
 * MT_MDP_DCR1, MT_MDP_DCR1_MAX_RX_LEN) and
 * drivers/net/wireless/mediatek/mt76/mt7925/regs.h (the same names with
 * the base 0x820cc800).
 */
#define MT792X_REG_RX_DEAGG_CTRL 0x820cd000U
#define MT792X_REG_RX_MAX_LEN 0x820cd004U
#define MT792X_REG_RX_DEAGG_CTRL_CONNAC3 0x820cc800U
#define MT792X_REG_RX_MAX_LEN_CONNAC3 0x820cc804U
#define MT792X_RX_DEAGG_ENABLE 0x00008000U
#define MT792X_RX_HDR_TRANS_ENABLE 0x00080000U
#define MT792X_RX_MAX_LEN_MASK 0x0000fff8U
#define MT792X_RX_MAX_LEN_SHIFT 3U

/*
 * The host-side EMI control register and its sleep protection bit, which
 * the connac3 attach sets.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_HW_EMI_CTL,
 * MT_HW_EMI_CTL_SLPPROT_EN).
 */
#define MT792X_REG_EMI_CTRL 0x18011100U
#define MT792X_EMI_SLEEP_PROTECT 0x00000002U

/*
 * The Wi-Fi subsystem reset bits.  The reset register's address is a field
 * of the device table (wfsys_reset_register); bit 0 held low keeps the
 * subsystem in reset and bit 4 rises when the subsystem has initialized.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (WFSYS_SW_RST_B,
 * WFSYS_SW_INIT_DONE).
 */
#define MT792X_WFSYS_RESET_ASSERT_N 0x00000001U
#define MT792X_WFSYS_INIT_DONE 0x00000010U

/*
 * The registers of the MT7927 combined-infrastructure reset: the Wi-Fi
 * subsystem reset register and bit, the MCU own set register, the ROM code
 * progress register with the value that says it is idle, the remap register
 * that is switched while the semaphore is read, and the two semaphore
 * status registers.  All of them are below the connac3 direct limit.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h
 * (MT7927_CBINFRA_RGU_WF_RST, MT7927_CBINFRA_RGU_WF_RST_WF_SUBSYS,
 * MT7927_CBINFRA_MCU_OWN_SET, MT7927_ROMCODE_INDEX, MT7927_MCU_IDLE_VALUE,
 * MT7927_PCIE2AP_REMAP_WF_0_54, MT7927_PCIE2AP_REMAP_WF_0_54_MASK,
 * MT7927_PCIE2AP_REMAP_WF_0_54_VAL, MT7927_SEMA_OWN_STA,
 * MT7927_SEMA_OWN_STA_REP).
 */
#define MT792X_REG_COMBO_WF_RESET 0x001f8600U
#define MT792X_COMBO_WF_RESET_SUBSYSTEM 0x00000010U
#define MT792X_REG_COMBO_MCU_OWN_SET 0x001f5034U
#define MT792X_REG_COMBO_ROM_PROGRESS 0x000c1604U
#define MT792X_COMBO_ROM_PROGRESS_MASK 0x0000ffffU
#define MT792X_COMBO_ROM_IDLE 0x00001d1eU
#define MT792X_REG_COMBO_PCIE_REMAP 0x00021008U
#define MT792X_COMBO_PCIE_REMAP_MASK 0x0000ffffU
#define MT792X_COMBO_PCIE_REMAP_VALUE 0x00001807U
#define MT792X_REG_COMBO_SEMAPHORE 0x00040000U
#define MT792X_REG_COMBO_SEMAPHORE_REPEAT 0x00040400U

/*
 * The BAR0 offsets of the remap registers, the window they open, and the
 * field they write.  Connac2 has one remap register (its field is bits
 * 15:0); connac3 has the same register at another offset with its field in
 * bits 31:16, and a second remap register with its own base address.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7921/regs.h (MT_INFRA_CFG_BASE,
 * MT_HIF_REMAP_L1, MT_HIF_REMAP_L1_MASK, MT_HIF_REMAP_BASE_L1) and
 * drivers/net/wireless/mediatek/mt76/mt7925/regs.h (MT_HIF_REMAP_L1,
 * MT_HIF_REMAP_L1_MASK, MT_HIF_REMAP_BASE_L1, MT_HIF_REMAP_L2,
 * MT_HIF_REMAP_BASE_L2).
 */
#define MT792X_REG_REMAP_L1 0x000fe24cU
#define MT792X_REMAP_L1_WINDOW 0x00040000U
#define MT792X_REG_REMAP_L1_CONNAC3 0x00155024U
#define MT792X_REMAP_L1_WINDOW_CONNAC3 0x00130000U
#define MT792X_REG_REMAP_L2_CONNAC3 0x00000120U
#define MT792X_REMAP_L2_BASE_CONNAC3 0x18500000U

/*
 * The registers the MAC setup writes for each of the two bands (band 0 and
 * band 1): the transmit deadline insertion, the receive airtime reporting,
 * the MIB duration enables, the receive length and descriptor group
 * switches of the band's DMA, and the receive power reporting mode.  The
 * band argument is 0 or 1.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_WF_TMAC_BASE,
 * MT_TMAC_CTCR0, MT_TMAC_CTCR0_INS_DDLMT_REFTIME,
 * MT_TMAC_CTCR0_INS_DDLMT_EN, MT_TMAC_CTCR0_INS_DDLMT_VHT_SMPDU_EN,
 * MT_WF_RMAC_BASE, MT_WF_RMAC_MIB_TIME0, MT_WF_RMAC_MIB_AIRTIME0,
 * MT_WF_RMAC_MIB_RXTIME_EN, MT_WF_MIB_BASE, MT_MIB_SCR1, MT_MIB_TXDUR_EN,
 * MT_MIB_RXDUR_EN, MT_WF_DMA_BASE, MT_DMA_DCR0, MT_DMA_DCR0_MAX_RX_LEN,
 * MT_DMA_DCR0_RXD_G5_EN, MT_WTBLOFF_TOP_BASE, MT_WTBLOFF_TOP_RSCR,
 * MT_WTBLOFF_TOP_RSCR_RCPI_MODE, MT_WTBLOFF_TOP_RSCR_RCPI_PARAM).
 */
#define MT792X_REG_TMAC_CTCR0(band) ((band) != 0U ? 0x820f40f4U : 0x820e40f4U)
#define MT792X_TMAC_CTCR0_DEADLINE_REFERENCE_MASK 0x0000003fU
#define MT792X_TMAC_CTCR0_INSERT_DEADLINE 0x00020000U
#define MT792X_TMAC_CTCR0_INSERT_DEADLINE_VHT_SMPDU 0x00040000U
#define MT792X_REG_RMAC_MIB_TIME(band) ((band) != 0U ? 0x820f53c4U : 0x820e53c4U)
#define MT792X_REG_RMAC_MIB_AIRTIME(band) ((band) != 0U ? 0x820f5380U : 0x820e5380U)
#define MT792X_RMAC_MIB_RX_TIME_ENABLE 0x40000000U
#define MT792X_REG_MIB_SCR1(band) ((band) != 0U ? 0x820fd004U : 0x820ed004U)
#define MT792X_MIB_TX_DURATION_ENABLE 0x00000100U
#define MT792X_MIB_RX_DURATION_ENABLE 0x00000200U
#define MT792X_REG_BAND_DMA_CONTROL(band) ((band) != 0U ? 0x820f7000U : 0x820e7000U)
#define MT792X_BAND_DMA_MAX_RX_LEN_MASK 0x0000fff8U
#define MT792X_BAND_DMA_MAX_RX_LEN_SHIFT 3U
#define MT792X_BAND_DMA_RXD_GROUP5_ENABLE 0x00800000U
#define MT792X_REG_WTBLOFF_RX_CONTROL(band) ((band) != 0U ? 0x820f9008U : 0x820e9008U)
#define MT792X_WTBLOFF_RCPI_MODE_MASK 0xc0000000U
#define MT792X_WTBLOFF_RCPI_MODE_SHIFT 30U
#define MT792X_WTBLOFF_RCPI_PARAM_MASK 0x03000000U
#define MT792X_WTBLOFF_RCPI_PARAM_SHIFT 24U

/*
 * The wireless table update register: the index of the entry in bits 9:0,
 * a bit that clears the entry's administration counters and a busy bit that
 * stays set until the update finished.  The number of entries the MAC setup
 * visits is the reference driver's table size.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_WTBLON_TOP_BASE,
 * MT_WTBL_UPDATE_BUSY), drivers/net/wireless/mediatek/mt76/mt7921/regs.h
 * (MT_WTBL_UPDATE, MT_WTBL_UPDATE_WLAN_IDX, MT_WTBL_UPDATE_ADM_COUNT_CLEAR)
 * and drivers/net/wireless/mediatek/mt76/mt792x.h (MT792x_WTBL_SIZE).
 */
#define MT792X_REG_WTBL_UPDATE 0x820d4230U
#define MT792X_WTBL_UPDATE_INDEX_MASK 0x000003ffU
#define MT792X_WTBL_UPDATE_CLEAR_COUNTERS 0x00001000U
#define MT792X_WTBL_UPDATE_BUSY 0x80000000U
#define MT792X_WTBL_ENTRY_COUNT 20U

/*
 * The field of the firmware state register that holds the firmware's state
 * (bits 2:0); the power-on wait compares the whole field with the power-on
 * value.
 *
 * Value referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_TOP_MISC_FW_STATE).
 */
#define MT792X_FW_STATE_FIELD_MASK 0x00000007U

/*
 * The connac3 wireless table update register (the entry in bits 11:0, a bit
 * that clears the entry's administration counters; the busy bit is the one
 * of MT792X_WTBL_UPDATE_BUSY) and the three registers that write one entry
 * of the fixed-rate table: the rate word, the speed-estimate select and the
 * control word (write, execute, table index in the low bits).
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/mediatek/mt76/mt7925/regs.h (MT_WTBL_UPDATE,
 * MT_WTBL_UPDATE_WLAN_IDX, MT_WTBL_UPDATE_ADM_COUNT_CLEAR) and
 * drivers/net/wireless/mediatek/mt76/mt792x_regs.h (MT_WTBLON_TOP_BASE,
 * MT_WTBL_ITCR, MT_WTBL_ITCR_WR, MT_WTBL_ITCR_EXEC, MT_WTBL_ITDR0,
 * MT_WTBL_ITDR1, MT_WTBL_SPE_IDX_SEL).
 */
#define MT792X_REG_WTBL_UPDATE_CONNAC3 0x820d4380U
#define MT792X_WTBL_UPDATE_INDEX_MASK_CONNAC3 0x00000fffU
#define MT792X_WTBL_UPDATE_CLEAR_COUNTERS_CONNAC3 0x00004000U
#define MT792X_REG_WTBL_ITCR 0x820d43b0U
#define MT792X_WTBL_ITCR_WRITE 0x00010000U
#define MT792X_WTBL_ITCR_EXECUTE 0x80000000U
#define MT792X_REG_WTBL_ITDR0 0x820d43b8U
#define MT792X_REG_WTBL_ITDR1 0x820d43bcU
#define MT792X_WTBL_SPE_IDX_SEL 0x00000040U

#endif

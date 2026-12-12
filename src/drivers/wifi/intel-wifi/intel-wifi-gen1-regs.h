/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport: the registers of the 8000 and
 * 9000 families.
 *
 * The host loads these devices' firmware through the service DMA channel,
 * feeds the transmit queues through TFD rings the scheduler reads, and takes
 * received packets from 4 KiB receive buffers.  The offsets below are BAR0
 * offsets (CSR, FH and HBUS registers) unless they are named PRPH, in which
 * case they are periphery addresses reached through the window of
 * intel-wifi-pci-mmio.c.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_GEN1_REGS_H
#define KERN_DRIVERS_INTEL_WIFI_GEN1_REGS_H

/*
 * The hardware interface configuration: the NIC-ready handshake (bit 22), the
 * L1A wake (bit 19), the prepare request (bit 27), and the PHY and MAC
 * identity fields the driver writes from the firmware's PHY SKU (type 11:10,
 * dash 13:12, step 15:14, MAC step and dash 3:0, MAC_SI bit 8, RADIO_SI bit
 * 9).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_HW_IF_CONFIG_REG and its CSR_HW_IF_CONFIG_REG_* bits).
 */
#define INTEL_WIFI_GEN1_HW_CONFIG		0x000U
#define INTEL_WIFI_GEN1_HW_CONFIG_NIC_READY	0x00400000U
#define INTEL_WIFI_GEN1_HW_CONFIG_L1A_WAKE	0x00080000U
#define INTEL_WIFI_GEN1_HW_CONFIG_PREPARE	0x08000000U
#define INTEL_WIFI_GEN1_HW_CONFIG_PHY_TYPE_SHIFT 10U
#define INTEL_WIFI_GEN1_HW_CONFIG_PHY_DASH_SHIFT 12U
#define INTEL_WIFI_GEN1_HW_CONFIG_PHY_STEP_SHIFT 14U
#define INTEL_WIFI_GEN1_HW_CONFIG_NIC_MASK	0x0000ff0fU

/*
 * The interrupt coalescing byte: 0x40, 2048 us.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_INT_COALESCING) and pcie/gen1_2/rx.c (iwl_pcie_rx_hw_init: the value).
 */
#define INTEL_WIFI_GEN1_INT_COALESCING		0x004U
#define INTEL_WIFI_GEN1_INT_COALESCING_DEFAULT	0x40U

/*
 * The periodic RX interrupt byte, the second byte of its dword: 0xff arms one
 * periodic interrupt of about 8 ms, 0 disarms it.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_INT_PERIODIC_REG, CSR_INT_PERIODIC_ENA and CSR_INT_PERIODIC_DIS).
 */
#define INTEL_WIFI_GEN1_INT_PERIODIC		0x005U
#define INTEL_WIFI_GEN1_INT_PERIODIC_ARM	0xffU
#define INTEL_WIFI_GEN1_INT_PERIODIC_DISARM	0x00U

/*
 * The interrupt causes (written one to clear) and their mask.  The running
 * mask is the receive, hardware error, transmit, firmware error, RF kill,
 * software receive, wakeup, alive and periodic receive causes; during the
 * firmware load only the transmit cause is enabled.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_INT, CSR_INT_MASK, the CSR_INT_BIT_* bits and CSR_INI_SET_MASK).
 */
#define INTEL_WIFI_GEN1_INT			0x008U
#define INTEL_WIFI_GEN1_INT_MASK		0x00cU
#define INTEL_WIFI_GEN1_INT_FH_RX		0x80000000U
#define INTEL_WIFI_GEN1_INT_HW_ERR		0x20000000U
#define INTEL_WIFI_GEN1_INT_RX_PERIODIC		0x10000000U
#define INTEL_WIFI_GEN1_INT_FH_TX		0x08000000U
#define INTEL_WIFI_GEN1_INT_SCD			0x04000000U
#define INTEL_WIFI_GEN1_INT_SW_ERR		0x02000000U
#define INTEL_WIFI_GEN1_INT_RF_KILL		0x00000080U
#define INTEL_WIFI_GEN1_INT_CT_KILL		0x00000040U
#define INTEL_WIFI_GEN1_INT_SW_RX		0x00000008U
#define INTEL_WIFI_GEN1_INT_WAKEUP		0x00000002U
#define INTEL_WIFI_GEN1_INT_ALIVE		0x00000001U
#define INTEL_WIFI_GEN1_INT_MASK_RUNNING					\
	(INTEL_WIFI_GEN1_INT_FH_RX | INTEL_WIFI_GEN1_INT_HW_ERR |		\
	 INTEL_WIFI_GEN1_INT_RX_PERIODIC | INTEL_WIFI_GEN1_INT_FH_TX |		\
	 INTEL_WIFI_GEN1_INT_SW_ERR | INTEL_WIFI_GEN1_INT_RF_KILL |		\
	 INTEL_WIFI_GEN1_INT_SW_RX | INTEL_WIFI_GEN1_INT_WAKEUP |		\
	 INTEL_WIFI_GEN1_INT_ALIVE)
#define INTEL_WIFI_GEN1_INT_MASK_LOAD		INTEL_WIFI_GEN1_INT_FH_TX

/*
 * The DMA engine's causes, written one to clear.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_FH_INT_STATUS and CSR_FH_INT_TX_MASK).
 */
#define INTEL_WIFI_GEN1_FH_INT			0x010U
#define INTEL_WIFI_GEN1_FH_INT_TX_CHANNELS	0x00000003U

/*
 * Reset: software reset, master disabled, stop master.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_RESET and its CSR_RESET_REG_FLAG_* bits).
 */
#define INTEL_WIFI_GEN1_RESET			0x020U
#define INTEL_WIFI_GEN1_RESET_SW		0x00000080U
#define INTEL_WIFI_GEN1_RESET_MASTER_DISABLED	0x00000100U
#define INTEL_WIFI_GEN1_RESET_STOP_MASTER	0x00000200U

/*
 * General control: MAC clock ready (bit 0), init done (bit 2), MAC access
 * request (bit 3), going to sleep (bit 4) and the hardware RF-kill switch,
 * set while the radio may transmit (bit 27).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_GP_CNTRL and its CSR_GP_CNTRL_REG_* bits).
 */
#define INTEL_WIFI_GEN1_GP_CONTROL		0x024U
#define INTEL_WIFI_GEN1_GP_CONTROL_CLOCK_READY	0x00000001U
#define INTEL_WIFI_GEN1_GP_CONTROL_INIT_DONE	0x00000004U
#define INTEL_WIFI_GEN1_GP_CONTROL_ACCESS_REQ	0x00000008U
#define INTEL_WIFI_GEN1_GP_CONTROL_RF_ENABLED	0x08000000U

/*
 * The hardware revision: MAC type 15:4; from the 8000 family on the step is
 * in bits 1:0 and there is no dash.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_HW_REV, CSR_HW_REV_TYPE and CSR_HW_REV_STEP_DASH).
 */
#define INTEL_WIFI_GEN1_HW_REVISION		0x028U

/*
 * PCIe link power: L0S disabled.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_GIO_REG and CSR_GIO_REG_VAL_L0S_DISABLED).
 */
#define INTEL_WIFI_GEN1_GIO			0x03cU
#define INTEL_WIFI_GEN1_GIO_L0S_DISABLED	0x00000002U

/*
 * The driver-to-firmware flags and their clear register: software RF kill
 * (bit 1), commands blocked (bit 2).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_UCODE_DRV_GP1, CSR_UCODE_DRV_GP1_CLR, CSR_UCODE_SW_BIT_RFKILL and
 * CSR_UCODE_DRV_GP1_BIT_CMD_BLOCKED).
 */
#define INTEL_WIFI_GEN1_DRIVER_FLAGS		0x054U
#define INTEL_WIFI_GEN1_DRIVER_FLAGS_CLEAR	0x05cU
#define INTEL_WIFI_GEN1_DRIVER_FLAG_SW_RF_KILL	0x00000002U
#define INTEL_WIFI_GEN1_DRIVER_FLAG_CMD_BLOCKED	0x00000004U

/*
 * The mailbox: the OS is alive (bit 5).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_MBOX_SET_REG and CSR_MBOX_SET_REG_OS_ALIVE).
 */
#define INTEL_WIFI_GEN1_MAILBOX			0x088U
#define INTEL_WIFI_GEN1_MAILBOX_OS_ALIVE	0x00000020U

/*
 * The radio identity: RF type 23:12, CDB bit 28.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_HW_RF_ID).
 */
#define INTEL_WIFI_GEN1_RF_IDENTITY		0x09cU

/*
 * The doorbell shadow control: every shadow register on.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_MAC_SHADOW_REG_CTRL and CSR_MAC_SHADOW_REG_CTRL_RX_WAKE) and
 * pcie/gen1_2/trans.c (iwl_pcie_nic_init: the value written).
 */
#define INTEL_WIFI_GEN1_SHADOW_CONTROL		0x0a8U
#define INTEL_WIFI_GEN1_SHADOW_CONTROL_ALL	0x800fffffU

/*
 * The PCIe chicken bits: no L0S after L1A receive.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_GIO_CHICKEN_BITS and CSR_GIO_CHICKEN_BITS_REG_BIT_L1A_NO_L0S_RX).
 */
#define INTEL_WIFI_GEN1_GIO_CHICKEN		0x100U
#define INTEL_WIFI_GEN1_GIO_CHICKEN_L1A_NO_L0S	0x00800000U

/*
 * The debug timer and link power registers.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_DBG_HPET_MEM_REG, CSR_DBG_HPET_MEM_REG_VAL, CSR_DBG_LINK_PWR_MGMT_REG
 * and CSR_RESET_LINK_PWR_MGMT_DISABLED).
 */
#define INTEL_WIFI_GEN1_HPET_MEMORY		0x240U
#define INTEL_WIFI_GEN1_HPET_MEMORY_VALUE	0xffff0000U
#define INTEL_WIFI_GEN1_LINK_POWER		0x250U
#define INTEL_WIFI_GEN1_LINK_POWER_REQUEST	0x80000000U

/*
 * The MAC address strap and OTP words (9000).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (CSR_MAC_ADDR0_OTP, CSR_MAC_ADDR1_OTP, CSR_MAC_ADDR0_STRAP and
 * CSR_MAC_ADDR1_STRAP).
 */
#define INTEL_WIFI_GEN1_MAC_OTP_0		0x380U
#define INTEL_WIFI_GEN1_MAC_OTP_1		0x384U
#define INTEL_WIFI_GEN1_MAC_STRAP_0		0x388U
#define INTEL_WIFI_GEN1_MAC_STRAP_1		0x38cU

/*
 * The device memory windows (read address and data, write address and data;
 * the address moves on by one word with each data access) and the transmit
 * doorbell (write index | queue << 8).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-csr.h
 * (HBUS_TARG_MEM_RADDR, HBUS_TARG_MEM_RDAT, HBUS_TARG_MEM_WADDR,
 * HBUS_TARG_MEM_WDAT and HBUS_TARG_WRPTR).
 */
#define INTEL_WIFI_GEN1_MEMORY_READ_ADDRESS	0x40cU
#define INTEL_WIFI_GEN1_MEMORY_WRITE_ADDRESS	0x410U
#define INTEL_WIFI_GEN1_MEMORY_WRITE_DATA	0x418U
#define INTEL_WIFI_GEN1_MEMORY_READ_DATA	0x41cU
#define INTEL_WIFI_GEN1_TX_DOORBELL		0x460U
#define INTEL_WIFI_GEN1_TX_DOORBELL_QUEUE_SHIFT	8U

/*
 * The keep-warm buffer's address >> 4.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (FH_KW_MEM_ADDR_REG).
 */
#define INTEL_WIFI_GEN1_KEEP_WARM		0x197cU

/*
 * The base of a queue's TFD ring, address >> 8: queues 0 to 15 at 0x19d0, 16
 * to 19 at 0x1bf0, 20 to 31 at 0x1b20.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (FH_MEM_CBBC_QUEUE and its three bank bounds).
 */
#define INTEL_WIFI_GEN1_CBBC_LOW		0x19d0U
#define INTEL_WIFI_GEN1_CBBC_MIDDLE		0x1bf0U
#define INTEL_WIFI_GEN1_CBBC_HIGH		0x1b20U

/*
 * The service channel (channel 9) that loads firmware chunks: the chunk's low
 * address, its high address bits 35:32 << 28 and its length, and its device
 * destination.  The load status tells the firmware which sections arrived.
 * A chunk is at most 128 KiB.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (FH_TFDIB_CTRL0_REG, FH_TFDIB_CTRL1_REG, FH_SRVC_CHNL_SRAM_ADDR_REG,
 * FH_SRVC_CHNL, FH_UCODE_LOAD_STATUS and FH_MEM_TB_MAX_LENGTH).
 */
#define INTEL_WIFI_GEN1_SERVICE_ADDRESS_LOW	0x1948U
#define INTEL_WIFI_GEN1_SERVICE_ADDRESS_HIGH	0x194cU
#define INTEL_WIFI_GEN1_SERVICE_DESTINATION	0x19c8U
#define INTEL_WIFI_GEN1_LOAD_STATUS		0x1af0U
#define INTEL_WIFI_GEN1_SERVICE_CHANNEL		9U
#define INTEL_WIFI_GEN1_CHUNK_MAX		0x20000U

/*
 * The 8000 family's single receive queue: the status write pointer, the
 * descriptor ring base, its write index and read pointer, and the channel's
 * configuration, write index and flush request.  The channel is idle once
 * bit 24 of its status is set.  The running configuration enables the DMA,
 * interrupts the host, takes 4 KiB buffers, waits 0x11 for the timeout and
 * reads 8 descriptors at a time.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (FH_RSCSR_CHNL0_STTS_WPTR_REG, FH_RSCSR_CHNL0_RBDCB_BASE_REG,
 * FH_RSCSR_CHNL0_WPTR, FH_RSCSR_CHNL0_RDPTR, FH_MEM_RCSR_CHNL0_CONFIG_REG,
 * FH_MEM_RCSR_CHNL0_RBDCB_WPTR, FH_MEM_RCSR_CHNL0_FLUSH_RB_REQ,
 * FH_MEM_RSSR_RX_STATUS_REG and the FH_RCSR_RX_CONFIG_* values) and
 * pcie/gen1_2/rx.c (iwl_pcie_rx_hw_init: the configuration written).
 */
#define INTEL_WIFI_GEN1_RX_STATUS_POINTER	0x1bc0U
#define INTEL_WIFI_GEN1_RX_RING_BASE		0x1bc4U
#define INTEL_WIFI_GEN1_RX_WRITE		0x1bc8U
#define INTEL_WIFI_GEN1_RX_READ			0x1bccU
#define INTEL_WIFI_GEN1_RX_CONFIG		0x1c00U
#define INTEL_WIFI_GEN1_RX_CONFIG_WRITE		0x1c08U
#define INTEL_WIFI_GEN1_RX_FLUSH		0x1c10U
#define INTEL_WIFI_GEN1_RX_IDLE_STATUS		0x1c44U
#define INTEL_WIFI_GEN1_RX_IDLE			0x01000000U
#define INTEL_WIFI_GEN1_RX_CONFIG_RUNNING					\
	(0x80000000U | 0x00000004U | 0x00001000U | (0x11U << 4) | (8U << 20))

/*
 * The 9000 family's receive write index.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (RFH_Q0_FRBDCB_WIDX_TRG).
 */
#define INTEL_WIFI_GEN1_RX_MULTI_WRITE		0x1c80U

/*
 * A transmit channel's configuration and buffer status, 0x20 apart; the TX
 * chicken bits (scheduler auto-retry bit 1) and the idle status of every
 * channel (channel n idle at bit 16 + n), and the error status of every
 * channel.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (FH_TCSR_CHNL_TX_CONFIG_REG, FH_TCSR_CHNL_TX_BUF_STS_REG, the
 * FH_TCSR_TX_CONFIG_REG_VAL_* values, FH_TX_CHICKEN_BITS_REG,
 * FH_TX_CHICKEN_BITS_SCD_AUTO_RETRY_EN, FH_TSSR_TX_STATUS_REG and
 * FH_TSSR_TX_ERROR_REG).
 */
#define INTEL_WIFI_GEN1_TX_CONFIG(channel)	(0x1d00U + 0x20U * (channel))
#define INTEL_WIFI_GEN1_TX_BUFFER_STATUS(channel) (0x1d08U + 0x20U * (channel))
#define INTEL_WIFI_GEN1_TX_CONFIG_ENABLE	0x80000000U
#define INTEL_WIFI_GEN1_TX_CONFIG_CREDIT	0x00000008U
#define INTEL_WIFI_GEN1_TX_CONFIG_HOST_IRQ	0x00100000U
#define INTEL_WIFI_GEN1_TX_CHICKEN		0x1e98U
#define INTEL_WIFI_GEN1_TX_CHICKEN_AUTO_RETRY	0x00000002U
#define INTEL_WIFI_GEN1_TX_STATUS		0x1eb0U
#define INTEL_WIFI_GEN1_TX_CHANNELS_IDLE	0x00ff0000U
#define INTEL_WIFI_GEN1_TX_ERROR		0x1eb8U

/*
 * PRPH: the CPU reset release (bit 24).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (RELEASE_CPU_RESET and RELEASE_CPU_RESET_BIT).
 */
#define INTEL_WIFI_GEN1_PRPH_CPU_RESET		0x300cU
#define INTEL_WIFI_GEN1_PRPH_CPU_RESET_RELEASE	0x01000000U

/*
 * PRPH: the boot status words of the two CPUs.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (SB_CPU_1_STATUS and SB_CPU_2_STATUS).
 */
#define INTEL_WIFI_GEN1_PRPH_CPU1_STATUS	0xa01e30U
#define INTEL_WIFI_GEN1_PRPH_CPU2_STATUS	0xa01e34U

/*
 * PRPH: the extended address space bit (bit 0), set while a chunk goes to
 * device addresses 0x40000 to 0x57fff.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (LMPM_CHICK and LMPM_CHICK_EXTENDED_ADDR_SPACE) and iwl-fh.h
 * (IWL_FW_MEM_EXTENDED_START and IWL_FW_MEM_EXTENDED_END).
 */
#define INTEL_WIFI_GEN1_PRPH_LMPM_CHICK		0xa01ff8U
#define INTEL_WIFI_GEN1_PRPH_EXTENDED_ADDRESS	0x00000001U
#define INTEL_WIFI_GEN1_EXTENDED_FIRST		0x40000U
#define INTEL_WIFI_GEN1_EXTENDED_LAST		0x57fffU

/*
 * PRPH: the scheduler.  Its SRAM base, the byte-count table's DRAM base >>
 * 10, the TX FIFO activation (FIFOs 0 to 7 all on), the per-queue write and
 * read pointers (queues below 20), the queue chain selection, the per-queue
 * status bits, the general control (bit 0 enables 31 queues, bit 18 the
 * auto-active mode), the aggregation selection and the enable control.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (SCD_SRAM_BASE_ADDR, SCD_DRAM_BASE_ADDR, SCD_TXFACT, SCD_QUEUE_WRPTR,
 * SCD_QUEUE_RDPTR, SCD_QUEUECHAIN_SEL, SCD_QUEUE_STATUS_BITS, SCD_GP_CTRL and
 * its bits, SCD_AGGR_SEL and SCD_EN_CTRL) and iwl-scd.h
 * (iwl_scd_activate_fifos: the FIFO mask).
 */
#define INTEL_WIFI_GEN1_PRPH_SCD_SRAM_BASE	0xa02c00U
#define INTEL_WIFI_GEN1_PRPH_SCD_DRAM_BASE	0xa02c08U
#define INTEL_WIFI_GEN1_PRPH_SCD_TX_FIFOS	0xa02c10U
#define INTEL_WIFI_GEN1_PRPH_SCD_WRITE(queue)	(0xa02c18U + 4U * (queue))
#define INTEL_WIFI_GEN1_PRPH_SCD_READ(queue)	(0xa02c68U + 4U * (queue))
#define INTEL_WIFI_GEN1_PRPH_SCD_CHAIN		0xa02ce8U
#define INTEL_WIFI_GEN1_PRPH_SCD_STATUS(queue)	(0xa02d0cU + 4U * (queue))
#define INTEL_WIFI_GEN1_PRPH_SCD_CONTROL	0xa02da8U
#define INTEL_WIFI_GEN1_PRPH_SCD_CONTROL_31_QUEUES 0x00000001U
#define INTEL_WIFI_GEN1_PRPH_SCD_CONTROL_AUTO_ACTIVE 0x00040000U
#define INTEL_WIFI_GEN1_PRPH_SCD_AGGREGATION	0xa02e48U
#define INTEL_WIFI_GEN1_PRPH_SCD_ENABLE		0xa02e54U
#define INTEL_WIFI_GEN1_PRPH_SCD_TX_FIFOS_ALL	0x000000ffU

/*
 * A queue's status bits: the FIFO it feeds (bits 2:0), active (bit 3), the
 * window status (bit 4), the scheduler's own activation (bit 19) and the mask
 * of the fields the scheduler keeps (0x017f0000).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (SCD_QUEUE_STTS_REG_POS_TXF, _POS_ACTIVE, _POS_WSL, _POS_SCD_ACT_EN and
 * SCD_QUEUE_STTS_REG_MSK).
 */
#define INTEL_WIFI_GEN1_SCD_STATUS_FIFO_SHIFT	0U
#define INTEL_WIFI_GEN1_SCD_STATUS_ACTIVE	0x00000008U
#define INTEL_WIFI_GEN1_SCD_STATUS_WINDOW	0x00000010U
#define INTEL_WIFI_GEN1_SCD_STATUS_ACT_EN	0x00080000U
#define INTEL_WIFI_GEN1_SCD_STATUS_KEPT		0x017f0000U

/*
 * The scheduler's SRAM: the queue contexts (8 bytes per queue) from 0x600,
 * the TX status from 0x6a0 and the translation table from 0x7e0; the driver
 * clears 0x600 up to 0x81c, 135 words, for 31 queues.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (SCD_CONTEXT_MEM_LOWER_BOUND, SCD_CONTEXT_QUEUE_OFFSET,
 * SCD_TX_STTS_QUEUE_OFFSET and SCD_TRANS_TBL_OFFSET_QUEUE) and pcie/gen1_2/tx.c
 * (iwl_pcie_tx_start: the words cleared).
 */
#define INTEL_WIFI_GEN1_SCD_CONTEXT		0x600U
#define INTEL_WIFI_GEN1_SCD_CONTEXT_SIZE	8U
#define INTEL_WIFI_GEN1_SCD_CLEAR_WORDS		135U

/*
 * The second word of a queue context: the window size (bits 6:0) and the
 * frame limit (bits 22:16), both 64 for the command queue; and the FIFO of the
 * command queue, 7.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (SCD_QUEUE_CTX_REG2_WIN_SIZE and SCD_QUEUE_CTX_REG2_FRAME_LIMIT),
 * iwl-trans.h (IWL_FRAME_LIMIT) and fw/api/txq.h (IWL_MVM_TX_FIFO_CMD).
 */
#define INTEL_WIFI_GEN1_SCD_FRAME_LIMIT		64U
#define INTEL_WIFI_GEN1_SCD_LIMIT_SHIFT		16U
#define INTEL_WIFI_GEN1_COMMAND_FIFO		7U

/*
 * PRPH: the MAC address words of the 8000 family.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (WFMP_MAC_ADDR_0 and WFMP_MAC_ADDR_1).
 */
#define INTEL_WIFI_GEN1_PRPH_WFMP_MAC_0		0xa03080U
#define INTEL_WIFI_GEN1_PRPH_WFMP_MAC_1		0xa03084U

/*
 * PRPH: the power manager's general word, written 0x01010101 before a load.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (WFPM_GP2) and pcie/gen1_2/trans.c (iwl_pcie_load_given_ucode_8000: the value).
 */
#define INTEL_WIFI_GEN1_PRPH_WFPM_GP2		0xa030b4U
#define INTEL_WIFI_GEN1_PRPH_WFPM_GP2_VALUE	0x01010101U

/*
 * PRPH: the persistence bit (bit 12) and its write protection (bit 12), 9000
 * family.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (HPM_DEBUG, PERSISTENCE_BIT, PREG_PRPH_WPROT_9000 and PREG_WFPM_ACCESS).
 */
#define INTEL_WIFI_GEN1_PRPH_HPM_DEBUG		0xa03440U
#define INTEL_WIFI_GEN1_PRPH_WRITE_PROTECT	0xa04ce0U
#define INTEL_WIFI_GEN1_PRPH_PERSISTENCE	0x00001000U

/*
 * PRPH: the MSI enable of the 9000 family (bit 24).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-prph.h
 * (UREG_CHICK and UREG_CHICK_MSI_ENABLE).
 */
#define INTEL_WIFI_GEN1_PRPH_UREG_CHICK		0xa05c00U
#define INTEL_WIFI_GEN1_PRPH_UREG_CHICK_MSI	0x01000000U

/*
 * PRPH: the 9000 family's receive queue 0: the free ring base (64 bits), its
 * write and read indices, the used ring base (64 bits), its write index, the
 * status base (64 bits); the receive FIFO's general configuration and status
 * (idle at bit 31), the active queues and the DMA configuration.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (RFH_Q0_FRBDCB_BA_LSB, RFH_Q0_FRBDCB_WIDX, RFH_Q0_FRBDCB_RIDX,
 * RFH_Q0_URBDCB_BA_LSB, RFH_Q0_URBDCB_WIDX, RFH_Q0_URBD_STTS_WPTR_LSB,
 * RFH_GEN_CFG, RFH_GEN_STATUS and its bit 31, RFH_RXF_RXQ_ACTIVE
 * and RFH_RXF_DMA_CFG).
 */
#define INTEL_WIFI_GEN1_PRPH_RX_FREE_BASE	0xa08000U
#define INTEL_WIFI_GEN1_PRPH_RX_FREE_WRITE	0xa08080U
#define INTEL_WIFI_GEN1_PRPH_RX_FREE_READ	0xa080c0U
#define INTEL_WIFI_GEN1_PRPH_RX_USED_BASE	0xa08100U
#define INTEL_WIFI_GEN1_PRPH_RX_USED_WRITE	0xa08180U
#define INTEL_WIFI_GEN1_PRPH_RX_STATUS_BASE	0xa08200U
#define INTEL_WIFI_GEN1_PRPH_RX_GENERAL		0xa09800U
#define INTEL_WIFI_GEN1_PRPH_RX_GENERAL_STATUS	0xa09808U
#define INTEL_WIFI_GEN1_PRPH_RX_GENERAL_IDLE	0x80000000U
#define INTEL_WIFI_GEN1_PRPH_RX_ACTIVE		0xa0980cU
#define INTEL_WIFI_GEN1_PRPH_RX_DMA		0xa09820U

/*
 * The descriptors.
 *
 * A TFD is 128 bytes: byte 3 holds the number of transfer buffers in its low
 * 5 bits, and up to 20 buffers follow from byte 4, 6 bytes each (the low 32
 * address bits, then a 16-bit word of length << 4 | address bits 35:32).  A
 * queue's ring has 256 TFDs.  The byte-count table has 320 16-bit entries per
 * queue for 31 queues; an entry is the frame's length in dwords | station <<
 * 12, and the first 64 entries are written twice (also at 256 + index).
 *
 * The 8000 family's receive descriptor is the buffer's address >> 8 in one
 * 32-bit word; the 9000 family's free descriptor is the buffer's address | its
 * 12-bit buffer id in one 64-bit word, and its used descriptor the buffer id
 * in the low 12 bits of a 32-bit word.  The receive status starts with the
 * 12-bit index of the last closed buffer.
 *
 * A receive buffer is 4 KiB.  Each packet in it starts with a 32-bit word
 * whose low 14 bits are its length after that word; packets are 64-byte
 * aligned, and the word 0x55550000 ends the buffer.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/iwl-fh.h
 * (struct iwl_tfd, struct iwl_tfd_tb, IWL_NUM_OF_TBS, TFD_QUEUE_SIZE_MAX,
 * TFD_QUEUE_BC_SIZE, struct iwl_rb_status and the RBD formats),
 * iwl-trans.h (IWL_MAX_TID_COUNT and the 31 queues of the 8000 and 9000
 * configurations) and pcie/gen1_2/rx.c (iwl_pcie_rx_handle_rb: the packet length,
 * the 64-byte step and FH_RSCSR_FRAME_INVALID).
 */
#define INTEL_WIFI_GEN1_TFD_SIZE		128U
#define INTEL_WIFI_GEN1_TFD_BUFFERS_MAX		20U
#define INTEL_WIFI_GEN1_TFD_RING_SIZE		256U
#define INTEL_WIFI_GEN1_ADDRESS_BITS		36U
#define INTEL_WIFI_GEN1_BYTE_COUNT_ENTRIES	320U
#define INTEL_WIFI_GEN1_BYTE_COUNT_DUPLICATED	64U
#define INTEL_WIFI_GEN1_BYTE_COUNT_QUEUES	31U
#define INTEL_WIFI_GEN1_RX_BUFFER_SIZE		4096U
#define INTEL_WIFI_GEN1_RX_PACKET_ALIGN		64U
#define INTEL_WIFI_GEN1_RX_PACKET_END		0x55550000U
#define INTEL_WIFI_GEN1_RX_LENGTH_MASK		0x3fffU
#define INTEL_WIFI_GEN1_RX_INDEX_MASK		0x0fffU

#endif

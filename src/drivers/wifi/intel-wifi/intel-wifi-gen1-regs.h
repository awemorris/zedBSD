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
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/iwl-csr.h,
 * iwl-fh.h, iwl-prph.h and iwl-scd.h (the register offsets and bits named in
 * each comment below, by their Linux names), iwl-trans.h (IWL_FRAME_LIMIT)
 * and fw/api/txq.h (IWL_MVM_TX_FIFO_CMD).
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_GEN1_REGS_H
#define KERN_DRIVERS_INTEL_WIFI_GEN1_REGS_H

/*
 * The hardware interface configuration (CSR_HW_IF_CONFIG_REG): the NIC-ready
 * handshake (bit 22), the L1A wake (bit 19), the prepare request (bit 27),
 * and the PHY and MAC identity fields the driver writes from the firmware's
 * PHY SKU (type 11:10, dash 13:12, step 15:14, MAC step and dash 3:0, MAC_SI
 * bit 8, RADIO_SI bit 9).
 */
#define INTEL_WIFI_GEN1_HW_CONFIG		0x000U
#define INTEL_WIFI_GEN1_HW_CONFIG_NIC_READY	0x00400000U
#define INTEL_WIFI_GEN1_HW_CONFIG_L1A_WAKE	0x00080000U
#define INTEL_WIFI_GEN1_HW_CONFIG_PREPARE	0x08000000U
#define INTEL_WIFI_GEN1_HW_CONFIG_PHY_TYPE_SHIFT 10U
#define INTEL_WIFI_GEN1_HW_CONFIG_PHY_DASH_SHIFT 12U
#define INTEL_WIFI_GEN1_HW_CONFIG_PHY_STEP_SHIFT 14U
#define INTEL_WIFI_GEN1_HW_CONFIG_NIC_MASK	0x0000ff0fU

/* The interrupt coalescing byte (CSR_INT_COALESCING): 0x40, 2048 us. */
#define INTEL_WIFI_GEN1_INT_COALESCING		0x004U
#define INTEL_WIFI_GEN1_INT_COALESCING_DEFAULT	0x40U

/*
 * The periodic RX interrupt byte (the high byte of CSR_INT_PERIODIC_REG): 0xff
 * arms one periodic interrupt of about 8 ms, 0 disarms it.
 */
#define INTEL_WIFI_GEN1_INT_PERIODIC		0x005U
#define INTEL_WIFI_GEN1_INT_PERIODIC_ARM	0xffU
#define INTEL_WIFI_GEN1_INT_PERIODIC_DISARM	0x00U

/*
 * The interrupt causes (CSR_INT, written one to clear) and their mask
 * (CSR_INT_MASK).  The running mask is FH_RX, HW_ERR, FH_TX, SW_ERR, RF_KILL,
 * SW_RX, WAKEUP, ALIVE and RX_PERIODIC; during the firmware load only FH_TX
 * is enabled.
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

/* The DMA engine's causes (CSR_FH_INT_STATUS, written one to clear). */
#define INTEL_WIFI_GEN1_FH_INT			0x010U
#define INTEL_WIFI_GEN1_FH_INT_TX_CHANNELS	0x00000003U

/* Reset (CSR_RESET): software reset, master disabled, stop master. */
#define INTEL_WIFI_GEN1_RESET			0x020U
#define INTEL_WIFI_GEN1_RESET_SW		0x00000080U
#define INTEL_WIFI_GEN1_RESET_MASTER_DISABLED	0x00000100U
#define INTEL_WIFI_GEN1_RESET_STOP_MASTER	0x00000200U

/*
 * General control (CSR_GP_CNTRL): MAC clock ready (bit 0), init done (bit 2),
 * MAC access request (bit 3), going to sleep (bit 4) and the hardware RF-kill
 * switch, set while the radio may transmit (bit 27).
 */
#define INTEL_WIFI_GEN1_GP_CONTROL		0x024U
#define INTEL_WIFI_GEN1_GP_CONTROL_CLOCK_READY	0x00000001U
#define INTEL_WIFI_GEN1_GP_CONTROL_INIT_DONE	0x00000004U
#define INTEL_WIFI_GEN1_GP_CONTROL_ACCESS_REQ	0x00000008U
#define INTEL_WIFI_GEN1_GP_CONTROL_RF_ENABLED	0x08000000U

/* The hardware revision (CSR_HW_REV): MAC type 15:4, step 3:0. */
#define INTEL_WIFI_GEN1_HW_REVISION		0x028U

/* PCIe link power (CSR_GIO_REG): L0S disabled. */
#define INTEL_WIFI_GEN1_GIO			0x03cU
#define INTEL_WIFI_GEN1_GIO_L0S_DISABLED	0x00000002U

/*
 * The driver-to-firmware flags and their clear register (CSR_UCODE_DRV_GP1
 * and _CLR): software RF kill (bit 1), commands blocked (bit 2).
 */
#define INTEL_WIFI_GEN1_DRIVER_FLAGS		0x054U
#define INTEL_WIFI_GEN1_DRIVER_FLAGS_CLEAR	0x05cU
#define INTEL_WIFI_GEN1_DRIVER_FLAG_SW_RF_KILL	0x00000002U
#define INTEL_WIFI_GEN1_DRIVER_FLAG_CMD_BLOCKED	0x00000004U

/* The mailbox (CSR_MBOX_SET_REG): the OS is alive (bit 5). */
#define INTEL_WIFI_GEN1_MAILBOX			0x088U
#define INTEL_WIFI_GEN1_MAILBOX_OS_ALIVE	0x00000020U

/* The radio identity (CSR_HW_RF_ID): RF type 23:12, CDB bit 28. */
#define INTEL_WIFI_GEN1_RF_IDENTITY		0x09cU

/* The doorbell shadow control (CSR_MAC_SHADOW_REG_CTRL). */
#define INTEL_WIFI_GEN1_SHADOW_CONTROL		0x0a8U
#define INTEL_WIFI_GEN1_SHADOW_CONTROL_ALL	0x800fffffU

/* The PCIe chicken bits (CSR_GIO_CHICKEN_BITS): no L0S after L1A RX. */
#define INTEL_WIFI_GEN1_GIO_CHICKEN		0x100U
#define INTEL_WIFI_GEN1_GIO_CHICKEN_L1A_NO_L0S	0x00800000U

/* The debug timer and link power registers (CSR_DBG_HPET_MEM_REG, _LINK_PWR_MGMT). */
#define INTEL_WIFI_GEN1_HPET_MEMORY		0x240U
#define INTEL_WIFI_GEN1_HPET_MEMORY_VALUE	0xffff0000U
#define INTEL_WIFI_GEN1_LINK_POWER		0x250U
#define INTEL_WIFI_GEN1_LINK_POWER_REQUEST	0x80000000U

/* The MAC address strap and OTP words (9000). */
#define INTEL_WIFI_GEN1_MAC_OTP_0		0x380U
#define INTEL_WIFI_GEN1_MAC_OTP_1		0x384U
#define INTEL_WIFI_GEN1_MAC_STRAP_0		0x388U
#define INTEL_WIFI_GEN1_MAC_STRAP_1		0x38cU

/*
 * The device memory windows (HBUS_TARG_MEM_RADDR/RDAT, _WADDR/WDAT) and the
 * transmit doorbell (HBUS_TARG_WRPTR: write index | queue << 8).
 */
#define INTEL_WIFI_GEN1_MEMORY_READ_ADDRESS	0x40cU
#define INTEL_WIFI_GEN1_MEMORY_WRITE_ADDRESS	0x410U
#define INTEL_WIFI_GEN1_MEMORY_WRITE_DATA	0x418U
#define INTEL_WIFI_GEN1_MEMORY_READ_DATA	0x41cU
#define INTEL_WIFI_GEN1_TX_DOORBELL		0x460U
#define INTEL_WIFI_GEN1_TX_DOORBELL_QUEUE_SHIFT	8U

/* The keep-warm buffer's address >> 4 (FH_KW_MEM_ADDR_REG). */
#define INTEL_WIFI_GEN1_KEEP_WARM		0x197cU

/*
 * The base of a queue's TFD ring, address >> 8 (FH_MEM_CBBC_QUEUE): queues 0
 * to 15 at 0x19d0, 16 to 19 at 0x1bf0, 20 to 31 at 0x1b20.
 */
#define INTEL_WIFI_GEN1_CBBC_LOW		0x19d0U
#define INTEL_WIFI_GEN1_CBBC_MIDDLE		0x1bf0U
#define INTEL_WIFI_GEN1_CBBC_HIGH		0x1b20U

/*
 * The service channel (channel 9) that loads firmware chunks: the chunk's low
 * address (FH_TFDIB_CTRL0_REG(9)), its high address bits 35:32 << 28 and its
 * length (FH_TFDIB_CTRL1_REG(9)), and its device destination
 * (FH_SRVC_CHNL_SRAM_ADDR_REG(9)).  The load status (FH_UCODE_LOAD_STATUS)
 * tells the firmware which sections arrived.
 */
#define INTEL_WIFI_GEN1_SERVICE_ADDRESS_LOW	0x1948U
#define INTEL_WIFI_GEN1_SERVICE_ADDRESS_HIGH	0x194cU
#define INTEL_WIFI_GEN1_SERVICE_DESTINATION	0x19c8U
#define INTEL_WIFI_GEN1_LOAD_STATUS		0x1af0U
#define INTEL_WIFI_GEN1_SERVICE_CHANNEL		9U
#define INTEL_WIFI_GEN1_CHUNK_MAX		0x20000U

/*
 * The 8000 family's single receive queue: the status write pointer, the
 * descriptor ring base, its write index and read pointer
 * (FH_RSCSR_CHNL0_STTS_WPTR_REG, _RBDCB_BASE_REG, _WPTR, _RDPTR), and the
 * channel's configuration, write index and flush request
 * (FH_MEM_RCSR_CHNL0_CONFIG_REG, _RBDCB_WPTR, _FLUSH_RB_REQ).  The channel is
 * idle once bit 24 of FH_MEM_RSSR_RX_STATUS_REG is set.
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

/* The 9000 family's receive write index (RFH_Q0_FRBDCB_WIDX_TRG). */
#define INTEL_WIFI_GEN1_RX_MULTI_WRITE		0x1c80U

/*
 * A transmit channel's configuration and buffer status
 * (FH_TCSR_CHNL_TX_CONFIG_REG, _BUF_STS_REG), 0x20 apart; the TX chicken bits
 * (FH_TX_CHICKEN_BITS_REG, scheduler auto-retry bit 1) and the idle status of
 * every channel (FH_TSSR_TX_STATUS_REG, channel n idle at bit 16 + n).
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

/* PRPH: the CPU reset release (RELEASE_CPU_RESET, bit 24). */
#define INTEL_WIFI_GEN1_PRPH_CPU_RESET		0x300cU
#define INTEL_WIFI_GEN1_PRPH_CPU_RESET_RELEASE	0x01000000U

/* PRPH: the boot status words of the two CPUs (SB_CPU_1/2_STATUS). */
#define INTEL_WIFI_GEN1_PRPH_CPU1_STATUS	0xa01e30U
#define INTEL_WIFI_GEN1_PRPH_CPU2_STATUS	0xa01e34U

/*
 * PRPH: the extended address space bit (LMPM_CHICK bit 0), set while a chunk
 * goes to device addresses 0x40000 to 0x57fff.
 */
#define INTEL_WIFI_GEN1_PRPH_LMPM_CHICK		0xa01ff8U
#define INTEL_WIFI_GEN1_PRPH_EXTENDED_ADDRESS	0x00000001U
#define INTEL_WIFI_GEN1_EXTENDED_FIRST		0x40000U
#define INTEL_WIFI_GEN1_EXTENDED_LAST		0x57fffU

/*
 * PRPH: the scheduler (SCD_*).  Its SRAM base, the byte-count table's DRAM
 * base >> 10, the TX FIFO activation, the per-queue write and read pointers
 * (queues below 20), the queue chain selection, the per-queue status bits,
 * the general control (bit 0 enables 31 queues, bit 18 the auto-active mode),
 * the aggregation selection and the enable control.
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
 * A queue's status bits (SCD_QUEUE_STTS_REG_*): the FIFO it feeds (bits 2:0),
 * active (bit 3), the window status (bit 4), the scheduler's own activation
 * (bit 19) and the mask of the fields the scheduler keeps (0x017f0000).
 */
#define INTEL_WIFI_GEN1_SCD_STATUS_FIFO_SHIFT	0U
#define INTEL_WIFI_GEN1_SCD_STATUS_ACTIVE	0x00000008U
#define INTEL_WIFI_GEN1_SCD_STATUS_WINDOW	0x00000010U
#define INTEL_WIFI_GEN1_SCD_STATUS_ACT_EN	0x00080000U
#define INTEL_WIFI_GEN1_SCD_STATUS_KEPT		0x017f0000U

/*
 * The scheduler's SRAM: the queue contexts (8 bytes per queue) from 0x600,
 * the TX status from 0x6a0 and the translation table from 0x7e0; the driver
 * clears 0x600 up to 0x81c, 135 words.
 */
#define INTEL_WIFI_GEN1_SCD_CONTEXT		0x600U
#define INTEL_WIFI_GEN1_SCD_CONTEXT_SIZE	8U
#define INTEL_WIFI_GEN1_SCD_CLEAR_WORDS		135U

/*
 * The second word of a queue context (SCD_QUEUE_CTX_REG2): the window size
 * (bits 6:0) and the frame limit (bits 22:16), both 64 (IWL_FRAME_LIMIT) for
 * the command queue; and the FIFO of the command queue (IWL_MVM_TX_FIFO_CMD).
 */
#define INTEL_WIFI_GEN1_SCD_FRAME_LIMIT		64U
#define INTEL_WIFI_GEN1_SCD_LIMIT_SHIFT		16U
#define INTEL_WIFI_GEN1_COMMAND_FIFO		7U

/* PRPH: the MAC address words of the 8000 family's WFMP (WFMP_MAC_ADDR_0/1). */
#define INTEL_WIFI_GEN1_PRPH_WFMP_MAC_0		0xa03080U
#define INTEL_WIFI_GEN1_PRPH_WFMP_MAC_1		0xa03084U

/* PRPH: the power manager's general word (WFPM_GP2), written 0x01010101. */
#define INTEL_WIFI_GEN1_PRPH_WFPM_GP2		0xa030b4U
#define INTEL_WIFI_GEN1_PRPH_WFPM_GP2_VALUE	0x01010101U

/*
 * PRPH: the persistence bit (HPM_DEBUG bit 12) and its write protection
 * (PREG_PRPH_WPROT_9000 bit 12), 9000 family.
 */
#define INTEL_WIFI_GEN1_PRPH_HPM_DEBUG		0xa03440U
#define INTEL_WIFI_GEN1_PRPH_WRITE_PROTECT	0xa04ce0U
#define INTEL_WIFI_GEN1_PRPH_PERSISTENCE	0x00001000U

/* PRPH: the MSI enable of the 9000 family (UREG_CHICK bit 24). */
#define INTEL_WIFI_GEN1_PRPH_UREG_CHICK		0xa05c00U
#define INTEL_WIFI_GEN1_PRPH_UREG_CHICK_MSI	0x01000000U

/*
 * PRPH: the 9000 family's receive queue 0: the free ring base (64 bits), its
 * write and read indices, the used ring base (64 bits), its write index, the
 * status base (64 bits); the receive FIFO's general configuration and status
 * (idle at bit 31), the active queues and the DMA configuration.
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

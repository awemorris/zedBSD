/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Realtek RTL8111/8168 family of PCI Express Gigabit Ethernet
 * controllers.
 *
 * The controller has one memory BAR of byte, word and longword registers.
 * Its version is read from the transmit configuration register and picks
 * the per-chip steps; a version the driver's table does not list is left
 * alone.  A transmit ring and a receive ring of 16-byte descriptors carry
 * the frames, and one interrupt vector reports them.
 *
 * At attach the controller is taken back from its own firmware and reset
 * with its interrupts masked, the rings are allocated, and the controller
 * is published as a network interface under the station address the chip
 * holds.  The controller does not reach memory and the interface has no
 * carrier until the interface is opened: opening sets the PCI Express PHY,
 * the PHY and the MAC up with the chip version's values, keeps the link
 * from Energy Efficient Ethernet, hands the rings to the controller and
 * turns bus mastering on, and closing reverses that.  Besides its own
 * registers the controller is reached through windows onto its MAC's OCP
 * space, its extended MAC space (ERI), its PCI Express PHY and the PCI
 * function's configuration space (CSI); the PHY is reached through its OCP
 * window.
 *
 * Frames are received and sent in the network worker's poll, which an
 * interrupt (a frame received or sent) or the link thread wakes; the
 * packets of sent frames go back to the stack (net_device_tx_done).  The
 * link thread, which lives as long as the system, reads the PHY's state
 * twice a second, follows it with the carrier, and restarts a controller
 * whose transmit ring has stopped moving or still holds frames when the
 * link went down.
 * Suspending the system closes an open interface and resuming opens it
 * again.
 */

#include <drivers/ethernet/rtl8168.h>

#include <drivers/generic/dma.h>
#include <drivers/pci/pci.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/boot.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/net/packet-buf.h>
#include <drivers/kapi/platform.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/sched-priority.h>
#include <uapi/errno.h>

#include <stdbool.h>
#include <stdint.h>

#include "rtl8168-format.h"

/*
 * The PCI identity of the controllers.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl8169_pci_tbl, the entry for device 0x8168); FreeBSD 15.0-RELEASE-p12
 * sys/dev/rl/if_rlreg.h (RT_VENDORID, RT_DEVICEID_8168).
 */
#define RTL8168_PCI_VENDOR_REALTEK	0x10ecU
#define RTL8168_PCI_DEVICE_8168		0x8168U

/*
 * The smallest memory BAR the driver takes for the registers: the
 * registers it uses end well below 256 bytes.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (R8169_REGS_SIZE).
 */
#define RTL8168_REGISTER_BAR_MINIMUM	0x100U

/*
 * The controller's registers: the station address, the command, the
 * interrupt mask and status, the transmit and receive configurations, the
 * miscellaneous register that holds the receive data gate, and the one
 * that reports the FIFOs' state.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_registers: MAC0, ChipCmd, IntrMask, IntrStatus, TxConfig,
 * RxConfig, MCU, MISC); FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_IDR0, RL_COMMAND, RL_IMR, RL_ISR, RL_TXCFG, RL_RXCFG, RL_MISC);
 * OpenBSD sys/dev/ic/rtl81x9reg.h 1.105 (the same names).
 */
#define RTL8168_REG_STATION		0x0000U
#define RTL8168_REG_COMMAND		0x0037U
#define RTL8168_REG_INTERRUPT_MASK	0x003cU
#define RTL8168_REG_INTERRUPT_STATUS	0x003eU
#define RTL8168_REG_TX_CONFIG		0x0040U
#define RTL8168_REG_RX_CONFIG		0x0044U
#define RTL8168_REG_MCU_COMMAND		0x00d3U
#define RTL8168_REG_MISC		0x00f0U

/*
 * The fields of those registers: the command's reset bit, the receive
 * configuration's frame-acceptance bits, the transmit queue's empty flag,
 * the FIFOs' empty flags, and the gate that cuts the receive data path.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (CmdReset; RX_CONFIG_ACCEPT_MASK; TXCFG_EMPTY; RX_EMPTY, TX_EMPTY,
 * RXTX_EMPTY; RXDV_GATED_EN); FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_CMD_RESET, RL_TXCFG_QUEUE_EMPTY) and sys/dev/re/if_re.c (re_stop,
 * the RL_MISC bit 0x00080000).
 */
#define RTL8168_COMMAND_RESET		0x10U
#define RTL8168_RX_CONFIG_FILTER_MASK	0x0000003fU
#define RTL8168_TX_CONFIG_QUEUE_EMPTY	0x00000800U
#define RTL8168_MCU_RX_FIFO_EMPTY	0x10U
#define RTL8168_MCU_TX_FIFO_EMPTY	0x20U
#define RTL8168_MISC_RX_GATE		0x00080000U

/*
 * The interrupt sources, as the 16-bit status register has them, and the
 * ones the driver unmasks while the interface is open.  Frames sent are
 * among them, so the poll reclaims the transmit ring and gives the packets
 * back to the stack without waiting for a frame to arrive.  A system error
 * is recorded when the status shows it but is never unmasked, as some
 * parts raise it for no reason.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_register_content: SYSErr, LinkChg, TxErr, TxOK, RxErr, RxOK;
 * the interrupt mask set up in rtl_set_irq_mask); OpenBSD
 * sys/dev/ic/rtl81x9reg.h 1.105 (RL_ISR_SYSTEM_ERR, RL_ISR_LINKCHG,
 * RL_ISR_TX_ERR, RL_ISR_RX_ERR, RL_ISR_RX_OK).
 */
#define RTL8168_INTERRUPT_RX_OK			0x0001U
#define RTL8168_INTERRUPT_RX_ERROR		0x0002U
#define RTL8168_INTERRUPT_TX_OK			0x0004U
#define RTL8168_INTERRUPT_TX_ERROR		0x0008U
#define RTL8168_INTERRUPT_LINK_CHANGE		0x0020U
#define RTL8168_INTERRUPT_SYSTEM_ERROR		0x8000U
#define RTL8168_INTERRUPTS_RUNNING		(RTL8168_INTERRUPT_RX_OK | RTL8168_INTERRUPT_RX_ERROR | \
						 RTL8168_INTERRUPT_TX_OK | RTL8168_INTERRUPT_TX_ERROR | \
						 RTL8168_INTERRUPT_LINK_CHANGE)

/*
 * The transmit configuration's version of each controller the driver
 * knows.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_chip_infos, the RTL8168h entry: 0x541 under the mask 0x7cf, shifted
 * to the register's bit 20).
 */
#define RTL8168_VERSION_8168H		0x54100000U

/*
 * The PCI Express capability's link control register and the power
 * management bits in it (PCI Express Base Specification, the Link Control
 * register: ASPM Control in bits 1:0, Enable Clock Power Management in
 * bit 8).
 */
#define RTL8168_PCI_CAPABILITY_EXPRESS	0x10U
#define RTL8168_PCI_EXPRESS_LINK_CONTROL	0x10U
#define RTL8168_PCI_LINK_ASPM_MASK	0x0003U
#define RTL8168_PCI_LINK_CLOCK_PM	0x0100U

/*
 * The PCI Express capability's device control register, its Max Read
 * Request Size field (bits 14:12, 128 bytes shifted left by the field) and
 * the size the driver asks for: 4096 bytes, so that the controller fetches a
 * whole frame it sends with one read request.  With the 512 bytes firmware
 * commonly leaves, the controller's reads of the frames on a PCI Express
 * 1.x lane do not keep up with the wire, and the transmitter runs at about
 * 820 Mbit/s with its ring full.
 *
 * Values referenced: PCI Express Base Specification, the Device Control
 * register; Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_jumbo_config, pcie_set_readrq with 4096 without jumbo frames);
 * FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c (re_set_jumbo,
 * pci_set_max_read_req with 4096 without jumbo frames).
 */
#define RTL8168_PCI_EXPRESS_DEVICE_CONTROL	0x08U
#define RTL8168_PCI_READ_REQUEST_MASK	0x7000U
#define RTL8168_PCI_READ_REQUEST_4096	0x5000U

/*
 * The rings: descriptors per ring, the bytes of a descriptor, of a receive
 * buffer and of a transmit bounce buffer, which hold a whole frame, and
 * the alignments.  The receive ring holds about 6 ms of full-size frames
 * at 1 Gbit/s, for the network worker's pauses.  The transmit ring holds
 * as many, which bounds the wait of a frame queued behind a bulk stream
 * (about 6 ms at 1 Gbit/s, 60 ms at 100 Mbit/s).  One TCP connection may
 * keep more segments unacknowledged (768 on the 64-bit machines), so a
 * stream is now and then refused for want of a descriptor; a full ring
 * refuses a frame with ENOBUFS, which TCP keeps and sends again, so the
 * refusal costs no data.  Both counts are powers of two, as the ring counters
 * wrap.  The controller has no ring-size register: the end-of-ring bit of
 * the last descriptor closes the ring.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (NUM_TX_DESC, which is 256: a larger ring here is the driver's choice);
 * FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h (RL_RING_ALIGN).
 */
#define RTL8168_TX_COUNT		512U
#define RTL8168_RX_COUNT		512U
#define RTL8168_DESCRIPTOR_BYTES	16U
#define RTL8168_BUFFER_BYTES		2048U
#define RTL8168_RING_ALIGNMENT		256U

/*
 * The DMA address width the controller drives: its descriptor rings and
 * the buffers its descriptors name take 64-bit addresses, written as a low
 * and a high half.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_init_one, dma_set_mask_and_coherent with DMA_BIT_MASK(64)).
 */
#define RTL8168_DMA_BITS		64U
#define RTL8168_BUFFER_ALIGNMENT	64U

/*
 * The bounded waits, as a number of polls and the delay between two.  The
 * MAC reset and the FIFO drain follow the other drivers' loops; the gate
 * needs a moment before the FIFOs are looked at.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_reset, rtl_loop_wait_low(..., 100, 100); rtl_enable_rxdvgate,
 * fsleep(2000); rtl_wait_txrx_fifo_empty, rtl_loop_wait_high(..., 100, 42)).
 */
#define RTL8168_RESET_POLLS		100U
#define RTL8168_RESET_POLL_US		100U
#define RTL8168_DRAIN_POLLS		42U
#define RTL8168_DRAIN_POLL_US		100U
#define RTL8168_GATE_SETTLE_US		2000U

/*
 * The registers the interface's bring-up and its traffic use: the
 * multicast hash, the ring addresses, the transmit poll, the configuration
 * lock and the configuration registers behind it, the PHY status, the
 * PHY's access window, the receive size limit, the checksum and ring
 * mode command, the interrupt moderation, the receive ring's address and
 * the transmit size limit.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_registers: MAR0, TxDescStartAddrLow, TxDescStartAddrHigh,
 * TxPoll, Cfg9346, Config1, Config2, Config5, PHYstatus, RxMaxSize,
 * CPlusCmd, IntrMitigate, RxDescAddrLow, RxDescAddrHigh, MaxTxPacketSize);
 * FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h (RL_MAR0, RL_MAR4,
 * RL_TXLIST_ADDR_LO, RL_TXLIST_ADDR_HI, RL_GTXSTART, RL_EECMD, RL_CFG1,
 * RL_CFG2, RL_CFG5, RL_GMEDIASTAT, RL_MAXRXPKTLEN, RL_CPLUS_CMD,
 * RL_INTRMOD, RL_RXLIST_ADDR_LO, RL_RXLIST_ADDR_HI, RL_EARLY_TX_THRESH).
 * The PHY's access window is the one the RTL8125's driver in this tree
 * also takes; OpenBSD sys/dev/pci/if_rge.c 1.48 (RGE_PHYOCP).
 */
#define RTL8168_REG_MULTICAST_LOW	0x0008U
#define RTL8168_REG_MULTICAST_HIGH	0x000cU
#define RTL8168_REG_TX_RING_LOW		0x0020U
#define RTL8168_REG_TX_RING_HIGH	0x0024U
#define RTL8168_REG_TX_POLL		0x0038U
#define RTL8168_REG_CONFIG_LOCK		0x0050U
#define RTL8168_REG_CONFIG1		0x0052U
#define RTL8168_REG_CONFIG2		0x0053U
#define RTL8168_REG_CONFIG5		0x0056U
#define RTL8168_REG_PHY_STATUS		0x006cU
#define RTL8168_REG_PHY_OCP		0x00b8U
#define RTL8168_REG_RX_MAX_SIZE		0x00daU
#define RTL8168_REG_C_PLUS_COMMAND	0x00e0U
#define RTL8168_REG_INTERRUPT_MODERATION	0x00e2U
#define RTL8168_REG_RX_RING_LOW		0x00e4U
#define RTL8168_REG_RX_RING_HIGH	0x00e8U
#define RTL8168_REG_TX_MAX_SIZE		0x00ecU

/*
 * The fields of those registers: what unlocks and locks the configuration
 * registers, the transmit command that polls the normal queue, the
 * commands that start the transmitter and the receiver, the driver-loaded
 * flag, the chip's clock request and ASPM enables, and the largest frame
 * the receiver takes, in bytes.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (Cfg9346_Unlock, Cfg9346_Lock; NPQ; CmdTxEnb, CmdRxEnb; ClkReqEn;
 * ASPM_en); FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_EEMODE_WRITECFG, RL_EEMODE_OFF; RL_TXSTART_START; RL_CMD_TX_ENB,
 * RL_CMD_RX_ENB; RL_CFG1_DRVLOAD) and sys/dev/re/if_re.c (re_init_locked,
 * the write of RL_MAXRXPKTLEN).
 */
#define RTL8168_CONFIG_UNLOCK		0xc0U
#define RTL8168_CONFIG_LOCK		0x00U
#define RTL8168_TX_POLL_NORMAL		0x40U
#define RTL8168_COMMAND_TX_ENABLE	0x04U
#define RTL8168_COMMAND_RX_ENABLE	0x08U
#define RTL8168_CONFIG1_DRIVER_LOADED	0x20U
#define RTL8168_CONFIG2_CLOCK_REQUEST	0x80U
#define RTL8168_CONFIG5_ASPM		0x01U
#define RTL8168_RX_MAX_SIZE		2048U

/*
 * What the configuration registers are set to when the interface opens: the
 * ring-mode command (the PCI multiple read and write, receive checksum
 * verdicts, statistics counters off, and the extra bit the vendor's
 * driver also sets), the transmit configuration (the shortest gap between
 * frames, an unlimited DMA burst and the FIFO the chip sizes itself), the
 * transmit size limit in units of 128 bytes, and the receive configuration
 * (an interrupt per 128 descriptors, multiple receive requests, an
 * unlimited DMA burst and the early receive turned off) with the three
 * kinds of frame the interface accepts.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_init_locked: the RL_CPLUS_CMD value of a controller with
 * RL_FLAG_MACSTAT) and sys/dev/rl/if_rlreg.h (RL_CPLUSCMD_PCI_MRW,
 * RL_CPLUSCMD_RXCSUM_ENB, RL_CPLUSCMD_MACSTAT_DIS, RL_RXCFG_RX_INDIV,
 * RL_RXCFG_RX_MULTI, RL_RXCFG_RX_BROAD); Linux v7.2
 * drivers/net/ethernet/realtek/r8169_main.c (rtl_set_tx_config_registers
 * with TXCFG_AUTO_FIFO; rtl_hw_start_8168, EarlySize; rtl_init_rxcfg, the
 * RTL_GIGA_MAC_VER_40 to RTL_GIGA_MAC_VER_52 value).
 */
#define RTL8168_C_PLUS_COMMAND		0x00a9U
#define RTL8168_TX_CONFIG		0x03000780U
#define RTL8168_TX_MAX_SIZE		0x27U
#define RTL8168_RX_CONFIG_BASE		0x0000cf00U
#define RTL8168_RX_ACCEPT_OWN		0x00000002U
#define RTL8168_RX_ACCEPT_MULTICAST	0x00000004U
#define RTL8168_RX_ACCEPT_BROADCAST	0x00000008U
#define RTL8168_MULTICAST_ALL		0xffffffffU

/*
 * The controller's windows onto its other register spaces: the
 * configuration space of the PCI function (CSI), the extended MAC space
 * (ERI), the PCI Express PHY (EPHY) and the MAC's OCP space.  Each window
 * takes an address and, for a write, the data with the flag set.  The flag
 * reports the end of the access: it rises when the data a read asked for is
 * ready and falls when a write is done.  The MAC's OCP window answers at
 * once.  An ERI access names the bytes of the longword it touches.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_registers: CSIDR, CSIAR, ERIDR, ERIAR, EPHYAR, OCPDR;
 * CSIAR_FLAG, CSIAR_BYTE_ENABLE, CSIAR_ADDR_MASK; ERIAR_FLAG,
 * ERIAR_MASK_SHIFT, ERIAR_MASK_0001, ERIAR_MASK_0011, ERIAR_MASK_1111;
 * EPHYAR_FLAG, EPHYAR_REG_MASK, EPHYAR_REG_SHIFT, EPHYAR_DATA_MASK;
 * OCPAR_FLAG; rtl_csi_write, the function number; r8168_mac_ocp_write,
 * the address shifted by 15).
 */
#define RTL8168_REG_CSI_DATA		0x0064U
#define RTL8168_REG_CSI_ADDRESS		0x0068U
#define RTL8168_REG_ERI_DATA		0x0070U
#define RTL8168_REG_ERI_ADDRESS		0x0074U
#define RTL8168_REG_EPHY		0x0080U
#define RTL8168_REG_MAC_OCP		0x00b0U
#define RTL8168_WINDOW_FLAG		0x80000000U
#define RTL8168_WINDOW_DATA_MASK	0x0000ffffU
#define RTL8168_CSI_BYTE_ENABLE		0x0000f000U
#define RTL8168_CSI_ADDRESS_MASK	0x00000fffU
#define RTL8168_CSI_FUNCTION_SHIFT	16U
#define RTL8168_ERI_BYTES_SHIFT		12U
#define RTL8168_ERI_BYTE_0		0x1U
#define RTL8168_ERI_BYTES_0_1		0x3U
#define RTL8168_ERI_BYTES_ALL		0xfU
#define RTL8168_EPHY_REG_MASK		0x1fU
#define RTL8168_EPHY_REG_SHIFT		16U
#define RTL8168_MAC_OCP_ADDRESS_SHIFT	15U

/*
 * The bounded waits of the windows, as a number of polls and the delay
 * between two, and the pause the PCI Express PHY takes after each write.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (_rtl_eri_write and _rtl_eri_read, 100 polls of 100 us; rtl_ephy_write
 * and rtl_ephy_read, 100 polls of 10 us and the udelay(10); rtl_csi_write
 * and rtl_csi_read, 100 polls of 10 us).
 */
#define RTL8168_ERI_POLLS		100U
#define RTL8168_ERI_POLL_US		100U
#define RTL8168_EPHY_POLLS		100U
#define RTL8168_EPHY_POLL_US		10U
#define RTL8168_EPHY_SETTLE_US		10U
#define RTL8168_CSI_POLLS		100U
#define RTL8168_CSI_POLL_US		10U

/*
 * Taking the MAC back from the controller's own firmware: the MCU
 * register's flags that the firmware's out-of-band mode holds the MAC and
 * that the link list the two share is ready, the MAC OCP register whose
 * two bits hand the list over, the pause after the receiver and the
 * transmitter stop, and the wait for the list.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (NOW_IS_OOB, LINK_LIST_RDY; rtl_hw_init_8168g, the register 0xe8de and
 * its bits 14 and 15, msleep(1); r8168g_wait_ll_share_fifo_ready, 42 polls
 * of 100 us).
 */
#define RTL8168_MCU_OUT_OF_BAND		0x80U
#define RTL8168_MCU_LINK_LIST_READY	0x02U
#define RTL8168_MAC_OCP_LINK_LIST	0xe8deU
#define RTL8168_LINK_LIST_RELEASE	0x4000U
#define RTL8168_LINK_LIST_TAKE		0x8000U
#define RTL8168_LINK_LIST_POLLS		42U
#define RTL8168_LINK_LIST_POLL_US	100U
#define RTL8168_STOP_SETTLE_US		1000U

/*
 * The MAC OCP register of the chip's own L1 substates, whose low byte is
 * cleared with the chip's clock request and ASPM.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_aspm_clkreq_enable, the RTL_GIGA_MAC_VER_46 to
 * RTL_GIGA_MAC_VER_48 case of the register 0xe092).
 */
#define RTL8168_MAC_OCP_L1_SUBSTATES	0xe092U
#define RTL8168_L1_SUBSTATES_MASK	0x00ffU

/*
 * The PHY's registers in its OCP space that the RTL8168H's set-up writes:
 * the window onto the PHY's parameters (an address register and a data
 * register), the registers of the R-tune, the 10 Mbit/s and power-saving
 * modes, the ADC bias and the transmit filter's corner, and the counter
 * the MAC's millisecond timer is derived from; and the bits and values.
 * The PHY's page and register map to the OCP address as page * 16 +
 * (register - 16) * 2.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_phy_config.c
 * (rtl8168h_2_hw_phy_config, rtl8168g_enable_gphy_10m,
 * rtl8168g_disable_aldps, r8168g_phy_param: the pages 0x0a43, 0x0a42,
 * 0x0a44, 0x0bcf, 0x0bcd, registers and bits) and r8169_main.c
 * (rtl8168h_2_get_adc_bias_ioffset; rtl_hw_start_8168h_1, the page 0x0c42
 * register 0x13 and its mask 0x3fff; OCP_STD_PHY_BASE for the mapping).
 */
#define RTL8168_PHY_PARAMETER_ADDRESS	0xa436U
#define RTL8168_PHY_PARAMETER_DATA	0xa438U
#define RTL8168_PHY_RTUNE		0xa42cU
#define RTL8168_PHY_GPHY		0xa442U
#define RTL8168_PHY_POWER_SAVING	0xa430U
#define RTL8168_PHY_ADC_BIAS		0xbcfcU
#define RTL8168_PHY_FILTER_LEVEL	0xbcdcU
#define RTL8168_PHY_FILTER_CORNER	0xbcdeU
#define RTL8168_PHY_SAW_COUNT		0xc426U
#define RTL8168_PHY_SAW_COUNT_MASK	0x3fffU
#define RTL8168_PHY_FILTER_LEVEL_MASK	0x000fU
#define RTL8168_PHY_FILTER_LEVEL_SKIP	3U
#define RTL8168_MAC_OCP_ADC_SELECT	0xdd02U
#define RTL8168_MAC_OCP_ADC_DATA	0xdd00U
#define RTL8168_ADC_SELECT_BIAS		0x807dU
#define RTL8168_ADC_SELECT_SIGN		0x0080U
#define RTL8168_ADC_HIGH_MASK		0x7ff8U
#define RTL8168_ADC_LOW_MASK		0x0007U
#define RTL8168_ADC_SIGN		0x8000U
#define RTL8168_ADC_INVALID		0xffffU

/*
 * Energy Efficient Ethernet, which the driver turns off: the PHY's
 * advertisement of it at 100 Mbit/s and a gigabit (MMD 7, register 60, in
 * the PHY's OCP space), the PHY's own enable, and the MAC's enables in the
 * ERI space.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_phy_config.c
 * (rtl8168g_config_eee_phy, the page 0x0a43 register 0x11 bit 4); Linux
 * v6.12 drivers/net/ethernet/realtek/r8169_main.c (rtl8168_config_eee_mac,
 * the ERI 0x1b0 bits 0x0003); Linux 6.12.5 drivers/net/phy/realtek.c
 * (rtlgen_read_mmd, MDIO_MMD_AN MDIO_AN_EEE_ADV at 0xa5d0); IEEE
 * 802.3-2022 clause 45 (the EEE advertisement register 7.60: 100BASE-TX in
 * bit 1, 1000BASE-T in bit 2).
 */
#define RTL8168_PHY_EEE_ADVERTISE	0xa5d0U
#define RTL8168_PHY_EEE_ADVERTISE_BITS	0x0006U
#define RTL8168_PHY_EEE_ENABLE		0xa432U
#define RTL8168_PHY_EEE_ENABLE_BIT	0x0010U
#define RTL8168_ERI_EEE			0x01b0U
#define RTL8168_ERI_EEE_BITS		0x00000003U

/*
 * The MAC's own registers that the RTL8168H's set-up touches outside the
 * windows: the PCI Express power-management byte (its power-saving and
 * 10 Mbit/s transmit power-saving bits), the second miscellaneous byte
 * (the power-saving in D3cold) and the third configuration byte (the
 * L2/L3 ready bit); and the CSI longword whose top byte holds the ASPM
 * entry latencies.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_registers: DLLPR, MISC_1, Config3; PFM_EN, TX_10M_PS_EN,
 * PFM_D3COLD_EN, Rdy_to_L23; rtl_set_aspm_entry_latency, the CSI 0x070c and
 * its top byte; rtl_set_def_aspm_entry_latency, 0x27).
 */
#define RTL8168_REG_POWER_MANAGEMENT	0x00d0U
#define RTL8168_REG_MISC_1		0x00f2U
#define RTL8168_REG_CONFIG3		0x0054U
#define RTL8168_POWER_SAVING		0x40U
#define RTL8168_POWER_SAVING_TX_10M	0x80U
#define RTL8168_MISC_1_POWER_SAVING_D3COLD	0x40U
#define RTL8168_CONFIG3_READY_L2_L3	0x02U
#define RTL8168_CSI_ASPM_LATENCY	0x070cU
#define RTL8168_CSI_ASPM_LATENCY_MASK	0xff000000U
#define RTL8168_CSI_ASPM_LATENCY_VALUE	0x27000000U

/*
 * The MAC OCP register of the millisecond timer the MAC derives from the
 * PHY's counter, the counter's rate, and the timer's field.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_start_8168h_1: 16000000, the mask 0x0fff, the register 0xd412).
 */
#define RTL8168_MAC_OCP_MS_TIMER	0xd412U
#define RTL8168_MS_TIMER_RATE		16000000U
#define RTL8168_MS_TIMER_MASK		0x0fffU

/*
 * The MAC OCP register of the transmit idle time before the link enters
 * its low-power idle, and its value: a whole frame of the MTU with its
 * header and a margin.  Written although the low-power idle stays off.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_set_eee_txidle_timer, the RTL_GIGA_MAC_VER_46 case: the register
 * 0xe048, the MTU plus ETH_HLEN plus 0x20).
 */
#define RTL8168_MAC_OCP_EEE_TX_IDLE	0xe048U
#define RTL8168_EEE_TX_IDLE		(RTL8168_DEFAULT_MTU + RTL8168_HEADER_BYTES + 0x20U)

/*
 * One read-modify-write of a register: the bits cleared, then the bits
 * set.  A mask of every bit writes the value without reading the register.
 */
struct rtl8168_modify {
	uint16_t reg;
	uint16_t clear;
	uint16_t set;
};

/*
 * One step of the extended MAC space's set-up: the longword's address, the
 * bytes written, and, for a read-modify-write of the whole longword, the
 * bits cleared before the bits are set.
 */
struct rtl8168_ext_mac_step {
	uint16_t address;
	uint8_t bytes;
	uint8_t modify;
	uint32_t clear;
	uint32_t set;
};

/*
 * The PHY's own registers, reached through the controller's OCP window
 * that carries the PHY's standard registers at 0xa400 and two bytes apiece:
 * the control, the advertisement, the gigabit control, and the register
 * the PHY's wake-up writes; and the bits in them.  The window takes the
 * register's word address in its upper half and answers in its lower half
 * with a flag.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (OCP_STD_PHY_BASE; r8168g_mdio_read, the register's address as the base
 * plus twice the register); IEEE 802.3-2022 clause 22 (the control,
 * auto-negotiation advertisement and 1000BASE-T control registers and
 * their bits); FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c (re_attach,
 * the PHY wake-up writes of registers 0x1f and 0x0e).
 */
#define RTL8168_PHY_OCP_MII_BASE	0xa400U
#define RTL8168_MII_CONTROL		0U
#define RTL8168_MII_ADVERTISE		4U
#define RTL8168_MII_WAKE		0x0eU
#define RTL8168_MII_1000_CONTROL	9U
#define RTL8168_MII_CONTROL_RESET	0x8000U
#define RTL8168_MII_CONTROL_AUTONEG	0x1000U
#define RTL8168_MII_CONTROL_POWER_DOWN	0x0800U
#define RTL8168_MII_CONTROL_RESTART	0x0200U
#define RTL8168_MII_ADVERTISE_10	0x0020U
#define RTL8168_MII_ADVERTISE_10_FULL	0x0040U
#define RTL8168_MII_ADVERTISE_100	0x0080U
#define RTL8168_MII_ADVERTISE_100_FULL	0x0100U
#define RTL8168_MII_ADVERTISE_PAUSE	0x0400U
#define RTL8168_MII_ADVERTISE_PAUSE_ASYM	0x0800U
#define RTL8168_MII_1000_FULL		0x0200U
#define RTL8168_MII_1000_HALF		0x0100U
#define RTL8168_OCP_ADDRESS_SHIFT	16U
#define RTL8168_OCP_DATA_MASK		0x0000ffffU
#define RTL8168_OCP_BUSY		0x80000000U

/*
 * The bounded waits of the PHY: polls of the access window and the delay
 * between two, and polls of the PHY's reset bit and the delay between two.
 *
 * Values referenced: OpenBSD sys/dev/pci/if_rge.c 1.48 (rge_read_phy_ocp,
 * rge_write_phy_ocp, the 20000 polls of a microsecond; rge_phy_config, the
 * reset wait of 2500 polls of a millisecond).
 */
#define RTL8168_PHY_POLLS		20000U
#define RTL8168_PHY_POLL_US		1U
#define RTL8168_PHY_RESET_POLLS		2500U
#define RTL8168_PHY_RESET_POLL_MS	1U

/*
 * How the link thread paces itself: it reads the PHY every link interval
 * and wakes the network worker every poll interval, which picks up what a
 * lost interrupt left on the rings.  A transmit ring whose oldest frame
 * the controller has not taken for that many link intervals counts as
 * stopped; the controller is then restarted, up to that many times in a
 * row.
 */
#define RTL8168_LINK_MS			500U
#define RTL8168_POLL_MS			20U
#define RTL8168_STALL_CHECKS		4U
#define RTL8168_STALL_RESTARTS		3U

/*
 * How often the removal of the interrupt handler is retried when the
 * interrupt dispatcher still holds it, and the pause between two tries.
 */
#define RTL8168_IRQ_RELEASE_TRIES	10U
#define RTL8168_IRQ_RELEASE_US		1000U

/*
 * The interface's MTU, the shortest frame the wire carries and the longest
 * frame the interface sends and takes without the frame check sequence, and
 * how many controllers the driver serves.
 */
#define RTL8168_DEFAULT_MTU		1500U
#define RTL8168_MIN_FRAME		60U
#define RTL8168_FRAME_MAX		(RTL8168_DEFAULT_MTU + RTL8168_HEADER_BYTES)
#define RTL8168_MAX_DEVICES		4U

/*
 * The boot parameter that has the interfaces advertise TCP segmentation
 * offload (a frame of several descriptors, cut by the controller).  It is
 * off without it: other systems' drivers disagree on whether the large
 * send of these controllers is sound, so it is turned on only where it was
 * tried on the machine's own controller.
 */
#define RTL8168_TSO_TOKEN		"rtl8168.tso=on"

/* Marks a parameter that an interface passes but the callee does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * One attached controller.
 *
 * The lock serializes every register write after the interface has been
 * opened and the interrupt takes it too.  While the interface is not open
 * the interrupts are masked and nothing else touches the controller, so the
 * set-up that waits on the register windows may write without the lock.
 * An attached controller is kept for the life of the system.
 *
 * The transition mutex orders the changes of the interface's state: an
 * open, a close, a restart after a stalled transmit ring, a suspend and a
 * resume each hold it from start to end, so they never run into each other.
 * It is taken before the lock and never while holding it.
 */
struct rtl8168_device {
	struct spinlock lock;
	struct mutex transition;
	struct drv_pci_device *pci;
	struct drv_pci_enable_state enable_state;
	struct drv_pci_mapping mapping;
	struct drv_pci_irq irq;
	void *irq_cookie;
	/*
	 * What attach has taken so far, which a failed attach gives back in
	 * the reverse order.
	 */
	unsigned bar_index;
	unsigned bar_claimed;
	unsigned enable_saved;
	unsigned bar_mapped;
	unsigned irq_allocated;
	unsigned irq_established;
	unsigned descriptors_allocated;
	unsigned tx_buffers_allocated;
	unsigned rx_buffers_allocated;
	/*
	 * The rings, allocated at attach and kept: one coherent block of the
	 * transmit then the receive descriptors, the receive buffers by slot,
	 * and the transmit bounce buffers by slot for frames the controller
	 * cannot reach in place.
	 */
	struct drv_dma_device *dma;
	struct drv_dma_buffer descriptors;
	struct drv_dma_buffer tx_buffers;
	struct drv_dma_buffer rx_buffers;
	struct rtl8168_descriptor *tx_ring;
	struct rtl8168_descriptor *rx_ring;
	uint64_t tx_ring_address;
	uint64_t rx_ring_address;
	/*
	 * The packets the transmit descriptors point at in place, by slot (NULL
	 * for a frame copied into the slot's bounce buffer), and the ones the
	 * controller has finished, linked by next, which the caller frees once
	 * the lock is released.  Guarded by the lock.
	 */
	struct packet_buf *tx_packets[RTL8168_TX_COUNT];
	struct packet_buf *tx_done;
	/*
	 * The positions in the rings.  The transmit producer and consumer and
	 * the receive consumer count descriptors without wrapping, and the
	 * slot is the count modulo the ring's size.  Guarded by the lock.
	 */
	unsigned tx_producer;
	unsigned tx_consumer;
	unsigned rx_consumer;
	/*
	 * Whether the interface is open, whether the PHY has a link, the
	 * link's speed, and the PHY status bits of the link last announced
	 * (none without a link).  Guarded by the lock.  A system error the
	 * interrupt saw is held for the poll to report once.
	 */
	unsigned opened;
	unsigned carrier;
	uint32_t link_mbps;
	uint8_t link_status;
	unsigned system_error;
	unsigned system_error_reported;
	/*
	 * The link thread, and what it has seen of a stalled transmit ring: the
	 * consumer position of the last look, the number of looks in a row that
	 * found the oldest frame still with the controller, and the number of
	 * restarts since the transmit ring last made progress.  Guarded by the
	 * lock.
	 */
	struct thread *link_thread;
	unsigned stall_consumer;
	unsigned stall_checks;
	unsigned stall_restarts;
	/*
	 * Whether the interface was open when the system was suspended, so
	 * that the resume opens it again.  Guarded by the transition mutex.
	 */
	unsigned resume_open;
	volatile uint8_t *registers;
	const struct rtl8168_chip *chip;
	struct net_device *net;
	char name[NET_DEVICE_NAME_MAX];
	uint8_t mac[6];
};

/*
 * The versions the driver knows.
 *
 * The table is constant.  A controller keeps the pointer to its entry for
 * the life of the system, and a version that has no entry is not attached.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_chip_infos, the RTL8168h entry).
 */
static const struct rtl8168_chip rtl8168_chips[] = {
	{ RTL8168_VERSION_8168H, RTL8168_FAMILY_H, 1U, "RTL8168H" },
};

/*
 * The RTL8168H's PCI Express PHY settings, applied in order: each clears
 * its bits of a register and sets others.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_start_8168h_1, e_info_8168h_1).
 */
static const struct rtl8168_modify rtl8168h_ephy[] = {
	{ 0x1e, 0x0800, 0x0001 },
	{ 0x1d, 0x0000, 0x0800 },
	{ 0x05, 0xffff, 0x2089 },
	{ 0x06, 0xffff, 0x5881 },
	{ 0x04, 0xffff, 0x854a },
	{ 0x01, 0xffff, 0x068b },
};

/*
 * The RTL8168H's PHY settings before the ADC bias, applied in order: the
 * CHIN EST parameter, the R-tune and PGA re-tune, and the 10 Mbit/s mode
 * of the gigabit PHY.  A parameter is named in the address register and
 * changed in the data register.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_phy_config.c
 * (rtl8168h_2_hw_phy_config, the parameters 0x808a and 0x0811, the page
 * 0x0a42 register 0x16; rtl8168g_enable_gphy_10m).
 */
static const struct rtl8168_modify rtl8168h_phy_early[] = {
	{ RTL8168_PHY_PARAMETER_ADDRESS, 0xffff, 0x808a },
	{ RTL8168_PHY_PARAMETER_DATA, 0x003f, 0x000a },
	{ RTL8168_PHY_PARAMETER_ADDRESS, 0xffff, 0x0811 },
	{ RTL8168_PHY_PARAMETER_DATA, 0x0000, 0x0800 },
	{ RTL8168_PHY_RTUNE, 0x0000, 0x0002 },
	{ RTL8168_PHY_GPHY, 0x0000, 0x0800 },
};

/*
 * The RTL8168H's PHY settings after the transmit filter: the PHY's
 * power-saving mode off, the PLL of the 10 Mbit/s mode kept on, and the
 * link-down power saving (ALDPS) off.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_phy_config.c
 * (rtl8168h_2_hw_phy_config, the page 0x0a44 register 0x11 bit 7 and the
 * page 0x0a43 register 0x10 bit 0; rtl8168g_disable_aldps).
 */
static const struct rtl8168_modify rtl8168h_phy_late[] = {
	{ RTL8168_PHY_GPHY, 0x0080, 0x0000 },
	{ RTL8168_PHY_POWER_SAVING, 0x0001, 0x0000 },
	{ RTL8168_PHY_POWER_SAVING, 0x0004, 0x0000 },
};

/*
 * The RTL8168H's ERI settings, applied in order: the receive and transmit
 * FIFO sizes, the pause thresholds, the packet filter reset (its bit 0
 * cleared and set again) and enables, a further filter setting, two
 * registers cleared, and the bit 12 of the register 0x1b0 cleared.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_start_8168h_1; rtl_set_fifo_size with 0x08, 0x10, 0x02, 0x06;
 * rtl8168g_set_pause_thresholds with 0x38, 0x48; rtl_reset_packet_filter).
 */
static const struct rtl8168_ext_mac_step rtl8168h_ext_mac[] = {
	{ 0x00c8, RTL8168_ERI_BYTES_ALL, 0, 0x00000000U, 0x00080002U },
	{ 0x00e8, RTL8168_ERI_BYTES_ALL, 0, 0x00000000U, 0x00100006U },
	{ 0x00cc, RTL8168_ERI_BYTE_0, 0, 0x00000000U, 0x00000038U },
	{ 0x00d0, RTL8168_ERI_BYTE_0, 0, 0x00000000U, 0x00000048U },
	{ 0x00dc, RTL8168_ERI_BYTES_ALL, 1, 0x00000001U, 0x00000000U },
	{ 0x00dc, RTL8168_ERI_BYTES_ALL, 1, 0x00000000U, 0x00000001U },
	{ 0x00dc, RTL8168_ERI_BYTES_ALL, 1, 0x00000000U, 0x0000001cU },
	{ 0x05f0, RTL8168_ERI_BYTES_0_1, 0, 0x00000000U, 0x00004f87U },
	{ 0x00c0, RTL8168_ERI_BYTES_0_1, 0, 0x00000000U, 0x00000000U },
	{ 0x00b8, RTL8168_ERI_BYTES_0_1, 0, 0x00000000U, 0x00000000U },
	{ 0x01b0, RTL8168_ERI_BYTES_ALL, 1, 0x00001000U, 0x00000000U },
};

/*
 * The RTL8168H's MAC OCP settings after the millisecond timer, applied in
 * order, and the events that take the link out of L1 last.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_start_8168h_1, the registers 0xe056, 0xe052, 0xe0d6, 0xd420,
 * 0xe63e, 0xc094, 0xc09e; rtl_enable_exit_l1, the register 0xc0ac and its
 * bits 0x1f80).
 */
static const struct rtl8168_modify rtl8168h_mac_ocp[] = {
	{ 0xe056, 0x00f0, 0x0000 },
	{ 0xe052, 0x6000, 0x8008 },
	{ 0xe0d6, 0x01ff, 0x017f },
	{ 0xd420, 0x0fff, 0x047f },
	{ 0xe63e, 0xffff, 0x0001 },
	{ 0xe63e, 0xffff, 0x0000 },
	{ 0xc094, 0xffff, 0x0000 },
	{ 0xc09e, 0xffff, 0x0000 },
	{ 0xc0ac, 0x0000, 0x1f80 },
};

/*
 * The PCI identities the driver binds: the vendor's 0x8168 device, whatever
 * the subsystem.  The table is constant and the bus reads it for as long as
 * the driver is registered.
 */
static const struct drv_pci_id rtl8168_pci_ids[] = {
	{
		.vendor = RTL8168_PCI_VENDOR_REALTEK,
		.device = RTL8168_PCI_DEVICE_8168,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
	},
};

static int rtl8168_attach(struct drv_pci_device *pci, const struct drv_pci_id *id);
static int rtl8168_suspend(struct drv_pci_device *pci);
static int rtl8168_resume(struct drv_pci_device *pci);

/*
 * The PCI driver record of the family.
 *
 * It is handed to the bus once at startup, which matches it against every
 * PCI function it finds, and it stays registered for the life of the system.
 */
static struct drv_pci_driver rtl8168_pci_driver = {
	.name = "rtl8168",
	.ids = rtl8168_pci_ids,
	.id_count = sizeof(rtl8168_pci_ids) / sizeof(rtl8168_pci_ids[0]),
	.attach = rtl8168_attach,
	.suspend = rtl8168_suspend,
	.resume = rtl8168_resume,
};

/*
 * The attached controllers.
 *
 * A slot whose pci is NULL is free.  Slots are taken by attach on the boot
 * thread and never given back once the interface is published.
 */
static struct rtl8168_device rtl8168_devices[RTL8168_MAX_DEVICES];

static int rtl8168_open(struct net_device *net);
static void rtl8168_close(struct net_device *net);
static int rtl8168_transmit(struct net_device *net, struct packet_buf *packet);
static int transmit_large(struct rtl8168_device *device, struct net_device *net, struct packet_buf *packet);
static int frag_bus_address(struct rtl8168_device *device, const struct packet_buf_frag *frag, uint64_t *address);
static int tso_wanted(void);
static unsigned rtl8168_poll(struct net_device *net, unsigned budget);

/*
 * The network callbacks of the interface.
 *
 * Every interface this driver publishes points at this table, which is
 * constant and lives as long as the driver.  The entries after the poll
 * callback are the callbacks the driver does not provide.
 */
static const struct net_device_ops rtl8168_operations = {
	rtl8168_open,
	rtl8168_close,
	rtl8168_transmit,
	rtl8168_poll,
	NULL,
	NULL,
	NULL
};

static uint8_t read8(const struct rtl8168_device *device, uint32_t offset);
static uint16_t read16(const struct rtl8168_device *device, uint32_t offset);
static uint32_t read32(const struct rtl8168_device *device, uint32_t offset);
static void write8(struct rtl8168_device *device, uint32_t offset, uint8_t value);
static void write16(struct rtl8168_device *device, uint32_t offset, uint16_t value);
static void write32(struct rtl8168_device *device, uint32_t offset, uint32_t value);
static void set32(struct rtl8168_device *device, uint32_t offset, uint32_t bits);
static void clear32(struct rtl8168_device *device, uint32_t offset, uint32_t bits);
static void set8(struct rtl8168_device *device, uint32_t offset, uint8_t bits);
static void clear8(struct rtl8168_device *device, uint32_t offset, uint8_t bits);
static struct rtl8168_device *take_slot(void);
static void release_unpublished(struct rtl8168_device *device);
static int release_interrupt(struct rtl8168_device *device);
static int map_registers(struct rtl8168_device *device);
static int identify_chip(struct rtl8168_device *device);
static void disable_link_power_management(struct rtl8168_device *device);
static void set_read_request_size(struct rtl8168_device *device);
static void mask_interrupts(struct rtl8168_device *device);
static int reset_controller(struct rtl8168_device *device);
static int stop_controller(struct rtl8168_device *device);
static int read_station_address(struct rtl8168_device *device);
static int allocate_rings(struct rtl8168_device *device);
static int setup_interrupt(struct rtl8168_device *device);
static int rtl8168_interrupt(void *argument);
static int publish_interface(struct rtl8168_device *device);
static struct packet_buf *take_tx_done_locked(struct rtl8168_device *device);
static void free_tx_done(struct net_device *net, struct packet_buf *list);
static int phy_space_read(struct rtl8168_device *device, uint16_t reg, uint16_t *value);
static int phy_space_write(struct rtl8168_device *device, uint16_t reg, uint16_t value);
static int mii_read(struct rtl8168_device *device, unsigned reg, uint16_t *value);
static int mii_write(struct rtl8168_device *device, unsigned reg, uint16_t value);
static int start_interface(struct rtl8168_device *device);
static int stop_interface(struct rtl8168_device *device);
static void free_held_packets(struct rtl8168_device *device);
static int bring_up_link(struct rtl8168_device *device);
static void disable_chip_link_power(struct rtl8168_device *device);
static int wake_phy(struct rtl8168_device *device);
static int reset_phy(struct rtl8168_device *device);
static int advertise_link(struct rtl8168_device *device);
static void prepare_rings(struct rtl8168_device *device);
static void arm_rx_slot(struct rtl8168_device *device, unsigned slot);
static int configure_mac(struct rtl8168_device *device);
static unsigned reclaim_tx(struct rtl8168_device *device);
static unsigned receive_frames(struct net_device *net, unsigned budget);
static void report_tx_errors(struct net_device *net, unsigned errors);
static void start_link_thread(struct rtl8168_device *device);
static void link_worker(void *argument);
static void check_link(struct rtl8168_device *device);
static int check_transmit_stall(struct rtl8168_device *device);
static void restart_interface(struct rtl8168_device *device, const char *reason);
static int transmit_held_without_link(struct rtl8168_device *device);
static void leave_firmware(struct rtl8168_device *device);
static int wait_link_list(struct rtl8168_device *device);
static void drain_controller(struct rtl8168_device *device);
static int configure_pcie_phy(struct rtl8168_device *device);
static int tune_phy(struct rtl8168_device *device);
static int disable_eee(struct rtl8168_device *device);
static int tune_mac(struct rtl8168_device *device);
static int phy_space_modify(struct rtl8168_device *device, uint16_t reg, uint16_t clear, uint16_t set);
static int phy_space_modify_table(struct rtl8168_device *device, const struct rtl8168_modify *table, unsigned count);
static uint16_t mac_space_read(struct rtl8168_device *device, uint16_t reg);
static void mac_space_write(struct rtl8168_device *device, uint16_t reg, uint16_t value);
static void mac_space_modify(struct rtl8168_device *device, uint16_t reg, uint16_t clear, uint16_t set);
static int ext_mac_read(struct rtl8168_device *device, uint16_t address, uint32_t *value);
static int ext_mac_write(struct rtl8168_device *device, uint16_t address, unsigned bytes, uint32_t value);
static int pcie_phy_read(struct rtl8168_device *device, uint16_t reg, uint16_t *value);
static int pcie_phy_write(struct rtl8168_device *device, uint16_t reg, uint16_t value);
static int config_window_read(struct rtl8168_device *device, uint32_t address, uint32_t *value);
static int config_window_write(struct rtl8168_device *device, uint32_t address, uint32_t value);

/*
 * Registers the driver for the RTL8111/8168 controllers.
 */
int
drv_pci_rtl8168_driver_register(
	void)
{
	int error;

	/* Offers the family's PCI identity to the bus. */
	error = drv_pci_driver_register(&rtl8168_pci_driver);
	if (error != 0)
		return error;

	/* Succeeded: the bus binds the controllers it finds. */
	return 0;
}

/*
 * Resets a controller and publishes it.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_attach).
 */
static int
rtl8168_attach(
	struct drv_pci_device *pci,
	const struct drv_pci_id *id)
{
	struct rtl8168_device *device;
	uint32_t version;
	int release_error;
	int error;

	UNUSED_PARAMETER(id);

	/* Takes a free slot for the controller. */
	device = take_slot();
	if (device == NULL)
		return ENOSPC;

	/* Claims the slot for the PCI function and sets up the two locks that guard the controller. */
	device->pci = pci;
	spin_init(&device->lock, LOCK_RANK_DEVICE, "rtl8168");
	error = mutex_init(&device->transition, LOCK_RANK_DEVICE, "rtl8168 state");
	if (error != 0) {
		kern_logf("rtl8168: lock unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Maps the registers and turns on memory decoding; the controller stays off the bus. */
	error = map_registers(device);
	if (error != 0) {
		kern_logf("rtl8168: registers unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Learns which member of the family this is; an unknown one is left alone. */
	error = identify_chip(device);
	if (error != 0) {
		version = read32(device, RTL8168_REG_TX_CONFIG) & RTL8168_VERSION_MASK;
		kern_logf("rtl8168: unknown version 0x%08x\n", version);
		release_unpublished(device);
		return error;
	}

	/* Keeps the link out of the power states the controller mishandles. */
	disable_link_power_management(device);

	/* Masks the controller's interrupts before anything can raise one. */
	mask_interrupts(device);

	/* Takes the MAC back from the controller's own firmware. */
	leave_firmware(device);

	/* Resets the MAC, which stops whatever the firmware left it doing. */
	error = reset_controller(device);
	if (error != 0) {
		kern_logf("rtl8168: %s did not leave reset (%d)\n", device->chip->name, error);
		release_unpublished(device);
		return error;
	}

	/* Masks the interrupts again, which the reset may have changed. */
	mask_interrupts(device);

	/* Keeps the controller from reaching memory until the interface opens. */
	error = drv_pci_device_set_bus_master(device->pci, false);
	if (error != 0) {
		kern_logf("rtl8168: bus mastering unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Takes the address the chip was given at manufacture. */
	error = read_station_address(device);
	if (error != 0) {
		kern_logf("rtl8168: %s has no valid station address\n", device->chip->name);
		release_unpublished(device);
		return error;
	}

	/* Allocates the rings, which the controller sees only once the interface opens. */
	error = allocate_rings(device);
	if (error != 0) {
		kern_logf("rtl8168: %s rings unavailable (%d)\n", device->chip->name, error);
		release_unpublished(device);
		return error;
	}

	/* Connects the controller's interrupt. */
	error = setup_interrupt(device);
	if (error != 0) {
		kern_logf("rtl8168: interrupt unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Publishes the interface. */
	error = publish_interface(device);
	if (error != 0) {
		kern_logf("rtl8168: interface unavailable (%d)\n", error);

		/* Gives the interrupt back; a handler still in flight keeps the whole controller. */
		release_error = release_interrupt(device);
		if (release_error != 0) {
			kern_logf("rtl8168: interrupt handler busy (%d)\n", release_error);
			return error;
		}

		/* Gives back everything else the attach took. */
		release_unpublished(device);
		return error;
	}

	/* Tells which part was found and under which address. */
	kern_logf("rtl8168: %s: %s rev %u, address %02x:%02x:%02x:%02x:%02x:%02x\n",
		  device->name,
		  device->chip->name,
		  device->chip->revision,
		  device->mac[0],
		  device->mac[1],
		  device->mac[2],
		  device->mac[3],
		  device->mac[4],
		  device->mac[5]);

	/* Keeps the controller with its PCI device. */
	(void)drv_pci_device_set_driver_data(pci, device);

	/* Starts the thread that follows the link. */
	start_link_thread(device);

	/* Succeeded: the controller is published. */
	return 0;
}

/* Reads one byte register. */
static uint8_t
read8(
	const struct rtl8168_device *device,
	uint32_t offset)
{
	uint8_t value;

	/* Reads it with device ordering. */
	value = kern_mmio_read8(device->registers + offset);

	/* Reports the register's contents. */
	return value;
}

/* Reads one word register. */
static uint16_t
read16(
	const struct rtl8168_device *device,
	uint32_t offset)
{
	uint16_t value;

	/* Reads it with device ordering. */
	value = kern_mmio_read16(device->registers + offset);

	/* Reports the register's contents. */
	return value;
}

/* Reads one longword register. */
static uint32_t
read32(
	const struct rtl8168_device *device,
	uint32_t offset)
{
	uint32_t value;

	/* Reads it with device ordering. */
	value = kern_mmio_read32(device->registers + offset);

	/* Reports the register's contents. */
	return value;
}

/* Writes one byte register. */
static void
write8(
	struct rtl8168_device *device,
	uint32_t offset,
	uint8_t value)
{
	/* Writes it after every earlier store. */
	kern_mmio_write8(device->registers + offset, value);
}

/* Writes one word register. */
static void
write16(
	struct rtl8168_device *device,
	uint32_t offset,
	uint16_t value)
{
	/* Writes it after every earlier store. */
	kern_mmio_write16(device->registers + offset, value);
}

/* Writes one longword register. */
static void
write32(
	struct rtl8168_device *device,
	uint32_t offset,
	uint32_t value)
{
	/* Writes it after every earlier store. */
	kern_mmio_write32(device->registers + offset, value);
}

/* Sets bits of one longword register. */
static void
set32(
	struct rtl8168_device *device,
	uint32_t offset,
	uint32_t bits)
{
	uint32_t value;

	/* Writes the register back with the bits. */
	value = read32(device, offset);
	write32(device, offset, value | bits);
}

/* Clears bits of one longword register. */
static void
clear32(
	struct rtl8168_device *device,
	uint32_t offset,
	uint32_t bits)
{
	uint32_t value;

	/* Writes the register back without the bits. */
	value = read32(device, offset);
	write32(device, offset, value & ~bits);
}

/* Finds a controller slot no attached controller holds. */
static struct rtl8168_device *
take_slot(
	void)
{
	struct rtl8168_device *free_slot;
	unsigned index;

	/* Looks for a slot no controller holds. */
	free_slot = NULL;
	for (index = 0; index < RTL8168_MAX_DEVICES; index++) {
		/* A slot without a PCI device is free. */
		if (rtl8168_devices[index].pci == NULL) {
			free_slot = &rtl8168_devices[index];
			break;
		}
	}

	/* Reports the free slot, or none when every slot is taken. */
	return free_slot;
}

/* Gives back what a failed attach took, in the reverse order, and frees the slot. */
static void
release_unpublished(
	struct rtl8168_device *device)
{
	/* Frees the receive buffers, which the controller never saw. */
	if (device->rx_buffers_allocated) {
		drv_dma_free_coherent(device->dma, &device->rx_buffers);
		device->rx_buffers_allocated = 0U;
	}

	/* Frees the transmit bounce buffers. */
	if (device->tx_buffers_allocated) {
		drv_dma_free_coherent(device->dma, &device->tx_buffers);
		device->tx_buffers_allocated = 0U;
	}

	/* Frees the descriptors. */
	if (device->descriptors_allocated) {
		drv_dma_free_coherent(device->dma, &device->descriptors);
		device->descriptors_allocated = 0U;
	}

	/* Unmaps the registers. */
	if (device->bar_mapped) {
		drv_pci_device_unmap_bar(device->pci, &device->mapping);
		device->bar_mapped = 0U;
		device->registers = NULL;
	}

	/* Puts decoding and bus mastering back as the firmware left them. */
	if (device->enable_saved) {
		(void)drv_pci_device_restore_enable_state(device->pci, &device->enable_state);
		device->enable_saved = 0U;
	}

	/* Gives the BAR back to the bus. */
	if (device->bar_claimed) {
		drv_pci_device_release_bar(device->pci, device->bar_index);
		device->bar_claimed = 0U;
	}

	/* Frees the slot. */
	device->pci = NULL;
}

/*
 * Takes the interrupt handler off and gives its vector back.
 *
 * The dispatcher may still be running the handler, in which case it keeps
 * the registration and the removal is tried again after a short pause; a
 * handler that stays busy leaves the interrupt connected and is reported.
 */
static int
release_interrupt(
	struct rtl8168_device *device)
{
	unsigned attempt;
	int error;

	/* Nothing to give back when the interrupt was never connected. */
	if (!device->irq_established && !device->irq_allocated)
		return 0;

	/* Takes the handler off, retrying while the dispatcher still holds it. */
	error = 0;
	if (device->irq_established) {
		for (attempt = 0; attempt < RTL8168_IRQ_RELEASE_TRIES; attempt++) {
			error = drv_pci_device_disestablish_irq_checked(device->pci, device->irq_cookie);
			if (error == 0)
				break;

			/* Gives the dispatcher time to finish with the handler. */
			kern_usleep_range(RTL8168_IRQ_RELEASE_US, RTL8168_IRQ_RELEASE_US);
		}

		/* A handler that stays registered keeps the vector too. */
		if (error != 0)
			return error;
		device->irq_established = 0U;
		device->irq_cookie = NULL;
	}

	/* Gives the vector back. */
	if (device->irq_allocated) {
		drv_pci_device_free_irqs(device->pci, &device->irq, 1U);
		device->irq_allocated = 0U;
	}

	/* Succeeded: the controller's interrupt is disconnected. */
	return 0;
}

/*
 * Maps the register BAR uncached and turns on memory decoding.  Bus
 * mastering stays off: the controller reads memory only while the interface
 * is open.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_init_one, the choice of the first memory BAR).
 */
static int
map_registers(
	struct rtl8168_device *device)
{
	struct drv_pci_bar bar;
	unsigned bar_count;
	unsigned index;
	int error;

	/* Brings the function to full power, where its registers answer. */
	error = drv_pci_device_set_power_state(device->pci, DRV_PCI_D0);
	if (error != 0)
		return error;

	/* Looks for the first memory BAR that is large enough to hold the registers. */
	bar_count = drv_pci_device_bar_count(device->pci);
	device->bar_index = bar_count;
	for (index = 0; index < bar_count; index++) {
		/* Reads where the BAR is and what it is. */
		error = drv_pci_device_bar(device->pci, index, &bar);
		if (error != 0)
			continue;

		/* An I/O or unimplemented BAR does not hold the registers. */
		if (bar.type != DRV_PCI_BAR_MEMORY32 && bar.type != DRV_PCI_BAR_MEMORY64)
			continue;

		/* A memory BAR too small for the registers is passed over. */
		if (bar.size < RTL8168_REGISTER_BAR_MINIMUM)
			continue;

		/* The first one that fits holds the registers. */
		device->bar_index = index;
		break;
	}

	/* Refuses a function that has no such BAR. */
	if (device->bar_index == bar_count)
		return ENODEV;

	/* Claims the register BAR. */
	error = drv_pci_device_claim_bar(device->pci, device->bar_index);
	if (error != 0)
		return error;
	device->bar_claimed = 1U;

	/* Saves the decoding and bus mastering the firmware left, for a failed attach. */
	error = drv_pci_device_save_enable_state(device->pci, &device->enable_state);
	if (error != 0)
		return error;
	device->enable_saved = 1U;

	/* Maps it uncached. */
	error = drv_pci_device_map_bar(device->pci,
				       device->bar_index,
				       DRV_PCI_MAP_READ | DRV_PCI_MAP_WRITE | DRV_PCI_MAP_NOCACHE,
				       &device->mapping);
	if (error != 0)
		return error;
	device->bar_mapped = 1U;

	/* Refuses a mapping that does not cover the registers. */
	if (device->mapping.address == NULL || device->mapping.size < RTL8168_REGISTER_BAR_MINIMUM)
		return EIO;
	device->registers = device->mapping.address;

	/* Turns on memory decoding. */
	error = drv_pci_device_enable_memory(device->pci);
	if (error != 0)
		return error;

	/* Succeeded: the registers are reachable. */
	return 0;
}

/* Finds the controller's version in the table. */
static int
identify_chip(
	struct rtl8168_device *device)
{
	const struct rtl8168_chip *chip;
	uint32_t tx_config;

	/* Reads the version from the transmit configuration and looks it up. */
	tx_config = read32(device, RTL8168_REG_TX_CONFIG);
	chip = rtl8168_chip_lookup(rtl8168_chips,
				   sizeof(rtl8168_chips) / sizeof(rtl8168_chips[0]),
				   tx_config);

	/* A version the table does not have has no known steps. */
	if (chip == NULL)
		return ENODEV;
	device->chip = chip;

	/* Succeeded: the chip's steps are known. */
	return 0;
}

/*
 * Turns off ASPM and clock power management on the controller's link.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_attach, the ASPM and CLKREQ block).
 */
static void
disable_link_power_management(
	struct rtl8168_device *device)
{
	unsigned capability;
	uint16_t control;
	int error;

	/* Finds the PCI Express capability; a device without one has no link to set. */
	error = drv_pci_device_find_capability(device->pci, RTL8168_PCI_CAPABILITY_EXPRESS, &capability);
	if (error != 0)
		return;

	/* Reads the link control register. */
	error = drv_pci_device_config_read16(device->pci,
					     capability + RTL8168_PCI_EXPRESS_LINK_CONTROL,
					     &control);
	if (error != 0)
		return;

	/* Writes it back without ASPM and clock power management. */
	control &= (uint16_t)~(RTL8168_PCI_LINK_ASPM_MASK | RTL8168_PCI_LINK_CLOCK_PM);
	(void)drv_pci_device_config_write16(device->pci,
					    capability + RTL8168_PCI_EXPRESS_LINK_CONTROL,
					    control);
}

/*
 * Lets the controller read up to 4096 bytes with one PCI Express request,
 * so a whole frame it sends is fetched at once.  A device without the
 * capability, or whose configuration space does not answer, keeps its
 * size.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_jumbo_config); FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_set_jumbo); FreeBSD sys/dev/pci/pci.c (pci_set_max_read_req).
 */
static void
set_read_request_size(
	struct rtl8168_device *device)
{
	unsigned capability;
	uint16_t control;
	int error;

	/* Finds the PCI Express capability; a device without one has no request size. */
	error = drv_pci_device_find_capability(device->pci, RTL8168_PCI_CAPABILITY_EXPRESS, &capability);
	if (error != 0)
		return;

	/* Reads the device control register. */
	error = drv_pci_device_config_read16(device->pci,
					     capability + RTL8168_PCI_EXPRESS_DEVICE_CONTROL,
					     &control);
	if (error != 0)
		return;

	/* A size already right needs no write. */
	if ((control & RTL8168_PCI_READ_REQUEST_MASK) == RTL8168_PCI_READ_REQUEST_4096)
		return;

	/* Writes it back with the larger read request. */
	control &= (uint16_t)~RTL8168_PCI_READ_REQUEST_MASK;
	control |= RTL8168_PCI_READ_REQUEST_4096;
	(void)drv_pci_device_config_write16(device->pci,
					    capability + RTL8168_PCI_EXPRESS_DEVICE_CONTROL,
					    control);
}

/*
 * Masks every interrupt source and acknowledges what is pending.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_stop, the writes of RL_IMR and RL_ISR).
 */
static void
mask_interrupts(
	struct rtl8168_device *device)
{
	uint16_t status;

	/* Masks the sources. */
	write16(device, RTL8168_REG_INTERRUPT_MASK, 0U);

	/* Acknowledges whatever is already latched. */
	status = read16(device, RTL8168_REG_INTERRUPT_STATUS);
	write16(device, RTL8168_REG_INTERRUPT_STATUS, status);
}

/*
 * Resets the MAC and waits for it to finish.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_reset); Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_reset).
 */
static int
reset_controller(
	struct rtl8168_device *device)
{
	uint8_t command;
	unsigned poll;
	int error;

	/* Asks the MAC to reset itself. */
	write8(device, RTL8168_REG_COMMAND, RTL8168_COMMAND_RESET);

	/* Waits for the reset to finish. */
	error = ETIMEDOUT;
	for (poll = 0; poll < RTL8168_RESET_POLLS; poll++) {
		kern_usleep_range(RTL8168_RESET_POLL_US, RTL8168_RESET_POLL_US);

		/* The MAC is out of reset once the bit clears. */
		command = read8(device, RTL8168_REG_COMMAND);
		if ((command & RTL8168_COMMAND_RESET) == 0) {
			error = 0;
			break;
		}
	}

	/* Reports a MAC that stays in reset. */
	if (error != 0)
		return error;

	/* Succeeded: the MAC is out of reset. */
	return 0;
}

/*
 * Takes the MAC back from the controller's own firmware: the receive data
 * path gated and the FIFOs drained, the receiver and the transmitter
 * stopped, the firmware's out-of-band mode left, and the link list the
 * firmware shares with the MAC released and taken again.  A link list that
 * does not report ready is logged and the set-up goes on.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_init_8168g, rtl_enable_rxdvgate, rtl_wait_txrx_fifo_empty,
 * r8168g_wait_ll_share_fifo_ready).
 */
static void
leave_firmware(
	struct rtl8168_device *device)
{
	uint16_t link_list;
	int released;
	int taken;

	/* Gates the receive data path and lets the FIFOs drain. */
	drain_controller(device);

	/* Stops the receiver and the transmitter and gives them a moment. */
	clear8(device, RTL8168_REG_COMMAND, RTL8168_COMMAND_TX_ENABLE | RTL8168_COMMAND_RX_ENABLE);
	kern_usleep_range(RTL8168_STOP_SETTLE_US, RTL8168_STOP_SETTLE_US);

	/* Leaves the firmware's out-of-band mode. */
	clear8(device, RTL8168_REG_MCU_COMMAND, RTL8168_MCU_OUT_OF_BAND);

	/* Releases the link list and waits for it. */
	link_list = mac_space_read(device, RTL8168_MAC_OCP_LINK_LIST);
	mac_space_write(device, RTL8168_MAC_OCP_LINK_LIST, (uint16_t)(link_list & ~RTL8168_LINK_LIST_RELEASE));
	released = wait_link_list(device);

	/* Takes it again and waits for it. */
	link_list = mac_space_read(device, RTL8168_MAC_OCP_LINK_LIST);
	mac_space_write(device, RTL8168_MAC_OCP_LINK_LIST, (uint16_t)(link_list | RTL8168_LINK_LIST_TAKE));
	taken = wait_link_list(device);

	/* A list that did not come ready is reported; the reset that follows still runs. */
	if (!released || !taken)
		kern_logf("rtl8168: %s link list not ready after leaving the firmware\n", device->chip->name);
}

/*
 * Waits for the link list the MAC shares with the firmware to report
 * ready.  Reports whether it did.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (r8168g_wait_ll_share_fifo_ready).
 */
static int
wait_link_list(
	struct rtl8168_device *device)
{
	uint8_t mcu;
	unsigned poll;
	int ready;

	/* Polls the ready flag. */
	ready = 0;
	for (poll = 0; poll < RTL8168_LINK_LIST_POLLS; poll++) {
		/* The list is ready once the flag is set. */
		mcu = read8(device, RTL8168_REG_MCU_COMMAND);
		if ((mcu & RTL8168_MCU_LINK_LIST_READY) != 0U) {
			ready = 1;
			break;
		}

		/* Waits a moment before looking at the flag again. */
		kern_usleep_range(RTL8168_LINK_LIST_POLL_US, RTL8168_LINK_LIST_POLL_US);
	}

	/* Reports whether the list came ready; zero is a list that never did. */
	return ready;
}

/*
 * Gates the receive data path, gives the gate time to take hold, and waits
 * for the transmit queue and both FIFOs to empty.  Each wait is bounded and
 * the caller goes on either way.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_enable_rxdvgate, rtl_wait_txrx_fifo_empty).
 */
static void
drain_controller(
	struct rtl8168_device *device)
{
	uint32_t tx_config;
	uint8_t mcu;
	unsigned poll;

	/* Gates the receive data path and gives the gate time to take hold. */
	set32(device, RTL8168_REG_MISC, RTL8168_MISC_RX_GATE);
	kern_usleep_range(RTL8168_GATE_SETTLE_US, RTL8168_GATE_SETTLE_US);

	/* Waits for the transmit queue to empty. */
	for (poll = 0; poll < RTL8168_DRAIN_POLLS; poll++) {
		/* The queue is drained once its flag is set. */
		tx_config = read32(device, RTL8168_REG_TX_CONFIG);
		if ((tx_config & RTL8168_TX_CONFIG_QUEUE_EMPTY) != 0)
			break;

		/* Waits a moment before looking at the queue again. */
		kern_usleep_range(RTL8168_DRAIN_POLL_US, RTL8168_DRAIN_POLL_US);
	}

	/* Waits for both FIFOs to empty. */
	for (poll = 0; poll < RTL8168_DRAIN_POLLS; poll++) {
		/* The FIFOs are drained once both flags are set. */
		mcu = read8(device, RTL8168_REG_MCU_COMMAND);
		if ((mcu & (RTL8168_MCU_RX_FIFO_EMPTY | RTL8168_MCU_TX_FIFO_EMPTY)) ==
		    (RTL8168_MCU_RX_FIFO_EMPTY | RTL8168_MCU_TX_FIFO_EMPTY))
			break;

		/* Waits a moment before looking at the FIFOs again. */
		kern_usleep_range(RTL8168_DRAIN_POLL_US, RTL8168_DRAIN_POLL_US);
	}
}

/*
 * Stops the controller: no frame accepted, the receive data path gated off,
 * the transmit queue and the FIFOs drained, the MAC reset, the interrupts
 * cleared and bus mastering turned off.
 *
 * Bus mastering goes off even when the reset does not finish, so that a
 * controller that stays active cannot read memory that is given back.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_stop); Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_rx_close, rtl_enable_rxdvgate, rtl_wait_txrx_fifo_empty).
 */
static int
stop_controller(
	struct rtl8168_device *device)
{
	int error;

	/* Stops accepting frames of every kind. */
	clear32(device, RTL8168_REG_RX_CONFIG, RTL8168_RX_CONFIG_FILTER_MASK);

	/* Gates the receive data path and lets the transmit queue and the FIFOs drain; a reset follows either way. */
	drain_controller(device);

	/* Resets the MAC, which stops its DMA. */
	error = reset_controller(device);

	/* Clears what the reset left latched. */
	mask_interrupts(device);

	/* Takes the controller off the bus' memory whether or not the reset finished. */
	(void)drv_pci_device_set_bus_master(device->pci, false);

	/* Reports a reset that did not finish. */
	if (error != 0)
		return error;

	/* Succeeded: the controller is idle and cannot reach memory. */
	return 0;
}

/*
 * Reads the station address the chip holds, byte by byte, and refuses one
 * that cannot be an interface's.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_attach, the read of RL_IDR0 and the bytes after it).
 */
static int
read_station_address(
	struct rtl8168_device *device)
{
	unsigned all_zero;
	unsigned all_ones;
	unsigned index;

	/* Reads the address, first byte first. */
	all_zero = 1U;
	all_ones = 1U;
	for (index = 0; index < 6U; index++) {
		device->mac[index] = read8(device, RTL8168_REG_STATION + index);

		/* Notes whether any byte rules out the all-zero or all-ones address. */
		if (device->mac[index] != 0x00U)
			all_zero = 0U;
		if (device->mac[index] != 0xffU)
			all_ones = 0U;
	}

	/* An all-zero address is a chip whose address was never loaded. */
	if (all_zero)
		return EIO;

	/* An all-ones address is a controller that does not answer. */
	if (all_ones)
		return EIO;

	/* A group address cannot name one interface. */
	if ((device->mac[0] & 0x01U) != 0)
		return EIO;

	/* Succeeded: the chip holds an address of its own. */
	return 0;
}

/*
 * Allocates the descriptor block and the buffers.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_init_one, the DMA mask; rtl_open, the descriptor arrays).
 */
static int
allocate_rings(
	struct rtl8168_device *device)
{
	size_t ring_bytes;
	int error;

	/* Declares the controller's DMA width. */
	error = drv_pci_device_set_dma_bits(device->pci, RTL8168_DMA_BITS);
	if (error != 0)
		return error;

	/* Takes the DMA channel the controller's transfers go through. */
	device->dma = drv_pci_device_dma(device->pci);
	if (device->dma == NULL)
		return ENODEV;

	/* Allocates the descriptors, transmit ring first. */
	ring_bytes = (RTL8168_TX_COUNT + RTL8168_RX_COUNT) * RTL8168_DESCRIPTOR_BYTES;
	error = drv_dma_alloc_coherent(device->dma, ring_bytes, RTL8168_RING_ALIGNMENT, &device->descriptors);
	if (error != 0)
		return error;
	device->descriptors_allocated = 1U;

	/* Allocates the transmit bounce buffers. */
	error = drv_dma_alloc_coherent(device->dma,
				       RTL8168_TX_COUNT * RTL8168_BUFFER_BYTES,
				       RTL8168_BUFFER_ALIGNMENT,
				       &device->tx_buffers);
	if (error != 0)
		return error;
	device->tx_buffers_allocated = 1U;

	/* Allocates the receive buffers. */
	error = drv_dma_alloc_coherent(device->dma,
				       RTL8168_RX_COUNT * RTL8168_BUFFER_BYTES,
				       RTL8168_BUFFER_ALIGNMENT,
				       &device->rx_buffers);
	if (error != 0)
		return error;
	device->rx_buffers_allocated = 1U;

	/* Splits the descriptor block into the two rings. */
	device->tx_ring = device->descriptors.address;
	device->rx_ring = device->tx_ring + RTL8168_TX_COUNT;
	device->tx_ring_address = device->descriptors.device_address;
	device->rx_ring_address = device->tx_ring_address + RTL8168_TX_COUNT * RTL8168_DESCRIPTOR_BYTES;

	/* Succeeded: the rings and buffers exist, unseen by the controller. */
	return 0;
}

/* Allocates one interrupt vector and connects the handler to it. */
static int
setup_interrupt(
	struct rtl8168_device *device)
{
	unsigned count;
	int error;

	/* Takes one vector, preferring MSI-X, then MSI, then the pin. */
	error = drv_pci_device_allocate_irqs(device->pci,
					     DRV_PCI_IRQ_ALLOW_MSIX | DRV_PCI_IRQ_ALLOW_MSI | DRV_PCI_IRQ_ALLOW_INTX,
					     1U,
					     1U,
					     &device->irq,
					     &count);
	if (error != 0)
		return error;

	/* Refuses an allocation that gave no vector. */
	if (count != 1U) {
		/* Gives back whatever vector the short allocation did return. */
		if (count != 0U)
			drv_pci_device_free_irqs(device->pci, &device->irq, count);
		return EIO;
	}

	/* Remembers the vector, which a failed attach has to give back. */
	device->irq_allocated = 1U;

	/* Connects the handler. */
	error = drv_pci_device_establish_irq(device->pci,
					     &device->irq,
					     rtl8168_interrupt,
					     device,
					     "rtl8168",
					     &device->irq_cookie);
	if (error != 0) {
		drv_pci_device_free_irqs(device->pci, &device->irq, 1U);
		device->irq_allocated = 0U;
		return error;
	}

	/* Remembers the handler, which a failed attach has to take off. */
	device->irq_established = 1U;

	/* Succeeded: the vector reaches the handler. */
	return 0;
}

/*
 * Acknowledges the controller's interrupt and, for frames sent or
 * received, holds the interrupts off and wakes the network worker.
 *
 * Runs in interrupt context.  A shared pin may call it for another
 * device's interrupt, so it reports whether the controller had one.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl8169_interrupt).
 */
static int
rtl8168_interrupt(
	void *argument)
{
	struct rtl8168_device *device;
	unsigned long irq;
	uint16_t status;
	unsigned schedule;

	/* Samples and acknowledges what the controller latched. */
	device = argument;
	schedule = 0U;
	irq = spin_lock_irqsave(&device->lock);

	status = read16(device, RTL8168_REG_INTERRUPT_STATUS);

	/* Writes the latched bits back to clear them; all ones is a device gone from the bus. */
	if (status != 0U && status != 0xffffU) {
		write16(device, RTL8168_REG_INTERRUPT_STATUS, status);

		/* Remembers a system error for the poll to report. */
		if ((status & RTL8168_INTERRUPT_SYSTEM_ERROR) != 0)
			device->system_error = 1U;

		/* Holds the interrupts off until the worker has drained the rings. */
		if (device->opened && (status & RTL8168_INTERRUPTS_RUNNING) != 0) {
			write16(device, RTL8168_REG_INTERRUPT_MASK, 0U);
			schedule = 1U;
		}
	}

	spin_unlock_irqrestore(&device->lock, irq);

	/* Nothing latched means the interrupt was another device's. */
	if (status == 0U || status == 0xffffU)
		return 0;

	/* Wakes the network worker outside the lock. */
	if (schedule)
		net_device_schedule_poll(device->net);

	/* The interrupt was the controller's. */
	return 1;
}

/* Publishes the controller as a network interface without a carrier. */
static int
publish_interface(
	struct rtl8168_device *device)
{
	unsigned index;
	int error;
	int tso;

	/* Names it after its slot. */
	index = (unsigned)(device - rtl8168_devices);
	device->name[0] = 'r';
	device->name[1] = 'e';
	device->name[2] = (char)('0' + index);
	device->name[3] = '\0';

	/* Takes an interface slot. */
	device->net = net_device_alloc();
	if (device->net == NULL)
		return ENOMEM;

	/* Describes an Ethernet port with the controller's address. */
	kern_memcpy(device->net->name, device->name, 4U);
	device->net->mtu = RTL8168_DEFAULT_MTU;
	device->net->mtu_max = RTL8168_DEFAULT_MTU;
	device->net->hwaddr_len = 6U;
	kern_memcpy(device->net->hwaddr, device->mac, 6U);
	device->net->flags = NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	device->net->capabilities = NET_DEVICE_CAP_TX_CSUM_IPV4_TCP | NET_DEVICE_CAP_TX_DONE;

	/* TCP segmentation offload of IPv4, only when the boot parameter asks for it. */
	tso = tso_wanted();
	if (tso) {
		device->net->capabilities |= NET_DEVICE_CAP_SG | NET_DEVICE_CAP_TSO4;
		device->net->tso_max_bytes = RTL8168_TSO_MAX_BYTES;
		device->net->tso_max_segments = RTL8168_TSO_MAX_SEGMENTS;
		kern_logf("rtl8168: %s TCP segmentation offload on\n", device->name);
	}

	/* Connects the interface to the controller's operations. */
	device->net->ops = &rtl8168_operations;
	device->net->driver_data = device;

	/* Publishes it, taking the interface slot back when that fails. */
	error = net_device_create(device->net);
	if (error != 0) {
		net_device_destroy(device->net);
		device->net = NULL;
		return error;
	}

	/* Succeeded: the interface exists. */
	return 0;
}

/*
 * Opens the interface: the controller and the PHY are set up again, the
 * rings given to the controller, and the receiver, the transmitter and the
 * interrupts started.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_init_locked).
 */
static int
rtl8168_open(
	struct net_device *net)
{
	struct rtl8168_device *device;
	unsigned long irq;
	unsigned opened;
	int error;

	/* Keeps every other change of the interface's state out while this one runs. */
	device = net->driver_data;
	mutex_lock(&device->transition);

	/* Samples whether the interface is open already. */
	irq = spin_lock_irqsave(&device->lock);

	opened = device->opened;

	spin_unlock_irqrestore(&device->lock, irq);

	/* A repeated open keeps the running rings. */
	if (opened) {
		mutex_unlock(&device->transition);
		return 0;
	}

	/* Brings the controller and the PHY up and starts the traffic. */
	error = start_interface(device);

	/* Lets the next change of the interface's state in. */
	mutex_unlock(&device->transition);

	/* Reports why the interface could not be opened. */
	if (error != 0)
		return error;

	/* Succeeded: frames move by interrupt and the link thread, the carrier follows the link. */
	return 0;
}

/*
 * Closes the interface: no more interrupts, the receiver and the
 * transmitter stopped, the MAC reset and the controller taken off the bus'
 * memory, and the packets the transmit ring held freed.  The rings stay.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_stop).
 */
static void
rtl8168_close(
	struct net_device *net)
{
	struct rtl8168_device *device;

	/* Keeps every other change of the interface's state out while this one runs. */
	device = net->driver_data;
	mutex_lock(&device->transition);

	/* Stops the controller; a failure is logged where it happens and nothing more can be done. */
	(void)stop_interface(device);

	/* Lets the next change of the interface's state in. */
	mutex_unlock(&device->transition);
}

/*
 * Hands one frame to the transmit ring, in place when the controller
 * reaches the packet's bytes, else copied into the slot's bounce buffer.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_encap, re_start_locked).
 */
static int
rtl8168_transmit(
	struct net_device *net,
	struct packet_buf *packet)
{
	struct rtl8168_device *device;
	struct rtl8168_descriptor *descriptor;
	struct packet_buf *done;
	uint8_t *buffer;
	uint64_t address;
	uint64_t physical;
	unsigned long irq;
	uint32_t extended;
	unsigned errors;
	unsigned used;
	unsigned room;
	unsigned slot;
	size_t frame_offset;
	size_t transport;
	size_t length;
	int in_place;
	int error;

	/* Refuses a missing packet. */
	if (packet == NULL)
		return EINVAL;

	/* A TSO packet goes as a frame of several descriptors. */
	device = net->driver_data;
	if ((packet->flags & PACKET_BUF_TX_TSO) != 0) {
		error = transmit_large(device, net, packet);
		return error;
	}

	/* Drops a frame too short for a header or too long for the interface. */
	length = packet->length;
	if (length < RTL8168_HEADER_BYTES || length > RTL8168_FRAME_MAX) {
		packet_buf_free(packet);
		return EMSGSIZE;
	}

	/*
	 * The controller computes the checksums the stack left to it, told
	 * where the TCP header begins; those of a short frame, which is
	 * padded, and of a frame whose TCP header lies beyond what the
	 * descriptor can name are computed here.
	 */
	extended = 0U;
	if ((packet->flags & PACKET_BUF_TX_CSUM_TCP) != 0) {
		frame_offset = (size_t)(packet->data - packet->storage);
		transport = (size_t)packet->l4_offset - frame_offset;
		if (length >= RTL8168_MIN_FRAME &&
		    packet->l4_offset >= frame_offset &&
		    transport <= RTL8168_TX_TRANSPORT_OFFSET_MASK) {
			/* The controller fills both, finding the TCP header at its offset. */
			extended = rtl8168_tx_extended(1, (uint32_t)transport);
		} else {
			/* A padded frame, or a header out of the descriptor's reach, is summed here. */
			packet_buf_checksum_finish(packet);
		}
	}

	/*
	 * Points the descriptor at the packet itself when the controller
	 * reaches its bytes; a short frame, which is padded, is copied.
	 */
	in_place = 0;
	address = 0U;
	if (length >= RTL8168_MIN_FRAME) {
		error = packet_buf_physical(packet, &physical);
		if (error == 0) {
			error = drv_dma_physical_address(device->dma, physical, length, RTL8168_DMA_BITS, &address);
			if (error == 0)
				in_place = 1;
		}
	}

	/* Takes a free descriptor, if the interface runs and has a link. */
	error = 0;
	errors = 0U;
	irq = spin_lock_irqsave(&device->lock);

	if (!device->opened || !device->carrier) {
		error = ENETDOWN;
	} else {
		/*
		 * Frees what the controller finished only when the ring looks
		 * half full (the network worker's poll frees the rest), then
		 * checks one descriptor is left.
		 */
		used = rtl8168_ring_used(device->tx_producer, device->tx_consumer);
		if (used >= RTL8168_TX_COUNT / 2U)
			errors = reclaim_tx(device);

		/* Refuses the frame when no descriptor beyond the last one is left. */
		room = rtl8168_ring_free(device->tx_producer, device->tx_consumer, RTL8168_TX_COUNT);
		if (room <= 1U)
			error = ENOBUFS;
	}

	/* Fills the descriptor and hands it over. */
	if (error == 0) {
		/*
		 * The packet in place, kept until the frame is sent; or the frame
		 * copied, a short one padded so no old bytes go out.
		 */
		slot = rtl8168_ring_slot(device->tx_producer, RTL8168_TX_COUNT);
		if (in_place) {
			device->tx_packets[slot] = packet;
		} else {
			buffer = (uint8_t *)device->tx_buffers.address + slot * RTL8168_BUFFER_BYTES;
			kern_memcpy(buffer, packet->data, length);

			/* Pads a short frame with zeros up to the shortest the wire carries. */
			if (length < RTL8168_MIN_FRAME) {
				kern_memset(buffer + length, 0, RTL8168_MIN_FRAME - length);
				length = RTL8168_MIN_FRAME;
			}

			/* Names the bounce buffer's bus address. */
			address = device->tx_buffers.device_address + slot * RTL8168_BUFFER_BYTES;
		}

		/* Points the descriptor at the bytes as one whole frame. */
		descriptor = &device->tx_ring[slot];
		descriptor->address_low = (uint32_t)address;
		descriptor->address_high = (uint32_t)(address >> 32);
		descriptor->extended = extended;

		/* Hands the descriptor over only after the buffer and the other words are written. */
		kern_io_write_barrier();
		descriptor->command = rtl8168_tx_command(slot, RTL8168_TX_COUNT, (uint32_t)length);

		/*
		 * Counts the descriptor as handed to the controller, then rings the
		 * doorbell, which tells the controller to look at the ring only
		 * after the descriptor is written.
		 */
		device->tx_producer++;
		kern_io_write_barrier();
		write8(device, RTL8168_REG_TX_POLL, RTL8168_TX_POLL_NORMAL);
	}

	/* Takes the finished packets for freeing. */
	done = take_tx_done_locked(device);

	spin_unlock_irqrestore(&device->lock, irq);

	/*
	 * Releases the packet unless a descriptor holds it, outside the lock:
	 * a refused one is freed, and one copied to a bounce buffer goes back
	 * to the stack as sent.
	 */
	if (error != 0)
		packet_buf_free(packet);
	else if (!in_place)
		net_device_tx_done(net, packet);

	/* Gives back the packets of the frames the controller finished, outside the lock. */
	free_tx_done(net, done);

	/* Counts the frames that failed on the wire. */
	report_tx_errors(net, errors);

	/* Reports a closed interface, no link or a full ring. */
	if (error != 0)
		return error;

	/* Succeeded: the frame is on the ring. */
	return 0;
}

/*
 * Hands a TSO packet to the transmit ring as one frame of several
 * descriptors, which the controller cuts into segments: the headers
 * (in place, or copied into the first slot's bounce buffer), then each
 * fragment in place.  Every descriptor carries the large-send request and
 * the segment size; the first one is given to the controller last, and the
 * packet, which holds the fragments, is kept on the last slot until the
 * controller has sent the frame.  EOPNOTSUPP for a packet the descriptors
 * cannot carry, which its sender then sends segment by segment.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl8169_start_xmit, rtl8169_xmit_frags: the first descriptor owned
 * last, the last descriptor marked, the packet kept on the last slot).
 */
static int
transmit_large(
	struct rtl8168_device *device,
	struct net_device *net,
	struct packet_buf *packet)
{
	struct rtl8168_descriptor *descriptor;
	struct packet_buf *done;
	uint8_t *buffer;
	uint64_t address;
	uint64_t header_address;
	uint64_t physical;
	unsigned long irq;
	uint32_t large;
	uint32_t extended;
	uint32_t command;
	unsigned descriptors;
	unsigned errors;
	unsigned first_slot;
	unsigned room;
	unsigned slot;
	unsigned index;
	size_t frame_offset;
	size_t headers;
	int header_in_place;
	int fits;
	int error;

	/* The headers, and where the TCP header lies in them, which the descriptor names. */
	headers = packet->length;
	frame_offset = (size_t)(packet->data - packet->storage);
	fits = 0;
	large = 0U;
	extended = 0U;
	if (packet->frags != NULL && packet->frag_count != 0 && headers >= RTL8168_HEADER_BYTES &&
	    headers <= RTL8168_BUFFER_BYTES && packet->l4_offset >= frame_offset &&
	    packet->frag_count <= RTL8168_TSO_MAX_SEGMENTS)
		fits = rtl8168_tx_large_send((uint32_t)(packet->l4_offset - frame_offset), packet->gso_size, &large,
		    &extended);

	/* Every fragment must be reachable in place. */
	for (index = 0; fits && index < packet->frag_count; index++) {
		error = frag_bus_address(device, &packet->frags[index], &address);
		if (error != 0)
			fits = 0;
	}

	/* A fragment the controller cannot reach refuses the packet as not supported. */
	if (!fits) {
		packet_buf_free(packet);
		return EOPNOTSUPP;
	}

	/* The headers in place when the controller reaches them. */
	header_in_place = 0;
	header_address = 0U;
	error = packet_buf_physical(packet, &physical);
	if (error == 0) {
		error = drv_dma_physical_address(device->dma, physical, headers, RTL8168_DMA_BITS, &header_address);
		if (error == 0)
			header_in_place = 1;
	}

	/* Takes the descriptors, if the interface runs and has a link. */
	descriptors = 1U + packet->frag_count;
	error = 0;
	errors = 0U;
	irq = spin_lock_irqsave(&device->lock);

	if (!device->opened || !device->carrier) {
		error = ENETDOWN;
	} else {
		/* Frees what the controller finished, then checks the frame and one descriptor more fit. */
		errors = reclaim_tx(device);
		room = rtl8168_ring_free(device->tx_producer, device->tx_consumer, RTL8168_TX_COUNT);
		if (room <= descriptors)
			error = ENOBUFS;
	}

	/* The frame is written into the ring when it has room. */
	if (error == 0) {
		/* The headers' descriptor, filled but not yet given: in place, or copied into its slot's bounce buffer. */
		first_slot = rtl8168_ring_slot(device->tx_producer, RTL8168_TX_COUNT);
		if (!header_in_place) {
			buffer = (uint8_t *)device->tx_buffers.address + first_slot * RTL8168_BUFFER_BYTES;
			kern_memcpy(buffer, packet->data, headers);
			header_address = device->tx_buffers.device_address + first_slot * RTL8168_BUFFER_BYTES;
		}

		/* Fills the headers' descriptor. */
		descriptor = &device->tx_ring[first_slot];
		descriptor->address_low = (uint32_t)header_address;
		descriptor->address_high = (uint32_t)(header_address >> 32);
		descriptor->extended = extended;

		/* Each fragment's descriptor, given at once: the controller stops at the first one until it is given. */
		slot = first_slot;
		for (index = 0; index < packet->frag_count; index++) {
			slot = rtl8168_ring_slot(device->tx_producer + 1U + index, RTL8168_TX_COUNT);
			(void)frag_bus_address(device, &packet->frags[index], &address);
			descriptor = &device->tx_ring[slot];
			descriptor->address_low = (uint32_t)address;
			descriptor->address_high = (uint32_t)(address >> 32);
			descriptor->extended = extended;
			kern_io_write_barrier();
			descriptor->command = rtl8168_tx_command_part(slot, RTL8168_TX_COUNT, packet->frags[index].length, 0,
			    index + 1U == packet->frag_count, large);
		}

		/* The packet, holding the fragments, stays with the last slot until the frame is sent. */
		device->tx_packets[slot] = packet;

		/* Gives the frame away with its first descriptor, written after all the others. */
		kern_io_write_barrier();
		command = rtl8168_tx_command_part(first_slot, RTL8168_TX_COUNT, (uint32_t)headers, 1, 0, large);
		device->tx_ring[first_slot].command = command;

		/* Counts the descriptors as handed over, then rings the doorbell. */
		device->tx_producer += descriptors;
		kern_io_write_barrier();
		write8(device, RTL8168_REG_TX_POLL, RTL8168_TX_POLL_NORMAL);
	}

	/* Takes the finished packets for freeing. */
	done = take_tx_done_locked(device);

	spin_unlock_irqrestore(&device->lock, irq);

	/* The packet goes back unless the ring holds it; the finished ones are given back; failures counted. */
	if (error != 0)
		packet_buf_free(packet);

	/* Gives back the finished packets and counts the failures. */
	free_tx_done(net, done);
	report_tx_errors(net, errors);

	/* Reports a closed interface, no link or a full ring. */
	if (error != 0)
		return error;

	/* Succeeded: the frame is on the ring. */
	return 0;
}

/*
 * Gives the bus address of a TSO packet's fragment: the lending packet's
 * storage is physically contiguous, so the fragment lies at its offset
 * from the address of the packet's data.  ENOENT when the controller
 * cannot reach it in place.
 */
static int
frag_bus_address(
	struct rtl8168_device *device,
	const struct packet_buf_frag *frag,
	uint64_t *address)
{
	uint64_t physical;
	int error;

	/* The lending packet's data, then the fragment's place from the storage's start. */
	if (frag->packet == NULL || frag->length == 0U)
		return ENOENT;

	/* Takes the bus address of the packet that lends its data. */
	error = packet_buf_physical(frag->packet, &physical);
	if (error != 0)
		return ENOENT;

	/* Moves the address to the fragment's place in the storage. */
	physical -= (uint64_t)(frag->packet->data - frag->packet->storage);
	physical += frag->offset;

	/* What the controller reaches it at. */
	error = drv_dma_physical_address(device->dma, physical, frag->length, RTL8168_DMA_BITS, address);
	if (error != 0)
		return ENOENT;

	/* Succeeded: the bus address. */
	return 0;
}

/* Reports whether the boot parameters turn TCP segmentation offload on. */
static int
tso_wanted(
	void)
{
	const char *line;
	int present;

	/* The boot command line, which an early boot may not have. */
	present = 0;
	line = kern_boot_handoff("boot.command-line");
	if (line != NULL)
		present = kern_boot_parameters_token_present(line, RTL8168_TSO_TOKEN);

	/* The boot parameter asks for it when the token is there. */
	if (present != 0)
		return 1;

	/* The token is not there. */
	return 0;
}

/*
 * Sends finished transmit descriptors back to the free side, receives up
 * to the budget's frames, and lets the controller interrupt again.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_int_task, re_rxeof, re_txeof); Linux v7.2
 * drivers/net/ethernet/realtek/r8169_main.c (rtl_tx, the doorbell rung
 * again after a completion while frames are left).
 */
static unsigned
rtl8168_poll(
	struct net_device *net,
	unsigned budget)
{
	struct rtl8168_device *device;
	struct packet_buf *done;
	unsigned long irq;
	unsigned errors;
	unsigned count;
	unsigned report;

	/* Frees what the controller has sent. */
	device = net->driver_data;
	errors = 0U;
	irq = spin_lock_irqsave(&device->lock);

	/*
	 * Reclaims descriptors only while the interface is open, and rings the
	 * doorbell again for frames still on the ring: the controller can miss
	 * a doorbell rung while it was still fetching, and would otherwise
	 * leave them until the next frame is sent.
	 */
	if (device->opened) {
		errors = reclaim_tx(device);

		/* Frames are still on the ring: asks the controller to look at it again. */
		if (device->tx_consumer != device->tx_producer)
			write8(device, RTL8168_REG_TX_POLL, RTL8168_TX_POLL_NORMAL);
	}

	/* Takes the finished packets for freeing outside the lock. */
	done = take_tx_done_locked(device);

	spin_unlock_irqrestore(&device->lock, irq);

	/* The packets of the sent frames, outside the lock. */
	free_tx_done(net, done);

	/* Counts sent frames that failed. */
	report_tx_errors(net, errors);

	/* Passes received frames to the stack. */
	count = receive_frames(net, budget);

	/*
	 * Lets the controller interrupt again once the receive ring is drained;
	 * a poll that used its whole budget is run again by the worker with the
	 * interrupts still held off, and a closed interface stays quiet.
	 */
	report = 0U;
	irq = spin_lock_irqsave(&device->lock);

	if (device->opened && count < budget)
		write16(device, RTL8168_REG_INTERRUPT_MASK, RTL8168_INTERRUPTS_RUNNING);

	/* Takes a system error for reporting, once. */
	if (device->system_error && !device->system_error_reported) {
		device->system_error_reported = 1U;
		report = 1U;
	}

	spin_unlock_irqrestore(&device->lock, irq);

	/* Reports a system error once. */
	if (report)
		kern_logf("rtl8168: %s PCI Express system error\n", device->name);

	/* Reports the frames received, dropped ones included. */
	return count;
}

/*
 * Brings the controller and the PHY up, hands the rings to the controller
 * and starts the receiver, the transmitter and the interrupts.  The caller
 * holds the transition mutex and the interface is closed.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_init_locked).
 */
static int
start_interface(
	struct rtl8168_device *device)
{
	unsigned long irq;
	uint16_t status;
	int error;

	/* Brings the link up from reset, which leaves the interrupts masked. */
	error = bring_up_link(device);
	if (error != 0) {
		kern_logf("rtl8168: %s link set-up failed (%d)\n", device->name, error);
		return error;
	}

	/*
	 * Empties both rings and sets the MAC up around them; nothing else
	 * touches the registers while the interface is not open.
	 */
	prepare_rings(device);
	error = configure_mac(device);
	if (error != 0) {
		kern_logf("rtl8168: %s MAC set-up failed (%d)\n", device->name, error);
		(void)stop_controller(device);
		return error;
	}

	/* Lets the controller fetch a whole frame with one read, then reach the rings and the buffers. */
	set_read_request_size(device);
	error = drv_pci_device_set_bus_master(device->pci, true);
	if (error != 0) {
		kern_logf("rtl8168: %s bus mastering unavailable (%d)\n", device->name, error);
		(void)stop_controller(device);
		return error;
	}

	/* Starts the receiver, the transmitter and the interrupts, and lets the link thread's checks in. */
	irq = spin_lock_irqsave(&device->lock);

	write8(device, RTL8168_REG_COMMAND, RTL8168_COMMAND_TX_ENABLE | RTL8168_COMMAND_RX_ENABLE);
	write16(device, RTL8168_REG_INTERRUPT_MODERATION, 0U);
	status = read16(device, RTL8168_REG_INTERRUPT_STATUS);
	write16(device, RTL8168_REG_INTERRUPT_STATUS, status);
	write16(device, RTL8168_REG_INTERRUPT_MASK, RTL8168_INTERRUPTS_RUNNING);

	/* Marks the interface open: from here the transmit path, the interrupt handler and the poll work on the rings. */
	device->opened = 1U;

	/* The fresh transmit ring starts at its first descriptor, so a stall is judged from there. */
	device->stall_consumer = 0U;
	device->stall_checks = 0U;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Succeeded: the interface runs. */
	return 0;
}

/*
 * Stops the interface: the interrupts masked, the controller stopped and
 * off the bus' memory, and the packets the transmit ring held freed.  The
 * caller holds the transition mutex.
 *
 * A controller whose reset does not finish may still read the packets it
 * was given in place, so they are left where they are and the failure is
 * reported; the next start resets the controller again and frees them.
 */
static int
stop_interface(
	struct rtl8168_device *device)
{
	unsigned long irq;
	int error;

	/* Closes the producers' gate and masks the interrupts. */
	irq = spin_lock_irqsave(&device->lock);

	device->opened = 0U;
	write16(device, RTL8168_REG_INTERRUPT_MASK, 0U);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Stops the receiver and the transmitter and waits for the DMA to stop. */
	error = stop_controller(device);
	if (error != 0) {
		kern_logf("rtl8168: %s reset at close timed out\n", device->name);
		return error;
	}

	/* Takes the packets the descriptors still held, as the DMA has stopped. */
	free_held_packets(device);

	/* Succeeded: the controller is idle and holds no packet. */
	return 0;
}

/*
 * Frees the packets the transmit descriptors point at in place.  The
 * controller is idle, so it no longer reads them.
 */
static void
free_held_packets(
	struct rtl8168_device *device)
{
	struct packet_buf *done;
	unsigned long irq;
	unsigned slot;

	/* Takes the packets the descriptors still held. */
	irq = spin_lock_irqsave(&device->lock);

	/* Puts each packet still held in place on the list to free. */
	for (slot = 0; slot < RTL8168_TX_COUNT; slot++) {
		/* A slot with a bounce copy or nothing has no packet to free. */
		if (device->tx_packets[slot] == NULL)
			continue;

		/* Moves the packet onto the list to free and empties the slot. */
		device->tx_packets[slot]->next = device->tx_done;
		device->tx_done = device->tx_packets[slot];
		device->tx_packets[slot] = NULL;
	}

	/* Takes the whole list for freeing outside the lock. */
	done = take_tx_done_locked(device);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Gives them back outside the lock. */
	free_tx_done(device->net, done);
}

/*
 * Brings the link up from a reset controller: the MAC taken back from the
 * firmware and reset, the chip's own link power saving turned off, the PCI
 * Express PHY set, and the PHY woken, reset, set with the chip's values,
 * kept from Energy Efficient Ethernet and set to negotiate every speed.
 * The interrupts stay masked.
 *
 * A reset that finishes also means the controller no longer reads the
 * packets a failed close left on the ring, so they are freed here.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_init_locked, the reset; re_attach, the PHY wake-up); Linux v7.2
 * drivers/net/ethernet/realtek/r8169_main.c (rtl_hw_init_8168g before the
 * reset; rtl_hw_start, the clock request and ASPM off before the PCI
 * Express PHY).
 */
static int
bring_up_link(
	struct rtl8168_device *device)
{
	int error;

	/* Takes the MAC back from the firmware, which a close may have handed it to. */
	leave_firmware(device);

	/* Resets the MAC, which stops whatever it was doing. */
	error = reset_controller(device);
	if (error != 0)
		return error;

	/* Masks the interrupts again, which the reset may have changed. */
	mask_interrupts(device);

	/* Frees what a close that could not stop the controller left on the ring. */
	free_held_packets(device);

	/* Turns the chip's own clock request and ASPM off before the PHY is touched. */
	disable_chip_link_power(device);

	/* Wakes the PHY from power down. */
	error = wake_phy(device);
	if (error != 0)
		return error;

	/* Sets the PCI Express PHY up. */
	error = configure_pcie_phy(device);
	if (error != 0)
		return error;

	/* Resets the PHY. */
	error = reset_phy(device);
	if (error != 0)
		return error;

	/* Sets the PHY with the chip's values. */
	error = tune_phy(device);
	if (error != 0)
		return error;

	/* Keeps the link from Energy Efficient Ethernet. */
	error = disable_eee(device);
	if (error != 0)
		return error;

	/* Sets the PHY to negotiate. */
	error = advertise_link(device);
	if (error != 0)
		return error;

	/* Succeeded: the PHY is negotiating. */
	return 0;
}

/*
 * Turns off the chip's own clock request, ASPM and L1 substates, which the
 * controller's link otherwise enters power states with that its PHY does
 * not leave reliably.  The clock request and ASPM bits are behind the
 * configuration lock.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_start, the clearing of the clock request and ASPM before the
 * PHY's set-up; rtl_hw_aspm_clkreq_enable).
 */
static void
disable_chip_link_power(
	struct rtl8168_device *device)
{
	/* Clears the chip's L1 substates. */
	mac_space_modify(device, RTL8168_MAC_OCP_L1_SUBSTATES, RTL8168_L1_SUBSTATES_MASK, 0U);

	/* Opens the configuration registers. */
	write8(device, RTL8168_REG_CONFIG_LOCK, RTL8168_CONFIG_UNLOCK);

	/* Clears the clock request and ASPM enables. */
	clear8(device, RTL8168_REG_CONFIG2, RTL8168_CONFIG2_CLOCK_REQUEST);
	clear8(device, RTL8168_REG_CONFIG5, RTL8168_CONFIG5_ASPM);

	/* Locks the configuration registers again. */
	write8(device, RTL8168_REG_CONFIG_LOCK, RTL8168_CONFIG_LOCK);
}

/*
 * Wakes the PHY: the wake register is cleared and the control register's
 * power-down bit is dropped.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_attach, the writes of the PHY's registers 0x1f and 0x0e).
 */
static int
wake_phy(
	struct rtl8168_device *device)
{
	uint16_t control;
	int error;

	/* Clears the register the wake-up writes. */
	error = mii_write(device, RTL8168_MII_WAKE, 0U);
	if (error != 0)
		return error;

	/* Reads the control register. */
	error = mii_read(device, RTL8168_MII_CONTROL, &control);
	if (error != 0)
		return error;

	/* Writes it back out of power down. */
	control &= (uint16_t)~RTL8168_MII_CONTROL_POWER_DOWN;
	error = mii_write(device, RTL8168_MII_CONTROL, control);
	if (error != 0)
		return error;

	/* Succeeded: the PHY is powered. */
	return 0;
}

/*
 * Resets the PHY with no mode advertised and waits for the reset to finish.
 *
 * Procedure referenced: OpenBSD sys/dev/pci/if_rge.c 1.48 (rge_phy_config,
 * the reset of the PHY before its modes are set).
 */
static int
reset_phy(
	struct rtl8168_device *device)
{
	uint16_t advertise;
	uint16_t control;
	uint64_t deadline;
	unsigned poll;
	int finished;
	int error;

	/* Advertises no 10 or 100 Mbit/s mode. */
	error = mii_read(device, RTL8168_MII_ADVERTISE, &advertise);
	if (error != 0)
		return error;
	advertise &= (uint16_t)~(RTL8168_MII_ADVERTISE_100_FULL | RTL8168_MII_ADVERTISE_100 |
				  RTL8168_MII_ADVERTISE_10_FULL | RTL8168_MII_ADVERTISE_10);
	error = mii_write(device, RTL8168_MII_ADVERTISE, advertise);
	if (error != 0)
		return error;

	/* Advertises no gigabit mode. */
	error = mii_read(device, RTL8168_MII_1000_CONTROL, &control);
	if (error != 0)
		return error;
	control &= (uint16_t)~(RTL8168_MII_1000_FULL | RTL8168_MII_1000_HALF);
	error = mii_write(device, RTL8168_MII_1000_CONTROL, control);
	if (error != 0)
		return error;

	/* Resets the PHY. */
	error = mii_write(device,
			  RTL8168_MII_CONTROL,
			  RTL8168_MII_CONTROL_RESET | RTL8168_MII_CONTROL_AUTONEG | RTL8168_MII_CONTROL_RESTART);
	if (error != 0)
		return error;

	/* Waits for the reset to finish. */
	finished = 0;
	for (poll = 0; poll < RTL8168_PHY_RESET_POLLS; poll++) {
		/* A PHY that does not answer ends the wait. */
		error = mii_read(device, RTL8168_MII_CONTROL, &control);
		if (error != 0)
			return error;

		/* The PHY is out of reset once the bit clears. */
		if ((control & RTL8168_MII_CONTROL_RESET) == 0) {
			finished = 1;
			break;
		}

		/* Sleeps a millisecond before asking again. */
		deadline = clock_ticks() + kern_ms_to_ticks(RTL8168_PHY_RESET_POLL_MS);
		kern_thread_sleep_until(deadline);
	}

	/* Reports a PHY that stays in reset. */
	if (!finished)
		return ETIMEDOUT;

	/* Succeeded: the PHY is out of reset. */
	return 0;
}

/*
 * Sets the PHY to advertise every speed up to a gigabit at both duplexes,
 * with pause, and restarts the negotiation.
 *
 * Procedure referenced: OpenBSD sys/dev/pci/if_rge.c 1.48 (rge_phy_config,
 * the advertisement and the restart of the negotiation).
 */
static int
advertise_link(
	struct rtl8168_device *device)
{
	int error;

	/* Advertises 10 and 100 Mbit/s at both duplexes, with pause. */
	error = mii_write(device,
			  RTL8168_MII_ADVERTISE,
			  RTL8168_MII_ADVERTISE_100_FULL | RTL8168_MII_ADVERTISE_100 |
				  RTL8168_MII_ADVERTISE_10_FULL | RTL8168_MII_ADVERTISE_10 |
				  RTL8168_MII_ADVERTISE_PAUSE_ASYM | RTL8168_MII_ADVERTISE_PAUSE);
	if (error != 0)
		return error;

	/* Advertises gigabit at both duplexes. */
	error = mii_write(device, RTL8168_MII_1000_CONTROL, RTL8168_MII_1000_FULL | RTL8168_MII_1000_HALF);
	if (error != 0)
		return error;

	/* Restarts the negotiation. */
	error = mii_write(device,
			  RTL8168_MII_CONTROL,
			  RTL8168_MII_CONTROL_AUTONEG | RTL8168_MII_CONTROL_RESTART);
	if (error != 0)
		return error;

	/* Succeeded: the PHY is negotiating. */
	return 0;
}

/*
 * Sets the RTL8168H's PCI Express PHY up.  The chip's clock request and
 * ASPM are off by then.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_start_8168h_1, rtl_ephy_init).
 */
static int
configure_pcie_phy(
	struct rtl8168_device *device)
{
	const struct rtl8168_modify *entry;
	uint16_t value;
	unsigned index;
	int error;

	/* Applies each setting as a read-modify-write of its register. */
	for (index = 0; index < sizeof(rtl8168h_ephy) / sizeof(rtl8168h_ephy[0]); index++) {
		entry = &rtl8168h_ephy[index];

		/* Reads the register. */
		error = pcie_phy_read(device, entry->reg, &value);
		if (error != 0)
			return error;

		/* Writes it back with the setting. */
		value = (uint16_t)((value & ~entry->clear) | entry->set);
		error = pcie_phy_write(device, entry->reg, value);
		if (error != 0)
			return error;
	}

	/* Succeeded: the PCI Express PHY is set. */
	return 0;
}

/*
 * Sets the RTL8168H's PHY up after its reset: the early parameters, the
 * ADC bias the MAC holds for the PHY, the transmit filter's corner from
 * the PHY's own level, and the power-saving modes turned off.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_phy_config.c
 * (rtl8168h_2_hw_phy_config) and r8169_main.c
 * (rtl8168h_2_get_adc_bias_ioffset).
 */
static int
tune_phy(
	struct rtl8168_device *device)
{
	uint16_t select;
	uint16_t data;
	uint16_t offset;
	uint16_t level;
	uint16_t corner;
	int error;

	/* Sets the early parameters. */
	error = phy_space_modify_table(device, rtl8168h_phy_early, sizeof(rtl8168h_phy_early) / sizeof(rtl8168h_phy_early[0]));
	if (error != 0)
		return error;

	/* Reads the ADC bias the MAC holds. */
	mac_space_write(device, RTL8168_MAC_OCP_ADC_SELECT, RTL8168_ADC_SELECT_BIAS);
	select = mac_space_read(device, RTL8168_MAC_OCP_ADC_SELECT);
	data = mac_space_read(device, RTL8168_MAC_OCP_ADC_DATA);

	/* Packs it into the PHY's form, with the sign from the select register. */
	offset = (uint16_t)(((data >> 1) & RTL8168_ADC_HIGH_MASK) | (data & RTL8168_ADC_LOW_MASK));
	if ((select & RTL8168_ADC_SELECT_SIGN) != 0U)
		offset |= RTL8168_ADC_SIGN;

	/* Hands it to the PHY unless the MAC holds none. */
	if (offset != RTL8168_ADC_INVALID) {
		error = phy_space_write(device, RTL8168_PHY_ADC_BIAS, offset);
		if (error != 0)
			return error;
	}

	/* Reads the transmit filter's level and lowers it by the margin, not below zero. */
	error = phy_space_read(device, RTL8168_PHY_FILTER_LEVEL, &level);
	if (error != 0)
		return error;
	level &= RTL8168_PHY_FILTER_LEVEL_MASK;
	corner = 0U;
	if (level > RTL8168_PHY_FILTER_LEVEL_SKIP)
		corner = (uint16_t)(level - RTL8168_PHY_FILTER_LEVEL_SKIP);

	/* Sets the corner in each of the four fields. */
	corner = (uint16_t)(corner | (corner << 4) | (corner << 8) | (corner << 12));
	error = phy_space_write(device, RTL8168_PHY_FILTER_CORNER, corner);
	if (error != 0)
		return error;

	/* Turns the power-saving modes off. */
	error = phy_space_modify_table(device, rtl8168h_phy_late, sizeof(rtl8168h_phy_late) / sizeof(rtl8168h_phy_late[0]));
	if (error != 0)
		return error;

	/* Succeeded: the PHY is set. */
	return 0;
}

/*
 * Turns Energy Efficient Ethernet off: the PHY no longer advertises it nor
 * runs it, and the MAC's enables are cleared.  The negotiation that follows
 * takes the advertisement.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_phy_config.c
 * (rtl8168g_config_eee_phy, whose bit is cleared here instead of set);
 * Linux v6.12 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl8168_config_eee_mac, whose bits are cleared here instead of set).
 */
static int
disable_eee(
	struct rtl8168_device *device)
{
	uint32_t value;
	int error;

	/* Stops advertising it at 100 Mbit/s and a gigabit. */
	error = phy_space_modify(device, RTL8168_PHY_EEE_ADVERTISE, RTL8168_PHY_EEE_ADVERTISE_BITS, 0U);
	if (error != 0)
		return error;

	/* Turns the PHY's own enable off. */
	error = phy_space_modify(device, RTL8168_PHY_EEE_ENABLE, RTL8168_PHY_EEE_ENABLE_BIT, 0U);
	if (error != 0)
		return error;

	/* Turns the MAC's enables off. */
	error = ext_mac_read(device, RTL8168_ERI_EEE, &value);
	if (error != 0)
		return error;
	error = ext_mac_write(device, RTL8168_ERI_EEE, RTL8168_ERI_BYTES_ALL, value & ~RTL8168_ERI_EEE_BITS);
	if (error != 0)
		return error;

	/* Succeeded: the link negotiates without it. */
	return 0;
}

/*
 * Sets the RTL8168H's MAC up with the chip's own values: the transmit idle
 * time, the ERI settings, the ASPM entry latencies, the power-saving modes
 * of the PCI Express link turned off, the millisecond timer from the PHY's
 * counter, the MAC OCP settings and the events that leave L1.  The caller
 * has the configuration registers unlocked.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_start, rtl_set_eee_txidle_timer, rtl_hw_start_8168h_1,
 * rtl_set_aspm_entry_latency through CSI, rtl_pcie_state_l2l3_disable,
 * rtl_enable_exit_l1).  The ERI writes keep their order; the ASPM latency
 * and the byte registers follow them.
 */
static int
tune_mac(
	struct rtl8168_device *device)
{
	const struct rtl8168_ext_mac_step *step;
	uint32_t value;
	uint16_t count;
	uint16_t timer;
	unsigned index;
	int error;

	/* Sets the transmit idle time. */
	mac_space_write(device, RTL8168_MAC_OCP_EEE_TX_IDLE, (uint16_t)RTL8168_EEE_TX_IDLE);

	/* Applies the ERI settings in order. */
	for (index = 0; index < sizeof(rtl8168h_ext_mac) / sizeof(rtl8168h_ext_mac[0]); index++) {
		step = &rtl8168h_ext_mac[index];

		/* A plain write names its bytes; a modification reads the longword first. */
		value = step->set;
		if (step->modify) {
			error = ext_mac_read(device, step->address, &value);
			if (error != 0)
				return error;
			value = (value & ~step->clear) | step->set;
		}

		/* Writes it. */
		error = ext_mac_write(device, step->address, step->bytes, value);
		if (error != 0)
			return error;
	}

	/* Sets the ASPM entry latencies in the top byte of the CSI longword. */
	error = config_window_read(device, RTL8168_CSI_ASPM_LATENCY, &value);
	if (error != 0)
		return error;
	value = (value & ~RTL8168_CSI_ASPM_LATENCY_MASK) | RTL8168_CSI_ASPM_LATENCY_VALUE;
	error = config_window_write(device, RTL8168_CSI_ASPM_LATENCY, value);
	if (error != 0)
		return error;

	/* Turns the link's power-saving modes and the L2/L3 ready state off. */
	clear8(device, RTL8168_REG_POWER_MANAGEMENT, RTL8168_POWER_SAVING);
	clear8(device, RTL8168_REG_MISC_1, RTL8168_MISC_1_POWER_SAVING_D3COLD);
	clear8(device, RTL8168_REG_POWER_MANAGEMENT, RTL8168_POWER_SAVING_TX_10M);
	clear8(device, RTL8168_REG_CONFIG3, RTL8168_CONFIG3_READY_L2_L3);

	/* Derives the millisecond timer from the PHY's counter, when it counts. */
	error = phy_space_read(device, RTL8168_PHY_SAW_COUNT, &count);
	if (error != 0)
		return error;
	count &= RTL8168_PHY_SAW_COUNT_MASK;
	if (count != 0U) {
		timer = (uint16_t)((RTL8168_MS_TIMER_RATE / count) & RTL8168_MS_TIMER_MASK);
		mac_space_modify(device, RTL8168_MAC_OCP_MS_TIMER, RTL8168_MS_TIMER_MASK, timer);
	}

	/* Applies the MAC OCP settings in order. */
	for (index = 0; index < sizeof(rtl8168h_mac_ocp) / sizeof(rtl8168h_mac_ocp[0]); index++)
		mac_space_modify(device, rtl8168h_mac_ocp[index].reg, rtl8168h_mac_ocp[index].clear, rtl8168h_mac_ocp[index].set);

	/* Succeeded: the MAC is set. */
	return 0;
}

/*
 * Empties the transmit ring and gives every receive descriptor to the
 * controller.  The last descriptor of each ring marks the ring's end.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_rx_list_init, re_tx_list_init, re_newbuf).
 */
static void
prepare_rings(
	struct rtl8168_device *device)
{
	unsigned slot;

	/* Takes every descriptor back to the CPU. */
	kern_memset(device->tx_ring, 0, RTL8168_TX_COUNT * RTL8168_DESCRIPTOR_BYTES);
	kern_memset(device->rx_ring, 0, RTL8168_RX_COUNT * RTL8168_DESCRIPTOR_BYTES);

	/* Starts both rings at their first descriptor. */
	device->tx_producer = 0U;
	device->tx_consumer = 0U;
	device->rx_consumer = 0U;

	/* Marks the end of the transmit ring. */
	device->tx_ring[RTL8168_TX_COUNT - 1U].command = RTL8168_DESCRIPTOR_END_OF_RING;

	/* Gives every receive descriptor to the controller. */
	for (slot = 0; slot < RTL8168_RX_COUNT; slot++)
		arm_rx_slot(device, slot);

	/* Makes the descriptors visible before the controller is told where they are. */
	kern_io_write_barrier();
}

/* Points one receive descriptor at its buffer and gives it to the controller. */
static void
arm_rx_slot(
	struct rtl8168_device *device,
	unsigned slot)
{
	struct rtl8168_descriptor *descriptor;
	uint64_t address;

	/* Points the descriptor at the slot's buffer. */
	descriptor = &device->rx_ring[slot];
	address = device->rx_buffers.device_address + slot * RTL8168_BUFFER_BYTES;
	descriptor->address_low = (uint32_t)address;
	descriptor->address_high = (uint32_t)(address >> 32);
	descriptor->extended = 0U;

	/* Hands it over after the address is written, with the buffer's size. */
	kern_io_write_barrier();
	descriptor->command = rtl8168_rx_arm(slot, RTL8168_RX_COUNT, RTL8168_BUFFER_BYTES);
}

/*
 * Sets the MAC up around the rings: the ring-mode command, the chip's own
 * values, the station address, the ring addresses, the receive data gate
 * opened, the transmit and receive configurations, and the receive size
 * limit.  The receiver and the transmitter are started afterwards.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_init_locked, the order of the writes of a controller with
 * RL_FLAG_8168G_PLUS); Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_hw_start, the chip's values after the ring-mode command with the
 * configuration registers open).
 */
static int
configure_mac(
	struct rtl8168_device *device)
{
	uint32_t address_low;
	uint32_t address_high;
	uint32_t receive;
	int error;

	/* Sets the ring mode, which the other registers are written after. */
	write16(device, RTL8168_REG_C_PLUS_COMMAND, RTL8168_C_PLUS_COMMAND);

	/* Sets the chip's own values with the configuration registers open. */
	write8(device, RTL8168_REG_CONFIG_LOCK, RTL8168_CONFIG_UNLOCK);
	error = tune_mac(device);
	if (error != 0) {
		write8(device, RTL8168_REG_CONFIG_LOCK, RTL8168_CONFIG_LOCK);
		return error;
	}

	/* Writes the station address back, the high bytes first, with the configuration registers still open. */
	address_low = (uint32_t)device->mac[0] |
		      ((uint32_t)device->mac[1] << 8) |
		      ((uint32_t)device->mac[2] << 16) |
		      ((uint32_t)device->mac[3] << 24);
	address_high = (uint32_t)device->mac[4] | ((uint32_t)device->mac[5] << 8);
	write32(device, RTL8168_REG_STATION + 4U, address_high);
	write32(device, RTL8168_REG_STATION, address_low);
	write8(device, RTL8168_REG_CONFIG_LOCK, RTL8168_CONFIG_LOCK);

	/* Tells the controller where the rings are, the high half first. */
	write32(device, RTL8168_REG_RX_RING_HIGH, (uint32_t)(device->rx_ring_address >> 32));
	write32(device, RTL8168_REG_RX_RING_LOW, (uint32_t)device->rx_ring_address);
	write32(device, RTL8168_REG_TX_RING_HIGH, (uint32_t)(device->tx_ring_address >> 32));
	write32(device, RTL8168_REG_TX_RING_LOW, (uint32_t)device->tx_ring_address);

	/* Opens the receive data path that a close gated off. */
	clear32(device, RTL8168_REG_MISC, RTL8168_MISC_RX_GATE);

	/* Sets the transmit configuration and the transmit size limit. */
	write32(device, RTL8168_REG_TX_CONFIG, RTL8168_TX_CONFIG);
	write8(device, RTL8168_REG_TX_MAX_SIZE, (uint8_t)RTL8168_TX_MAX_SIZE);

	/*
	 * Accepts frames for the station's address and the broadcast and
	 * multicast ones; the stack keeps no list of multicast groups, so the
	 * multicast hash admits every group.
	 */
	write32(device, RTL8168_REG_MULTICAST_LOW, RTL8168_MULTICAST_ALL);
	write32(device, RTL8168_REG_MULTICAST_HIGH, RTL8168_MULTICAST_ALL);
	receive = RTL8168_RX_CONFIG_BASE |
		  RTL8168_RX_ACCEPT_OWN |
		  RTL8168_RX_ACCEPT_MULTICAST |
		  RTL8168_RX_ACCEPT_BROADCAST;
	write32(device, RTL8168_REG_RX_CONFIG, receive);

	/* Keeps the receiver from taking a frame longer than one buffer. */
	write16(device, RTL8168_REG_RX_MAX_SIZE, (uint16_t)RTL8168_RX_MAX_SIZE);

	/* Tells the controller's firmware that a driver is loaded. */
	set8(device, RTL8168_REG_CONFIG1, RTL8168_CONFIG1_DRIVER_LOADED);

	/* Succeeded: the MAC is set. */
	return 0;
}

/*
 * Moves the transmit consumer past every descriptor the controller has
 * finished.  The caller holds the lock.
 *
 * Reports how many of them failed on the wire.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_txeof).
 */
static unsigned
reclaim_tx(
	struct rtl8168_device *device)
{
	struct rtl8168_descriptor *descriptor;
	struct packet_buf *packet;
	uint32_t status;
	unsigned errors;
	unsigned slot;
	int failed;

	/* Walks the ring from the oldest frame on it. */
	errors = 0U;
	while (device->tx_consumer != device->tx_producer) {
		/* Stops at the first descriptor the controller still owns. */
		slot = rtl8168_ring_slot(device->tx_consumer, RTL8168_TX_COUNT);
		descriptor = &device->tx_ring[slot];
		status = descriptor->command;
		if ((status & RTL8168_DESCRIPTOR_OWN) != 0U)
			break;

		/* Counts a frame the MAC reported an error for, reading the status after the write-back that released it. */
		kern_io_read_barrier();
		failed = rtl8168_tx_failed(status);
		if (failed)
			errors++;

		/* Frees the descriptor, keeping the ring's end. */
		descriptor->command = 0U;
		if (slot + 1U == RTL8168_TX_COUNT)
			descriptor->command = RTL8168_DESCRIPTOR_END_OF_RING;

		/* Puts the packet the descriptor held on the list to free. */
		packet = device->tx_packets[slot];
		if (packet != NULL) {
			device->tx_packets[slot] = NULL;
			packet->next = device->tx_done;
			device->tx_done = packet;
		}

		/* Moves the consumer past the descriptor it has freed. */
		device->tx_consumer++;
	}

	/* Reports the failed frames. */
	return errors;
}

/*
 * Copies up to the budget's received frames into packets, gives their
 * descriptors back, and passes the packets to the stack.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_rxeof).
 */
static unsigned
receive_frames(
	struct net_device *net,
	unsigned budget)
{
	struct rtl8168_device *device;
	struct rtl8168_descriptor *descriptor;
	struct packet_buf *packet;
	unsigned long irq;
	uint32_t status;
	uint32_t extended;
	uint32_t length;
	uint8_t *payload;
	unsigned slot;
	unsigned count;
	int alloc_error;
	int verdict;
	int valid;
	int empty;

	/* Takes at most the budget, so one port cannot starve the worker. */
	device = net->driver_data;
	for (count = 0; count < budget; count++) {
		packet = NULL;
		valid = 0;
		empty = 0;
		irq = spin_lock_irqsave(&device->lock);

		/* Looks at the oldest descriptor; a closed ring or one the controller owns ends the batch. */
		slot = rtl8168_ring_slot(device->rx_consumer, RTL8168_RX_COUNT);
		descriptor = &device->rx_ring[slot];
		status = descriptor->command;
		if (!device->opened || (status & RTL8168_DESCRIPTOR_OWN) != 0U)
			empty = 1;

		/* Reads the frame the controller wrote back. */
		if (!empty) {
			/* Reads the buffer only after the write-back that released it. */
			kern_io_read_barrier();
			extended = descriptor->extended;

			/* Takes a whole, good frame that fits one buffer; counts anything else. */
			verdict = rtl8168_rx_frame(status, RTL8168_FRAME_MAX + RTL8168_CRC_BYTES, &length);
			if (verdict == RTL8168_RX_FRAME) {
				/*
				 * Copies the frame without its checksum into a packet;
				 * without one the frame is dropped.
				 */
				payload = NULL;
				packet = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM,
							      length,
							      PACKET_BUF_ALLOC_RECEIVE,
							      &alloc_error);
				if (packet != NULL)
					payload = packet_buf_append(packet, length);
				if (payload != NULL) {
					kern_memcpy(payload,
						    (uint8_t *)device->rx_buffers.address + slot * RTL8168_BUFFER_BYTES,
						    length);
					packet->flags |= rtl8168_rx_checksum_flags(status, extended);
					valid = 1;
				}
			} else {
				/* A frame with an error, split across buffers, or of a size the stack does not take. */
				net->rx_errors++;
			}

			/* Counts a frame dropped for want of a packet or for an error. */
			if (!valid)
				net->rx_dropped++;

			/* Gives the descriptor back to the controller. */
			arm_rx_slot(device, slot);
			device->rx_consumer++;
		}

		spin_unlock_irqrestore(&device->lock, irq);

		/* Ends the batch at an empty ring. */
		if (empty) {
			/* Frees a packet allocated for a frame that was not taken. */
			if (packet != NULL)
				packet_buf_free(packet);
			break;
		}

		/* Passes the packet to the stack, or frees one that holds no frame. */
		if (valid) {
			net_device_receive(net, packet);
		} else if (packet != NULL) {
			packet_buf_free(packet);
		}
	}

	/* Reports the frames taken off the ring, dropped ones included. */
	return count;
}

/* Counts sent frames that failed on the wire. */
static void
report_tx_errors(
	struct net_device *net,
	unsigned errors)
{
	/* Records each failure once. */
	while (errors != 0U) {
		net_device_tx_error(net);
		errors--;
	}
}

/* Starts the thread that follows the link, for the life of the system. */
static void
start_link_thread(
	struct rtl8168_device *device)
{
	int error;

	/* Creates the thread; without it the carrier never comes up. */
	error = kthread_create(link_worker, device, SCHED_PRIORITY_DEFAULT, &device->link_thread);
	if (error != 0) {
		kern_logf("rtl8168: %s link thread unavailable (%d)\n", device->name, error);
		return;
	}

	/* Keeps the interface for the thread, which lives as long as the system. */
	net_device_ref(device->net);

	/* Lets it run. */
	thread_start(device->link_thread);
}

/*
 * Follows the link every RTL8168_LINK_MS, restarts a controller whose
 * transmit ring has stopped, and, while the interface is open, wakes the
 * network worker every RTL8168_POLL_MS for anything a lost interrupt left
 * on the rings, for the life of the system.
 */
static void
link_worker(
	void *argument)
{
	struct rtl8168_device *device;
	unsigned long irq;
	uint64_t next_link;
	uint64_t now;
	uint64_t deadline;
	unsigned opened;
	int stalled;
	int held;

	/* Checks the link at once, then on its interval. */
	device = argument;
	next_link = 0U;
	for (;;) {
		/* Follows the link and the transmit ring when the interval has passed. */
		now = clock_ticks();
		if (now >= next_link) {
			/* Announces a change of the link. */
			check_link(device);

			/*
			 * Frames left on the transmit ring of a link that went
			 * down are sent by no one: the controller restarts and
			 * gives their packets back to the stack.
			 */
			held = transmit_held_without_link(device);
			if (held)
				restart_interface(device, "link down with frames on the transmit ring");

			/* Judges whether the transmit ring has stopped, and restarts the controller when it has. */
			stalled = check_transmit_stall(device);
			if (stalled)
				restart_interface(device, "transmit ring stalled");

			/* Schedules the next look at the link. */
			next_link = now + kern_ms_to_ticks(RTL8168_LINK_MS);
		}

		/* Samples whether the interface is open. */
		irq = spin_lock_irqsave(&device->lock);

		opened = device->opened;

		spin_unlock_irqrestore(&device->lock, irq);

		/* Wakes the worker for the rings of an open interface. */
		if (opened)
			net_device_schedule_poll(device->net);

		/* Sleeps until the next service. */
		deadline = clock_ticks() + kern_ms_to_ticks(RTL8168_POLL_MS);
		kern_thread_sleep_until(deadline);
	}
}

/*
 * Reads the link from the PHY status and announces a change of the
 * carrier, the speed, the duplex or the pause negotiated.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_link_chg_patch and r8169_phylink_handler, which follow the link
 * change; PHYstatus, the register read); FreeBSD 15.0-RELEASE-p12
 * sys/dev/re/if_re.c (re_miibus_statchg).
 */
static void
check_link(
	struct rtl8168_device *device)
{
	unsigned long irq;
	uint8_t status;
	uint8_t link;
	uint32_t mbps;
	unsigned opened;
	unsigned carrier;
	unsigned changed;
	unsigned carrier_changed;
	const char *duplex;
	const char *pause;

	/* Samples the PHY status while the interface is open. */
	irq = spin_lock_irqsave(&device->lock);

	opened = device->opened;
	status = 0U;
	if (opened)
		status = read8(device, RTL8168_REG_PHY_STATUS);

	spin_unlock_irqrestore(&device->lock, irq);

	/* A closed interface has no carrier; the link's bits mean nothing without one. */
	carrier = 0U;
	mbps = 0U;
	link = 0U;
	if (opened && (status & RTL8168_PHY_STATUS_LINK) != 0U) {
		carrier = 1U;
		mbps = rtl8168_speed_of(status);
		link = status & RTL8168_PHY_STATUS_LINK_BITS;
	}

	/* Records the link and whether it moved. */
	irq = spin_lock_irqsave(&device->lock);

	changed = 0U;
	carrier_changed = 0U;
	if (carrier != device->carrier)
		carrier_changed = 1U;
	if (carrier_changed || link != device->link_status) {
		device->carrier = carrier;
		device->link_mbps = mbps;
		device->link_status = link;
		changed = 1U;
	}

	spin_unlock_irqrestore(&device->lock, irq);

	/* Nothing moved. */
	if (!changed)
		return;

	/* Tells the stack the speed, and the carrier when it came or went. */
	device->net->link_mbps = mbps;
	if (carrier_changed)
		(void)net_device_set_carrier(device->net, (int)carrier);

	/* A link that went down has nothing more to tell. */
	if (!carrier) {
		kern_logf_debug(KERN_LOG_CLASS_NET, "rtl8168: %s link down\n", device->name);
		return;
	}

	/* Words the duplex and the pause each way for the log. */
	duplex = "half duplex";
	if ((link & RTL8168_PHY_STATUS_FULL_DUPLEX) != 0U)
		duplex = "full duplex";
	pause = "";
	if ((link & RTL8168_PHY_STATUS_RX_PAUSE) != 0U && (link & RTL8168_PHY_STATUS_TX_PAUSE) != 0U)
		pause = ", pause rx/tx";
	else if ((link & RTL8168_PHY_STATUS_RX_PAUSE) != 0U)
		pause = ", pause rx";
	else if ((link & RTL8168_PHY_STATUS_TX_PAUSE) != 0U)
		pause = ", pause tx";

	/* Tells the new link state. */
	kern_logf_debug(KERN_LOG_CLASS_NET, "rtl8168: %s link up %u Mbit/s %s%s\n", device->name, (unsigned)mbps, duplex, pause);
}

/*
 * Judges whether the transmit ring has stopped: the oldest frame on it is
 * still with the controller after RTL8168_STALL_CHECKS looks in a row and
 * the ring has not moved.  Reports whether the controller should be
 * restarted.  A controller that stalls again after RTL8168_STALL_RESTARTS
 * restarts without sending a frame in between is only reported, once.
 *
 * Procedure referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/re/if_re.c
 * (re_watchdog); Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl8169_tx_timeout).
 */
static int
check_transmit_stall(
	struct rtl8168_device *device)
{
	unsigned long irq;
	uint32_t command;
	unsigned restart;
	unsigned give_up;
	unsigned owned;
	unsigned slot;

	/* Looks at the oldest frame on the transmit ring. */
	restart = 0U;
	give_up = 0U;
	owned = 0U;
	irq = spin_lock_irqsave(&device->lock);

	/* A ring that moved since the last look has made progress, which forgives earlier restarts. */
	if (device->tx_consumer != device->stall_consumer) {
		device->stall_consumer = device->tx_consumer;
		device->stall_checks = 0U;
		device->stall_restarts = 0U;
	}

	/* Notes whether the oldest frame is still with the controller. */
	if (device->opened && device->tx_consumer != device->tx_producer) {
		slot = rtl8168_ring_slot(device->tx_consumer, RTL8168_TX_COUNT);
		command = device->tx_ring[slot].command;
		if ((command & RTL8168_DESCRIPTOR_OWN) != 0U)
			owned = 1U;
	}

	/* Counts the looks in a row that found it so; one that did not starts the count over. */
	if (owned)
		device->stall_checks++;
	else
		device->stall_checks = 0U;

	/* Decides whether the ring has stopped, and whether another restart is allowed. */
	if (device->stall_checks >= RTL8168_STALL_CHECKS) {
		device->stall_checks = 0U;
		if (device->stall_restarts < RTL8168_STALL_RESTARTS) {
			/* The restart empties the ring, so its consumer starts again from the first descriptor. */
			device->stall_restarts++;
			device->stall_consumer = 0U;
			restart = 1U;
		} else if (device->stall_restarts == RTL8168_STALL_RESTARTS) {
			/* The restarts did not help; the stall is reported once and left alone. */
			device->stall_restarts++;
			give_up = 1U;
		}
	}

	spin_unlock_irqrestore(&device->lock, irq);

	/* Reports a stall the driver stops restarting. */
	if (give_up)
		kern_logf("rtl8168: %s transmit ring stalled again, not restarting\n", device->name);

	/* Reports whether the controller should be restarted. */
	if (restart)
		return 1;

	/* Succeeded: no restart is wanted. */
	return 0;
}

/*
 * Reports whether the transmit ring of an open interface whose link is
 * down still holds frames, after giving back the packets of those the
 * controller finished: no link will send the rest, so the caller restarts
 * the controller, which gives theirs back (free_held_packets), so that no
 * connection stays throttled by what they hold (TCP Small Queues).
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_watchdog_task: with the carrier off and descriptors still in use
 * on the transmit ring, the controller is reset to flush them), as the
 * Intel driver here does.  Linux v7.2's r8169 gets there through runtime
 * power management instead (r8169_phylink_handler: pm_runtime_idle at
 * link down; rtl8169_runtime_suspend, rtl8169_net_suspend and
 * rtl8169_down, whose rtl8169_cleanup clears the transmit ring).
 */
static int
transmit_held_without_link(
	struct rtl8168_device *device)
{
	struct packet_buf *done;
	unsigned long irq;
	unsigned errors;
	int held;

	/* Reclaims what the controller finished, and looks at what is left, under the lock. */
	errors = 0U;
	held = 0;
	irq = spin_lock_irqsave(&device->lock);

	if (device->opened && !device->carrier) {
		errors = reclaim_tx(device);
		if (device->tx_consumer != device->tx_producer)
			held = 1;
	}

	/* Takes the packets the device finished, to give back outside the lock. */
	done = take_tx_done_locked(device);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Gives the finished ones back and counts their failures, outside the lock. */
	free_tx_done(device->net, done);
	report_tx_errors(device->net, errors);

	/* Reports whether frames are left. */
	return held;
}

/*
 * Stops and starts the interface again, for a transmit ring that stopped
 * or that a link gone down left frames on; reason says which.  An
 * interface that was closed meanwhile stays closed.
 */
static void
restart_interface(
	struct rtl8168_device *device,
	const char *reason)
{
	unsigned long irq;
	unsigned opened;
	int error;

	/* Keeps every other change of the interface's state out while this one runs. */
	mutex_lock(&device->transition);

	/* Samples whether the interface is still open. */
	irq = spin_lock_irqsave(&device->lock);

	opened = device->opened;

	spin_unlock_irqrestore(&device->lock, irq);

	/* A closed interface has nothing to restart. */
	if (!opened) {
		mutex_unlock(&device->transition);
		return;
	}

	/* Tells why. */
	kern_logf("rtl8168: %s %s, restarting\n", device->name, reason);

	/* Stops the controller; a failure is logged where it happens and the interface stays closed. */
	error = stop_interface(device);
	if (error != 0) {
		mutex_unlock(&device->transition);
		return;
	}

	/* Starts it again from reset. */
	error = start_interface(device);
	if (error != 0)
		kern_logf("rtl8168: %s restart failed (%d)\n", device->name, error);

	/* Lets the next change of the interface's state in. */
	mutex_unlock(&device->transition);
}

/*
 * Stops the controller for the system's sleep.  An open interface is
 * closed and remembered, so that the resume opens it again.
 *
 * A controller that does not stop is reported and the sleep goes on: the
 * function is powered down anyway, and the resume starts it from reset.
 */
static int
rtl8168_suspend(
	struct drv_pci_device *pci)
{
	struct rtl8168_device *device;
	unsigned long irq;
	unsigned opened;

	/* Keeps every other change of the interface's state out while this one runs. */
	device = drv_pci_device_driver_data(pci);
	mutex_lock(&device->transition);

	/* Samples whether the interface is open. */
	irq = spin_lock_irqsave(&device->lock);

	opened = device->opened;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Closes an open interface and remembers that it was open; a failure is logged where it happens. */
	device->resume_open = 0U;
	if (opened) {
		device->resume_open = 1U;
		(void)stop_interface(device);
	}

	/* Lets the next change of the interface's state in. */
	mutex_unlock(&device->transition);

	/* Succeeded: the controller is idle. */
	return 0;
}

/*
 * Brings the controller back after the system's sleep: the interrupts are
 * masked again, the link's power saving is turned off again, and an
 * interface that was open is opened from reset.
 */
static int
rtl8168_resume(
	struct drv_pci_device *pci)
{
	struct rtl8168_device *device;
	int error;

	/* Keeps every other change of the interface's state out while this one runs. */
	device = drv_pci_device_driver_data(pci);
	mutex_lock(&device->transition);

	/* Masks the interrupts and turns the link's power saving off, which the sleep may have undone. */
	mask_interrupts(device);
	disable_link_power_management(device);

	/* Opens an interface that was open when the system went to sleep. */
	error = 0;
	if (device->resume_open) {
		device->resume_open = 0U;
		error = start_interface(device);
	}

	/* Lets the next change of the interface's state in. */
	mutex_unlock(&device->transition);

	/* Reports an interface that could not be opened again. */
	if (error != 0)
		return error;

	/* Succeeded: the controller runs as it did before the sleep. */
	return 0;
}

/*
 * Reads one register of the PHY's OCP space.
 *
 * The window sets its flag once the data has arrived.
 *
 * Procedure referenced: OpenBSD sys/dev/pci/if_rge.c 1.48
 * (rge_read_phy_ocp).
 */
static int
phy_space_read(
	struct rtl8168_device *device,
	uint16_t reg,
	uint16_t *value)
{
	uint32_t window;
	unsigned poll;
	int error;

	/* Names the register. */
	window = (uint32_t)(reg >> 1) << RTL8168_OCP_ADDRESS_SHIFT;
	write32(device, RTL8168_REG_PHY_OCP, window);

	/* Waits for the PHY to answer. */
	error = ETIMEDOUT;
	for (poll = 0; poll < RTL8168_PHY_POLLS; poll++) {
		kern_usleep_range(RTL8168_PHY_POLL_US, RTL8168_PHY_POLL_US);

		/* The data is valid once the flag is set. */
		window = read32(device, RTL8168_REG_PHY_OCP);
		if ((window & RTL8168_OCP_BUSY) != 0U) {
			*value = (uint16_t)(window & RTL8168_OCP_DATA_MASK);
			error = 0;
			break;
		}
	}

	/* Reports a PHY that never answers. */
	if (error != 0)
		return error;

	/* Succeeded: the register's value is in place. */
	return 0;
}

/*
 * Writes one register of the PHY's OCP space.
 *
 * The window clears its flag once the PHY has taken the value.
 *
 * Procedure referenced: OpenBSD sys/dev/pci/if_rge.c 1.48
 * (rge_write_phy_ocp).
 */
static int
phy_space_write(
	struct rtl8168_device *device,
	uint16_t reg,
	uint16_t value)
{
	uint32_t window;
	unsigned poll;
	int error;

	/* Names the register and the value with the write bit. */
	window = (uint32_t)(reg >> 1) << RTL8168_OCP_ADDRESS_SHIFT;
	window |= value;
	window |= RTL8168_OCP_BUSY;
	write32(device, RTL8168_REG_PHY_OCP, window);

	/* Waits for the PHY to take it. */
	error = ETIMEDOUT;
	for (poll = 0; poll < RTL8168_PHY_POLLS; poll++) {
		kern_usleep_range(RTL8168_PHY_POLL_US, RTL8168_PHY_POLL_US);

		/* The write is done once the flag is clear. */
		window = read32(device, RTL8168_REG_PHY_OCP);
		if ((window & RTL8168_OCP_BUSY) == 0U) {
			error = 0;
			break;
		}
	}

	/* Reports a PHY that never takes the value. */
	if (error != 0)
		return error;

	/* Succeeded: the PHY took the value. */
	return 0;
}

/* Reads one clause-22 register of the PHY through its OCP space. */
static int
mii_read(
	struct rtl8168_device *device,
	unsigned reg,
	uint16_t *value)
{
	int error;

	/* Reads the register's OCP copy. */
	error = phy_space_read(device, (uint16_t)(RTL8168_PHY_OCP_MII_BASE + reg * 2U), value);
	if (error != 0)
		return error;

	/* Succeeded: the value is the register's. */
	return 0;
}

/* Writes one clause-22 register of the PHY through its OCP space. */
static int
mii_write(
	struct rtl8168_device *device,
	unsigned reg,
	uint16_t value)
{
	int error;

	/* Writes the register's OCP copy. */
	error = phy_space_write(device, (uint16_t)(RTL8168_PHY_OCP_MII_BASE + reg * 2U), value);
	if (error != 0)
		return error;

	/* Succeeded: the PHY took the value. */
	return 0;
}

/* Sets bits of one byte register. */
static void
set8(
	struct rtl8168_device *device,
	uint32_t offset,
	uint8_t bits)
{
	uint8_t value;

	/* Writes the register back with the bits. */
	value = read8(device, offset);
	write8(device, offset, (uint8_t)(value | bits));
}

/* Clears bits of one byte register. */
static void
clear8(
	struct rtl8168_device *device,
	uint32_t offset,
	uint8_t bits)
{
	uint8_t value;

	/* Writes the register back without the bits. */
	value = read8(device, offset);
	write8(device, offset, (uint8_t)(value & ~bits));
}

/*
 * Takes the list of the packets whose frames the controller has finished,
 * for the caller to free once it has released the lock.  The caller holds
 * the lock.
 */
static struct packet_buf *
take_tx_done_locked(
	struct rtl8168_device *device)
{
	struct packet_buf *list;

	/* The whole list, the device's emptied. */
	list = device->tx_done;
	device->tx_done = NULL;

	/* Succeeded: the list, or none. */
	return list;
}

/*
 * Gives a list of packets linked by next, which the controller no longer
 * reads (sent, or held at a stop), back to the stack.
 */
static void
free_tx_done(
	struct net_device *net,
	struct packet_buf *list)
{
	struct packet_buf *next;

	/* Gives each packet back in turn. */
	while (list != NULL) {
		next = list->next;
		list->next = NULL;
		net_device_tx_done(net, list);
		list = next;
	}
}

/*
 * Changes some bits of one register of the PHY's OCP space.  A clear mask
 * of every bit writes the bits to set without reading the register.
 */
static int
phy_space_modify(
	struct rtl8168_device *device,
	uint16_t reg,
	uint16_t clear,
	uint16_t set)
{
	uint16_t value;
	int error;

	/* Reads the register unless the whole of it is replaced. */
	value = 0U;
	if (clear != 0xffffU) {
		error = phy_space_read(device, reg, &value);
		if (error != 0)
			return error;
	}

	/* Writes it back with the change. */
	value = (uint16_t)((value & ~clear) | set);
	error = phy_space_write(device, reg, value);
	if (error != 0)
		return error;

	/* Succeeded: the PHY took the value. */
	return 0;
}

/* Applies a list of changes to the PHY's OCP space in order. */
static int
phy_space_modify_table(
	struct rtl8168_device *device,
	const struct rtl8168_modify *table,
	unsigned count)
{
	unsigned index;
	int error;

	/* Applies each change; a PHY that stops answering ends the list. */
	for (index = 0; index < count; index++) {
		error = phy_space_modify(device, table[index].reg, table[index].clear, table[index].set);
		if (error != 0)
			return error;
	}

	/* Succeeded: every change is in. */
	return 0;
}

/*
 * Reads one register of the MAC's OCP space.  The window answers at once.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (__r8168_mac_ocp_read).
 */
static uint16_t
mac_space_read(
	struct rtl8168_device *device,
	uint16_t reg)
{
	uint32_t window;

	/* Names the register and reads its value back. */
	write32(device, RTL8168_REG_MAC_OCP, (uint32_t)reg << RTL8168_MAC_OCP_ADDRESS_SHIFT);
	window = read32(device, RTL8168_REG_MAC_OCP);

	/* Reports the register's value. */
	return (uint16_t)(window & RTL8168_WINDOW_DATA_MASK);
}

/*
 * Writes one register of the MAC's OCP space.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (__r8168_mac_ocp_write).
 */
static void
mac_space_write(
	struct rtl8168_device *device,
	uint16_t reg,
	uint16_t value)
{
	/* Names the register and the value with the write flag. */
	write32(device, RTL8168_REG_MAC_OCP, RTL8168_WINDOW_FLAG | ((uint32_t)reg << RTL8168_MAC_OCP_ADDRESS_SHIFT) | value);
}

/*
 * Changes some bits of one register of the MAC's OCP space.  A clear mask
 * of every bit writes the bits to set without reading the register.
 */
static void
mac_space_modify(
	struct rtl8168_device *device,
	uint16_t reg,
	uint16_t clear,
	uint16_t set)
{
	uint16_t value;

	/* Reads the register unless the whole of it is replaced. */
	value = 0U;
	if (clear != 0xffffU)
		value = mac_space_read(device, reg);

	/* Writes it back with the change. */
	mac_space_write(device, reg, (uint16_t)((value & ~clear) | set));
}

/*
 * Reads one longword of the ERI space.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (_rtl_eri_read).
 */
static int
ext_mac_read(
	struct rtl8168_device *device,
	uint16_t address,
	uint32_t *value)
{
	uint32_t window;
	unsigned poll;
	int error;

	/* Names the longword with all its bytes. */
	write32(device, RTL8168_REG_ERI_ADDRESS, (RTL8168_ERI_BYTES_ALL << RTL8168_ERI_BYTES_SHIFT) | address);

	/* Waits for the data. */
	error = ETIMEDOUT;
	for (poll = 0; poll < RTL8168_ERI_POLLS; poll++) {
		kern_usleep_range(RTL8168_ERI_POLL_US, RTL8168_ERI_POLL_US);

		/* The data is valid once the flag is set. */
		window = read32(device, RTL8168_REG_ERI_ADDRESS);
		if ((window & RTL8168_WINDOW_FLAG) != 0U) {
			*value = read32(device, RTL8168_REG_ERI_DATA);
			error = 0;
			break;
		}
	}

	/* Reports a window that never answers. */
	if (error != 0)
		return error;

	/* Succeeded: the longword is in place. */
	return 0;
}

/*
 * Writes the named bytes of one longword of the ERI space.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (_rtl_eri_write).
 */
static int
ext_mac_write(
	struct rtl8168_device *device,
	uint16_t address,
	unsigned bytes,
	uint32_t value)
{
	uint32_t window;
	unsigned poll;
	int error;

	/* Hands over the data, then names the longword and its bytes with the write flag. */
	write32(device, RTL8168_REG_ERI_DATA, value);
	write32(device,
		RTL8168_REG_ERI_ADDRESS,
		RTL8168_WINDOW_FLAG | ((uint32_t)bytes << RTL8168_ERI_BYTES_SHIFT) | address);

	/* Waits for the write to finish. */
	error = ETIMEDOUT;
	for (poll = 0; poll < RTL8168_ERI_POLLS; poll++) {
		kern_usleep_range(RTL8168_ERI_POLL_US, RTL8168_ERI_POLL_US);

		/* The write is done once the flag is clear. */
		window = read32(device, RTL8168_REG_ERI_ADDRESS);
		if ((window & RTL8168_WINDOW_FLAG) == 0U) {
			error = 0;
			break;
		}
	}

	/* Reports a window that never finishes. */
	if (error != 0)
		return error;

	/* Succeeded: the longword is written. */
	return 0;
}

/*
 * Reads one register of the PCI Express PHY.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_ephy_read).
 */
static int
pcie_phy_read(
	struct rtl8168_device *device,
	uint16_t reg,
	uint16_t *value)
{
	uint32_t window;
	unsigned poll;
	int error;

	/* Names the register. */
	write32(device, RTL8168_REG_EPHY, (uint32_t)(reg & RTL8168_EPHY_REG_MASK) << RTL8168_EPHY_REG_SHIFT);

	/* Waits for the data. */
	error = ETIMEDOUT;
	for (poll = 0; poll < RTL8168_EPHY_POLLS; poll++) {
		kern_usleep_range(RTL8168_EPHY_POLL_US, RTL8168_EPHY_POLL_US);

		/* The data is valid once the flag is set. */
		window = read32(device, RTL8168_REG_EPHY);
		if ((window & RTL8168_WINDOW_FLAG) != 0U) {
			*value = (uint16_t)(window & RTL8168_WINDOW_DATA_MASK);
			error = 0;
			break;
		}
	}

	/* Reports a PHY that never answers. */
	if (error != 0)
		return error;

	/* Succeeded: the register's value is in place. */
	return 0;
}

/*
 * Writes one register of the PCI Express PHY and gives it the pause it
 * takes after a write.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_ephy_write).
 */
static int
pcie_phy_write(
	struct rtl8168_device *device,
	uint16_t reg,
	uint16_t value)
{
	uint32_t window;
	unsigned poll;
	int error;

	/* Names the register and the value with the write flag. */
	window = RTL8168_WINDOW_FLAG | ((uint32_t)(reg & RTL8168_EPHY_REG_MASK) << RTL8168_EPHY_REG_SHIFT) | value;
	write32(device, RTL8168_REG_EPHY, window);

	/* Waits for the write to finish, then pauses. */
	error = ETIMEDOUT;
	for (poll = 0; poll < RTL8168_EPHY_POLLS; poll++) {
		kern_usleep_range(RTL8168_EPHY_POLL_US, RTL8168_EPHY_POLL_US);

		/* The write is done once the flag is clear. */
		window = read32(device, RTL8168_REG_EPHY);
		if ((window & RTL8168_WINDOW_FLAG) == 0U) {
			kern_usleep_range(RTL8168_EPHY_SETTLE_US, RTL8168_EPHY_SETTLE_US);
			error = 0;
			break;
		}
	}

	/* Reports a PHY that never finishes. */
	if (error != 0)
		return error;

	/* Succeeded: the PHY took the value and has had its pause. */
	return 0;
}

/*
 * Reads one longword of the function's configuration space through the
 * controller's CSI window.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_csi_read).
 */
static int
config_window_read(
	struct rtl8168_device *device,
	uint32_t address,
	uint32_t *value)
{
	struct drv_pci_address location;
	uint32_t window;
	unsigned poll;
	int error;

	/* Names the longword of this function with every byte. */
	drv_pci_device_address(device->pci, &location);
	window = (address & RTL8168_CSI_ADDRESS_MASK) | RTL8168_CSI_BYTE_ENABLE;
	window |= (uint32_t)location.function << RTL8168_CSI_FUNCTION_SHIFT;
	write32(device, RTL8168_REG_CSI_ADDRESS, window);

	/* Waits for the data. */
	error = ETIMEDOUT;
	for (poll = 0; poll < RTL8168_CSI_POLLS; poll++) {
		kern_usleep_range(RTL8168_CSI_POLL_US, RTL8168_CSI_POLL_US);

		/* The data is valid once the flag is set. */
		window = read32(device, RTL8168_REG_CSI_ADDRESS);
		if ((window & RTL8168_WINDOW_FLAG) != 0U) {
			*value = read32(device, RTL8168_REG_CSI_DATA);
			error = 0;
			break;
		}
	}

	/* Reports a window that never answers. */
	if (error != 0)
		return error;

	/* Succeeded: the longword is in place. */
	return 0;
}

/*
 * Writes one longword of the function's configuration space through the
 * controller's CSI window.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_csi_write).
 */
static int
config_window_write(
	struct rtl8168_device *device,
	uint32_t address,
	uint32_t value)
{
	struct drv_pci_address location;
	uint32_t window;
	unsigned poll;
	int error;

	/* Hands over the data, then names the longword of this function with every byte and the write flag. */
	drv_pci_device_address(device->pci, &location);
	write32(device, RTL8168_REG_CSI_DATA, value);
	window = RTL8168_WINDOW_FLAG | (address & RTL8168_CSI_ADDRESS_MASK) | RTL8168_CSI_BYTE_ENABLE;
	window |= (uint32_t)location.function << RTL8168_CSI_FUNCTION_SHIFT;
	write32(device, RTL8168_REG_CSI_ADDRESS, window);

	/* Waits for the write to finish. */
	error = ETIMEDOUT;
	for (poll = 0; poll < RTL8168_CSI_POLLS; poll++) {
		kern_usleep_range(RTL8168_CSI_POLL_US, RTL8168_CSI_POLL_US);

		/* The write is done once the flag is clear. */
		window = read32(device, RTL8168_REG_CSI_ADDRESS);
		if ((window & RTL8168_WINDOW_FLAG) == 0U) {
			error = 0;
			break;
		}
	}

	/* Reports a window that never finishes. */
	if (error != 0)
		return error;

	/* Succeeded: the longword is written. */
	return 0;
}

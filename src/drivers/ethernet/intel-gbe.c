/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Intel gigabit Ethernet controllers of the e1000 family: the 82574, a
 * PCI Express MAC with its own PHY, and the I219 of a Sunrise Point PCH,
 * whose MAC sits in the chipset and whose PHY is outside it, shared with the
 * management engine (ME) over SMBus.
 *
 * Both have one memory BAR of longword registers, a transmit and a receive
 * ring of 16-byte descriptors, and one interrupt vector, taken as MSI when
 * the function offers it.  The two kinds share the hot path; they differ in
 * how they are reset, how the PHY is reached and made ready, and in the
 * fixed register values set before the rings start.  The PCI device number
 * picks the kind from the driver's table.
 *
 * The PHY is reached through the MDI control register while the driver
 * holds the PHY: on the I219 that is the software flag it shares with the
 * ME and the hardware, on the 82574 the MDIO ownership bit in the same
 * register.  Every PHY access, every write of the device control register
 * and every reset run under the transition mutex.  At attach (and at
 * resume) the I219's PHY is first brought out of its low power state (ULP)
 * and its interconnect back from SMBus to PCI Express, then the controller
 * is reset with its PHY, and published as a network interface under the
 * station address the reset loaded.  The controller does not reach memory
 * and the interface has no carrier until the interface is opened: opening
 * resets the controller again, sets the MAC and the PHY up, hands the
 * rings to the controller and turns bus mastering on; closing reverses it.
 *
 * Frames are received and sent in the network worker's poll, which an
 * interrupt (frames received, transmit descriptors written back) or the
 * link thread wakes; the packets of sent frames go back to the stack
 * (net_device_tx_done).  The link thread, which lives as long as the
 * system, reads the MAC's link status twice a second and the PHY when the
 * link changes, follows the link with the carrier, sets what the I219
 * needs for the link's speed, and restarts a controller whose transmit
 * ring has stopped moving or still holds frames when the link went down.
 *
 * With the boot parameter intel-gbe.tso=on the 82574 takes a TCP segment
 * of up to 38 fragments as one frame (TCP segmentation offload): a context
 * descriptor that names the headers and the segment size, a descriptor of
 * a copy of the headers, and a descriptor for each fragment, and the
 * controller cuts the frame into segments.  The I219 does not offer it, as
 * its chipset's erratum asks.  It is off by default, as the BSD driver
 * keeps it, because stalls of the ring with it are not understood.
 */

#include <drivers/ethernet/intel-gbe.h>

#include <drivers/generic/dma.h>
#include <drivers/pci/pci.h>
#include <drivers/kapi/boot.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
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

#include "intel-gbe-format.h"

/*
 * The PCI identities of the controllers.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/hw.h
 * (E1000_DEV_ID_82574L, E1000_DEV_ID_PCH_SPT_I219_LM4); FreeBSD
 * 15.0-RELEASE-p12 sys/dev/e1000/e1000_hw.h (the same device numbers).
 */
#define INTEL_GBE_PCI_VENDOR_INTEL	0x8086U
#define INTEL_GBE_PCI_DEVICE_82574L	0x10d3U
#define INTEL_GBE_PCI_DEVICE_I219_LM	0x15d7U

/*
 * The smallest memory BAR the driver takes for the registers: the last
 * register it uses is below 0x6000.
 */
#define INTEL_GBE_REGISTER_BAR_MINIMUM	0x6000U

/*
 * The registers both kinds have: device control and status, extended
 * control, MDI control, the interrupt cause (cleared by its read), throttle,
 * mask set and mask clear, the receive and transmit control, the extended
 * configuration control that holds the PHY ownership bit, the packet
 * buffer allocation, the two rings, the transmit arbitration, the receive
 * checksum and filter control, the multicast table, the first receive
 * address, the wake-up control, and the missed packet count (cleared by
 * its read).
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/regs.h
 * (E1000_CTRL, E1000_STATUS, E1000_CTRL_EXT, E1000_MDIC, E1000_ICR,
 * E1000_ITR, E1000_IMS, E1000_IMC, E1000_RCTL, E1000_TCTL,
 * E1000_EXTCNF_CTRL, E1000_PBA, E1000_RDBAL, E1000_RDBAH, E1000_RDLEN,
 * E1000_RDH, E1000_RDT, E1000_RDTR, E1000_RXDCTL, E1000_RADV,
 * E1000_TDBAL, E1000_TDBAH, E1000_TDLEN, E1000_TDH, E1000_TDT,
 * E1000_TIDV, E1000_TXDCTL, E1000_TADV, E1000_TARC, E1000_RXCSUM,
 * E1000_RFCTL, E1000_MTA, E1000_RAL, E1000_RAH, E1000_WUC, E1000_MPC,
 * E1000_GCR); FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_regs.h (the
 * same offsets).
 */
#define INTEL_GBE_REG_CONTROL			0x00000U
#define INTEL_GBE_REG_STATUS			0x00008U
#define INTEL_GBE_REG_EXTENDED_CONTROL		0x00018U
#define INTEL_GBE_REG_MDI			0x00020U
#define INTEL_GBE_REG_INTERRUPT_CAUSE		0x000c0U
#define INTEL_GBE_REG_INTERRUPT_THROTTLE	0x000c4U
#define INTEL_GBE_REG_INTERRUPT_MASK_SET	0x000d0U
#define INTEL_GBE_REG_INTERRUPT_MASK_CLEAR	0x000d8U
#define INTEL_GBE_REG_RX_CONTROL		0x00100U
#define INTEL_GBE_REG_TX_CONTROL		0x00400U
#define INTEL_GBE_REG_EXTENDED_CONFIG		0x00f00U
#define INTEL_GBE_REG_PACKET_BUFFER		0x01000U
#define INTEL_GBE_REG_RX_RING_LOW		0x02800U
#define INTEL_GBE_REG_RX_RING_HIGH		0x02804U
#define INTEL_GBE_REG_RX_RING_LENGTH		0x02808U
#define INTEL_GBE_REG_RX_HEAD			0x02810U
#define INTEL_GBE_REG_RX_TAIL			0x02818U
#define INTEL_GBE_REG_RX_DELAY			0x02820U
#define INTEL_GBE_REG_RX_RING_CONTROL		0x02828U
#define INTEL_GBE_REG_RX_ABSOLUTE_DELAY		0x0282cU
#define INTEL_GBE_REG_TX_RING_LOW		0x03800U
#define INTEL_GBE_REG_TX_RING_HIGH		0x03804U
#define INTEL_GBE_REG_TX_RING_LENGTH		0x03808U
#define INTEL_GBE_REG_TX_HEAD			0x03810U
#define INTEL_GBE_REG_TX_TAIL			0x03818U
#define INTEL_GBE_REG_TX_DELAY			0x03820U
#define INTEL_GBE_REG_TX_RING_CONTROL_0		0x03828U
#define INTEL_GBE_REG_TX_ABSOLUTE_DELAY		0x0382cU
#define INTEL_GBE_REG_TX_ARBITRATION_0		0x03840U
#define INTEL_GBE_REG_TX_RING_CONTROL_1		0x03928U
#define INTEL_GBE_REG_TX_ARBITRATION_1		0x03940U
#define INTEL_GBE_REG_RX_CHECKSUM		0x05000U
#define INTEL_GBE_REG_RX_FILTER_CONTROL		0x05008U
#define INTEL_GBE_REG_MULTICAST_TABLE		0x05200U
#define INTEL_GBE_REG_RX_ADDRESS_LOW		0x05400U
#define INTEL_GBE_REG_RX_ADDRESS_HIGH		0x05404U
#define INTEL_GBE_REG_WAKE_CONTROL		0x05800U
#define INTEL_GBE_REG_MISSED_PACKETS		0x04010U
#define INTEL_GBE_REG_PCIE_CONTROL		0x05b00U

/*
 * The 82574's own registers: the EEPROM control that reports the end of
 * the configuration load, the address and type that tell received pause
 * frames, and the second PCI Express control register.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/regs.h
 * (E1000_EECD, E1000_FCAL, E1000_FCAH, E1000_FCT, E1000_GCR, E1000_GCR2).
 */
#define INTEL_GBE_REG_EEPROM_CONTROL		0x00010U
#define INTEL_GBE_REG_PAUSE_ADDRESS_LOW		0x00028U
#define INTEL_GBE_REG_PAUSE_ADDRESS_HIGH	0x0002cU
#define INTEL_GBE_REG_PAUSE_TYPE		0x00030U
#define INTEL_GBE_REG_PCIE_CONTROL_2		0x05b64U

/*
 * The PCH's own registers.  Several share an offset with a different
 * register of the 82574 (0x10, 0x28 and 0xe4), so each is only touched on
 * its own kind: the K1-off copy, the beacon duration, the configuration
 * source bits, the PHY configuration counter, the side clock and SMBus
 * release control, the transmit inter-packet gap, the PCI Express analog
 * configuration, the IOSF control of the transmit errata, the size of the
 * PHY's extended configuration, the MAC's copy of the PHY's power settings,
 * the packet buffer ECC, the band gap, the host-to-ME and the firmware state
 * registers, the sideband clock gating and the request fix.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/regs.h
 * (E1000_FEXTNVM6, E1000_FEXTNVM4, E1000_FEXTNVM, E1000_FEXTNVM3,
 * E1000_FEXTNVM7, E1000_TIPG, E1000_PCIEANACFG, E1000_IOSFPC,
 * E1000_EXTCNF_SIZE, E1000_PHY_CTRL, E1000_PBECCSTS, E1000_KABGTXD,
 * E1000_FWSM, E1000_FEXTNVM9, E1000_FEXTNVM11) and ich8lan.h (E1000_H2ME);
 * FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_regs.h (the same offsets).
 */
#define INTEL_GBE_REG_PCH_K1_OFF		0x00010U
#define INTEL_GBE_REG_PCH_BEACON		0x00024U
#define INTEL_GBE_REG_PCH_CONFIG_SOURCE		0x00028U
#define INTEL_GBE_REG_PCH_PHY_COUNTER		0x0003cU
#define INTEL_GBE_REG_PCH_CLOCK_CONTROL		0x000e4U
#define INTEL_GBE_REG_TX_GAP			0x00410U
#define INTEL_GBE_REG_PCH_PCIE_ANALOG		0x00f18U
#define INTEL_GBE_REG_PCH_IOSF_CONTROL		0x00f28U
#define INTEL_GBE_REG_PCH_EXTENDED_SIZE		0x00f08U
#define INTEL_GBE_REG_PCH_PHY_CONTROL		0x00f10U
#define INTEL_GBE_REG_PCH_BUFFER_ECC		0x0100cU
#define INTEL_GBE_REG_PCH_BAND_GAP		0x03004U
#define INTEL_GBE_REG_PCH_HOST_TO_ME		0x05b50U
#define INTEL_GBE_REG_PCH_FIRMWARE_STATE	0x05b54U
#define INTEL_GBE_REG_PCH_SIDEBAND_CLOCK	0x05bb4U
#define INTEL_GBE_REG_PCH_REQUEST_FIX		0x05bbcU

/*
 * The bits of the device control register: the master disable that stops
 * new DMA requests, set link up, forced speed and duplex, the software
 * override and value of the PHY's power pin (LANPHYPC), the MAC reset,
 * receive and transmit pause, and the PHY reset; the 82574 also clears its
 * bit 29.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_CTRL_GIO_MASTER_DISABLE, E1000_CTRL_SLU,
 * E1000_CTRL_FRCSPD, E1000_CTRL_FRCDPX, E1000_CTRL_LANPHYPC_OVERRIDE,
 * E1000_CTRL_LANPHYPC_VALUE, E1000_CTRL_RST,
 * E1000_CTRL_RFCE, E1000_CTRL_TFCE, E1000_CTRL_PHY_RST) and 82571.c
 * (e1000_initialize_hw_bits_82571, the device control's bit 29).
 */
#define INTEL_GBE_CONTROL_MASTER_DISABLE	0x00000004U
#define INTEL_GBE_CONTROL_SET_LINK_UP		0x00000040U
#define INTEL_GBE_CONTROL_FORCE_SPEED		0x00000800U
#define INTEL_GBE_CONTROL_FORCE_DUPLEX		0x00001000U
#define INTEL_GBE_CONTROL_PHY_POWER_OVERRIDE	0x00010000U
#define INTEL_GBE_CONTROL_PHY_POWER_VALUE	0x00020000U
#define INTEL_GBE_CONTROL_RESET			0x04000000U
#define INTEL_GBE_CONTROL_RX_PAUSE		0x08000000U
#define INTEL_GBE_CONTROL_TX_PAUSE		0x10000000U
#define INTEL_GBE_CONTROL_82574_BIT_29		0x20000000U
#define INTEL_GBE_CONTROL_PHY_RESET		0x80000000U

/*
 * The bits of the device status register the driver acts on besides the
 * link: the PHY configuration finished after a reset, the PHY reset was
 * asserted, and the master still has DMA requests outstanding.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_STATUS_LAN_INIT_DONE, E1000_STATUS_PHYRA,
 * E1000_STATUS_GIO_MASTER_ENABLE).
 */
#define INTEL_GBE_STATUS_INIT_DONE		0x00000200U
#define INTEL_GBE_STATUS_PHY_RESET_ASSERTED	0x00000400U
#define INTEL_GBE_STATUS_MASTER_ENABLED		0x00080000U

/*
 * The bits of the extended control register: the PHY power cycle done, the
 * forced SMBus mode of the MAC-PHY interconnect, relaxed ordering off, the
 * PHY's low power at D3, the bits 22 and 23 the reference drivers fix, and
 * the driver-loaded flag that tells the firmware a driver owns the port.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_CTRL_EXT_LPCD, E1000_CTRL_EXT_FORCE_SMBUS, E1000_CTRL_EXT_RO_DIS,
 * E1000_CTRL_EXT_PHYPDEN, E1000_CTRL_EXT_DRV_LOAD), ich8lan.c
 * (e1000_initialize_hw_bits_ich8lan, bit 22) and 82571.c
 * (e1000_initialize_hw_bits_82571, bits 22 and 23).
 */
#define INTEL_GBE_EXTENDED_POWER_CYCLE_DONE	0x00000004U
#define INTEL_GBE_EXTENDED_FORCE_SMBUS		0x00000800U
#define INTEL_GBE_EXTENDED_NO_RELAXED_ORDER	0x00020000U
#define INTEL_GBE_EXTENDED_PHY_POWER_DOWN	0x00100000U
#define INTEL_GBE_EXTENDED_BIT_22		0x00400000U
#define INTEL_GBE_EXTENDED_BIT_23		0x00800000U
#define INTEL_GBE_EXTENDED_DRIVER_LOADED	0x10000000U

/*
 * The bits of the extended configuration control register: the PHY
 * ownership (the I219's software flag, the 82574's MDIO ownership, the same
 * bit) and the I219's gate that keeps the hardware from configuring the
 * PHY on its own.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_EXTCNF_CTRL_SWFLAG, E1000_EXTCNF_CTRL_MDIO_SW_OWNERSHIP,
 * E1000_EXTCNF_CTRL_GATE_PHY_CFG).
 */
#define INTEL_GBE_CONFIG_PHY_OWNED		0x00000020U
#define INTEL_GBE_CONFIG_GATE_PHY		0x00000080U

/*
 * The interrupt causes the driver unmasks: a transmit descriptor written
 * back (so the packets of sent frames go back to the stack without
 * waiting for a frame to arrive), receive descriptors below their
 * threshold, receiver overrun and receive timer; and the bit that tells
 * an interrupt this controller asserted.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_ICR_TXDW, E1000_ICR_RXDMT0, E1000_ICR_RXO, E1000_ICR_RXT0, and
 * E1000_ICR_INT_ASSERTED, the bit that says this controller raised its
 * pin; IMS_ENABLE_MASK, which unmasks TXDW with the receive causes).
 */
#define INTEL_GBE_INTERRUPT_TX_WRITTEN		0x00000001U
#define INTEL_GBE_INTERRUPT_RX_LOW		0x00000010U
#define INTEL_GBE_INTERRUPT_RX_OVERRUN		0x00000040U
#define INTEL_GBE_INTERRUPT_RX_TIMER		0x00000080U
#define INTEL_GBE_INTERRUPTS_RUNNING		(INTEL_GBE_INTERRUPT_TX_WRITTEN | INTEL_GBE_INTERRUPT_RX_LOW | \
						 INTEL_GBE_INTERRUPT_RX_OVERRUN | INTEL_GBE_INTERRUPT_RX_TIMER)
#define INTEL_GBE_INTERRUPTS_ALL		0xffffffffU
#define INTEL_GBE_INTERRUPT_ASSERTED		0x80000000U
#define INTEL_GBE_REGISTER_GONE			0xffffffffU

/*
 * The interrupt throttle interval in units of 256 ns: about 50 us, at most
 * some 20,000 interrupts a second.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000e_write_itr, the interval 1000000000 / (rate * 256), and the
 * default rate of 20000).
 */
#define INTEL_GBE_INTERRUPT_INTERVAL		195U

/*
 * The bits of the receive control register: enable, multicast promiscuous
 * (the stack keeps no list of groups), broadcast accept, and strip the
 * frame check sequence; the buffer size bits stay zero for 2048 bytes and
 * the descriptor type zero for one buffer a descriptor (no packet split).
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_RCTL_EN, E1000_RCTL_MPE, E1000_RCTL_BAM, E1000_RCTL_SECRC,
 * E1000_RCTL_SZ_2048).
 */
#define INTEL_GBE_RX_ENABLE			0x00000002U
#define INTEL_GBE_RX_ALL_MULTICAST		0x00000010U
#define INTEL_GBE_RX_BROADCAST			0x00008000U
#define INTEL_GBE_RX_STRIP_FCS			0x04000000U

/*
 * The transmit control register: enable, pad short frames, retransmit on
 * a late collision, the collision threshold of 15 at bit 4 and the
 * collision distance of 63 at bit 12; the multiple request bit the
 * arbitration looks at.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_TCTL_EN, E1000_TCTL_PSP, E1000_TCTL_RTLC, E1000_TCTL_MULR,
 * E1000_COLLISION_THRESHOLD, E1000_CT_SHIFT, E1000_COLLISION_DISTANCE,
 * E1000_COLD_SHIFT, E1000_TCTL_CT, E1000_TCTL_COLD).
 */
#define INTEL_GBE_TX_ENABLE			0x00000002U
#define INTEL_GBE_TX_PAD_SHORT			0x00000008U
#define INTEL_GBE_TX_LATE_RETRANSMIT		0x01000000U
#define INTEL_GBE_TX_MULTIPLE_REQUESTS		0x10000000U
#define INTEL_GBE_TX_COLLISIONS			((15U << 4) | (63U << 12))
#define INTEL_GBE_TX_COLLISION_FIELDS		0x003ffff0U

/*
 * The descriptor ring controls: the write-back threshold and its
 * granularity, the prefetch threshold of 31, the descriptor-count bit 22,
 * and the receive ring's thresholds the I219's flush sets.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_TXDCTL_WTHRESH, E1000_TXDCTL_PTHRESH,
 * E1000_TXDCTL_FULL_TX_DESC_WB, E1000_TXDCTL_MAX_TX_DESC_PREFETCH,
 * E1000_TXDCTL_COUNT_DESC), ich8lan.h (E1000_RXDCTL_THRESH_UNIT_DESC) and
 * netdev.c (e1000_flush_rx_ring, the value 0x1F | BIT(8)).
 */
#define INTEL_GBE_TX_RING_WRITE_BACK_MASK	0x003f0000U
#define INTEL_GBE_TX_RING_PREFETCH_MASK		0x0000003fU
#define INTEL_GBE_TX_RING_WRITE_BACK_ONE	0x01010000U
#define INTEL_GBE_TX_RING_PREFETCH_31		0x0100001fU
#define INTEL_GBE_TX_RING_COUNT_DESCRIPTORS	0x00400000U
#define INTEL_GBE_RX_RING_FLUSH_KEEP		0xffffc000U
#define INTEL_GBE_RX_RING_FLUSH_THRESHOLDS	0x0100011fU

/*
 * The transmit arbitration bits the reference drivers fix for each kind:
 * on the 82574, bits 30 to 27 cleared and bit 26 set in the first; on the
 * PCH, bits 23, 24, 26 and 27 in the first, bits 24, 26 and 30 in the
 * second and its bit 28 unless the multiple request bit is set, and the
 * first's outstanding request count (bits 29 and 28) brought from three
 * to two.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/82571.c
 * (e1000_initialize_hw_bits_82571), ich8lan.c
 * (e1000_initialize_hw_bits_ich8lan), ich8lan.h
 * (E1000_TARC0_CB_MULTIQ_3_REQ, E1000_TARC0_CB_MULTIQ_2_REQ) and netdev.c
 * (e1000_configure_tx, the SPT and KBL errata); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/if_em.c (em_initialize_transmit_unit, the same errata).
 */
#define INTEL_GBE_ARBITRATION_82574_CLEAR	0x78000000U
#define INTEL_GBE_ARBITRATION_82574_SET		0x04000000U
#define INTEL_GBE_ARBITRATION_PCH_0		0x0d800000U
#define INTEL_GBE_ARBITRATION_PCH_1		0x45000000U
#define INTEL_GBE_ARBITRATION_PCH_1_BIT_28	0x10000000U
#define INTEL_GBE_ARBITRATION_REQUESTS_MASK	0x30000000U
#define INTEL_GBE_ARBITRATION_REQUESTS_TWO	0x20000000U

/*
 * The receive checksum offload of the IPv4 header and of TCP and UDP and
 * the packet checksum the driver keeps on (so the descriptor carries it,
 * not an RSS hash), the NFS filtering the PCH turns off, the extended
 * receive descriptors, and the valid bit of a receive address.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_defines.h
 * (E1000_RXCSUM_IPOFL, E1000_RXCSUM_TUOFL, E1000_RXCSUM_PCSD,
 * E1000_RFCTL_NFSW_DIS, E1000_RFCTL_NFSR_DIS, E1000_RFCTL_EXTEN,
 * E1000_RAH_AV); Linux v7.2
 * drivers/net/ethernet/intel/e1000e/defines.h (the same values but the
 * IPv4 one).
 */
#define INTEL_GBE_RX_CHECKSUM_IPV4		0x00000100U
#define INTEL_GBE_RX_CHECKSUM_L4		0x00000200U
#define INTEL_GBE_RX_CHECKSUM_NO_PACKET_SUM	0x00002000U
#define INTEL_GBE_RX_FILTER_NO_NFS		0x000000c0U
#define INTEL_GBE_RX_FILTER_EXTENDED		0x00008000U
#define INTEL_GBE_ADDRESS_VALID			0x80000000U

/*
 * The 82574's fixed values: the configuration load done bit of the EEPROM
 * control, the PCI Express control's bits 22 and 27 (L1 without receive
 * L0s), the second PCI Express control's bit 0, and the 802.3x pause frame
 * address and type the MAC recognises.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_EECD_AUTO_RD), 82571.h (E1000_GCR_L1_ACT_WITHOUT_L0S_RX), 82571.c
 * (e1000_initialize_hw_bits_82571, the GCR bit 22 and GCR2 bit 0), mac.c
 * (e1000e_setup_link_generic, FLOW_CONTROL_ADDRESS_LOW 0x00C28001,
 * FLOW_CONTROL_ADDRESS_HIGH 0x00000100, FLOW_CONTROL_TYPE 0x8808).
 */
#define INTEL_GBE_EEPROM_LOAD_DONE		0x00000200U
#define INTEL_GBE_PCIE_BIT_22			0x00400000U
#define INTEL_GBE_PCIE_L1_WITHOUT_L0S		0x08000000U
#define INTEL_GBE_PCIE_2_BIT_0			0x00000001U
#define INTEL_GBE_PAUSE_ADDRESS_LOW		0x00c28001U
#define INTEL_GBE_PAUSE_ADDRESS_HIGH		0x00000100U
#define INTEL_GBE_PAUSE_TYPE			0x00008808U

/*
 * The PCH's fixed values: the configuration source bit that says the
 * driver must load the PHY's settings from the NVM, the PHY configuration
 * counter field and its 50 ms value, the beacon duration field and its
 * 8 us value, the K1-off bit, the side clock ungate and the SMBus release
 * on PERST# of the clock control, the sideband clock gating and request
 * disables, the request fix disable, the IOSF errata bit, the packet
 * buffer ECC enable, the band gap bits, and the six no-snoop bits of the
 * PCI Express control that must stay clear so the controller's DMA is
 * snooped.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.h
 * (E1000_FEXTNVM_SW_CONFIG_ICH8M, E1000_FEXTNVM3_PHY_CFG_COUNTER_MASK,
 * E1000_FEXTNVM3_PHY_CFG_COUNTER_50MSEC,
 * E1000_FEXTNVM4_BEACON_DURATION_MASK,
 * E1000_FEXTNVM4_BEACON_DURATION_8USEC, E1000_FEXTNVM6_K1_OFF_ENABLE,
 * E1000_FEXTNVM7_SIDE_CLK_UNGATE, E1000_FEXTNVM7_DISABLE_SMB_PERST,
 * E1000_FEXTNVM9_IOSFSB_CLKGATE_DIS, E1000_FEXTNVM9_IOSFSB_CLKREQ_DIS,
 * E1000_FEXTNVM11_DISABLE_MULR_FIX) and defines.h (E1000_RCTL_RDMTS_HEX,
 * which netdev.c e1000_configure_tx writes to IOSFPC,
 * E1000_PBECCSTS_ECC_ENABLE, E1000_KABGTXD_BGSQLBIAS, PCIE_NO_SNOOP_ALL;
 * mac.c e1000e_set_pcie_no_snoop and ich8lan.c e1000_init_hw_ich8lan,
 * which keep the snoop behaviour).
 */
#define INTEL_GBE_PCH_CONFIG_BY_DRIVER		0x08000000U
#define INTEL_GBE_PCH_COUNTER_MASK		0x0c000000U
#define INTEL_GBE_PCH_COUNTER_50_MS		0x08000000U
#define INTEL_GBE_PCH_BEACON_MASK		0x00000007U
#define INTEL_GBE_PCH_BEACON_8_US		0x00000007U
#define INTEL_GBE_PCH_K1_OFF			0x80000000U
#define INTEL_GBE_PCH_SIDE_CLOCK_UNGATE		0x00000004U
#define INTEL_GBE_PCH_KEEP_SMBUS_ON_PERST	0x00000020U
#define INTEL_GBE_PCH_SIDEBAND_NO_GATE		0x00001800U
#define INTEL_GBE_PCH_NO_REQUEST_FIX		0x00002000U
#define INTEL_GBE_PCH_IOSF_ERRATA		0x00010000U
#define INTEL_GBE_PCH_BUFFER_ECC_ENABLE		0x00010000U
#define INTEL_GBE_PCH_BAND_GAP_BIAS		0x00050000U
#define INTEL_GBE_PCIE_NO_SNOOP			0x0000003fU

/*
 * The firmware state register's bits: the PHY may be reset (the ME does
 * not hold it), the ME's ULP configuration is still running, and the ME's
 * firmware is valid; and the host-to-ME register's ULP indication and
 * enforce settings bits.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.h
 * (E1000_ICH_FWSM_RSPCIPHY, E1000_FWSM_ULP_CFG_DONE,
 * E1000_ICH_FWSM_FW_VALID, E1000_H2ME_ULP, E1000_H2ME_ENFORCE_SETTINGS).
 */
#define INTEL_GBE_FIRMWARE_PHY_RESET_ALLOWED	0x00000040U
#define INTEL_GBE_FIRMWARE_ULP_BUSY		0x00000400U
#define INTEL_GBE_FIRMWARE_VALID		0x00008000U
#define INTEL_GBE_ME_ULP			0x00000800U
#define INTEL_GBE_ME_ENFORCE			0x00001000U

/*
 * The PCI configuration word of the I219 that reports descriptor rings
 * left in a state that hangs the unit at reset, and its bit.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/e1000.h
 * (PCICFG_DESC_RING_STATUS, FLUSH_DESC_REQUIRED); FreeBSD
 * 15.0-RELEASE-p12 sys/dev/e1000/if_em.h (the same values).
 */
#define INTEL_GBE_PCI_RING_STATUS		0xe4U
#define INTEL_GBE_PCI_RING_FLUSH		0x0100U

/*
 * The PCI Express capability, its link control register and the ASPM
 * field the 82574 must not use.
 *
 * Values referenced: PCI Express Base Specification 4.0 section 7.5.3.7
 * (Link Control, the ASPM Control field); Linux v7.2
 * drivers/net/ethernet/intel/e1000e/82571.c (e1000_82574_info,
 * FLAG2_DISABLE_ASPM_L0S and FLAG2_DISABLE_ASPM_L1).
 */
#define INTEL_GBE_PCI_CAPABILITY_EXPRESS	0x10U
#define INTEL_GBE_PCI_EXPRESS_LINK_CONTROL	0x10U
#define INTEL_GBE_PCI_LINK_ASPM_MASK		0x0003U

/*
 * The standard MII registers and bits: control (autonegotiation enable and
 * restart), status (link), the identifier, the advertisement (10 and 100
 * Mbit/s half and full, both pause bits, the 802.3 selector), the partner's
 * ability, and the 1000BASE-T control's full and half duplex bits.
 *
 * Values referenced: IEEE 802.3 clause 22.2.4 (registers 0, 1, 2, 3, 4, 5
 * and 9, the control's power down and isolate bits 11 and 10) and clause
 * 28.2.1.2.
 */
#define INTEL_GBE_MII_CONTROL			0U
#define INTEL_GBE_MII_STATUS			1U
#define INTEL_GBE_MII_ID_HIGH			2U
#define INTEL_GBE_MII_ID_LOW			3U
#define INTEL_GBE_MII_ADVERTISE			4U
#define INTEL_GBE_MII_PARTNER			5U
#define INTEL_GBE_MII_1000_CONTROL		9U
#define INTEL_GBE_MII_AUTONEG_ENABLE		0x1000U
#define INTEL_GBE_MII_POWER_DOWN		0x0800U
#define INTEL_GBE_MII_ISOLATE			0x0400U
#define INTEL_GBE_MII_AUTONEG_RESTART		0x0200U
#define INTEL_GBE_MII_LINK			0x0004U
#define INTEL_GBE_MII_ADVERTISE_ALL		0x0de1U
#define INTEL_GBE_MII_1000_FULL			0x0200U
#define INTEL_GBE_MII_1000_BOTH			0x0300U
#define INTEL_GBE_MII_ABSENT			0xffffU

/*
 * The PCH's PHY registers the driver uses, by page and number: the port's
 * general configuration (host wake-up bit 4), the SMBus control (forced
 * SMBus bit 0), the power management control (K1 clock request bit 9 and
 * K1 enable bit 14), the PLL clock gate, the FIFO pointer gap, the ULP
 * configuration (start bit 0 and the bits the ULP exit clears), the copper
 * configuration (carrier sense on transmit bit 15 and downshift bits 11
 * and 10), the second PHY control (automatic MDI/MDI-X bit 10 of the field
 * in bits 10 and 9), the EMI address and data pair, the LPI control
 * (the 100 and 1000 Mbit/s LPI enables, bits 13 and 14), and the OEM bits
 * (low power link up bit 2, gigabit off bit 6, restart bit 10) with the
 * MAC's copy of the low power link up (bit 1) and gigabit disable (bit 6)
 * they are loaded from.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.h
 * (BM_PORT_GEN_CFG, CV_SMB_CTRL, CV_SMB_CTRL_FORCE_SMBUS, HV_PM_CTRL,
 * HV_PM_CTRL_K1_CLK_REQ, HV_PM_CTRL_K1_ENABLE, I217_PLL_CLOCK_GATE_REG,
 * I218_ULP_CONFIG1 and its bits START, IND, STICKY_ULP, INBAND_EXIT,
 * WOL_HOST, RESET_TO_SMBUS, EN_ULP_LANPHYPC, DIS_CLR_STICKY_ON_PERST,
 * DISABLE_SMB_PERST, I82579_EMI_ADDR, I82579_EMI_DATA), ich8lan.c
 * (e1000_check_for_copper_link_ich8lan, PHY_REG(776, 20)), phy.h
 * (BM_WUC_HOST_WU_BIT, I82577_CFG_REG, I82577_CFG_ASSERT_CRS_ON_TX,
 * I82577_CFG_ENABLE_DOWNSHIFT, I82577_PHY_CTRL_2,
 * I82577_PHY_CTRL2_MDIX_CFG_MASK, I82577_PHY_CTRL2_AUTO_MDI_MDIX);
 * FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_ich8lan.h (I82579_LPI_CTRL
 * and its enables, HV_OEM_BITS and its bits) and e1000_defines.h
 * (E1000_PHY_CTRL_D0A_LPLU, E1000_PHY_CTRL_GBE_DISABLE).
 */
#define INTEL_GBE_PHY_PORT_CONFIG		(769U * 32U + 17U)
#define INTEL_GBE_PHY_SMBUS_CONTROL		(769U * 32U + 23U)
#define INTEL_GBE_PHY_POWER_CONTROL		(770U * 32U + 17U)
#define INTEL_GBE_PHY_PLL_GATE			(772U * 32U + 28U)
#define INTEL_GBE_PHY_FIFO_GAP			(776U * 32U + 20U)
#define INTEL_GBE_PHY_ULP_CONFIG		(779U * 32U + 16U)
#define INTEL_GBE_PHY_LPI_CONTROL		(772U * 32U + 20U)
#define INTEL_GBE_PHY_OEM_BITS			(768U * 32U + 25U)
#define INTEL_GBE_PHY_LPI_ENABLES		0x6000U
#define INTEL_GBE_PHY_OEM_LPLU			0x0004U
#define INTEL_GBE_PHY_OEM_GIGABIT_OFF		0x0040U
#define INTEL_GBE_PHY_OEM_RESTART		0x0400U
#define INTEL_GBE_MAC_PHY_LPLU			0x00000002U
#define INTEL_GBE_MAC_PHY_GIGABIT_OFF		0x00000040U
#define INTEL_GBE_PHY_COPPER_CONFIG		22U
#define INTEL_GBE_PHY_CONTROL_2			18U
#define INTEL_GBE_PHY_EMI_ADDRESS		16U
#define INTEL_GBE_PHY_EMI_DATA			17U
#define INTEL_GBE_PHY_HOST_WAKE		0x0010U
#define INTEL_GBE_PHY_FORCE_SMBUS		0x0001U
#define INTEL_GBE_PHY_K1_CLOCK_REQUEST		0x0200U
#define INTEL_GBE_PHY_K1_ENABLE			0x4000U
#define INTEL_GBE_PHY_ULP_START			0x0001U
#define INTEL_GBE_PHY_ULP_EXIT_CLEAR		0x1d74U
#define INTEL_GBE_PHY_CARRIER_ON_TX		0x8000U
#define INTEL_GBE_PHY_DOWNSHIFT			0x0c00U
#define INTEL_GBE_PHY_MDIX_MASK			0x0600U
#define INTEL_GBE_PHY_MDIX_AUTO			0x0400U

/*
 * The EMI registers of the PCH's PHY the driver writes: the Energy
 * Efficient Ethernet advertisement (none is advertised) and the receive
 * configuration the link-up sets.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.h
 * (I217_EEE_ADVERTISEMENT, I217_RX_CONFIG) and ich8lan.c
 * (e1000_check_for_copper_link_ich8lan, the values 0 and 1).
 */
#define INTEL_GBE_EMI_EEE_ADVERTISE		0x8001U
#define INTEL_GBE_EMI_RX_CONFIG			0xb20cU

/*
 * The rings: descriptors per ring, the bytes of a descriptor and of a
 * receive or bounce buffer, and the alignments.  The ring lengths are
 * multiples of 128 bytes, as the controller requires, and powers of two,
 * as the ring counters wrap.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/e1000.h
 * (E1000_DEFAULT_TXD and E1000_DEFAULT_RXD of 256, E1000_MAX_TXD: a larger
 * ring here is the driver's choice, as in its other drivers).
 */
#define INTEL_GBE_TX_COUNT			512U
#define INTEL_GBE_RX_COUNT			512U
#define INTEL_GBE_DESCRIPTOR_BYTES		16U
#define INTEL_GBE_BUFFER_BYTES			2048U
#define INTEL_GBE_RING_ALIGNMENT		4096U
#define INTEL_GBE_BUFFER_ALIGNMENT		64U
#define INTEL_GBE_DMA_BITS			64U

/*
 * The boot parameter that has the 82574's interface advertise TCP
 * segmentation offload (a frame of several descriptors, cut by the
 * controller).  It is off without it: other systems' drivers keep it off
 * or disagree on whether the offload of these controllers is sound, so it
 * is turned on only where it works on the machine's own controller.
 */
#define INTEL_GBE_TSO_TOKEN			"intel-gbe.tso=on"

/*
 * The most bytes of a frame, Ethernet header included, the interface
 * accepts as one TSO packet.
 *
 * Values referenced: Linux v7.2 include/linux/netdevice.h
 * (TSO_LEGACY_MAX_SIZE of 65536, which the e1000e driver leaves unchanged).
 */
#define INTEL_GBE_TSO_MAX_BYTES			65536U

/* A TSO frame leaves room on the ring for others, and fits the stack's fragment list. */
_Static_assert(INTEL_GBE_TSO_DESCRIPTORS_MAX < INTEL_GBE_TX_COUNT / 2U,
	       "a TSO frame fits half the transmit ring");
_Static_assert(INTEL_GBE_TSO_MAX_SEGMENTS <= PACKET_BUF_FRAGS_MAX,
	       "the TSO fragments fit the packet's fragment list");

/*
 * The bounded waits, as the longest time and the pause between two looks
 * (the pauses sleep at least one tick, so every wait is bounded by its
 * time, not by a count of looks): the master's DMA requests, the 82574's
 * configuration load and the settle after it, the reset of the MAC, the
 * I219's software flag before and after it is set, the 82574's MDIO
 * ownership (a count of tries), an MDI access, the PHY configuration
 * after a reset, the ME's ULP exit and the time past which it is slow, the
 * ME's hold on the PHY reset, the PHY power cycle, and the pauses the PHY
 * needs.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (MASTER_DISABLE_TIMEOUT 800, AUTO_READ_DONE_TIMEOUT 10, PHY_CFG_TIMEOUT
 * 100), ich8lan.h (SW_FLAG_TIMEOUT 1000, E1000_ICH8_LAN_INIT_TIMEOUT
 * 1500), 82571.c (MDIO_OWNERSHIP_TIMEOUT 10, the 2 ms pause, the 25 ms
 * after the load), ich8lan.c (e1000_reset_hw_ich8lan, msleep(20);
 * e1000_disable_ulp_lpt_lp, 250 polls of 10 ms and the 50 ms pauses;
 * e1000_check_reset_block_ich8lan, 30 polls of 10 ms;
 * e1000_toggle_lanphypc_pch_lpt, 20 polls of 5 ms and 30 ms;
 * e1000_post_phy_reset_ich8lan, 10 ms), phy.c (e1000e_phy_hw_reset_generic,
 * the 100 us reset and the 150 us after it; e1000e_read_phy_reg_mdic, about
 * 96 ms of polls), netdev.c (e1000_flush_tx_ring 200 us,
 * e1000_flush_rx_ring 100 us, the 10 ms after the receiver and transmitter
 * are stopped).
 */
#define INTEL_GBE_MASTER_WAIT_MS		80U
#define INTEL_GBE_MASTER_POLL_US		100U
#define INTEL_GBE_LOAD_WAIT_MS			10U
#define INTEL_GBE_LOAD_POLL_US			1000U
#define INTEL_GBE_LOAD_SETTLE_US		25000U
#define INTEL_GBE_STOP_SETTLE_US		10000U
#define INTEL_GBE_RESET_SETTLE_US		20000U
#define INTEL_GBE_FLAG_FREE_WAIT_MS		100U
#define INTEL_GBE_FLAG_TAKE_WAIT_MS		1000U
#define INTEL_GBE_FLAG_POLL_US			1000U
#define INTEL_GBE_OWNERSHIP_POLLS		10U
#define INTEL_GBE_OWNERSHIP_POLL_US		2000U
#define INTEL_GBE_MDI_WAIT_MS			100U
#define INTEL_GBE_MDI_POLL_US			20U
#define INTEL_GBE_INIT_WAIT_MS			150U
#define INTEL_GBE_INIT_POLL_US			100U
#define INTEL_GBE_ULP_WAIT_MS			2500U
#define INTEL_GBE_ULP_SLOW_MS			1000U
#define INTEL_GBE_ULP_POLL_US			10000U
#define INTEL_GBE_HOLD_WAIT_MS			300U
#define INTEL_GBE_HOLD_POLL_US			10000U
#define INTEL_GBE_POWER_CYCLE_WAIT_MS		100U
#define INTEL_GBE_POWER_CYCLE_POLL_US		5000U
#define INTEL_GBE_POWER_CYCLE_SETTLE_US		30000U
#define INTEL_GBE_POWER_PIN_US			20U
#define INTEL_GBE_SMBUS_SETTLE_US		50000U
#define INTEL_GBE_PHY_RESET_US			100U
#define INTEL_GBE_PHY_RESET_SETTLE_US		150U
#define INTEL_GBE_PHY_QUIESCE_US		10000U
#define INTEL_GBE_PHY_CONFIG_US			10000U
#define INTEL_GBE_FLUSH_TX_US			200U
#define INTEL_GBE_FLUSH_RX_US			100U
#define INTEL_GBE_FLUSH_TX_BYTES		512U

/*
 * How the link thread paces itself, as in the driver's other Ethernet
 * drivers: it reads the PHY every link interval and wakes the network
 * worker every poll interval; a transmit ring whose oldest frame stays with
 * the controller for that many link intervals counts as stopped, and the
 * controller is restarted up to that many times in a row.
 */
#define INTEL_GBE_LINK_MS			500U
#define INTEL_GBE_POLL_MS			20U
#define INTEL_GBE_STALL_CHECKS			4U
#define INTEL_GBE_STALL_RESTARTS		3U

/*
 * How often the removal of the interrupt handler is retried when the
 * interrupt dispatcher still holds it, and the pause between two tries.
 */
#define INTEL_GBE_IRQ_RELEASE_TRIES		10U
#define INTEL_GBE_IRQ_RELEASE_US		1000U

/* How many controllers the driver serves. */
#define INTEL_GBE_MAX_DEVICES			4U

/* Marks a parameter that an interface passes but the callee does not need. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * One attached controller.
 *
 * The lock serializes the ring state and the registers the hot path
 * writes (the interrupt mask, the cause, the ring tails); the interrupt
 * takes it too.  The transition mutex orders every change of the
 * interface's state (open, close, a restart after a stalled ring, suspend,
 * resume) and the link thread's look at the link; every PHY access, every
 * write of the device control register and every reset run under it.  It
 * is taken before the lock and never while holding it.  An attached
 * controller is kept for the life of the system.
 */
struct intel_gbe_device {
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
	 * cannot reach in place.  rings_given says the controller has been
	 * handed these rings since attach, so that the I219's flush before a
	 * reset works on rings the driver owns.
	 */
	struct drv_dma_device *dma;
	struct drv_dma_buffer descriptors;
	struct drv_dma_buffer tx_buffers;
	struct drv_dma_buffer rx_buffers;
	struct intel_gbe_descriptor *tx_ring;
	struct intel_gbe_descriptor *rx_ring;
	uint64_t tx_ring_address;
	uint64_t rx_ring_address;
	unsigned rings_given;
	/*
	 * By the slot a frame starts at, the slot of its last descriptor (the
	 * one whose status the controller writes back); by the last slot, the
	 * packet the descriptor points at in place (NULL for a bounce copy).
	 * The finished packets are linked by next for freeing once the lock is
	 * released.  Guarded by the lock.
	 */
	uint16_t tx_last[INTEL_GBE_TX_COUNT];
	struct packet_buf *tx_packets[INTEL_GBE_TX_COUNT];
	struct packet_buf *tx_done;
	/*
	 * The positions in the rings, counting descriptors without wrapping;
	 * the slot is the count modulo the ring's size.  Guarded by the lock.
	 */
	unsigned tx_producer;
	unsigned tx_consumer;
	unsigned rx_consumer;
	/*
	 * The most bytes one data descriptor of a TSO frame may carry, from
	 * the transmit packet buffer the controller holds after its reset; 0
	 * until the interface is opened and always 0 on the I219, which does
	 * not offer TSO.  Read after the reset, whereas the Linux driver reads
	 * it after writing the allocation and before resetting; the value read
	 * after the reset is the allocation in force, which is the safe side
	 * if a reset restored another.  Written with the open flag, guarded by
	 * the lock.
	 */
	uint32_t tx_fifo_limit;
	/*
	 * Whether the interface is open and whether it has a carrier (guarded
	 * by the lock; the carrier is changed under the transition mutex too),
	 * and the link's speed and duplex last announced (guarded by the
	 * transition mutex, which the link thread holds while it looks).
	 */
	unsigned opened;
	unsigned carrier;
	uint32_t link_mbps;
	unsigned link_full_duplex;
	/*
	 * Set while the MAC is being reset, when a read of its registers can
	 * hang it, so the interrupt handler leaves the registers alone.
	 * Guarded by the lock.
	 */
	unsigned resetting;
	/*
	 * The link thread, and what it has seen of a stalled transmit ring:
	 * the consumer position of the last look, the looks in a row that
	 * found the oldest frame still with the controller, and the restarts
	 * since the ring last moved.  Guarded by the lock.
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
	/* The PHY's identifier read when the I219's PHY was made reachable, 0 when not read. */
	uint32_t phy_id;
	volatile uint8_t *registers;
	const struct intel_gbe_chip *chip;
	struct net_device *net;
	char name[NET_DEVICE_NAME_MAX];
	uint8_t mac[6];
};

/*
 * The controllers the driver knows, by PCI device number: the kind, the
 * name, the receive packet buffer in kilobytes, the PHY's address and the
 * words of the multicast table.
 *
 * The table is constant.  A controller keeps the pointer to its entry for
 * the life of the system.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/82571.c
 * (e1000_82574_info.pba 32; e1000_init_phy_params_82571, the PHY address
 * 1; e1000_init_mac_params_82571, mta_reg_count 128) and ich8lan.c
 * (e1000_pch_spt_info.pba 26; e1000_get_phy_addr_for_hv_page in phy.c, the
 * address 2; e1000_init_mac_params_ich8lan, mta_reg_count 32).
 */
static const struct intel_gbe_chip intel_gbe_chips[] = {
	{ INTEL_GBE_PCI_DEVICE_82574L, INTEL_GBE_KIND_82574, "82574L", 32U, 1U, 128U },
	{ INTEL_GBE_PCI_DEVICE_I219_LM, INTEL_GBE_KIND_PCH, "I219-LM", 26U, 2U, 32U },
};

/*
 * The PCI identities the driver binds, whatever the subsystem.  The table
 * is constant and the bus reads it for as long as the driver is
 * registered.
 */
static const struct drv_pci_id intel_gbe_pci_ids[] = {
	{
		.vendor = INTEL_GBE_PCI_VENDOR_INTEL,
		.device = INTEL_GBE_PCI_DEVICE_82574L,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
	},
	{
		.vendor = INTEL_GBE_PCI_VENDOR_INTEL,
		.device = INTEL_GBE_PCI_DEVICE_I219_LM,
		.subvendor = DRV_PCI_ANY_ID,
		.subdevice = DRV_PCI_ANY_ID,
	},
};

static int intel_gbe_attach(struct drv_pci_device *pci, const struct drv_pci_id *id);
static int intel_gbe_suspend(struct drv_pci_device *pci);
static int intel_gbe_resume(struct drv_pci_device *pci);

/*
 * The PCI driver record.
 *
 * It is handed to the bus once at startup and stays registered for the
 * life of the system.
 */
static struct drv_pci_driver intel_gbe_pci_driver = {
	.name = "intel-gbe",
	.ids = intel_gbe_pci_ids,
	.id_count = sizeof(intel_gbe_pci_ids) / sizeof(intel_gbe_pci_ids[0]),
	.attach = intel_gbe_attach,
	.suspend = intel_gbe_suspend,
	.resume = intel_gbe_resume,
};

/*
 * The attached controllers.
 *
 * A slot whose pci is NULL is free.  Slots are taken by attach on the boot
 * thread and never given back once the interface is published.
 */
static struct intel_gbe_device intel_gbe_devices[INTEL_GBE_MAX_DEVICES];

static int intel_gbe_open(struct net_device *net);
static void intel_gbe_close(struct net_device *net);
static int intel_gbe_transmit(struct net_device *net, struct packet_buf *packet);
static unsigned intel_gbe_poll(struct net_device *net, unsigned budget);

/*
 * The network callbacks of the interface.
 *
 * Every interface this driver publishes points at this table, which is
 * constant and lives as long as the driver.  The entries after the poll
 * callback are the callbacks the driver does not provide.
 */
static const struct net_device_ops intel_gbe_operations = {
	intel_gbe_open,
	intel_gbe_close,
	intel_gbe_transmit,
	intel_gbe_poll,
	NULL,
	NULL,
	NULL
};

static uint32_t read32(const struct intel_gbe_device *device, uint32_t offset);
static void write32(struct intel_gbe_device *device, uint32_t offset, uint32_t value);
static void set32(struct intel_gbe_device *device, uint32_t offset, uint32_t bits);
static void clear32(struct intel_gbe_device *device, uint32_t offset, uint32_t bits);
static void flush_writes(struct intel_gbe_device *device);
static void pause_us(unsigned microseconds);
static int wait_register(struct intel_gbe_device *device, uint32_t offset, uint32_t mask, uint32_t value, unsigned wait_ms, unsigned poll_us);
static struct intel_gbe_device *take_slot(void);
static void release_unpublished(struct intel_gbe_device *device);
static int release_interrupt(struct intel_gbe_device *device);
static int map_registers(struct intel_gbe_device *device);
static int identify_chip(struct intel_gbe_device *device);
static void disable_link_power_management(struct intel_gbe_device *device);
static void mask_interrupts(struct intel_gbe_device *device);
static void stop_bus_requests(struct intel_gbe_device *device);
static int reset_controller(struct intel_gbe_device *device);
static int reset_82574(struct intel_gbe_device *device);
static int reset_pch(struct intel_gbe_device *device);
static int read_station_address(struct intel_gbe_device *device);
static int allocate_rings(struct intel_gbe_device *device);
static int setup_interrupt(struct intel_gbe_device *device);
static int intel_gbe_interrupt(void *argument);
static int publish_interface(struct intel_gbe_device *device);
static int take_phy(struct intel_gbe_device *device);
static void give_phy(struct intel_gbe_device *device);
static int mdi_access(struct intel_gbe_device *device, int write, unsigned phy, unsigned reg, uint16_t *value);
static int phy_read(struct intel_gbe_device *device, uint32_t name, uint16_t *value);
static int phy_write(struct intel_gbe_device *device, uint32_t name, uint16_t value);
static int phy_modify(struct intel_gbe_device *device, uint32_t name, uint16_t clear, uint16_t set);
static int emi_write(struct intel_gbe_device *device, uint16_t address, uint16_t value);
static int pch_reset_blocked(struct intel_gbe_device *device);
static int pch_prepare_phy(struct intel_gbe_device *device);
static int pch_leave_ulp(struct intel_gbe_device *device);
static int pch_phy_reachable(struct intel_gbe_device *device);
static void pch_cycle_phy_power(struct intel_gbe_device *device);
static int pch_reset_phy(struct intel_gbe_device *device);
static void pch_wait_configured(struct intel_gbe_device *device);
static int pch_after_phy_reset(struct intel_gbe_device *device);
static void pch_flush_rings(struct intel_gbe_device *device);
static void report_firmware_state(struct intel_gbe_device *device);
static int start_interface(struct intel_gbe_device *device);
static int stop_interface(struct intel_gbe_device *device);
static void free_held_packets(struct intel_gbe_device *device);
static void set_fixed_bits(struct intel_gbe_device *device);
static void set_fixed_bits_82574(struct intel_gbe_device *device);
static void set_fixed_bits_pch(struct intel_gbe_device *device);
static void set_addresses(struct intel_gbe_device *device);
static int set_up_link(struct intel_gbe_device *device);
static void prepare_rings(struct intel_gbe_device *device);
static void arm_rx_slot(struct intel_gbe_device *device, unsigned slot);
static void configure_rings(struct intel_gbe_device *device);
static unsigned reclaim_tx(struct intel_gbe_device *device);
static unsigned receive_frames(struct net_device *net, unsigned budget);
static void report_tx_errors(struct net_device *net, unsigned errors);
static struct packet_buf *take_tx_done_locked(struct intel_gbe_device *device);
static int transmit_large(struct intel_gbe_device *device, struct net_device *net, struct packet_buf *packet);
static int frag_bus_address(struct intel_gbe_device *device, const struct packet_buf_frag *frag, uint64_t *address);
static int tso_wanted(void);
static void free_tx_done(struct net_device *net, struct packet_buf *list);
static void start_link_thread(struct intel_gbe_device *device);
static void link_worker(void *argument);
static void check_link(struct intel_gbe_device *device);
static int read_link(struct intel_gbe_device *device, int *link, uint16_t *partner);
static void tune_pch_link(struct intel_gbe_device *device, uint32_t mbps, int full_duplex);
static int check_transmit_stall(struct intel_gbe_device *device);
static void restart_interface(struct intel_gbe_device *device, const char *reason);
static int transmit_held_without_link(struct intel_gbe_device *device);

/*
 * Registers the driver for the Intel gigabit Ethernet controllers.
 */
int
drv_pci_intel_gbe_driver_register(
	void)
{
	int error;

	/* Offers the controllers' PCI identities to the bus. */
	error = drv_pci_driver_register(&intel_gbe_pci_driver);
	if (error != 0)
		return error;

	/* Succeeded: the bus binds the controllers it finds. */
	return 0;
}

/*
 * Makes a controller's PHY reachable, resets the controller and publishes
 * it.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_probe); FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/if_em.c
 * (em_if_attach_pre, em_if_attach_post).
 */
static int
intel_gbe_attach(
	struct drv_pci_device *pci,
	const struct drv_pci_id *id)
{
	struct intel_gbe_device *device;
	const char *interrupt_kind;
	int release_error;
	int error;

	UNUSED_PARAMETER(id);

	/* Takes a free slot for the controller. */
	device = take_slot();
	if (device == NULL)
		return ENOSPC;

	/* Claims the slot for the PCI function and sets up the two locks that guard the controller. */
	device->pci = pci;
	spin_init(&device->lock, LOCK_RANK_DEVICE, "intel-gbe");
	error = mutex_init(&device->transition, LOCK_RANK_DEVICE, "intel-gbe state");
	if (error != 0) {
		kern_logf("intel-gbe: lock unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Learns which kind of controller this is. */
	error = identify_chip(device);
	if (error != 0) {
		release_unpublished(device);
		return error;
	}

	/* Maps the registers and turns on memory decoding; the controller stays off the bus. */
	error = map_registers(device);
	if (error != 0) {
		kern_logf("intel-gbe: registers unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Keeps the 82574's link out of the power states it mishandles. */
	disable_link_power_management(device);

	/* Masks the controller's interrupts before anything can raise one. */
	mask_interrupts(device);

	/* Keeps the controller from reaching memory until the interface opens. */
	error = drv_pci_device_set_bus_master(device->pci, false);
	if (error != 0) {
		kern_logf("intel-gbe: bus mastering unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Brings the I219's PHY out of its low power state and onto PCI Express. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH) {
		report_firmware_state(device);
		error = pch_prepare_phy(device);
		if (error != 0) {
			kern_logf("intel-gbe: %s PHY unreachable (%d)\n", device->chip->name, error);
			release_unpublished(device);
			return error;
		}
	}

	/* Resets the controller with its PHY, which loads the station address. */
	error = reset_controller(device);
	if (error != 0) {
		kern_logf("intel-gbe: %s did not leave reset (%d)\n", device->chip->name, error);
		release_unpublished(device);
		return error;
	}

	/* Takes the address the reset loaded from the NVM. */
	error = read_station_address(device);
	if (error != 0) {
		kern_logf("intel-gbe: %s has no valid station address\n", device->chip->name);
		release_unpublished(device);
		return error;
	}

	/* Allocates the rings, which the controller sees only once the interface opens. */
	error = allocate_rings(device);
	if (error != 0) {
		kern_logf("intel-gbe: %s rings unavailable (%d)\n", device->chip->name, error);
		release_unpublished(device);
		return error;
	}

	/* Connects the controller's interrupt. */
	error = setup_interrupt(device);
	if (error != 0) {
		kern_logf("intel-gbe: interrupt unavailable (%d)\n", error);
		release_unpublished(device);
		return error;
	}

	/* Publishes the interface. */
	error = publish_interface(device);
	if (error != 0) {
		kern_logf("intel-gbe: interface unavailable (%d)\n", error);

		/* Gives the interrupt back; a handler still in flight keeps the whole controller. */
		release_error = release_interrupt(device);
		if (release_error != 0) {
			kern_logf("intel-gbe: interrupt handler busy (%d)\n", release_error);
			return error;
		}

		/* Gives back everything else the attach took. */
		release_unpublished(device);
		return error;
	}

	/* Names how the controller's interrupt arrives. */
	interrupt_kind = "MSI";
	if (device->irq.type == DRV_PCI_IRQ_INTX)
		interrupt_kind = "INTx";

	/* Tells which part was found, under which address, and how its interrupt arrives. */
	kern_logf("intel-gbe: %s: %s, address %02x:%02x:%02x:%02x:%02x:%02x, PHY 0x%08x, %s\n",
		  device->name,
		  device->chip->name,
		  device->mac[0],
		  device->mac[1],
		  device->mac[2],
		  device->mac[3],
		  device->mac[4],
		  device->mac[5],
		  (unsigned)device->phy_id,
		  interrupt_kind);

	/* Keeps the controller with its PCI device. */
	(void)drv_pci_device_set_driver_data(pci, device);

	/* Starts the thread that follows the link. */
	start_link_thread(device);

	/* Succeeded: the controller is published. */
	return 0;
}

/* Reads one register. */
static uint32_t
read32(
	const struct intel_gbe_device *device,
	uint32_t offset)
{
	uint32_t value;

	/* Reads it with device ordering. */
	value = kern_mmio_read32(device->registers + offset);

	/* Reports the register's contents. */
	return value;
}

/* Writes one register. */
static void
write32(
	struct intel_gbe_device *device,
	uint32_t offset,
	uint32_t value)
{
	/* Writes it after every earlier store. */
	kern_mmio_write32(device->registers + offset, value);
}

/* Sets bits of one register. */
static void
set32(
	struct intel_gbe_device *device,
	uint32_t offset,
	uint32_t bits)
{
	uint32_t value;

	/* Writes the register back with the bits. */
	value = read32(device, offset);
	write32(device, offset, value | bits);
}

/* Clears bits of one register. */
static void
clear32(
	struct intel_gbe_device *device,
	uint32_t offset,
	uint32_t bits)
{
	uint32_t value;

	/* Writes the register back without the bits. */
	value = read32(device, offset);
	write32(device, offset, value & ~bits);
}

/* Makes the posted register writes reach the controller by reading one back. */
static void
flush_writes(
	struct intel_gbe_device *device)
{
	/* A read of the status completes only after the writes before it. */
	(void)read32(device, INTEL_GBE_REG_STATUS);
}

/* Waits at least the given time, giving the CPU away. */
static void
pause_us(
	unsigned microseconds)
{
	/* Sleeps on the monotonic counter; the wake comes at tick granularity. */
	kern_usleep_range(microseconds, microseconds);
}

/*
 * Waits until the bits of a register under the mask read as the value,
 * looking once before each pause, for at most the given time.
 *
 * Reports 0, or ETIMEDOUT when the bits never got there.
 */
static int
wait_register(
	struct intel_gbe_device *device,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned wait_ms,
	unsigned poll_us)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t contents;

	/* Looks until the bits are there or the time is up. */
	deadline = clock_ticks() + kern_ms_to_ticks(wait_ms) + 1U;
	for (;;) {
		/* The bits are there. */
		contents = read32(device, offset);
		if ((contents & mask) == value)
			return 0;

		/* Gives up once the time has passed. */
		now = clock_ticks();
		if (now > deadline)
			return ETIMEDOUT;

		/* Gives the hardware time. */
		pause_us(poll_us);
	}
}

/* Finds a controller slot no attached controller holds. */
static struct intel_gbe_device *
take_slot(
	void)
{
	struct intel_gbe_device *free_slot;
	unsigned index;

	/* Looks for a slot no controller holds. */
	free_slot = NULL;
	for (index = 0; index < INTEL_GBE_MAX_DEVICES; index++) {
		/* A slot without a PCI device is free. */
		if (intel_gbe_devices[index].pci == NULL) {
			free_slot = &intel_gbe_devices[index];
			break;
		}
	}

	/* Reports the free slot, or none when every slot is taken. */
	return free_slot;
}

/* Gives back what a failed attach took, in the reverse order, and frees the slot. */
static void
release_unpublished(
	struct intel_gbe_device *device)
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
	device->chip = NULL;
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
	struct intel_gbe_device *device)
{
	unsigned attempt;
	int error;

	/* Nothing to give back when the interrupt was never connected. */
	if (!device->irq_established && !device->irq_allocated)
		return 0;

	/* Takes the handler off, retrying while the dispatcher still holds it. */
	error = 0;
	if (device->irq_established) {
		for (attempt = 0; attempt < INTEL_GBE_IRQ_RELEASE_TRIES; attempt++) {
			error = drv_pci_device_disestablish_irq_checked(device->pci, device->irq_cookie);
			if (error == 0)
				break;

			/* Gives the dispatcher time to finish with the handler. */
			pause_us(INTEL_GBE_IRQ_RELEASE_US);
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
 */
static int
map_registers(
	struct intel_gbe_device *device)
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
		if (bar.size < INTEL_GBE_REGISTER_BAR_MINIMUM)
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
	if (device->mapping.address == NULL || device->mapping.size < INTEL_GBE_REGISTER_BAR_MINIMUM)
		return EIO;
	device->registers = device->mapping.address;

	/* Turns on memory decoding. */
	error = drv_pci_device_enable_memory(device->pci);
	if (error != 0)
		return error;

	/* Succeeded: the registers are reachable. */
	return 0;
}

/* Finds the controller's kind in the table by its PCI device number. */
static int
identify_chip(
	struct intel_gbe_device *device)
{
	const struct intel_gbe_chip *chip;
	uint16_t product;

	/* Looks the device number up. */
	product = drv_pci_device_product(device->pci);
	chip = intel_gbe_chip_lookup(intel_gbe_chips,
				     sizeof(intel_gbe_chips) / sizeof(intel_gbe_chips[0]),
				     product);

	/* A device the table does not have has no known steps. */
	if (chip == NULL)
		return ENODEV;
	device->chip = chip;

	/* Succeeded: the kind's steps are known. */
	return 0;
}

/*
 * Turns ASPM off on the 82574's link, whose L0s and L1 the reference
 * drivers keep off.  The I219 sits in the chipset and is left alone.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_probe, e1000e_disable_aspm with FLAG2_DISABLE_ASPM_L0S and
 * FLAG2_DISABLE_ASPM_L1).
 */
static void
disable_link_power_management(
	struct intel_gbe_device *device)
{
	unsigned capability;
	uint16_t control;
	int error;

	/* Only the 82574 needs it. */
	if (device->chip->kind != INTEL_GBE_KIND_82574)
		return;

	/* Finds the PCI Express capability; a device without one has no link to set. */
	error = drv_pci_device_find_capability(device->pci, INTEL_GBE_PCI_CAPABILITY_EXPRESS, &capability);
	if (error != 0)
		return;

	/* Reads the link control register. */
	error = drv_pci_device_config_read16(device->pci,
					     capability + INTEL_GBE_PCI_EXPRESS_LINK_CONTROL,
					     &control);
	if (error != 0)
		return;

	/* Writes it back without ASPM. */
	control &= (uint16_t)~INTEL_GBE_PCI_LINK_ASPM_MASK;
	(void)drv_pci_device_config_write16(device->pci,
					    capability + INTEL_GBE_PCI_EXPRESS_LINK_CONTROL,
					    control);
}

/* Masks every interrupt source and acknowledges what is pending. */
static void
mask_interrupts(
	struct intel_gbe_device *device)
{
	/* Masks every cause, then reads the causes, which clears them. */
	write32(device, INTEL_GBE_REG_INTERRUPT_MASK_CLEAR, INTEL_GBE_INTERRUPTS_ALL);
	(void)read32(device, INTEL_GBE_REG_INTERRUPT_CAUSE);
}

/*
 * Stops the controller from starting DMA requests and waits for the ones
 * outstanding, so that a reset does not leave the PCI Express link with a
 * transaction cut in half.  A controller that keeps requesting is reported
 * and the reset goes on.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/mac.c
 * (e1000e_disable_pcie_master); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_mac.c (e1000_disable_pcie_master_generic).
 */
static void
stop_bus_requests(
	struct intel_gbe_device *device)
{
	int error;

	/* Asks the controller to start no new request. */
	set32(device, INTEL_GBE_REG_CONTROL, INTEL_GBE_CONTROL_MASTER_DISABLE);

	/* Waits until the status says no request is outstanding. */
	error = wait_register(device,
			      INTEL_GBE_REG_STATUS,
			      INTEL_GBE_STATUS_MASTER_ENABLED,
			      0U,
			      INTEL_GBE_MASTER_WAIT_MS,
			      INTEL_GBE_MASTER_POLL_US);
	if (error == 0)
		return;

	/* The reset goes on regardless. */
	kern_logf("intel-gbe: %s DMA requests still pending at reset\n", device->chip->name);
}

/*
 * Resets the controller: the interrupts masked, the receiver and the
 * transmitter stopped, the packet buffer split set, and the MAC reset (with
 * the PHY on the I219 unless the ME holds it).  The caller holds the
 * transition mutex, or is the attach.  The interrupts stay masked.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000e_reset, the packet buffer write before the reset), 82571.c
 * (e1000_reset_hw_82571) and ich8lan.c (e1000_reset_hw_ich8lan).
 */
static int
reset_controller(
	struct intel_gbe_device *device)
{
	unsigned long irq;
	int error;

	/* The I219 resets with its multiple request fix off. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH)
		set32(device, INTEL_GBE_REG_PCH_REQUEST_FIX, INTEL_GBE_PCH_NO_REQUEST_FIX);

	/* Lets the DMA requests in flight finish, then masks the interrupts. */
	stop_bus_requests(device);
	write32(device, INTEL_GBE_REG_INTERRUPT_MASK_CLEAR, INTEL_GBE_INTERRUPTS_ALL);

	/* Stops the receiver and the transmitter. */
	write32(device, INTEL_GBE_REG_RX_CONTROL, 0U);
	if (device->chip->kind == INTEL_GBE_KIND_PCH) {
		write32(device, INTEL_GBE_REG_TX_CONTROL, INTEL_GBE_TX_PAD_SHORT);
	} else {
		clear32(device, INTEL_GBE_REG_TX_CONTROL, INTEL_GBE_TX_ENABLE);
	}

	/* Gives the transfers in flight time to end. */
	flush_writes(device);
	pause_us(INTEL_GBE_STOP_SETTLE_US);

	/* Splits the packet buffer between the receiver and the transmitter. */
	write32(device, INTEL_GBE_REG_PACKET_BUFFER, device->chip->buffer_kb);

	/* Keeps the interrupt handler off the registers while the MAC resets. */
	irq = spin_lock_irqsave(&device->lock);

	device->resetting = 1U;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Resets the MAC the way the kind needs. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH) {
		error = reset_pch(device);
	} else {
		error = reset_82574(device);
	}

	/* Lets the interrupt handler read the registers again. */
	irq = spin_lock_irqsave(&device->lock);

	device->resetting = 0U;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Reports a reset that did not finish. */
	if (error != 0)
		return error;

	/* Masks the interrupts the reset may have changed and clears what it raised. */
	mask_interrupts(device);

	/* Sets the I219's band gap bias, which the reset cleared. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH)
		set32(device, INTEL_GBE_REG_PCH_BAND_GAP, INTEL_GBE_PCH_BAND_GAP_BIAS);

	/* Succeeded: the controller is reset and quiet. */
	return 0;
}

/*
 * Resets the 82574's MAC while holding the MDIO, then waits for the
 * configuration the controller loads from its NVM, which also sets up the
 * PHY.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/82571.c
 * (e1000_reset_hw_82571, the 82574 branch), mac.c
 * (e1000e_get_auto_rd_done); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_82571.c (e1000_reset_hw_82571).
 */
static int
reset_82574(
	struct intel_gbe_device *device)
{
	uint32_t control;
	int ownership_error;
	int error;

	/* Holds the MDIO so that no PHY access is cut by the reset; the reset goes on without it. */
	ownership_error = take_phy(device);

	/* Resets the MAC. */
	control = read32(device, INTEL_GBE_REG_CONTROL);
	write32(device, INTEL_GBE_REG_CONTROL, control | INTEL_GBE_CONTROL_RESET);

	/* Gives the MDIO back if it was taken. */
	if (ownership_error == 0)
		give_phy(device);

	/* Waits for the EEPROM control to say the configuration load from the NVM is done; without it the registers are unusable. */
	error = wait_register(device,
			      INTEL_GBE_REG_EEPROM_CONTROL,
			      INTEL_GBE_EEPROM_LOAD_DONE,
			      INTEL_GBE_EEPROM_LOAD_DONE,
			      INTEL_GBE_LOAD_WAIT_MS,
			      INTEL_GBE_LOAD_POLL_US);
	if (error != 0)
		return error;

	/* Gives the PHY the time its configuration from the NVM takes. */
	pause_us(INTEL_GBE_LOAD_SETTLE_US);

	/* Succeeded: the MAC and the PHY are configured. */
	return 0;
}

/*
 * Resets the I219's MAC, and its PHY with it unless the ME holds the PHY,
 * while holding the software flag; then waits for the PHY's configuration
 * and does what a PHY reset needs.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_reset_hw_ich8lan); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_ich8lan.c (e1000_reset_hw_ich8lan).
 */
static int
reset_pch(
	struct intel_gbe_device *device)
{
	uint32_t control;
	int blocked;
	int error;

	/* Resets the PHY with the MAC, so that the interconnect between them is reset too, unless the ME holds it. */
	control = read32(device, INTEL_GBE_REG_CONTROL);
	blocked = pch_reset_blocked(device);
	if (!blocked)
		control |= INTEL_GBE_CONTROL_PHY_RESET;

	/* Holds the software flag across the reset; the reset goes on without it, and clears it. */
	(void)take_phy(device);

	/* Resets the chip and waits; a read here can hang the controller, so none is made. */
	write32(device, INTEL_GBE_REG_CONTROL, control | INTEL_GBE_CONTROL_RESET);
	pause_us(INTEL_GBE_RESET_SETTLE_US);

	/* A PHY left alone needs nothing more. */
	if (blocked)
		return 0;

	/* Waits for the PHY's configuration and does what a PHY reset needs. */
	pch_wait_configured(device);
	error = pch_after_phy_reset(device);
	if (error != 0)
		return error;

	/* Succeeded: the MAC and the PHY are reset. */
	return 0;
}

/*
 * Reads the station address the reset loaded into the first receive
 * address, and checks that it is a valid unicast address.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/nvm.c
 * (e1000_read_mac_addr_generic).
 */
static int
read_station_address(
	struct intel_gbe_device *device)
{
	uint32_t low;
	uint32_t high;
	unsigned index;
	unsigned zero;
	unsigned ones;

	/* Reads the two halves of the first receive address. */
	low = read32(device, INTEL_GBE_REG_RX_ADDRESS_LOW);
	high = read32(device, INTEL_GBE_REG_RX_ADDRESS_HIGH);

	/* Splits them into bytes, lowest first. */
	device->mac[0] = (uint8_t)low;
	device->mac[1] = (uint8_t)(low >> 8);
	device->mac[2] = (uint8_t)(low >> 16);
	device->mac[3] = (uint8_t)(low >> 24);
	device->mac[4] = (uint8_t)high;
	device->mac[5] = (uint8_t)(high >> 8);

	/* Counts the bytes that are all zeros and all ones. */
	zero = 0U;
	ones = 0U;
	for (index = 0; index < 6U; index++) {
		/* A byte of either kind is counted. */
		if (device->mac[index] == 0x00U)
			zero++;
		else if (device->mac[index] == 0xffU)
			ones++;
	}

	/* Refuses an address of all zeros, all ones or a group address. */
	if (zero == 6U || ones == 6U)
		return EADDRNOTAVAIL;
	if ((device->mac[0] & 0x01U) != 0U)
		return EADDRNOTAVAIL;

	/* Succeeded: the address is a station's own. */
	return 0;
}

/* Allocates the descriptor rings and the buffers. */
static int
allocate_rings(
	struct intel_gbe_device *device)
{
	size_t ring_bytes;
	int error;

	/* Declares the controller's DMA width. */
	error = drv_pci_device_set_dma_bits(device->pci, INTEL_GBE_DMA_BITS);
	if (error != 0)
		return error;

	/* Takes the DMA channel the controller's transfers go through. */
	device->dma = drv_pci_device_dma(device->pci);
	if (device->dma == NULL)
		return ENODEV;

	/* Allocates the descriptors, transmit ring first. */
	ring_bytes = (INTEL_GBE_TX_COUNT + INTEL_GBE_RX_COUNT) * INTEL_GBE_DESCRIPTOR_BYTES;
	error = drv_dma_alloc_coherent(device->dma, ring_bytes, INTEL_GBE_RING_ALIGNMENT, &device->descriptors);
	if (error != 0)
		return error;
	device->descriptors_allocated = 1U;

	/* Allocates the transmit bounce buffers. */
	error = drv_dma_alloc_coherent(device->dma,
				       INTEL_GBE_TX_COUNT * INTEL_GBE_BUFFER_BYTES,
				       INTEL_GBE_BUFFER_ALIGNMENT,
				       &device->tx_buffers);
	if (error != 0)
		return error;
	device->tx_buffers_allocated = 1U;

	/* Allocates the receive buffers. */
	error = drv_dma_alloc_coherent(device->dma,
				       INTEL_GBE_RX_COUNT * INTEL_GBE_BUFFER_BYTES,
				       INTEL_GBE_BUFFER_ALIGNMENT,
				       &device->rx_buffers);
	if (error != 0)
		return error;
	device->rx_buffers_allocated = 1U;

	/* Splits the descriptor block into the two rings. */
	device->tx_ring = device->descriptors.address;
	device->rx_ring = device->tx_ring + INTEL_GBE_TX_COUNT;
	device->tx_ring_address = device->descriptors.device_address;
	device->rx_ring_address = device->tx_ring_address + INTEL_GBE_TX_COUNT * INTEL_GBE_DESCRIPTOR_BYTES;

	/* Succeeded: the rings and buffers exist, unseen by the controller. */
	return 0;
}

/*
 * Allocates one interrupt vector and connects the handler to it: MSI when
 * the function offers it, else the pin.  MSI-X is not used: the 82574's
 * needs its vector allocation register set and the I219 has none.
 */
static int
setup_interrupt(
	struct intel_gbe_device *device)
{
	unsigned count;
	int error;

	/* Takes one vector, preferring MSI. */
	error = drv_pci_device_allocate_irqs(device->pci,
					     DRV_PCI_IRQ_ALLOW_MSI | DRV_PCI_IRQ_ALLOW_INTX,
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
					     intel_gbe_interrupt,
					     device,
					     "intel-gbe",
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
 * Reads and so clears the controller's interrupt causes and, for frames
 * received, masks the interrupts and wakes the network worker.
 *
 * Runs in interrupt context.  A shared pin may call it for another
 * device's interrupt, so it reports whether the controller had a cause.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_intr_msi, e1000_intr).
 */
static int
intel_gbe_interrupt(
	void *argument)
{
	struct intel_gbe_device *device;
	unsigned long irq;
	uint32_t cause;
	unsigned schedule;

	/* Reads the causes, which the read clears, unless the MAC is in its reset, where a read can hang it. */
	device = argument;
	schedule = 0U;
	cause = 0U;
	irq = spin_lock_irqsave(&device->lock);

	if (!device->resetting)
		cause = read32(device, INTEL_GBE_REG_INTERRUPT_CAUSE);

	/* A pin interrupt is this controller's only when it says it asserted it. */
	if (device->irq.type == DRV_PCI_IRQ_INTX && (cause & INTEL_GBE_INTERRUPT_ASSERTED) == 0U)
		cause = 0U;

	/* Masks the interrupts until the worker has drained the receive ring; all ones is a device gone from the bus. */
	if (cause != 0U && cause != INTEL_GBE_REGISTER_GONE) {
		if (device->opened && (cause & INTEL_GBE_INTERRUPTS_RUNNING) != 0U) {
			write32(device, INTEL_GBE_REG_INTERRUPT_MASK_CLEAR, INTEL_GBE_INTERRUPTS_ALL);
			schedule = 1U;
		}
	}

	spin_unlock_irqrestore(&device->lock, irq);

	/* Nothing latched means the interrupt was another device's. */
	if (cause == 0U || cause == INTEL_GBE_REGISTER_GONE)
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
	struct intel_gbe_device *device)
{
	unsigned index;
	int error;
	int tso;

	/* Names it after its slot. */
	index = (unsigned)(device - intel_gbe_devices);
	device->name[0] = 'e';
	device->name[1] = 'm';
	device->name[2] = (char)('0' + index);
	device->name[3] = '\0';

	/* Takes an interface slot. */
	device->net = net_device_alloc();
	if (device->net == NULL)
		return ENOMEM;

	/* Describes an Ethernet port with the controller's address. */
	kern_memcpy(device->net->name, device->name, 4U);
	device->net->mtu = INTEL_GBE_DEFAULT_MTU;
	device->net->mtu_max = INTEL_GBE_DEFAULT_MTU;
	device->net->hwaddr_len = 6U;
	kern_memcpy(device->net->hwaddr, device->mac, 6U);
	device->net->flags = NET_DEVICE_BROADCAST | NET_DEVICE_MULTICAST;
	device->net->capabilities = NET_DEVICE_CAP_TX_CSUM_IPV4_TCP | NET_DEVICE_CAP_TX_DONE;

	/* TCP segmentation offload of IPv4, only on the 82574 and only when the boot parameter asks for it. */
	tso = tso_wanted();
	if (tso) {
		if (device->chip->kind == INTEL_GBE_KIND_82574) {
			device->net->capabilities |= NET_DEVICE_CAP_SG | NET_DEVICE_CAP_TSO4;
			device->net->tso_max_bytes = INTEL_GBE_TSO_MAX_BYTES;
			device->net->tso_max_segments = INTEL_GBE_TSO_MAX_SEGMENTS;
			kern_logf("intel-gbe: %s TCP segmentation offload on\n", device->name);
		} else {
			kern_logf("intel-gbe: %s TCP segmentation offload not offered on the %s\n", device->name,
			    device->chip->name);
		}
	}

	/* Connects the interface to the controller's operations. */
	device->net->ops = &intel_gbe_operations;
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
 * Takes the PHY for software: on the I219 the software flag it shares with
 * the ME and the hardware, waited for until free and then until it sticks;
 * on the 82574 the MDIO ownership bit, set until it sticks.  The caller
 * holds the transition mutex or is the attach.
 *
 * Reports 0, or EBUSY when the firmware or the hardware keeps it.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_acquire_swflag_ich8lan) and 82571.c
 * (e1000_get_hw_semaphore_82574); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_ich8lan.c (e1000_acquire_swflag_ich8lan).
 */
static int
take_phy(
	struct intel_gbe_device *device)
{
	uint32_t config;
	unsigned poll;
	int error;

	/* The 82574 takes the MDIO by setting the bit until it reads back set. */
	if (device->chip->kind == INTEL_GBE_KIND_82574) {
		for (poll = 0; poll < INTEL_GBE_OWNERSHIP_POLLS; poll++) {
			/* Asks for the MDIO and looks whether it was given. */
			set32(device, INTEL_GBE_REG_EXTENDED_CONFIG, INTEL_GBE_CONFIG_PHY_OWNED);
			config = read32(device, INTEL_GBE_REG_EXTENDED_CONFIG);
			if ((config & INTEL_GBE_CONFIG_PHY_OWNED) != 0U)
				return 0;

			/* Gives the firmware time to let it go. */
			pause_us(INTEL_GBE_OWNERSHIP_POLL_US);
		}

		/* The firmware kept it. */
		return EBUSY;
	}

	/* Waits for the I219's flag to be free; a flag held throughout is someone else's. */
	error = wait_register(device,
			      INTEL_GBE_REG_EXTENDED_CONFIG,
			      INTEL_GBE_CONFIG_PHY_OWNED,
			      0U,
			      INTEL_GBE_FLAG_FREE_WAIT_MS,
			      INTEL_GBE_FLAG_POLL_US);
	if (error != 0)
		return EBUSY;

	/* Sets the flag and waits until the hardware lets it stick. */
	set32(device, INTEL_GBE_REG_EXTENDED_CONFIG, INTEL_GBE_CONFIG_PHY_OWNED);
	error = wait_register(device,
			      INTEL_GBE_REG_EXTENDED_CONFIG,
			      INTEL_GBE_CONFIG_PHY_OWNED,
			      INTEL_GBE_CONFIG_PHY_OWNED,
			      INTEL_GBE_FLAG_TAKE_WAIT_MS,
			      INTEL_GBE_FLAG_POLL_US);
	if (error != 0) {
		/* Takes the request back: the firmware or the hardware keeps the PHY. */
		clear32(device, INTEL_GBE_REG_EXTENDED_CONFIG, INTEL_GBE_CONFIG_PHY_OWNED);
		return EBUSY;
	}

	/* Succeeded: the flag is held. */
	return 0;
}

/* Gives the PHY back to the firmware and the hardware. */
static void
give_phy(
	struct intel_gbe_device *device)
{
	/* Clears the ownership bit. */
	clear32(device, INTEL_GBE_REG_EXTENDED_CONFIG, INTEL_GBE_CONFIG_PHY_OWNED);
}

/*
 * Reads or writes one PHY register through the MDI control register.  The
 * caller holds the PHY.
 *
 * Reports 0, ETIMEDOUT when the access never finished, or EIO when the
 * PHY did not answer.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/phy.c
 * (e1000e_read_phy_reg_mdic, e1000e_write_phy_reg_mdic); FreeBSD
 * 15.0-RELEASE-p12 sys/dev/e1000/e1000_phy.c (e1000_read_phy_reg_mdic,
 * e1000_write_phy_reg_mdic).
 */
static int
mdi_access(
	struct intel_gbe_device *device,
	int write,
	unsigned phy,
	unsigned reg,
	uint16_t *value)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t command;
	uint32_t answer;
	uint16_t data;
	int verdict;

	/* Starts the access. */
	command = intel_gbe_mdi_command(write, phy, reg, *value);
	write32(device, INTEL_GBE_REG_MDI, command);

	/* Waits for the controller to finish it, looking once before each pause. */
	deadline = clock_ticks() + kern_ms_to_ticks(INTEL_GBE_MDI_WAIT_MS) + 1U;
	for (;;) {
		/* The register says whether the access is done. */
		answer = read32(device, INTEL_GBE_REG_MDI);
		data = 0U;
		verdict = intel_gbe_mdi_result(answer, reg, &data);
		if (verdict != INTEL_GBE_MDI_PENDING)
			break;

		/* Gives up on an access that never finishes. */
		now = clock_ticks();
		if (now > deadline)
			return ETIMEDOUT;

		/* Gives the access time. */
		pause_us(INTEL_GBE_MDI_POLL_US);
	}

	/* The PHY did not answer. */
	if (verdict != INTEL_GBE_MDI_DONE)
		return EIO;

	/* A read hands the register's contents to the caller. */
	if (!write)
		*value = data;

	/* Succeeded: the access is done. */
	return 0;
}

/*
 * Reads one PHY register named by its page and number.  On the I219 the
 * page picks the PHY address and, above register 15, is selected first; on
 * the 82574 only page 0's registers are used.  The caller holds the PHY.
 */
static int
phy_read(
	struct intel_gbe_device *device,
	uint32_t name,
	uint16_t *value)
{
	uint16_t select;
	int32_t page_select;
	uint32_t page;
	unsigned number;
	unsigned phy;
	int error;

	/* The 82574's registers are reached at its one address. */
	phy = device->chip->phy_address;

	/* The I219's page picks its address and, for the upper registers, is selected first. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH) {
		page = intel_gbe_phy_page(name);
		phy = intel_gbe_phy_address(page);
		page_select = intel_gbe_phy_page_select(name);
		if (page_select >= 0) {
			select = (uint16_t)page_select;
			error = mdi_access(device, 1, phy, INTEL_GBE_PHY_PAGE_SELECT, &select);
			if (error != 0)
				return error;
		}
	}

	/* Reads the register. */
	number = intel_gbe_phy_number(name);
	*value = 0U;
	error = mdi_access(device, 0, phy, number, value);
	if (error != 0)
		return error;

	/* Succeeded: the register's contents are stored. */
	return 0;
}

/* Writes one PHY register named by its page and number.  The caller holds the PHY. */
static int
phy_write(
	struct intel_gbe_device *device,
	uint32_t name,
	uint16_t value)
{
	uint16_t select;
	int32_t page_select;
	uint32_t page;
	unsigned number;
	unsigned phy;
	int error;

	/* The 82574's registers are reached at its one address. */
	phy = device->chip->phy_address;

	/* The I219's page picks its address and, for the upper registers, is selected first. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH) {
		page = intel_gbe_phy_page(name);
		phy = intel_gbe_phy_address(page);
		page_select = intel_gbe_phy_page_select(name);
		if (page_select >= 0) {
			select = (uint16_t)page_select;
			error = mdi_access(device, 1, phy, INTEL_GBE_PHY_PAGE_SELECT, &select);
			if (error != 0)
				return error;
		}
	}

	/* Writes the register. */
	number = intel_gbe_phy_number(name);
	error = mdi_access(device, 1, phy, number, &value);
	if (error != 0)
		return error;

	/* Succeeded: the register holds the value. */
	return 0;
}

/* Clears and sets bits of one PHY register.  The caller holds the PHY. */
static int
phy_modify(
	struct intel_gbe_device *device,
	uint32_t name,
	uint16_t clear,
	uint16_t set)
{
	uint16_t value;
	int error;

	/* Reads the register. */
	error = phy_read(device, name, &value);
	if (error != 0)
		return error;

	/* Writes it back with the bits changed. */
	value = (uint16_t)((value & (uint16_t)~clear) | set);
	error = phy_write(device, name, value);
	if (error != 0)
		return error;

	/* Succeeded: the register is changed. */
	return 0;
}

/*
 * Writes one of the I219 PHY's EMI registers through its address and data
 * pair.  The caller holds the PHY.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_write_emi_reg_locked).
 */
static int
emi_write(
	struct intel_gbe_device *device,
	uint16_t address,
	uint16_t value)
{
	int error;

	/* Names the EMI register. */
	error = phy_write(device, INTEL_GBE_PHY_EMI_ADDRESS, address);
	if (error != 0)
		return error;

	/* Writes its value. */
	error = phy_write(device, INTEL_GBE_PHY_EMI_DATA, value);
	if (error != 0)
		return error;

	/* Succeeded: the EMI register holds the value. */
	return 0;
}

/*
 * Tells whether the ME keeps the I219's PHY from being reset, after
 * giving it a moment to let go.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_check_reset_block_ich8lan); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_ich8lan.c (e1000_check_reset_block_ich8lan).
 */
static int
pch_reset_blocked(
	struct intel_gbe_device *device)
{
	int error;

	/* Waits for the ME to allow the reset by setting the bit. */
	error = wait_register(device,
			      INTEL_GBE_REG_PCH_FIRMWARE_STATE,
			      INTEL_GBE_FIRMWARE_PHY_RESET_ALLOWED,
			      INTEL_GBE_FIRMWARE_PHY_RESET_ALLOWED,
			      INTEL_GBE_HOLD_WAIT_MS,
			      INTEL_GBE_HOLD_POLL_US);
	if (error == 0)
		return 0;

	/* The ME holds the PHY. */
	return 1;
}

/*
 * Brings the I219's PHY to where the driver can reach and reset it: the
 * hardware's own PHY configuration gated, the PHY taken out of its ultra
 * low power state, the MAC-PHY interconnect brought back from SMBus to PCI
 * Express (forcing SMBus first, then power-cycling the PHY through its
 * power pin unless the ME holds it), and the PHY reset.
 *
 * Reports 0, or why the PHY stays out of reach; the attach then leaves the
 * controller alone, which keeps whatever the ME is doing with it.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_init_phy_workarounds_pchlan, the pch_spt branch,
 * e1000_gate_hw_phy_config_ich8lan); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_ich8lan.c (e1000_init_phy_workarounds_pchlan).
 */
static int
pch_prepare_phy(
	struct intel_gbe_device *device)
{
	int reachable;
	int blocked;
	int error;

	/* Keeps the hardware from configuring the PHY on its own while the driver does. */
	set32(device, INTEL_GBE_REG_EXTENDED_CONFIG, INTEL_GBE_CONFIG_GATE_PHY);

	/* Takes the PHY out of ULP, whatever state it was left in; a failure is reported and the steps go on. */
	error = pch_leave_ulp(device);
	if (error != 0)
		kern_logf("intel-gbe: %s ULP exit failed (%d)\n", device->chip->name, error);

	/* Holds the PHY while looking for it. */
	error = take_phy(device);
	if (error != 0)
		return error;

	/* Looks whether the PHY answers. */
	reachable = pch_phy_reachable(device);

	/* Forces the MAC to SMBus, where a PHY left there answers, after its retries have died down. */
	if (!reachable) {
		set32(device, INTEL_GBE_REG_EXTENDED_CONTROL, INTEL_GBE_EXTENDED_FORCE_SMBUS);
		pause_us(INTEL_GBE_SMBUS_SETTLE_US);
		reachable = pch_phy_reachable(device);
	}

	/* Power-cycles the PHY, which brings it back on PCI Express, unless the ME holds it. */
	error = 0;
	if (!reachable) {
		blocked = pch_reset_blocked(device);
		if (blocked) {
			error = EBUSY;
		} else {
			pch_cycle_phy_power(device);
			reachable = pch_phy_reachable(device);

			/* The power cycle left the PHY on PCI Express, so the MAC follows it there. */
			if (!reachable) {
				clear32(device, INTEL_GBE_REG_EXTENDED_CONTROL, INTEL_GBE_EXTENDED_FORCE_SMBUS);
				reachable = pch_phy_reachable(device);
			}

			/* A PHY that still does not answer is out of reach. */
			if (!reachable)
				error = EIO;
		}
	}

	/* Lets the PHY go. */
	give_phy(device);

	/* Reports a PHY the ME holds or that does not answer. */
	if (error != 0)
		return error;

	/* A PHY the ME holds is used as it is. */
	blocked = pch_reset_blocked(device);
	if (blocked) {
		kern_logf("intel-gbe: %s PHY reset held by the management engine\n", device->chip->name);
		return 0;
	}

	/* Resets the PHY into a known state before its registers are used. */
	error = pch_reset_phy(device);
	if (error != 0)
		return error;

	/* Succeeded: the PHY answers and is reset. */
	return 0;
}

/*
 * Takes the I219's PHY out of its ultra low power state.  With the ME
 * present the ME is asked to do it and waited for; without it the driver
 * clears the PHY's ULP configuration itself and resets the PHY.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_disable_ulp_lpt_lp with force set); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_ich8lan.c (e1000_disable_ulp_lpt_lp).
 */
static int
pch_leave_ulp(
	struct intel_gbe_device *device)
{
	uint64_t slow;
	uint64_t now;
	uint32_t state;
	uint16_t value;
	int error;

	/* With the ME present, asks it to undo the ULP configuration and waits for it to clear its done bit. */
	state = read32(device, INTEL_GBE_REG_PCH_FIRMWARE_STATE);
	if ((state & INTEL_GBE_FIRMWARE_VALID) != 0U) {
		clear32(device, INTEL_GBE_REG_PCH_HOST_TO_ME, INTEL_GBE_ME_ULP);
		set32(device, INTEL_GBE_REG_PCH_HOST_TO_ME, INTEL_GBE_ME_ENFORCE);
		slow = clock_ticks() + kern_ms_to_ticks(INTEL_GBE_ULP_SLOW_MS);
		error = wait_register(device,
				      INTEL_GBE_REG_PCH_FIRMWARE_STATE,
				      INTEL_GBE_FIRMWARE_ULP_BUSY,
				      0U,
				      INTEL_GBE_ULP_WAIT_MS,
				      INTEL_GBE_ULP_POLL_US);

		/* Withdraws the request to enforce the settings. */
		clear32(device, INTEL_GBE_REG_PCH_HOST_TO_ME, INTEL_GBE_ME_ENFORCE);

		/* An ME that never finished is reported; one that was slow is noted. */
		if (error != 0)
			return error;
		now = clock_ticks();
		if (now > slow) {
			kern_logf("intel-gbe: %s ULP exit took over %u ms in the management engine\n",
				  device->chip->name,
				  INTEL_GBE_ULP_SLOW_MS);
		}

		/* Succeeded: the ME took the PHY out of ULP. */
		return 0;
	}

	/* Without the ME the driver does it, holding the PHY. */
	error = take_phy(device);
	if (error != 0)
		return error;

	/* Power-cycles the PHY, which wakes it. */
	pch_cycle_phy_power(device);

	/* Unforces SMBus in the PHY, reaching it over SMBus if the MAC is still on PCI Express. */
	error = phy_read(device, INTEL_GBE_PHY_SMBUS_CONTROL, &value);
	if (error != 0) {
		set32(device, INTEL_GBE_REG_EXTENDED_CONTROL, INTEL_GBE_EXTENDED_FORCE_SMBUS);
		pause_us(INTEL_GBE_SMBUS_SETTLE_US);
		error = phy_read(device, INTEL_GBE_PHY_SMBUS_CONTROL, &value);
	}

	/* Once the PHY answers, unforces SMBus in it and in the MAC. */
	if (error == 0) {
		value &= (uint16_t)~INTEL_GBE_PHY_FORCE_SMBUS;
		(void)phy_write(device, INTEL_GBE_PHY_SMBUS_CONTROL, value);

		/* Unforces SMBus in the MAC. */
		clear32(device, INTEL_GBE_REG_EXTENDED_CONTROL, INTEL_GBE_EXTENDED_FORCE_SMBUS);

		/* Enables K1 again, which entering ULP disabled. */
		error = phy_modify(device, INTEL_GBE_PHY_POWER_CONTROL, 0U, INTEL_GBE_PHY_K1_ENABLE);
	}

	/* Clears the ULP configuration, then commits the change. */
	if (error == 0) {
		error = phy_read(device, INTEL_GBE_PHY_ULP_CONFIG, &value);
		if (error == 0) {
			value &= (uint16_t)~INTEL_GBE_PHY_ULP_EXIT_CLEAR;
			(void)phy_write(device, INTEL_GBE_PHY_ULP_CONFIG, value);
			value |= INTEL_GBE_PHY_ULP_START;
			(void)phy_write(device, INTEL_GBE_PHY_ULP_CONFIG, value);
		}

		/* Lets the SMBus be released on PERST# again. */
		clear32(device, INTEL_GBE_REG_PCH_CLOCK_CONTROL, INTEL_GBE_PCH_KEEP_SMBUS_ON_PERST);
	}

	/* Lets the PHY go, resets it and gives it time, whatever happened. */
	give_phy(device);
	(void)pch_reset_phy(device);
	pause_us(INTEL_GBE_SMBUS_SETTLE_US);

	/* Reports a PHY that did not answer. */
	if (error != 0)
		return error;

	/* Succeeded: the PHY is out of ULP. */
	return 0;
}

/*
 * Tells whether the I219's PHY answers by reading its identifier, twice at
 * most, and remembers the identifier.  When it answers and the ME is
 * absent, SMBus is unforced in the PHY and the MAC.  The caller holds the
 * PHY.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_phy_is_accessible_pchlan); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_ich8lan.c (e1000_phy_is_accessible_pchlan).
 */
static int
pch_phy_reachable(
	struct intel_gbe_device *device)
{
	uint32_t identifier;
	uint32_t state;
	uint16_t high;
	uint16_t low;
	unsigned attempt;
	int error;

	/* Reads the identifier's two halves, trying twice. */
	identifier = 0U;
	for (attempt = 0; attempt < 2U; attempt++) {
		/* The high half; all ones is a PHY that does not drive the bus. */
		error = phy_read(device, INTEL_GBE_MII_ID_HIGH, &high);
		if (error != 0 || high == INTEL_GBE_MII_ABSENT)
			continue;

		/* The low half. */
		error = phy_read(device, INTEL_GBE_MII_ID_LOW, &low);
		if (error != 0 || low == INTEL_GBE_MII_ABSENT)
			continue;

		/* Both answered. */
		identifier = ((uint32_t)high << 16) | low;
		break;
	}

	/* A PHY that did not answer is out of reach. */
	if (identifier == 0U)
		return 0;
	device->phy_id = identifier;

	/* Without the ME nothing else uses SMBus, so it is unforced in the PHY and the MAC. */
	state = read32(device, INTEL_GBE_REG_PCH_FIRMWARE_STATE);
	if ((state & INTEL_GBE_FIRMWARE_VALID) == 0U) {
		(void)phy_modify(device, INTEL_GBE_PHY_SMBUS_CONTROL, INTEL_GBE_PHY_FORCE_SMBUS, 0U);
		clear32(device, INTEL_GBE_REG_EXTENDED_CONTROL, INTEL_GBE_EXTENDED_FORCE_SMBUS);
	}

	/* The PHY answers. */
	return 1;
}

/*
 * Power-cycles the I219's PHY through its power pin, under software
 * override, and waits for the cycle to complete.  The caller holds the PHY.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_toggle_lanphypc_pch_lpt); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_ich8lan.c (e1000_toggle_lanphypc_pch_lpt).
 */
static void
pch_cycle_phy_power(
	struct intel_gbe_device *device)
{
	uint32_t counter;
	uint32_t control;

	/* Sets the PHY configuration counter to 50 ms. */
	counter = read32(device, INTEL_GBE_REG_PCH_PHY_COUNTER);
	counter &= ~INTEL_GBE_PCH_COUNTER_MASK;
	counter |= INTEL_GBE_PCH_COUNTER_50_MS;
	write32(device, INTEL_GBE_REG_PCH_PHY_COUNTER, counter);

	/* Drives the power pin low under override, then hands it back. */
	control = read32(device, INTEL_GBE_REG_CONTROL);
	control |= INTEL_GBE_CONTROL_PHY_POWER_OVERRIDE;
	control &= ~INTEL_GBE_CONTROL_PHY_POWER_VALUE;
	write32(device, INTEL_GBE_REG_CONTROL, control);
	flush_writes(device);
	pause_us(INTEL_GBE_POWER_PIN_US);
	control &= ~INTEL_GBE_CONTROL_PHY_POWER_OVERRIDE;
	write32(device, INTEL_GBE_REG_CONTROL, control);
	flush_writes(device);

	/* Waits for the extended control to say the power cycle is done, then for the PHY to settle; a slow cycle gets the settle all the same. */
	(void)wait_register(device,
			    INTEL_GBE_REG_EXTENDED_CONTROL,
			    INTEL_GBE_EXTENDED_POWER_CYCLE_DONE,
			    INTEL_GBE_EXTENDED_POWER_CYCLE_DONE,
			    INTEL_GBE_POWER_CYCLE_WAIT_MS,
			    INTEL_GBE_POWER_CYCLE_POLL_US);
	pause_us(INTEL_GBE_POWER_CYCLE_SETTLE_US);
}

/*
 * Resets the I219's PHY alone, unless the ME holds it, and does what a
 * PHY reset needs.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/phy.c
 * (e1000e_phy_hw_reset_generic) and ich8lan.c (e1000_phy_hw_reset_ich8lan);
 * FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_phy.c
 * (e1000_phy_hw_reset_generic).
 */
static int
pch_reset_phy(
	struct intel_gbe_device *device)
{
	uint32_t control;
	int blocked;
	int error;

	/* A PHY the ME holds is left alone. */
	blocked = pch_reset_blocked(device);
	if (blocked)
		return 0;

	/* Holds the PHY across the reset. */
	error = take_phy(device);
	if (error != 0)
		return error;

	/* Pulses the PHY reset. */
	control = read32(device, INTEL_GBE_REG_CONTROL);
	write32(device, INTEL_GBE_REG_CONTROL, control | INTEL_GBE_CONTROL_PHY_RESET);
	flush_writes(device);
	pause_us(INTEL_GBE_PHY_RESET_US);
	write32(device, INTEL_GBE_REG_CONTROL, control);
	flush_writes(device);
	pause_us(INTEL_GBE_PHY_RESET_SETTLE_US);

	/* Lets the PHY go. */
	give_phy(device);

	/* Waits for its configuration and does what a PHY reset needs. */
	pch_wait_configured(device);
	error = pch_after_phy_reset(device);
	if (error != 0)
		return error;

	/* Succeeded: the PHY is reset. */
	return 0;
}

/*
 * Waits for the I219's hardware to finish configuring the PHY after a
 * reset, then clears the done and the reset-asserted bits for the next
 * reset.  A configuration that does not finish is reported.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_get_cfg_done_ich8lan, e1000_lan_init_done_ich8lan) and phy.c
 * (e1000e_get_cfg_done_generic, the 10 ms).
 */
static void
pch_wait_configured(
	struct intel_gbe_device *device)
{
	uint32_t status;
	int error;

	/* Gives the configuration its least time, then waits for the status to say it is done. */
	pause_us(INTEL_GBE_PHY_CONFIG_US);
	error = wait_register(device,
			      INTEL_GBE_REG_STATUS,
			      INTEL_GBE_STATUS_INIT_DONE,
			      INTEL_GBE_STATUS_INIT_DONE,
			      INTEL_GBE_INIT_WAIT_MS,
			      INTEL_GBE_INIT_POLL_US);

	/* A configuration that did not end may leave the PHY without a link. */
	if (error != 0)
		kern_logf("intel-gbe: %s PHY configuration did not finish\n", device->chip->name);

	/* Clears the done bit and the reset-asserted bit for the next reset. */
	status = read32(device, INTEL_GBE_REG_STATUS);
	write32(device, INTEL_GBE_REG_STATUS, status & ~(INTEL_GBE_STATUS_INIT_DONE | INTEL_GBE_STATUS_PHY_RESET_ASSERTED));
}

/*
 * Does what the I219 needs after its PHY was reset: a moment to quiesce,
 * the host wake-up bit cleared, LPI not asked for, and, when the hardware
 * leaves the PHY's configuration to software, the OEM bits (low power link
 * up and gigabit disable) loaded from the MAC's copy.  The PHY's extended
 * configuration from the NVM is not loaded by the driver;
 * report_firmware_state says when the hardware leaves that to software.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_post_phy_reset_ich8lan, e1000_oem_bits_config_ich8lan with d0_state
 * set, e1000_set_eee_pchlan for the LPI enables); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_ich8lan.c (the same functions).
 */
static int
pch_after_phy_reset(
	struct intel_gbe_device *device)
{
	uint32_t source;
	uint32_t mac_power;
	uint16_t oem;
	int blocked;
	int error;

	/* A PHY the ME holds is not touched. */
	blocked = pch_reset_blocked(device);
	if (blocked)
		return 0;

	/* Lets the hardware reach a quiet state. */
	pause_us(INTEL_GBE_PHY_QUIESCE_US);

	/* Holds the PHY, clears the host wake-up bit and keeps the PHY from asking for LPI. */
	error = take_phy(device);
	if (error != 0)
		return error;
	error = phy_modify(device, INTEL_GBE_PHY_PORT_CONFIG, INTEL_GBE_PHY_HOST_WAKE, 0U);
	if (error == 0)
		error = phy_modify(device, INTEL_GBE_PHY_LPI_CONTROL, INTEL_GBE_PHY_LPI_ENABLES, 0U);

	/* Loads the OEM bits from the MAC's copy when the hardware leaves the PHY's configuration to software. */
	source = read32(device, INTEL_GBE_REG_PCH_CONFIG_SOURCE);
	if (error == 0 && (source & INTEL_GBE_PCH_CONFIG_BY_DRIVER) != 0U) {
		mac_power = read32(device, INTEL_GBE_REG_PCH_PHY_CONTROL);
		error = phy_read(device, INTEL_GBE_PHY_OEM_BITS, &oem);
		if (error == 0) {
			oem &= (uint16_t)~(INTEL_GBE_PHY_OEM_GIGABIT_OFF | INTEL_GBE_PHY_OEM_LPLU);
			if ((mac_power & INTEL_GBE_MAC_PHY_GIGABIT_OFF) != 0U)
				oem |= INTEL_GBE_PHY_OEM_GIGABIT_OFF;
			if ((mac_power & INTEL_GBE_MAC_PHY_LPLU) != 0U)
				oem |= INTEL_GBE_PHY_OEM_LPLU;
			oem |= INTEL_GBE_PHY_OEM_RESTART;
			error = phy_write(device, INTEL_GBE_PHY_OEM_BITS, oem);
		}
	}

	/* Lets the PHY go. */
	give_phy(device);

	/* Reports a PHY that did not take its settings. */
	if (error != 0)
		return error;

	/* Succeeded: the PHY is ready for its set-up. */
	return 0;
}

/*
 * Empties the I219's descriptor rings before a reset when the hardware
 * asks for it: otherwise the reset can leave the unit hung until the PCI
 * function itself is reset.  The transmit ring is given one dummy
 * descriptor to finish on, and the receive ring is briefly enabled with
 * new thresholds.  Only rings the driver gave the controller are flushed.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_flush_desc_rings, e1000_flush_tx_ring, e1000_flush_rx_ring);
 * FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/if_em.c (em_flush_desc_rings,
 * em_flush_tx_ring, em_flush_rx_ring).
 */
static void
pch_flush_rings(
	struct intel_gbe_device *device)
{
	struct intel_gbe_descriptor *descriptor;
	unsigned long irq;
	uint32_t length;
	uint32_t receive;
	uint32_t thresholds;
	uint16_t ring_status;
	unsigned slot;
	unsigned tail;
	int error;

	/* Turns the multiple request fix off, which the flush needs. */
	set32(device, INTEL_GBE_REG_PCH_REQUEST_FIX, INTEL_GBE_PCH_NO_REQUEST_FIX);

	/* Nothing to do when the hardware does not ask for it or no ring is set. */
	length = read32(device, INTEL_GBE_REG_TX_RING_LENGTH);
	ring_status = 0U;
	error = drv_pci_device_config_read16(device->pci, INTEL_GBE_PCI_RING_STATUS, &ring_status);
	if (error != 0 ||
	    (ring_status & INTEL_GBE_PCI_RING_FLUSH) == 0U ||
	    length == 0U)
		return;

	/* Rings the firmware left cannot be written safely; the reset is left to cope. */
	if (!device->rings_given) {
		kern_logf("intel-gbe: %s descriptor rings left unflushed by the firmware\n", device->chip->name);
		return;
	}

	/* Gives the transmitter one descriptor of 512 bytes from the ring's own memory to finish on. */
	irq = spin_lock_irqsave(&device->lock);

	set32(device, INTEL_GBE_REG_TX_CONTROL, INTEL_GBE_TX_ENABLE);
	slot = intel_gbe_ring_slot(device->tx_producer, INTEL_GBE_TX_COUNT);
	descriptor = &device->tx_ring[slot];
	descriptor->word0 = (uint32_t)device->tx_ring_address;
	descriptor->word1 = (uint32_t)(device->tx_ring_address >> 32);
	descriptor->word2 = INTEL_GBE_TX_INSERT_FCS | INTEL_GBE_FLUSH_TX_BYTES;
	descriptor->word3 = 0U;
	kern_io_write_barrier();
	device->tx_producer++;
	tail = intel_gbe_ring_slot(device->tx_producer, INTEL_GBE_TX_COUNT);
	write32(device, INTEL_GBE_REG_TX_TAIL, tail);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Gives the transmitter time to finish the descriptor. */
	pause_us(INTEL_GBE_FLUSH_TX_US);

	/* Looks again: the receive ring may be the one in the way. */
	ring_status = 0U;
	error = drv_pci_device_config_read16(device->pci, INTEL_GBE_PCI_RING_STATUS, &ring_status);
	if (error != 0 || (ring_status & INTEL_GBE_PCI_RING_FLUSH) == 0U)
		return;

	/* Stops the receiver, sets the receive ring's thresholds, and enables it for a moment. */
	receive = read32(device, INTEL_GBE_REG_RX_CONTROL);
	write32(device, INTEL_GBE_REG_RX_CONTROL, receive & ~INTEL_GBE_RX_ENABLE);
	flush_writes(device);
	pause_us(INTEL_GBE_FLUSH_RX_US);
	thresholds = read32(device, INTEL_GBE_REG_RX_RING_CONTROL);
	thresholds &= INTEL_GBE_RX_RING_FLUSH_KEEP;
	thresholds |= INTEL_GBE_RX_RING_FLUSH_THRESHOLDS;
	write32(device, INTEL_GBE_REG_RX_RING_CONTROL, thresholds);
	write32(device, INTEL_GBE_REG_RX_CONTROL, receive | INTEL_GBE_RX_ENABLE);
	flush_writes(device);
	pause_us(INTEL_GBE_FLUSH_RX_US);
	write32(device, INTEL_GBE_REG_RX_CONTROL, receive & ~INTEL_GBE_RX_ENABLE);
}

/*
 * Logs the I219's firmware state at attach: whether the ME is present,
 * whether it lets the PHY be reset, and whether the hardware leaves the
 * PHY's extended configuration to the driver, which this driver does not
 * load.
 */
static void
report_firmware_state(
	struct intel_gbe_device *device)
{
	uint32_t state;
	uint32_t source;
	uint32_t config;
	uint32_t size;
	uint32_t pcie;
	const char *engine;
	const char *reset;

	/* Reads the firmware state, the configuration source, the extended configuration and the PCI Express control. */
	state = read32(device, INTEL_GBE_REG_PCH_FIRMWARE_STATE);
	source = read32(device, INTEL_GBE_REG_PCH_CONFIG_SOURCE);
	config = read32(device, INTEL_GBE_REG_EXTENDED_CONFIG);
	size = read32(device, INTEL_GBE_REG_PCH_EXTENDED_SIZE);
	pcie = read32(device, INTEL_GBE_REG_PCIE_CONTROL);

	/* Names whether the ME is present. */
	engine = "absent";
	if ((state & INTEL_GBE_FIRMWARE_VALID) != 0U)
		engine = "present";

	/* Names whether the ME lets the PHY be reset. */
	reset = "held";
	if ((state & INTEL_GBE_FIRMWARE_PHY_RESET_ALLOWED) != 0U)
		reset = "allowed";

	/* Tells them. */
	kern_logf("intel-gbe: %s firmware state 0x%08x (management engine %s, PHY reset %s), "
		  "configuration 0x%08x, extended configuration 0x%08x size 0x%08x, PCI Express control 0x%08x\n",
		  device->chip->name,
		  (unsigned)state,
		  engine,
		  reset,
		  (unsigned)source,
		  (unsigned)config,
		  (unsigned)size,
		  (unsigned)pcie);

	/* Warns when the PHY expects the driver to load its extended configuration. */
	if ((source & INTEL_GBE_PCH_CONFIG_BY_DRIVER) != 0U)
		kern_logf("intel-gbe: %s PHY configuration left to software, not loaded\n", device->chip->name);
}

/*
 * Opens the interface: the controller reset, the MAC and the PHY set up,
 * the rings handed over, and the receiver, the transmitter and the
 * interrupts started.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000e_open, e1000e_up).
 */
static int
intel_gbe_open(
	struct net_device *net)
{
	struct intel_gbe_device *device;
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
 * transmitter stopped, the controller reset and taken off the bus' memory,
 * and the packets the transmit ring held freed.  The rings stay.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000e_close, e1000e_down).
 */
static void
intel_gbe_close(
	struct net_device *net)
{
	struct intel_gbe_device *device;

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
 * reaches the packet's bytes, else copied into its slot's bounce buffer.
 * A frame whose checksums the controller fills is preceded by a context
 * descriptor that says where they go.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_xmit_frame, e1000_tx_queue); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/em_txrx.c (em_isc_txd_encap and
 * em_transmit_checksum_setup).
 */
static int
intel_gbe_transmit(
	struct net_device *net,
	struct packet_buf *packet)
{
	struct intel_gbe_device *device;
	struct intel_gbe_descriptor *descriptor;
	struct packet_buf *done;
	uint8_t *buffer;
	uint64_t address;
	uint64_t physical;
	unsigned long irq;
	uint32_t context[4];
	uint32_t ipv4_start;
	uint32_t tcp_start;
	unsigned errors;
	unsigned needed;
	unsigned used;
	unsigned room;
	unsigned first;
	unsigned slot;
	unsigned tail;
	size_t frame_offset;
	size_t length;
	int with_context;
	int in_place;
	int error;

	/* Refuses a missing packet. */
	if (packet == NULL)
		return EINVAL;

	/* A TSO packet goes as a frame of several descriptors. */
	device = net->driver_data;
	if ((packet->flags & PACKET_BUF_TX_TSO) != 0U) {
		error = transmit_large(device, net, packet);
		return error;
	}

	/* Drops a frame too short for a header or too long for the interface. */
	length = packet->length;
	if (length < INTEL_GBE_HEADER_BYTES || length > INTEL_GBE_FRAME_MAX) {
		packet_buf_free(packet);
		return EMSGSIZE;
	}

	/*
	 * The controller fills the checksums the stack left to it, told by a
	 * context where the IPv4 and the TCP header are; a frame whose headers
	 * lie beyond what a context can name is summed here.
	 */
	with_context = 0;
	if ((packet->flags & PACKET_BUF_TX_CSUM_TCP) != 0U) {
		frame_offset = (size_t)(packet->data - packet->storage);
		error = -1;
		if ((packet->flags & PACKET_BUF_TX_CSUM_IPV4) != 0U &&
		    packet->l3_offset >= frame_offset &&
		    packet->l4_offset > packet->l3_offset) {
			ipv4_start = (uint32_t)(packet->l3_offset - frame_offset);
			tcp_start = (uint32_t)(packet->l4_offset - frame_offset);
			error = intel_gbe_tx_context(ipv4_start, tcp_start - ipv4_start, tcp_start, context);
		}

		/* A context that fits is used; otherwise the checksums are summed here. */
		if (error == 0) {
			with_context = 1;
		} else {
			packet_buf_checksum_finish(packet);
		}
	}

	/*
	 * Points the descriptor at the packet itself when the controller
	 * reaches its bytes; a frame shorter than the controller pads is
	 * copied and padded here.
	 */
	in_place = 0;
	address = 0U;
	if (length >= INTEL_GBE_TX_SHORTEST) {
		error = packet_buf_physical(packet, &physical);
		if (error == 0) {
			error = drv_dma_physical_address(device->dma, physical, length, INTEL_GBE_DMA_BITS, &address);
			if (error == 0)
				in_place = 1;
		}
	}

	/* Takes free descriptors, if the interface runs and has a link. */
	needed = 1U;
	if (with_context)
		needed = 2U;
	error = 0;
	errors = 0U;
	irq = spin_lock_irqsave(&device->lock);

	if (!device->opened || !device->carrier) {
		error = ENETDOWN;
	} else {
		/*
		 * Frees what the controller finished only when the ring looks
		 * half full (the network worker's poll frees the rest), then
		 * checks the frame's descriptors and one more are free, so the
		 * ring never fills up completely.
		 */
		used = intel_gbe_ring_used(device->tx_producer, device->tx_consumer);
		if (used >= INTEL_GBE_TX_COUNT / 2U)
			errors = reclaim_tx(device);

		/* Refuses the frame when the ring has no room for it. */
		room = intel_gbe_ring_free(device->tx_producer, device->tx_consumer, INTEL_GBE_TX_COUNT);
		if (room <= needed)
			error = ENOBUFS;
	}

	/* Fills the descriptors and hands them over. */
	if (error == 0) {
		/* Writes the context that names the headers into the first slot. */
		first = intel_gbe_ring_slot(device->tx_producer, INTEL_GBE_TX_COUNT);
		slot = first;
		if (with_context) {
			descriptor = &device->tx_ring[slot];
			descriptor->word0 = context[0];
			descriptor->word1 = context[1];
			descriptor->word2 = context[2];
			descriptor->word3 = context[3];
			slot = intel_gbe_ring_slot(device->tx_producer + 1U, INTEL_GBE_TX_COUNT);
		}

		/*
		 * The packet in place, kept until the frame is sent; or the frame
		 * copied, a short one padded with zeros so no old bytes go out.
		 */
		if (in_place) {
			device->tx_packets[slot] = packet;
		} else {
			buffer = (uint8_t *)device->tx_buffers.address + slot * INTEL_GBE_BUFFER_BYTES;
			kern_memcpy(buffer, packet->data, length);
			if (length < INTEL_GBE_TX_SHORTEST) {
				kern_memset(buffer + length, 0, INTEL_GBE_TX_SHORTEST - length);
				length = INTEL_GBE_TX_SHORTEST;
			}

			/* Names the bounce buffer the controller reads the frame from. */
			address = device->tx_buffers.device_address + slot * INTEL_GBE_BUFFER_BYTES;
		}

		/* Points the data descriptor at the bytes as one whole frame whose status is reported. */
		descriptor = &device->tx_ring[slot];
		descriptor->word0 = (uint32_t)address;
		descriptor->word1 = (uint32_t)(address >> 32);
		if (with_context) {
			descriptor->word2 = intel_gbe_tx_data_command((uint32_t)length);
			descriptor->word3 = intel_gbe_tx_data_options();
		} else {
			descriptor->word2 = intel_gbe_tx_legacy_command((uint32_t)length);
			descriptor->word3 = 0U;
		}

		/* Remembers where the frame ends, which the reclaim looks at. */
		device->tx_last[first] = (uint16_t)slot;

		/*
		 * Counts the descriptors as handed to the controller, then moves
		 * the tail, which tells the controller to read them only after
		 * they are written.
		 */
		device->tx_producer += needed;
		kern_io_write_barrier();
		tail = intel_gbe_ring_slot(device->tx_producer, INTEL_GBE_TX_COUNT);
		write32(device, INTEL_GBE_REG_TX_TAIL, tail);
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
 * descriptors: a context that names the headers and the segment size, a
 * descriptor of a copy of the headers with the first four bytes of the
 * first fragment, and a descriptor for each fragment (the first one's
 * remainder, then the others whole), the last marked as the frame's end.
 * The controller cuts the frame into segments of the segment size.  The
 * packet, which holds the fragments, is kept on the last slot until the
 * controller has sent the frame.  EOPNOTSUPP for a packet the descriptors
 * cannot carry, which its sender then sends segment by segment.  The
 * packet is consumed whether or not it is sent.
 *
 * The copy of the headers has the IPv4 total length and header checksum
 * set to 0, as the controller fills them in for each segment; the TCP
 * checksum field holds the sum of the pseudo header without a length, as
 * the stack left it.  The first four bytes of the payload go with the
 * headers because the controller may not take a header-only first buffer
 * of a large send.  Writing the descriptors in order and then the tail
 * suffices on this controller, which takes the descriptors up to the tail.
 * The link's speed is not looked at.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_tso, e1000_xmit_frame, e1000_tx_queue: the context descriptor,
 * the headers' length pulled from the first fragment, the data
 * descriptors of a segmentation frame, the status requested on the last).
 * Not taken: the FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/em_txrx.c
 * workaround that ends the frame with a four-byte descriptor, which the
 * Linux driver of this controller does not have either.
 */
static int
transmit_large(
	struct intel_gbe_device *device,
	struct net_device *net,
	struct packet_buf *packet)
{
	struct intel_gbe_descriptor *descriptor;
	struct packet_buf *done;
	uint8_t *buffer;
	uint64_t address;
	unsigned long irq;
	uint32_t context[4];
	uint32_t frag_lengths[INTEL_GBE_TSO_MAX_SEGMENTS];
	uint32_t lengths[INTEL_GBE_TSO_DESCRIPTORS_MAX - 1U];
	uint32_t layout_count;
	uint32_t ipv4_start;
	uint32_t tcp_start;
	uint32_t payload;
	unsigned errors;
	unsigned needed;
	unsigned used;
	unsigned room;
	unsigned first;
	unsigned header_slot;
	unsigned slot;
	unsigned index;
	unsigned tail;
	size_t frame_offset;
	size_t headers;
	int fits;
	int error;

	/* The headers, and where the IPv4 and the TCP header lie in them, which the context names. */
	headers = packet->length;
	frame_offset = (size_t)(packet->data - packet->storage);
	fits = 0;
	payload = 0U;
	ipv4_start = 0U;
	tcp_start = 0U;
	if (packet->frags != NULL && packet->frag_count != 0 && packet->frag_count <= INTEL_GBE_TSO_MAX_SEGMENTS &&
	    packet->gso_size != 0 && packet->l3_offset >= frame_offset && packet->l4_offset > packet->l3_offset)
		fits = 1;

	/* The fragments' lengths, which must leave the first one more than the bytes pulled to the headers. */
	for (index = 0; fits && index < packet->frag_count; index++) {
		frag_lengths[index] = packet->frags[index].length;
		payload += packet->frags[index].length;
	}

	/* The first fragment must hold more than the bytes pulled up to the headers. */
	if (fits && packet->frags[0].length <= INTEL_GBE_TSO_PULL_BYTES)
		fits = 0;

	/* The headers and the pulled bytes fit a bounce buffer, and a context can name the frame. */
	if (fits && headers + INTEL_GBE_TSO_PULL_BYTES > INTEL_GBE_BUFFER_BYTES)
		fits = 0;

	/* Describes the frame to the device when the bounce buffer holds the headers. */
	if (fits) {
		ipv4_start = (uint32_t)(packet->l3_offset - frame_offset);
		tcp_start = (uint32_t)(packet->l4_offset - frame_offset);
		error = intel_gbe_tx_tso_context(ipv4_start, tcp_start, (uint32_t)headers, payload, packet->gso_size,
		    context);
		if (error != 0)
			fits = 0;
	}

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

	/* Takes the descriptors, if the interface runs and has a link. */
	error = 0;
	errors = 0U;
	needed = 0U;
	layout_count = 0U;
	irq = spin_lock_irqsave(&device->lock);

	if (!device->opened || !device->carrier) {
		error = ENETDOWN;
	} else {
		/* Names the lengths of the data descriptors, none longer than the controller's buffer allows. */
		error = intel_gbe_tx_tso_layout((uint32_t)headers, frag_lengths, packet->frag_count,
		    device->tx_fifo_limit, lengths, &layout_count);
		if (error != 0)
			error = EOPNOTSUPP;
	}

	/* The ring is made ready for the frame when the layout was accepted. */
	if (error == 0) {
		/* Frees what the controller finished only when the ring looks half full, as a single frame does. */
		used = intel_gbe_ring_used(device->tx_producer, device->tx_consumer);
		if (used >= INTEL_GBE_TX_COUNT / 2U)
			errors = reclaim_tx(device);

		/* Refuses the frame when the ring has no room for the context and the data descriptors and one more. */
		needed = 1U + layout_count;
		room = intel_gbe_ring_free(device->tx_producer, device->tx_consumer, INTEL_GBE_TX_COUNT);
		if (room <= needed)
			error = ENOBUFS;
	}

	/* The frame is written into the ring when it has room. */
	if (error == 0) {
		/* The context, in the first slot. */
		first = intel_gbe_ring_slot(device->tx_producer, INTEL_GBE_TX_COUNT);
		descriptor = &device->tx_ring[first];
		descriptor->word0 = context[0];
		descriptor->word1 = context[1];
		descriptor->word2 = context[2];
		descriptor->word3 = context[3];

		/* The copy of the headers and the first four bytes of the payload, in the next slot's bounce buffer. */
		header_slot = intel_gbe_ring_slot(device->tx_producer + 1U, INTEL_GBE_TX_COUNT);
		buffer = (uint8_t *)device->tx_buffers.address + header_slot * INTEL_GBE_BUFFER_BYTES;
		kern_memcpy(buffer, packet->data, headers);
		kern_memcpy(buffer + headers, packet->frags[0].packet->storage + packet->frags[0].offset,
		    INTEL_GBE_TSO_PULL_BYTES);

		/* The IPv4 total length and header checksum the controller fills in for each segment, in the copy only. */
		buffer[ipv4_start + INTEL_GBE_IPV4_LENGTH_OFFSET] = 0U;
		buffer[ipv4_start + INTEL_GBE_IPV4_LENGTH_OFFSET + 1U] = 0U;
		buffer[ipv4_start + INTEL_GBE_IPV4_CHECKSUM_OFFSET] = 0U;
		buffer[ipv4_start + INTEL_GBE_IPV4_CHECKSUM_OFFSET + 1U] = 0U;

		/* The headers' data descriptor, pointing at the bounce copy. */
		address = device->tx_buffers.device_address + header_slot * INTEL_GBE_BUFFER_BYTES;
		descriptor = &device->tx_ring[header_slot];
		descriptor->word0 = (uint32_t)address;
		descriptor->word1 = (uint32_t)(address >> 32);
		descriptor->word2 = intel_gbe_tx_tso_data_command(lengths[0], 0);
		descriptor->word3 = intel_gbe_tx_data_options();

		/* Each fragment's data descriptor, the first one past the bytes pulled to the headers, the last the frame's end. */
		slot = header_slot;
		for (index = 0; index < packet->frag_count; index++) {
			slot = intel_gbe_ring_slot(device->tx_producer + 2U + index, INTEL_GBE_TX_COUNT);
			(void)frag_bus_address(device, &packet->frags[index], &address);
			if (index == 0U)
				address += INTEL_GBE_TSO_PULL_BYTES;

			/* Fills the descriptor of the fragment. */
			descriptor = &device->tx_ring[slot];
			descriptor->word0 = (uint32_t)address;
			descriptor->word1 = (uint32_t)(address >> 32);
			descriptor->word2 = intel_gbe_tx_tso_data_command(lengths[1U + index],
			    index + 1U == packet->frag_count);
			descriptor->word3 = intel_gbe_tx_data_options();
		}

		/* The packet, holding the fragments, stays with the last slot until the frame is sent; the frame ends there. */
		device->tx_packets[first] = NULL;
		device->tx_packets[header_slot] = NULL;
		device->tx_packets[slot] = packet;
		device->tx_last[first] = (uint16_t)slot;

		/* Counts the descriptors as handed to the controller, then moves the tail, after they are written. */
		device->tx_producer += needed;
		kern_io_write_barrier();
		tail = intel_gbe_ring_slot(device->tx_producer, INTEL_GBE_TX_COUNT);
		write32(device, INTEL_GBE_REG_TX_TAIL, tail);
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

	/* Reports a closed interface, no link, a full ring or a frame the descriptors cannot carry. */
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
	struct intel_gbe_device *device,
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
	error = drv_dma_physical_address(device->dma, physical, frag->length, INTEL_GBE_DMA_BITS, address);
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
		present = kern_boot_parameters_token_present(line, INTEL_GBE_TSO_TOKEN);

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
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000e_poll, e1000_clean_tx_irq, e1000_clean_rx_irq).
 */
static unsigned
intel_gbe_poll(
	struct net_device *net,
	unsigned budget)
{
	struct intel_gbe_device *device;
	struct packet_buf *done;
	unsigned long irq;
	unsigned errors;
	unsigned count;

	/* Frees what the controller has sent, while the interface is open. */
	device = net->driver_data;
	errors = 0U;
	irq = spin_lock_irqsave(&device->lock);

	if (device->opened)
		errors = reclaim_tx(device);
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
	 * interrupts still masked, and a closed interface stays quiet.
	 */
	irq = spin_lock_irqsave(&device->lock);

	if (device->opened && count < budget)
		write32(device, INTEL_GBE_REG_INTERRUPT_MASK_SET, INTEL_GBE_INTERRUPTS_RUNNING);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Reports the frames received, dropped ones included. */
	return count;
}

/*
 * Resets the controller, sets the MAC and the PHY up, hands the rings to
 * the controller and starts the receiver, the transmitter and the
 * interrupts.  The caller holds the transition mutex and the interface is
 * closed.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000e_reset, e1000_configure, e1000e_get_hw_control); FreeBSD
 * 15.0-RELEASE-p12 sys/dev/e1000/if_em.c (em_if_init).
 */
static int
start_interface(
	struct intel_gbe_device *device)
{
	unsigned long irq;
	int reachable;
	int error;

	/* Brings the I219's PHY back if it no longer answers, as after a sleep or another system's use. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH) {
		reachable = 0;
		error = take_phy(device);
		if (error == 0) {
			reachable = pch_phy_reachable(device);
			give_phy(device);
		}

		/* Prepares the PHY again when it did not answer or could not be held. */
		if (!reachable) {
			error = pch_prepare_phy(device);
			if (error != 0)
				kern_logf("intel-gbe: %s PHY unreachable at open (%d)\n", device->name, error);
		}
	}

	/* Empties the I219's rings if the hardware asks. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH)
		pch_flush_rings(device);

	/* Resets the controller. */
	error = reset_controller(device);
	if (error != 0) {
		kern_logf("intel-gbe: %s reset at open failed (%d)\n", device->name, error);
		return error;
	}

	/* The reset finished, so the controller no longer reads the packets a failed close left on the ring. */
	free_held_packets(device);

	/* Tells the firmware a driver owns the port. */
	set32(device, INTEL_GBE_REG_EXTENDED_CONTROL, INTEL_GBE_EXTENDED_DRIVER_LOADED);
	write32(device, INTEL_GBE_REG_WAKE_CONTROL, 0U);

	/* Sets the kind's fixed bits, the station address and the multicast table. */
	set_fixed_bits(device);
	set_addresses(device);

	/* Sets the link up and starts the autonegotiation; a PHY that does not answer is reported and the rings start anyway. */
	error = set_up_link(device);
	if (error != 0)
		kern_logf("intel-gbe: %s PHY set-up failed (%d)\n", device->name, error);

	/* Empties both rings and tells the controller where they are. */
	prepare_rings(device);
	configure_rings(device);

	/* Lets the controller reach the rings and the buffers. */
	error = drv_pci_device_set_bus_master(device->pci, true);
	if (error != 0) {
		kern_logf("intel-gbe: %s bus mastering unavailable (%d)\n", device->name, error);
		(void)reset_controller(device);
		return error;
	}

	/* Starts the transmitter and the receiver, and gives the receive ring to the controller. */
	irq = spin_lock_irqsave(&device->lock);

	set32(device, INTEL_GBE_REG_TX_CONTROL, INTEL_GBE_TX_ENABLE);
	set32(device, INTEL_GBE_REG_RX_CONTROL, INTEL_GBE_RX_ENABLE);
	write32(device, INTEL_GBE_REG_RX_TAIL, INTEL_GBE_RX_COUNT - 1U);

	/* Clears what is pending and opens the receive interrupts. */
	(void)read32(device, INTEL_GBE_REG_INTERRUPT_CAUSE);
	write32(device, INTEL_GBE_REG_INTERRUPT_MASK_SET, INTEL_GBE_INTERRUPTS_RUNNING);

	/* The transmit packet buffer the reset left, which bounds a TSO frame's data descriptors; the I219 has none. */
	device->tx_fifo_limit = 0U;
	if (device->chip->kind == INTEL_GBE_KIND_82574)
		device->tx_fifo_limit = intel_gbe_tx_fifo_limit(read32(device, INTEL_GBE_REG_PACKET_BUFFER));

	/* Marks the interface open: from here the transmit path, the interrupt handler and the poll work on the rings. */
	device->opened = 1U;
	device->rings_given = 1U;

	/* The fresh transmit ring starts at its first descriptor, so a stall is judged from there. */
	device->stall_consumer = 0U;
	device->stall_checks = 0U;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Succeeded: the interface runs. */
	return 0;
}

/*
 * Stops the interface: the interrupts masked, the receiver and the
 * transmitter stopped, the controller reset and off the bus' memory, the
 * firmware told the driver let the port go, and the packets the transmit
 * ring held freed.  The caller holds the transition mutex.
 *
 * A controller whose reset fails may still read the packets it was given
 * in place, so they are left where they are and the failure is reported;
 * the next start resets the controller again and the ring is then
 * rebuilt.
 */
static int
stop_interface(
	struct intel_gbe_device *device)
{
	unsigned long irq;
	int error;

	/* Closes the producers' gate and masks the interrupts. */
	irq = spin_lock_irqsave(&device->lock);

	device->opened = 0U;
	write32(device, INTEL_GBE_REG_INTERRUPT_MASK_CLEAR, INTEL_GBE_INTERRUPTS_ALL);

	spin_unlock_irqrestore(&device->lock, irq);

	/* Stops the receiver and the transmitter and gives the transfers in flight time to end. */
	clear32(device, INTEL_GBE_REG_RX_CONTROL, INTEL_GBE_RX_ENABLE);
	clear32(device, INTEL_GBE_REG_TX_CONTROL, INTEL_GBE_TX_ENABLE);
	flush_writes(device);
	pause_us(INTEL_GBE_STOP_SETTLE_US);

	/* Empties the I219's rings if the hardware asks. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH)
		pch_flush_rings(device);

	/* Resets the controller. */
	error = reset_controller(device);
	if (error != 0) {
		kern_logf("intel-gbe: %s reset at close failed (%d)\n", device->name, error);
		return error;
	}

	/* Takes the controller off the bus' memory and tells the firmware the driver let the port go. */
	(void)drv_pci_device_set_bus_master(device->pci, false);
	clear32(device, INTEL_GBE_REG_EXTENDED_CONTROL, INTEL_GBE_EXTENDED_DRIVER_LOADED);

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
	struct intel_gbe_device *device)
{
	struct packet_buf *done;
	unsigned long irq;
	unsigned slot;

	/* Takes the packets the descriptors still held. */
	irq = spin_lock_irqsave(&device->lock);

	/* Puts each packet still held in place on the list to free. */
	for (slot = 0; slot < INTEL_GBE_TX_COUNT; slot++) {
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
 * Sets the bits the reference drivers fix after every reset, for the kind:
 * the extended control, the transmit ring controls and arbitration, the
 * PCI Express control (82574), the NFS filter, the buffer ECC, the snooped
 * DMA and the beacon duration (I219), and the transmit ring write-back.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/82571.c
 * (e1000_initialize_hw_bits_82571, e1000_init_hw_82571) and ich8lan.c
 * (e1000_initialize_hw_bits_ich8lan, e1000_init_hw_ich8lan,
 * e1000_check_for_copper_link_ich8lan for the beacon duration); FreeBSD
 * 15.0-RELEASE-p12 sys/dev/e1000/e1000_82571.c and e1000_ich8lan.c (the
 * same functions).
 */
static void
set_fixed_bits(
	struct intel_gbe_device *device)
{
	/* Both kinds set the descriptor count bit of the two transmit ring controls. */
	set32(device, INTEL_GBE_REG_TX_RING_CONTROL_0, INTEL_GBE_TX_RING_COUNT_DESCRIPTORS);
	set32(device, INTEL_GBE_REG_TX_RING_CONTROL_1, INTEL_GBE_TX_RING_COUNT_DESCRIPTORS);

	/* The rest differs by kind. */
	if (device->chip->kind == INTEL_GBE_KIND_82574) {
		set_fixed_bits_82574(device);
	} else {
		set_fixed_bits_pch(device);
	}
}

/* Sets the 82574's arbitration, device and extended control, PCI Express control and transmit ring bits. */
static void
set_fixed_bits_82574(
	struct intel_gbe_device *device)
{
	uint32_t value;

	/* The arbitration, the device control, the extended control and the PCI Express control bits. */
	value = read32(device, INTEL_GBE_REG_TX_ARBITRATION_0);
	value &= ~INTEL_GBE_ARBITRATION_82574_CLEAR;
	value |= INTEL_GBE_ARBITRATION_82574_SET;
	write32(device, INTEL_GBE_REG_TX_ARBITRATION_0, value);
	clear32(device, INTEL_GBE_REG_CONTROL, INTEL_GBE_CONTROL_82574_BIT_29);
	value = read32(device, INTEL_GBE_REG_EXTENDED_CONTROL);
	value &= ~INTEL_GBE_EXTENDED_BIT_23;
	value |= INTEL_GBE_EXTENDED_BIT_22;
	write32(device, INTEL_GBE_REG_EXTENDED_CONTROL, value);
	set32(device, INTEL_GBE_REG_PCIE_CONTROL, INTEL_GBE_PCIE_BIT_22 | INTEL_GBE_PCIE_L1_WITHOUT_L0S);
	set32(device, INTEL_GBE_REG_PCIE_CONTROL_2, INTEL_GBE_PCIE_2_BIT_0);

	/* The transmit ring writes each descriptor's status back at once. */
	value = read32(device, INTEL_GBE_REG_TX_RING_CONTROL_0);
	value &= ~INTEL_GBE_TX_RING_WRITE_BACK_MASK;
	value |= INTEL_GBE_TX_RING_WRITE_BACK_ONE | INTEL_GBE_TX_RING_COUNT_DESCRIPTORS;
	write32(device, INTEL_GBE_REG_TX_RING_CONTROL_0, value);

	/* The second queue's control mirrors the first, an errata of the family. */
	write32(device, INTEL_GBE_REG_TX_RING_CONTROL_1, value);
}

/* Sets the I219's extended control, arbitration, filter, ECC, snoop, beacon and transmit ring bits. */
static void
set_fixed_bits_pch(
	struct intel_gbe_device *device)
{
	uint32_t value;
	uint32_t transmit;

	/* The I219's extended control: bit 22, the PHY's low power at D3, and relaxed ordering off. */
	set32(device,
	      INTEL_GBE_REG_EXTENDED_CONTROL,
	      INTEL_GBE_EXTENDED_BIT_22 | INTEL_GBE_EXTENDED_PHY_POWER_DOWN | INTEL_GBE_EXTENDED_NO_RELAXED_ORDER);

	/* Its arbitration bits, the second's bit 28 following the multiple request bit. */
	set32(device, INTEL_GBE_REG_TX_ARBITRATION_0, INTEL_GBE_ARBITRATION_PCH_0);
	value = read32(device, INTEL_GBE_REG_TX_ARBITRATION_1);
	transmit = read32(device, INTEL_GBE_REG_TX_CONTROL);
	if ((transmit & INTEL_GBE_TX_MULTIPLE_REQUESTS) != 0U) {
		value &= ~INTEL_GBE_ARBITRATION_PCH_1_BIT_28;
	} else {
		value |= INTEL_GBE_ARBITRATION_PCH_1_BIT_28;
	}

	/* The second's fixed bits, whatever the multiple request bit says. */
	value |= INTEL_GBE_ARBITRATION_PCH_1;
	write32(device, INTEL_GBE_REG_TX_ARBITRATION_1, value);

	/* NFS filtering off, the packet buffer's ECC on, the DMA snooped, the beacon at 8 us. */
	set32(device, INTEL_GBE_REG_RX_FILTER_CONTROL, INTEL_GBE_RX_FILTER_NO_NFS);
	set32(device, INTEL_GBE_REG_PCH_BUFFER_ECC, INTEL_GBE_PCH_BUFFER_ECC_ENABLE);
	clear32(device, INTEL_GBE_REG_PCIE_CONTROL, INTEL_GBE_PCIE_NO_SNOOP);
	value = read32(device, INTEL_GBE_REG_PCH_BEACON);
	value &= ~INTEL_GBE_PCH_BEACON_MASK;
	value |= INTEL_GBE_PCH_BEACON_8_US;
	write32(device, INTEL_GBE_REG_PCH_BEACON, value);

	/* Both transmit rings write each status back at once and prefetch up to 31 descriptors. */
	value = read32(device, INTEL_GBE_REG_TX_RING_CONTROL_0);
	value = (value & ~INTEL_GBE_TX_RING_WRITE_BACK_MASK) | INTEL_GBE_TX_RING_WRITE_BACK_ONE;
	value = (value & ~INTEL_GBE_TX_RING_PREFETCH_MASK) | INTEL_GBE_TX_RING_PREFETCH_31;
	write32(device, INTEL_GBE_REG_TX_RING_CONTROL_0, value);
	value = read32(device, INTEL_GBE_REG_TX_RING_CONTROL_1);
	value = (value & ~INTEL_GBE_TX_RING_WRITE_BACK_MASK) | INTEL_GBE_TX_RING_WRITE_BACK_ONE;
	value = (value & ~INTEL_GBE_TX_RING_PREFETCH_MASK) | INTEL_GBE_TX_RING_PREFETCH_31;
	write32(device, INTEL_GBE_REG_TX_RING_CONTROL_1, value);
}

/*
 * Writes the station address into the first receive address, marked
 * valid, and empties the multicast table; the receiver takes every
 * multicast frame instead.  The I219's shared addresses, which the ME may
 * own, are left alone.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/mac.c
 * (e1000e_init_rx_addrs, e1000e_rar_set_generic).
 */
static void
set_addresses(
	struct intel_gbe_device *device)
{
	uint32_t low;
	uint32_t high;
	unsigned index;

	/* Writes the address, the low word first and the high word with the valid bit last. */
	low = (uint32_t)device->mac[0] |
	      ((uint32_t)device->mac[1] << 8) |
	      ((uint32_t)device->mac[2] << 16) |
	      ((uint32_t)device->mac[3] << 24);
	high = (uint32_t)device->mac[4] | ((uint32_t)device->mac[5] << 8) | INTEL_GBE_ADDRESS_VALID;
	write32(device, INTEL_GBE_REG_RX_ADDRESS_LOW, low);
	flush_writes(device);
	write32(device, INTEL_GBE_REG_RX_ADDRESS_HIGH, high);
	flush_writes(device);

	/* Clears every word of the multicast table. */
	for (index = 0; index < device->chip->multicast_words; index++)
		write32(device, INTEL_GBE_REG_MULTICAST_TABLE + index * 4U, 0U);
}

/*
 * Sets the link up: the MAC told the link is up with speed and duplex from
 * the PHY, the I219's PHY set to assert carrier on transmit, downshift and
 * pick MDI or MDI-X itself, Energy Efficient Ethernet not advertised, the
 * 82574's pause frame recognition, and the PHY advertising every speed and
 * both pause bits, its autonegotiation restarted.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_setup_copper_link_pch_lpt), phy.c (e1000_copper_link_setup_82577,
 * e1000_phy_setup_autoneg, e1000_copper_link_autoneg), mac.c
 * (e1000e_setup_link_generic), netdev.c (e1000e_reset, the EEE
 * advertisement); FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_phy.c (the
 * same functions).
 */
static int
set_up_link(
	struct intel_gbe_device *device)
{
	uint32_t control;
	int error;

	/* Tells the MAC the link is up and lets the PHY decide the speed and duplex. */
	control = read32(device, INTEL_GBE_REG_CONTROL);
	control |= INTEL_GBE_CONTROL_SET_LINK_UP;
	control &= ~(INTEL_GBE_CONTROL_FORCE_SPEED | INTEL_GBE_CONTROL_FORCE_DUPLEX);
	control &= ~(INTEL_GBE_CONTROL_RX_PAUSE | INTEL_GBE_CONTROL_TX_PAUSE);
	write32(device, INTEL_GBE_REG_CONTROL, control);

	/* The 82574 recognises pause frames by their address and type. */
	if (device->chip->kind == INTEL_GBE_KIND_82574) {
		write32(device, INTEL_GBE_REG_PAUSE_ADDRESS_LOW, INTEL_GBE_PAUSE_ADDRESS_LOW);
		write32(device, INTEL_GBE_REG_PAUSE_ADDRESS_HIGH, INTEL_GBE_PAUSE_ADDRESS_HIGH);
		write32(device, INTEL_GBE_REG_PAUSE_TYPE, INTEL_GBE_PAUSE_TYPE);
	}

	/* Holds the PHY for its set-up. */
	error = take_phy(device);
	if (error != 0)
		return error;

	/* The I219's copper settings and no Energy Efficient Ethernet. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH) {
		error = phy_modify(device,
				   INTEL_GBE_PHY_COPPER_CONFIG,
				   0U,
				   INTEL_GBE_PHY_CARRIER_ON_TX | INTEL_GBE_PHY_DOWNSHIFT);
		if (error == 0) {
			error = phy_modify(device,
					   INTEL_GBE_PHY_CONTROL_2,
					   INTEL_GBE_PHY_MDIX_MASK,
					   INTEL_GBE_PHY_MDIX_AUTO);
		}

		/* No Energy Efficient Ethernet is advertised. */
		if (error == 0)
			error = emi_write(device, INTEL_GBE_EMI_EEE_ADVERTISE, 0U);
	}

	/* Advertises 10 and 100 Mbit/s in both duplexes with both pause bits, and 1000 Mbit/s full duplex. */
	if (error == 0)
		error = phy_write(device, INTEL_GBE_MII_ADVERTISE, INTEL_GBE_MII_ADVERTISE_ALL);
	if (error == 0)
		error = phy_modify(device, INTEL_GBE_MII_1000_CONTROL, INTEL_GBE_MII_1000_BOTH, INTEL_GBE_MII_1000_FULL);

	/* Powers the PHY up and restarts the autonegotiation with the new advertisement. */
	if (error == 0) {
		error = phy_modify(device,
				   INTEL_GBE_MII_CONTROL,
				   INTEL_GBE_MII_POWER_DOWN | INTEL_GBE_MII_ISOLATE,
				   INTEL_GBE_MII_AUTONEG_ENABLE | INTEL_GBE_MII_AUTONEG_RESTART);
	}

	/* Lets the PHY go. */
	give_phy(device);

	/* Reports a PHY that did not take its set-up. */
	if (error != 0)
		return error;

	/* Succeeded: the PHY negotiates the link. */
	return 0;
}

/* Gives every descriptor back to the CPU, empty, and arms the receive ring. */
static void
prepare_rings(
	struct intel_gbe_device *device)
{
	unsigned slot;

	/* Takes every descriptor back. */
	kern_memset(device->tx_ring, 0, INTEL_GBE_TX_COUNT * INTEL_GBE_DESCRIPTOR_BYTES);
	kern_memset(device->rx_ring, 0, INTEL_GBE_RX_COUNT * INTEL_GBE_DESCRIPTOR_BYTES);

	/* Starts both rings at their first descriptor. */
	device->tx_producer = 0U;
	device->tx_consumer = 0U;
	device->rx_consumer = 0U;

	/* Points every receive descriptor at its buffer. */
	for (slot = 0; slot < INTEL_GBE_RX_COUNT; slot++)
		arm_rx_slot(device, slot);

	/* Makes the descriptors visible before the controller is told where they are. */
	kern_io_write_barrier();
}

/*
 * Points one receive descriptor at its buffer with an empty status: the
 * write-back of the extended format puts its own words over the address,
 * so the address is written again each time.
 */
static void
arm_rx_slot(
	struct intel_gbe_device *device,
	unsigned slot)
{
	struct intel_gbe_descriptor *descriptor;
	uint64_t address;

	/* Points the descriptor at the slot's buffer and clears what the controller wrote back. */
	descriptor = &device->rx_ring[slot];
	address = device->rx_buffers.device_address + slot * INTEL_GBE_BUFFER_BYTES;
	descriptor->word0 = (uint32_t)address;
	descriptor->word1 = (uint32_t)(address >> 32);
	descriptor->word2 = 0U;
	descriptor->word3 = 0U;
}

/*
 * Tells the controller where the rings are and sets the transmitter and
 * the receiver up around them, without starting them: the transmit
 * control, no transmit interrupt delays, the I219's transmit errata, the
 * receive control and checksum offload, no receive delays and the
 * interrupt throttle, and on the I219 with a pin interrupt the clocks the
 * pin needs.  The caller holds the transition mutex.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_configure_tx, e1000_setup_rctl, e1000_configure_rx, e1000e_reset
 * for the clocks of a pin interrupt); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/if_em.c (em_initialize_transmit_unit,
 * em_initialize_receive_unit).
 */
static void
configure_rings(
	struct intel_gbe_device *device)
{
	uint32_t value;

	/* The transmit ring's address, length, head and tail, and no interrupt delay. */
	write32(device, INTEL_GBE_REG_TX_RING_LOW, (uint32_t)device->tx_ring_address);
	write32(device, INTEL_GBE_REG_TX_RING_HIGH, (uint32_t)(device->tx_ring_address >> 32));
	write32(device, INTEL_GBE_REG_TX_RING_LENGTH, INTEL_GBE_TX_COUNT * INTEL_GBE_DESCRIPTOR_BYTES);
	write32(device, INTEL_GBE_REG_TX_HEAD, 0U);
	write32(device, INTEL_GBE_REG_TX_TAIL, 0U);
	write32(device, INTEL_GBE_REG_TX_DELAY, 0U);
	write32(device, INTEL_GBE_REG_TX_ABSOLUTE_DELAY, 0U);

	/* The transmit control, still disabled: pad short frames, retransmit late collisions, the reset's multiple request bit kept. */
	value = read32(device, INTEL_GBE_REG_TX_CONTROL);
	value &= ~(INTEL_GBE_TX_ENABLE | INTEL_GBE_TX_COLLISION_FIELDS);
	value |= INTEL_GBE_TX_PAD_SHORT | INTEL_GBE_TX_LATE_RETRANSMIT | INTEL_GBE_TX_COLLISIONS;
	write32(device, INTEL_GBE_REG_TX_CONTROL, value);

	/* The I219's errata: the IOSF bit against data corruption and two outstanding requests against a hang. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH) {
		set32(device, INTEL_GBE_REG_PCH_IOSF_CONTROL, INTEL_GBE_PCH_IOSF_ERRATA);
		value = read32(device, INTEL_GBE_REG_TX_ARBITRATION_0);
		value &= ~INTEL_GBE_ARBITRATION_REQUESTS_MASK;
		value |= INTEL_GBE_ARBITRATION_REQUESTS_TWO;
		write32(device, INTEL_GBE_REG_TX_ARBITRATION_0, value);
	}

	/* The receive delays off and the interrupt throttle. */
	write32(device, INTEL_GBE_REG_RX_DELAY, 0U);
	write32(device, INTEL_GBE_REG_RX_ABSOLUTE_DELAY, 0U);
	write32(device, INTEL_GBE_REG_INTERRUPT_THROTTLE, INTEL_GBE_INTERRUPT_INTERVAL);

	/* The receive ring's address, length, head and tail. */
	write32(device, INTEL_GBE_REG_RX_RING_LOW, (uint32_t)device->rx_ring_address);
	write32(device, INTEL_GBE_REG_RX_RING_HIGH, (uint32_t)(device->rx_ring_address >> 32));
	write32(device, INTEL_GBE_REG_RX_RING_LENGTH, INTEL_GBE_RX_COUNT * INTEL_GBE_DESCRIPTOR_BYTES);
	write32(device, INTEL_GBE_REG_RX_HEAD, 0U);
	write32(device, INTEL_GBE_REG_RX_TAIL, 0U);

	/* The receive checksums of the IPv4 header and of TCP and UDP, with the packet checksum in the descriptor. */
	value = read32(device, INTEL_GBE_REG_RX_CHECKSUM);
	value &= ~INTEL_GBE_RX_CHECKSUM_NO_PACKET_SUM;
	value |= INTEL_GBE_RX_CHECKSUM_IPV4 | INTEL_GBE_RX_CHECKSUM_L4;
	write32(device, INTEL_GBE_REG_RX_CHECKSUM, value);

	/* Receive descriptors of the extended format. */
	set32(device, INTEL_GBE_REG_RX_FILTER_CONTROL, INTEL_GBE_RX_FILTER_EXTENDED);

	/*
	 * The receive control, still disabled: broadcast and every multicast
	 * frame, 2048-byte buffers of one descriptor each, the frame check
	 * sequence stripped.
	 */
	write32(device,
		INTEL_GBE_REG_RX_CONTROL,
		INTEL_GBE_RX_BROADCAST | INTEL_GBE_RX_ALL_MULTICAST | INTEL_GBE_RX_STRIP_FCS);

	/* The I219 with a pin interrupt keeps the side and sideband clocks running. */
	if (device->chip->kind == INTEL_GBE_KIND_PCH && device->irq.type == DRV_PCI_IRQ_INTX) {
		set32(device, INTEL_GBE_REG_PCH_CLOCK_CONTROL, INTEL_GBE_PCH_SIDE_CLOCK_UNGATE);
		set32(device, INTEL_GBE_REG_PCH_SIDEBAND_CLOCK, INTEL_GBE_PCH_SIDEBAND_NO_GATE);
	}
}

/*
 * Moves the transmit consumer past every frame the controller has
 * finished.  The caller holds the lock.
 *
 * Reports how many of them failed on the wire.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_clean_tx_irq, the end of a frame found from its first
 * descriptor).
 */
static unsigned
reclaim_tx(
	struct intel_gbe_device *device)
{
	struct packet_buf *packet;
	uint32_t status;
	unsigned errors;
	unsigned first;
	unsigned last;
	unsigned count;
	unsigned index;
	int done;
	int failed;

	/* Walks the ring from the oldest frame on it. */
	errors = 0U;
	while (device->tx_consumer != device->tx_producer) {
		/* Stops at the first frame whose last descriptor the controller has not written back. */
		first = intel_gbe_ring_slot(device->tx_consumer, INTEL_GBE_TX_COUNT);
		last = device->tx_last[first];
		status = device->tx_ring[last].word3;
		done = intel_gbe_tx_done(status);
		if (!done)
			break;

		/* Counts a frame the MAC reported as failed, reading the status after the write-back. */
		kern_io_read_barrier();
		failed = intel_gbe_tx_failed(status);
		if (failed)
			errors++;

		/* Puts the packet the frame held on the list to free. */
		packet = device->tx_packets[last];
		if (packet != NULL) {
			device->tx_packets[last] = NULL;
			packet->next = device->tx_done;
			device->tx_done = packet;
		}

		/* Clears the frame's descriptors and moves the consumer past them. */
		count = ((last + INTEL_GBE_TX_COUNT - first) & (INTEL_GBE_TX_COUNT - 1U)) + 1U;
		for (index = 0; index < count; index++)
			device->tx_ring[(first + index) & (INTEL_GBE_TX_COUNT - 1U)].word3 = 0U;
		device->tx_consumer += count;
	}

	/* Reports the failed frames. */
	return errors;
}

/*
 * Copies up to the budget's received frames into packets, gives their
 * descriptors back, moves the receive tail, and passes the packets to the
 * stack.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_clean_rx_irq, e1000_alloc_rx_buffers and the tail write);
 * FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/em_txrx.c (em_isc_rxd_pkt_get).
 */
static unsigned
receive_frames(
	struct net_device *net,
	unsigned budget)
{
	struct intel_gbe_device *device;
	struct intel_gbe_descriptor *descriptor;
	struct packet_buf *packet;
	unsigned long irq;
	uint32_t status;
	uint32_t info;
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

		/* Looks at the oldest descriptor; a closed ring or one not yet written ends the batch. */
		slot = intel_gbe_ring_slot(device->rx_consumer, INTEL_GBE_RX_COUNT);
		descriptor = &device->rx_ring[slot];
		status = descriptor->word2;
		verdict = INTEL_GBE_RX_EMPTY;
		length = 0U;
		if (device->opened) {
			/* Reads the length and the buffer only after the write-back that set the status. */
			kern_io_read_barrier();
			info = descriptor->word3;
			verdict = intel_gbe_rx_frame(status, info, INTEL_GBE_FRAME_MAX, &length);
		}

		/* A ring with nothing written back is empty. */
		if (verdict == INTEL_GBE_RX_EMPTY)
			empty = 1;

		/* Takes the frame the controller wrote back. */
		if (!empty) {
			/* Copies a whole good frame into a packet; anything else is counted. */
			if (verdict == INTEL_GBE_RX_FRAME) {
				/* Without a packet the frame is dropped. */
				payload = NULL;
				packet = packet_buf_alloc_for(PACKET_BUF_DEFAULT_HEADROOM,
							      length,
							      PACKET_BUF_ALLOC_RECEIVE,
							      &alloc_error);
				if (packet != NULL)
					payload = packet_buf_append(packet, length);
				if (payload != NULL) {
					kern_memcpy(payload,
						    (uint8_t *)device->rx_buffers.address + slot * INTEL_GBE_BUFFER_BYTES,
						    length);
					packet->flags |= intel_gbe_rx_checksum_flags(status);
					valid = 1;
				}
			} else {
				/* A damaged frame, one split across buffers, or of a size the stack does not take. */
				net->rx_errors++;
			}

			/* Counts a frame dropped for want of a packet or for an error. */
			if (!valid)
				net->rx_dropped++;

			/*
			 * Gives the descriptor back and moves the tail onto it: the
			 * controller fills up to the descriptor before the tail.
			 */
			arm_rx_slot(device, slot);
			device->rx_consumer++;
			kern_io_write_barrier();
			write32(device, INTEL_GBE_REG_RX_TAIL, slot);
		}

		spin_unlock_irqrestore(&device->lock, irq);

		/* Ends the batch at an empty ring. */
		if (empty)
			break;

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

/* Takes the list of finished packets.  The caller holds the lock. */
static struct packet_buf *
take_tx_done_locked(
	struct intel_gbe_device *device)
{
	struct packet_buf *done;

	/* Detaches the whole list. */
	done = device->tx_done;
	device->tx_done = NULL;

	/* Reports the list to free. */
	return done;
}

/*
 * Gives a list of packets the controller no longer reads (sent, or held at
 * a stop) back to the stack, outside the lock.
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

/* Starts the thread that follows the link, for the life of the system. */
static void
start_link_thread(
	struct intel_gbe_device *device)
{
	int error;

	/* Creates the thread; without it the carrier never comes up. */
	error = kthread_create(link_worker, device, SCHED_PRIORITY_DEFAULT, &device->link_thread);
	if (error != 0) {
		kern_logf("intel-gbe: %s link thread unavailable (%d)\n", device->name, error);
		return;
	}

	/* Keeps the interface for the thread, which lives as long as the system. */
	net_device_ref(device->net);

	/* Lets it run. */
	thread_start(device->link_thread);
}

/*
 * Follows the link every INTEL_GBE_LINK_MS, restarts a controller whose
 * transmit ring has stopped, and, while the interface is open, wakes the
 * network worker every INTEL_GBE_POLL_MS for anything a lost interrupt or
 * an unreported send left on the rings, for the life of the system.
 */
static void
link_worker(
	void *argument)
{
	struct intel_gbe_device *device;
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
			next_link = now + kern_ms_to_ticks(INTEL_GBE_LINK_MS);
		}

		/* Samples whether the interface is open. */
		irq = spin_lock_irqsave(&device->lock);

		opened = device->opened;

		spin_unlock_irqrestore(&device->lock, irq);

		/* Wakes the worker for the rings of an open interface. */
		if (opened)
			net_device_schedule_poll(device->net);

		/* Sleeps until the next service. */
		deadline = clock_ticks() + kern_ms_to_ticks(INTEL_GBE_POLL_MS);
		kern_thread_sleep_until(deadline);
	}
}

/*
 * Follows the link from the MAC's device status and announces a change of
 * the carrier, the speed or the duplex; also adds the frames the receiver
 * missed for want of a descriptor to the interface's drops.  The PHY is
 * read only when the status says the link came up or changed, which keeps
 * the I219's PHY (shared with the ME) mostly to the ME: the PHY's own
 * status confirms the link, and the partner's ability gives the receive
 * pause.  A link that came up gets, on the I219, the settings of its
 * speed.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_watchdog_task, e1000e_update_stats for the missed packet count),
 * ich8lan.c (e1000_check_for_copper_link_ich8lan), phy.c
 * (e1000e_phy_has_link_generic), mac.c (e1000e_get_speed_and_duplex_copper,
 * e1000e_config_fc_after_link_up).
 */
static void
check_link(
	struct intel_gbe_device *device)
{
	unsigned long irq;
	uint32_t status;
	uint32_t missed;
	uint32_t mbps;
	uint16_t partner;
	unsigned opened;
	unsigned carrier;
	unsigned full_duplex;
	unsigned carrier_changed;
	const char *duplex_name;
	const char *pause_name;
	int pause;
	int link;
	int error;

	/* Keeps the interface's state and the PHY to this look. */
	mutex_lock(&device->transition);

	/* Samples whether the interface is open, and counts the frames missed since the last look. */
	missed = 0U;
	irq = spin_lock_irqsave(&device->lock);

	opened = device->opened;
	if (opened) {
		missed = read32(device, INTEL_GBE_REG_MISSED_PACKETS);
		device->net->rx_dropped += missed;
	}

	spin_unlock_irqrestore(&device->lock, irq);

	/* Reads the link from the MAC's status of an open interface; a closed one has no carrier. */
	carrier = 0U;
	mbps = 0U;
	full_duplex = 0U;
	partner = 0U;
	if (opened) {
		status = read32(device, INTEL_GBE_REG_STATUS);
		mbps = intel_gbe_link_mbps(status);
		if (mbps != 0U)
			carrier = 1U;

		/* The duplex bit means something only with a link. */
		if (carrier && (status & INTEL_GBE_STATUS_FULL_DUPLEX) != 0U)
			full_duplex = 1U;
	}

	/* Nothing moved. */
	carrier_changed = 0U;
	if (carrier != device->carrier)
		carrier_changed = 1U;
	if (!carrier_changed &&
	    mbps == device->link_mbps &&
	    full_duplex == device->link_full_duplex) {
		mutex_unlock(&device->transition);
		return;
	}

	/* A link that came up or changed is confirmed by the PHY, which also tells the partner's pause; until then it waits. */
	if (carrier) {
		error = read_link(device, &link, &partner);
		if (error != 0 || !link) {
			mutex_unlock(&device->transition);
			return;
		}
	}

	/* Sets the receive pause and the speed's settings before frames move. */
	pause = 0;
	if (carrier) {
		pause = intel_gbe_rx_pause(partner);
		if (pause) {
			set32(device, INTEL_GBE_REG_CONTROL, INTEL_GBE_CONTROL_RX_PAUSE);
		} else {
			clear32(device, INTEL_GBE_REG_CONTROL, INTEL_GBE_CONTROL_RX_PAUSE);
		}

		/* The I219 also takes the settings its speed needs. */
		if (device->chip->kind == INTEL_GBE_KIND_PCH)
			tune_pch_link(device, mbps, (int)full_duplex);
	}

	/* Records the carrier, which the transmit path reads under the lock. */
	irq = spin_lock_irqsave(&device->lock);

	device->carrier = carrier;

	spin_unlock_irqrestore(&device->lock, irq);

	/* Records the link the next look compares with. */
	device->link_mbps = mbps;
	device->link_full_duplex = full_duplex;

	/* Lets the next change of the interface's state in. */
	mutex_unlock(&device->transition);

	/* Tells the stack the speed, and the carrier when it came or went. */
	device->net->link_mbps = mbps;
	if (carrier_changed)
		(void)net_device_set_carrier(device->net, (int)carrier);

	/* A link that went down has nothing more to tell. */
	if (!carrier) {
		kern_logf_debug(KERN_LOG_CLASS_NET, "intel-gbe: %s link down\n", device->name);
		return;
	}

	/* Names the duplex of the new link. */
	duplex_name = "half duplex";
	if (full_duplex)
		duplex_name = "full duplex";

	/* Names whether the receiver honours the partner's pause frames. */
	pause_name = "";
	if (pause)
		pause_name = ", pause rx";

	/* Tells the new link state. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"intel-gbe: %s link up %u Mbit/s %s%s\n",
		device->name,
		(unsigned)mbps,
		duplex_name,
		pause_name);
}

/*
 * Reads the PHY's link (the status register read twice, as its link bit
 * latches a loss until read) and the partner's ability.  The caller holds
 * the transition mutex.
 */
static int
read_link(
	struct intel_gbe_device *device,
	int *link,
	uint16_t *partner)
{
	uint16_t status;
	int error;

	/* Holds the PHY for the reads. */
	*link = 0;
	error = take_phy(device);
	if (error != 0)
		return error;

	/* The first read clears a latched loss, the second tells the link now. */
	error = phy_read(device, INTEL_GBE_MII_STATUS, &status);
	if (error == 0)
		error = phy_read(device, INTEL_GBE_MII_STATUS, &status);
	if (error == 0 && (status & INTEL_GBE_MII_LINK) != 0U)
		*link = 1;

	/* The partner's ability, for the pause. */
	if (error == 0 && *link)
		error = phy_read(device, INTEL_GBE_MII_PARTNER, partner);

	/* Lets the PHY go. */
	give_phy(device);

	/* Reports a PHY that did not answer. */
	if (error != 0)
		return error;

	/* Succeeded: the link is read. */
	return 0;
}

/*
 * Sets what the I219 needs for a link that came up at a speed and duplex:
 * the transmit inter-packet gap, the PHY's receive configuration, the PLL
 * clock gate, K1's clock request at gigabit, the FIFO pointer gap, the
 * beacon duration and the K1-off copy.  A PHY that does not answer is left
 * as it is; the link works without these, less well.  The caller holds the
 * transition mutex.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_check_for_copper_link_ich8lan, the pch_spt branches); FreeBSD
 * 15.0-RELEASE-p12 sys/dev/e1000/e1000_ich8lan.c
 * (e1000_check_for_copper_link_ich8lan).
 */
static void
tune_pch_link(
	struct intel_gbe_device *device,
	uint32_t mbps,
	int full_duplex)
{
	uint32_t value;
	uint32_t analog;
	uint16_t phy_value;
	uint16_t emi_value;
	uint16_t new_value;
	int error;

	/* Sets the inter-packet gap for the speed and duplex. */
	value = read32(device, INTEL_GBE_REG_TX_GAP);
	value &= ~INTEL_GBE_GAP_MASK;
	value |= intel_gbe_tx_gap(mbps, full_duplex);
	write32(device, INTEL_GBE_REG_TX_GAP, value);

	/* Holds the PHY for its settings. */
	error = take_phy(device);
	if (error == 0) {
		/* The receive configuration lowers the latency only at 10 Mbit/s half duplex. */
		emi_value = 1U;
		if (mbps == 10U && !full_duplex)
			emi_value = 0U;
		error = emi_write(device, INTEL_GBE_EMI_RX_CONFIG, emi_value);

		/* The PLL clock gate for the speed. */
		if (error == 0)
			error = phy_read(device, INTEL_GBE_PHY_PLL_GATE, &phy_value);
		if (error == 0) {
			new_value = intel_gbe_pll_gate(phy_value, mbps);
			error = phy_write(device, INTEL_GBE_PHY_PLL_GATE, new_value);
		}

		/* K1 asks for the clock at gigabit. */
		if (error == 0 && mbps == 1000U)
			error = phy_modify(device, INTEL_GBE_PHY_POWER_CONTROL, 0U, INTEL_GBE_PHY_K1_CLOCK_REQUEST);

		/* The FIFO pointer gap for the speed. */
		if (error == 0)
			error = phy_read(device, INTEL_GBE_PHY_FIFO_GAP, &phy_value);
		if (error == 0) {
			new_value = intel_gbe_fifo_gap(phy_value, mbps);
			error = phy_write(device, INTEL_GBE_PHY_FIFO_GAP, new_value);
		}

		/* Lets the PHY go. */
		give_phy(device);
	}

	/* A PHY that did not answer keeps its settings. */
	if (error != 0)
		kern_logf("intel-gbe: %s link settings not applied (%d)\n", device->name, error);

	/* The beacon duration against packet loss. */
	value = read32(device, INTEL_GBE_REG_PCH_BEACON);
	value &= ~INTEL_GBE_PCH_BEACON_MASK;
	value |= INTEL_GBE_PCH_BEACON_8_US;
	write32(device, INTEL_GBE_REG_PCH_BEACON, value);

	/* The K1-off bit follows the PCI Express analog configuration. */
	analog = read32(device, INTEL_GBE_REG_PCH_PCIE_ANALOG);
	value = read32(device, INTEL_GBE_REG_PCH_K1_OFF);
	if ((analog & INTEL_GBE_PCH_K1_OFF) != 0U) {
		value |= INTEL_GBE_PCH_K1_OFF;
	} else {
		value &= ~INTEL_GBE_PCH_K1_OFF;
	}

	/* Writes the K1-off copy back. */
	write32(device, INTEL_GBE_REG_PCH_K1_OFF, value);
}

/*
 * Judges whether the transmit ring has stopped: the oldest frame on it is
 * still with the controller after INTEL_GBE_STALL_CHECKS looks in a row
 * and the ring has not moved.  Reports whether the controller should be
 * restarted.  A controller that stalls again after INTEL_GBE_STALL_RESTARTS
 * restarts without sending a frame in between is only reported, once.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_tx_timeout, e1000_print_hw_hang).
 */
static int
check_transmit_stall(
	struct intel_gbe_device *device)
{
	unsigned long irq;
	uint32_t status;
	unsigned restart;
	unsigned give_up;
	unsigned owned;
	unsigned first;
	int done;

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
		first = intel_gbe_ring_slot(device->tx_consumer, INTEL_GBE_TX_COUNT);
		status = device->tx_ring[device->tx_last[first]].word3;
		done = intel_gbe_tx_done(status);
		if (!done)
			owned = 1U;
	}

	/* Counts the looks in a row that found it so; one that did not starts the count over. */
	if (owned)
		device->stall_checks++;
	else
		device->stall_checks = 0U;

	/* Decides whether the ring has stopped, and whether another restart is allowed. */
	if (device->stall_checks >= INTEL_GBE_STALL_CHECKS) {
		device->stall_checks = 0U;
		if (device->stall_restarts < INTEL_GBE_STALL_RESTARTS) {
			/* The restart empties the ring, so its consumer starts again from the first descriptor. */
			device->stall_restarts++;
			device->stall_consumer = 0U;
			restart = 1U;
		} else if (device->stall_restarts == INTEL_GBE_STALL_RESTARTS) {
			/* The restarts did not help; the stall is reported once and left alone. */
			device->stall_restarts++;
			give_up = 1U;
		}
	}

	spin_unlock_irqrestore(&device->lock, irq);

	/* Reports a stall the driver stops restarting. */
	if (give_up)
		kern_logf("intel-gbe: %s transmit ring stalled again, not restarting\n", device->name);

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
 * on the transmit ring, FLAG_RESTART_NOW schedules the reset task, whose
 * e1000e_reinit_locked brings the interface down, which cleans the
 * transmit ring, and up again).
 */
static int
transmit_held_without_link(
	struct intel_gbe_device *device)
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
	struct intel_gbe_device *device,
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
	kern_logf("intel-gbe: %s %s, restarting\n", device->name, reason);

	/* Stops the controller; a failure is logged where it happens and the interface stays closed. */
	error = stop_interface(device);
	if (error != 0) {
		mutex_unlock(&device->transition);
		return;
	}

	/* Starts it again from reset. */
	error = start_interface(device);
	if (error != 0)
		kern_logf("intel-gbe: %s restart failed (%d)\n", device->name, error);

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
intel_gbe_suspend(
	struct drv_pci_device *pci)
{
	struct intel_gbe_device *device;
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
 * Brings the controller back after the system's sleep: the interrupts
 * masked again, the 82574's link power management turned off again, the
 * I219's PHY made reachable again, and an interface that was open opened
 * from reset.
 *
 * Procedure referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (__e1000_resume) and ich8lan.c (e1000_resume_workarounds_pchlan, which
 * runs e1000_init_phy_workarounds_pchlan again).
 */
static int
intel_gbe_resume(
	struct drv_pci_device *pci)
{
	struct intel_gbe_device *device;
	int error;

	/* Keeps every other change of the interface's state out while this one runs. */
	device = drv_pci_device_driver_data(pci);
	mutex_lock(&device->transition);

	/* Masks the interrupts and turns the link's power management off, which the sleep may have undone. */
	mask_interrupts(device);
	disable_link_power_management(device);

	/* Brings the I219's PHY back out of its low power state. */
	error = 0;
	if (device->chip->kind == INTEL_GBE_KIND_PCH) {
		error = pch_prepare_phy(device);
		if (error != 0)
			kern_logf("intel-gbe: %s PHY unreachable after resume (%d)\n", device->name, error);
	}

	/* Opens an interface that was open when the system went to sleep. */
	if (error == 0 && device->resume_open) {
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

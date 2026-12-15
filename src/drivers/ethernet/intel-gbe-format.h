/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of the Intel gigabit Ethernet driver that need no hardware: the
 * table entry that tells the two kinds of controller apart, the 16-byte
 * receive and transmit descriptors and the words the driver builds for them
 * or reads out of the ones the controller wrote back, including those of a
 * large frame the controller cuts into frames, the MDI control
 * register's command and result, the PHY's paged register numbers, the
 * reading of the device status, the receive pause resolution, the values
 * the PCH's PHY takes when the link comes up, and the arithmetic of the
 * rings' free-running counters.
 *
 * Everything here is a pure function of its arguments, so a test can run it
 * on any host.  The including file supplies, for the checksum verdict, the
 * PACKET_BUF_RX_CSUM_IPV4 and PACKET_BUF_RX_CSUM_L4 flags of the network
 * stack's packet buffer.  The descriptors are little-endian words, which
 * the machines the driver is built for store natively.
 */

#ifndef DRIVERS_ETHERNET_INTEL_GBE_FORMAT_H
#define DRIVERS_ETHERNET_INTEL_GBE_FORMAT_H

#include <stddef.h>
#include <stdint.h>
#include <drivers/kapi/net/packet-buf.h>

/*
 * The kinds of controller: the 82574, a discrete PCI Express MAC and PHY,
 * and the I219 of a Sunrise Point PCH, whose MAC is in the chipset and whose
 * PHY sits outside it, shared with the management engine.
 */
#define INTEL_GBE_KIND_82574			1U
#define INTEL_GBE_KIND_PCH			2U

/*
 * The receive descriptors are of the extended format.  The bits of the
 * status byte of a written-back descriptor (the low byte of its third
 * word): the controller is done with the descriptor, the buffer ends a
 * frame, the controller did not look at the checksums, and it found the
 * UDP, the TCP and the IPv4 header's checksum computed.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_defines.h
 * (the receive descriptor status bits DD, EOP, IXSM, UDPCS, TCPCS, IPCS)
 * and em_txrx.c (em_isc_rxd_pkt_get, which tests them in the extended
 * descriptor's status_error word); Linux v7.2
 * drivers/net/ethernet/intel/e1000e/defines.h (E1000_RXD_STAT_DD, _EOP,
 * _IXSM, _UDPCS, _TCPCS, the same values, without the IPv4 one).
 */
#define INTEL_GBE_RX_DONE			0x01U
#define INTEL_GBE_RX_END_OF_FRAME		0x02U
#define INTEL_GBE_RX_CHECKSUM_IGNORED		0x04U
#define INTEL_GBE_RX_UDP_CHECKED		0x10U
#define INTEL_GBE_RX_TCP_CHECKED		0x20U
#define INTEL_GBE_RX_IPV4_CHECKED		0x40U

/*
 * The bits of a written-back receive descriptor's error byte (the top byte
 * of its third word): the CRC, symbol, sequence, carrier extension and data
 * errors that make the frame unusable, and the TCP or UDP and the IPv4
 * header's checksum found wrong.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_defines.h
 * (E1000_RXDEXT_STATERR_CE, _SE, _SEQ, _CXE, _TCPE, _IPE, _RXE and
 * E1000_RXDEXT_ERR_FRAME_ERR_MASK, the same bits shifted up by 24); Linux
 * v7.2 drivers/net/ethernet/intel/e1000e/defines.h (E1000_RXD_ERR_CE, _SE,
 * _SEQ, _CXE, _TCPE, _IPE, _RXE and E1000_RXD_ERR_FRAME_ERR_MASK, the same
 * values).
 */
#define INTEL_GBE_RX_FRAME_ERRORS		0x97U
#define INTEL_GBE_RX_L4_CHECKSUM_ERROR		0x20U
#define INTEL_GBE_RX_IPV4_CHECKSUM_ERROR	0x40U

/*
 * Where the fields sit in a written-back receive descriptor: the status
 * and the errors in the third word, the errors in its top byte, and the
 * frame's length in the low half of the fourth word.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_hw.h
 * (union e1000_rx_desc_extended: wb.upper.status_error, length, vlan) and
 * em_txrx.c (em_isc_rxd_pkt_get, the errors taken as staterr >> 24).
 */
#define INTEL_GBE_RX_LENGTH_MASK		0x0000ffffU
#define INTEL_GBE_RX_STATUS_MASK		0x000000ffU
#define INTEL_GBE_RX_ERRORS_SHIFT		24U
#define INTEL_GBE_RX_ERRORS_MASK		0x000000ffU

/*
 * The command bits of a transmit descriptor's third word: the buffer ends
 * the frame, the controller appends the frame check sequence, writes the
 * status back when done, and the descriptor is of the extended format.
 * The extended data descriptor also carries its type, and the context
 * descriptor says the frame is IPv4 and TCP.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_defines.h
 * (E1000_TXD_CMD_EOP, E1000_TXD_CMD_IFCS, E1000_TXD_CMD_RS,
 * E1000_TXD_CMD_DEXT, E1000_TXD_DTYP_D, E1000_TXD_CMD_IP,
 * E1000_TXD_CMD_TCP); Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (the same values).
 */
#define INTEL_GBE_TX_END_OF_FRAME		0x01000000U
#define INTEL_GBE_TX_INSERT_FCS			0x02000000U
#define INTEL_GBE_TX_REPORT_STATUS		0x08000000U
#define INTEL_GBE_TX_EXTENDED			0x20000000U
#define INTEL_GBE_TX_TYPE_DATA			0x00100000U
#define INTEL_GBE_TX_CONTEXT_IPV4		0x02000000U
#define INTEL_GBE_TX_CONTEXT_TCP		0x01000000U
#define INTEL_GBE_TX_LENGTH_MASK		0x000fffffU
#define INTEL_GBE_TX_LEGACY_LENGTH_MASK		0x0000ffffU

/*
 * The command bit that asks the controller to cut the payload of a data
 * descriptor chain into frames of the context's segment size, in both the
 * context descriptor and every data descriptor of the large frame.
 *
 * Values referenced: Linux 7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (the segmentation enable bit of the transmit command word).
 */
#define INTEL_GBE_TX_SEGMENT			0x04000000U

/*
 * The bits of a transmit descriptor's fourth word: the status the
 * controller writes back (done, excess collisions, late collision) in the
 * low byte, and in the second byte of an extended data descriptor the
 * checksums to insert, the IPv4 header's and the TCP one.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_defines.h
 * (E1000_TXD_STAT_DD, E1000_TXD_STAT_EC, E1000_TXD_STAT_LC,
 * E1000_TXD_POPTS_IXSM, E1000_TXD_POPTS_TXSM) and e1000_hw.h (the data
 * descriptor's upper word: status, popts, special); Linux v7.2
 * drivers/net/ethernet/intel/e1000e/defines.h (the same values).
 */
#define INTEL_GBE_TX_DONE			0x00000001U
#define INTEL_GBE_TX_EXCESS_COLLISIONS		0x00000002U
#define INTEL_GBE_TX_LATE_COLLISION		0x00000004U
#define INTEL_GBE_TX_OPTIONS_SHIFT		8U
#define INTEL_GBE_TX_INSERT_IPV4_CHECKSUM	0x01U
#define INTEL_GBE_TX_INSERT_TCP_CHECKSUM	0x02U

/*
 * Where the checksums sit inside the IPv4 and the TCP header.
 *
 * Values referenced: RFC 791 section 3.1 (the header checksum at byte 10);
 * RFC 9293 section 3.1 (the checksum at byte 16 of the TCP header).
 */
#define INTEL_GBE_IPV4_CHECKSUM_OFFSET		10U
#define INTEL_GBE_TCP_CHECKSUM_OFFSET		16U

/*
 * The shortest IPv4 and TCP headers, and where the IPv4 header carries its
 * total length.
 *
 * Values referenced: RFC 791 section 3.1 (the header of five words, the
 * total length at byte 2); RFC 9293 section 3.1 (the header of five words
 * without options).
 */
#define INTEL_GBE_IPV4_LENGTH_OFFSET		2U
#define INTEL_GBE_IPV4_HEADER_MIN		20U
#define INTEL_GBE_TCP_HEADER_MIN		20U

/*
 * The byte offsets a context descriptor holds in eight bits, and the end
 * of the IPv4 header in sixteen.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_hw.h
 * (struct e1000_context_desc: ipcss, ipcso, tucss, tucso of a byte each,
 * ipcse and tucse of sixteen bits).
 */
#define INTEL_GBE_CONTEXT_OFFSET_MAX		0xffU
#define INTEL_GBE_CONTEXT_END_MAX		0xffffU

/*
 * Where the fourth word of a context descriptor holds the length of all the
 * headers and the size of each frame cut from the payload, and the largest
 * value either field takes.
 *
 * Values referenced: Linux 7.2 drivers/net/ethernet/intel/e1000e/hw.h
 * (the context descriptor: status, header length of eight bits and segment
 * size of sixteen bits in its upper word).
 */
#define INTEL_GBE_CONTEXT_HEADER_SHIFT		8U
#define INTEL_GBE_CONTEXT_MSS_SHIFT		16U
#define INTEL_GBE_CONTEXT_HEADER_MAX		0xffU
#define INTEL_GBE_CONTEXT_MSS_MAX		0xffffU

/*
 * How many payload bytes the large frame's first data descriptor takes
 * from the first fragment so that the descriptor of the headers is longer
 * than the headers alone.
 *
 * Procedure referenced: Linux 7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_xmit_frame, which pulls bytes from the first fragment into the
 * header buffer when that buffer holds exactly the headers).
 */
#define INTEL_GBE_TSO_PULL_BYTES		4U

/*
 * How much of the controller's transmit packet buffer one data descriptor
 * may use.  The upper half of the packet buffer allocation register is the
 * share given to transmitting, in kilobytes; a reserve is kept back from it
 * and a cap applies to what is left.
 *
 * Procedure referenced: Linux 7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000e_reset, which derives the largest descriptor from the allocation
 * it read).
 */
#define INTEL_GBE_TX_FIFO_SHIFT			16U
#define INTEL_GBE_TX_FIFO_RESERVE		96U
#define INTEL_GBE_TX_FIFO_CAP			(24U << 10)

/*
 * How many fragments one large frame holds.  The controller is given at
 * most forty buffers for one frame; one goes to the descriptor of the
 * headers and one is left free where another driver splits the last buffer,
 * so the payload is lent in at most thirty-eight fragments.  A frame needs a
 * context descriptor, the descriptor of the headers and one for each
 * fragment: forty in all.
 *
 * Values referenced: FreeBSD 15.0-RELEASE sys/dev/e1000/if_em.h
 * (EM_MAX_SCATTER, the most buffers of one frame).
 */
#define INTEL_GBE_TSO_DMA_SEGMENTS_MAX		40U
#define INTEL_GBE_TSO_MAX_SEGMENTS		(INTEL_GBE_TSO_DMA_SEGMENTS_MAX - 2U)
#define INTEL_GBE_TSO_DESCRIPTORS_MAX		(2U + INTEL_GBE_TSO_MAX_SEGMENTS)

/*
 * The MDI control register: the data in the low half, the PHY register's
 * number and the PHY's address above it, the read and write operations, and
 * the ready and error flags the controller sets when the access ends.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_MDIC_REG_MASK, E1000_MDIC_REG_SHIFT, E1000_MDIC_PHY_SHIFT,
 * E1000_MDIC_OP_WRITE, E1000_MDIC_OP_READ, E1000_MDIC_READY,
 * E1000_MDIC_ERROR); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_defines.h (the same values).
 */
#define INTEL_GBE_MDI_DATA_MASK			0x0000ffffU
#define INTEL_GBE_MDI_REGISTER_SHIFT		16U
#define INTEL_GBE_MDI_REGISTER_MASK		0x1fU
#define INTEL_GBE_MDI_PHY_SHIFT			21U
#define INTEL_GBE_MDI_PHY_MASK			0x1fU
#define INTEL_GBE_MDI_WRITE			0x04000000U
#define INTEL_GBE_MDI_READ			0x08000000U
#define INTEL_GBE_MDI_READY			0x10000000U
#define INTEL_GBE_MDI_ERROR			0x40000000U

/* What the MDI control register says about an access. */
#define INTEL_GBE_MDI_PENDING			0
#define INTEL_GBE_MDI_DONE			1
#define INTEL_GBE_MDI_FAILED			(-1)

/*
 * The PCH's PHY registers are named by a page and a number, packed as the
 * page times 32 plus the number.  Pages from 768 up are reached at PHY
 * address 1 and the rest at address 2; page 768 is selected as page 0.  A
 * number above 15 needs the page written first, shifted left by five, to
 * the page select register 31.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/phy.c
 * (e1000_get_phy_addr_for_hv_page, __e1000_read_phy_reg_hv) and phy.h
 * (IGP01E1000_PHY_PAGE_SELECT, IGP_PAGE_SHIFT, HV_INTC_FC_PAGE_START),
 * defines.h (MAX_PHY_MULTI_PAGE_REG), ich8lan.h (PHY_REG, PHY_PAGE_SHIFT);
 * FreeBSD 15.0-RELEASE-p12 sys/dev/e1000/e1000_phy.c
 * (e1000_get_phy_addr_for_hv_page).
 */
#define INTEL_GBE_PHY_PAGE_SHIFT		5U
#define INTEL_GBE_PHY_NUMBER_MASK		0x1fU
#define INTEL_GBE_PHY_UPPER_PAGES		768U
#define INTEL_GBE_PHY_UPPER_ADDRESS		1U
#define INTEL_GBE_PHY_LOWER_ADDRESS		2U
#define INTEL_GBE_PHY_PAGE_SELECT		31U
#define INTEL_GBE_PHY_PAGED_FIRST		16U

/*
 * The device status register: full duplex, link up, and the speed in two
 * bits (10, 100 and 1000 Mbit/s).
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/defines.h
 * (E1000_STATUS_FD, E1000_STATUS_LU, E1000_STATUS_SPEED_MASK,
 * E1000_STATUS_SPEED_100, E1000_STATUS_SPEED_1000); FreeBSD
 * 15.0-RELEASE-p12 sys/dev/e1000/e1000_defines.h (the same values).
 */
#define INTEL_GBE_STATUS_FULL_DUPLEX		0x00000001U
#define INTEL_GBE_STATUS_LINK_UP		0x00000002U
#define INTEL_GBE_STATUS_SPEED_MASK		0x000000c0U
#define INTEL_GBE_STATUS_SPEED_100		0x00000040U
#define INTEL_GBE_STATUS_SPEED_1000		0x00000080U

/*
 * The pause bits of the link partner's ability register (MII register 5):
 * symmetric pause and asymmetric pause.
 *
 * Values referenced: IEEE 802.3 clause 28.2.1.2 and annex 28B (the base
 * page's PAUSE bit 10 and ASM_DIR bit 11).
 */
#define INTEL_GBE_MII_PAUSE			0x0400U
#define INTEL_GBE_MII_PAUSE_ASYMMETRIC		0x0800U

/*
 * The values the PCH's MAC and PHY take when the link comes up: the
 * transmit inter-packet gap for 10 Mbit/s half duplex, for full duplex
 * below 1000 Mbit/s and for the rest; the PLL clock gate count below and at
 * 1000 Mbit/s; and the smallest pointer gap of the PHY's FIFO at 1000
 * Mbit/s, kept in bits 11 to 2 of its register, which takes a fixed value
 * at the lower speeds.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/ich8lan.c
 * (e1000_check_for_copper_link_ich8lan: the TIPG values 0xFF, 0xC and 0x08,
 * the I217_PLL_CLOCK_GATE_REG values 0x3E8 and 0xFA, and the PHY_REG(776,
 * 20) gap 0x18 in bits 11:2 or the value 0xC023) and ich8lan.h
 * (I217_PLL_CLOCK_GATE_MASK); FreeBSD 15.0-RELEASE-p12
 * sys/dev/e1000/e1000_ich8lan.c (e1000_check_for_copper_link_ich8lan, the
 * same values).
 */
#define INTEL_GBE_GAP_10_HALF			0xffU
#define INTEL_GBE_GAP_SLOW_FULL			0x0cU
#define INTEL_GBE_GAP_DEFAULT			0x08U
#define INTEL_GBE_GAP_MASK			0x000003ffU
#define INTEL_GBE_PLL_GATE_SLOW			0x03e8U
#define INTEL_GBE_PLL_GATE_GIGABIT		0x00faU
#define INTEL_GBE_PLL_GATE_MASK			0x07ffU
#define INTEL_GBE_FIFO_GAP_SHIFT		2U
#define INTEL_GBE_FIFO_GAP_MASK			0x03ffU
#define INTEL_GBE_FIFO_GAP_MIN			0x18U
#define INTEL_GBE_FIFO_GAP_SLOW			0xc023U

/*
 * The Ethernet header, and the longest frame the interface sends and takes
 * without the frame check sequence, which the controller strips.  The
 * controller pads a frame it sends only from the shortest length it
 * accepts.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/intel/e1000e/netdev.c
 * (e1000_xmit_frame, the padding to 17 bytes with TCTL.PSP set).
 */
#define INTEL_GBE_HEADER_BYTES			14U
#define INTEL_GBE_DEFAULT_MTU			1500U
#define INTEL_GBE_FRAME_MAX			(INTEL_GBE_DEFAULT_MTU + INTEL_GBE_HEADER_BYTES)
#define INTEL_GBE_TX_SHORTEST			17U

/* What the receive verdict says about a descriptor. */
#define INTEL_GBE_RX_EMPTY			0
#define INTEL_GBE_RX_FRAME			1
#define INTEL_GBE_RX_BAD			(-1)

/*
 * One PCI identity the driver binds, with what tells its kind's steps
 * apart: the receive packet buffer in kilobytes the reset sets, the PHY's
 * address, and the words of the multicast table.
 *
 * The driver's table of these is constant and lives as long as the driver.
 */
struct intel_gbe_chip {
	uint16_t device;
	unsigned kind;
	const char *name;
	uint32_t buffer_kb;
	unsigned phy_address;
	unsigned multicast_words;
};

/*
 * One 16-byte descriptor, of either ring and of any format, as four
 * little-endian words.  The controller reads and writes it by DMA, so every
 * access goes through the volatile words.
 */
struct intel_gbe_descriptor {
	volatile uint32_t word0;
	volatile uint32_t word1;
	volatile uint32_t word2;
	volatile uint32_t word3;
};

/*
 * Finds the entry of a PCI device number in the driver's table.
 *
 * Reports the entry, or NULL when the device is not one the table lists.
 */
static __inline const struct intel_gbe_chip *
intel_gbe_chip_lookup(
	const struct intel_gbe_chip *table,
	unsigned count,
	uint16_t device)
{
	const struct intel_gbe_chip *found;
	unsigned index;

	/* Without a table nothing is known. */
	if (table == NULL)
		return NULL;

	/* Looks for the entry of the device number. */
	found = NULL;
	for (index = 0;
	     index < count;
	     index++) {
		/* The entry is the one when its device number is the one asked for. */
		if (table[index].device == device) {
			found = &table[index];
			break;
		}
	}

	/* Reports the entry, or none when the device is not one the driver knows. */
	return found;
}

/*
 * Builds the third word of a legacy transmit descriptor that carries a
 * whole frame: its length, and the commands to end the frame, append the
 * frame check sequence and write the status back.
 */
static __inline uint32_t
intel_gbe_tx_legacy_command(
	uint32_t length)
{
	uint32_t command;

	/* One buffer is one whole frame whose status is reported. */
	command = INTEL_GBE_TX_END_OF_FRAME |
		  INTEL_GBE_TX_INSERT_FCS |
		  INTEL_GBE_TX_REPORT_STATUS;

	/* Adds the length without letting it spill into the checksum offset. */
	command |= length & INTEL_GBE_TX_LEGACY_LENGTH_MASK;

	/* Reports the word to store. */
	return command;
}

/*
 * Builds the third word of an extended data descriptor that carries a whole
 * frame whose checksums the context before it describes.
 */
static __inline uint32_t
intel_gbe_tx_data_command(
	uint32_t length)
{
	uint32_t command;

	/* An extended data descriptor that is one whole frame whose status is reported. */
	command = INTEL_GBE_TX_EXTENDED |
		  INTEL_GBE_TX_TYPE_DATA |
		  INTEL_GBE_TX_END_OF_FRAME |
		  INTEL_GBE_TX_INSERT_FCS |
		  INTEL_GBE_TX_REPORT_STATUS;

	/* Adds the length without letting it spill into the type. */
	command |= length & INTEL_GBE_TX_LENGTH_MASK;

	/* Reports the word to store. */
	return command;
}

/*
 * Builds the fourth word of an extended data descriptor: insert the IPv4
 * header's and the TCP checksum.
 */
static __inline uint32_t
intel_gbe_tx_data_options(
	void)
{
	uint32_t options;

	/* Both checksums, in the options byte above the status. */
	options = (uint32_t)(INTEL_GBE_TX_INSERT_IPV4_CHECKSUM | INTEL_GBE_TX_INSERT_TCP_CHECKSUM) << INTEL_GBE_TX_OPTIONS_SHIFT;

	/* Reports the word to store. */
	return options;
}

/*
 * Builds the four words of a context descriptor for an IPv4 TCP frame: the
 * IPv4 header's start, checksum and end, the TCP header's start and
 * checksum with the sum running to the frame's end, and the command.
 * ipv4_start and tcp_start count from the frame's first byte.
 *
 * Reports 0, or -1 when an offset does not fit its field and the checksums
 * have to be computed by the caller.
 */
static __inline int
intel_gbe_tx_context(
	uint32_t ipv4_start,
	uint32_t ipv4_header_bytes,
	uint32_t tcp_start,
	uint32_t *words)
{
	uint32_t ipv4_checksum;
	uint32_t ipv4_end;
	uint32_t tcp_checksum;

	/* Works out where the two checksums go and where the IPv4 header ends. */
	ipv4_checksum = ipv4_start + INTEL_GBE_IPV4_CHECKSUM_OFFSET;
	ipv4_end = ipv4_start + ipv4_header_bytes - 1U;
	tcp_checksum = tcp_start + INTEL_GBE_TCP_CHECKSUM_OFFSET;

	/* Refuses a header too short to hold its checksum. */
	if (ipv4_header_bytes <= INTEL_GBE_IPV4_CHECKSUM_OFFSET + 1U)
		return -1;

	/* Refuses an offset beyond a byte field. */
	if (ipv4_checksum > INTEL_GBE_CONTEXT_OFFSET_MAX)
		return -1;
	if (tcp_checksum > INTEL_GBE_CONTEXT_OFFSET_MAX)
		return -1;

	/* Refuses an IPv4 header that does not end before the TCP header. */
	if (ipv4_end >= tcp_start)
		return -1;

	/* The IPv4 header: start, checksum and end. */
	words[0] = ipv4_start | (ipv4_checksum << 8) | (ipv4_end << 16);

	/* The TCP header: start and checksum, an end of 0 summing to the frame's end. */
	words[1] = tcp_start | (tcp_checksum << 8);

	/* A context of the extended format for an IPv4 TCP frame. */
	words[2] = INTEL_GBE_TX_EXTENDED | INTEL_GBE_TX_CONTEXT_IPV4 | INTEL_GBE_TX_CONTEXT_TCP;

	/* No segmentation. */
	words[3] = 0U;

	/* Succeeded: the context describes the frame. */
	return 0;
}

/*
 * Builds the four words of the context descriptor of a large IPv4 TCP
 * frame that the controller cuts into frames of mss payload bytes: where
 * the IPv4 header starts, its checksum and its end, where the TCP header
 * starts and its checksum, the command that asks for segmentation, and the
 * length of all the headers with the segment size.  The offsets count from
 * the first byte of the frame; header_bytes covers the Ethernet, IPv4 and
 * TCP headers and payload_bytes everything after them.
 *
 * Reports 0, or -1 when a value does not fit its field or the headers
 * cannot be what they claim; the words are then left alone.
 */
static __inline int
intel_gbe_tx_tso_context(
	uint32_t ipv4_start,
	uint32_t tcp_start,
	uint32_t header_bytes,
	uint32_t payload_bytes,
	uint32_t mss,
	uint32_t *words)
{
	/* Refuses headers that are longer than the length field holds. */
	if (header_bytes > INTEL_GBE_CONTEXT_HEADER_MAX)
		return -1;

	/* Refuses a TCP header that starts before the IPv4 header could end. */
	if (tcp_start < ipv4_start)
		return -1;
	if (tcp_start - ipv4_start < INTEL_GBE_IPV4_HEADER_MIN)
		return -1;

	/* Refuses headers that end before the TCP header could. */
	if (header_bytes < tcp_start)
		return -1;
	if (header_bytes - tcp_start < INTEL_GBE_TCP_HEADER_MIN)
		return -1;

	/* Refuses a checksum that sits beyond a byte field. */
	if (ipv4_start + INTEL_GBE_IPV4_CHECKSUM_OFFSET > INTEL_GBE_CONTEXT_OFFSET_MAX)
		return -1;
	if (tcp_start + INTEL_GBE_TCP_CHECKSUM_OFFSET > INTEL_GBE_CONTEXT_OFFSET_MAX)
		return -1;

	/* Refuses a segment size the field cannot name. */
	if (mss == 0U)
		return -1;
	if (mss > INTEL_GBE_CONTEXT_MSS_MAX)
		return -1;

	/* Refuses a payload that is empty or longer than the length field. */
	if (payload_bytes == 0U)
		return -1;
	if (payload_bytes > INTEL_GBE_TX_LENGTH_MASK)
		return -1;

	/* The IPv4 header: start, checksum and end, which is the byte before the TCP header. */
	words[0] = ipv4_start |
		   ((ipv4_start + INTEL_GBE_IPV4_CHECKSUM_OFFSET) << 8) |
		   ((tcp_start - 1U) << 16);

	/* The TCP header: start and checksum, an end of 0 summing to the frame's end. */
	words[1] = tcp_start | ((tcp_start + INTEL_GBE_TCP_CHECKSUM_OFFSET) << 8);

	/* A segmenting context of the extended format for an IPv4 TCP frame, with the payload's length. */
	words[2] = INTEL_GBE_TX_EXTENDED |
		   INTEL_GBE_TX_SEGMENT |
		   INTEL_GBE_TX_CONTEXT_TCP |
		   INTEL_GBE_TX_CONTEXT_IPV4 |
		   payload_bytes;

	/* The length of all the headers and the size of the frames to cut. */
	words[3] = (header_bytes << INTEL_GBE_CONTEXT_HEADER_SHIFT) |
		   (mss << INTEL_GBE_CONTEXT_MSS_SHIFT);

	/* Succeeded: the context describes the large frame. */
	return 0;
}

/*
 * Builds the third word of one extended data descriptor of a large frame:
 * the descriptor asks for segmentation and the frame check sequence, and
 * the last one ends the frame and has its status written back.  The
 * caller has checked that the length fits.
 */
static __inline uint32_t
intel_gbe_tx_tso_data_command(
	uint32_t length,
	int last)
{
	uint32_t command;

	/* A data descriptor of the extended format that takes part in the segmentation. */
	command = INTEL_GBE_TX_EXTENDED |
		  INTEL_GBE_TX_TYPE_DATA |
		  INTEL_GBE_TX_SEGMENT |
		  INTEL_GBE_TX_INSERT_FCS;

	/* Adds the length without letting it spill into the type. */
	command |= length & INTEL_GBE_TX_LENGTH_MASK;

	/* The last descriptor ends the frame and reports its status. */
	if (last != 0)
		command |= INTEL_GBE_TX_END_OF_FRAME | INTEL_GBE_TX_REPORT_STATUS;

	/* Reports the word to store. */
	return command;
}

/*
 * Works out the most bytes one data descriptor may carry from what the
 * packet buffer allocation register reads: the transmit share in
 * kilobytes, less a reserve, and never more than the cap.
 *
 * Reports 0 when the transmit share is too small to carry any frame, and
 * large frames are not to be sent.
 */
static __inline uint32_t
intel_gbe_tx_fifo_limit(
	uint32_t packet_buffer)
{
	uint32_t kilobytes;
	uint32_t bytes;
	uint32_t limit;

	/* The share given to transmitting, in kilobytes, and in bytes. */
	kilobytes = packet_buffer >> INTEL_GBE_TX_FIFO_SHIFT;
	bytes = kilobytes << 10;

	/* A share that is empty or no larger than the reserve carries nothing. */
	if (kilobytes == 0U)
		return 0U;
	if (bytes <= INTEL_GBE_TX_FIFO_RESERVE)
		return 0U;

	/* What is left of the share once the reserve is kept back, up to the cap. */
	limit = bytes - INTEL_GBE_TX_FIFO_RESERVE;
	if (limit > INTEL_GBE_TX_FIFO_CAP)
		limit = INTEL_GBE_TX_FIFO_CAP;

	/* Reports the longest descriptor. */
	return limit;
}

/*
 * Decides the lengths of the data descriptors of one large frame in the
 * order they go into the ring: the headers with the first bytes of the
 * first fragment, then what remains of the first fragment, then each
 * other fragment by itself.  count tells how many lengths were written.
 *
 * Reports 0, or -1 when a fragment is missing, empty or too short to give
 * up its first bytes, there are too many of them, or a descriptor would
 * be longer than limit; lengths and count are then left alone.
 */
static __inline int
intel_gbe_tx_tso_layout(
	uint32_t header_bytes,
	const uint32_t *frag_lengths,
	uint32_t frag_count,
	uint32_t fifo_limit,
	uint32_t *lengths,
	uint32_t *count)
{
	uint32_t i;

	/* Refuses a frame with no fragment, or with more than the controller is given buffers for. */
	if (frag_count == 0U)
		return -1;
	if (frag_count > INTEL_GBE_TSO_MAX_SEGMENTS)
		return -1;

	/* Refuses a limit that leaves no room for any descriptor. */
	if (fifo_limit == 0U)
		return -1;

	/* Refuses a first fragment that would be left empty by the bytes the headers take. */
	if (frag_lengths[0] <= INTEL_GBE_TSO_PULL_BYTES)
		return -1;

	/* Refuses headers, with the bytes they take, that exceed a descriptor. */
	if (header_bytes > fifo_limit)
		return -1;
	if (fifo_limit - header_bytes < INTEL_GBE_TSO_PULL_BYTES)
		return -1;

	/* Refuses a first fragment whose remainder exceeds a descriptor. */
	if (frag_lengths[0] - INTEL_GBE_TSO_PULL_BYTES > fifo_limit)
		return -1;

	/* Refuses any other fragment that is empty or exceeds a descriptor. */
	for (i = 1U;
	     i < frag_count;
	     i++) {
		if (frag_lengths[i] == 0U)
			return -1;
		if (frag_lengths[i] > fifo_limit)
			return -1;
	}

	/* The descriptor of the headers, which takes the first bytes of the first fragment. */
	lengths[0] = header_bytes + INTEL_GBE_TSO_PULL_BYTES;

	/* The rest of the first fragment. */
	lengths[1] = frag_lengths[0] - INTEL_GBE_TSO_PULL_BYTES;

	/* Every other fragment as it is. */
	for (i = 1U;
	     i < frag_count;
	     i++)
		lengths[1U + i] = frag_lengths[i];

	/* The headers' descriptor and one for each fragment. */
	*count = 1U + frag_count;

	/* Succeeded: the lengths are in ring order. */
	return 0;
}

/*
 * Tells whether the controller has finished with a transmit descriptor
 * whose status it was asked to report.
 */
static __inline int
intel_gbe_tx_done(
	uint32_t status)
{
	/* The done bit is set once the controller wrote the status back. */
	if ((status & INTEL_GBE_TX_DONE) != 0U)
		return 1;

	/* The controller still owns it. */
	return 0;
}

/* Tells whether a finished transmit descriptor reports a failed frame. */
static __inline int
intel_gbe_tx_failed(
	uint32_t status)
{
	/* A descriptor not yet done holds no status. */
	if ((status & INTEL_GBE_TX_DONE) == 0U)
		return 0;

	/* The frame met too many collisions or a late one and was not sent. */
	if ((status & (INTEL_GBE_TX_EXCESS_COLLISIONS | INTEL_GBE_TX_LATE_COLLISION)) != 0U)
		return 1;

	/* The frame went out. */
	return 0;
}

/*
 * Reads the verdict of a written-back receive descriptor from its third
 * and fourth words: empty while the controller has not written it, a frame
 * whose length (without the frame check sequence) is stored when it is
 * whole, good and of a size the stack takes, else bad.
 */
static __inline int
intel_gbe_rx_frame(
	uint32_t status_word,
	uint32_t info,
	uint32_t frame_max,
	uint32_t *length)
{
	uint32_t status;
	uint32_t errors;
	uint32_t bytes;

	/* Splits the words into the status, the errors and the length. */
	status = status_word & INTEL_GBE_RX_STATUS_MASK;
	errors = (status_word >> INTEL_GBE_RX_ERRORS_SHIFT) & INTEL_GBE_RX_ERRORS_MASK;
	bytes = info & INTEL_GBE_RX_LENGTH_MASK;

	/* A descriptor the controller has not written holds nothing. */
	if ((status & INTEL_GBE_RX_DONE) == 0U)
		return INTEL_GBE_RX_EMPTY;

	/* A frame longer than one buffer is not taken. */
	if ((status & INTEL_GBE_RX_END_OF_FRAME) == 0U)
		return INTEL_GBE_RX_BAD;

	/* A frame the MAC found damaged is not taken. */
	if ((errors & INTEL_GBE_RX_FRAME_ERRORS) != 0U)
		return INTEL_GBE_RX_BAD;

	/* A frame without a whole header or longer than the interface takes is not taken. */
	if (bytes < INTEL_GBE_HEADER_BYTES || bytes > frame_max)
		return INTEL_GBE_RX_BAD;

	/* Succeeded: a whole good frame of that length. */
	*length = bytes;
	return INTEL_GBE_RX_FRAME;
}

/*
 * Reads which checksums of a received frame the controller checked and
 * found right, as the packet buffer's receive flags.
 */
static __inline uint32_t
intel_gbe_rx_checksum_flags(
	uint32_t status_word)
{
	uint32_t status;
	uint32_t errors;
	uint32_t flags;

	/* Splits the word into the status and the errors. */
	status = status_word & INTEL_GBE_RX_STATUS_MASK;
	errors = (status_word >> INTEL_GBE_RX_ERRORS_SHIFT) & INTEL_GBE_RX_ERRORS_MASK;

	/* Nothing was checked when the controller says it ignored the checksums. */
	if ((status & INTEL_GBE_RX_CHECKSUM_IGNORED) != 0U)
		return 0U;

	/* The IPv4 header's checksum was computed and not found wrong. */
	flags = 0U;
	if ((status & INTEL_GBE_RX_IPV4_CHECKED) != 0U && (errors & INTEL_GBE_RX_IPV4_CHECKSUM_ERROR) == 0U)
		flags |= PACKET_BUF_RX_CSUM_IPV4;

	/* The TCP or UDP checksum was computed and not found wrong. */
	if ((status & (INTEL_GBE_RX_TCP_CHECKED | INTEL_GBE_RX_UDP_CHECKED)) != 0U &&
	    (errors & INTEL_GBE_RX_L4_CHECKSUM_ERROR) == 0U)
		flags |= PACKET_BUF_RX_CSUM_L4;

	/* Reports the flags to set on the packet. */
	return flags;
}

/*
 * Builds the MDI control word that reads a register of a PHY, or writes
 * the data to it.
 */
static __inline uint32_t
intel_gbe_mdi_command(
	int write,
	unsigned phy,
	unsigned reg,
	uint16_t data)
{
	uint32_t command;

	/* Names the register and the PHY. */
	command = ((uint32_t)(reg & INTEL_GBE_MDI_REGISTER_MASK) << INTEL_GBE_MDI_REGISTER_SHIFT) |
		  ((uint32_t)(phy & INTEL_GBE_MDI_PHY_MASK) << INTEL_GBE_MDI_PHY_SHIFT);

	/* A write carries its data; a read leaves the data field to the controller. */
	if (write) {
		command |= INTEL_GBE_MDI_WRITE;
		command |= data;
	} else {
		command |= INTEL_GBE_MDI_READ;
	}

	/* Reports the word to write. */
	return command;
}

/*
 * Reads what the MDI control register says about an access to a register:
 * still going, failed (the PHY reported an error or the register is not the
 * one asked for), or done, with the data stored.
 */
static __inline int
intel_gbe_mdi_result(
	uint32_t value,
	unsigned reg,
	uint16_t *data)
{
	unsigned returned;

	/* An access the controller has not finished has nothing to report. */
	if ((value & INTEL_GBE_MDI_READY) == 0U)
		return INTEL_GBE_MDI_PENDING;

	/* The PHY did not answer the access. */
	if ((value & INTEL_GBE_MDI_ERROR) != 0U)
		return INTEL_GBE_MDI_FAILED;

	/* An answer for another register is not this access's. */
	returned = (unsigned)((value >> INTEL_GBE_MDI_REGISTER_SHIFT) & INTEL_GBE_MDI_REGISTER_MASK);
	if (returned != (reg & INTEL_GBE_MDI_REGISTER_MASK))
		return INTEL_GBE_MDI_FAILED;

	/* Succeeded: the data of a read, or what a write left. */
	*data = (uint16_t)(value & INTEL_GBE_MDI_DATA_MASK);
	return INTEL_GBE_MDI_DONE;
}

/* Packs a page and a register number of the PCH's PHY into one name. */
static __inline uint32_t
intel_gbe_phy_register(
	uint32_t page,
	uint32_t number)
{
	uint32_t name;

	/* The page above the five bits of the number. */
	name = (page << INTEL_GBE_PHY_PAGE_SHIFT) | (number & INTEL_GBE_PHY_NUMBER_MASK);

	/* Reports the packed name. */
	return name;
}

/* Reads the page out of a packed PHY register name. */
static __inline uint32_t
intel_gbe_phy_page(
	uint32_t name)
{
	/* The bits above the number. */
	return name >> INTEL_GBE_PHY_PAGE_SHIFT;
}

/* Reads the register number out of a packed PHY register name. */
static __inline unsigned
intel_gbe_phy_number(
	uint32_t name)
{
	/* The low five bits. */
	return (unsigned)(name & INTEL_GBE_PHY_NUMBER_MASK);
}

/* Tells at which PHY address the PCH's PHY answers for a page. */
static __inline unsigned
intel_gbe_phy_address(
	uint32_t page)
{
	/* The upper pages answer at their own address. */
	if (page >= INTEL_GBE_PHY_UPPER_PAGES)
		return INTEL_GBE_PHY_UPPER_ADDRESS;

	/* The rest answer at the PHY's main address. */
	return INTEL_GBE_PHY_LOWER_ADDRESS;
}

/*
 * Tells the value to write to the page select register before a register
 * of a page is reached, or -1 when the register needs no page.
 */
static __inline int32_t
intel_gbe_phy_page_select(
	uint32_t name)
{
	uint32_t page;
	unsigned number;

	/* Reads the register number, which decides whether a page is needed. */
	number = intel_gbe_phy_number(name);

	/* Registers 0 to 15 are the same on every page. */
	if (number < INTEL_GBE_PHY_PAGED_FIRST)
		return -1;

	/* The first upper page is selected as page 0. */
	page = intel_gbe_phy_page(name);
	if (page == INTEL_GBE_PHY_UPPER_PAGES)
		page = 0U;

	/* Reports the page shifted into place. */
	return (int32_t)(page << INTEL_GBE_PHY_PAGE_SHIFT);
}

/*
 * Tells the link's speed in Mbit/s from the device status, or 0 without a
 * link.
 */
static __inline uint32_t
intel_gbe_link_mbps(
	uint32_t status)
{
	uint32_t speed;

	/* Without a link there is no speed. */
	if ((status & INTEL_GBE_STATUS_LINK_UP) == 0U)
		return 0U;

	/* Reads the speed's two bits. */
	speed = status & INTEL_GBE_STATUS_SPEED_MASK;
	if (speed == INTEL_GBE_STATUS_SPEED_1000)
		return 1000U;
	if (speed == INTEL_GBE_STATUS_SPEED_100)
		return 100U;

	/* The remaining value is 10 Mbit/s; the undefined fourth reads as gigabit. */
	if (speed == 0U)
		return 10U;
	return 1000U;
}

/*
 * Tells whether the link partner's ability lets this end, which advertises
 * both pause bits, honour the partner's pause frames.  Annex 28B gives
 * receive pause for a partner with symmetric pause, and for one with only
 * asymmetric pause.
 */
static __inline int
intel_gbe_rx_pause(
	uint16_t partner)
{
	/* A partner that pauses symmetrically sends pause frames this end obeys. */
	if ((partner & INTEL_GBE_MII_PAUSE) != 0U)
		return 1;

	/* A partner that only sends pause frames is obeyed too. */
	if ((partner & INTEL_GBE_MII_PAUSE_ASYMMETRIC) != 0U)
		return 1;

	/* No pause at all. */
	return 0;
}

/*
 * Tells the transmit inter-packet gap of the PCH's MAC for a link's speed
 * and duplex.
 */
static __inline uint32_t
intel_gbe_tx_gap(
	uint32_t mbps,
	int full_duplex)
{
	/* 10 Mbit/s half duplex collides less with the longest gap. */
	if (mbps == 10U && !full_duplex)
		return INTEL_GBE_GAP_10_HALF;

	/* Full duplex below gigabit takes a longer gap than the default. */
	if (mbps != 1000U && full_duplex)
		return INTEL_GBE_GAP_SLOW_FULL;

	/* Everything else keeps the default. */
	return INTEL_GBE_GAP_DEFAULT;
}

/*
 * Tells the PLL clock gate register's new value for a link's speed, from
 * its old value.
 */
static __inline uint16_t
intel_gbe_pll_gate(
	uint16_t old_value,
	uint32_t mbps)
{
	uint16_t value;

	/* Keeps the bits above the count. */
	value = (uint16_t)(old_value & (uint16_t)~INTEL_GBE_PLL_GATE_MASK);

	/* The lower speeds wait longer before gating the clock. */
	if (mbps == 100U || mbps == 10U) {
		value |= INTEL_GBE_PLL_GATE_SLOW;
	} else {
		value |= INTEL_GBE_PLL_GATE_GIGABIT;
	}

	/* Reports the value to write. */
	return value;
}

/*
 * Tells the FIFO pointer gap register's new value for a link's speed, from
 * its old value: at gigabit a gap below the smallest is raised to it, and
 * the lower speeds take a fixed value.
 */
static __inline uint16_t
intel_gbe_fifo_gap(
	uint16_t old_value,
	uint32_t mbps)
{
	uint16_t gap;
	uint16_t value;

	/* The lower speeds take the fixed value. */
	if (mbps != 1000U)
		return (uint16_t)INTEL_GBE_FIFO_GAP_SLOW;

	/* A gap already wide enough stays. */
	gap = (uint16_t)((old_value >> INTEL_GBE_FIFO_GAP_SHIFT) & INTEL_GBE_FIFO_GAP_MASK);
	if (gap >= INTEL_GBE_FIFO_GAP_MIN)
		return old_value;

	/* Puts the smallest gap in place of the old one. */
	value = (uint16_t)(old_value & (uint16_t)~(INTEL_GBE_FIFO_GAP_MASK << INTEL_GBE_FIFO_GAP_SHIFT));
	value |= (uint16_t)(INTEL_GBE_FIFO_GAP_MIN << INTEL_GBE_FIFO_GAP_SHIFT);

	/* Reports the value to write. */
	return value;
}

/* Turns a free-running ring counter into a slot of a ring of count descriptors. */
static __inline unsigned
intel_gbe_ring_slot(
	unsigned counter,
	unsigned count)
{
	/* The count is a power of two, so the low bits are the slot. */
	return counter & (count - 1U);
}

/* Tells how many descriptors lie between the consumer and the producer. */
static __inline unsigned
intel_gbe_ring_used(
	unsigned producer,
	unsigned consumer)
{
	/* The difference of two unsigned counters survives their wrap. */
	return producer - consumer;
}

/* Tells how many descriptors of a ring of count are free. */
static __inline unsigned
intel_gbe_ring_free(
	unsigned producer,
	unsigned consumer,
	unsigned count)
{
	unsigned used;

	/* The ring's size less the descriptors in use. */
	used = intel_gbe_ring_used(producer, consumer);
	if (used >= count)
		return 0U;

	/* Reports the free descriptors. */
	return count - used;
}

#endif

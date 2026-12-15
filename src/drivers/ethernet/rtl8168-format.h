/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The parts of the RTL8168 driver that need no hardware: the format of the
 * 16-byte transmit and receive descriptors, the words the driver builds for
 * them and the verdicts it reads out of the ones the controller wrote back,
 * the lookup of the controller's version, the reading of the PHY status
 * register, and the arithmetic of the rings' free-running counters.
 *
 * Everything here is a pure function of its arguments, so a test can run it
 * on any host.  The including file supplies, for the checksum verdict, the
 * PACKET_BUF_RX_CSUM_IPV4 and PACKET_BUF_RX_CSUM_L4 flags of the network
 * stack's packet buffer.  The table of known versions is not here:
 * the driver owns it and hands it to the lookup.
 */

#ifndef DRIVERS_ETHERNET_RTL8168_FORMAT_H
#define DRIVERS_ETHERNET_RTL8168_FORMAT_H

#include <stddef.h>
#include <stdint.h>
#include <drivers/kapi/net/packet-buf.h>

/*
 * The bits of the transmit configuration register that identify the
 * version of the controller.  The other bits are the DMA burst size, the
 * inter-frame gap and the bits that change while the controller runs, so
 * they stay out of the comparison.
 *
 * Value referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl_init_one, the version read as (TxConfig >> 20) & 0xfcf, and
 * rtl_chip_infos, whose entries compare it under the mask 0x7cf).
 */
#define RTL8168_VERSION_MASK		0x7cf00000U

/* The family of the RTL8168G and later controllers that the RTL8168H belongs to. */
#define RTL8168_FAMILY_H		1U

/*
 * The bits of the first word of a descriptor, the command and status word,
 * that mean the same in the transmit and the receive ring: the controller
 * owns the descriptor, the descriptor ends the ring, and the buffer holds
 * the first and the last part of a frame.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_desc_bit); FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_TDESC_CMD_OWN, RL_TDESC_CMD_EOR, RL_TDESC_CMD_SOF, RL_TDESC_CMD_EOF,
 * RL_RDESC_STAT_OWN, RL_RDESC_STAT_EOR, RL_RDESC_STAT_SOF,
 * RL_RDESC_STAT_EOF); OpenBSD sys/dev/ic/rtl81x9reg.h 1.105 (the same
 * names).  The three sources agree.
 */
#define RTL8168_DESCRIPTOR_OWN			0x80000000U
#define RTL8168_DESCRIPTOR_END_OF_RING		0x40000000U
#define RTL8168_DESCRIPTOR_FIRST		0x20000000U
#define RTL8168_DESCRIPTOR_LAST			0x10000000U

/*
 * The bits of a transmit descriptor: the length of the buffer in the low
 * half of the command word, and the error summary the controller writes
 * back into the command word of the last descriptor of a frame.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_TDESC_CMD_FRAGLEN, RL_TDESC_STAT_TXERRSUM); OpenBSD
 * sys/dev/ic/rtl81x9reg.h 1.105 (the same names).  Linux v7.2 does not read
 * a transmit status, so the error summary has no third source.
 */
#define RTL8168_TX_LENGTH_MASK			0x0000ffffU
#define RTL8168_TX_ERROR			0x00800000U

/*
 * The bits of a transmit descriptor's extended word that ask the controller
 * to compute checksums: the IPv4 header's, and the TCP one, which works
 * only together with the IPv4 one.  The transport header's offset goes in
 * ten bits above them, where the controller finds the TCP header.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_tx_desc_bit_1, TD1_IPv4_CS and TD1_TCP_CS; TCPHO_SHIFT and
 * TCPHO_MAX; rtl8169_tso_csum_v2, where the offset joins the checksum
 * request); FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_TDESC_CMD_IPCSUMV2, RL_TDESC_CMD_TCPCSUMV2); OpenBSD
 * sys/dev/ic/rtl81x9reg.h 1.105 (the same names).
 */
#define RTL8168_TX_CHECKSUM_IPV4		0x20000000U
#define RTL8168_TX_CHECKSUM_TCP			0x40000000U
#define RTL8168_TX_TRANSPORT_OFFSET_SHIFT	18U
#define RTL8168_TX_TRANSPORT_OFFSET_MASK	0x000003ffU

/*
 * The large send (TSO) of an IPv4 TCP frame on the controllers with the
 * second descriptor layout: the command word asks for it and says where
 * the TCP header starts (seven bits above the large-send request); the
 * extended word carries the segment size (eleven bits).  Every descriptor
 * of the frame carries both words' requests.  The controller cuts the
 * frame into segments of that size, each with the headers, its lengths,
 * sequence number and checksums filled in.  It takes a frame of at most
 * 64000 bytes and 64 segments.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (enum rtl_tx_desc_bit_1: TD1_GTSENV4, GTTCPHO_SHIFT, GTTCPHO_MAX,
 * TD1_MSS_SHIFT; TD_MSS_MAX; RTL_GSO_MAX_SIZE_V2, RTL_GSO_MAX_SEGS_V2;
 * rtl8169_tso_csum_v2, where the words are built, and rtl8169_start_xmit
 * with rtl8169_xmit_frags, where each descriptor takes them).
 */
#define RTL8168_TX_LARGE_SEND_IPV4		0x04000000U
#define RTL8168_TX_LARGE_SEND_OFFSET_SHIFT	18U
#define RTL8168_TX_LARGE_SEND_OFFSET_MASK	0x0000007fU
#define RTL8168_TX_SEGMENT_SIZE_SHIFT		18U
#define RTL8168_TX_SEGMENT_SIZE_MASK		0x000007ffU
#define RTL8168_TSO_MAX_BYTES			64000U
#define RTL8168_TSO_MAX_SEGMENTS		64U

/*
 * The length fields of a receive descriptor: the size of the buffer the
 * driver hands over, and the length of the frame the controller wrote back,
 * which counts the frame check sequence.  Both are fourteen bits wide on
 * the gigabit controllers.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (R8169_RX_BUF_SIZE, rtl_rx: GENMASK(13, 0)); FreeBSD 15.0-RELEASE-p12
 * sys/dev/rl/if_rlreg.h (RL_RDESC_STAT_GFRAGLEN).
 */
#define RTL8168_RX_BUFFER_MASK			0x00003fffU
#define RTL8168_RX_LENGTH_MASK			0x00003fffU

/*
 * The bits of a receive descriptor's command and status word that say
 * whether the frame is usable and which checksums the controller verified:
 * the error summary, the protocol the controller recognised in two bits
 * (TCP, UDP, or any other IP protocol with both set), and one failure bit
 * each for the IPv4 header, the UDP and the TCP checksum.
 *
 * The BSD drivers shift the word right by one for the gigabit controllers
 * before they test it against the constants of the 8139C+, whose layout
 * has one bit less in the length; their error summary (bit 20) and their
 * protocol bits (17 and 16) are therefore bits 21, 18 and 17 here, which
 * is what Linux names without a shift.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (RxRES; enum rtl_rx_desc_bit: PID1, PID0, IPFail, UDPFail, TCPFail);
 * FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h (RL_RDESC_STAT_RXERRSUM,
 * RL_RDESC_STAT_TCP, RL_RDESC_STAT_UDP, RL_RDESC_STAT_IPSUMBAD,
 * RL_RDESC_STAT_UDPSUMBAD, RL_RDESC_STAT_TCPSUMBAD) and sys/dev/re/if_re.c
 * (re_rxeof, the shift by one); OpenBSD sys/dev/ic/re.c 1.224 (re_rxeof,
 * the same shift).
 */
#define RTL8168_RX_ERROR			0x00200000U
#define RTL8168_RX_PROTOCOL_MASK		0x00060000U
#define RTL8168_RX_PROTOCOL_TCP			0x00020000U
#define RTL8168_RX_PROTOCOL_UDP			0x00040000U
#define RTL8168_RX_IP_CHECKSUM_ERROR		0x00010000U
#define RTL8168_RX_UDP_CHECKSUM_ERROR		0x00008000U
#define RTL8168_RX_TCP_CHECKSUM_ERROR		0x00004000U

/*
 * The bits of a receive descriptor's extended word that say which version
 * of IP the controller found in the frame.
 *
 * Values referenced: FreeBSD 15.0-RELEASE-p12 sys/dev/rl/if_rlreg.h
 * (RL_RDESC_IPV4, RL_RDESC_IPV6); OpenBSD sys/dev/ic/rtl81x9reg.h 1.105
 * (the same names).  Linux v7.2 does not read them.
 */
#define RTL8168_RX_IPV4				0x40000000U
#define RTL8168_RX_IPV6				0x80000000U

/*
 * The sizes that bound a frame the driver takes: the Ethernet header, and
 * the frame check sequence the controller leaves on the end of every
 * received frame.
 */
#define RTL8168_HEADER_BYTES			14U
#define RTL8168_CRC_BYTES			4U

/*
 * What rtl8168_rx_frame reports about a receive descriptor: the controller
 * still owns it, it holds a whole good frame, or it holds something the
 * driver has to count and drop.
 */
#define RTL8168_RX_EMPTY			0
#define RTL8168_RX_FRAME			1
#define RTL8168_RX_BAD				(-1)

/*
 * The bits of the PHY status register that tell the link's state, its
 * speed and the pause (flow control) each way that was negotiated.
 *
 * Values referenced: Linux v7.2 drivers/net/ethernet/realtek/r8169_main.c
 * (rtl8169_PHYstatus: TxFlowCtrl, RxFlowCtrl, _1000bpsF, _100bps, _10bps,
 * LinkStatus, FullDup); OpenBSD sys/dev/ic/rtl81x9reg.h 1.105
 * (RL_GMEDIASTAT_FDX, RL_GMEDIASTAT_LINK, RL_GMEDIASTAT_10MBPS,
 * RL_GMEDIASTAT_100MBPS, RL_GMEDIASTAT_1000MBPS); FreeBSD 15.0-RELEASE-p12
 * sys/dev/rl/if_rlreg.h (RL_GMEDIASTAT_RXFLOW, RL_GMEDIASTAT_TXFLOW).
 */
#define RTL8168_PHY_STATUS_FULL_DUPLEX		0x01U
#define RTL8168_PHY_STATUS_LINK			0x02U
#define RTL8168_PHY_STATUS_10			0x04U
#define RTL8168_PHY_STATUS_100			0x08U
#define RTL8168_PHY_STATUS_1000			0x10U
#define RTL8168_PHY_STATUS_RX_PAUSE		0x20U
#define RTL8168_PHY_STATUS_TX_PAUSE		0x40U
#define RTL8168_PHY_STATUS_LINK_BITS		(RTL8168_PHY_STATUS_FULL_DUPLEX | RTL8168_PHY_STATUS_LINK | \
						 RTL8168_PHY_STATUS_10 | RTL8168_PHY_STATUS_100 | \
						 RTL8168_PHY_STATUS_1000 | RTL8168_PHY_STATUS_RX_PAUSE | \
						 RTL8168_PHY_STATUS_TX_PAUSE)

/*
 * One version of the controller the driver knows.
 *
 * The version is the transmit configuration's value under
 * RTL8168_VERSION_MASK; the family picks the steps, and the revision tells
 * the parts of one family apart where their steps differ.  The driver keeps
 * the table of these and passes it to rtl8168_chip_lookup.
 */
struct rtl8168_chip {
	uint32_t version;
	unsigned family;
	unsigned revision;
	const char *name;
};

/*
 * One descriptor of a transmit or a receive ring.
 *
 * The controller and the driver pass the descriptor back and forth through
 * the own bit of the command word.  The layout is the same in both rings:
 * the command and status word, the extended word that carries the checksum
 * requests or verdicts, and the buffer's bus address.  The descriptors are
 * little-endian, as the CPUs the driver runs on are.
 */
struct rtl8168_descriptor {
	volatile uint32_t command;
	volatile uint32_t extended;
	volatile uint32_t address_low;
	volatile uint32_t address_high;
};

/*
 * Finds the known version that a transmit configuration value belongs to.
 *
 * The table is the driver's, with each entry's version already masked.  A
 * value that matches no entry returns NULL, so the driver can leave a
 * controller it has no steps for alone.
 */
static __inline const struct rtl8168_chip *
rtl8168_chip_lookup(
	const struct rtl8168_chip *table,
	unsigned count,
	uint32_t tx_config)
{
	const struct rtl8168_chip *found;
	uint32_t version;
	unsigned index;

	/* Without a table nothing is known. */
	if (table == NULL)
		return NULL;

	/* Keeps only the bits that identify the version. */
	version = tx_config & RTL8168_VERSION_MASK;

	/* Looks for the entry whose version is the one read. */
	found = NULL;
	for (index = 0;
	     index < count;
	     index++) {
		/* The entry is the one when its version is the version read. */
		if (table[index].version == version) {
			found = &table[index];
			break;
		}
	}

	/* Reports the entry, or none when the version is not one the driver knows. */
	return found;
}

/*
 * Builds the command word that hands one frame in one buffer to the
 * controller.
 *
 * The descriptor is the first and the last of its frame, and the last one
 * of the ring also ends the ring.  The driver stores this word after the
 * rest of the descriptor, because it is the one that gives the descriptor
 * away.
 */
static __inline uint32_t
rtl8168_tx_command(
	unsigned slot,
	unsigned count,
	uint32_t length)
{
	uint32_t command;

	/* Owns the descriptor and marks the buffer as a whole frame. */
	command = RTL8168_DESCRIPTOR_OWN |
		  RTL8168_DESCRIPTOR_FIRST |
		  RTL8168_DESCRIPTOR_LAST;

	/* Tells the controller to wrap to the first descriptor after the last slot. */
	if (slot + 1U == count)
		command |= RTL8168_DESCRIPTOR_END_OF_RING;

	/* Adds the frame's length without letting it spill into the flags. */
	command |= length & RTL8168_TX_LENGTH_MASK;

	/* Reports the word to store in the command field. */
	return command;
}

/*
 * Builds the command word of one descriptor of a frame in several
 * buffers: whether it holds the frame's first and its last part, the
 * end of the ring, the large-send request (extra), and the buffer's
 * length.  The first descriptor's word is stored after every other
 * descriptor of the frame is complete, because it gives the frame away.
 */
static __inline uint32_t
rtl8168_tx_command_part(
	unsigned slot,
	unsigned count,
	uint32_t length,
	int first,
	int last,
	uint32_t extra)
{
	uint32_t command;

	/* Owns the descriptor, with the request every descriptor of the frame repeats. */
	command = RTL8168_DESCRIPTOR_OWN | extra;

	/* The frame's first and last parts. */
	if (first)
		command |= RTL8168_DESCRIPTOR_FIRST;
	if (last)
		command |= RTL8168_DESCRIPTOR_LAST;

	/* Tells the controller to wrap to the first descriptor after the last slot. */
	if (slot + 1U == count)
		command |= RTL8168_DESCRIPTOR_END_OF_RING;

	/* Adds the buffer's length without letting it spill into the flags. */
	command |= length & RTL8168_TX_LENGTH_MASK;

	/* Reports the word to store in the command field. */
	return command;
}

/*
 * Builds the two requests of a large send: the command word's (the
 * request and the TCP header's offset in the frame) and the extended
 * word's (the segment size).  Reports 0 for an offset or a segment size
 * the descriptor cannot name, and 1 with the words otherwise.
 */
static __inline int
rtl8168_tx_large_send(
	uint32_t transport_offset,
	uint32_t segment_size,
	uint32_t *command,
	uint32_t *extended)
{
	/* Nothing a descriptor cannot say. */
	*command = 0U;
	*extended = 0U;
	if (transport_offset > RTL8168_TX_LARGE_SEND_OFFSET_MASK || segment_size == 0U ||
	    segment_size > RTL8168_TX_SEGMENT_SIZE_MASK)
		return 0;

	/* The request with the TCP header's offset, and the segment size. */
	*command = RTL8168_TX_LARGE_SEND_IPV4 | (transport_offset << RTL8168_TX_LARGE_SEND_OFFSET_SHIFT);
	*extended = segment_size << RTL8168_TX_SEGMENT_SIZE_SHIFT;

	/* Succeeded: both words. */
	return 1;
}

/*
 * Builds the extended word of a transmit descriptor.
 *
 * A frame whose checksums the controller computes asks for the IPv4
 * header's and the TCP one, and says where the TCP header starts.  A frame
 * without the request gets a zero word.
 */
static __inline uint32_t
rtl8168_tx_extended(
	int checksum,
	uint32_t transport_offset)
{
	uint32_t extended;

	/* A frame that needs no checksum from the controller asks for nothing. */
	if (checksum == 0)
		return 0U;

	/* Asks for the IPv4 header's checksum and the TCP one, which needs the IPv4 one. */
	extended = RTL8168_TX_CHECKSUM_IPV4 | RTL8168_TX_CHECKSUM_TCP;

	/* Tells the controller where the transport header begins. */
	extended |= (transport_offset & RTL8168_TX_TRANSPORT_OFFSET_MASK) << RTL8168_TX_TRANSPORT_OFFSET_SHIFT;

	/* Reports the word to store in the extended field. */
	return extended;
}

/*
 * Reports whether the controller wrote an error into a finished transmit
 * descriptor.
 *
 * The status is valid only in the last descriptor of a frame, and only
 * once the controller gave the descriptor back; the others of a frame in
 * several buffers carry none.
 */
static __inline int
rtl8168_tx_failed(
	uint32_t command)
{
	/* A descriptor the controller still owns holds no status yet. */
	if ((command & RTL8168_DESCRIPTOR_OWN) != 0U)
		return 0;

	/* The controller flagged the transmission as failed. */
	if ((command & RTL8168_TX_ERROR) != 0U)
		return 1;

	/* The frame went out without an error. */
	return 0;
}

/*
 * Builds the command word that gives an empty receive buffer to the
 * controller.
 *
 * The last descriptor of the ring also ends the ring.  The word carries
 * the size of the buffer the controller may fill.
 */
static __inline uint32_t
rtl8168_rx_arm(
	unsigned slot,
	unsigned count,
	uint32_t buffer_bytes)
{
	uint32_t command;

	/* Gives the descriptor and its buffer to the controller. */
	command = RTL8168_DESCRIPTOR_OWN;

	/* Tells the controller to wrap to the first descriptor after the last slot. */
	if (slot + 1U == count)
		command |= RTL8168_DESCRIPTOR_END_OF_RING;

	/* Adds the buffer's size without letting it spill into the flags. */
	command |= buffer_bytes & RTL8168_RX_BUFFER_MASK;

	/* Reports the word to store in the command field. */
	return command;
}

/*
 * Judges the command and status word of a receive descriptor.
 *
 * A descriptor the controller still owns is empty.  Otherwise the frame is
 * good when it is whole in one buffer, the controller found no error in it,
 * and its length, which the controller counts with the frame check
 * sequence, lies between a bare Ethernet header and max_frame.  A good
 * frame's length without the frame check sequence is stored in *length;
 * for anything else *length is zero.  A frame split across buffers is a
 * symptom of one longer than the buffers the driver gave out.
 */
static __inline int
rtl8168_rx_frame(
	uint32_t command,
	uint32_t max_frame,
	uint32_t *length)
{
	uint32_t raw_length;

	/* Starts from no frame, so every refusal leaves a defined length. */
	*length = 0U;

	/* A descriptor the controller still owns has nothing to read. */
	if ((command & RTL8168_DESCRIPTOR_OWN) != 0U)
		return RTL8168_RX_EMPTY;

	/* The controller found an error in the frame. */
	if ((command & RTL8168_RX_ERROR) != 0U)
		return RTL8168_RX_BAD;

	/* The frame did not start in this buffer. */
	if ((command & RTL8168_DESCRIPTOR_FIRST) == 0U)
		return RTL8168_RX_BAD;

	/* The frame did not end in this buffer. */
	if ((command & RTL8168_DESCRIPTOR_LAST) == 0U)
		return RTL8168_RX_BAD;

	/* Reads the length the controller counted, frame check sequence included. */
	raw_length = command & RTL8168_RX_LENGTH_MASK;

	/* A frame shorter than an Ethernet header and a frame check sequence cannot be real. */
	if (raw_length < RTL8168_HEADER_BYTES + RTL8168_CRC_BYTES)
		return RTL8168_RX_BAD;

	/* A frame longer than the caller takes is dropped. */
	if (raw_length > max_frame)
		return RTL8168_RX_BAD;

	/* Hands back the frame's length without the frame check sequence. */
	*length = raw_length - RTL8168_CRC_BYTES;

	/* A whole, good frame. */
	return RTL8168_RX_FRAME;
}

/*
 * Reads which checksums of a received frame the controller verified, as
 * packet buffer flags.
 *
 * The command word holds the protocol the controller recognised and the
 * failure bits, the extended word the IP version.  A verdict of the IPv4
 * header's checksum needs an IPv4 frame; a verdict of the TCP or UDP one
 * needs an IP version and a frame of exactly that protocol.  A frame
 * whose IP header checksum failed gets no verdict at all.
 */
static __inline uint32_t
rtl8168_rx_checksum_flags(
	uint32_t command,
	uint32_t extended)
{
	uint32_t protocol;
	uint32_t flags;

	/* Takes the protocol the controller recognised. */
	protocol = command & RTL8168_RX_PROTOCOL_MASK;

	/* A frame that is not IP carries no checksum the controller verified. */
	if (protocol == 0U)
		return 0U;

	/* A bad IP header checksum leaves the frame's other checksums unproven. */
	if ((command & RTL8168_RX_IP_CHECKSUM_ERROR) != 0U)
		return 0U;

	/* The IPv4 header's checksum is right when the frame is IPv4 and the controller found no failure. */
	flags = 0U;
	if ((extended & RTL8168_RX_IPV4) != 0U)
		flags |= PACKET_BUF_RX_CSUM_IPV4;

	/* Without an IP version the controller's protocol bits are not trusted. */
	if ((extended & (RTL8168_RX_IPV4 | RTL8168_RX_IPV6)) == 0U)
		return flags;

	/* A TCP frame whose TCP checksum did not fail carries a right one. */
	if (protocol == RTL8168_RX_PROTOCOL_TCP) {
		if ((command & RTL8168_RX_TCP_CHECKSUM_ERROR) == 0U)
			flags |= PACKET_BUF_RX_CSUM_L4;
	}

	/* A UDP frame whose UDP checksum did not fail carries a right one. */
	if (protocol == RTL8168_RX_PROTOCOL_UDP) {
		if ((command & RTL8168_RX_UDP_CHECKSUM_ERROR) == 0U)
			flags |= PACKET_BUF_RX_CSUM_L4;
	}

	/* Reports the checksums found right. */
	return flags;
}

/*
 * Reads the link speed in Mbit/s out of the PHY status register.
 *
 * A link that is down has no speed, and the speed bits are not meaningful
 * then, so it reads as zero.  The fastest speed the register claims wins.
 */
static __inline uint32_t
rtl8168_speed_of(
	uint8_t phy_status)
{
	/* A link that is down has no speed. */
	if ((phy_status & RTL8168_PHY_STATUS_LINK) == 0U)
		return 0U;

	/* The link runs at a gigabit. */
	if ((phy_status & RTL8168_PHY_STATUS_1000) != 0U)
		return 1000U;

	/* The link runs at 100 Mbit/s. */
	if ((phy_status & RTL8168_PHY_STATUS_100) != 0U)
		return 100U;

	/* The link runs at 10 Mbit/s. */
	if ((phy_status & RTL8168_PHY_STATUS_10) != 0U)
		return 10U;

	/* The link is up but claims no speed. */
	return 0U;
}

/*
 * Maps a free-running ring counter to the slot it stands for.
 *
 * The producer and consumer counters of a ring never wrap by themselves,
 * so their difference stays the number of descriptors in use; the slot is
 * the counter modulo the ring's size.  An empty ring has no slots, and
 * slot zero stands for it.
 */
static __inline unsigned
rtl8168_ring_slot(
	unsigned counter,
	unsigned count)
{
	/* A ring of no descriptors has nothing to map to. */
	if (count == 0U)
		return 0U;

	/* The slot the counter stands for. */
	return counter % count;
}

/*
 * Counts the descriptors a ring has handed out and not yet taken back.
 *
 * Unsigned subtraction keeps the answer right when the counters have
 * wrapped around the type's range together.
 */
static __inline unsigned
rtl8168_ring_used(
	unsigned producer,
	unsigned consumer)
{
	/* The distance the producer is ahead of the consumer. */
	return producer - consumer;
}

/*
 * Counts the descriptors a ring still has room for.
 *
 * A pair of counters that claims more descriptors in use than the ring
 * holds is broken, and the ring reads as full.
 */
static __inline unsigned
rtl8168_ring_free(
	unsigned producer,
	unsigned consumer,
	unsigned count)
{
	unsigned used;

	/* Counts what the ring holds. */
	used = rtl8168_ring_used(producer, consumer);

	/* More in use than the ring has room for leaves no room at all. */
	if (used >= count)
		return 0U;

	/* The room that is left. */
	return count - used;
}

#endif

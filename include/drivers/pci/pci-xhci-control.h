/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PCI xHCI control-transfer and enumeration arithmetic
 */

#ifndef KERN_DRIVERS_PCI_XHCI_CONTROL_H
#define KERN_DRIVERS_PCI_XHCI_CONTROL_H

#include <drivers/pci/pci-xhci-retry.h>
#include <drivers/usb/usb.h>

#include <stdint.h>

/* ring_push() supplies the Cycle bit; these builders supply all other words. */
#define DRV_XHCI_TRB_CHAIN	0x00000010U
#define DRV_XHCI_TRB_ISP	0x00000004U
#define DRV_XHCI_TRB_IOC	0x00000020U
#define DRV_XHCI_TRB_IDT	0x00000040U
#define DRV_XHCI_TRB_TYPE(n)	((uint32_t)(n) << 10)
#define DRV_XHCI_TRB_DIR_IN	0x00010000U
#define DRV_XHCI_TRB_TD_SIZE_MASK	0x003e0000U
#define DRV_XHCI_TRB_TRANSFER_LENGTH_MASK	0x0001ffffU
#define DRV_XHCI_CONTROL_DATA_MAX_LENGTH	0x00010000U

#define DRV_XHCI_CONTROL_AVERAGE_TRB_LENGTH	8U
#define DRV_XHCI_SUPERSPEED_INTERRUPT_MAX_ESIT_PAYLOAD	3072U

#define DRV_XHCI_PORTSC_CCS	0x00000001U
#define DRV_XHCI_PORTSC_PED	0x00000002U
#define DRV_XHCI_PORTSC_PR	0x00000010U
#define DRV_XHCI_PORTSC_PP	0x00000200U
#define DRV_XHCI_PORTSC_PLS_MASK	0x000001e0U
#define DRV_XHCI_PORTSC_PLS_SHIFT	5U
#define DRV_XHCI_PORTSC_LWS	0x00010000U
#define DRV_XHCI_PORTSC_CSC	0x00020000U
#define DRV_XHCI_PORTSC_CHANGE	0x00fe0000U
#define DRV_XHCI_PORTSC_WRC	0x00080000U
#define DRV_XHCI_PORTSC_PRC	0x00200000U
#define DRV_XHCI_PORTSC_CAS	0x01000000U
#define DRV_XHCI_PORTSC_WPR	0x80000000U

/*
 * The PORTSC bits a write may keep: the link state, the port power, the
 * indicator control and the three wake enables.  Every other bit is
 * read-only or acts when it is written as one (xHCI 1.2 section 5.4.8).
 */
#define DRV_XHCI_PORTSC_PRESERVE	0x0e00c3e0U

/* The port speed id in PORTSC bits 13:10; 4 and above is SuperSpeed. */
#define DRV_XHCI_PORTSC_SPEED_SHIFT	10U
#define DRV_XHCI_PORTSC_SPEED_MASK	0x00003c00U
#define DRV_XHCI_PORTSC_SPEED_SUPER	4U

/*
 * How long a link may take, in milliseconds.  A port enters U3 within 100
 * ms (the controller waits for the link partner to accept it); a USB 2
 * port signals Resume for 20 ms (USB 2.0 section 7.1.7.7) and then has 20
 * ms to reach U0; and a USB 2 device needs 10 ms of recovery after its
 * resume before the first transaction (TRSMRCY, USB 2.0 section 7.1.7.7).
 * A USB 3 link has longer to come back to U0 from U3, since the link
 * partner may resend its wake signal after a delay when the first one is
 * lost:
 *
 * Value referenced: Linux 7.2 drivers/usb/host/xhci-hub.c (the wait for the
 * U3 exit when a link state of U0 is set): 500 milliseconds.
 */
#define DRV_XHCI_U3_ENTRY_MS	100U
#define DRV_XHCI_U3_EXIT_MS	500U
#define DRV_XHCI_RESUME_SIGNAL_MS	20U
#define DRV_XHCI_RESUME_EXIT_MS	20U
#define DRV_XHCI_RESUME_RECOVERY_MS	10U

/*
 * The clock counts whole milliseconds, so a time read at the start of an
 * interval is cut down and an interval measured from it can come out one
 * short.  A wait that must last at least a given time adds one.
 */
#define DRV_XHCI_TICK_MS	1U

/*
 * A resume that took longer than this is worth a line in the log: a USB 3
 * link normally is back at once; a USB 2 port spends its Resume signal and
 * its wait for U0 (both of 20 ms) before it is back.
 */
#define DRV_XHCI_RESUME_SLOW_SUPER_MS	20U
#define DRV_XHCI_RESUME_SLOW_HIGH_MS	\
	(DRV_XHCI_RESUME_SIGNAL_MS + DRV_XHCI_RESUME_EXIT_MS)

/* The words of a command ring: its size in bytes and how big one TRB is. */
#define DRV_XHCI_TRB_BYTES	16U

enum drv_xhci_control_data {
	DRV_XHCI_CONTROL_NO_DATA,
	DRV_XHCI_CONTROL_DATA_OUT,
	DRV_XHCI_CONTROL_DATA_IN
};

enum drv_xhci_port_reset_decision {
	DRV_XHCI_PORT_RESET_WAIT,
	DRV_XHCI_PORT_RESET_SUCCESS,
	DRV_XHCI_PORT_RESET_DISCONNECTED,
	DRV_XHCI_PORT_RESET_INVALID,
	DRV_XHCI_PORT_RESET_FAILED
};

enum drv_xhci_endpoint_reset_admission {
	DRV_XHCI_ENDPOINT_RESET_ACQUIRE,
	DRV_XHCI_ENDPOINT_RESET_WAIT_PUBLICATION,
	DRV_XHCI_ENDPOINT_RESET_BUSY
};

struct drv_xhci_trb_words {
	uint32_t parameter_low;
	uint32_t parameter_high;
	uint32_t status;
	uint32_t control;
};

struct drv_xhci_ep0_context_words {
	uint32_t words[5];
};

struct drv_xhci_endpoint_context_words {
	uint32_t word0;
	uint32_t word1;
	uint32_t word4;
};

static inline unsigned
drv_xhci_port_speed_id(uint32_t portsc)
{
	return (portsc >> 10) & 15U;
}

/* A completion that halted its endpoint (a STALL, or an error that stopped
 * the endpoint) temporarily owns endpoint recovery while it hands the
 * hardware result to the USB core.  The reset worker may wait for that one
 * owner because the core halt latch is already published before the HCD URB
 * reference is released.  It must reject an active TD or every other recovery
 * owner instead of accidentally joining an unrelated command transaction. */
static inline enum drv_xhci_endpoint_reset_admission
drv_xhci_endpoint_reset_admit(unsigned active, unsigned recovering,
	unsigned halt_publishing)
{
	if (active || (halt_publishing && !recovering))
		return DRV_XHCI_ENDPOINT_RESET_BUSY;
	if (!recovering)
		return DRV_XHCI_ENDPOINT_RESET_ACQUIRE;
	return halt_publishing ? DRV_XHCI_ENDPOINT_RESET_WAIT_PUBLICATION :
	    DRV_XHCI_ENDPOINT_RESET_BUSY;
}

static inline uint32_t
drv_xhci_endpoint_context_word1(unsigned type, unsigned packet,
	unsigned maximum_burst)
{
	return (3U << 1) | ((type & 7U) << 3) |
	    ((maximum_burst & 0xffU) << 8) | ((packet & 0xffffU) << 16);
}

/*
 * Build the controller-owned endpoint context fields which do not depend on
 * the transfer-ring address.  The SuperSpeed interrupt case is intentionally
 * strict because xHCI cannot truthfully schedule it without its companion's
 * total service-interval payload.  Isochronous and slower interrupt
 * endpoints carry their interval's payload too; control and bulk have none.
 */
static inline int
drv_xhci_endpoint_context_encode(enum drv_usb_speed speed, unsigned type,
	uint16_t maximum_packet_size, uint8_t descriptor_interval,
	const struct drv_usb_superspeed_endpoint_companion_descriptor *companion,
	struct drv_xhci_endpoint_context_words *context)
{
	struct drv_xhci_endpoint_context_words encoded;
	unsigned interval = 0;
	unsigned maximum_burst = 0;
	unsigned microframes;
	unsigned packet = maximum_packet_size & 0x7ffU;
	unsigned interval_payload;
	unsigned interrupt;

	if (context == NULL || type < 1U || type > 7U)
		return 0;
	interrupt = type == 3U || type == 7U;
	if (speed >= DRV_USB_SPEED_SUPER && companion != NULL)
		maximum_burst = companion->maximum_burst;
	if (speed == DRV_USB_SPEED_SUPER && interrupt) {
		unsigned capacity;
		unsigned payload;

		if (companion == NULL || maximum_burst > 15U ||
		    companion->attributes != 0 || packet == 0 ||
		    (maximum_packet_size & 0xf800U) != 0 || packet > 1024U ||
		    descriptor_interval == 0 || descriptor_interval > 16U)
			return 0;
		payload = companion->bytes_per_interval;
		capacity = packet * (maximum_burst + 1U);
		if (payload == 0 || payload > capacity ||
		    payload > DRV_XHCI_SUPERSPEED_INTERRUPT_MAX_ESIT_PAYLOAD)
			return 0;
		interval = descriptor_interval - 1U;
		encoded.word0 = (uint32_t)interval << 16;
		encoded.word1 = drv_xhci_endpoint_context_word1(type, packet,
		    maximum_burst);
		encoded.word4 = ((uint32_t)payload << 16) | payload;
		*context = encoded;
		return 1;
	}
	/*
	 * Isochronous: full speed and high speed.  No error retries (CErr
	 * 0); the interval is 2^(bInterval - 1) frames at full speed
	 * (bInterval + 2 as microframes' exponent) and 2^(bInterval - 1)
	 * microframes at high speed.  A high-speed endpoint may be high
	 * bandwidth: the extra transactions a microframe in wMaxPacketSize
	 * bits 12:11 (USB 2.0 9.6.6; 3 is reserved) go to Max Burst Size,
	 * and an interval carries Max Packet Size x (Max Burst Size + 1)
	 * bytes (Value(s) referenced: xHCI 1.2 4.14.2.1.1, 6.2.3 and
	 * 6.2.3.8).  Full speed has no extra transactions; SuperSpeed is
	 * refused.
	 */
	if (type == 1U || type == 5U) {
		/* SuperSpeed and anything slower than full speed are refused. */
		if (speed >= DRV_USB_SPEED_SUPER || speed < DRV_USB_SPEED_FULL)
			return 0;

		/* The extra transactions a microframe, which wMaxPacketSize bits 12:11 give. */
		maximum_burst = (maximum_packet_size >> 11) & 3U;

		/* Refuses reserved bits, an empty packet and the reserved burst value. */
		if ((maximum_packet_size & 0xe000U) != 0 ||
		    packet == 0 ||
		    maximum_burst == 3U)
			return 0;

		/* Full speed has no extra transactions. */
		if (speed == DRV_USB_SPEED_FULL && maximum_burst != 0)
			return 0;

		/* A high-bandwidth endpoint's packet is at most 1024 bytes. */
		if (speed == DRV_USB_SPEED_HIGH &&
		    maximum_burst != 0 &&
		    packet > 1024U)
			return 0;

		/* Refuses an interval the descriptor cannot express. */
		if (descriptor_interval == 0 || descriptor_interval > 16U)
			return 0;

		/* The interval's exponent, in frames at full speed and in microframes at high speed. */
		interval = descriptor_interval - 1U;
		if (speed == DRV_USB_SPEED_FULL)
			interval = descriptor_interval + 2U;

		/* Refuses an exponent the context cannot hold. */
		if (interval > 15U)
			return 0;

		/* Encodes the interval, the burst and the bytes an interval carries. */
		interval_payload = packet * (maximum_burst + 1U);
		encoded.word0 = (uint32_t)interval << 16;
		encoded.word1 = ((type & 7U) << 3) | (maximum_burst << 8) |
		    ((packet & 0xffffU) << 16);
		encoded.word4 = ((uint32_t)interval_payload << 16) | interval_payload;
		*context = encoded;

		/* Succeeded: the isochronous context is encoded. */
		return 1;
	}
	/*
	 * Interrupt below SuperSpeed.  The interval is 2^Interval x 125 us:
	 * at high speed 2^(bInterval - 1) microframes (bInterval 1..16); at
	 * full and low speed bInterval frames rounded down to a power of two,
	 * so the endpoint is served at least as often as it asked, and kept to
	 * 3..10 (1 to 128 ms).  A high-speed endpoint may take extra
	 * transactions a microframe (wMaxPacketSize bits 12:11, the reserved
	 * 3 read as 2), which go to Max Burst Size.  Max ESIT Payload is the
	 * bytes an interval carries, Max Packet Size x (Max Burst Size + 1),
	 * and an interrupt TD is one interval's data, so it is also the
	 * Average TRB Length (Value(s) referenced: xHCI 1.2 6.2.3.4, 6.2.3.6
	 * and 6.2.3.8; the same rounding and limits as Linux's
	 * xhci_get_endpoint_interval() and xhci_get_max_esit_payload()).
	 */
	if (interrupt) {
		/* The extra transactions a high-speed microframe. */
		if (speed == DRV_USB_SPEED_HIGH) {
			maximum_burst = (maximum_packet_size >> 11) & 3U;
			if (maximum_burst == 3U)
				maximum_burst = 2U;
		}

		/* The interval's exponent: in microframes from high speed up, in frames below. */
		if (speed >= DRV_USB_SPEED_HIGH) {
			interval = 0;
			if (descriptor_interval != 0)
				interval = descriptor_interval - 1U;
			if (interval > 15U)
				interval = 15U;
		} else {
			microframes = 8U;
			if (descriptor_interval != 0)
				microframes = (unsigned)descriptor_interval * 8U;
			interval = 0;
			while ((2U << interval) <= microframes)
				interval++;
			if (interval < 3U)
				interval = 3U;
			if (interval > 10U)
				interval = 10U;
		}

		/* Encodes the interval, the burst and the bytes an interval carries. */
		interval_payload = packet * (maximum_burst + 1U);
		encoded.word0 = (uint32_t)interval << 16;
		encoded.word1 = drv_xhci_endpoint_context_word1(type, packet,
		    maximum_burst);
		encoded.word4 = ((uint32_t)interval_payload << 16) | interval_payload;
		*context = encoded;

		/* Succeeded: the interrupt context is encoded. */
		return 1;
	}

	/* Control and bulk: not periodic, no interval and no ESIT payload. */
	encoded.word0 = 0;
	encoded.word1 = drv_xhci_endpoint_context_word1(type, packet,
	    maximum_burst);
	encoded.word4 = type == 4U ?
	    DRV_XHCI_CONTROL_AVERAGE_TRB_LENGTH : packet;
	*context = encoded;
	return 1;
}

static inline int
drv_xhci_control_setup_words(uint64_t setup,
	enum drv_xhci_control_data data, struct drv_xhci_trb_words *words)
{
	uint32_t trt;

	if (words == NULL)
		return 0;
	switch (data) {
	case DRV_XHCI_CONTROL_NO_DATA:
		trt = 0;
		break;
	case DRV_XHCI_CONTROL_DATA_OUT:
		trt = 2U;
		break;
	case DRV_XHCI_CONTROL_DATA_IN:
		trt = 3U;
		break;
	default:
		return 0;
	}
	words->parameter_low = (uint32_t)setup;
	words->parameter_high = (uint32_t)(setup >> 32);
	words->status = 8U;
	words->control = DRV_XHCI_TRB_TYPE(2) | DRV_XHCI_TRB_IDT |
	    (trt << 16);
	return 1;
}

static inline int
drv_xhci_control_data_words(uint64_t address, uint32_t length,
	enum drv_xhci_control_data data, struct drv_xhci_trb_words *words)
{
	if (words == NULL || length == 0 ||
	    length > DRV_XHCI_CONTROL_DATA_MAX_LENGTH ||
	    (data != DRV_XHCI_CONTROL_DATA_OUT &&
	     data != DRV_XHCI_CONTROL_DATA_IN))
		return 0;
	words->parameter_low = (uint32_t)address;
	words->parameter_high = (uint32_t)(address >> 32);
	words->status = length;
	words->control = DRV_XHCI_TRB_TYPE(3) |
	    (data == DRV_XHCI_CONTROL_DATA_IN ?
		DRV_XHCI_TRB_DIR_IN | DRV_XHCI_TRB_ISP : 0U);
	return 1;
}

/* An IN Control TD uses Setup, Data, Status.  With ISP on Data, completion
 * code 13 reports the real short length but Status IOC remains the terminal
 * event for the TD. */
static inline int
drv_xhci_control_short_data_event(int input, unsigned trb_offset,
	unsigned trb_count, unsigned completion_code)
{
	return input && trb_count == 3U && trb_offset == 1U &&
	    completion_code == 13U;
}

static inline int
drv_xhci_control_status_words(enum drv_xhci_control_data data,
	struct drv_xhci_trb_words *words)
{
	uint32_t direction;

	if (words == NULL)
		return 0;
	switch (data) {
	case DRV_XHCI_CONTROL_NO_DATA:
	case DRV_XHCI_CONTROL_DATA_OUT:
		direction = DRV_XHCI_TRB_DIR_IN;
		break;
	case DRV_XHCI_CONTROL_DATA_IN:
		direction = 0;
		break;
	default:
		return 0;
	}
	words->parameter_low = 0;
	words->parameter_high = 0;
	words->status = 0;
	words->control = DRV_XHCI_TRB_TYPE(4) | DRV_XHCI_TRB_IOC |
	    direction;
	return 1;
}

/*
 * USB 2.x descriptors encode bMaxPacketSize0 in bytes.  USB 3.x encodes
 * it as an exponent; the only valid value for EP0 is 9 (512 bytes).
 */
static inline int
drv_xhci_ep0_max_packet_size(enum drv_usb_speed speed, uint8_t encoded,
	uint16_t *packet_size)
{
	uint16_t decoded = 0;

	if (packet_size == NULL)
		return 0;
	switch (speed) {
	case DRV_USB_SPEED_LOW:
		if (encoded == 8U)
			decoded = 8U;
		break;
	case DRV_USB_SPEED_FULL:
		if (encoded == 8U || encoded == 16U || encoded == 32U ||
		    encoded == 64U)
			decoded = encoded;
		break;
	case DRV_USB_SPEED_HIGH:
		if (encoded == 64U)
			decoded = 64U;
		break;
	case DRV_USB_SPEED_SUPER:
	case DRV_USB_SPEED_SUPER_PLUS:
		if (encoded == 9U)
			decoded = 512U;
		break;
	default:
		break;
	}
	*packet_size = decoded;
	return decoded != 0;
}

static inline int
drv_xhci_ep0_context(uint16_t packet_size, uint64_t dequeue,
	struct drv_xhci_ep0_context_words *context)
{
	if (context == NULL || packet_size == 0 || packet_size > 1024U ||
	    (dequeue & UINT64_C(0xe)) != 0)
		return 0;
	context->words[0] = 0;
	context->words[1] = (3U << 1) | (4U << 3) |
	    ((uint32_t)packet_size << 16);
	context->words[2] = (uint32_t)dequeue;
	context->words[3] = (uint32_t)(dequeue >> 32);
	context->words[4] = DRV_XHCI_CONTROL_AVERAGE_TRB_LENGTH;
	return 1;
}

/*
 * Reads a PORTSC taken while a reset runs and says how the reset stands.
 *
 * Nothing is judged while the port is still resetting (PR is one, a warm
 * reset sets it too): a SuperSpeed link goes through RxDetect and Polling
 * and may drop its connection status and raise a connection change on the
 * way.  Once PR is clear, a port that is not connected has lost its device.
 * A connection change that is still set then means the device may be a
 * different one, unless the reset is lenient (a warm reset, or a hot reset
 * of a SuperSpeed port), whose link retraining raises that change by
 * itself.  Lenient only decides how a port that is still resetting and one
 * that lost its connection are read; the change itself is left set for the
 * USB core to judge.  The reset is done when the reset-complete bit is set;
 * it succeeded when the port is enabled and the link is U0, and failed when
 * it ended in anything else, which the caller answers with a warm reset.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/core/hub.c
 * (hub_port_wait_reset): the connection change a SuperSpeed port raises
 * while its link retrains is not taken for the device going away.
 */
static inline enum drv_xhci_port_reset_decision
drv_xhci_port_reset_status(uint32_t portsc, unsigned lenient)
{
	if (portsc == UINT32_MAX)
		return DRV_XHCI_PORT_RESET_INVALID;

	/* The reset is still running: the connection bits are not read yet. */
	if ((portsc & DRV_XHCI_PORTSC_PR) != 0)
		return DRV_XHCI_PORT_RESET_WAIT;

	/* A port with no connection has lost its device. */
	if ((portsc & DRV_XHCI_PORTSC_CCS) == 0)
		return DRV_XHCI_PORT_RESET_DISCONNECTED;

	/* A latched connection-status edge may represent a fast detach/reinsert
	 * even when CCS is set again.  Never accept reset completion for the old
	 * device generation across that edge, unless the link retrained itself. */
	if (!lenient && (portsc & DRV_XHCI_PORTSC_CSC) != 0)
		return DRV_XHCI_PORT_RESET_DISCONNECTED;

	/* The reset has not been reported complete. */
	if ((portsc & DRV_XHCI_PORTSC_PRC) == 0 &&
	    (portsc & DRV_XHCI_PORTSC_WRC) == 0)
		return DRV_XHCI_PORT_RESET_WAIT;

	/* Complete: the port must be enabled in U0, or the reset failed. */
	if ((portsc & DRV_XHCI_PORTSC_PED) == 0 ||
	    (portsc & DRV_XHCI_PORTSC_PLS_MASK) != 0)
		return DRV_XHCI_PORT_RESET_FAILED;
	return DRV_XHCI_PORT_RESET_SUCCESS;
}

/*
 * Tells whether a port that has ended a reset has lost its device.  A port
 * with no connection has.  A connection change that is set means the device
 * may be a different one, unless the reset is lenient: then the change is
 * left set and the USB core reads it.
 */
static inline int
drv_xhci_port_reset_lost(uint32_t portsc, unsigned lenient)
{
	if ((portsc & DRV_XHCI_PORTSC_CCS) == 0)
		return 1;
	if (!lenient && (portsc & DRV_XHCI_PORTSC_CSC) != 0)
		return 1;
	return 0;
}

/*
 * Builds the value that clears the change bits a PORTSC read showed, and
 * only those: the power is kept and the connection change is left for the
 * USB core.
 */
static inline uint32_t
drv_xhci_port_ack_value(uint32_t portsc)
{
	return (portsc & DRV_XHCI_PORTSC_PP) |
	    (portsc & DRV_XHCI_PORTSC_CHANGE & ~DRV_XHCI_PORTSC_CSC);
}

/*
 * Builds the value that writes a PORTSC with a new link state and the link
 * state write strobe.  The enable bit and every change bit are written as
 * zero: a one there would disable the port or clear a change nobody has
 * seen yet.  The port power, the indicator and the wake enables are kept.
 */
static inline uint32_t
drv_xhci_port_link_value(uint32_t portsc, unsigned link)
{
	uint32_t value;

	/* Keeps only what a write may keep, and clears the old link state. */
	value = portsc & DRV_XHCI_PORTSC_PRESERVE;
	value &= ~DRV_XHCI_PORTSC_PLS_MASK;

	/* Writes the new link state with the strobe that makes it take effect. */
	value |= ((uint32_t)link << DRV_XHCI_PORTSC_PLS_SHIFT) &
	    DRV_XHCI_PORTSC_PLS_MASK;
	value |= DRV_XHCI_PORTSC_LWS;
	return value;
}

/*
 * The place of a root port in its return from U3: nothing is running, the
 * Resume signal of a USB 2 port is on, the link waits to become U0, or the
 * port is decided (it came back, or it is lost).
 */
enum drv_xhci_port_resume_phase {
	DRV_XHCI_RESUME_PHASE_IDLE,
	DRV_XHCI_RESUME_PHASE_SIGNAL,
	DRV_XHCI_RESUME_PHASE_EXIT,
	DRV_XHCI_RESUME_PHASE_END
};

/* What the resume does next for one port. */
enum drv_xhci_port_resume_step {
	DRV_XHCI_RESUME_STEP_NONE,
	DRV_XHCI_RESUME_STEP_WRITE_RESUME,
	DRV_XHCI_RESUME_STEP_WRITE_U0,
	DRV_XHCI_RESUME_STEP_DONE,
	DRV_XHCI_RESUME_STEP_LOST
};

/*
 * One root port's progress in its return from U3.  The caller keeps one
 * for each port it woke; the decisions below read the port's register and
 * the time and say what to write next.
 */
struct drv_xhci_port_resume {
	uint8_t super;
	uint8_t phase;
	uint64_t deadline_ms;
	uint64_t started_ms;
};

/*
 * Tells whether a link state is one a port may be used in: U0 always, and
 * U1 and U2 for a SuperSpeed port (they are low-power states the link
 * leaves by itself when it has traffic).  A USB 2 port in U2 is not one.
 */
static inline int
drv_xhci_link_usable(unsigned super, unsigned link)
{
	if (link == DRV_XHCI_LINK_U0)
		return 1;
	if (super && link == DRV_XHCI_LINK_U1)
		return 1;
	if (super && link == DRV_XHCI_LINK_U2)
		return 1;
	return 0;
}

/*
 * Tells whether a PORTSC says the device on the port is not the one the
 * sleep began with: the register is not there, the device is gone, or the
 * connection changed (a device that came and went and came again).
 */
static inline int
drv_xhci_port_resume_changed(uint32_t portsc)
{
	if (portsc == UINT32_MAX)
		return 1;
	if ((portsc & DRV_XHCI_PORTSC_CCS) == 0)
		return 1;
	if ((portsc & DRV_XHCI_PORTSC_CSC) != 0)
		return 1;
	return 0;
}

/*
 * Starts a port's return from U3 and says what to write.
 *
 * A port the controller still shows as U0 is done.  A USB 3 port in U3 is
 * told U0 and has 500 ms; one the device already began to wake is only
 * waited for.  A USB 2 port in U3 gets the Resume signal, which lasts 20
 * ms.  Any other state means the link was lost during the sleep.
 */
static inline enum drv_xhci_port_resume_step
drv_xhci_port_resume_begin(struct drv_xhci_port_resume *state, unsigned super,
	uint32_t portsc, uint64_t now_ms)
{
	unsigned link;

	/* Starts the clock and remembers the speed class. */
	state->super = super ? 1U : 0U;
	state->started_ms = now_ms;
	state->deadline_ms = now_ms;
	state->phase = DRV_XHCI_RESUME_PHASE_IDLE;

	/* A device that is not the one the sleep began with is lost. */
	if (drv_xhci_port_resume_changed(portsc)) {
		state->phase = DRV_XHCI_RESUME_PHASE_END;
		return DRV_XHCI_RESUME_STEP_LOST;
	}

	/* A port that never left U0 needs nothing. */
	link = (portsc & DRV_XHCI_PORTSC_PLS_MASK) >> DRV_XHCI_PORTSC_PLS_SHIFT;
	if ((portsc & DRV_XHCI_PORTSC_PED) != 0 &&
	    drv_xhci_link_usable(super, link)) {
		state->phase = DRV_XHCI_RESUME_PHASE_END;
		return DRV_XHCI_RESUME_STEP_DONE;
	}

	/* A USB 3 port in U3 is told U0 and waits for the link. */
	if (super && link == DRV_XHCI_LINK_U3) {
		state->phase = DRV_XHCI_RESUME_PHASE_EXIT;
		state->deadline_ms = now_ms + DRV_XHCI_U3_EXIT_MS;
		return DRV_XHCI_RESUME_STEP_WRITE_U0;
	}

	/* A USB 3 device that began to wake the link itself is only waited for. */
	if (super && (link == DRV_XHCI_LINK_RESUME ||
	    link == DRV_XHCI_LINK_RECOVERY)) {
		state->phase = DRV_XHCI_RESUME_PHASE_EXIT;
		state->deadline_ms = now_ms + DRV_XHCI_U3_EXIT_MS;
		return DRV_XHCI_RESUME_STEP_NONE;
	}

	/* A USB 2 port in U3 signals Resume. */
	if (!super && link == DRV_XHCI_LINK_U3) {
		state->phase = DRV_XHCI_RESUME_PHASE_SIGNAL;
		state->deadline_ms = now_ms + DRV_XHCI_RESUME_SIGNAL_MS +
		    DRV_XHCI_TICK_MS;
		return DRV_XHCI_RESUME_STEP_WRITE_RESUME;
	}

	/* A USB 2 device that is already signalling Resume is only waited for. */
	if (!super && link == DRV_XHCI_LINK_RESUME) {
		state->phase = DRV_XHCI_RESUME_PHASE_SIGNAL;
		state->deadline_ms = now_ms + DRV_XHCI_RESUME_SIGNAL_MS +
		    DRV_XHCI_TICK_MS;
		return DRV_XHCI_RESUME_STEP_NONE;
	}

	/* The link is in no state the return can start from. */
	state->phase = DRV_XHCI_RESUME_PHASE_END;
	return DRV_XHCI_RESUME_STEP_LOST;
}

/*
 * Follows a port's return from U3 and says what to write or what was
 * decided.  A USB 2 port is told U0 when its Resume signal has lasted 20
 * ms.  A port in U0 and enabled is back.  A link that falls to a state it
 * does not come back from by itself, a device that goes away, and a
 * deadline that passes, lose the port.
 */
static inline enum drv_xhci_port_resume_step
drv_xhci_port_resume_poll(struct drv_xhci_port_resume *state, uint32_t portsc,
	uint64_t now_ms)
{
	unsigned link;

	/* A port that is already decided stays decided. */
	if (state->phase == DRV_XHCI_RESUME_PHASE_IDLE ||
	    state->phase == DRV_XHCI_RESUME_PHASE_END)
		return DRV_XHCI_RESUME_STEP_NONE;

	/* A device that is not the one the sleep began with is lost. */
	if (drv_xhci_port_resume_changed(portsc)) {
		state->phase = DRV_XHCI_RESUME_PHASE_END;
		return DRV_XHCI_RESUME_STEP_LOST;
	}

	/* The Resume signal of a USB 2 port ends after its time, and U0 follows. */
	if (state->phase == DRV_XHCI_RESUME_PHASE_SIGNAL) {
		if (now_ms >= state->deadline_ms) {
			state->phase = DRV_XHCI_RESUME_PHASE_EXIT;
			state->deadline_ms = now_ms + DRV_XHCI_RESUME_EXIT_MS;
			return DRV_XHCI_RESUME_STEP_WRITE_U0;
		}
		return DRV_XHCI_RESUME_STEP_NONE;
	}

	/* The link is usable: the port is back when it is enabled, lost when it is not. */
	link = (portsc & DRV_XHCI_PORTSC_PLS_MASK) >> DRV_XHCI_PORTSC_PLS_SHIFT;
	if (drv_xhci_link_usable(state->super, link)) {
		state->phase = DRV_XHCI_RESUME_PHASE_END;
		if ((portsc & DRV_XHCI_PORTSC_PED) != 0)
			return DRV_XHCI_RESUME_STEP_DONE;
		return DRV_XHCI_RESUME_STEP_LOST;
	}

	/* A link that fell to a state it does not leave by itself is lost. */
	switch (link) {
	case DRV_XHCI_LINK_DISABLED:
	case DRV_XHCI_LINK_RXDETECT:
	case DRV_XHCI_LINK_INACTIVE:
	case DRV_XHCI_LINK_POLLING:
	case DRV_XHCI_LINK_HOT_RESET:
	case DRV_XHCI_LINK_COMPLIANCE:
	case DRV_XHCI_LINK_TEST:
		state->phase = DRV_XHCI_RESUME_PHASE_END;
		return DRV_XHCI_RESUME_STEP_LOST;
	default:
		break;
	}

	/* A link that does not come back in time is lost. */
	if (now_ms >= state->deadline_ms) {
		state->phase = DRV_XHCI_RESUME_PHASE_END;
		return DRV_XHCI_RESUME_STEP_LOST;
	}

	/* Still on the way. */
	return DRV_XHCI_RESUME_STEP_NONE;
}

/* Which reset a port is given: the hot reset every port has, or the USB 3 warm reset. */
enum drv_xhci_port_reset_kind {
	DRV_XHCI_PORT_RESET_HOT,
	DRV_XHCI_PORT_RESET_WARM
};

/*
 * Chooses the reset for a port.  A USB 3 link that is Inactive or in
 * Compliance does not answer a hot reset; only a warm reset trains it
 * again.
 */
static inline enum drv_xhci_port_reset_kind
drv_xhci_port_reset_kind(uint32_t portsc)
{
	unsigned link;

	link = (portsc & DRV_XHCI_PORTSC_PLS_MASK) >> DRV_XHCI_PORTSC_PLS_SHIFT;
	if (link == DRV_XHCI_LINK_INACTIVE)
		return DRV_XHCI_PORT_RESET_WARM;
	if (link == DRV_XHCI_LINK_COMPLIANCE)
		return DRV_XHCI_PORT_RESET_WARM;
	return DRV_XHCI_PORT_RESET_HOT;
}

/*
 * Tells whether a hot reset that did not finish well is followed by one
 * warm reset.  Only a SuperSpeed port has a warm reset, and only once for
 * one reset request.  A link that wobbled during the reset (the connection
 * status dropped or a connection change is set) is still worth the warm
 * reset; a port that lost its device has nothing to train, and that is told
 * by the connection status once the reset is over (PR is clear).
 */
static inline int
drv_xhci_port_reset_try_warm(unsigned super, unsigned warm_done,
	uint32_t portsc)
{
	if (!super)
		return 0;
	if (warm_done)
		return 0;
	if (portsc == UINT32_MAX)
		return 0;

	/* A reset that is over and left no connection: the device is gone. */
	if ((portsc & DRV_XHCI_PORTSC_PR) == 0 &&
	    (portsc & DRV_XHCI_PORTSC_CCS) == 0)
		return 0;
	return 1;
}

/* What the port worker does for a USB 3 port that may need a warm reset. */
enum drv_xhci_warm_action {
	DRV_XHCI_WARM_NONE,
	DRV_XHCI_WARM_ISSUE,
	DRV_XHCI_WARM_CLEAR
};

/*
 * Decides whether a USB 3 root port gets a warm reset of its own.  A link
 * that is Inactive or in Compliance (or that the controller marks as cold
 * attached) does not answer a hot reset, and it may read as not connected,
 * so that the USB core takes the device away and never resets the port.
 * Only a warm reset trains it again, and the connection change that follows
 * lets the core enumerate the port.
 *
 * has_slot says the controller holds a device slot on this root port: the
 * USB core owns that device and resets the port itself, keeping the address
 * and the configuration, so a warm reset that goes round it is never given.
 * The connection status does not tell this, since a port that lost its
 * device may read as connected.
 *
 * marked says a warm reset was already given for this trouble: it is not
 * given again until the mark is cleared.  The mark is cleared (CLEAR) when
 * the port came back (enabled, in a usable link, not resetting) or when it
 * is plainly empty (not connected and waiting for a device); the caller
 * also clears it when the port reports a real connection change.  A port
 * that is not USB 3 (its speed id says a slower one) is left alone.
 *
 * Procedure referenced: Linux 7.2 drivers/usb/core/hub.c
 * (hub_port_warm_reset_required, port_event): a SuperSpeed port whose link
 * is Inactive or in Compliance, or that is cold attached, is given a warm
 * reset; a port that holds a device is reset through the core's own reset.
 */
static inline enum drv_xhci_warm_action
drv_xhci_port_warm_action(uint32_t portsc, unsigned marked, unsigned has_slot)
{
	unsigned link;
	unsigned speed;
	int trouble;

	if (portsc == UINT32_MAX)
		return DRV_XHCI_WARM_NONE;

	/* A port that is not SuperSpeed has no warm reset (a port with no device has no speed, which is not that). */
	speed = (portsc & DRV_XHCI_PORTSC_SPEED_MASK) >> DRV_XHCI_PORTSC_SPEED_SHIFT;
	if (speed != 0U && speed < DRV_XHCI_PORTSC_SPEED_SUPER)
		return DRV_XHCI_WARM_NONE;

	/* The link states a hot reset does not train, and the cold attach mark. */
	link = (portsc & DRV_XHCI_PORTSC_PLS_MASK) >> DRV_XHCI_PORTSC_PLS_SHIFT;
	trouble = link == DRV_XHCI_LINK_INACTIVE ||
		  link == DRV_XHCI_LINK_COMPLIANCE ||
		  (portsc & DRV_XHCI_PORTSC_CAS) != 0;

	/* A reset that runs is left to run, and a port without power is not touched. */
	if ((portsc & DRV_XHCI_PORTSC_PR) != 0 ||
	    (portsc & DRV_XHCI_PORTSC_PP) == 0)
		return DRV_XHCI_WARM_NONE;

	/* The trouble gets one warm reset, and none while the core holds a device on the port. */
	if (trouble) {
		if (marked || has_slot)
			return DRV_XHCI_WARM_NONE;
		return DRV_XHCI_WARM_ISSUE;
	}

	/* A port that came back ends the mark. */
	if (marked && (portsc & DRV_XHCI_PORTSC_PED) != 0 &&
	    drv_xhci_link_usable(1U, link))
		return DRV_XHCI_WARM_CLEAR;

	/* A port with no device that waits for one ends the mark too: the next trouble is a new one. */
	if (marked && (portsc & DRV_XHCI_PORTSC_CCS) == 0 &&
	    link == DRV_XHCI_LINK_RXDETECT)
		return DRV_XHCI_WARM_CLEAR;
	return DRV_XHCI_WARM_NONE;
}

/*
 * How often one root port is given a warm reset: a few in a window of
 * time.  A link that fails to train again and again, each reset raising a
 * connection change that makes the core enumerate the port and the link
 * fall back, must not be reset for good; after the limit the port is left
 * alone until a real connection change.
 */
#define DRV_XHCI_WARM_MAX 3U
#define DRV_XHCI_WARM_WINDOW_MS 60000U

/* What the controller remembers of the warm resets of one root port. */
struct drv_xhci_warm_window {
	unsigned count;
	uint64_t window_start_ms;
	unsigned given_up;
};

/* What a request for a warm reset comes to. */
enum drv_xhci_warm_verdict {
	/* The warm reset is given. */
	DRV_XHCI_WARM_GO = 0,

	/* The limit was passed by this request: no reset, and the caller tells it once. */
	DRV_XHCI_WARM_GIVE_UP,

	/* The port was given up before: no reset, and nothing more to tell. */
	DRV_XHCI_WARM_REFUSED
};

/*
 * Decides a request for a warm reset of one port at the time now_ms.  A
 * window that is a full length old has ended, and the next request starts
 * a new one.  The request after the limit gives the port up, and the port
 * stays given up until drv_xhci_warm_window_reset.
 */
static inline enum drv_xhci_warm_verdict
drv_xhci_warm_window_request(
	struct drv_xhci_warm_window *window,
	uint64_t now_ms)
{
	/* A port that was given up takes no warm reset. */
	if (window->given_up != 0U)
		return DRV_XHCI_WARM_REFUSED;

	/* A window of full length has ended; a clock that went back reads as a huge age. */
	if (window->count != 0U &&
	    now_ms - window->window_start_ms >= DRV_XHCI_WARM_WINDOW_MS)
		window->count = 0U;

	/* The first request of a window starts it. */
	if (window->count == 0U)
		window->window_start_ms = now_ms;

	/* One more than the limit gives the port up. */
	if (window->count >= DRV_XHCI_WARM_MAX) {
		window->given_up = 1U;
		return DRV_XHCI_WARM_GIVE_UP;
	}
	window->count++;
	return DRV_XHCI_WARM_GO;
}

/* Forgets the warm resets of a port: a real connection change begins the count again. */
static inline void
drv_xhci_warm_window_reset(
	struct drv_xhci_warm_window *window)
{
	window->count = 0U;
	window->window_start_ms = 0U;
	window->given_up = 0U;
}

/*
 * Tells whether a port's return from U3 took long enough to be worth a
 * line in the log.  A USB 2 port spends its Resume signal and its wait for
 * U0 in every return, so only more than both together is late.
 */
static inline int
drv_xhci_port_resume_slow(unsigned super, uint64_t elapsed_ms)
{
	if (super)
		return elapsed_ms > DRV_XHCI_RESUME_SLOW_SUPER_MS;
	return elapsed_ms > DRV_XHCI_RESUME_SLOW_HIGH_MS;
}

/*
 * Builds the value that starts a warm reset: the port power is kept and
 * the warm reset bit is the only action.
 */
static inline uint32_t
drv_xhci_port_warm_reset_value(uint32_t portsc)
{
	return (portsc & DRV_XHCI_PORTSC_PP) | DRV_XHCI_PORTSC_PP |
	    DRV_XHCI_PORTSC_WPR;
}

/*
 * Builds the value to write into CRCR for the command ring at base with
 * the next command at index.  The pointer is bits 63:6 of the register, so
 * it must lie on 64 bytes; the next command is at a multiple of four TRBs
 * (the ring starts at its top after a halt), and a value in between is
 * rounded down to the 64 bytes under it, which is where the controller
 * would read from anyway.  The low bit is the cycle state.
 */
static inline uint64_t
drv_xhci_crcr_value(uint64_t base, unsigned index, unsigned cycle)
{
	uint64_t pointer;

	/* Puts the pointer on 64 bytes. */
	pointer = base + (uint64_t)index * DRV_XHCI_TRB_BYTES;
	pointer &= ~(uint64_t)0x3fU;

	/* The cycle state is the only other bit. */
	return pointer | (uint64_t)(cycle & 1U);
}

/*
 * Empties a command ring that the controller halted on: every TRB is
 * zero, the next command goes to the top, and the cycle state is one.  A
 * command the halt left behind with a valid cycle bit would otherwise run
 * again after the restore.
 */
static inline void
drv_xhci_command_ring_clear(void *memory, unsigned bytes, unsigned *enqueue,
	unsigned *cycle)
{
	unsigned char *bytes_pointer;
	unsigned offset;

	/* Zeroes the whole ring. */
	bytes_pointer = (unsigned char *)memory;
	for (offset = 0; offset < bytes; offset++)
		bytes_pointer[offset] = 0;

	/* The next command goes to the top with the cycle state of a new ring. */
	*enqueue = 0;
	*cycle = 1;
}

/*
 * Reads the USB device address out of word 3 of a slot context.
 *
 * The controller picks the address a device answers to when it runs the
 * Address Device command, and stores it in the low byte of the output slot
 * context's last word (xHCI 1.2 section 6.2.2.4).  Bits 31..27 are the slot
 * state; the address is meaningful in the Default, Addressed and Configured
 * states only (xHCI 1.2 Table 6-8).  Returns 1 and stores the address when it
 * is, and 0 when the slot holds no address yet or any more.
 */
static inline int
drv_xhci_slot_usb_address(uint32_t word3, unsigned *address)
{
	unsigned state = (unsigned)(word3 >> 27);

	/* Only these slot states have an address on the bus. */
	if (state < 1U || state > 3U)
		return 0;

	*address = (unsigned)(word3 & 0xffU);
	return 1;
}

#endif

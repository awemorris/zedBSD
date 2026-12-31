/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x data paths.
 *
 * Declared in mt792x-hw.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/device-io.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/wlan-link.h>
#include <drivers/kapi/net/wlan.h>

#include "mt792x-devices.h"
#include "mt792x-frame.h"
#include "mt792x-hw.h"
#include "mt792x-regs.h"
#include "mt792x-rxd.h"
#include "mt792x-txd.h"

/*
 * The receive side of the data paths.
 *
 * The chip fills the receive rings with packets that start with a receive
 * descriptor.  The event rings carry MCU events and, on some chips, TX-free
 * notices; the data rings carry received frames.  Each packet is read, handed
 * on and its slot armed again before the next one is taken, so a ring never
 * holds a packet the driver has finished with.  A frame is copied into a
 * frame slot of the report queue; the poll delivers the queue to the WLAN
 * layer later, with no driver lock held.
 *
 * A slot is read only after the chip's done bit was seen and a read barrier
 * ran, and the ring's CPU index is written only after a write barrier that
 * follows the descriptors written when the slots were armed again.
 */

/*
 * The smallest token number above what a small table hands out; the first
 * return of such a token is logged once because the reference driver's
 * numbering never reaches it.
 */
#define MT792X_TXRX_HIGH_TOKEN 0x1fffU

/* How many event packets of an epoch have their ring descriptor length logged. */
#define MT792X_TXRX_EVENT_LOG_MAX 4U

/* How many connac3 TX-free notices are logged word by word, and how many words of each at most. */
#define MT792X_TXRX_TXFREE_LOG_MAX 8U
#define MT792X_TXRX_TXFREE_LOG_WORDS 16U

/* How often a line of a repeated kind is logged, in milliseconds. */
#define MT792X_TXRX_LOG_MS 1000U

/* The first byte of an 802.11 frame: type management, subtype beacon or probe response. */
#define MT792X_TXRX_TYPE_MASK 0x0cU
#define MT792X_TXRX_TYPE_MANAGEMENT 0x00U
#define MT792X_TXRX_SUBTYPE_SHIFT 4U
#define MT792X_TXRX_SUBTYPE_PROBE_RESPONSE 5U
#define MT792X_TXRX_SUBTYPE_BEACON 8U

/*
 * Where a frame starts in its token's buffer: after the transmit descriptor
 * and the buffer pointer block.
 */
#define MT792X_TXRX_FRAME_OFFSET MT792X_TXWI_SIZE

/* The frame control's type field, the management type, and the subtype's place. */
#define MT792X_TXRX_FRAME_TYPE_SHIFT 2U
#define MT792X_TXRX_FRAME_TYPE_MASK 0x03U
#define MT792X_TXRX_FRAME_SUBTYPE_SHIFT 4U
#define MT792X_TXRX_TYPE_MANAGEMENT_CODE 0U

/* Where the first address and the sequence control sit in an 802.11 header. */
#define MT792X_TXRX_ADDRESS1_OFFSET 4U
#define MT792X_TXRX_SEQUENCE_OFFSET 22U

/* The legacy rates the rate table covers, their bits, and the lowest of each band. */
#define MT792X_TXRX_RATE_COUNT 12U
#define MT792X_TXRX_RATES_MASK 0x0fffU
#define MT792X_TXRX_RATE_LOWEST_2GHZ 0x0001U
#define MT792X_TXRX_RATE_LOWEST_5GHZ 0x0010U

/* How long the data ring may hold descriptors the chip does not consume before it is a stall, in milliseconds. */
#define MT792X_TXRX_RING_STALL_MS 2500U

/* The management frame header: its size and where the BSSID (address 3) sits. */
#define MT792X_TXRX_MANAGEMENT_HEADER 24U
#define MT792X_TXRX_BSSID_OFFSET 16U

static void txrx_request_build(const struct mt792x_controller *controller, const uint8_t *frame, size_t length, size_t header_length, uint8_t tid, int fixed_rate, int protect, struct mt792x_txd_request *request);
static enum mt792x_txq txrx_queue_of(uint8_t tid);
static uint16_t txrx_rate_word(const struct mt792x_controller *controller);
static unsigned txrx_ring_service(struct mt792x_controller *controller, enum mt792x_rx_role role, unsigned limit);
static int txrx_packet(struct mt792x_controller *controller, enum mt792x_rx_role role, const uint8_t *packet, size_t length);
static void txrx_txfree(struct mt792x_controller *controller, const uint8_t *packet, size_t length);
static void txrx_txfree_entry(struct mt792x_controller *controller, const struct mt792x_txfree_entry *entry);
static void txrx_txfree_log(struct mt792x_controller *controller, const uint8_t *packet, size_t length);
static int txrx_frame(struct mt792x_controller *controller, enum mt792x_rx_role role, const struct mt792x_rxd_info *info, const uint8_t *packet);
static enum mt792x_report_kind txrx_frame_kind(const struct mt792x_controller *controller, const uint8_t *frame, size_t length);
static void txrx_reclaim_all(struct mt792x_controller *controller);
static int txrx_log_due(uint64_t *last_ticks);
static const char *txrx_interface(const struct mt792x_controller *controller);
static void txrx_report_deliver(struct wlan_station *station, struct net_device *net_device, const struct mt792x_report *report, const uint8_t *frame);

/*
 * Queues one 802.11 frame of the connection for the chip.
 *
 * A token is taken, the frame is copied into the token's buffer after the
 * room for the transmit descriptor and the buffer pointer block, both are
 * written, and the data ring's descriptor for the buffer is queued.  Frames
 * go to the connection's access point; the descriptor's queue, rate and
 * sequence come from the frame itself.  A frame the chip is to encrypt
 * (protect) is copied without its CCMP header and its descriptor asks for
 * the protection: the chip builds the header from its own packet number and
 * adds the integrity code, so the length the chip is given is the frame's
 * length less the header's 8 bytes.  A step that fails after the token was
 * taken gives the token back.  The lifecycle lock is held.
 */
int
drv_mt792x_txrx_send(
	struct mt792x_controller *controller,
	const uint8_t *frame,
	size_t length,
	const struct mt792x_token_owner *owner,
	int protect,
	int fixed_rate)
{
	struct mt792x_txd_request request;
	struct mt792x_token_owner queued;
	struct mt792x_token_owner given_back;
	uint8_t *buffer;
	uint64_t address;
	size_t header_length;
	size_t chip_length;
	uint16_t token;
	uint16_t slot;
	int error;

	/* Refuses a missing argument. */
	if (controller == NULL || frame == NULL || owner == NULL)
		return EINVAL;

	/* The frame goes to the connection's access point. */
	if (controller->connection.active == 0U || controller->connection.ap_wcid == 0U)
		return EINVAL;

	/* Without token buffers there is nothing to queue into. */
	if (controller->token_buffers.address == NULL)
		return EIO;

	/* Refuses a frame that does not fit its token's buffer or is malformed. */
	if (length == 0U || length > MT792X_TX_TOKEN_BUFFER_SIZE - MT792X_TXRX_FRAME_OFFSET)
		return EINVAL;
	error = drv_mt792x_frame_header_length(frame, length, &header_length);
	if (error != 0)
		return EINVAL;

	/* Takes a token; none is free when the chip is behind. */
	queued = *owner;
	queued.queued_ticks = clock_ticks();
	error = drv_mt792x_token_alloc(&controller->tokens, &queued, &token);
	if (error != 0)
		return error;

	/* Finds the token's buffer. */
	error = drv_mt792x_token_slot(&controller->tokens, token, &slot);
	if (error != 0) {
		(void)drv_mt792x_token_release(&controller->tokens, token, &given_back);
		return EIO;
	}

	/* Locates the buffer in memory and as the chip addresses it. */
	buffer = (uint8_t *)controller->token_buffers.address +
		(size_t)slot * MT792X_TX_TOKEN_BUFFER_SIZE;
	address = controller->token_buffers.device_address +
		(uint64_t)slot * MT792X_TX_TOKEN_BUFFER_SIZE;

	/* Copies the frame after the room for the descriptor and the pointer block. */
	kern_memset(buffer, 0, MT792X_TXRX_FRAME_OFFSET);
	chip_length = length;
	if (protect != 0) {
		/* The chip adds the CCMP header, so the frame goes in without it. */
		error = drv_mt792x_frame_ccmp_strip(frame, length,
						    buffer + MT792X_TXRX_FRAME_OFFSET,
						    MT792X_TX_TOKEN_BUFFER_SIZE - MT792X_TXRX_FRAME_OFFSET,
						    &chip_length);
		if (error != 0) {
			(void)drv_mt792x_token_release(&controller->tokens, token, &given_back);
			return EINVAL;
		}
	} else {
		kern_memcpy(buffer + MT792X_TXRX_FRAME_OFFSET, frame, length);
	}

	/* Describes the frame to the chip. */
	txrx_request_build(controller, frame, chip_length, header_length, queued.tid,
			   fixed_rate, protect, &request);

	/* Writes the transmit descriptor at the start of the buffer. */
	error = drv_mt792x_txd_build(controller->row->gen, &request, buffer);
	if (error != 0) {
		(void)drv_mt792x_token_release(&controller->tokens, token, &given_back);
		return EINVAL;
	}

	/* Writes the buffer pointer block, which names the token and the frame. */
	error = drv_mt792x_txp_build(controller->row->gen, token,
				     (uint32_t)(address + MT792X_TXRX_FRAME_OFFSET),
				     (uint16_t)chip_length, buffer + MT792X_TXD_SIZE);
	if (error != 0) {
		(void)drv_mt792x_token_release(&controller->tokens, token, &given_back);
		return EINVAL;
	}

	/* Queues the buffer's descriptor on the data ring. */
	error = drv_mt792x_dma_tx_token(controller, token, MT792X_TXRX_FRAME_OFFSET);
	if (error != 0) {
		/* The token goes back; its generation has moved on. */
		(void)drv_mt792x_token_release(&controller->tokens, token, &given_back);
		if (error == ENOBUFS)
			return ENOBUFS;

		return EIO;
	}

	/* Succeeded: the chip has the frame. */
	return 0;
}

/*
 * Services the receive rings and the transmit rings' reclaim.
 *
 * The event rings come first and never stop for want of a frame slot, so an
 * answer is never held up behind a frame; the data rings follow.  At most
 * budget packets are taken in all; a descriptor that cannot be read counts as
 * a packet.  Returns how many packets were taken.
 */
unsigned
drv_mt792x_txrx_poll(
	struct mt792x_controller *controller,
	unsigned budget)
{
	enum mt792x_rx_role role;
	unsigned handled;

	/* Does nothing for a missing controller. */
	if (controller == NULL)
		return 0;

	/* Takes packets from the event rings first, then from the data rings. */
	handled = 0;
	for (role = MT792X_RING_RX_EVENT;
	     role < MT792X_RING_RX_COUNT;
	     role++) {
		/* Stops when the budget is used up. */
		if (handled >= budget)
			break;

		/* Skips a ring the chip does not have. */
		if (controller->rx[role].present == 0U)
			continue;

		handled += txrx_ring_service(controller, role, budget - handled);
	}

	/* Frees the transmit slots the chip has consumed. */
	txrx_reclaim_all(controller);

	/* Reports how many packets were taken. */
	return handled;
}

/*
 * Delivers the queued reports to the WLAN layer.
 *
 * One report at a time: the lifecycle lock is taken to take it, dropped to
 * hand it over (the WLAN entry points take the station's control gate), and
 * taken again to release its frame slot.  A second caller finds the flush
 * running and leaves it to the first.  After a link loss the restart is
 * requested when the recovery asked for one.  Returns how many reports
 * were delivered.
 */
unsigned
drv_mt792x_txrx_report_flush(
	struct mt792x_controller *controller)
{
	struct mt792x_report report;
	struct wlan_station *station;
	struct net_device *net_device;
	const uint8_t *frame;
	unsigned delivered;
	int restart;
	int error;

	/* Does nothing for a controller without a report queue. */
	if (controller == NULL)
		return 0;
	if (controller->reports == NULL)
		return 0;

	mutex_lock(&controller->lifecycle_lock);

	/* Leaves the queue to the flush that is already running. */
	if (controller->reporting != 0U) {
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}
	controller->reporting = 1U;

	/* Takes the reports in order. */
	delivered = 0;
	for (;;) {
		error = drv_mt792x_report_take(controller->reports, &report, &frame);
		if (error != 0)
			break;

		station = controller->station;
		net_device = controller->net_device;

		/* The WLAN layer is called with no driver lock held. */
		mutex_unlock(&controller->lifecycle_lock);
		txrx_report_deliver(station, net_device, &report, frame);
		mutex_lock(&controller->lifecycle_lock);

		/* The frame slot may be used again. */
		(void)drv_mt792x_report_release(controller->reports, &report);
		delivered++;

		/* A link loss is followed by the restart the recovery asked for. */
		restart = 0;
		if (report.kind == MT792X_REPORT_LINK_LOSS &&
		    controller->restart_pending != 0U) {
			controller->restart_pending = 0U;
			restart = 1;
		}

		if (restart != 0 && station != NULL) {
			mutex_unlock(&controller->lifecycle_lock);
			wlan_station_restart_request(station);
			mutex_lock(&controller->lifecycle_lock);
		}
	}

	controller->reporting = 0U;
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports how many were delivered. */
	return delivered;
}

/*
 * Hands one report to the WLAN layer.  Results such as a stale generation
 * are the WLAN layer's to act on; nothing here depends on them.
 */
static void
txrx_report_deliver(
	struct wlan_station *station,
	struct net_device *net_device,
	const struct mt792x_report *report,
	const uint8_t *frame)
{
	struct wlan_radio_rx_frame received;
	int error;

	/* A report with nowhere to go is dropped. */
	if (station == NULL)
		return;

	switch (report->kind) {
	case MT792X_REPORT_FRAME:
		kern_memset(&received, 0, sizeof(received));
		received.generation = report->generation;
		received.key_generation = report->key_generation;
		received.packet_number = report->packet_number;
		received.frame = frame;
		received.length = report->length;
		received.rssi_dbm = report->rssi_dbm;
		received.channel = report->channel;
		received.cipher = report->cipher;
		received.decrypted = report->decrypted;
		received.key_index = report->key_index;
		received.integrity_error = report->integrity_error;
		(void)wlan_station_report_frame(station, &received);
		break;
	case MT792X_REPORT_SCAN_FRAME:
		(void)wlan_station_report_scan_frame(station, report->generation,
						     frame, report->length,
						     report->rssi_dbm, report->channel);
		break;
	case MT792X_REPORT_TX_COMPLETE:
		(void)wlan_station_report_tx_complete(station, report->generation,
						      report->cookie,
						      report->acknowledged,
						      report->error);
		break;
	case MT792X_REPORT_SCAN_DONE:
		/* A report the layer no longer wants is stale; any other refusal is logged. */
		error = wlan_station_report_scan_channel_complete(station,
								  report->generation,
								  report->step);
		if (error != 0 && error != ESTALE && net_device != NULL)
			kern_logf("mt792x: %s scan complete report refused error=%d\n",
				  net_device->name, error);
		break;
	case MT792X_REPORT_LINK_LOSS:
		/* The carrier goes down before the WLAN layer hears of it. */
		if (net_device != NULL)
			(void)net_device_set_carrier(net_device, 0);
		(void)wlan_station_report_link_loss(station, report->generation,
						    report->error);
		break;
	default:
		break;
	}
}

/*
 * Runs the transmit watchdogs; the poll calls it after the rings were
 * serviced and the transmit rings reclaimed.
 *
 * A stall is fatal: the data ring holding descriptors whose DMA index has
 * not moved for MT792X_TXRX_RING_STALL_MS, or the oldest token out for
 * MT792X_TOKEN_STALL_MS (a TX-free notice that never comes would otherwise
 * exhaust the tokens).  The recovery is only latched here: the ring and the
 * tokens are not touched while the firmware may still hold them, the
 * device's reset is what frees them.  A block-ack preparation whose
 * deadline passed is ended with FAILED (ETIMEDOUT) so the WLAN layer does
 * not wait for tokens that never came back; that is not fatal.  Returns
 * ETIMEDOUT when a stall was latched, otherwise 0.  The lifecycle lock is
 * held.
 */
int
drv_mt792x_txrx_watchdog(
	struct mt792x_controller *controller,
	uint64_t now_ticks)
{
	const struct mt792x_tx_ring *ring;
	struct mt792x_connection *connection;
	uint64_t queued_ticks;
	unsigned tid;

	/* Refuses a missing controller. */
	if (controller == NULL)
		return EINVAL;

	/* Only a running firmware that is not already recovering has stalls to find. */
	if (controller->state != MT792X_STATE_RUNNING || controller->recovering != 0U)
		return 0;

	/* The data ring holds descriptors the chip has not consumed for too long. */
	ring = &controller->tx[MT792X_RING_TX_DATA];
	if (ring->present != 0U &&
	    drv_mt792x_tx_ring_used(&ring->state) != 0U &&
	    ring->last_progress_ticks != 0U &&
	    now_ticks >= ring->last_progress_ticks + kern_ms_to_ticks(MT792X_TXRX_RING_STALL_MS)) {
		kern_logf("mt792x: %s tx ring stalled used=%u for %u ms\n",
			  txrx_interface(controller),
			  (unsigned)drv_mt792x_tx_ring_used(&ring->state),
			  MT792X_TXRX_RING_STALL_MS);
		drv_mt792x_recover_latch(controller, MT792X_FATAL_TX_STALL, 0);
		return ETIMEDOUT;
	}

	/* A token has been out for longer than a notice can take. */
	if (drv_mt792x_token_oldest(&controller->tokens, &queued_ticks) == 0 &&
	    now_ticks >= queued_ticks + kern_ms_to_ticks(MT792X_TOKEN_STALL_MS)) {
		kern_logf("mt792x: %s tx token out for more than %u ms\n",
			  txrx_interface(controller), MT792X_TOKEN_STALL_MS);
		drv_mt792x_recover_latch(controller, MT792X_FATAL_TX_STALL, 1);
		return ETIMEDOUT;
	}

	/* Ends the block-ack preparations whose time ran out. */
	connection = &controller->connection;
	if (connection->active == 0U || controller->station_attached == 0U ||
	    controller->station == NULL)
		return 0;

	for (tid = 0; tid < WLAN_TID_DATA_COUNT; tid++) {
		if (connection->tx_ba_draining[tid] == 0U)
			continue;
		if (now_ticks < connection->tx_ba_deadline[tid])
			continue;

		connection->tx_ba_draining[tid] = 0U;
		connection->tx_ba_deadline[tid] = 0U;
		connection->tx_ba_state[tid] = 0U;

		(void)wlan_station_report_tx_ba(controller->station, connection->generation,
						(uint8_t)tid, WLAN_BA_FAILED, 0U, ETIMEDOUT);
		kern_logf("mt792x: %s block-ack preparation of tid %u timed out\n",
			  txrx_interface(controller), tid);
	}

	/* Succeeded: no stall. */
	return 0;
}

/*
 * Takes back every token still out and ends every block-ack preparation.
 *
 * Nothing is reported: the WLAN layer gives back the packets of its
 * connection generation itself.  Only with the device stopped, so no
 * notice can still name a token.
 */
void
drv_mt792x_txrx_forget(
	struct mt792x_controller *controller)
{
	struct mt792x_token_owner owner;
	uint16_t token;
	unsigned tid;
	int error;

	/* Does nothing for a missing controller. */
	if (controller == NULL)
		return;

	/* Takes back every token that is still out. */
	do {
		error = drv_mt792x_token_drain_next(&controller->tokens, &token,
						    &owner);
	} while (error == 0);

	/* The next epoch logs its first events' lengths again. */
	controller->txrx_counts.event_lengths_logged = 0U;

	/* Ends the preparations that waited for those tokens. */
	for (tid = 0;
	     tid < WLAN_TID_DATA_COUNT;
	     tid++)
		controller->connection.tx_ba_draining[tid] = 0U;
}

/*
 * Takes the packets a receive ring holds, up to limit.
 *
 * Every packet's slot is armed again once its packet has been handled, and
 * the ring's CPU index is written once at the end.  A data ring that finds no
 * frame slot stops without arming the slot, so the frame is met again in a
 * later call.  Returns how many packets were taken.
 */
static unsigned
txrx_ring_service(
	struct mt792x_controller *controller,
	enum mt792x_rx_role role,
	unsigned limit)
{
	struct mt792x_rx_ring *ring;
	struct mt792x_rx_desc_info descriptor_info;
	uint8_t *descriptor;
	uint8_t *packet;
	uint64_t address;
	unsigned handled;
	unsigned armed;
	int error;

	ring = &controller->rx[role];
	handled = 0;
	armed = 0;

	/* Takes the filled slots in order. */
	while (handled < limit) {
		descriptor = (uint8_t *)ring->descriptors.address +
			(size_t)ring->state.next * MT792X_DESC_SIZE;
		packet = (uint8_t *)ring->buffers.address +
			(size_t)ring->state.next * MT792X_RX_BUFFER_SIZE;

		/* Reads the descriptor the chip may have filled. */
		error = drv_mt792x_desc_rx_decode(descriptor,
						  MT792X_RX_BUFFER_SIZE,
						  &descriptor_info);

		/* Ends the ring's turn at a slot the chip has not filled yet. */
		if (error == EAGAIN)
			break;

		/*
		 * A descriptor that cannot be read is counted and its slot is
		 * armed again below; a good one has its packet handled.
		 */
		if (error != 0) {
			controller->txrx_counts.rx_errors++;
		} else {
			/*
			 * The done bit was seen; the packet's bytes must not be
			 * read before it, which a weakly ordered CPU would
			 * otherwise allow.
			 */
			kern_io_read_barrier();

			/* Hands the packet to its handler. */
			error = txrx_packet(controller, role, packet,
					    descriptor_info.length);

			/* Leaves a frame the full frame slots cannot take for the next call. */
			if (error == ENOBUFS) {
				controller->txrx_counts.rx_data_stops++;
				break;
			}
		}

		/* Gives the slot's buffer back to the chip. */
		address = ring->buffers.device_address +
			(uint64_t)ring->state.next * MT792X_RX_BUFFER_SIZE;
		error = drv_mt792x_desc_rx_arm(descriptor, (uint32_t)address,
					       MT792X_RX_BUFFER_SIZE);

		/* A slot that cannot be armed would stall the ring; counts it and stops. */
		if (error != 0) {
			controller->txrx_counts.rx_errors++;
			break;
		}

		/* Moves on to the next slot, which the chip fills next. */
		drv_mt792x_rx_ring_advance(&ring->state);
		armed++;
		handled++;
	}

	/* Tells the chip how far the slots were armed again. */
	if (armed != 0U) {
		/* The chip must see the armed descriptors before the new index. */
		kern_io_write_barrier();

		drv_mt792x_mmio_write32(&controller->mmio,
					MT792X_REG_RX_RING_BASE(ring->hw_index) +
					MT792X_RING_OFFSET_CPU_INDEX,
					(uint32_t)drv_mt792x_rx_ring_cpu_index(&ring->state));
	}

	/* Reports how many packets were taken. */
	return handled;
}

/*
 * Hands one received packet to the part of the driver that owns its kind.
 *
 * Returns ENOBUFS only for a frame on a data ring that finds no free frame
 * slot: the caller must leave that slot unarmed.  Every other outcome is 0.
 */
static int
txrx_packet(
	struct mt792x_controller *controller,
	enum mt792x_rx_role role,
	const uint8_t *packet,
	size_t length)
{
	struct mt792x_rxd_info info;
	int error;

	/* Classifies the packet and parses a frame's descriptor. */
	error = drv_mt792x_rxd_parse(controller->row->gen, packet, length, &info);
	if (error != 0) {
		controller->txrx_counts.rx_errors++;
		return 0;
	}

	/* Sends the packet to the owner of its kind. */
	switch (info.kind) {
	case MT792X_RX_EVENT:
		/* Logs the first events' ring descriptor lengths of the epoch. */
		if (controller->txrx_counts.event_lengths_logged < MT792X_TXRX_EVENT_LOG_MAX) {
			controller->txrx_counts.event_lengths_logged++;
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"mt792x: %s event packet %u ring descriptor length %u\n",
				txrx_interface(controller),
				controller->txrx_counts.event_lengths_logged,
				(unsigned)length);
		}

		/* An MCU event goes whole, descriptor included, to the transport. */
		drv_mt792x_mcuq_event(controller, packet, length);
		break;
	case MT792X_RX_TXFREE:
		txrx_txfree(controller, packet, length);
		break;
	case MT792X_RX_FRAME:
		/* A frame may need to wait for a frame slot. */
		error = txrx_frame(controller, role, &info, packet);

		/* Passes the wait for a frame slot on to the ring service. */
		if (error != 0)
			return error;

		break;
	default:
		/* Transmit status and other packets are only counted. */
		controller->txrx_counts.rx_other++;
		break;
	}

	/* Succeeded: the packet is finished with. */
	return 0;
}

/*
 * Takes back the tokens a TX-free notice names.
 *
 * Each entry frees its token, reports the frame's completion and finishes a
 * block-ack preparation that waited for the token.  An entry the table
 * refuses frees and reports nothing.
 */
static void
txrx_txfree(
	struct mt792x_controller *controller,
	const uint8_t *packet,
	size_t length)
{
	struct mt792x_txfree_cursor cursor;
	struct mt792x_txfree_entry entry;
	int error;

	/* The first connac3 notices are logged raw, to read how the header word and the MSDUs follow each other. */
	if (controller->row->gen == MT792X_GEN_CONNAC3 &&
	    controller->txrx_counts.txfree_raw_logged < MT792X_TXRX_TXFREE_LOG_MAX)
		txrx_txfree_log(controller, packet, length);

	/* Starts reading the notice. */
	error = drv_mt792x_txfree_begin(controller->row->gen, packet, length,
					&cursor);
	if (error != 0) {
		controller->txrx_counts.rx_errors++;
		return;
	}

	/* Takes the notice's entries one at a time. */
	for (;;) {
		error = drv_mt792x_txfree_next(&cursor, &entry);
		if (error != 0)
			break;

		txrx_txfree_entry(controller, &entry);
	}

	/* Counts a notice that ended before the entries it announced. */
	if (cursor.remaining != 0U)
		controller->txrx_counts.rx_errors++;
}

/*
 * Logs the words of a TX-free notice as the chip wrote them (at most the
 * first sixteen), for the first few notices.
 */
static void
txrx_txfree_log(
	struct mt792x_controller *controller,
	const uint8_t *packet,
	size_t length)
{
	uint32_t word[MT792X_TXRX_TXFREE_LOG_WORDS];
	unsigned count;
	unsigned index;

	count = (unsigned)(length / 4U);
	if (count > MT792X_TXRX_TXFREE_LOG_WORDS)
		count = MT792X_TXRX_TXFREE_LOG_WORDS;

	for (index = 0U; index < count; index++)
		word[index] = (uint32_t)packet[index * 4U] |
			      ((uint32_t)packet[index * 4U + 1U] << 8) |
			      ((uint32_t)packet[index * 4U + 2U] << 16) |
			      ((uint32_t)packet[index * 4U + 3U] << 24);
	for (; index < MT792X_TXRX_TXFREE_LOG_WORDS; index++)
		word[index] = 0U;

	controller->txrx_counts.txfree_raw_logged++;
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s tx-free notice %u bytes %u words %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
		txrx_interface(controller), controller->txrx_counts.txfree_raw_logged,
		(unsigned)length, (unsigned)word[0], (unsigned)word[1], (unsigned)word[2],
		(unsigned)word[3], (unsigned)word[4], (unsigned)word[5], (unsigned)word[6],
		(unsigned)word[7], (unsigned)word[8], (unsigned)word[9], (unsigned)word[10],
		(unsigned)word[11], (unsigned)word[12], (unsigned)word[13], (unsigned)word[14],
		(unsigned)word[15]);
}

/* Frees one token a notice named and finishes what waited for it. */
static void
txrx_txfree_entry(
	struct mt792x_controller *controller,
	const struct mt792x_txfree_entry *entry)
{
	struct mt792x_txrx_counts *counts;
	struct mt792x_token_owner owner;
	const char *reason;
	uint16_t outstanding;
	int acknowledged;
	int error;
	int due;

	counts = &controller->txrx_counts;

	/* Takes the token back from the table. */
	error = drv_mt792x_token_release(&controller->tokens, entry->token, &owner);
	if (error != 0) {
		/* Counts the refusal by its reason; the frame in the slot, if any, stays out. */
		reason = "range";
		if (error == ERANGE) {
			counts->txfree_range++;
		} else if (error == ENOENT) {
			reason = "unused";
			counts->txfree_unused++;
		} else {
			reason = "stale";
			counts->txfree_stale++;
		}

		/* Logs the refusal at most once a second. */
		due = txrx_log_due(&counts->refusal_log_ticks);
		if (due != 0) {
			kern_logf("mt792x: %s tx-free token refused token=%u reason=%s\n",
				  txrx_interface(controller),
				  (unsigned)entry->token, reason);
		}

		return;
	}

	/* Logs the first return of a token above the range a small table reaches. */
	if (entry->token > MT792X_TXRX_HIGH_TOKEN && counts->high_token_seen == 0U) {
		counts->high_token_seen = 1U;
		kern_logf("mt792x: %s tx-free high token returned token=%u\n",
			  txrx_interface(controller), (unsigned)entry->token);
	}

	/*
	 * Reports the completion of a frame the WLAN layer waits for.  A management
	 * frame carries a cookie only when it is a Block Ack action frame the WLAN
	 * layer holds a slot for; the others (the WPA2 engine's) carry cookie 0.
	 */
	if (owner.frame_class == MT792X_TOKEN_EAPOL ||
	    owner.frame_class == MT792X_TOKEN_DATA ||
	    (owner.frame_class == MT792X_TOKEN_MANAGEMENT && owner.cookie != 0U)) {
		acknowledged = 0;
		if (entry->status == 0U)
			acknowledged = 1;

		error = drv_mt792x_report_tx_complete(controller->reports,
						      owner.generation,
						      owner.cookie,
						      acknowledged, 0);
		if (error != 0) {
			/* The queue holds more entries than tokens, so this cannot happen; counts it if it does. */
			counts->complete_lost++;
			due = txrx_log_due(&counts->complete_log_ticks);
			if (due != 0) {
				kern_logf("mt792x: %s tx complete report lost token=%u error=%d\n",
					  txrx_interface(controller),
					  (unsigned)entry->token, error);
			}
		}
	}

	/* Finishes a block-ack preparation when its TID's last token came back. */
	if (owner.tid < WLAN_TID_DATA_COUNT &&
	    controller->connection.tx_ba_draining[owner.tid] != 0U) {
		outstanding = drv_mt792x_token_count_tid(&controller->tokens, owner.tid);
		if (outstanding == 0U)
			drv_mt792x_radio_tid_drained(controller, owner.tid);
	}
}

/*
 * Queues one received frame as a report.
 *
 * Returns ENOBUFS when a data ring finds no free frame slot: the frame stays
 * on the ring.  On an event ring the same shortage drops the frame, and any
 * other trouble drops it on either ring; both return 0.
 */
static int
txrx_frame(
	struct mt792x_controller *controller,
	enum mt792x_rx_role role,
	const struct mt792x_rxd_info *info,
	const uint8_t *packet)
{
	struct mt792x_txrx_counts *counts;
	struct mt792x_report report;
	const uint8_t *frame;
	uint8_t *buffer;
	size_t copied;
	uint16_t slot;
	int error;

	counts = &controller->txrx_counts;

	/* Drops a frame the WLAN layer cannot take. */
	error = drv_mt792x_rxd_deliverable_bands(info, drv_mt792x_devices_rx_band_mask(controller->row));
	if (error == 0) {
		counts->rx_undeliverable++;
		return 0;
	}

	/* Counts the plain frames the chip flagged as a cipher mismatch, to see that the rule is met. */
	if (info->plain_mismatch != 0U)
		counts->rx_plain_mismatch++;

	/* Counts the frames of the second hardware band, to see that a row with two bands receives them. */
	if (info->band_index == 1U)
		counts->rx_band1_frames++;

	/* Drops a frame when there is no queue to put it in. */
	if (controller->reports == NULL) {
		counts->rx_dropped++;
		return 0;
	}

	/* Takes a frame slot to copy the frame into. */
	error = drv_mt792x_report_frame_reserve(controller->reports, &slot, &buffer);

	/*
	 * A data ring keeps the frame for a later call; an event ring must
	 * not stop, because an answer may wait behind the frame.
	 */
	if (error == ENOBUFS) {
		if (role == MT792X_RING_RX_DATA || role == MT792X_RING_RX_DATA2)
			return ENOBUFS;

		counts->rx_dropped++;
		return 0;
	}

	/* Drops the frame when the queue cannot give a slot for another reason. */
	if (error != 0) {
		counts->rx_dropped++;
		return 0;
	}

	/* Locates the 802.11 frame in the packet. */
	frame = packet + info->frame_offset;

	/* Copies the frame; a frame the chip decrypted gets its CCMP header and MIC place back. */
	copied = 0;
	if (info->decrypted != 0U) {
		error = drv_mt792x_frame_ccmp_restore(frame, info->frame_length,
						      info->packet_number,
						      info->key_index, buffer,
						      MT792X_REPORT_FRAME_MAX,
						      &copied);
	} else if (info->frame_length <= MT792X_REPORT_FRAME_MAX) {
		kern_memcpy(buffer, frame, info->frame_length);
		copied = info->frame_length;
		error = 0;
	} else {
		error = ENOBUFS;
	}

	/* Gives the slot back and drops the frame when it could not be copied. */
	if (error != 0) {
		(void)drv_mt792x_report_frame_cancel(controller->reports, slot);
		counts->rx_dropped++;
		return 0;
	}

	/* Describes the report of a frame that is not secured. */
	kern_memset(&report, 0, sizeof(report));
	report.slot = slot;
	report.length = (uint16_t)copied;
	report.rssi_dbm = info->rssi_dbm;
	report.channel = info->channel;

	/* The kind says whom the frame is for: the scan, or the connection. */
	report.kind = txrx_frame_kind(controller, frame, info->frame_length);
	if (report.kind == MT792X_REPORT_SCAN_FRAME)
		report.generation = controller->scan_generation;
	else
		report.generation = controller->connection.generation;

	/* Adds what the chip did to a frame it decrypted: the key it used and the packet number. */
	if (info->decrypted != 0U) {
		report.cipher = WLAN_RADIO_CIPHER_CCMP;
		report.decrypted = 1U;
		report.key_index = info->key_index;
		report.packet_number = info->packet_number;
		report.integrity_error = info->integrity_error;
		if (info->key_index == 0U)
			report.key_generation = controller->connection.pairwise_key_generation;
		else
			report.key_generation = controller->connection.group_key_generation;
	}

	/* Queues the report; the queue gives the slot back when it cannot. */
	error = drv_mt792x_report_frame_commit(controller->reports, &report);
	if (error != 0)
		counts->rx_dropped++;

	/* Succeeded: the frame is queued, or counted as lost. */
	return 0;
}

/*
 * Picks the report kind of a frame: a beacon or probe response while a scan
 * runs is a scan frame unless it comes from the access point of the current
 * connection (that one goes to the connection's link watch as a plain
 * frame); everything else is a plain frame.
 */
static enum mt792x_report_kind
txrx_frame_kind(
	const struct mt792x_controller *controller,
	const uint8_t *frame,
	size_t length)
{
	unsigned subtype;
	int different;

	/* Only a scan in progress turns frames into scan frames. */
	if (controller->scan_active == 0U)
		return MT792X_REPORT_FRAME;

	/* Only a complete management header can be a beacon or a probe response. */
	if (length < MT792X_TXRX_MANAGEMENT_HEADER)
		return MT792X_REPORT_FRAME;
	if ((frame[0] & MT792X_TXRX_TYPE_MASK) != MT792X_TXRX_TYPE_MANAGEMENT)
		return MT792X_REPORT_FRAME;

	subtype = (unsigned)(frame[0] >> MT792X_TXRX_SUBTYPE_SHIFT);
	if (subtype != MT792X_TXRX_SUBTYPE_BEACON &&
	    subtype != MT792X_TXRX_SUBTYPE_PROBE_RESPONSE)
		return MT792X_REPORT_FRAME;

	/* A frame of the connected access point is not a scan result. */
	if (controller->connection.active != 0U) {
		different = kern_memcmp(frame + MT792X_TXRX_BSSID_OFFSET,
					controller->connection.bssid, 6U);
		if (different == 0)
			return MT792X_REPORT_FRAME;
	}

	/* Succeeded: a beacon or probe response of some other access point. */
	return MT792X_REPORT_SCAN_FRAME;
}

/* Reclaims every transmit ring the chip has consumed slots of. */
static void
txrx_reclaim_all(
	struct mt792x_controller *controller)
{
	enum mt792x_ring_role role;

	/* Walks the data, MCU and firmware download rings. */
	for (role = MT792X_RING_TX_DATA;
	     role < MT792X_RING_TX_COUNT;
	     role++) {
		/* Skips a ring the chip does not have. */
		if (controller->tx[role].present == 0U)
			continue;

		/* A refused index is counted and logged by the reclaim itself. */
		(void)drv_mt792x_dma_tx_reclaim(controller, role);
	}
}

/*
 * Tells whether a line of a repeated kind may be logged now, and records
 * the time when it may.
 */
static int
txrx_log_due(
	uint64_t *last_ticks)
{
	uint64_t interval;
	uint64_t now;

	/* Allows one line a second. */
	now = clock_ticks();
	interval = kern_ms_to_ticks(MT792X_TXRX_LOG_MS);
	if (*last_ticks != 0U && now - *last_ticks < interval)
		return 0;

	/* Remembers the time; 0 is reserved for "never". */
	*last_ticks = now;
	if (*last_ticks == 0U)
		*last_ticks = 1U;

	/* Succeeded: the line may be logged. */
	return 1;
}

/* Names the interface for a log line; the name is "(none)" before the net device exists. */
static const char *
txrx_interface(
	const struct mt792x_controller *controller)
{
	/* The net device is made after attach. */
	if (controller->net_device == NULL)
		return "(none)";

	/* Succeeded: the interface's own name. */
	return controller->net_device->name;
}

/*
 * Describes a frame to the chip from the frame's own header.
 *
 * Management frames go to the "ALTX" queue and the other frames to the queue
 * of their TID's access category.  The chip uses the frame's sequence number.
 * A fixed-rate frame is sent at the lowest basic rate of the connection.
 */
static void
txrx_request_build(
	const struct mt792x_controller *controller,
	const uint8_t *frame,
	size_t length,
	size_t header_length,
	uint8_t tid,
	int fixed_rate,
	int protect,
	struct mt792x_txd_request *request)
{
	uint16_t sequence_control;

	kern_memset(request, 0, sizeof(*request));
	request->wcid = controller->connection.ap_wcid;
	request->band_index = controller->connection.band_index;
	request->frame_length = (uint16_t)length;
	request->header_length = (uint8_t)header_length;
	request->frame_type = (uint8_t)((frame[0] >> MT792X_TXRX_FRAME_TYPE_SHIFT) & MT792X_TXRX_FRAME_TYPE_MASK);
	request->frame_subtype = (uint8_t)(frame[0] >> MT792X_TXRX_FRAME_SUBTYPE_SHIFT);

	/* The traffic identifier is a QoS frame's own; others use 0. */
	if (tid < WLAN_TID_DATA_COUNT)
		request->tid = tid;

	/* Management frames take the queue of their own, the others their access category's. */
	if (request->frame_type == MT792X_TXRX_TYPE_MANAGEMENT_CODE)
		request->queue = MT792X_TXQ_ALT;
	else
		request->queue = txrx_queue_of(request->tid);

	/* The chip encrypts a protected frame with the record's key. */
	if (protect != 0)
		request->protect = 1U;

	/* A frame to a group address says so. */
	if ((frame[MT792X_TXRX_ADDRESS1_OFFSET] & 0x01U) != 0U)
		request->multicast = 1U;

	/* The chip numbers nothing: the WLAN layer's sequence number goes out. */
	sequence_control = (uint16_t)((uint16_t)frame[MT792X_TXRX_SEQUENCE_OFFSET] |
				      (uint16_t)((uint16_t)frame[MT792X_TXRX_SEQUENCE_OFFSET + 1U] << 8));
	request->set_sequence = 1U;
	request->sequence = (uint16_t)(sequence_control >> 4);

	/* A fixed-rate frame names its rate. */
	if (fixed_rate != 0) {
		request->fixed_rate = 1U;
		request->rate_code = txrx_rate_word(controller);
	}
}

/*
 * Maps a traffic identifier to the chip's queue of its access category.
 *
 * TIDs 1 and 2 are background, 0 and 3 best effort, 4 and 5 video, 6 and 7
 * voice.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac.h (mt76_connac_lmac_mapping), IEEE Std 802.11-2020 (user
 * priority to access category).
 */
static enum mt792x_txq
txrx_queue_of(
	uint8_t tid)
{
	switch (tid) {
	case 1:
	case 2:
		return MT792X_TXQ_AC_BK;
	case 4:
	case 5:
		return MT792X_TXQ_AC_VI;
	case 6:
	case 7:
		return MT792X_TXQ_AC_VO;
	default:
		break;
	}

	return MT792X_TXQ_AC_BE;
}

/*
 * Gives the rate code of the lowest basic rate of the connection: the
 * lowest of the BSS's basic rates once associated, else the lowest rate every
 * station of the band must support (1 Mbit/s on 2.4 GHz, 6 Mbit/s on 5 GHz).
 *
 * The code is the generation's (the chip's rate word on connac2, the fixed
 * rate table's index on connac3) for the rate's bit in the legacy rate order
 * (1, 2, 5.5, 11, 6, 9, 12, 18, 24, 36, 48, 54).
 */
static uint16_t
txrx_rate_word(
	const struct mt792x_controller *controller)
{
	const struct mt792x_connection *connection;
	uint16_t rates;
	unsigned index;

	connection = &controller->connection;

	/* The basic rates of the BSS, once they are known. */
	rates = 0U;
	if (connection->associated != 0U)
		rates = (uint16_t)(connection->basic_rates & MT792X_TXRX_RATES_MASK);

	/* Before that, the band's lowest required rate. */
	if (rates == 0U) {
		rates = MT792X_TXRX_RATE_LOWEST_2GHZ;
		if (connection->band == WLAN_BAND_5GHZ)
			rates = MT792X_TXRX_RATE_LOWEST_5GHZ;
	}

	/* The lowest rate of the set. */
	for (index = 0U; index < MT792X_TXRX_RATE_COUNT; index++) {
		if ((rates & (1U << index)) != 0U)
			break;
	}

	return drv_mt792x_txd_legacy_rate_code(controller->row->gen, index);
}

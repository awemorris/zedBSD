/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x WLAN radio methods.
 *
 * Declared in mt792x-hw.h.
 *
 * The station is SoftMAC: the WLAN layer asks for scans, connections, frames
 * and keys, and the radio turns them into firmware commands.  The table
 * offers the complete method set the WLAN layer requires: scan, connection,
 * transmit and keys.
 *
 * A connection starts with the BSS and the access point's station record
 * (state "none") and a reservation of the channel for the join; the
 * reservation's grant is waited for inside connect_start.  The association
 * gives the reservation back and describes the BSS, the access point and the
 * station's own group record in the associated state.  Disconnecting undoes
 * what the firmware holds, in reverse; a firmware that is stopped or dead
 * has nothing to undo, and the copy is only forgotten.  What the firmware
 * holds is tracked by flags set before the command that creates it, so a
 * command whose answer was lost is undone as well.
 *
 * The chip encrypts and decrypts with the CCMP keys of the access point's
 * station record (the pairwise key) and of the station's own group record
 * (the group key); a key works from the moment it is installed, and each
 * record holds one key.  The connection keeps, for each kind, the generation
 * of the key in the chip, which the WLAN layer is using, and the generation
 * and bytes of a key installed for a rekey.  A rekey's key is not written to
 * the chip when it is installed: the chip would use it at once, while the
 * frames that finish the rekey are sent under the key in use.  The activation
 * writes it.  A key is deleted from the chip only if it is the one in the
 * chip; a rekey's key that was never activated is only forgotten, and the
 * key of an older generation was overwritten by its successor's activation.
 * Frames to be encrypted are accepted only for the pairwise key in the chip.
 *
 * A scan is one hardware scan per channel.  The WLAN layer starts a channel
 * (scan_channel_start) and the radio sends the scan command, numbered with
 * a 7-bit scan number, and tells the layer the command is on its way.  The
 * firmware dwells and probes by itself and ends the channel with a scan-done
 * event; the radio matches the event's number with the scan it sent and
 * tells the layer the channel is complete.  The firmware reports the beacons
 * and probe responses it heard as frames, which the receive path files under
 * the scan while scan_active is set; scan_stop ends the scan, cancelling the
 * channel scan that is still running.  A beacon-loss event of the connection
 * is queued as a link loss.
 *
 * Stopping the adapter is shared by three callers.  The network device's
 * close and the WLAN layer's retry of a close that failed both go through
 * stop_retry, which first lets the WLAN layer retire what it holds while the
 * firmware still answers, then stops the hardware with the station held
 * quiesced, then confirms the retirement.  The WLAN layer's own quiesce (at
 * detach) stops the hardware without that bracket, because the layer
 * already holds the station.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/thread.h>
#include <drivers/kapi/net/wlan-link.h>
#include <drivers/kapi/net/wlan.h>

#include "mt792x-caps.h"
#include "mt792x-cmdbss.h"
#include "mt792x-cmdfw.h"
#include "mt792x-cmdscan.h"
#include "mt792x-devices.h"
#include "mt792x-hw.h"
#include "mt792x-regd.h"
#include "mt792x-report.h"

/* How long the WLAN layer's close may stay busy before the stop is given up, in ms. */
#define MT792X_RADIO_CLOSE_WAIT_MS 5000U

/* How long the radio LED command is given to leave the ring before the reset, in us. */
#define MT792X_RADIO_LED_SETTLE_US 2000U

/* How often a command that did not fit its buffer is logged, at most, in ms. */
#define MT792X_RADIO_BUILD_LOG_MS 1000U

/* The firmware's index of the station interface's BSS. */
#define MT792X_RADIO_SCAN_BSS 0U

/* The scan numbers are 7 bits. */
#define MT792X_RADIO_SCAN_NUMBER_MASK 0x7fU

/* How long a scan command that no sequence number is free for waits for one, at most, in ms. */
#define MT792X_RADIO_SEND_WAIT_MS 200U

/* How many packets the rings are serviced for while a command waits for a sequence number. */
#define MT792X_RADIO_POLL_BUDGET 32U

/* How long the radio sleeps between two tries to send a command, in us. */
#define MT792X_RADIO_RETRY_US 1000U

/* The largest payload of the BSS and station record commands (the builders' scratch size). */
#define MT792X_RADIO_PAYLOAD_MAX 512U

/* How long the teardown of a connection may take when the WLAN layer gives no deadline, in ms. */
#define MT792X_RADIO_LEAVE_WAIT_MS 2000U

/* The longest channel reservation asked for the join, in ms. */
#define MT792X_RADIO_ROC_MAX_MS 1000U

/* The largest payload of the reservation grant event this file reads. */
#define MT792X_RADIO_ROC_EVENT_MAX 64U

/* The DTIM period given to the firmware: the access point's is not known to the WLAN layer. */
#define MT792X_RADIO_DTIM_PERIOD 1U

/* The legacy rate bits (1, 2, 5.5, 11, 6, 9, 12, 18, 24, 36, 48, 54 Mbit/s). */
#define MT792X_RADIO_RATES_MASK 0x0fffU
#define MT792X_RADIO_RATES_2GHZ 0x0fffU
#define MT792X_RADIO_RATES_5GHZ 0x0ff0U

/* The rates every station of the band must support: 1, 2, 5.5, 11 on 2.4 GHz; 6, 12, 24 on 5 GHz. */
#define MT792X_RADIO_REQUIRED_2GHZ 0x000fU
#define MT792X_RADIO_REQUIRED_5GHZ 0x0150U

/* The rates of the OFDM modulation. */
#define MT792X_RADIO_RATES_OFDM 0x0ff0U

/* The signal value of the station record: 2 * dBm + 220, at most 220. */
#define MT792X_RADIO_RCPI_OFFSET 220
#define MT792X_RADIO_RCPI_MAX 220

/*
 * The states of a block-ack session in the connection copy.  A transmit
 * session goes none, preparing (waiting for the TID's tokens), prepared,
 * starting (the firmware's answer is awaited), operational, stopping and
 * back to none; a receive session goes none, starting, open.
 */
#define MT792X_RADIO_BA_NONE 0U
#define MT792X_RADIO_TX_PREPARING 1U
#define MT792X_RADIO_TX_PREPARED 2U
#define MT792X_RADIO_TX_STARTING 3U
#define MT792X_RADIO_TX_OPERATIONAL 4U
#define MT792X_RADIO_TX_STOPPING 5U
#define MT792X_RADIO_RX_STARTING 1U
#define MT792X_RADIO_RX_OPEN 2U

/* The largest window a session takes (the WLAN layer's reorder limit) and the sequence number range. */
#define MT792X_RADIO_BA_WINDOW_MAX 64U
#define MT792X_RADIO_BA_SEQUENCE_MASK 0x0fffU

/* How long a TID's block-ack preparation may wait for its tokens when the WLAN layer gives no deadline, in ms. */
#define MT792X_RADIO_BA_PREPARE_MS 1000U

/* Where the sequence control sits in a QoS data frame's header (two bytes). */
#define MT792X_RADIO_SEQUENCE_OFFSET 22U

/* The HE MCS map that says no stream is supported. */
#define MT792X_RADIO_HE_MAP_NONE 0xffffU

/* The channels the firmware and the driver know: the radar channels are listed, and only scanned passively. */
#define MT792X_RADIO_REGD_OPTIONS MT792X_REGD_INCLUDE_RADAR

/* How many scan-done events and unknown events are logged for their raw bytes. */
#define MT792X_RADIO_SCAN_DONE_LOG_MAX 4U
#define MT792X_RADIO_UNKNOWN_LOG_MAX 8U

static int radio_scan_channel_start(void *context, uint64_t generation, uint32_t step_index, uint32_t channel, uint64_t step_deadline_ticks);
static int radio_scan_stop(void *context, uint64_t generation);
static int radio_connect_start(void *context, uint64_t generation, const struct wlan_bss_record *bss, uint64_t deadline_ticks);
static int radio_disconnect(void *context, uint64_t generation);
static int radio_management_transmit(void *context, uint64_t generation, const uint8_t *frame, size_t length, uint64_t deadline_ticks);
static int radio_association_set(void *context, uint64_t generation, const uint8_t bssid[6], uint16_t aid, uint64_t deadline_ticks);
static int radio_association_clear(void *context, uint64_t generation, uint64_t deadline_ticks);
static int radio_frame_transmit(void *context, const struct wlan_radio_tx_request *request);
static int radio_key_install(void *context, const struct wlan_radio_key_request *request);
static int radio_key_delete(void *context, uint64_t generation, enum wlan_radio_key_kind kind, uint8_t key_index, uint64_t key_generation, uint64_t deadline_ticks);
static int radio_keys_activate(void *context, uint64_t generation, uint64_t pairwise_key_generation, uint64_t group_key_generation, uint64_t deadline_ticks);
static int radio_quiesce(void *context);
static int radio_stop_retry(void *context);
static int radio_station_close(struct wlan_station *station);
static int radio_stop_locked(struct mt792x_controller *controller, struct wlan_station *station, int led);
static void radio_led_off(struct mt792x_controller *controller);
static void radio_build_failed(struct mt792x_controller *controller, const char *what, int error);
static int radio_available(const struct mt792x_controller *controller);
static int radio_channel_band(uint32_t channel, uint8_t *band, uint8_t *active);
static int radio_command_send(struct mt792x_controller *controller, const struct mt792x_mcu_command *command, const uint8_t *payload, size_t length, uint64_t deadline_ticks);
static const char *radio_interface(const struct mt792x_controller *controller);
static void radio_scan_done(struct mt792x_controller *controller, const struct mt792x_mcu_event *event);
static void radio_beacon_lost(struct mt792x_controller *controller, const struct mt792x_mcu_event *event);
static void radio_scan_partial(struct mt792x_controller *controller, const struct mt792x_mcu_event *event);
static void radio_event_unknown(struct mt792x_controller *controller, const struct mt792x_mcu_event *event);
static int radio_command_wait(struct mt792x_controller *controller, const struct mt792x_mcu_command *command, const uint8_t *payload, size_t length, uint64_t deadline_ticks);
static int radio_bss_send(struct mt792x_controller *controller, const struct mt792x_bss_info *info, uint64_t deadline_ticks);
static int radio_station_send(struct mt792x_controller *controller, const struct mt792x_sta_info *info, uint64_t deadline_ticks);
static int radio_beacon_filter_send(struct mt792x_controller *controller, const struct mt792x_bss_info *bss, uint64_t deadline_ticks);
static int radio_beacon_abort_send(struct mt792x_controller *controller, uint64_t deadline_ticks);
static void radio_bss_base(const struct mt792x_controller *controller, struct mt792x_bss_info *info);
static void radio_connection_begin(struct mt792x_controller *controller, uint64_t generation, const struct wlan_bss_record *bss, uint8_t band);
static void radio_connection_reset(struct mt792x_controller *controller);
static int radio_connection_join(struct mt792x_controller *controller, uint64_t deadline_ticks);
static int radio_roc_acquire(struct mt792x_controller *controller, uint64_t deadline_ticks);
static int radio_roc_abort(struct mt792x_controller *controller, uint64_t deadline_ticks);
static int radio_channel_set(struct mt792x_controller *controller, uint64_t deadline_ticks);
static uint8_t radio_width_max(const struct mt792x_controller *controller);
static uint16_t radio_basic_rates(uint8_t band, uint16_t legacy_rates);
static uint8_t radio_rcpi(int32_t rssi_dbm);
static int radio_association_values(const struct mt792x_controller *controller, struct mt792x_bss_info *bss_info, struct mt792x_sta_caps *caps, uint16_t *basic_rates);
static int radio_association_join(struct mt792x_controller *controller, uint16_t aid, uint64_t deadline_ticks);
static int radio_leave_check(struct mt792x_controller *controller, int error);
static int radio_connection_leave(struct mt792x_controller *controller, uint64_t deadline_ticks);
static void radio_connection_abandon(struct mt792x_controller *controller);
static int radio_frame_send(struct mt792x_controller *controller, uint64_t generation, uint64_t cookie, enum wlan_radio_frame_class frame_class, uint8_t tid, int encrypted, uint64_t key_generation, const uint8_t *frame, size_t length, uint64_t deadline_ticks);
static int radio_key_send(struct mt792x_controller *controller, uint16_t wcid, uint8_t key_index, const uint8_t *key, uint64_t deadline_ticks);
static void radio_key_forget(struct mt792x_connection *connection, enum wlan_radio_key_kind kind);
static int radio_key_activate(struct mt792x_controller *controller, enum wlan_radio_key_kind kind, uint64_t deadline_ticks);
static const char *radio_key_name(enum wlan_radio_key_kind kind);
static void radio_roc_granted(struct mt792x_controller *controller, const struct mt792x_mcu_event *event);
static void radio_roc_band_note(struct mt792x_controller *controller, const uint8_t *payload, size_t length);
static int radio_security_set(struct mt792x_controller *controller, uint64_t deadline_ticks);
static int radio_link_capabilities_set(void *context, uint64_t generation, const struct wlan_link_capabilities *link, uint64_t deadline_ticks);
static int radio_rx_ba_start(void *context, uint64_t generation, uint8_t tid, uint16_t start_sequence, uint16_t window, uint64_t deadline_ticks);
static int radio_rx_ba_stop(void *context, uint64_t generation, uint8_t tid);
static int radio_tx_ba_prepare(void *context, uint64_t generation, uint8_t tid, uint64_t deadline_ticks);
static int radio_tx_ba_operational(void *context, uint64_t generation, uint8_t tid, uint16_t window, uint64_t deadline_ticks);
static int radio_tx_ba_stop(void *context, uint64_t generation, uint8_t tid);
static int radio_ba_ready(const struct mt792x_controller *controller, uint64_t generation, uint8_t tid);
static int radio_ba_send(struct mt792x_controller *controller, uint8_t tid, int enable, int originator, uint16_t window, uint16_t start_sequence, uint8_t purpose, uint64_t deadline_ticks);
static int radio_command_queue(struct mt792x_controller *controller, const struct mt792x_mcu_command *command, const uint8_t *payload, size_t length, uint8_t purpose, uint8_t tid, uint64_t deadline_ticks);
static void radio_tx_sequence_note(struct mt792x_connection *connection, uint8_t tid, const uint8_t *frame, size_t length);
static void radio_he_maps(const struct mt792x_controller *controller, uint8_t band, uint16_t *map_80, uint16_t *map_160);
static const char *radio_mode_name(uint8_t mode);

/*
 * The radio methods given to the WLAN layer.
 *
 * The restart method stays empty here: only the recovery asks for a restart,
 * and the PCI module adds its own to the copy it gives the WLAN layer.
 */
const struct wlan_radio_ops drv_mt792x_radio_ops = {
	radio_scan_channel_start,
	radio_scan_stop,
	radio_connect_start,
	radio_disconnect,
	radio_management_transmit,
	radio_association_set,
	radio_association_clear,
	radio_frame_transmit,
	radio_key_install,
	radio_key_delete,
	radio_keys_activate,
	radio_quiesce,
	radio_stop_retry,
	NULL,
	NULL,
	NULL,
	radio_link_capabilities_set,
	radio_rx_ba_start,
	radio_rx_ba_stop,
	radio_tx_ba_prepare,
	radio_tx_ba_operational,
	radio_tx_ba_stop
};

/*
 * Handles an unsolicited event of the firmware.
 *
 * The end of a channel scan completes the channel in the WLAN layer, the
 * loss of the connection's beacons is queued as a link loss, and the grant of
 * a channel reservation is noted for the connection that holds it.  Any other
 * event is only logged for the first few, so a new kind shows up without
 * flooding the log.  The lifecycle lock is held.
 */
void
drv_mt792x_radio_event(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	/* Ignores a missing controller or event. */
	if (controller == NULL || event == NULL)
		return;

	/* The generation's own numbers say what the event is. */
	switch (drv_mt792x_mcu_event_identify(controller->row->gen, event)) {
	case MT792X_MCU_EVENT_ID_SCAN_DONE:
		radio_scan_done(controller, event);
		return;
	case MT792X_MCU_EVENT_ID_BEACON_LOSS:
		radio_beacon_lost(controller, event);
		return;
	case MT792X_MCU_EVENT_ID_ROC_GRANT:
		radio_roc_granted(controller, event);
		return;
	case MT792X_MCU_EVENT_ID_DEBUG:
		/* The firmware's log messages were counted by the queue and are dropped. */
		return;
	case MT792X_MCU_EVENT_ID_TX_DONE:
		controller->tx_done_events++;
		return;
	default:
		break;
	}

	/* Anything else is not this module's. */
	radio_event_unknown(controller, event);
}

/*
 * Takes the answer of a block-ack command.
 *
 * Only the commands that carry a purpose come here (the table step of a
 * session is ignored).  An answer of another generation, of a session that
 * is no longer waiting for it or after the connection ended is dropped.  The
 * answer settles the session's state and is reported to the WLAN layer; a
 * refusal or a missing answer fails the start, and a stop is reported
 * stopped whatever the answer was, since the session is gone from the
 * driver's view either way.  It sends no command.
 */
void
drv_mt792x_radio_async_done(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_async *slot,
	int error,
	int32_t status)
{
	struct mt792x_connection *connection;
	uint8_t tid;
	int result;

	/* Ignores a missing controller or slot. */
	if (controller == NULL || slot == NULL)
		return;

	/* Only the live connection's answers count. */
	connection = &controller->connection;
	if (connection->active == 0U || slot->generation != connection->generation)
		return;
	if (controller->station_attached == 0U || controller->station == NULL)
		return;

	tid = slot->tid;
	if (tid >= WLAN_TID_DATA_COUNT)
		return;

	/* A transport error or a refusal is a failed command. */
	result = error;
	if (result == 0 && status != 0)
		result = EIO;

	/* The answer of a receive session's start. */
	if (slot->purpose == MT792X_MCU_PURPOSE_RX_BA) {
		if (connection->rx_ba_state[tid] != MT792X_RADIO_RX_STARTING)
			return;

		if (result == 0) {
			connection->rx_ba_state[tid] = MT792X_RADIO_RX_OPEN;
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"mt792x: %s block-ack rx tid %u open\n",
				radio_interface(controller), (unsigned)tid);
		} else {
			connection->rx_ba_state[tid] = MT792X_RADIO_BA_NONE;
			kern_logf("mt792x: %s block-ack rx tid %u start failed error=%d status=%d\n",
				  radio_interface(controller), (unsigned)tid, result, (int)status);
		}

		(void)wlan_station_report_rx_ba(controller->station, connection->generation,
						tid, result);
		return;
	}

	/* The answer of a transmit session's start. */
	if (slot->purpose == MT792X_MCU_PURPOSE_TX_BA_ON) {
		if (connection->tx_ba_state[tid] != MT792X_RADIO_TX_STARTING)
			return;

		if (result == 0) {
			connection->tx_ba_state[tid] = MT792X_RADIO_TX_OPERATIONAL;
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"mt792x: %s block-ack tx tid %u operational\n",
				radio_interface(controller), (unsigned)tid);
			(void)wlan_station_report_tx_ba(controller->station, connection->generation,
							tid, WLAN_BA_OPERATIONAL, 0U, 0);
		} else {
			connection->tx_ba_state[tid] = MT792X_RADIO_BA_NONE;
			kern_logf("mt792x: %s block-ack tx tid %u start failed error=%d status=%d\n",
				  radio_interface(controller), (unsigned)tid, result, (int)status);
			(void)wlan_station_report_tx_ba(controller->station, connection->generation,
							tid, WLAN_BA_FAILED, 0U, result);
		}
		return;
	}

	/* The answer of a transmit session's stop. */
	if (slot->purpose == MT792X_MCU_PURPOSE_TX_BA_OFF) {
		if (connection->tx_ba_state[tid] != MT792X_RADIO_TX_STOPPING)
			return;

		connection->tx_ba_state[tid] = MT792X_RADIO_BA_NONE;
		/* A close the firmware refused is told on the console. */
		if (result != 0 || status != 0) {
			kern_logf("mt792x: %s block-ack tx tid %u stopped error=%d status=%d\n",
				  radio_interface(controller), (unsigned)tid, result, (int)status);
		} else {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"mt792x: %s block-ack tx tid %u stopped error=%d status=%d\n",
				radio_interface(controller), (unsigned)tid, result, (int)status);
		}
		(void)wlan_station_report_tx_ba(controller->station, connection->generation,
						tid, WLAN_BA_STOPPED, 0U, 0);
	}
}

/*
 * Ends a TID's block-ack preparation when its last token came back.
 *
 * The preparation waited for the TID's frames in the chip; the session may
 * start now, at the sequence number after the last frame sent.  A TID that
 * is not being prepared is left alone.  It sends no command.
 */
void
drv_mt792x_radio_tid_drained(
	struct mt792x_controller *controller,
	uint8_t tid)
{
	struct mt792x_connection *connection;

	/* Ignores a missing controller or a TID that has no session. */
	if (controller == NULL || tid >= WLAN_TID_DATA_COUNT)
		return;

	connection = &controller->connection;
	if (connection->active == 0U || connection->tx_ba_draining[tid] == 0U)
		return;
	if (connection->tx_ba_state[tid] != MT792X_RADIO_TX_PREPARING)
		return;
	if (controller->station_attached == 0U || controller->station == NULL)
		return;

	/* The queue is empty: the preparation is over. */
	connection->tx_ba_draining[tid] = 0U;
	connection->tx_ba_deadline[tid] = 0U;
	connection->tx_ba_state[tid] = MT792X_RADIO_TX_PREPARED;

	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s block-ack tx tid %u prepared sequence=%u\n",
		radio_interface(controller), (unsigned)tid,
		(unsigned)connection->tx_ba_start[tid]);
	(void)wlan_station_report_tx_ba(controller->station, connection->generation, tid,
					WLAN_BA_PREPARED, connection->tx_ba_start[tid], 0);
}

/*
 * Forgets the connection copy without sending commands.
 *
 * The generation is kept, so a later report of the old generation is still
 * recognized as old.
 */
void
drv_mt792x_radio_forget(
	struct mt792x_controller *controller)
{
	uint64_t generation;

	/* Does nothing for a missing controller. */
	if (controller == NULL)
		return;

	/* Clears the copy but keeps the generation. */
	generation = controller->connection.generation;
	kern_memset(&controller->connection, 0, sizeof(controller->connection));
	controller->connection.generation = generation;

	/* The band index and the security go back to what a new connection starts with. */
	controller->connection.band_index = drv_mt792x_devices_band_index(controller->row, WLAN_BAND_2GHZ);
	controller->connection.security = MT792X_BSS_SECURITY_OPEN;

	/* A scan that was running is over with the epoch. */
	controller->scan_active = 0U;
	controller->scan_outstanding = 0U;
}

/*
 * Starts the hardware scan of one channel.
 *
 * The scan is numbered, the command is sent, and the WLAN layer is told the
 * command is on its way; the firmware's scan-done event completes the
 * channel.  A channel that may not be probed is scanned passively.  Frames
 * heard from now on until scan_stop are the scan's.  The WLAN layer calls
 * scan_stop after a start that failed too.
 */
static int
radio_scan_channel_start(
	void *context,
	uint64_t generation,
	uint32_t step_index,
	uint32_t channel,
	uint64_t step_deadline_ticks)
{
	struct mt792x_controller *controller;
	struct mt792x_scan_request request;
	struct mt792x_mcu_command command;
	uint8_t *payload;
	size_t length;
	uint8_t band;
	uint8_t active;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Finds the channel's band and whether it may be probed. */
	error = radio_channel_band(channel, &band, &active);
	if (error != 0)
		return error;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a running adapter with a station scans. */
	error = radio_available(controller);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* The WLAN layer starts a channel only after the last one completed. */
	if (controller->scan_outstanding != 0U) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* Numbers the scan. */
	controller->scan_seq = (uint8_t)((controller->scan_seq + 1U) & MT792X_RADIO_SCAN_NUMBER_MASK);

	/* Builds the command. */
	kern_memset(&request, 0, sizeof(request));
	request.seq = controller->scan_seq;
	request.bss_index = MT792X_RADIO_SCAN_BSS;
	request.band = band;
	request.channel = (uint8_t)channel;
	request.active = active;
	request.band_index = drv_mt792x_devices_band_index(controller->row, band);

	payload = controller->radio_payload;
	error = drv_mt792x_cmd_scan_build(controller->row->gen, &request, payload,
					  sizeof(controller->radio_payload), &length, &command);
	if (error != 0) {
		radio_build_failed(controller, "scan", error);
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* The frames that come from now on belong to this scan. */
	controller->scan_active = 1U;
	controller->scan_generation = generation;
	controller->scan_step = step_index;
	controller->scan_hw_seq = request.seq;
	controller->scan_outstanding = 1U;

	/* Sends it. */
	error = radio_command_send(controller, &command, payload, length,
				   step_deadline_ticks);
	if (error != 0) {
		controller->scan_outstanding = 0U;
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Tells the WLAN layer the channel is being scanned. */
	error = wlan_station_report_scan_channel_ready(controller->station, generation,
						       step_index);
	mutex_unlock(&controller->lifecycle_lock);

	/* A scan the layer already gave up is not this radio's failure. */
	if (error == ESTALE)
		return 0;

	return error;
}

/*
 * Ends the scan: cancels the channel scan that is still running and stops
 * filing frames under the scan.
 *
 * An adapter that is not running, or whose firmware is dead, has nothing to
 * cancel.  A cancel that cannot be sent leaves the scan as it is, for the
 * WLAN layer to retry.
 */
static int
radio_scan_stop(
	void *context,
	uint64_t generation)
{
	struct mt792x_controller *controller;
	struct mt792x_mcu_command command;
	uint8_t *payload;
	size_t length;
	uint64_t deadline;
	int error;

	(void)generation;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	mutex_lock(&controller->lifecycle_lock);

	/* Nothing is left to stop. */
	if (controller->scan_active == 0U && controller->scan_outstanding == 0U) {
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* Cancels the channel scan the firmware may still be running. */
	if (controller->scan_outstanding != 0U && controller->state == MT792X_STATE_RUNNING) {
		payload = controller->radio_payload;
		error = drv_mt792x_cmd_scan_cancel_build(controller->row->gen,
							 controller->scan_hw_seq, payload,
							 sizeof(controller->radio_payload), &length,
							 &command);
		if (error != 0)
			radio_build_failed(controller, "scan cancel", error);
		if (error == 0) {
			deadline = clock_ticks() + kern_ms_to_ticks(MT792X_RADIO_SEND_WAIT_MS);
			error = radio_command_send(controller, &command, payload,
						   length, deadline);
		}

		/* A dead firmware has nothing to cancel. */
		if (error == EIO)
			error = 0;

		/* Any other failure is retried by the WLAN layer. */
		if (error != 0) {
			mutex_unlock(&controller->lifecycle_lock);
			return error;
		}
	}

	/* Frames heard from now on are not the scan's. */
	controller->scan_outstanding = 0U;
	controller->scan_active = 0U;
	mutex_unlock(&controller->lifecycle_lock);

	/* Succeeded: the scan is over. */
	return 0;
}

/*
 * Starts a connection: the BSS and the access point's station record are
 * created and the channel is held for the join.
 *
 * The WLAN layer retires a connection only when this method succeeded, so a
 * start that fails undoes what it did itself.  A connection of an older
 * generation that was never retired is retired first.  The grant of the
 * channel reservation is waited for here, until the deadline.
 */
static int
radio_connect_start(
	void *context,
	uint64_t generation,
	const struct wlan_bss_record *bss,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;
	uint64_t leave_deadline;
	uint8_t band;
	uint8_t active;
	int error;

	/* Refuses a missing controller or description. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (bss == NULL)
		return EINVAL;

	/* Finds the channel's band; a channel the table forbids is not joined. */
	error = radio_channel_band(bss->channel, &band, &active);
	if (error != 0)
		return error;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a running adapter with a station connects. */
	error = radio_available(controller);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* A second start of one generation is refused. */
	if (controller->connection.active != 0U &&
	    controller->connection.generation == generation) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* A connection of an older generation that nobody retired is retired first. */
	if (controller->connection.active != 0U) {
		leave_deadline = clock_ticks() + kern_ms_to_ticks(MT792X_RADIO_LEAVE_WAIT_MS);
		error = radio_connection_leave(controller, leave_deadline);
		if (error != 0) {
			mutex_unlock(&controller->lifecycle_lock);
			return error;
		}
	}

	/* Creates the connection in the firmware. */
	radio_connection_begin(controller, generation, bss, band);
	error = radio_connection_join(controller, deadline_ticks);

	/* A start that failed leaves nothing behind. */
	if (error != 0) {
		kern_logf("mt792x: %s connect failed error=%d\n",
			  radio_interface(controller), error);
		radio_connection_abandon(controller);
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Succeeded: the connection exists and the channel is held. */
	return 0;
}

/*
 * Retires the connection of the generation: undoes what the firmware holds.
 *
 * The WLAN layer gives no deadline, so it takes at most the teardown bound;
 * a failure is retried by the WLAN layer.
 */
static int
radio_disconnect(
	void *context,
	uint64_t generation)
{
	struct mt792x_controller *controller;
	uint64_t leave_deadline;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	mutex_lock(&controller->lifecycle_lock);

	/* A generation this radio holds nothing for has nothing to retire. */
	if (controller->connection.active == 0U ||
	    controller->connection.generation != generation) {
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* Undoes the connection. */
	leave_deadline = clock_ticks() + kern_ms_to_ticks(MT792X_RADIO_LEAVE_WAIT_MS);
	error = radio_connection_leave(controller, leave_deadline);
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a teardown that did not finish, for the WLAN layer to retry. */
	if (error != 0)
		return error;

	/* Succeeded: the connection is retired. */
	return 0;
}

/* Sends an authentication, association or other management frame of the connection. */
static int
radio_management_transmit(
	void *context,
	uint64_t generation,
	const uint8_t *frame,
	size_t length,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;
	int error;

	/* Refuses a missing controller or frame. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (frame == NULL)
		return EINVAL;

	/* Queues the frame. */
	mutex_lock(&controller->lifecycle_lock);
	error = radio_frame_send(controller, generation, 0U, WLAN_RADIO_FRAME_MANAGEMENT,
				 WLAN_TID_NONE, 0, 0U, frame, length, deadline_ticks);
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a frame that could not be queued. */
	if (error != 0)
		return error;

	/* Succeeded: the chip has the frame. */
	return 0;
}

/*
 * Records the association in the firmware: the channel reservation is given
 * back, the BSS is described in its connected state, and the access point's
 * and the station's own group records are written.
 */
static int
radio_association_set(
	void *context,
	uint64_t generation,
	const uint8_t bssid[6],
	uint16_t aid,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;
	int different;
	int error;

	/* Refuses a missing controller or address. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (bssid == NULL)
		return EINVAL;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a running adapter associates. */
	error = radio_available(controller);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Only the connection that was started is associated. */
	different = kern_memcmp(controller->connection.bssid, bssid, 6U);
	if (controller->connection.active == 0U ||
	    controller->connection.generation != generation ||
	    different != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return ESTALE;
	}

	/* Writes the association into the firmware. */
	error = radio_association_join(controller, aid, deadline_ticks);
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a failure; the WLAN layer clears what was written. */
	if (error != 0)
		return error;

	/* Succeeded: the firmware holds the association. */
	return 0;
}

/* Clears the association: the same teardown as a disconnect, bounded by the WLAN layer's deadline. */
static int
radio_association_clear(
	void *context,
	uint64_t generation,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	mutex_lock(&controller->lifecycle_lock);

	/* A generation this radio holds nothing for has nothing to clear. */
	if (controller->connection.active == 0U ||
	    controller->connection.generation != generation) {
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* Undoes the connection. */
	error = radio_connection_leave(controller, deadline_ticks);
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a teardown that did not finish, for the WLAN layer to retry. */
	if (error != 0)
		return error;

	/* Succeeded: the association is cleared. */
	return 0;
}

/*
 * Sends a data or EAPOL frame of the connection.
 *
 * A frame the chip is to encrypt must name the pairwise key it was built for
 * (key index 0, the generation that is in the chip).
 */
static int
radio_frame_transmit(
	void *context,
	const struct wlan_radio_tx_request *request)
{
	struct mt792x_controller *controller;
	int encrypted;
	int error;

	/* Refuses a missing controller or request. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (request == NULL || request->frame == NULL)
		return EINVAL;

	/* Only the pairwise key encrypts a frame; frames to the group are never sent. */
	encrypted = 0;
	if (request->encrypted != 0U)
		encrypted = 1;
	if (encrypted != 0 && request->key_index != 0U)
		return EINVAL;

	/* Queues the frame. */
	mutex_lock(&controller->lifecycle_lock);
	error = radio_frame_send(controller, request->generation, request->cookie,
				 request->frame_class, request->tid,
				 encrypted, request->key_generation,
				 request->frame, request->length, request->deadline_ticks);
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a frame that could not be queued. */
	if (error != 0)
		return error;

	/* Succeeded: the chip has the frame. */
	return 0;
}

/* Keeps the agreed link for the association that follows. */
static int
radio_link_capabilities_set(
	void *context,
	uint64_t generation,
	const struct wlan_link_capabilities *link,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;

	(void)deadline_ticks;

	/* Refuses a missing controller or link. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (link == NULL)
		return EINVAL;

	mutex_lock(&controller->lifecycle_lock);

	/* Only the connection that was started takes a link. */
	if (controller->connection.active == 0U ||
	    controller->connection.generation != generation) {
		mutex_unlock(&controller->lifecycle_lock);
		return ESTALE;
	}

	/* Copies the link for the association's commands. */
	controller->connection.link = *link;
	controller->connection.has_link = 1U;
	mutex_unlock(&controller->lifecycle_lock);

	/* Succeeded: the link is kept. */
	return 0;
}

/*
 * Opens the receive block-ack session of a TID the access point asked for.
 *
 * The firmware is told with two commands, the second of which carries the
 * answer that is reported; the window and the first sequence number are the
 * WLAN layer's reorder buffer's.  A session still being opened is refused;
 * one that is open is opened again with the new values.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/main.c (mt7921_ampdu_action, receive start) and mt76_connac_mcu.c
 * (mt76_connac_mcu_sta_ba).
 */
static int
radio_rx_ba_start(
	void *context,
	uint64_t generation,
	uint8_t tid,
	uint16_t start_sequence,
	uint16_t window,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;
	struct mt792x_connection *connection;
	int error;

	/* Refuses a missing controller and values the firmware cannot take. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (window == 0U || window > MT792X_RADIO_BA_WINDOW_MAX)
		return EINVAL;
	if (start_sequence > MT792X_RADIO_BA_SEQUENCE_MASK)
		return EINVAL;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a TID of the live association has a session. */
	error = radio_ba_ready(controller, generation, tid);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	connection = &controller->connection;
	if (connection->rx_ba_state[tid] == MT792X_RADIO_RX_STARTING) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* Asks the firmware; the answer settles the state. */
	connection->rx_ba_state[tid] = MT792X_RADIO_RX_STARTING;
	error = radio_ba_send(controller, tid, 1, 0, window, start_sequence,
			      MT792X_MCU_PURPOSE_RX_BA, deadline_ticks);
	if (error != 0)
		connection->rx_ba_state[tid] = MT792X_RADIO_BA_NONE;
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a command that could not be queued. */
	if (error != 0)
		return error;

	/* Succeeded: the session's opening is on its way. */
	return 0;
}

/*
 * Closes the receive block-ack session of a TID.
 *
 * The firmware's answer is not reported: the WLAN layer closes its own side
 * at once.  A TID without a session sends nothing.
 */
static int
radio_rx_ba_stop(
	void *context,
	uint64_t generation,
	uint8_t tid)
{
	struct mt792x_controller *controller;
	struct mt792x_connection *connection;
	uint64_t deadline;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a TID of the live association has a session. */
	error = radio_ba_ready(controller, generation, tid);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* A TID without a session has nothing to close. */
	connection = &controller->connection;
	if (connection->rx_ba_state[tid] == MT792X_RADIO_BA_NONE) {
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* Closes it; nobody waits for the answer. */
	connection->rx_ba_state[tid] = MT792X_RADIO_BA_NONE;
	deadline = clock_ticks() + kern_ms_to_ticks(MT792X_RADIO_SEND_WAIT_MS);
	error = radio_ba_send(controller, tid, 0, 0, 0U, 0U, MT792X_MCU_PURPOSE_IGNORE, deadline);
	mutex_unlock(&controller->lifecycle_lock);

	/* A close that could not be queued is told on the console. */
	if (error != 0) {
		kern_logf("mt792x: %s block-ack rx tid %u stopped error=%d\n",
			  radio_interface(controller), (unsigned)tid, error);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"mt792x: %s block-ack rx tid %u stopped error=%d\n",
			radio_interface(controller), (unsigned)tid, error);
	}

	/* Reports a command that could not be queued. */
	if (error != 0)
		return error;

	/* Succeeded: the session's closing is on its way. */
	return 0;
}

/*
 * Stops a TID's queue and reports the sequence number its session starts at.
 *
 * Frames of the TID already in the chip are waited for: while any token of
 * the TID is out the TID takes no new frame (the transmit path refuses it),
 * and the transmit completion that returns the last token reports the
 * preparation done.  A TID with nothing out is reported at once.  The
 * deadline is the WLAN layer's; the transmit watchdog fails the preparation
 * when it passes.  The number is the one after the last frame this driver
 * sent on the TID, 0 when it sent none.
 */
static int
radio_tx_ba_prepare(
	void *context,
	uint64_t generation,
	uint8_t tid,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;
	struct mt792x_connection *connection;
	uint64_t limit;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a TID of the live association has a session. */
	error = radio_ba_ready(controller, generation, tid);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Only an idle TID is prepared. */
	connection = &controller->connection;
	if (connection->tx_ba_state[tid] != MT792X_RADIO_BA_NONE) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	connection->tx_ba_start[tid] = connection->tx_next_sequence[tid];

	/* A TID with no token out is ready now. */
	if (drv_mt792x_token_count_tid(&controller->tokens, tid) == 0U) {
		connection->tx_ba_state[tid] = MT792X_RADIO_TX_PREPARED;
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"mt792x: %s block-ack tx tid %u prepared sequence=%u\n",
			radio_interface(controller), (unsigned)tid,
			(unsigned)connection->tx_ba_start[tid]);
		(void)wlan_station_report_tx_ba(controller->station, generation, tid,
						WLAN_BA_PREPARED, connection->tx_ba_start[tid], 0);
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* Otherwise waits for the tokens, until the deadline. */
	limit = deadline_ticks;
	if (limit == 0U)
		limit = clock_ticks() + kern_ms_to_ticks(MT792X_RADIO_BA_PREPARE_MS);

	connection->tx_ba_state[tid] = MT792X_RADIO_TX_PREPARING;
	connection->tx_ba_draining[tid] = 1U;
	connection->tx_ba_deadline[tid] = limit;
	mutex_unlock(&controller->lifecycle_lock);

	/* Succeeded: the preparation is under way. */
	return 0;
}

/*
 * Lets the firmware aggregate a prepared TID.
 *
 * The session starts at the sequence number the preparation reported and
 * has the window the access point accepted.  The answer reports the session
 * operational.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/main.c (mt7921_ampdu_action, transmit operational) and
 * mt76_connac_mcu.c (mt76_connac_mcu_sta_ba).
 */
static int
radio_tx_ba_operational(
	void *context,
	uint64_t generation,
	uint8_t tid,
	uint16_t window,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;
	struct mt792x_connection *connection;
	int error;

	/* Refuses a missing controller and a window the firmware cannot take. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (window == 0U || window > MT792X_RADIO_BA_WINDOW_MAX)
		return EINVAL;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a TID of the live association has a session. */
	error = radio_ba_ready(controller, generation, tid);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Only a prepared TID starts. */
	connection = &controller->connection;
	if (connection->tx_ba_state[tid] != MT792X_RADIO_TX_PREPARED) {
		mutex_unlock(&controller->lifecycle_lock);
		return EBUSY;
	}

	/* Asks the firmware; the answer settles the state. */
	connection->tx_ba_state[tid] = MT792X_RADIO_TX_STARTING;
	error = radio_ba_send(controller, tid, 1, 1, window, connection->tx_ba_start[tid],
			      MT792X_MCU_PURPOSE_TX_BA_ON, deadline_ticks);
	if (error != 0)
		connection->tx_ba_state[tid] = MT792X_RADIO_BA_NONE;
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a command that could not be queued. */
	if (error != 0)
		return error;

	/* Succeeded: the start is on its way. */
	return 0;
}

/*
 * Ends a TID's transmit session.
 *
 * A TID that was only being prepared, or was prepared, has nothing in the
 * firmware: the preparation is dropped.  A started session is closed in the
 * firmware and its answer reports it stopped.
 */
static int
radio_tx_ba_stop(
	void *context,
	uint64_t generation,
	uint8_t tid)
{
	struct mt792x_controller *controller;
	struct mt792x_connection *connection;
	uint64_t deadline;
	uint8_t state;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a TID of the live association has a session. */
	error = radio_ba_ready(controller, generation, tid);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	connection = &controller->connection;
	state = connection->tx_ba_state[tid];

	/* A session the firmware knows nothing of is dropped without a command. */
	if (state != MT792X_RADIO_TX_STARTING && state != MT792X_RADIO_TX_OPERATIONAL) {
		if (state == MT792X_RADIO_TX_PREPARING || state == MT792X_RADIO_TX_PREPARED)
			connection->tx_ba_state[tid] = MT792X_RADIO_BA_NONE;
		connection->tx_ba_draining[tid] = 0U;
		connection->tx_ba_deadline[tid] = 0U;
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* Closes the firmware's session; its answer reports it stopped. */
	connection->tx_ba_state[tid] = MT792X_RADIO_TX_STOPPING;
	deadline = clock_ticks() + kern_ms_to_ticks(MT792X_RADIO_SEND_WAIT_MS);
	error = radio_ba_send(controller, tid, 0, 1, 0U, 0U, MT792X_MCU_PURPOSE_TX_BA_OFF, deadline);
	if (error != 0)
		connection->tx_ba_state[tid] = MT792X_RADIO_BA_NONE;
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a command that could not be queued. */
	if (error != 0)
		return error;

	/* Succeeded: the stop is on its way. */
	return 0;
}

/*
 * Tells whether a TID of the live association may have a block-ack session:
 * the adapter works, its firmware lives, the generation is the connection's
 * and the association is written.  The lifecycle lock is held.
 */
static int
radio_ba_ready(
	const struct mt792x_controller *controller,
	uint64_t generation,
	uint8_t tid)
{
	int error;

	/* Only a running adapter with a live firmware has sessions. */
	error = radio_available(controller);
	if (error != 0)
		return error;
	if (controller->mcuq.halted != 0U)
		return EIO;

	/* Only the traffic identifiers of user data. */
	if (tid >= WLAN_TID_DATA_COUNT)
		return EINVAL;

	/* Only the association that was written. */
	if (controller->connection.active == 0U ||
	    controller->connection.generation != generation)
		return ESTALE;
	if (controller->connection.associated == 0U)
		return ENOTCONN;

	/* Succeeded: the TID may have a session. */
	return 0;
}

/*
 * Sends the commands of one block-ack change of the access point's record.
 *
 * A generation that keeps the session in the wireless table sends that step
 * first, with its answer ignored; the block-ack record follows, with the
 * purpose that settles the session.  Both are sent without waiting for an
 * answer.  The lifecycle lock is held.
 */
static int
radio_ba_send(
	struct mt792x_controller *controller,
	uint8_t tid,
	int enable,
	int originator,
	uint16_t window,
	uint16_t start_sequence,
	uint8_t purpose,
	uint64_t deadline_ticks)
{
	const struct mt792x_connection *connection;
	struct mt792x_ba_info info;
	struct mt792x_mcu_command command;
	uint8_t payload[MT792X_RADIO_PAYLOAD_MAX];
	enum mt792x_gen gen;
	size_t length;
	int error;

	connection = &controller->connection;
	gen = controller->row->gen;

	/* Describes the session of the access point's record; a receiver names the peer. */
	kern_memset(&info, 0, sizeof(info));
	info.bss_index = MT792X_RADIO_SCAN_BSS;
	info.tid = tid;
	info.wcid = connection->ap_wcid;
	if (enable != 0)
		info.enable = 1U;
	if (originator != 0)
		info.originator = 1U;
	info.window = window;
	info.start_sequence = start_sequence;
	kern_memcpy(info.peer_address, connection->bssid, sizeof(info.peer_address));

	/* The wireless table step first, when the generation has one. */
	if (drv_mt792x_cmd_sta_ba_needs_wtbl(gen) != 0) {
		info.wtbl = 1U;
		error = drv_mt792x_cmd_sta_ba_build(gen, &info, payload, sizeof(payload),
						    &length, &command);
		if (error != 0)
			return error;

		error = radio_command_queue(controller, &command, payload, length,
					    MT792X_MCU_PURPOSE_IGNORE, tid, deadline_ticks);
		if (error != 0)
			return error;
	}

	/* Then the block-ack record, whose answer settles the session. */
	info.wtbl = 0U;
	error = drv_mt792x_cmd_sta_ba_build(gen, &info, payload, sizeof(payload),
					    &length, &command);
	if (error != 0)
		return error;

	return radio_command_queue(controller, &command, payload, length, purpose, tid,
				   deadline_ticks);
}

/*
 * Installs a CCMP key in the chip.
 *
 * The pairwise key goes to the access point's station record, the group key
 * to the station's own group record, both of which exist once the
 * association is written.  The generation is noted before the command, so
 * that a key whose answer was lost is deleted again.  A key of a kind that
 * already has a different generation (a rekey) is kept in the connection
 * and not sent: the activation sends it.
 */
static int
radio_key_install(
	void *context,
	const struct wlan_radio_key_request *request)
{
	struct mt792x_controller *controller;
	struct mt792x_connection *connection;
	uint16_t wcid;
	int staged;
	int different;
	int error;

	/* Refuses a missing controller or request. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (request == NULL)
		return EINVAL;

	/* Refuses a key the chip cannot hold: an unnamed generation, a kind or index it has no place for. */
	if (request->key_generation == 0U || request->key_index > 3U)
		return EINVAL;
	if (request->kind != WLAN_RADIO_KEY_PAIRWISE && request->kind != WLAN_RADIO_KEY_GROUP)
		return EINVAL;
	if (request->kind == WLAN_RADIO_KEY_PAIRWISE && request->key_index != 0U)
		return EINVAL;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a running adapter with a live firmware takes a key. */
	error = radio_available(controller);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	if (controller->mcuq.halted != 0U) {
		mutex_unlock(&controller->lifecycle_lock);
		return EIO;
	}

	/* Only the associated connection that was started takes a key. */
	connection = &controller->connection;
	if (connection->active == 0U || connection->generation != request->generation) {
		mutex_unlock(&controller->lifecycle_lock);
		return ESTALE;
	}

	if (connection->associated == 0U) {
		mutex_unlock(&controller->lifecycle_lock);
		return EINVAL;
	}

	/* Finds the record the key belongs to, and checks the pairwise key's peer. */
	wcid = MT792X_WCID_GROUP;
	if (request->kind == WLAN_RADIO_KEY_PAIRWISE) {
		wcid = connection->ap_wcid;
		different = kern_memcmp(request->address, connection->bssid, 6U);
		if (different != 0) {
			mutex_unlock(&controller->lifecycle_lock);
			return EINVAL;
		}
	}

	/* A key that replaces the one in use is only kept: the chip would use it at once, before the rekey's last frames are sent. */
	staged = 0;
	if (request->kind == WLAN_RADIO_KEY_PAIRWISE) {
		if (connection->pairwise_key_generation != 0U &&
		    connection->pairwise_key_generation != request->key_generation) {
			staged = 1;
			connection->pending_pairwise_key_generation = request->key_generation;
			kern_memcpy(connection->pending_pairwise_key, request->key,
				    sizeof(connection->pending_pairwise_key));
		}
	} else {
		if (connection->group_key_generation != 0U &&
		    connection->group_key_generation != request->key_generation) {
			staged = 1;
			connection->pending_group_key_generation = request->key_generation;
			connection->pending_group_key_index = request->key_index;
			kern_memcpy(connection->pending_group_key, request->key,
				    sizeof(connection->pending_group_key));
		}
	}

	if (staged != 0) {
		/* Says which key waits, never its bytes. */
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"mt792x: %s key staged kind %s index %u generation %llu\n",
			radio_interface(controller), radio_key_name(request->kind),
			(unsigned)request->key_index,
			(unsigned long long)request->key_generation);
		mutex_unlock(&controller->lifecycle_lock);

		/* Succeeded: the key is kept for the activation. */
		return 0;
	}

	/* Notes the generation before the command, so that a key whose answer was lost is deleted again. */
	if (request->kind == WLAN_RADIO_KEY_PAIRWISE) {
		connection->pairwise_key_generation = request->key_generation;
		connection->keyed = 1U;
	} else {
		connection->group_key_generation = request->key_generation;
	}

	/* Writes the key into the chip. */
	error = radio_key_send(controller, wcid, request->key_index, request->key,
			       request->deadline_ticks);
	if (error != 0) {
		/* Says which key failed, never its bytes. */
		kern_logf("mt792x: %s key install failed kind %s index %u error=%d\n",
			  radio_interface(controller), radio_key_name(request->kind),
			  (unsigned)request->key_index, error);
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Says which key the chip holds now, never its bytes. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s key installed kind %s index %u wcid %u generation %llu\n",
		radio_interface(controller), radio_key_name(request->kind),
		(unsigned)request->key_index, (unsigned)wcid,
		(unsigned long long)request->key_generation);
	mutex_unlock(&controller->lifecycle_lock);

	/* Succeeded: the chip holds the key. */
	return 0;
}

/*
 * Deletes a key.
 *
 * A rekey's key that was never activated is only forgotten: the chip does not
 * hold it.  The key in the chip is removed from its record and forgotten.  The
 * key of an older generation was overwritten by its successor's activation and
 * is not in the chip, so deleting it has nothing to do.  A firmware that is
 * stopped or dead holds nothing to remove.
 */
static int
radio_key_delete(
	void *context,
	uint64_t generation,
	enum wlan_radio_key_kind kind,
	uint8_t key_index,
	uint64_t key_generation,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;
	struct mt792x_connection *connection;
	uint64_t current;
	uint64_t pending;
	uint16_t wcid;
	int verdict;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (key_generation == 0U || key_index > 3U)
		return EINVAL;
	if (kind != WLAN_RADIO_KEY_PAIRWISE && kind != WLAN_RADIO_KEY_GROUP)
		return EINVAL;

	mutex_lock(&controller->lifecycle_lock);

	/* A connection this radio holds no key of has nothing to delete. */
	connection = &controller->connection;
	if (connection->active == 0U || connection->generation != generation) {
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* Finds what the connection holds of the kind. */
	wcid = MT792X_WCID_GROUP;
	current = connection->group_key_generation;
	pending = connection->pending_group_key_generation;
	if (kind == WLAN_RADIO_KEY_PAIRWISE) {
		wcid = connection->ap_wcid;
		current = connection->pairwise_key_generation;
		pending = connection->pending_pairwise_key_generation;
	}

	/* A key that was kept for a rekey is not in the chip: it is only forgotten. */
	if (pending != 0U && key_generation == pending) {
		if (kind == WLAN_RADIO_KEY_PAIRWISE) {
			connection->pending_pairwise_key_generation = 0U;
			kern_memset_explicit(connection->pending_pairwise_key, 0,
					     sizeof(connection->pending_pairwise_key));
		} else {
			connection->pending_group_key_generation = 0U;
			connection->pending_group_key_index = 0U;
			kern_memset_explicit(connection->pending_group_key, 0,
					     sizeof(connection->pending_group_key));
		}

		mutex_unlock(&controller->lifecycle_lock);

		/* Succeeded: the key is forgotten. */
		return 0;
	}

	/* A key that was overwritten or never installed is not in the chip. */
	if (current == 0U || key_generation != current) {
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* A firmware that is stopped, recovering or dead holds nothing to remove. */
	if (controller->state != MT792X_STATE_RUNNING ||
	    controller->session_stopped != 0U ||
	    controller->mcuq.halted != 0U) {
		radio_key_forget(connection, kind);
		mutex_unlock(&controller->lifecycle_lock);
		return 0;
	}

	/* Removes the key from its record. */
	error = radio_key_send(controller, wcid, key_index, NULL, deadline_ticks);
	verdict = radio_leave_check(controller, error);
	if (verdict < 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	/* Forgets the key, removed or gone with the firmware. */
	radio_key_forget(connection, kind);
	if (verdict == 0) {
		/* Says which key was removed, never its bytes. */
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"mt792x: %s key removed kind %s index %u wcid %u generation %llu\n",
			radio_interface(controller), radio_key_name(kind),
			(unsigned)key_index, (unsigned)wcid,
			(unsigned long long)key_generation);
	}

	mutex_unlock(&controller->lifecycle_lock);

	/* Succeeded: the chip holds no such key. */
	return 0;
}

/*
 * Makes the keys kept for a rekey the keys in use.
 *
 * The pairwise key is written to the chip first, then the group key, each
 * only if it was kept (a key that is already in use needs nothing).  A key
 * whose write fails stays kept, so that the WLAN layer's retry writes only
 * what is left.  A generation that is neither in use nor kept is refused,
 * and nothing is written.
 */
static int
radio_keys_activate(
	void *context,
	uint64_t generation,
	uint64_t pairwise_key_generation,
	uint64_t group_key_generation,
	uint64_t deadline_ticks)
{
	struct mt792x_controller *controller;
	struct mt792x_connection *connection;
	int error;

	/* Refuses a missing controller or a key that is not named. */
	controller = context;
	if (controller == NULL)
		return ENODEV;
	if (pairwise_key_generation == 0U || group_key_generation == 0U)
		return EINVAL;

	mutex_lock(&controller->lifecycle_lock);

	/* Only a running adapter with a live firmware takes a key. */
	error = radio_available(controller);
	if (error != 0) {
		mutex_unlock(&controller->lifecycle_lock);
		return error;
	}

	if (controller->mcuq.halted != 0U) {
		mutex_unlock(&controller->lifecycle_lock);
		return EIO;
	}

	/* Only the connection that was started has keys. */
	connection = &controller->connection;
	if (connection->active == 0U || connection->generation != generation) {
		mutex_unlock(&controller->lifecycle_lock);
		return ESTALE;
	}

	/* Both generations must be held, before either is written. */
	if ((pairwise_key_generation != connection->pairwise_key_generation &&
	     pairwise_key_generation != connection->pending_pairwise_key_generation) ||
	    (group_key_generation != connection->group_key_generation &&
	     group_key_generation != connection->pending_group_key_generation)) {
		mutex_unlock(&controller->lifecycle_lock);
		return EINVAL;
	}

	/* Writes the pairwise key that was kept. */
	if (pairwise_key_generation == connection->pending_pairwise_key_generation) {
		error = radio_key_activate(controller, WLAN_RADIO_KEY_PAIRWISE, deadline_ticks);
		if (error != 0) {
			mutex_unlock(&controller->lifecycle_lock);
			return error;
		}
	}

	/* Writes the group key that was kept. */
	if (group_key_generation == connection->pending_group_key_generation) {
		error = radio_key_activate(controller, WLAN_RADIO_KEY_GROUP, deadline_ticks);
		if (error != 0) {
			mutex_unlock(&controller->lifecycle_lock);
			return error;
		}
	}

	/* Says which generations are in use now. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s keys activated pairwise generation %llu group generation %llu\n",
		radio_interface(controller), (unsigned long long)pairwise_key_generation,
		(unsigned long long)group_key_generation);
	mutex_unlock(&controller->lifecycle_lock);

	/* Succeeded: the keys are in use. */
	return 0;
}

/*
 * Writes the key kept for a rekey to the chip and makes it the key in use.
 * The key stays kept when the write fails.  The lifecycle lock is held.
 */
static int
radio_key_activate(
	struct mt792x_controller *controller,
	enum wlan_radio_key_kind kind,
	uint64_t deadline_ticks)
{
	struct mt792x_connection *connection;
	int error;

	connection = &controller->connection;

	/* Writes the key into its record. */
	if (kind == WLAN_RADIO_KEY_PAIRWISE) {
		error = radio_key_send(controller, connection->ap_wcid, 0U,
				       connection->pending_pairwise_key, deadline_ticks);
		if (error != 0) {
			kern_logf("mt792x: %s key activate failed kind pairwise error=%d\n",
				  radio_interface(controller), error);
			return error;
		}

		/* The kept key is the key in the chip now. */
		connection->pairwise_key_generation = connection->pending_pairwise_key_generation;
		connection->pending_pairwise_key_generation = 0U;
		kern_memset_explicit(connection->pending_pairwise_key, 0,
				     sizeof(connection->pending_pairwise_key));
		connection->keyed = 1U;
	} else {
		error = radio_key_send(controller, MT792X_WCID_GROUP,
				       connection->pending_group_key_index,
				       connection->pending_group_key, deadline_ticks);
		if (error != 0) {
			kern_logf("mt792x: %s key activate failed kind group error=%d\n",
				  radio_interface(controller), error);
			return error;
		}

		/* The kept key is the key in the chip now. */
		connection->group_key_generation = connection->pending_group_key_generation;
		connection->pending_group_key_generation = 0U;
		connection->pending_group_key_index = 0U;
		kern_memset_explicit(connection->pending_group_key, 0,
				     sizeof(connection->pending_group_key));
	}

	/* Succeeded: the chip holds the key. */
	return 0;
}

/*
 * Builds the key command of a station record and sends it: an install with
 * a key, the removal of the record's key without.  The key bytes are erased
 * from the working copies afterwards.  The lifecycle lock is held.
 */
static int
radio_key_send(
	struct mt792x_controller *controller,
	uint16_t wcid,
	uint8_t key_index,
	const uint8_t *key,
	uint64_t deadline_ticks)
{
	struct mt792x_key_info info;
	struct mt792x_mcu_command command;
	uint8_t payload[MT792X_RADIO_PAYLOAD_MAX];
	size_t length;
	int error;

	/* The connection's first key is preceded by the BSS information that says the connection is encrypted. */
	if (key != NULL && controller->connection.security != MT792X_BSS_SECURITY_CCMP) {
		error = radio_security_set(controller, deadline_ticks);
		if (error != 0)
			return error;
	}

	/* Describes the key; the peer is the access point, for both kinds of key (the group key's is the BSSID). */
	kern_memset(&info, 0, sizeof(info));
	info.bss_index = MT792X_RADIO_SCAN_BSS;
	info.wcid = wcid;
	info.key_index = key_index;
	kern_memcpy(info.peer_address, controller->connection.bssid, sizeof(info.peer_address));
	if (key != NULL) {
		info.add = 1U;
		kern_memcpy(info.key, key, sizeof(info.key));
	}

	/* Builds the command, then sends it and waits for the answer. */
	error = drv_mt792x_cmd_sta_key_build(controller->row->gen, &info, payload,
					     sizeof(payload), &length, &command);
	kern_memset_explicit(&info, 0, sizeof(info));
	if (error == 0)
		error = radio_command_wait(controller, &command, payload, length,
					   deadline_ticks);
	kern_memset_explicit(payload, 0, sizeof(payload));

	/* Reports a command that failed. */
	if (error != 0)
		return error;

	/* Succeeded: the chip took the key command. */
	return 0;
}

/* Forgets the key of a kind that is in the chip; a key kept for a rekey stays kept. */
static void
radio_key_forget(
	struct mt792x_connection *connection,
	enum wlan_radio_key_kind kind)
{
	if (kind == WLAN_RADIO_KEY_PAIRWISE) {
		connection->pairwise_key_generation = 0U;
		connection->keyed = 0U;
		return;
	}

	connection->group_key_generation = 0U;
}

/* Names a kind of key for a log line. */
static const char *
radio_key_name(
	enum wlan_radio_key_kind kind)
{
	if (kind == WLAN_RADIO_KEY_PAIRWISE)
		return "pairwise";

	return "group";
}

/*
 * Stops the hardware for the WLAN layer's quiesce.
 *
 * The WLAN layer already holds the station closed, so no bracket is taken
 * and no command is sent to the firmware.
 */
static int
radio_quiesce(
	void *context)
{
	struct mt792x_controller *controller;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	mutex_lock(&controller->lifecycle_lock);
	error = radio_stop_locked(controller, NULL, 0);
	mutex_unlock(&controller->lifecycle_lock);

	/* Reports a stop that did not finish. */
	if (error != 0)
		return error;

	/* Succeeded: the hardware is stopped. */
	return 0;
}

/*
 * Closes the adapter, or retries a close that did not finish.
 *
 * The WLAN layer retires its connection first, while the firmware can still
 * take the commands that undo it.  The hardware is then stopped with the
 * station held quiesced, and the WLAN layer's close is run once more to
 * confirm that nothing it retired is still outstanding now that the
 * hardware has stopped.  Nothing is repeated that already succeeded: a
 * stopped adapter has nothing left to stop.
 */
static int
radio_stop_retry(
	void *context)
{
	struct mt792x_controller *controller;
	struct wlan_station *station;
	int error;

	/* Refuses a missing controller. */
	controller = context;
	if (controller == NULL)
		return ENODEV;

	/* Takes the station the controller published. */
	mutex_lock(&controller->lifecycle_lock);
	station = NULL;
	if (controller->station_attached != 0U)
		station = controller->station;
	mutex_unlock(&controller->lifecycle_lock);

	/* Lets the WLAN layer retire its connection while the firmware runs. */
	error = radio_station_close(station);
	if (error != 0)
		return error;

	/* Stops the hardware with the station held. */
	mutex_lock(&controller->lifecycle_lock);
	error = radio_stop_locked(controller, station, 1);
	mutex_unlock(&controller->lifecycle_lock);
	if (error != 0)
		return error;

	/* Confirms the retirement now that the hardware has stopped. */
	error = radio_station_close(station);
	if (error != 0)
		return error;

	/* Succeeded: the adapter is closed. */
	return 0;
}

/*
 * Closes the station in the WLAN layer, retrying while it is busy.
 *
 * The lifecycle lock must not be held: the close calls the radio methods,
 * which take it.  A missing station, or one the layer no longer holds, has
 * nothing to close.
 */
static int
radio_station_close(
	struct wlan_station *station)
{
	uint64_t deadline;
	int error;

	/* Nothing to close without a station. */
	if (station == NULL)
		return 0;

	/* Retries a busy close until the deadline. */
	deadline = clock_ticks() + kern_ms_to_ticks(MT792X_RADIO_CLOSE_WAIT_MS);
	for (;;) {
		error = wlan_station_close(station);
		if (error == 0 || error == ENODEV)
			return 0;

		/* Any failure but a busy station is the caller's to retry. */
		if (error != EBUSY)
			return error;

		/* Gives up when the deadline passed. */
		if (clock_ticks() >= deadline)
			return ETIMEDOUT;

		kern_thread_yield();
	}
}

/*
 * Stops the hardware of an adapter that is running or recovering.
 *
 * The lifecycle lock is held.  With a station, the station is held quiesced
 * across the stop.  led says whether the radio LED is told first.  A stop
 * that cannot be confirmed leaves the controller quarantined, to be stopped
 * again by the next retry; a stop that succeeded leaves it PUBLISHED with
 * the chip given back to its firmware.  An adapter that is already stopped
 * succeeds at once.
 */
static int
radio_stop_locked(
	struct mt792x_controller *controller,
	struct wlan_station *station,
	int led)
{
	unsigned long enabled;
	enum mt792x_state state;
	int error;

	/* An adapter that never started has nothing to stop. */
	state = controller->state;
	if (state == MT792X_STATE_ATTACHED || state == MT792X_STATE_PUBLISHED)
		return 0;

	/* A start or a stop in progress is another thread's. */
	if (state == MT792X_STATE_STARTING || state == MT792X_STATE_STOPPING)
		return EBUSY;

	/* Holds the station closed to the WLAN layer across the stop. */
	if (station != NULL) {
		error = wlan_station_quiesce_begin(station);
		if (error != 0)
			return error;
	}

	/* Tells a running firmware to switch the LED off. */
	if (led != 0 && state == MT792X_STATE_RUNNING)
		radio_led_off(controller);

	/* The poll no longer opens the interrupts. */
	enabled = spin_lock_irqsave(&controller->interrupt_lock);
	controller->irq_enabled = 0U;
	spin_unlock_irqrestore(&controller->interrupt_lock, enabled);

	/* Stops the device and forgets the connection. */
	controller->state = MT792X_STATE_STOPPING;
	error = drv_mt792x_device_stop(controller);
	drv_mt792x_radio_forget(controller);

	if (station != NULL)
		wlan_station_quiesce_end(station);

	/* A reset that was not confirmed keeps the adapter closed to opens. */
	if (error != 0) {
		controller->quarantined = 1U;
		controller->state = MT792X_STATE_QUARANTINED;
		return error;
	}

	/* Gives the chip back to its firmware; a failure is only logged. */
	controller->quarantined = 0U;
	controller->state = MT792X_STATE_PUBLISHED;
	error = drv_mt792x_firmware_own(controller);
	if (error != 0)
		kern_logf("mt792x: firmware own after stop failed error=%d\n", error);

	/* Succeeded: the adapter is stopped. */
	return 0;
}

/*
 * Tells the firmware to switch the radio LED off, without waiting.
 *
 * The command is given a moment to leave the ring before the reset.  A
 * failure changes nothing: the adapter is being stopped anyway.
 */
static void
radio_led_off(
	struct mt792x_controller *controller)
{
	struct mt792x_mcu_command command;
	uint8_t *payload;
	size_t length;
	int error;

	/* Builds the command. */
	payload = controller->radio_payload;
	error = drv_mt792x_cmd_led_build(controller->row->gen, MT792X_LED_OFF,
					 payload, sizeof(controller->radio_payload), &length,
					 &command);

	/* A connac3 firmware has no LED command, so there is nothing to switch off. */
	if (error == ENOTSUP)
		return;
	if (error != 0) {
		radio_build_failed(controller, "led", error);
		return;
	}

	/* Sends it; a halted firmware refuses and that is fine. */
	error = drv_mt792x_mcuq_send_async(controller, &command, payload, length,
					   MT792X_MCU_PURPOSE_IGNORE, 0U);
	if (error != 0)
		return;

	/* Lets the chip fetch it before the reset takes the rings away. */
	kern_usleep_range(MT792X_RADIO_LED_SETTLE_US, MT792X_RADIO_LED_SETTLE_US * 2U);
}

/*
 * Tells whether the adapter can work for the WLAN layer now: it runs, its
 * recovery is not under way, and its station is attached and not being
 * detached.  The lifecycle lock is held.
 */
static int
radio_available(
	const struct mt792x_controller *controller)
{
	/* A stopped adapter has no firmware to work with. */
	if (controller->state != MT792X_STATE_RUNNING)
		return ENODEV;

	/* A quarantined or recovering adapter's firmware is not trusted. */
	if (controller->quarantined != 0U)
		return ENODEV;
	if (controller->recovering != 0U)
		return ENODEV;

	/* Without a station there is nobody to report to. */
	if (controller->station_attached == 0U)
		return ENODEV;

	/* An adapter being detached takes no new work. */
	if (controller->detaching != 0U)
		return ENODEV;

	/* Succeeded: the adapter can work. */
	return 0;
}

/*
 * Finds the band of a channel number and whether it may be probed.
 *
 * The channel is one of the world table's: 2.4 GHz numbers and 5 GHz numbers
 * do not overlap.  A channel the table does not list is refused.
 */
static int
radio_channel_band(
	uint32_t channel,
	uint8_t *band,
	uint8_t *active)
{
	const struct mt792x_regd_channel *entry;

	/* No channel number is above 255. */
	if (channel == 0U || channel > 255U)
		return EINVAL;

	/* Looks the channel up in 2.4 GHz first, then in 5 GHz. */
	*band = WLAN_BAND_2GHZ;
	entry = drv_mt792x_regd_lookup(WLAN_BAND_2GHZ, (uint8_t)channel);
	if (entry == NULL) {
		*band = WLAN_BAND_5GHZ;
		entry = drv_mt792x_regd_lookup(WLAN_BAND_5GHZ, (uint8_t)channel);
	}
	if (entry == NULL)
		return EINVAL;

	/* A disabled channel is never scanned. */
	if ((entry->flags & MT792X_REGD_DISABLED) != 0U)
		return EINVAL;

	/* A channel that may not be probed is scanned passively. */
	*active = 1U;
	if ((entry->flags & MT792X_REGD_PASSIVE) != 0U)
		*active = 0U;

	/* Succeeded: the channel's band and mode are known. */
	return 0;
}

/*
 * Sends a command without waiting for its answer, waiting for a free
 * sequence number until the deadline.
 *
 * The rings are serviced meanwhile, which frees the numbers of answered
 * commands.  The lifecycle lock is held.
 */
static int
radio_command_send(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	const uint8_t *payload,
	size_t length,
	uint64_t deadline_ticks)
{
	return radio_command_queue(controller, command, payload, length,
				   MT792X_MCU_PURPOSE_IGNORE, 0U, deadline_ticks);
}

/*
 * Sends a command without waiting for its answer, which goes to the radio
 * under the given purpose and TID, waiting for a free sequence number or
 * slot until the deadline.
 *
 * The rings are serviced meanwhile.  The lifecycle lock is held.
 */
static int
radio_command_queue(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	const uint8_t *payload,
	size_t length,
	uint8_t purpose,
	uint8_t tid,
	uint64_t deadline_ticks)
{
	int error;

	for (;;) {
		error = drv_mt792x_mcuq_send_async(controller, command, payload, length,
						   purpose, tid);

		/* Only a full set of sequence numbers or ring is waited for. */
		if (error != ENOBUFS)
			return error;

		/* Gives up when the deadline passed. */
		if (clock_ticks() >= deadline_ticks)
			return ENOBUFS;

		(void)drv_mt792x_txrx_poll(controller, MT792X_RADIO_POLL_BUDGET);
		kern_usleep_range(MT792X_RADIO_RETRY_US, MT792X_RADIO_RETRY_US * 2U);
	}
}

/* Names the interface for a log line; the name is "(none)" before the net device exists. */
static const char *
radio_interface(
	const struct mt792x_controller *controller)
{
	/* The net device is made after attach. */
	if (controller->net_device == NULL)
		return "(none)";

	/* Succeeded: the interface's own name. */
	return controller->net_device->name;
}

/*
 * Logs a command that did not fit its buffer, at most once a second.
 *
 * The WLAN layer only sees the failed operation; without this line the
 * cause (a buffer too small for the command) is silent.
 */
static void
radio_build_failed(
	struct mt792x_controller *controller,
	const char *what,
	int error)
{
	uint64_t now;

	/* Only a command that does not fit is logged here. */
	if (error != ENOBUFS)
		return;

	/* Logs once a second. */
	now = clock_ticks();
	if (controller->radio_build_log_ticks != 0U &&
	    now - controller->radio_build_log_ticks < kern_ms_to_ticks(MT792X_RADIO_BUILD_LOG_MS))
		return;
	controller->radio_build_log_ticks = now;
	if (controller->radio_build_log_ticks == 0U)
		controller->radio_build_log_ticks = 1U;
	kern_logf("mt792x: %s %s command payload does not fit\n",
		  radio_interface(controller), what);
}

/*
 * Handles the end of a channel scan.
 *
 * The end is queued as a report, behind the frames already queued.  The event carries the scan's number in its low 7 bits.  A number that is
 * the outstanding scan's completes the channel.  A number that is not is
 * still taken for the outstanding scan's, because only one scan is ever
 * outstanding and a firmware that does not echo the number must not stall
 * the scan; that is logged once.  An event with no scan outstanding is a
 * late one of a cancelled scan and is only counted.  The first few events
 * are logged with their raw first byte, which carries the band in its top
 * bit, and with how many late and unmatched events came before.
 */
static void
radio_scan_done(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	uint8_t number;
	int error;

	/* Reads the scan number. */
	error = drv_mt792x_cmd_scan_done_parse(controller->row->gen, event->payload,
					       event->payload_length, &number);
	if (error == ENOENT) {
		radio_scan_partial(controller, event);
		return;
	}
	if (error != 0) {
		kern_logf("mt792x: %s scan done event too short bytes=%u\n",
			  radio_interface(controller), (unsigned)event->payload_length);
		return;
	}

	/* Logs the first events, so the numbering can be read off the log. */
	if (controller->scan_done_logged < MT792X_RADIO_SCAN_DONE_LOG_MAX) {
		controller->scan_done_logged++;
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"mt792x: %s scan done %u raw 0x%02x number %u expected %u outstanding %u payload bytes %u late %u unmatched %u band1_frames %u\n",
			radio_interface(controller), (unsigned)controller->scan_done_logged,
			(unsigned)event->payload[0], (unsigned)number,
			(unsigned)controller->scan_hw_seq,
			(unsigned)controller->scan_outstanding,
			(unsigned)event->payload_length,
			controller->scan_done_stale, controller->scan_done_loose,
			controller->txrx_counts.rx_band1_frames);
	}

	/* A late event of a cancelled scan completes nothing. */
	if (controller->scan_outstanding == 0U) {
		controller->scan_done_stale++;
		return;
	}

	/* Takes a number that does not match for the outstanding scan's, once logged. */
	if (number != controller->scan_hw_seq) {
		controller->scan_done_loose++;
		if (controller->scan_mismatch_logged == 0U) {
			controller->scan_mismatch_logged = 1U;
			kern_logf("mt792x: %s scan done number %u is not the scan's %u, taken for it\n",
				  radio_interface(controller), (unsigned)number,
				  (unsigned)controller->scan_hw_seq);
		}
	}

	/* A scan that completed shows the restarted firmware works: the restart count starts again. */
	controller->restart_attempts = 0U;

	/* The channel is complete; a report the layer no longer wants is stale. */
	controller->scan_outstanding = 0U;
	if (controller->station_attached == 0U)
		return;

	/*
	 * The end is queued behind the frames the poll queued before it (the
	 * data rings are read ahead of this event), so the WLAN layer has the
	 * channel's beacons before it moves on to the next channel.
	 */
	if (controller->reports == NULL) {
		error = wlan_station_report_scan_channel_complete(controller->station,
								  controller->scan_generation,
								  controller->scan_step);
	} else {
		error = drv_mt792x_report_scan_done(controller->reports,
						    controller->scan_generation,
						    controller->scan_step);
	}
	if (error != 0 && error != ESTALE)
		kern_logf("mt792x: %s scan complete report refused error=%d\n",
			  radio_interface(controller), error);
}

/*
 * Logs the first scan-done events that end no channel (connac3 sends
 * the channel information alone as well), with their first bytes, so the
 * TLVs the firmware sends can be read off the log.
 */
static void
radio_scan_partial(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	uint8_t bytes[16];
	size_t count;
	size_t index;

	/* Only the first few are logged. */
	if (controller->scan_partial_logged >= MT792X_RADIO_SCAN_DONE_LOG_MAX)
		return;
	controller->scan_partial_logged++;

	count = event->payload_length;
	if (count > sizeof(bytes))
		count = sizeof(bytes);
	kern_memset(bytes, 0, sizeof(bytes));
	for (index = 0U; index < count; index++)
		bytes[index] = event->payload[index];

	kern_logf("mt792x: %s scan done event without a basic tlv, payload bytes %u first %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x\n",
		  radio_interface(controller), (unsigned)event->payload_length,
		  (unsigned)bytes[0], (unsigned)bytes[1], (unsigned)bytes[2], (unsigned)bytes[3],
		  (unsigned)bytes[4], (unsigned)bytes[5], (unsigned)bytes[6], (unsigned)bytes[7],
		  (unsigned)bytes[8], (unsigned)bytes[9], (unsigned)bytes[10], (unsigned)bytes[11],
		  (unsigned)bytes[12], (unsigned)bytes[13], (unsigned)bytes[14], (unsigned)bytes[15]);
}

/*
 * Handles the loss of the connection's beacons.
 *
 * It is queued as a link loss of the connection's generation; the poll
 * delivers it after the events.  A beacon loss with no connection is ignored.
 * One that comes before the association (while the station authenticates) is
 * only counted and logged: the authentication's own timeout ends a
 * connection that does not proceed, as the reference stack ignores a loss of
 * the connection before it is associated (Linux 7.2 net/mac80211/mlme.c,
 * __ieee80211_disconnect).  The firmware's reason byte (connac2 payload byte 1;
 * connac3 has padding there) is logged with the payload's first four bytes.
 */
static void
radio_beacon_lost(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	int error;

	/* Only the station interface's BSS is watched. */
	if (drv_mt792x_cmd_beacon_loss_match(controller->row->gen, event,
					     MT792X_RADIO_SCAN_BSS) == 0)
		return;

	/* A beacon loss with no connection loses nothing. */
	if (controller->connection.active == 0U)
		return;

	/* Before the association the loss is counted and logged, not a link loss. */
	if (controller->connection.associated == 0U) {
		controller->connection.beacon_loss_early++;
		kern_logf("mt792x: %s beacon loss before the association ignored, count %u, payload %02x %02x %02x %02x\n",
			  radio_interface(controller),
			  (unsigned)controller->connection.beacon_loss_early,
			  (unsigned)event->payload[0], (unsigned)event->payload[1],
			  (unsigned)event->payload[2], (unsigned)event->payload[3]);
		return;
	}

	/* Queues the link loss. */
	error = drv_mt792x_report_link_loss(controller->reports,
					    controller->connection.generation, ENOLINK);
	if (error != 0) {
		kern_logf("mt792x: %s beacon loss not queued error=%d\n",
			  radio_interface(controller), error);
		return;
	}

	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s beacon loss, link loss queued, payload %02x %02x %02x %02x\n",
		radio_interface(controller), (unsigned)event->payload[0], (unsigned)event->payload[1],
		(unsigned)event->payload[2], (unsigned)event->payload[3]);
}

/* Logs the first events nobody handles, so a new kind of event shows up. */
static void
radio_event_unknown(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	/* Only the first few are logged. */
	if (controller->event_unhandled_logged >= MT792X_RADIO_UNKNOWN_LOG_MAX)
		return;
	controller->event_unhandled_logged++;

	kern_logf("mt792x: %s unknown event kind %u eid 0x%02x seq %u payload bytes %u\n",
		  radio_interface(controller), (unsigned)event->kind,
		  (unsigned)event->eid, (unsigned)event->seq,
		  (unsigned)event->payload_length);
}

/*
 * Sends a command and waits for its answer, waiting for a free sequence
 * number until the deadline.
 *
 * A caller whose deadline passes first gets ETIMEDOUT (the firmware is not
 * taken for dead); a command the firmware refuses is EIO.  The lifecycle lock
 * is held.
 */
static int
radio_command_wait(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	const uint8_t *payload,
	size_t length,
	uint64_t deadline_ticks)
{
	int32_t status;
	int error;

	/* Sends the command, trying again while no sequence number is free. */
	for (;;) {
		status = 0;
		error = drv_mt792x_mcuq_send_wait(controller, command, payload, length,
						  deadline_ticks, NULL, 0U, NULL, &status);
		if (error != ENOBUFS)
			break;

		/* Gives up when the deadline passed. */
		if (clock_ticks() >= deadline_ticks)
			return ETIMEDOUT;

		/* Services the rings, which frees the numbers of answered commands. */
		(void)drv_mt792x_txrx_poll(controller, MT792X_RADIO_POLL_BUDGET);
		kern_usleep_range(MT792X_RADIO_RETRY_US, MT792X_RADIO_RETRY_US * 2U);
	}

	/* A command still waiting when the caller's deadline passed is a timeout. */
	if (error == EINPROGRESS)
		return ETIMEDOUT;

	/* Reports any other failure of the transport. */
	if (error != 0)
		return error;

	/* The firmware refused the command. */
	if (status != 0) {
		kern_logf("mt792x: %s command 0x%04x refused status %d\n",
			  radio_interface(controller), (unsigned)command->id, (int)status);
		return EIO;
	}

	/* Succeeded: the command was answered. */
	return 0;
}

/* Builds the BSS information command of a description and sends it. */
static int
radio_bss_send(
	struct mt792x_controller *controller,
	const struct mt792x_bss_info *info,
	uint64_t deadline_ticks)
{
	struct mt792x_mcu_command command;
	uint8_t payload[MT792X_RADIO_PAYLOAD_MAX];
	size_t length;
	int error;

	/* Builds the command. */
	error = drv_mt792x_cmd_bss_info_build(controller->row->gen, info, payload,
					      sizeof(payload), &length, &command);
	if (error != 0)
		return error;

	/* Sends it and waits for the answer. */
	error = radio_command_wait(controller, &command, payload, length, deadline_ticks);
	if (error != 0)
		return error;

	/* Succeeded: the firmware took the BSS information. */
	return 0;
}

/* Sends the beacon filter of the BSS the association joined and waits for the answer. */
static int
radio_beacon_filter_send(
	struct mt792x_controller *controller,
	const struct mt792x_bss_info *bss,
	uint64_t deadline_ticks)
{
	struct mt792x_mcu_command command;
	struct mt792x_bcnft_info info;
	uint8_t payload[MT792X_RADIO_PAYLOAD_MAX];
	size_t length;
	int error;

	/* Builds the command. */
	info.bss_index = bss->bss_index;
	info.dtim_period = bss->dtim_period;
	info.beacon_interval = bss->beacon_interval;
	error = drv_mt792x_cmd_bss_bcnft_build(controller->row->gen, &info, payload,
					       sizeof(payload), &length, &command);
	if (error != 0)
		return error;

	/* Notes the watch before sending, so a half-sent command is aborted by the teardown. */
	controller->connection.beacon_filter = 1U;

	/* Sends it and waits for the answer. */
	error = radio_command_wait(controller, &command, payload, length, deadline_ticks);
	if (error != 0)
		return error;

	/* Succeeded: the firmware watches the beacons. */
	return 0;
}

/* Sends the abort of the BSS's beacon watch, without waiting for an answer. */
static int
radio_beacon_abort_send(
	struct mt792x_controller *controller,
	uint64_t deadline_ticks)
{
	struct mt792x_mcu_command command;
	uint8_t payload[MT792X_RADIO_PAYLOAD_MAX];
	size_t length;
	int error;

	/* Builds the command. */
	error = drv_mt792x_cmd_bss_abort_build(controller->row->gen, MT792X_RADIO_SCAN_BSS, payload,
					       sizeof(payload), &length, &command);
	if (error != 0)
		return error;

	/* Sends it. */
	return radio_command_send(controller, &command, payload, length, deadline_ticks);
}

/* Builds the station record command of a description and sends it. */
static int
radio_station_send(
	struct mt792x_controller *controller,
	const struct mt792x_sta_info *info,
	uint64_t deadline_ticks)
{
	struct mt792x_mcu_command command;
	uint8_t payload[MT792X_RADIO_PAYLOAD_MAX];
	size_t length;
	int error;

	/* Builds the command. */
	error = drv_mt792x_cmd_sta_rec_build(controller->row->gen, info, payload,
					     sizeof(payload), &length, &command);
	if (error != 0)
		return error;

	/* Sends it and waits for the answer. */
	error = radio_command_wait(controller, &command, payload, length, deadline_ticks);
	if (error != 0)
		return error;

	/* Succeeded: the firmware took the station record. */
	return 0;
}

/* Fills the description of the station's BSS with what it has before and after the association. */
static void
radio_bss_base(
	const struct mt792x_controller *controller,
	struct mt792x_bss_info *info)
{
	const struct mt792x_connection *connection;

	connection = &controller->connection;

	/* Describes the BSS the connection names. */
	kern_memset(info, 0, sizeof(*info));
	info->active = 1U;
	info->band = connection->band;
	info->ap_wcid = connection->ap_wcid;
	info->group_wcid = MT792X_WCID_GROUP;
	info->beacon_interval = connection->beacon_interval;
	info->dtim_period = MT792X_RADIO_DTIM_PERIOD;
	kern_memcpy(info->bssid, connection->bssid, 6U);

	/* The radio's streams and chains. */
	info->tx_streams = controller->nic.tx_streams;
	info->rx_chains = (uint8_t)((1U << controller->nic.rx_streams) - 1U);

	/* The radio's own HE maps are not described until HE is. */
	info->he_tx_mcs_80 = 0xffffU;
	info->he_tx_mcs_160 = 0xffffU;

	/* The hardware band, the station's own address and the security the connection has reached. */
	info->band_index = connection->band_index;
	info->security = connection->security;
	if (controller->net_device != NULL)
		kern_memcpy(info->own_address, controller->net_device->hwaddr, sizeof(info->own_address));
}

/* Starts the connection's copy: the access point's identity and the table index it gets. */
static void
radio_connection_begin(
	struct mt792x_controller *controller,
	uint64_t generation,
	const struct wlan_bss_record *bss,
	uint8_t band)
{
	struct mt792x_connection *connection;

	/* Starts from an empty copy. */
	radio_connection_reset(controller);

	/* Records the access point the WLAN layer chose. */
	connection = &controller->connection;
	connection->generation = generation;
	connection->active = 1U;
	connection->band = band;
	connection->band_index = drv_mt792x_devices_band_index(controller->row, band);
	connection->security = MT792X_BSS_SECURITY_OPEN;
	connection->channel = bss->channel;
	connection->ap_wcid = MT792X_WCID_AP_FIRST;
	kern_memcpy(connection->bssid, bss->bssid, 6U);
	connection->rssi_dbm = bss->rssi_dbm;

	/* The beacon interval is 16 bits in the firmware's description. */
	connection->beacon_interval = 0xffffU;
	if (bss->beacon_interval_tu < 0xffffU)
		connection->beacon_interval = (uint16_t)bss->beacon_interval_tu;
}

/* Forgets the connection's copy, keeping its generation. */
static void
radio_connection_reset(
	struct mt792x_controller *controller)
{
	uint64_t generation;

	/* Clears the copy but keeps the generation. */
	generation = controller->connection.generation;
	kern_memset(&controller->connection, 0, sizeof(controller->connection));
	controller->connection.generation = generation;
	controller->connection.band_index = drv_mt792x_devices_band_index(controller->row, WLAN_BAND_2GHZ);
	controller->connection.security = MT792X_BSS_SECURITY_OPEN;
}

/*
 * Creates the connection in the firmware: the BSS (not connected), the
 * access point's station record (state "none") and the channel for the join.
 */
static int
radio_connection_join(
	struct mt792x_controller *controller,
	uint64_t deadline_ticks)
{
	struct mt792x_connection *connection;
	struct mt792x_bss_info bss_info;
	struct mt792x_sta_info station;
	uint16_t legacy;
	int error;

	connection = &controller->connection;

	/* Creates the BSS, named by the access point's address. */
	radio_bss_base(controller, &bss_info);
	connection->bss_bound = 1U;
	error = radio_bss_send(controller, &bss_info, deadline_ticks);
	if (error != 0)
		return error;

	/* Creates the access point's station record, not yet associated. */
	kern_memset(&station, 0, sizeof(station));
	station.wcid = connection->ap_wcid;
	station.enable = 1U;
	station.state = MT792X_STA_STATE_NONE;
	kern_memcpy(station.address, connection->bssid, 6U);

	/* The record carries the band's legacy description even before the association (connac3 sends it). */
	legacy = MT792X_RADIO_RATES_2GHZ;
	if (connection->band == WLAN_BAND_5GHZ)
		legacy = MT792X_RADIO_RATES_5GHZ;
	error = drv_mt792x_caps_sta_legacy(connection->band, legacy, &station.caps);
	if (error != 0)
		return error;

	connection->ap_record = 1U;
	error = radio_station_send(controller, &station, deadline_ticks);
	if (error != 0)
		return error;

	/* Holds the channel: a reservation when the firmware manages channels, a switch otherwise. */
	if (controller->firmware_cnm != 0U)
		error = radio_roc_acquire(controller, deadline_ticks);
	else
		error = radio_channel_set(controller, deadline_ticks);
	if (error != 0)
		return error;

	/* Succeeded: the channel is held for the join. */
	return 0;
}

/*
 * Asks for the channel for the join and waits for the grant.
 *
 * The reservation lasts the shorter of the time left and a second, and is
 * asked for once.  Grants of other reservations are skipped.
 */
static int
radio_roc_acquire(
	struct mt792x_controller *controller,
	uint64_t deadline_ticks)
{
	struct mt792x_connection *connection;
	struct mt792x_roc_request request;
	struct mt792x_mcu_command command;
	uint8_t payload[MT792X_RADIO_ROC_EVENT_MAX];
	uint8_t token;
	uint32_t duration;
	uint64_t now;
	uint64_t started;
	size_t length;
	int error;

	connection = &controller->connection;

	/* Takes the time left, which bounds the reservation. */
	started = clock_ticks();
	now = started;
	if (deadline_ticks <= now)
		return ETIMEDOUT;

	duration = (uint32_t)kern_ticks_to_ms(deadline_ticks - now);
	if (duration > MT792X_RADIO_ROC_MAX_MS)
		duration = MT792X_RADIO_ROC_MAX_MS;
	if (duration == 0U)
		return ETIMEDOUT;

	/* Numbers the reservation; 0 names none. */
	controller->roc_token_seq = (uint8_t)(controller->roc_token_seq + 1U);
	if (controller->roc_token_seq == 0U)
		controller->roc_token_seq = 1U;
	connection->roc_token = controller->roc_token_seq;

	/* Describes the reservation. */
	kern_memset(&request, 0, sizeof(request));
	request.bss_index = MT792X_RADIO_SCAN_BSS;
	request.token = connection->roc_token;
	request.band = connection->band;
	request.channel = connection->channel;
	request.duration_ms = duration;

	/* Builds the command. */
	error = drv_mt792x_cmd_roc_build(controller->row->gen, &request, payload,
					 sizeof(payload), &length, &command);
	if (error != 0)
		return error;

	/* Sends it; the answer is dropped, the grant is the event. */
	connection->roc_held = 1U;
	error = radio_command_send(controller, &command, payload, length, deadline_ticks);
	if (error != 0)
		return error;

	/* Waits for the grant of this reservation, skipping the grants of others. */
	for (;;) {
		error = drv_mt792x_mcuq_wait_event(controller, MT792X_MCU_EVENT_UNI_UNSOLICITED,
						   MT792X_EVENT_ROC_GRANTED, deadline_ticks,
						   payload, sizeof(payload), &length);
		if (error != 0) {
			kern_logf("mt792x: %s channel grant not seen token %u error=%d\n",
				  radio_interface(controller),
				  (unsigned)connection->roc_token, error);
			return error;
		}

		/* A grant that is not readable is skipped. */
		error = drv_mt792x_cmd_roc_grant_parse(controller->row->gen, payload, length,
						       &token, &duration);
		if (error != 0)
			continue;

		/* The grant of this reservation ends the wait. */
		if (token == connection->roc_token)
			break;
	}

	/* Notes the grant and the hardware band it names. */
	connection->roc_granted = 1U;
	radio_roc_band_note(controller, payload, length);
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s channel granted token %u duration %u ms after %u ms\n",
		radio_interface(controller), (unsigned)token, (unsigned)duration,
		(unsigned)kern_ticks_to_ms(clock_ticks() - started));

	/* Succeeded: the channel is held for the join. */
	return 0;
}

/* Gives the channel reservation back, without waiting for the answer. */
static int
radio_roc_abort(
	struct mt792x_controller *controller,
	uint64_t deadline_ticks)
{
	struct mt792x_mcu_command command;
	uint8_t *payload;
	size_t length;
	int error;

	/* Builds the command. */
	payload = controller->radio_payload;
	error = drv_mt792x_cmd_roc_abort_build(controller->row->gen, MT792X_RADIO_SCAN_BSS,
					       controller->connection.roc_token, payload,
					       sizeof(controller->radio_payload), &length,
					       &command);
	if (error != 0) {
		radio_build_failed(controller, "channel reservation", error);
		return error;
	}

	/* Sends it. */
	error = radio_command_send(controller, &command, payload, length, deadline_ticks);
	if (error != 0)
		return error;

	/* The channel is no longer held. */
	controller->connection.roc_held = 0U;
	controller->connection.roc_granted = 0U;

	/* Succeeded: the reservation is given back. */
	return 0;
}

/* Tunes the radio to the connection's channel, for firmware that has no channel reservation. */
static int
radio_channel_set(
	struct mt792x_controller *controller,
	uint64_t deadline_ticks)
{
	struct mt792x_channel_info info;
	struct mt792x_mcu_command command;
	uint8_t *payload;
	size_t length;
	int error;

	/* Describes the channel: 20 MHz on the access point's channel. */
	kern_memset(&info, 0, sizeof(info));
	info.band = controller->connection.band;
	info.primary = controller->connection.channel;
	info.center = controller->connection.channel;
	info.width_code = WLAN_LINK_WIDTH_20;
	info.tx_streams = controller->nic.tx_streams;
	info.rx_stream_mask = (uint8_t)((1U << controller->nic.rx_streams) - 1U);

	/* Builds the command. */
	payload = controller->radio_payload;
	error = drv_mt792x_cmd_channel_build(controller->row->gen, &info, 0, payload,
					     sizeof(controller->radio_payload), &length,
					     &command);
	if (error != 0) {
		radio_build_failed(controller, "channel", error);
		return error;
	}

	/* Sends it and waits for the answer. */
	error = radio_command_wait(controller, &command, payload, length, deadline_ticks);
	if (error != 0)
		return error;

	/* Succeeded: the radio is on the channel. */
	return 0;
}

/*
 * Tells the widest width the radio itself offers: what the row allows, and
 * 160 MHz only when the chip reports it.
 */
static uint8_t
radio_width_max(
	const struct mt792x_controller *controller)
{
	uint8_t width;

	/* The row's limit, lowered when the chip lacks 160 MHz. */
	width = controller->row->max_width_code;
	if (width >= WLAN_LINK_WIDTH_160 && controller->nic.has_160mhz == 0U)
		width = WLAN_LINK_WIDTH_80;

	/* Reports the radio's widest width. */
	return width;
}

/*
 * Finds the radio's own HE transmit MCS maps of a band, for the BSS record:
 * up to 80 MHz and for 160 MHz.  A band or width without HE, or a radio
 * description that cannot be built, gives the map that says no stream.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_uni_bss_he_tlv takes the transmit
 * maps of the radio's own HE capabilities).
 */
static void
radio_he_maps(
	const struct mt792x_controller *controller,
	uint8_t band,
	uint16_t *map_80,
	uint16_t *map_160)
{
	struct wlan_radio_capabilities radio;

	*map_80 = MT792X_RADIO_HE_MAP_NONE;
	*map_160 = MT792X_RADIO_HE_MAP_NONE;

	/* The band must be one the radio describes, with HE. */
	if (band >= WLAN_BAND_COUNT)
		return;
	if (drv_mt792x_caps_radio(controller->row, &controller->nic, &radio) != 0)
		return;
	if ((radio.band[band].flags & WLAN_BAND_CAP_HE) == 0U)
		return;

	/* The maps are the transmit ones: index 1 for up to 80 MHz, 3 for 160 MHz (zero when the band has no 160 MHz). */
	*map_80 = radio.band[band].he_mcs[1];
	if (radio.band[band].he_mcs[3] != 0U)
		*map_160 = radio.band[band].he_mcs[3];
}

/* Names the amendment of a link for the log. */
static const char *
radio_mode_name(
	uint8_t mode)
{
	switch (mode) {
	case WLAN_LINK_LEGACY:
		return "legacy";
	case WLAN_LINK_HT:
		return "ht";
	case WLAN_LINK_VHT:
		return "vht";
	case WLAN_LINK_HE:
		return "he";
	default:
		break;
	}

	return "unknown";
}

/*
 * Chooses the BSS's basic rates among the access point's rates: the band's
 * required rates it has; else the OFDM required rates it has; else its
 * lowest rate; else the band's required rates.
 */
static uint16_t
radio_basic_rates(
	uint8_t band,
	uint16_t legacy_rates)
{
	uint16_t required;
	uint16_t rates;

	/* Only the twelve legacy rates count. */
	legacy_rates = (uint16_t)(legacy_rates & MT792X_RADIO_RATES_MASK);

	/* The rates every station of the band must support. */
	required = MT792X_RADIO_REQUIRED_2GHZ;
	if (band == WLAN_BAND_5GHZ)
		required = MT792X_RADIO_REQUIRED_5GHZ;

	/* The band's required rates the access point has. */
	rates = (uint16_t)(required & legacy_rates);
	if (rates != 0U)
		return rates;

	/* Else the OFDM required rates it has (an access point of 2.4 GHz without CCK). */
	rates = (uint16_t)(MT792X_RADIO_REQUIRED_5GHZ & legacy_rates);
	if (rates != 0U)
		return rates;

	/* Else its lowest rate. */
	if (legacy_rates != 0U)
		return (uint16_t)(legacy_rates & (uint16_t)(0U - legacy_rates));

	/* Else the band's required rates. */
	return required;
}

/* Turns the access point's signal in dBm into the station record's value. */
static uint8_t
radio_rcpi(
	int32_t rssi_dbm)
{
	int32_t value;

	/* An unknown signal (0 dBm or above) is the lowest value. */
	if (rssi_dbm >= 0)
		return 0U;

	/* The value is 2 * dBm + 220, kept within 0 and 220. */
	value = 2 * rssi_dbm + MT792X_RADIO_RCPI_OFFSET;
	if (value < 0)
		return 0U;
	if (value > MT792X_RADIO_RCPI_MAX)
		return (uint8_t)MT792X_RADIO_RCPI_MAX;

	/* Reports the value. */
	return (uint8_t)value;
}

/*
 * Describes the associated BSS and the access point for the firmware.
 *
 * With a link the width is narrowed by the regulatory table and the record
 * carries what the link agreed; without one the access point is described
 * as a legacy station of the band with the band's rates.
 */
static int
radio_association_values(
	const struct mt792x_controller *controller,
	struct mt792x_bss_info *bss_info,
	struct mt792x_sta_caps *caps,
	uint16_t *basic_rates)
{
	const struct mt792x_connection *connection;
	struct wlan_link_capabilities narrowed;
	uint16_t legacy;
	uint8_t width;
	uint8_t center;
	int error;

	connection = &controller->connection;

	/* Starts from the BSS the connection names, now connected. */
	radio_bss_base(controller, bss_info);
	bss_info->connected = 1U;

	/* Without a link the access point is a legacy station on its own channel. */
	if (connection->has_link == 0U) {
		legacy = MT792X_RADIO_RATES_2GHZ;
		if (connection->band == WLAN_BAND_5GHZ)
			legacy = MT792X_RADIO_RATES_5GHZ;

		error = drv_mt792x_caps_sta_legacy(connection->band, legacy, caps);
		if (error != 0)
			return error;

		bss_info->primary = connection->channel;
		bss_info->center = connection->channel;
		bss_info->width_code = WLAN_LINK_WIDTH_20;
		bss_info->legacy_rates = (uint16_t)(legacy & MT792X_RADIO_RATES_MASK);
		*basic_rates = radio_basic_rates(connection->band, legacy);

		/* Succeeded: the access point is described as a legacy station. */
		return 0;
	}

	/* Narrows the link to what the regulatory table allows. */
	narrowed = connection->link;
	error = drv_mt792x_regd_link_width(MT792X_RADIO_REGD_OPTIONS, connection->band, narrowed.primary_channel,
					   narrowed.center_channel, narrowed.width_code,
					   radio_width_max(controller), &width, &center);
	if (error != 0)
		return error;

	narrowed.width_code = width;
	narrowed.center_channel = center;

	/* Describes the access point's record from the narrowed link. */
	error = drv_mt792x_caps_sta(&controller->nic, &narrowed, caps);
	if (error != 0)
		return error;

	/* Describes the BSS's channel, width and QoS. */
	bss_info->primary = narrowed.primary_channel;
	bss_info->center = center;
	bss_info->width_code = width;
	if ((narrowed.flags & WLAN_LINK_QOS) != 0U)
		bss_info->qos = 1U;

	/* An HE link tells the BSS the radio's own HE rates and the access point's colour. */
	if (narrowed.mode == WLAN_LINK_HE) {
		bss_info->he = 1U;
		if ((narrowed.he_flags & WLAN_LINK_HE_COLOR_DISABLED) == 0U)
			bss_info->he_bss_color = narrowed.he_bss_color;
		radio_he_maps(controller, connection->band, &bss_info->he_tx_mcs_80,
			      &bss_info->he_tx_mcs_160);
	}

	/* The access point's rates and the BSS's basic rates among them. */
	bss_info->legacy_rates = (uint16_t)(narrowed.legacy_rates & MT792X_RADIO_RATES_MASK);
	*basic_rates = radio_basic_rates(connection->band, narrowed.legacy_rates);

	/* Succeeded: the BSS and the access point are described. */
	return 0;
}

/*
 * Writes the association into the firmware.
 *
 * The channel reservation is given back first.  The BSS goes to its
 * connected state with its channel and width, then the access point's
 * record to the associated state with its capabilities, then the station's
 * own group record.  A QoS access point's channel access parameters follow,
 * sent without waiting for an answer.  A failure leaves what was written to
 * be undone by the WLAN layer's clear.
 */
static int
radio_association_join(
	struct mt792x_controller *controller,
	uint16_t aid,
	uint64_t deadline_ticks)
{
	struct mt792x_connection *connection;
	struct mt792x_bss_info bss_info;
	struct mt792x_sta_info station;
	struct mt792x_edca_info edca;
	struct mt792x_mcu_command command;
	uint8_t payload[MT792X_RADIO_PAYLOAD_MAX];
	uint16_t basic_rates;
	size_t length;
	uint8_t rcpi;
	int error;

	connection = &controller->connection;

	/* Gives the channel back. */
	if (connection->roc_held != 0U) {
		error = radio_roc_abort(controller, deadline_ticks);
		if (error != 0)
			return error;
	}

	/* Describes the BSS and the access point. */
	kern_memset(&station, 0, sizeof(station));
	error = radio_association_values(controller, &bss_info, &station.caps, &basic_rates);
	if (error != 0)
		return error;

	/* Moves the BSS to its connected state. */
	error = radio_bss_send(controller, &bss_info, deadline_ticks);
	if (error != 0)
		return error;

	/* Moves the access point's record to the associated state. */
	rcpi = radio_rcpi(connection->rssi_dbm);
	station.wcid = connection->ap_wcid;
	station.aid = aid;
	station.enable = 1U;
	station.state = MT792X_STA_STATE_ASSOC;
	kern_memcpy(station.address, connection->bssid, 6U);
	station.has_caps = 1U;
	station.rcpi = rcpi;
	station.basic_rates = basic_rates;
	error = radio_station_send(controller, &station, deadline_ticks);
	if (error != 0)
		return error;

	/*
	 * Writes the station's own group record, which later takes the group
	 * keys.  A record already written for this connection (the WLAN layer
	 * associates again when the first handshake message does not come) is
	 * not written again: the record always carries the "new" mark, which
	 * the firmware refuses for a record it holds.
	 */
	if (connection->group_record == 0U) {
		kern_memset(&station, 0, sizeof(station));
		station.wcid = MT792X_WCID_GROUP;
		station.aid = aid;
		station.enable = 1U;
		station.state = MT792X_STA_STATE_ASSOC;
		station.group = 1U;
		kern_memcpy(station.address, connection->bssid, 6U);
		connection->group_record = 1U;
		error = radio_station_send(controller, &station, deadline_ticks);
		if (error != 0)
			return error;
	}

	/* Sends the channel access parameters of a QoS access point, without waiting for an answer. */
	if (bss_info.qos != 0U) {
		kern_memset(&edca, 0, sizeof(edca));
		edca.bss_index = MT792X_RADIO_SCAN_BSS;
		kern_memcpy(edca.ac, connection->link.edca, sizeof(edca.ac));
		error = drv_mt792x_cmd_edca_build(controller->row->gen, &edca, payload,
						  sizeof(payload), &length, &command);
		if (error != 0)
			return error;

		error = radio_command_send(controller, &command, payload, length,
					   deadline_ticks);
		if (error != 0)
			return error;
	}

	/*
	 * Turns on the firmware's beacon watch of the access point: the WLAN
	 * layer, told by the radio's beacon-filter capability, no longer times
	 * the beacons out, so the firmware's beacon-loss event is the only
	 * report of a vanished access point.  Only the BCNFT tag is sent; the
	 * reference's receive filter that drops other access points' beacons
	 * is not, because this station scans while connected and needs them.
	 */
	if (controller->row->gen == MT792X_GEN_CONNAC2) {
		error = radio_beacon_filter_send(controller, &bss_info, deadline_ticks);
		if (error != 0)
			return error;
	}

	/* Notes the association in the connection's copy. */
	connection->associated = 1U;
	connection->aid = aid;
	connection->basic_rates = basic_rates;

	/* Logs the link, so the values given to the firmware can be read off. */
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s link bssid %02x:%02x:%02x:%02x:%02x:%02x aid %u band %u primary %u center %u width %u mode %u qos %u rcpi %u basic 0x%04x mode=%s agreed_width=%u\n",
		radio_interface(controller), (unsigned)connection->bssid[0],
		(unsigned)connection->bssid[1], (unsigned)connection->bssid[2],
		(unsigned)connection->bssid[3], (unsigned)connection->bssid[4],
		(unsigned)connection->bssid[5], (unsigned)aid, (unsigned)bss_info.band,
		(unsigned)bss_info.primary, (unsigned)bss_info.center,
		(unsigned)bss_info.width_code, (unsigned)connection->link.mode,
		(unsigned)bss_info.qos, (unsigned)rcpi, (unsigned)basic_rates,
		radio_mode_name(connection->link.mode), (unsigned)connection->link.width_code);

	/* Succeeded: the firmware holds the association. */
	return 0;
}

/*
 * Decides how a teardown goes on after one command.
 *
 * Returns 0 to go on, 1 to stop with success (the firmware is gone and the
 * copy is forgotten), -1 to stop with the error.  A command the firmware
 * refused names a record that is not there, so the teardown goes on.
 */
static int
radio_leave_check(
	struct mt792x_controller *controller,
	int error)
{
	/* The command was answered. */
	if (error == 0)
		return 0;

	/* A halted firmware has nothing to undo; a refusal was logged and is passed. */
	if (error == EIO) {
		if (controller->mcuq.halted != 0U)
			return 1;

		return 0;
	}

	/* Any other failure is retried by the WLAN layer. */
	return -1;
}

/*
 * Undoes what the firmware holds for the connection, in reverse: the channel
 * reservation, the access point's record, the group record and the BSS
 * (back to the interface's own, not connected), then forgets the copy.
 *
 * A firmware that is not running has nothing to undo.  Each step clears its
 * flag when it is done, so a retry repeats only what is left.
 */
static int
radio_connection_leave(
	struct mt792x_controller *controller,
	uint64_t deadline_ticks)
{
	struct mt792x_connection *connection;
	struct mt792x_bss_info bss_info;
	struct mt792x_sta_info station;
	int verdict;
	int error;

	connection = &controller->connection;

	/* Nothing is held. */
	if (connection->active == 0U)
		return 0;

	/* A firmware that is stopped, recovering or dead holds nothing to undo. */
	if (controller->state != MT792X_STATE_RUNNING ||
	    controller->session_stopped != 0U ||
	    controller->mcuq.halted != 0U) {
		radio_connection_reset(controller);
		return 0;
	}

	/* Gives the channel back. */
	if (connection->roc_held != 0U) {
		error = radio_roc_abort(controller, deadline_ticks);
		verdict = radio_leave_check(controller, error);
		if (verdict > 0) {
			radio_connection_reset(controller);
			return 0;
		}
		if (verdict < 0)
			return error;
	}

	/* Ends the firmware's beacon watch of the access point. */
	if (connection->beacon_filter != 0U) {
		error = radio_beacon_abort_send(controller, deadline_ticks);
		verdict = radio_leave_check(controller, error);
		if (verdict > 0) {
			radio_connection_reset(controller);
			return 0;
		}
		if (verdict < 0)
			return error;

		connection->beacon_filter = 0U;
	}

	/* Removes the access point's record. */
	if (connection->ap_record != 0U) {
		kern_memset(&station, 0, sizeof(station));
		station.wcid = connection->ap_wcid;
		kern_memcpy(station.address, connection->bssid, 6U);
		error = radio_station_send(controller, &station, deadline_ticks);
		verdict = radio_leave_check(controller, error);
		if (verdict > 0) {
			radio_connection_reset(controller);
			return 0;
		}
		if (verdict < 0)
			return error;

		connection->ap_record = 0U;
	}

	/* Removes the station's own group record. */
	if (connection->group_record != 0U) {
		kern_memset(&station, 0, sizeof(station));
		station.wcid = MT792X_WCID_GROUP;
		station.group = 1U;
		kern_memcpy(station.address, connection->bssid, 6U);
		error = radio_station_send(controller, &station, deadline_ticks);
		verdict = radio_leave_check(controller, error);
		if (verdict > 0) {
			radio_connection_reset(controller);
			return 0;
		}
		if (verdict < 0)
			return error;

		connection->group_record = 0U;
	}

	/* Returns the BSS to the interface's own, not connected. */
	if (connection->bss_bound != 0U) {
		kern_memset(&bss_info, 0, sizeof(bss_info));
		bss_info.active = 1U;
		bss_info.band = WLAN_BAND_2GHZ;
		bss_info.group_wcid = MT792X_WCID_GROUP;
		bss_info.band_index = drv_mt792x_devices_band_index(controller->row, WLAN_BAND_2GHZ);
		if (controller->net_device != NULL)
			kern_memcpy(bss_info.own_address, controller->net_device->hwaddr,
				    sizeof(bss_info.own_address));
		error = radio_bss_send(controller, &bss_info, deadline_ticks);
		verdict = radio_leave_check(controller, error);
		if (verdict > 0) {
			radio_connection_reset(controller);
			return 0;
		}
		if (verdict < 0)
			return error;

		connection->bss_bound = 0U;
	}

	/* Forgets the copy: everything is undone. */
	radio_connection_reset(controller);

	/* Succeeded: the firmware holds nothing of the connection. */
	return 0;
}

/*
 * Undoes a connection whose start failed.  A teardown that cannot finish
 * forgets the copy anyway: the WLAN layer does not retire a connection whose
 * start failed, and the next start writes the same records again.
 */
static void
radio_connection_abandon(
	struct mt792x_controller *controller)
{
	uint64_t leave_deadline;
	int error;

	/* Undoes what the start did. */
	leave_deadline = clock_ticks() + kern_ms_to_ticks(MT792X_RADIO_LEAVE_WAIT_MS);
	error = radio_connection_leave(controller, leave_deadline);
	if (error == 0)
		return;

	/* A teardown that cannot finish is given up. */
	kern_logf("mt792x: %s connect teardown failed error=%d\n",
		  radio_interface(controller), error);
	radio_connection_reset(controller);
}

/*
 * Sends one 802.11 frame of the connection.
 *
 * A frame that finds no token or ring slot is tried again for a short time
 * (the rings are serviced meanwhile) and at most until the deadline.  The
 * lifecycle lock is held.
 */
static int
radio_frame_send(
	struct mt792x_controller *controller,
	uint64_t generation,
	uint64_t cookie,
	enum wlan_radio_frame_class frame_class,
	uint8_t tid,
	int encrypted,
	uint64_t key_generation,
	const uint8_t *frame,
	size_t length,
	uint64_t deadline_ticks)
{
	const struct mt792x_connection *connection;
	struct mt792x_token_owner owner;
	uint64_t limit;
	int fixed_rate;
	int error;

	/* Only a running adapter with a live firmware sends. */
	error = radio_available(controller);
	if (error != 0)
		return error;
	if (controller->mcuq.halted != 0U)
		return EIO;

	/* Only the connection that was started sends. */
	if (controller->connection.active == 0U ||
	    controller->connection.generation != generation)
		return ESTALE;

	/* A frame to be encrypted needs the pairwise key it names in the chip. */
	connection = &controller->connection;
	if (encrypted != 0 &&
	    (key_generation == 0U || key_generation != connection->pairwise_key_generation))
		return EINVAL;

	/* A TID whose block-ack session is being prepared takes no frame until its queue is empty. */
	if (frame_class == WLAN_RADIO_FRAME_DATA && tid < WLAN_TID_DATA_COUNT &&
	    connection->tx_ba_draining[tid] != 0U)
		return ENOBUFS;

	/* Says whose frame it is, for its completion; only data is sent at the chip's rate. */
	kern_memset(&owner, 0, sizeof(owner));
	owner.generation = generation;
	owner.cookie = cookie;
	owner.tid = tid;
	fixed_rate = 1;

	/* Takes the frame's class from the WLAN layer's. */
	switch (frame_class) {
	case WLAN_RADIO_FRAME_MANAGEMENT:
		owner.frame_class = MT792X_TOKEN_MANAGEMENT;
		break;
	case WLAN_RADIO_FRAME_EAPOL:
		owner.frame_class = MT792X_TOKEN_EAPOL;
		break;
	case WLAN_RADIO_FRAME_DATA:
		owner.frame_class = MT792X_TOKEN_DATA;
		fixed_rate = 0;
		break;
	default:
		return EINVAL;
	}

	/* Waits for a free token or ring slot, a short time at most. */
	limit = clock_ticks() + kern_ms_to_ticks(MT792X_RADIO_SEND_WAIT_MS);
	if (deadline_ticks < limit)
		limit = deadline_ticks;

	for (;;) {
		error = drv_mt792x_txrx_send(controller, frame, length, &owner, encrypted, fixed_rate);
		if (error != ENOBUFS)
			break;

		/* Gives up when the time passed. */
		if (clock_ticks() >= limit)
			return ENOBUFS;

		/* Services the rings, which returns the tokens of sent frames. */
		(void)drv_mt792x_txrx_poll(controller, MT792X_RADIO_POLL_BUDGET);
		kern_usleep_range(MT792X_RADIO_RETRY_US, MT792X_RADIO_RETRY_US * 2U);
	}

	/* Reports a frame that could not be queued. */
	if (error != 0)
		return error;

	/* Remembers the sequence number a data frame took, for the session's start. */
	if (frame_class == WLAN_RADIO_FRAME_DATA)
		radio_tx_sequence_note(&controller->connection, tid, frame, length);

	/* Succeeded: the chip has the frame. */
	return 0;
}

/*
 * Notes the sequence number after the one a QoS data frame of the TID carries.
 *
 * A session of the TID starts there.  A frame of no TID, or too short to
 * have a sequence control, is not noted.
 */
static void
radio_tx_sequence_note(
	struct mt792x_connection *connection,
	uint8_t tid,
	const uint8_t *frame,
	size_t length)
{
	uint16_t control;

	/* Only the frames of user data TIDs have a sequence space of their own. */
	if (tid >= WLAN_TID_DATA_COUNT)
		return;
	if (length < MT792X_RADIO_SEQUENCE_OFFSET + 2U)
		return;

	/* The sequence number is the control field's upper 12 bits. */
	control = (uint16_t)((uint16_t)frame[MT792X_RADIO_SEQUENCE_OFFSET] |
			     (uint16_t)((uint16_t)frame[MT792X_RADIO_SEQUENCE_OFFSET + 1U] << 8));
	connection->tx_next_sequence[tid] =
		(uint16_t)(((control >> 4) + 1U) & MT792X_RADIO_BA_SEQUENCE_MASK);
}

/*
 * Handles the grant of a channel reservation.
 *
 * The connection start waits for its own grant itself; one that arrives
 * when nobody waits (the wait timed out, or the reservation was given back)
 * is a late one and only logged for the first few.
 */
static void
radio_roc_granted(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	struct mt792x_connection *connection;
	uint32_t duration;
	uint8_t token;
	int error;

	connection = &controller->connection;

	/* Reads the grant. */
	error = drv_mt792x_cmd_roc_grant_parse(controller->row->gen, event->payload,
					       event->payload_length, &token, &duration);

	/* A grant of the reservation the connection holds is recorded. */
	if (error == 0 && connection->active != 0U && connection->roc_held != 0U &&
	    connection->roc_token == token) {
		connection->roc_granted = 1U;
		radio_roc_band_note(controller, event->payload, event->payload_length);
		return;
	}

	/* Any other grant is late. */
	radio_event_unknown(controller, event);
}

/*
 * Takes the hardware band a channel reservation's grant names as the
 * connection's band index.
 *
 * Only rows whose band_mode is not SINGLE use it (the firmware of a
 * connac2 row has one band); a grant that does not carry one leaves the
 * connection's band index as it was.  The first grant's band is logged.
 */
static void
radio_roc_band_note(
	struct mt792x_controller *controller,
	const uint8_t *payload,
	size_t length)
{
	struct mt792x_connection *connection;
	uint8_t band_index;

	/* A row with one hardware band has nothing to take. */
	if (controller->row->band_mode == MT792X_BAND_SINGLE)
		return;

	/* A grant without a band byte changes nothing. */
	if (drv_mt792x_cmd_roc_grant_band_parse(controller->row->gen, payload, length,
						&band_index) != 0)
		return;

	connection = &controller->connection;
	connection->band_index = band_index;
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s channel grant names hardware band %u\n",
		radio_interface(controller), (unsigned)band_index);
}

/*
 * Tells the firmware that the connection is encrypted: the connected BSS
 * information again, with the CCMP security.
 *
 * The firmware wants the security before the connection's first key.  The
 * description is the association's, built from the connection's copy; the
 * connection's security becomes CCMP only when the firmware took it, so a
 * failed command is sent again with the next key.  The lifecycle lock is
 * held.
 */
static int
radio_security_set(
	struct mt792x_controller *controller,
	uint64_t deadline_ticks)
{
	struct mt792x_connection *connection;
	struct mt792x_bss_info bss_info;
	struct mt792x_sta_caps caps;
	uint16_t basic_rates;
	int error;

	connection = &controller->connection;

	/* Describes the BSS as it was associated. */
	error = radio_association_values(controller, &bss_info, &caps, &basic_rates);
	if (error != 0)
		return error;

	/* Sends it with the security, and waits for the answer. */
	bss_info.security = MT792X_BSS_SECURITY_CCMP;
	error = radio_bss_send(controller, &bss_info, deadline_ticks);
	if (error != 0)
		return error;

	/* From now on every BSS information of the connection says CCMP. */
	connection->security = MT792X_BSS_SECURITY_CCMP;
	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s bss security ccmp sent before the first key\n",
		radio_interface(controller));

	/* Succeeded: the firmware knows the connection is encrypted. */
	return 0;
}

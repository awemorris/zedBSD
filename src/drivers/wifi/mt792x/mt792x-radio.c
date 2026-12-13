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
 * offers the complete method set the WLAN layer requires.  The scan and the
 * stop side do their work; the methods that start a connection, a frame or
 * a key refuse it, so no connection ever begins, and the methods that undo
 * one have nothing to undo and succeed, so a close or a detach never fails
 * for them.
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

#include <kern/clock.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/lock.h>
#include <kern/net/net-device.h>
#include <kern/sched.h>

#include "mt792x-cmdfw.h"
#include "mt792x-cmdscan.h"
#include "mt792x-hw.h"
#include "mt792x-regd.h"
#include "mt792x-report.h"

/* How long the WLAN layer's close may stay busy before the stop is given up, in ms. */
#define MT792X_RADIO_CLOSE_WAIT_MS 5000U

/* How long the radio LED command is given to leave the ring before the reset, in us. */
#define MT792X_RADIO_LED_SETTLE_US 2000U

/* The largest payload of the commands this file builds. */
#define MT792X_RADIO_COMMAND_MAX 64U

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
static int radio_scan_available(const struct mt792x_controller *controller);
static int radio_channel_band(uint32_t channel, uint8_t *band, uint8_t *active);
static int radio_command_send(struct mt792x_controller *controller, const struct mt792x_mcu_command *command, const uint8_t *payload, size_t length, uint64_t deadline_ticks);
static const char *radio_interface(const struct mt792x_controller *controller);
static void radio_scan_done(struct mt792x_controller *controller, const struct mt792x_mcu_event *event);
static void radio_beacon_lost(struct mt792x_controller *controller, const struct mt792x_mcu_event *event);
static void radio_event_unknown(struct mt792x_controller *controller, const struct mt792x_mcu_event *event);

/*
 * The radio methods given to the WLAN layer.
 *
 * The block-ack, capability and restart methods stay empty: no capability is
 * registered yet, and a restart is asked for only by the recovery.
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
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL
};

/*
 * Handles an unsolicited event of the firmware.
 *
 * The end of a channel scan completes the channel in the WLAN layer, and the
 * loss of the connection's beacons is queued as a link loss.  The grant of a
 * channel reservation is not handled here yet, and any other event is only
 * logged for the first few, so a new kind shows up without flooding the log.
 * The lifecycle lock is held.
 */
void
drv_mt792x_radio_event(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	/* Ignores a missing controller or event. */
	if (controller == NULL || event == NULL)
		return;

	/* The events of the scan and of the beacons are the legacy ones. */
	if (event->kind == MT792X_MCU_EVENT_LEGACY_UNSOLICITED) {
		if (event->eid == MT792X_EVENT_SCAN_FINISHED) {
			radio_scan_done(controller, event);
			return;
		}

		if (event->eid == MT792X_EVENT_BEACON_LOST) {
			radio_beacon_lost(controller, event);
			return;
		}
	}

	/* Anything else is not this module's yet. */
	radio_event_unknown(controller, event);
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_radio_async_done(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_async *slot,
	int error,
	int32_t status)
{
	(void)controller;
	(void)slot;
	(void)error;
	(void)status;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_radio_tid_drained(
	struct mt792x_controller *controller,
	uint8_t tid)
{
	(void)controller;
	(void)tid;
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
	uint8_t payload[MT792X_RADIO_COMMAND_MAX];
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
	error = radio_scan_available(controller);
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

	error = drv_mt792x_cmd_scan_build(controller->row->gen, &request, payload,
					  sizeof(payload), &length, &command);
	if (error != 0) {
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
	uint8_t payload[MT792X_RADIO_COMMAND_MAX];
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
		error = drv_mt792x_cmd_scan_cancel_build(controller->row->gen,
							 controller->scan_hw_seq, payload,
							 sizeof(payload), &length, &command);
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

/* Refuses to start a connection: connecting is not built yet. */
static int
radio_connect_start(
	void *context,
	uint64_t generation,
	const struct wlan_bss_record *bss,
	uint64_t deadline_ticks)
{
	(void)context;
	(void)generation;
	(void)bss;
	(void)deadline_ticks;

	return EOPNOTSUPP;
}

/* Succeeds: no connection was ever made, so there is nothing to drop. */
static int
radio_disconnect(
	void *context,
	uint64_t generation)
{
	(void)context;
	(void)generation;

	return 0;
}

/* Refuses to send a management frame: sending is not built yet. */
static int
radio_management_transmit(
	void *context,
	uint64_t generation,
	const uint8_t *frame,
	size_t length,
	uint64_t deadline_ticks)
{
	(void)context;
	(void)generation;
	(void)frame;
	(void)length;
	(void)deadline_ticks;

	return EOPNOTSUPP;
}

/* Refuses to set up an association: connecting is not built yet. */
static int
radio_association_set(
	void *context,
	uint64_t generation,
	const uint8_t bssid[6],
	uint16_t aid,
	uint64_t deadline_ticks)
{
	(void)context;
	(void)generation;
	(void)bssid;
	(void)aid;
	(void)deadline_ticks;

	return EOPNOTSUPP;
}

/* Succeeds: no association was ever set up, so there is nothing to clear. */
static int
radio_association_clear(
	void *context,
	uint64_t generation,
	uint64_t deadline_ticks)
{
	(void)context;
	(void)generation;
	(void)deadline_ticks;

	return 0;
}

/* Refuses to send a frame: sending is not built yet. */
static int
radio_frame_transmit(
	void *context,
	const struct wlan_radio_tx_request *request)
{
	(void)context;
	(void)request;

	return EOPNOTSUPP;
}

/* Refuses to install a key: keys are not built yet. */
static int
radio_key_install(
	void *context,
	const struct wlan_radio_key_request *request)
{
	(void)context;
	(void)request;

	return EOPNOTSUPP;
}

/* Succeeds: no key was ever installed, so there is nothing to delete. */
static int
radio_key_delete(
	void *context,
	uint64_t generation,
	enum wlan_radio_key_kind kind,
	uint8_t key_index,
	uint64_t key_generation,
	uint64_t deadline_ticks)
{
	(void)context;
	(void)generation;
	(void)kind;
	(void)key_index;
	(void)key_generation;
	(void)deadline_ticks;

	return 0;
}

/* Refuses to activate keys: keys are not built yet. */
static int
radio_keys_activate(
	void *context,
	uint64_t generation,
	uint64_t pairwise_key_generation,
	uint64_t group_key_generation,
	uint64_t deadline_ticks)
{
	(void)context;
	(void)generation;
	(void)pairwise_key_generation;
	(void)group_key_generation;
	(void)deadline_ticks;

	return EOPNOTSUPP;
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

		sched_yield();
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
	uint8_t payload[MT792X_RADIO_COMMAND_MAX];
	size_t length;
	int error;

	/* Builds the command. */
	error = drv_mt792x_cmd_led_build(controller->row->gen, MT792X_LED_OFF,
					 payload, sizeof(payload), &length,
					 &command);
	if (error != 0)
		return;

	/* Sends it; a halted firmware refuses and that is fine. */
	error = drv_mt792x_mcuq_send_async(controller, &command, payload, length,
					   MT792X_MCU_PURPOSE_IGNORE, 0U);
	if (error != 0)
		return;

	/* Lets the chip fetch it before the reset takes the rings away. */
	kern_usleep_range(MT792X_RADIO_LED_SETTLE_US, MT792X_RADIO_LED_SETTLE_US * 2U);
}

/*
 * Tells whether the adapter can scan now: it runs, its recovery is not under
 * way, and its station is attached and not being detached.  The lifecycle
 * lock is held.
 */
static int
radio_scan_available(
	const struct mt792x_controller *controller)
{
	/* A stopped adapter has no firmware to scan with. */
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

	/* Succeeded: the adapter can scan. */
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
	int error;

	for (;;) {
		error = drv_mt792x_mcuq_send_async(controller, command, payload, length,
						   MT792X_MCU_PURPOSE_IGNORE, 0U);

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
 * Handles the end of a channel scan.
 *
 * The event carries the scan's number in its low 7 bits.  A number that is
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
	if (error != 0) {
		kern_logf("mt792x: %s scan done event too short bytes=%u\n",
			  radio_interface(controller), (unsigned)event->payload_length);
		return;
	}

	/* Logs the first events, so the numbering can be read off the log. */
	if (controller->scan_done_logged < MT792X_RADIO_SCAN_DONE_LOG_MAX) {
		controller->scan_done_logged++;
		kern_logf("mt792x: %s scan done %u raw 0x%02x number %u expected %u outstanding %u payload bytes %u late %u unmatched %u\n",
			  radio_interface(controller), (unsigned)controller->scan_done_logged,
			  (unsigned)event->payload[0], (unsigned)number,
			  (unsigned)controller->scan_hw_seq,
			  (unsigned)controller->scan_outstanding,
			  (unsigned)event->payload_length,
			  controller->scan_done_stale, controller->scan_done_loose);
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

	/* The channel is complete; a report the layer no longer wants is stale. */
	controller->scan_outstanding = 0U;
	if (controller->station_attached == 0U)
		return;

	error = wlan_station_report_scan_channel_complete(controller->station,
							  controller->scan_generation,
							  controller->scan_step);
	if (error != 0 && error != ESTALE)
		kern_logf("mt792x: %s scan complete report refused error=%d\n",
			  radio_interface(controller), error);
}

/*
 * Handles the loss of the connection's beacons.
 *
 * It is queued as a link loss of the connection's generation; the poll
 * delivers it after the events.  A beacon loss with no connection is ignored.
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

	/* Queues the link loss. */
	error = drv_mt792x_report_link_loss(controller->reports,
					    controller->connection.generation, ENOLINK);
	if (error != 0) {
		kern_logf("mt792x: %s beacon loss not queued error=%d\n",
			  radio_interface(controller), error);
		return;
	}

	kern_logf("mt792x: %s beacon loss, link loss queued\n", radio_interface(controller));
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

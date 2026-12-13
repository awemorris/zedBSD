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
 * offers the complete method set the WLAN layer requires, but only the stop
 * side does its work yet.  The methods that start something refuse it, so
 * no scan or connection ever begins; the methods that undo something have
 * nothing to undo and succeed, so a close or a detach never fails for them.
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
#include <kern/sched.h>

#include "mt792x-cmdfw.h"
#include "mt792x-hw.h"

/* How long the WLAN layer's close may stay busy before the stop is given up, in ms. */
#define MT792X_RADIO_CLOSE_WAIT_MS 5000U

/* How long the radio LED command is given to leave the ring before the reset, in us. */
#define MT792X_RADIO_LED_SETTLE_US 2000U

/* The largest payload of the commands this file builds. */
#define MT792X_RADIO_COMMAND_MAX 64U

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
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_mt792x_radio_event(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	(void)controller;
	(void)event;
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
}

/* Refuses to start a scan: scanning is not built yet. */
static int
radio_scan_channel_start(
	void *context,
	uint64_t generation,
	uint32_t step_index,
	uint32_t channel,
	uint64_t step_deadline_ticks)
{
	(void)context;
	(void)generation;
	(void)step_index;
	(void)channel;
	(void)step_deadline_ticks;

	return EOPNOTSUPP;
}

/* Succeeds: no scan was ever started, so there is nothing to stop. */
static int
radio_scan_stop(
	void *context,
	uint64_t generation)
{
	(void)context;
	(void)generation;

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

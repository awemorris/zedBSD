/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi PCIe transport dispatch.
 *
 * Each function calls the operation of the transport's generation, and
 * refuses a missing transport, a transport without operations and an
 * operation the generation does not provide.
 */

#include "intel-wifi-trans.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Enables the interrupt causes of the firmware load or of the running firmware.
 */
int
drv_intel_wifi_trans_enable_interrupts(
	struct intel_wifi_trans *trans,
	int runtime)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->enable_interrupts == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->enable_interrupts(trans, runtime);
}

/*
 * Disables every interrupt cause.
 */
int
drv_intel_wifi_trans_disable_interrupts(
	struct intel_wifi_trans *trans)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->disable_interrupts == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->disable_interrupts(trans);
}

/*
 * Claims and acknowledges the pending interrupt causes.
 */
int
drv_intel_wifi_trans_interrupt_claim(
	struct intel_wifi_trans *trans,
	struct intel_wifi_trans_causes *causes)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->interrupt_claim == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->interrupt_claim(trans, causes);
}

/*
 * Lets the device raise the interrupt again.
 */
int
drv_intel_wifi_trans_interrupt_rearm(
	struct intel_wifi_trans *trans)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->interrupt_rearm == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->interrupt_rearm(trans);
}

/*
 * Copies the next received packet.
 */
int
drv_intel_wifi_trans_rx_next_packet(
	struct intel_wifi_trans *trans,
	uint8_t *bytes,
	size_t capacity,
	size_t *length)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->rx_next_packet == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->rx_next_packet(trans, bytes, capacity, length);
}

/*
 * Tells whether the command ring takes a new transaction (0 when it does not).
 */
int
drv_intel_wifi_trans_command_ring_ready(
	const struct intel_wifi_trans *trans)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->command_ring_ready == NULL) {
		return 0;
	}

	/* Runs the generation's operation. */
	return trans->ops->command_ring_ready(trans);
}

/*
 * Prepares one command in the next slot of the command ring.
 */
int
drv_intel_wifi_trans_command_prepare(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_command_id *command,
	const void *payload,
	size_t payload_length,
	struct intel_wifi_ring_token *token)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->command_prepare == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->command_prepare(trans, command, payload, payload_length, token);
}

/*
 * Hands the prepared command to the device.
 */
int
drv_intel_wifi_trans_command_publish(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_ring_token *token)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->command_publish == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->command_publish(trans, token);
}

/*
 * Gives back a prepared command the device never saw.
 */
int
drv_intel_wifi_trans_command_abort_prepared(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_ring_token *token)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->command_abort_prepared == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->command_abort_prepared(trans, token);
}

/*
 * Retires the oldest command, which the device answered.
 */
int
drv_intel_wifi_trans_command_complete(
	struct intel_wifi_trans *trans,
	const struct intel_wifi_ring_token *token)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->command_complete == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->command_complete(trans, token);
}

/*
 * Counts the commands the device holds (0 for a transport without them).
 */
size_t
drv_intel_wifi_trans_command_pending_count(
	const struct intel_wifi_trans *trans)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->command_pending_count == NULL) {
		return 0U;
	}

	/* Runs the generation's operation. */
	return trans->ops->command_pending_count(trans);
}

/*
 * Names the oldest command the device holds.
 */
int
drv_intel_wifi_trans_command_oldest(
	const struct intel_wifi_trans *trans,
	struct intel_wifi_ring_token *token)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->command_oldest == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->command_oldest(trans, token);
}

/*
 * Empties the command ring after the device was reset.
 */
int
drv_intel_wifi_trans_command_after_device_reset(
	struct intel_wifi_trans *trans)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->command_after_device_reset == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->command_after_device_reset(trans);
}

/*
 * Takes the note that a device reset cleaned the command ring.
 */
int
drv_intel_wifi_trans_command_reset_take(
	struct intel_wifi_trans *trans)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->command_reset_take == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->command_reset_take(trans);
}

/*
 * Stops the transport from touching the device.
 */
int
drv_intel_wifi_trans_quiesce(
	struct intel_wifi_trans *trans)
{
	/* Refuses a transport without this operation. */
	if (trans == NULL ||
	    trans->ops == NULL ||
	    trans->ops->quiesce == NULL) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Runs the generation's operation. */
	return trans->ops->quiesce(trans);
}

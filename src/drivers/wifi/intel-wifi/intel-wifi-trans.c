/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi PCIe transport dispatch.
 *
 * Each function calls the operation of the transport's (or the data
 * transmit path's) generation, and refuses a missing transport, a transport
 * without operations and an operation the generation does not provide.
 */

#include "intel-wifi-trans.h"
#include "intel-wifi-tx-ring.h"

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

/*
 * Checks that the firmware API has what the path needs.
 */
int
drv_intel_wifi_tx_path_validate(
	const struct intel_wifi_tx_path *path,
	const struct intel_wifi_fw_api *api)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->validate == NULL) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Runs the generation's operation. */
	return path->ops->validate(api);
}

/*
 * Allocates the path's memory.
 */
int
drv_intel_wifi_tx_path_allocate(
	const struct intel_wifi_tx_path *path,
	struct drv_dma_device *dma_device,
	const struct intel_wifi_tx_ring_ops *ops,
	void *ops_argument)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->allocate == NULL) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Runs the generation's operation. */
	return path->ops->allocate(path->state, dma_device, ops, ops_argument);
}

/*
 * Builds the queue-setup command for a station and TID.
 */
int
drv_intel_wifi_tx_path_queue_add_build(
	const struct intel_wifi_tx_path *path,
	uint8_t station_id,
	uint8_t tid,
	struct intel_wifi_tx_queue_config *config)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->queue_add_build == NULL) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Runs the generation's operation. */
	return path->ops->queue_add_build(path->state, station_id, tid, config);
}

/*
 * Checks the answer to the queue-setup command and enables the queue.
 */
int
drv_intel_wifi_tx_path_queue_add_complete(
	const struct intel_wifi_tx_path *path,
	const struct intel_wifi_tx_queue_config *config,
	uint32_t hardware_generation,
	uint64_t connection_generation,
	const struct intel_wifi_protocol_message *message,
	const struct intel_wifi_protocol_pending_command *pending)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->queue_add_complete == NULL) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Runs the generation's operation. */
	return path->ops->queue_add_complete(path->state, config, hardware_generation, connection_generation, message, pending);
}

/*
 * Queues one frame.
 */
int
drv_intel_wifi_tx_path_submit(
	const struct intel_wifi_tx_path *path,
	const struct intel_wifi_tx_request *request,
	uint64_t now,
	uint64_t timeout,
	struct intel_wifi_tx_ring_handle *handle)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->submit == NULL) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Runs the generation's operation. */
	return path->ops->submit(path->state, request, now, timeout, handle);
}

/*
 * Retires the frames a transmit response reports.
 */
int
drv_intel_wifi_tx_path_complete(
	const struct intel_wifi_tx_path *path,
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_tx_ring_retired *retired)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->complete == NULL) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Runs the generation's operation. */
	return path->ops->complete(path->state, message, retired);
}

/*
 * Tells whether the oldest frame ran out of time.
 */
int
drv_intel_wifi_tx_path_timeout_oldest(
	const struct intel_wifi_tx_path *path,
	uint64_t now,
	struct intel_wifi_tx_ring_handle *handle)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->timeout_oldest == NULL) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Runs the generation's operation. */
	return path->ops->timeout_oldest(path->state, now, handle);
}

/*
 * Empties the path once the device can no longer reach it.
 */
int
drv_intel_wifi_tx_path_reset(
	const struct intel_wifi_tx_path *path,
	int dma_quiesced)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->reset == NULL) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Runs the generation's operation. */
	return path->ops->reset(path->state, dma_quiesced);
}

/*
 * Frees the path once the device can no longer reach it.
 */
int
drv_intel_wifi_tx_path_release(
	const struct intel_wifi_tx_path *path,
	int dma_quiesced)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->release == NULL) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Runs the generation's operation. */
	return path->ops->release(path->state, dma_quiesced);
}

/*
 * Tells whether the queue runs (0 when it does not).
 */
int
drv_intel_wifi_tx_path_enabled(
	const struct intel_wifi_tx_path *path)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->enabled == NULL) {
		return 0;
	}

	/* Runs the generation's operation. */
	return path->ops->enabled(path->state);
}

/*
 * Counts the frames the queue holds.
 */
size_t
drv_intel_wifi_tx_path_pending_count(
	const struct intel_wifi_tx_path *path)
{
	/* Refuses a path without this operation. */
	if (path == NULL ||
	    path->ops == NULL ||
	    path->ops->pending_count == NULL) {
		return 0U;
	}

	/* Runs the generation's operation. */
	return path->ops->pending_count(path->state);
}

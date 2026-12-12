/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private firmware command transactions.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_COMMAND_H
#define KERN_DRIVERS_INTEL_WIFI_COMMAND_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-protocol.h"
#include "intel-wifi-trans.h"

/*
 * The size of the command ring, the most commands pending at once (one slot
 * stays free so a full ring differs from an empty one), and the largest
 * payload inline in a slot and in the external buffer.
 */
#define INTEL_WIFI_COMMAND_ENTRY_COUNT 256U
#define INTEL_WIFI_COMMAND_MAX_PENDING 255U
#define INTEL_WIFI_COMMAND_INLINE_PAYLOAD_SIZE 316U
#define INTEL_WIFI_COMMAND_EXTERNAL_PAYLOAD_SIZE 4088U

/* The results of the command transactions. */
enum intel_wifi_command_result {
	INTEL_WIFI_COMMAND_OK = 0,
	INTEL_WIFI_COMMAND_INVALID = 1,
	INTEL_WIFI_COMMAND_FULL = 2,
	INTEL_WIFI_COMMAND_ENCODE_FAILED = 3,
	INTEL_WIFI_COMMAND_DOORBELL_FAILED = 4,
	INTEL_WIFI_COMMAND_MALFORMED = 5,
	INTEL_WIFI_COMMAND_FIRMWARE_FAILED = 6,
	INTEL_WIFI_COMMAND_VERSION_MISMATCH = 7,
	INTEL_WIFI_COMMAND_STALE = 8,
	INTEL_WIFI_COMMAND_DUPLICATE = 9,
	INTEL_WIFI_COMMAND_OUT_OF_ORDER = 10,
	INTEL_WIFI_COMMAND_BUFFER_TOO_SMALL = 11,
	INTEL_WIFI_COMMAND_PENDING = 12,
	INTEL_WIFI_COMMAND_TIMEOUT = 13,
	INTEL_WIFI_COMMAND_EMPTY = 14,
	INTEL_WIFI_COMMAND_POISONED = 15,
	INTEL_WIFI_COMMAND_TRANSPORT_FAILED = 16
};

/*
 * What a caller holds for one submitted command.
 *
 * The ring token names the slot; the generation tells this command from an
 * earlier one in the same slot, and the epoch ties it to one firmware run.
 */
struct intel_wifi_command_handle {
	struct intel_wifi_ring_token token;
	uint32_t generation;
	uint32_t hardware_epoch;
};

/*
 * One command to submit, with the bounds and the layout version of its
 * answer.
 */
struct intel_wifi_command_request {
	struct intel_wifi_command_id command;
	const void *payload;
	size_t payload_length;
	uint8_t response_version;
	size_t minimum_response_length;
	size_t maximum_response_length;
};

/*
 * What one ring slot is waiting for.
 *
 * An abandoned entry stays active: the device may still own the slot, so it
 * is not reused until the device is reset.
 */
struct intel_wifi_command_entry {
	uint8_t active;
	uint8_t abandoned;
	uint32_t logical_generation;
	uint64_t deadline;
	struct intel_wifi_protocol_pending_command pending;
};

/*
 * The commands pending on one command ring of one firmware epoch.
 *
 * A poisoned transaction accepts no new command, because a command was
 * abandoned in a slot the device may still own.  The last-generation and
 * last-epoch arrays remember what completed in each slot, so a repeated
 * answer or handle is told from a stale one.
 */
struct intel_wifi_command_transaction {
	struct intel_wifi_trans *trans;
	size_t max_pending;
	size_t pending_count;
	uint32_t next_generation;
	uint32_t hardware_epoch;
	uint8_t initialized;
	uint8_t poisoned;
	struct intel_wifi_command_entry entry[INTEL_WIFI_COMMAND_ENTRY_COUNT];
	uint32_t last_generation[INTEL_WIFI_COMMAND_ENTRY_COUNT];
	uint32_t last_completion_epoch[INTEL_WIFI_COMMAND_ENTRY_COUNT];
};

int
drv_intel_wifi_command_transaction_init(
	struct intel_wifi_command_transaction *transaction,
	struct intel_wifi_trans *trans,
	size_t max_pending,
	uint32_t hardware_epoch);

int
drv_intel_wifi_command_nvm_handoff_encode(
	uint8_t output[4]);

int
drv_intel_wifi_command_nvm_query_encode(
	uint8_t output[4]);

int
drv_intel_wifi_command_submit(
	struct intel_wifi_command_transaction *transaction,
	const struct intel_wifi_command_request *request,
	uint64_t now,
	uint64_t timeout,
	struct intel_wifi_command_handle *handle);

int
drv_intel_wifi_command_submit_nvm_handoff(
	struct intel_wifi_command_transaction *transaction,
	uint64_t now,
	uint64_t timeout,
	struct intel_wifi_command_handle *handle);

int
drv_intel_wifi_command_submit_nvm_query(
	struct intel_wifi_command_transaction *transaction,
	uint64_t now,
	uint64_t timeout,
	struct intel_wifi_command_handle *handle);

int
drv_intel_wifi_command_complete(
	struct intel_wifi_command_transaction *transaction,
	const uint8_t *event_bytes,
	size_t event_length,
	uint32_t hardware_epoch,
	void *response,
	size_t response_capacity,
	size_t *response_length);

int
drv_intel_wifi_command_cancel(
	struct intel_wifi_command_transaction *transaction,
	const struct intel_wifi_command_handle *handle);

int
drv_intel_wifi_command_timeout_oldest(
	struct intel_wifi_command_transaction *transaction,
	uint64_t now,
	struct intel_wifi_command_handle *handle);

void
drv_intel_wifi_command_cancel_all(
	struct intel_wifi_command_transaction *transaction);

int
drv_intel_wifi_command_after_device_reset(
	struct intel_wifi_command_transaction *transaction,
	uint32_t hardware_epoch);

int
drv_intel_wifi_command_pending_limit_set(
	struct intel_wifi_command_transaction *transaction,
	size_t max_pending);

size_t
drv_intel_wifi_command_pending_count(
	const struct intel_wifi_command_transaction *transaction);

int
drv_intel_wifi_command_is_poisoned(
	const struct intel_wifi_command_transaction *transaction);

#endif

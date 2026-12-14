/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi PCIe transport interface.
 *
 * The code above the transport (the command transaction, the firmware
 * coordinators and the PCI controller) asks for commands, interrupts and
 * received packets without knowing which generation of the PCIe transport
 * carries them.  Each generation provides one table of operations; a
 * controller keeps the table and the generation's own state in one
 * intel_wifi_trans.  Every operation runs under the controller's lifecycle
 * lock, none is called from the interrupt handler, and none sleeps longer than
 * the deadline its caller passes.
 *
 * What only one generation does (the AX210 generation's MSI-X routing and ring
 * setup before the firmware starts) stays in that generation's own interface;
 * the coordinators of that generation reach it through the generation's
 * accessor.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_TRANS_H
#define KERN_DRIVERS_INTEL_WIFI_TRANS_H

#include "intel-wifi-devices.h"
#include "intel-wifi-internal.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The results of a transport operation.  Both transport generations report
 * with the same numbers.
 */
enum intel_wifi_trans_result {
	INTEL_WIFI_TRANS_OK = 0,
	INTEL_WIFI_TRANS_INVALID = 1,
	INTEL_WIFI_TRANS_IO = 2,
	INTEL_WIFI_TRANS_ORDER = 3,
	INTEL_WIFI_TRANS_FULL = 4,
	INTEL_WIFI_TRANS_STALE = 5,
	INTEL_WIFI_TRANS_TIMEOUT = 6,
	INTEL_WIFI_TRANS_CLOCK = 7,
	INTEL_WIFI_TRANS_FAILED = 8,
	INTEL_WIFI_TRANS_AMBIGUOUS = 9,
	INTEL_WIFI_TRANS_UNSUPPORTED = 10
};

/*
 * What one claimed interrupt found, already acknowledged.
 *
 * rx is the receive-queue cause word and event the hardware-event cause word,
 * each without the causes the driver does not enable; alive is nonzero when
 * the firmware reported it is running, and fatal when the firmware or the
 * hardware reported a fault.  raw holds the two cause words as read, for the
 * log.
 */
struct intel_wifi_trans_causes {
	uint32_t rx;
	uint32_t event;
	uint32_t alive;
	uint32_t fatal;
	uint32_t raw[2];
};

struct intel_wifi_trans;

/*
 * The operations every transport generation provides.
 *
 * enable_interrupts enables the causes of the firmware load (runtime 0) or of
 * the running firmware (runtime nonzero).  rx_next_packet copies the next
 * received packet into bytes and sets *length; it reports STALE when nothing
 * arrived, and FULL when the packet does not fit (the packet is then dropped
 * and its buffer returned).  command_ring_ready tells whether the command ring
 * is set up, holds no prepared command and needs no reset cleanup.
 * command_reset_take reports OK once a device reset emptied and cleaned the
 * command ring, and forgets that it did.
 *
 * An operation a generation does not provide is NULL; the functions below
 * report it as INVALID (or as zero and false where they return a count or a
 * truth value).
 */
struct intel_wifi_trans_ops {
	int (*enable_interrupts)(struct intel_wifi_trans *trans, int runtime);
	int (*disable_interrupts)(struct intel_wifi_trans *trans);
	int (*interrupt_claim)(struct intel_wifi_trans *trans, struct intel_wifi_trans_causes *causes);
	int (*interrupt_rearm)(struct intel_wifi_trans *trans);
	int (*rx_next_packet)(struct intel_wifi_trans *trans, uint8_t *bytes, size_t capacity, size_t *length);
	int (*command_ring_ready)(const struct intel_wifi_trans *trans);
	int (*command_prepare)(struct intel_wifi_trans *trans, const struct intel_wifi_command_id *command, const void *payload, size_t payload_length, struct intel_wifi_ring_token *token);
	int (*command_publish)(struct intel_wifi_trans *trans, const struct intel_wifi_ring_token *token);
	int (*command_abort_prepared)(struct intel_wifi_trans *trans, const struct intel_wifi_ring_token *token);
	int (*command_complete)(struct intel_wifi_trans *trans, const struct intel_wifi_ring_token *token);
	size_t (*command_pending_count)(const struct intel_wifi_trans *trans);
	int (*command_oldest)(const struct intel_wifi_trans *trans, struct intel_wifi_ring_token *token);
	int (*command_after_device_reset)(struct intel_wifi_trans *trans);
	int (*command_reset_take)(struct intel_wifi_trans *trans);
	int (*quiesce)(struct intel_wifi_trans *trans);
};

/*
 * One controller's transport: the generation's operations, its private state,
 * the device row it serves and the identity registers read at attach.
 *
 * The private state belongs to the generation and lives as long as the
 * transport.
 */
struct intel_wifi_trans {
	const struct intel_wifi_trans_ops *ops;
	const struct intel_wifi_device *device;
	void *impl;
	uint32_t hardware_revision;
	uint32_t radio_identity;
};

/* The operations as functions, each refusing a transport that lacks it. */
int drv_intel_wifi_trans_enable_interrupts(struct intel_wifi_trans *trans, int runtime);
int drv_intel_wifi_trans_disable_interrupts(struct intel_wifi_trans *trans);
int drv_intel_wifi_trans_interrupt_claim(struct intel_wifi_trans *trans, struct intel_wifi_trans_causes *causes);
int drv_intel_wifi_trans_interrupt_rearm(struct intel_wifi_trans *trans);
int drv_intel_wifi_trans_rx_next_packet(struct intel_wifi_trans *trans, uint8_t *bytes, size_t capacity, size_t *length);
int drv_intel_wifi_trans_command_ring_ready(const struct intel_wifi_trans *trans);
int drv_intel_wifi_trans_command_prepare(struct intel_wifi_trans *trans, const struct intel_wifi_command_id *command, const void *payload, size_t payload_length, struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_command_publish(struct intel_wifi_trans *trans, const struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_command_abort_prepared(struct intel_wifi_trans *trans, const struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_command_complete(struct intel_wifi_trans *trans, const struct intel_wifi_ring_token *token);
size_t drv_intel_wifi_trans_command_pending_count(const struct intel_wifi_trans *trans);
int drv_intel_wifi_trans_command_oldest(const struct intel_wifi_trans *trans, struct intel_wifi_ring_token *token);
int drv_intel_wifi_trans_command_after_device_reset(struct intel_wifi_trans *trans);
int drv_intel_wifi_trans_command_reset_take(struct intel_wifi_trans *trans);
int drv_intel_wifi_trans_quiesce(struct intel_wifi_trans *trans);

struct drv_dma_device;
struct intel_wifi_fw_api;
struct intel_wifi_protocol_message;
struct intel_wifi_protocol_pending_command;
struct intel_wifi_tx_queue_config;
struct intel_wifi_tx_request;
struct intel_wifi_tx_ring_handle;
struct intel_wifi_tx_ring_ops;
struct intel_wifi_tx_ring_retired;

/*
 * The data transmit path of one controller.
 *
 * Data frames do not go through the command ring: each generation has its
 * own transmit queues (the AX210 generation's ring of intel-wifi-tx-ring.c,
 * whose queue number the firmware assigns).  The operations take the
 * generation's path state and report with the INTEL_WIFI_TX_RING_* numbers of
 * intel-wifi-tx-ring.h, whose request, handle, queue-setup and retirement
 * types every generation uses.
 *
 * validate checks that the firmware's API has what the path needs.
 * queue_add_build builds the queue-setup command for a station and TID, and
 * queue_add_complete checks the firmware's answer to it and enables the
 * queue.  reset and release require proof that the device can no longer
 * reach the path's memory.  enabled and pending_count tell whether the queue
 * runs and how many frames it holds.
 */
struct intel_wifi_tx_path_ops {
	int (*validate)(const struct intel_wifi_fw_api *api);
	int (*allocate)(void *state, struct drv_dma_device *dma_device, const struct intel_wifi_tx_ring_ops *ops, void *ops_argument);
	int (*queue_add_build)(const void *state, uint8_t station_id, uint8_t tid, struct intel_wifi_tx_queue_config *config);
	int (*queue_add_complete)(void *state, const struct intel_wifi_tx_queue_config *config, uint32_t hardware_generation, uint64_t connection_generation, const struct intel_wifi_protocol_message *message, const struct intel_wifi_protocol_pending_command *pending);
	int (*submit)(void *state, const struct intel_wifi_tx_request *request, uint64_t now, uint64_t timeout, struct intel_wifi_tx_ring_handle *handle);
	int (*complete)(void *state, const struct intel_wifi_protocol_message *message, struct intel_wifi_tx_ring_retired *retired);
	int (*timeout_oldest)(void *state, uint64_t now, struct intel_wifi_tx_ring_handle *handle);
	int (*reset)(void *state, int dma_quiesced);
	int (*release)(void *state, int dma_quiesced);
	int (*enabled)(const void *state);
	size_t (*pending_count)(const void *state);
};

/* One data transmit path: the generation's operations and its state. */
struct intel_wifi_tx_path {
	const struct intel_wifi_tx_path_ops *ops;
	void *state;
};

/*
 * The data transmit operations as functions, each refusing a path that lacks
 * it (INTEL_WIFI_TX_RING_INVALID, or zero where it returns a truth value or a
 * count).
 */
int drv_intel_wifi_tx_path_validate(const struct intel_wifi_tx_path *path, const struct intel_wifi_fw_api *api);
int drv_intel_wifi_tx_path_allocate(const struct intel_wifi_tx_path *path, struct drv_dma_device *dma_device, const struct intel_wifi_tx_ring_ops *ops, void *ops_argument);
int drv_intel_wifi_tx_path_queue_add_build(const struct intel_wifi_tx_path *path, uint8_t station_id, uint8_t tid, struct intel_wifi_tx_queue_config *config);
int drv_intel_wifi_tx_path_queue_add_complete(const struct intel_wifi_tx_path *path, const struct intel_wifi_tx_queue_config *config, uint32_t hardware_generation, uint64_t connection_generation, const struct intel_wifi_protocol_message *message, const struct intel_wifi_protocol_pending_command *pending);
int drv_intel_wifi_tx_path_submit(const struct intel_wifi_tx_path *path, const struct intel_wifi_tx_request *request, uint64_t now, uint64_t timeout, struct intel_wifi_tx_ring_handle *handle);
int drv_intel_wifi_tx_path_complete(const struct intel_wifi_tx_path *path, const struct intel_wifi_protocol_message *message, struct intel_wifi_tx_ring_retired *retired);
int drv_intel_wifi_tx_path_timeout_oldest(const struct intel_wifi_tx_path *path, uint64_t now, struct intel_wifi_tx_ring_handle *handle);
int drv_intel_wifi_tx_path_reset(const struct intel_wifi_tx_path *path, int dma_quiesced);
int drv_intel_wifi_tx_path_release(const struct intel_wifi_tx_path *path, int dma_quiesced);
int drv_intel_wifi_tx_path_enabled(const struct intel_wifi_tx_path *path);
size_t drv_intel_wifi_tx_path_pending_count(const struct intel_wifi_tx_path *path);

#endif

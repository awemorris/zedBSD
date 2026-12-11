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
	INTEL_WIFI_TRANS_AMBIGUOUS = 9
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

#endif

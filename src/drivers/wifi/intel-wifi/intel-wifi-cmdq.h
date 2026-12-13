/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi commands sent without waiting for their answers.
 *
 * While traffic flows, the driver must not stop and wait for a command's
 * answer: notifications keep arriving and would overflow the queue that
 * holds them during the wait.  Commands of the running connection (rate
 * configuration and tables, receive sessions, station and queue changes)
 * are therefore put on the command ring and recorded here; their answers
 * are matched later, as they arrive with the other notifications, and the
 * record says what the driver does next.  The table holds no lock, reads no
 * clock and allocates nothing; the controller owns it under its lifecycle
 * lock, for one firmware epoch.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_CMDQ_H
#define KERN_DRIVERS_INTEL_WIFI_CMDQ_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-ratetable.h"

/* The most commands awaiting an answer at once. */
#define INTEL_WIFI_CMDQ_SLOTS 8U

/* The results of the command table. */
enum intel_wifi_cmdq_result {
	INTEL_WIFI_CMDQ_OK = 0,
	INTEL_WIFI_CMDQ_INVALID = 1,
	INTEL_WIFI_CMDQ_FULL = 2,
	INTEL_WIFI_CMDQ_NOT_FOUND = 3,
	INTEL_WIFI_CMDQ_EXPIRED = 4,
	INTEL_WIFI_CMDQ_STALE = 5,
	INTEL_WIFI_CMDQ_UNSUPPORTED = 6
};

/* The commands the table tracks. */
enum intel_wifi_cmdq_kind {
	INTEL_WIFI_CMDQ_RATEFW_CONFIG = 1,
	INTEL_WIFI_CMDQ_RATETABLE = 2,
	INTEL_WIFI_CMDQ_SESSION_OPEN = 3,
	INTEL_WIFI_CMDQ_SESSION_CLOSE = 4,
	INTEL_WIFI_CMDQ_STATION_MODIFY = 5,
	INTEL_WIFI_CMDQ_QUEUE_CONFIG = 6
};

/*
 * What the driver does when a command's answer arrives.
 *
 * RATEFW_APPLIED: data frames of the connection now go at the firmware's
 * rate.  SESSION_BOUND: tie the answer's session number to the TID and
 * report the receive session to the common layer.  SESSION_RELEASED: forget
 * the TID's session.  TX_SESSION_STEP: send the next command of a transmit
 * session's sequence (step says which), or report the session when it was
 * the last.  RATETABLE_APPLIED: the rate table of the host's rate control
 * (the older images) is in place, so data frames of the connection may be
 * sent from it, and a held table may now be sent.  RX_SESSION_STATION: the
 * older images' station modification that opens (step 1) or closes (step
 * 0) the receive session of the TID is answered; report an opening to the
 * common layer.  NONE: nothing beyond checking the status.
 */
enum intel_wifi_cmdq_followup {
	INTEL_WIFI_CMDQ_FOLLOWUP_NONE = 0,
	INTEL_WIFI_CMDQ_FOLLOWUP_RATEFW_APPLIED = 1,
	INTEL_WIFI_CMDQ_FOLLOWUP_SESSION_BOUND = 2,
	INTEL_WIFI_CMDQ_FOLLOWUP_SESSION_RELEASED = 3,
	INTEL_WIFI_CMDQ_FOLLOWUP_TX_SESSION_STEP = 4,
	INTEL_WIFI_CMDQ_FOLLOWUP_RATETABLE_APPLIED = 5,
	INTEL_WIFI_CMDQ_FOLLOWUP_RX_SESSION_STATION = 6
};

/*
 * One command awaiting its answer.
 *
 * queue and index are the command ring slot the answer will name.
 * connection_generation is the connection the command belongs to;
 * deadline_ticks is when the missing answer counts as a command timeout.
 * tid and step are the followup's arguments.  canceled marks a command of a
 * connection that has ended: its answer is matched and dropped.
 */
struct intel_wifi_cmdq_entry {
	uint64_t connection_generation;
	uint64_t deadline_ticks;
	uint8_t kind;
	uint8_t followup;
	uint8_t queue;
	uint8_t index;
	uint8_t tid;
	uint8_t step;
	uint8_t canceled;
	uint8_t in_use;
};

/*
 * The commands of one firmware epoch that await their answers.
 *
 * held_table is a rate table that waits to be sent because another rate
 * table is still unanswered; a newer table replaces it, so at most one
 * waits.  hardware_epoch is the firmware boot the table belongs to; the
 * whole table is reset when the epoch ends.
 */
struct intel_wifi_cmdq {
	struct intel_wifi_cmdq_entry entry[INTEL_WIFI_CMDQ_SLOTS];
	uint8_t held_table[INTEL_WIFI_RATETABLE_SIZE];
	uint64_t held_table_generation;
	uint32_t hardware_epoch;
	uint8_t held_table_valid;
	uint8_t reserved[3];
};

void
drv_intel_wifi_cmdq_init(
	struct intel_wifi_cmdq *cmdq,
	uint32_t hardware_epoch);

int
drv_intel_wifi_cmdq_add(
	struct intel_wifi_cmdq *cmdq,
	const struct intel_wifi_cmdq_entry *entry);

int
drv_intel_wifi_cmdq_answer(
	struct intel_wifi_cmdq *cmdq,
	uint8_t queue,
	uint8_t index,
	struct intel_wifi_cmdq_entry *answered);

int
drv_intel_wifi_cmdq_expired(
	const struct intel_wifi_cmdq *cmdq,
	uint64_t now_ticks,
	struct intel_wifi_cmdq_entry *expired);

unsigned
drv_intel_wifi_cmdq_cancel(
	struct intel_wifi_cmdq *cmdq,
	uint64_t connection_generation);

int
drv_intel_wifi_cmdq_pending(
	const struct intel_wifi_cmdq *cmdq,
	enum intel_wifi_cmdq_kind kind);

unsigned
drv_intel_wifi_cmdq_count(
	const struct intel_wifi_cmdq *cmdq);

int
drv_intel_wifi_cmdq_table_hold(
	struct intel_wifi_cmdq *cmdq,
	uint64_t connection_generation,
	const uint8_t *payload,
	size_t length);

int
drv_intel_wifi_cmdq_table_take(
	struct intel_wifi_cmdq *cmdq,
	uint64_t connection_generation,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

#endif

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x MCU transport.
 *
 * Declared in mt792x-hw.h.
 *
 * Commands go to the firmware through the MCU ring and answers come back as
 * events on a receive ring, paired by a 4-bit sequence number.  Fifteen
 * numbers (1..15) are in play, so the transport tracks who holds each: the
 * one waited command, an async slot, an orphan (a waited command whose
 * caller gave up), or a parked number (a command nobody waits for, whose
 * late answer must not be taken for another command's).  Everything here
 * runs with the controller's lifecycle lock held, in thread context; the
 * receive rings are serviced by drv_mt792x_txrx_poll(), which hands each
 * event to drv_mt792x_mcuq_event().
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <drivers/kapi/net/net-device.h>
#include <drivers/kapi/thread.h>

#include "mt792x-cmdfw.h"
#include "mt792x-hw.h"

/* How many packets one service of the rings may handle while waiting. */
#define MT792X_MCUQ_POLL_BUDGET 32U

/* One wait step of the waiting loops, and when they start to yield. */
#define MT792X_MCUQ_STEP_US 50U
#define MT792X_MCUQ_YIELD_AFTER_US 1000U

/* The number of sequence values (0 is never a command's number). */
#define MT792X_MCUQ_SEQ_VALUES 16U

/* How often the expiry of an ignored command is logged, in milliseconds. */
#define MT792X_MCUQ_IGNORE_LOG_MS 1000U

/* How much of a core dump event is logged, and how much per log line. */
#define MT792X_MCUQ_COREDUMP_LOG_BYTES 256U
#define MT792X_MCUQ_COREDUMP_LOG_LINE 32U

/* The tid of a slot that belongs to no block-ack preparation. */
#define MT792X_MCUQ_TID_NONE 0xffU

/* How many answers of an epoch have their event header length logged. */
#define MT792X_MCUQ_ANSWER_LOG_MAX 4U

static int mcuq_seq_busy(struct mt792x_mcuq *mcuq, uint8_t seq, uint64_t now);
static int mcuq_seq_pick(struct mt792x_controller *controller, uint64_t now, uint8_t *seq);
static int mcuq_transmit(struct mt792x_controller *controller, const struct mt792x_mcu_command *command, uint8_t seq, const uint8_t *payload, size_t length);
static void mcuq_pause(uint64_t start_ticks);
static struct mt792x_mcu_async *mcuq_async_free(struct mt792x_mcuq *mcuq);
static void mcuq_park(struct mt792x_mcuq *mcuq, uint8_t seq, uint64_t until);
static void mcuq_orphan(struct mt792x_controller *controller, uint64_t firmware_deadline);
static void mcuq_answer(struct mt792x_controller *controller, const struct mt792x_mcu_event *event);
static void mcuq_answer_store(struct mt792x_mcuq *mcuq, const struct mt792x_mcu_event *event, int error, int32_t status);
static void mcuq_core_dump(struct mt792x_controller *controller, const uint8_t *packet, size_t length);
static void mcuq_log_hex(const uint8_t *bytes, size_t offset, size_t length);
static void mcuq_queue_push(struct mt792x_mcuq *mcuq, const uint8_t *packet, size_t length);
static int mcuq_queue_take(struct mt792x_controller *controller, enum mt792x_mcu_event_kind kind, uint8_t eid, uint8_t *payload, size_t capacity, size_t *length);
static void mcuq_forget(struct mt792x_mcuq *mcuq);
static void mcuq_log_answer(struct mt792x_controller *controller, const struct mt792x_mcu_event *event, size_t length);
static void mcuq_log_first_answer(struct mt792x_controller *controller, const struct mt792x_mcu_command *command, const struct mt792x_mcu_event *event);
static void mcuq_name(const struct mt792x_controller *controller, char *name, size_t capacity);

/*
 * Sends one command and waits for its answer.
 *
 * The rings are serviced here while waiting, so the answer is found even
 * with interrupts masked.  See mt792x-hw.h for the three ways the wait ends
 * without an answer.
 */
int
drv_mt792x_mcuq_send_wait(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	const uint8_t *payload,
	size_t length,
	uint64_t deadline_ticks,
	uint8_t *answer,
	size_t capacity,
	size_t *answer_length,
	int32_t *status)
{
	struct mt792x_mcuq *mcuq;
	uint64_t firmware_deadline;
	uint64_t now;
	uint64_t start;
	size_t copied;
	uint8_t seq;
	int error;

	/* Refuses a missing controller or command and an oversized payload. */
	if (controller == NULL)
		return EINVAL;
	if (command == NULL)
		return EINVAL;
	if (payload == NULL && length != 0U)
		return EINVAL;
	if (length > MT792X_MCU_PAYLOAD_MAX)
		return EINVAL;

	mcuq = &controller->mcuq;

	/* A dead firmware answers nothing, so nothing is sent to it. */
	if (mcuq->halted != 0U)
		return EIO;

	/* Only one waited command may be outstanding. */
	if (mcuq->waiting != 0U)
		return EBUSY;

	/* Chooses a sequence number nobody holds. */
	start = clock_ticks();
	error = mcuq_seq_pick(controller, start, &seq);
	if (error != 0)
		return error;

	/* Writes the command to the MCU ring. */
	error = mcuq_transmit(controller, command, seq, payload, length);
	if (error != 0)
		return error;

	/* Records what the answer must match. */
	mcuq->waiting = 1U;
	mcuq->waited_seq = seq;
	mcuq->waited_command = *command;
	mcuq->waited_status = 0;
	mcuq->answer_ready = 0U;
	mcuq->answer_length = 0U;
	mcuq->answer_error = 0;

	firmware_deadline = start + kern_ms_to_ticks(MT792X_MCU_TIMEOUT_MS);

	/* Services the rings until the answer comes or a deadline passes. */
	for (;;) {
		(void)drv_mt792x_txrx_poll(controller, MT792X_MCUQ_POLL_BUDGET);

		/* A firmware found dead while waiting ends the wait. */
		if (mcuq->halted != 0U) {
			mcuq->waiting = 0U;
			return EIO;
		}

		/* The answer has come. */
		if (mcuq->answer_ready != 0U)
			break;

		now = clock_ticks();

		/*
		 * The caller's deadline passed first: the command stays
		 * outstanding as an orphan and is not fatal.
		 */
		if (now >= deadline_ticks) {
			mcuq_orphan(controller, firmware_deadline);
			return EINPROGRESS;
		}

		/* The firmware's limit passed: the firmware is not answering. */
		if (now >= firmware_deadline) {
			mcuq->waiting = 0U;
			drv_mt792x_recover_latch(controller,
						 MT792X_FATAL_COMMAND_TIMEOUT,
						 (int)command->id);
			return ETIMEDOUT;
		}

		/* Gives the firmware a moment before the rings are read again. */
		mcuq_pause(start);
	}

	/* The wait is over whatever the answer says. */
	mcuq->waiting = 0U;
	mcuq->answer_ready = 0U;

	/* An answer too short to read is a failed command. */
	if (mcuq->answer_error != 0) {
		mcuq->answer_error = 0;
		return EIO;
	}

	/* Gives the caller the answer's payload, as much as fits. */
	copied = 0U;
	if (answer != NULL) {
		copied = mcuq->answer_length;
		if (copied > capacity)
			copied = capacity;

		if (copied != 0U)
			kern_memcpy(answer, mcuq->answer, copied);
	}

	if (answer_length != NULL)
		*answer_length = copied;

	if (status != NULL)
		*status = mcuq->waited_status;

	/* Succeeded: the command was answered. */
	return 0;
}

/*
 * Sends one command without waiting.
 *
 * A command the firmware answers takes an async slot.  One it may answer
 * but nobody waits for (NONE) parks its sequence number for the firmware
 * limit.  One it never answers (NEVER) keeps neither: the number is free
 * again at once, so a run of such commands cannot use up the numbers.
 */
int
drv_mt792x_mcuq_send_async(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	const uint8_t *payload,
	size_t length,
	uint8_t purpose,
	uint8_t tid)
{
	struct mt792x_mcu_async *slot;
	struct mt792x_mcuq *mcuq;
	uint64_t now;
	uint8_t seq;
	int error;

	/* Refuses a missing controller or command and bad arguments. */
	if (controller == NULL)
		return EINVAL;
	if (command == NULL)
		return EINVAL;
	if (payload == NULL && length != 0U)
		return EINVAL;
	if (length > MT792X_MCU_PAYLOAD_MAX)
		return EINVAL;
	if (purpose > MT792X_MCU_PURPOSE_TX_BA_OFF)
		return EINVAL;

	mcuq = &controller->mcuq;

	/* A dead firmware answers nothing, so nothing is sent to it. */
	if (mcuq->halted != 0U)
		return EIO;

	/* A command with an answer needs a slot to remember it in. */
	slot = NULL;
	if (command->answer != MT792X_MCU_ANSWER_NONE &&
	    command->answer != MT792X_MCU_ANSWER_NEVER) {
		slot = mcuq_async_free(mcuq);
		if (slot == NULL)
			return ENOBUFS;
	}

	/* Chooses a sequence number nobody holds. */
	now = clock_ticks();
	error = mcuq_seq_pick(controller, now, &seq);
	if (error != 0)
		return error;

	/* Writes the command to the MCU ring. */
	error = mcuq_transmit(controller, command, seq, payload, length);
	if (error != 0)
		return error;

	/* A command the firmware never answers leaves nothing to wait for. */
	if (command->answer == MT792X_MCU_ANSWER_NEVER)
		return 0;

	/*
	 * A command nobody waits for may still be acknowledged, so its number
	 * is parked until the firmware limit instead of being reused.
	 */
	if (slot == NULL) {
		mcuq_park(mcuq, seq, now + kern_ms_to_ticks(MT792X_MCU_SEQ_QUIET_MS));
		return 0;
	}

	/* Remembers the command so its answer can be matched and handed on. */
	slot->in_use = 1U;
	slot->seq = seq;
	slot->tid = tid;
	slot->purpose = purpose;
	slot->deadline_ticks = now + kern_ms_to_ticks(MT792X_MCU_TIMEOUT_MS);
	slot->generation = controller->connection.generation;
	slot->command = *command;

	/* Succeeded: the answer will be found by sequence number. */
	return 0;
}

/*
 * Sends a firmware body in pieces on the firmware download ring.
 *
 * When the ring is full it is reclaimed and the piece tried again until the
 * deadline.
 */
int
drv_mt792x_mcuq_scatter(
	struct mt792x_controller *controller,
	const uint8_t *bytes,
	size_t length,
	uint64_t deadline_ticks)
{
	uint64_t now;
	uint64_t start;
	size_t offset;
	size_t piece;
	int error;

	/* Refuses a missing controller or body. */
	if (controller == NULL)
		return EINVAL;
	if (bytes == NULL && length != 0U)
		return EINVAL;

	/* A dead firmware takes no download. */
	if (controller->mcuq.halted != 0U)
		return EIO;

	/* Sends the body one piece at a time. */
	start = clock_ticks();
	offset = 0U;
	while (offset < length) {
		piece = length - offset;
		if (piece > MT792X_SCATTER_MAX)
			piece = MT792X_SCATTER_MAX;

		/* Writes the piece to the ring, which has no header for it. */
		error = drv_mt792x_dma_tx_copy(controller, MT792X_RING_TX_FWDL,
					       NULL, 0U, bytes + offset, piece);
		if (error == 0) {
			offset += piece;
			continue;
		}

		/* Anything but a full ring is a real failure. */
		if (error != ENOBUFS)
			return error;

		/* Frees the slots the chip has finished with. */
		error = drv_mt792x_dma_tx_reclaim(controller, MT792X_RING_TX_FWDL);
		if (error != 0)
			return EIO;

		/* Gives up when the deadline passed with the ring still full. */
		now = clock_ticks();
		if (now >= deadline_ticks)
			return ETIMEDOUT;

		mcuq_pause(start);
	}

	/* Succeeded: the whole body is on the ring. */
	return 0;
}

/*
 * Takes one event packet from a receive ring.
 *
 * An answer finds its command by sequence number; a core dump is fatal at
 * once; every other event waits in the queue for the poll.
 */
void
drv_mt792x_mcuq_event(
	struct mt792x_controller *controller,
	const uint8_t *packet,
	size_t length)
{
	struct mt792x_mcu_event event;
	enum mt792x_mcu_event_id meaning;
	int error;

	/* Ignores a missing packet. */
	if (controller == NULL)
		return;
	if (packet == NULL)
		return;

	/* Reads the event header. */
	error = drv_mt792x_mcu_event_parse(controller->row->gen, packet, length,
					   &event);
	if (error != 0) {
		controller->mcuq.events_malformed++;
		return;
	}

	/* An answer goes to the command that asked. */
	if (event.kind == MT792X_MCU_EVENT_ANSWER) {
		mcuq_log_answer(controller, &event, length);
		mcuq_answer(controller, &event);
		return;
	}

	/* A core dump means the firmware is gone. */
	meaning = drv_mt792x_mcu_event_identify(controller->row->gen, &event);
	if (meaning == MT792X_MCU_EVENT_ID_CORE_DUMP) {
		mcuq_core_dump(controller, packet, length);
		return;
	}

	/* A firmware log or debug message is counted; the radio drops it. */
	if (meaning == MT792X_MCU_EVENT_ID_DEBUG)
		controller->mcuq.debug_events++;

	/* Everything else is kept for the poll to hand to the radio. */
	mcuq_queue_push(&controller->mcuq, packet, length);
}

/*
 * Gives the queued unsolicited events to the radio, oldest first.
 *
 * An event is taken off the queue before the radio sees it, and only the
 * events present at the start are handed on, so a radio that makes the
 * queue grow cannot keep the drain going.
 */
void
drv_mt792x_mcuq_drain_events(
	struct mt792x_controller *controller)
{
	uint8_t packet[MT792X_RX_BUFFER_SIZE / 8U];
	struct mt792x_mcu_event event;
	struct mt792x_mcuq *mcuq;
	unsigned remaining;
	size_t length;
	int error;

	/* Ignores a missing controller. */
	if (controller == NULL)
		return;

	mcuq = &controller->mcuq;

	/* Hands over the events that were queued when the drain started. */
	remaining = mcuq->event_count;
	while (remaining != 0U && mcuq->event_count != 0U) {
		remaining--;

		/* Takes the oldest event off the queue. */
		length = mcuq->event_length[mcuq->event_head];
		kern_memcpy(packet, mcuq->event_queue[mcuq->event_head], length);
		mcuq->event_head = (mcuq->event_head + 1U) % MT792X_MCU_EVENT_QUEUE_MAX;
		mcuq->event_count--;

		/* Reads its header again, now that it is out of the queue. */
		error = drv_mt792x_mcu_event_parse(controller->row->gen, packet,
						   length, &event);
		if (error != 0)
			continue;

		/* Gives it to the radio. */
		drv_mt792x_radio_event(controller, &event);
	}
}

/*
 * Expires the commands the firmware did not answer in time.
 *
 * An expired ignored command only frees its slot and parks its number; any
 * other expired command is a firmware that does not answer.  Parked numbers
 * whose time has passed come free.
 */
int
drv_mt792x_mcuq_expire(
	struct mt792x_controller *controller,
	uint64_t now_ticks)
{
	struct mt792x_mcu_async expired[MT792X_MCU_ASYNC_MAX];
	struct mt792x_mcuq *mcuq;
	uint64_t interval;
	unsigned expired_count;
	unsigned index;
	int fatal;
	int command_id;

	/* Refuses a missing controller. */
	if (controller == NULL)
		return EINVAL;

	mcuq = &controller->mcuq;
	expired_count = 0U;
	fatal = 0;
	command_id = 0;

	/* Frees every slot whose time has passed and sorts it by purpose. */
	for (index = 0U;
	     index < MT792X_MCU_ASYNC_MAX;
	     index++) {
		if (mcuq->async[index].in_use == 0U)
			continue;
		if (now_ticks < mcuq->async[index].deadline_ticks)
			continue;

		/* An ignored command only counts, and parks its number. */
		if (mcuq->async[index].purpose == MT792X_MCU_PURPOSE_IGNORE) {
			mcuq_park(mcuq, mcuq->async[index].seq,
				  now_ticks + kern_ms_to_ticks(MT792X_MCU_SEQ_QUIET_MS));
			mcuq->ignore_expired++;

			/* Logs at most once a second. */
			interval = kern_ms_to_ticks(MT792X_MCUQ_IGNORE_LOG_MS);
			if (mcuq->ignore_log_ticks == 0U ||
			    now_ticks - mcuq->ignore_log_ticks >= interval) {
				mcuq->ignore_log_ticks = now_ticks;
				if (mcuq->ignore_log_ticks == 0U)
					mcuq->ignore_log_ticks = 1U;

				kern_logf("mt792x: command 0x%x had no answer in time (%u so far)\n",
					  (unsigned)mcuq->async[index].command.id,
					  mcuq->ignore_expired);
			}

			mcuq->async[index].in_use = 0U;
			continue;
		}

		/* Any other command's silence is the firmware's fault. */
		fatal = 1;
		command_id = (int)mcuq->async[index].command.id;
		mcuq->async[index].in_use = 0U;

		/* An orphan has no one to tell; the others are told below. */
		if (mcuq->async[index].purpose != MT792X_MCU_PURPOSE_ORPHAN) {
			expired[expired_count] = mcuq->async[index];
			expired_count++;
		}
	}

	/* Frees the parked numbers whose time has passed. */
	for (index = 0U;
	     index < MT792X_MCUQ_SEQ_VALUES;
	     index++) {
		if (mcuq->seq_quiet_until[index] == 0U)
			continue;
		if (now_ticks < mcuq->seq_quiet_until[index])
			continue;

		mcuq->seq_quiet_until[index] = 0U;
	}

	/* Tells the radio that its commands got no answer. */
	for (index = 0U;
	     index < expired_count;
	     index++) {
		drv_mt792x_radio_async_done(controller, &expired[index],
					    ETIMEDOUT, 0);
	}

	/* A silent firmware ends the epoch. */
	if (fatal != 0) {
		drv_mt792x_recover_latch(controller, MT792X_FATAL_COMMAND_TIMEOUT,
					 command_id);
		return ETIMEDOUT;
	}

	/* Succeeded: nothing was fatal. */
	return 0;
}

/*
 * Reports whether any slot or parked number is outstanding.
 *
 * The poll keeps itself scheduled while this is true, so the expiry runs
 * without a timer.
 */
int
drv_mt792x_mcuq_busy(
	const struct mt792x_controller *controller)
{
	const struct mt792x_mcuq *mcuq;
	unsigned index;

	/* A missing controller has nothing outstanding. */
	if (controller == NULL)
		return 0;

	mcuq = &controller->mcuq;

	/* Looks for a slot or an orphan waiting for its answer. */
	for (index = 0U;
	     index < MT792X_MCU_ASYNC_MAX;
	     index++) {
		if (mcuq->async[index].in_use != 0U)
			return 1;
	}

	/* Looks for a parked number. */
	for (index = 0U;
	     index < MT792X_MCUQ_SEQ_VALUES;
	     index++) {
		if (mcuq->seq_quiet_until[index] != 0U)
			return 1;
	}

	/* Succeeded: nothing is outstanding. */
	return 0;
}

/* Makes every later send fail at once, because the firmware is dead. */
void
drv_mt792x_mcuq_halt(
	struct mt792x_controller *controller)
{
	/* Ignores a missing controller. */
	if (controller == NULL)
		return;

	/* Stops sends until the next firmware epoch starts. */
	controller->mcuq.halted = 1U;
}

/*
 * Forgets every wait, slot, number and queued event.
 *
 * The halted mark is left as it is, so sends keep failing after a fatal
 * latch until the next epoch starts.
 */
void
drv_mt792x_mcuq_reset(
	struct mt792x_controller *controller)
{
	/* Ignores a missing controller. */
	if (controller == NULL)
		return;

	/* Forgets what the old epoch had outstanding. */
	mcuq_forget(&controller->mcuq);
}

/*
 * Starts a firmware epoch's transport.
 *
 * Forgets as drv_mt792x_mcuq_reset() does and lets sends through again.
 */
void
drv_mt792x_mcuq_start(
	struct mt792x_controller *controller)
{
	/* Ignores a missing controller. */
	if (controller == NULL)
		return;

	/* Forgets what the old epoch had outstanding. */
	mcuq_forget(&controller->mcuq);

	/* A new epoch logs its first answers' header lengths again. */
	controller->mcuq.answers_logged = 0U;

	/* A new epoch has a live firmware to talk to. */
	controller->mcuq.halted = 0U;
}

/*
 * Waits for one unsolicited event of a kind and identifier.
 *
 * The rings are serviced as in drv_mt792x_mcuq_send_wait().  The oldest
 * queued event that matches is taken out; the others stay in order.
 */
int
drv_mt792x_mcuq_wait_event(
	struct mt792x_controller *controller,
	enum mt792x_mcu_event_kind kind,
	uint8_t eid,
	uint64_t deadline_ticks,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	uint64_t now;
	uint64_t start;
	int error;

	/* Refuses missing arguments. */
	if (controller == NULL)
		return EINVAL;
	if (payload == NULL && capacity != 0U)
		return EINVAL;
	if (length == NULL)
		return EINVAL;

	/* A dead firmware raises no event. */
	if (controller->mcuq.halted != 0U)
		return EIO;

	/* Services the rings until the event comes or the deadline passes. */
	start = clock_ticks();
	for (;;) {
		(void)drv_mt792x_txrx_poll(controller, MT792X_MCUQ_POLL_BUDGET);

		/* A firmware found dead while waiting ends the wait. */
		if (controller->mcuq.halted != 0U)
			return EIO;

		/* Takes the event if it has arrived. */
		error = mcuq_queue_take(controller, kind, eid, payload, capacity,
					length);
		if (error == 0)
			break;

		/* The caller's deadline passed; this is not fatal. */
		now = clock_ticks();
		if (now >= deadline_ticks)
			return ETIMEDOUT;

		mcuq_pause(start);
	}

	/* Succeeded: the event's payload is with the caller. */
	return 0;
}

/*
 * Tells whether a sequence number is held, and frees a parked one whose
 * time has passed.
 */
static int
mcuq_seq_busy(
	struct mt792x_mcuq *mcuq,
	uint8_t seq,
	uint64_t now)
{
	unsigned index;

	/* The waited command holds its number. */
	if (mcuq->waiting != 0U && mcuq->waited_seq == seq)
		return 1;

	/* An async slot or an orphan holds its number. */
	for (index = 0U;
	     index < MT792X_MCU_ASYNC_MAX;
	     index++) {
		if (mcuq->async[index].in_use != 0U &&
		    mcuq->async[index].seq == seq)
			return 1;
	}

	/* A parked number is held until its end, which is compared now. */
	if (mcuq->seq_quiet_until[seq] != 0U) {
		if (now < mcuq->seq_quiet_until[seq])
			return 1;

		mcuq->seq_quiet_until[seq] = 0U;
	}

	/* Succeeded: nobody holds the number. */
	return 0;
}

/* Chooses the next sequence number nobody holds, or says none is free. */
static int
mcuq_seq_pick(
	struct mt792x_controller *controller,
	uint64_t now,
	uint8_t *seq)
{
	struct mt792x_mcuq *mcuq;
	uint8_t candidate;
	unsigned tries;
	int busy;

	mcuq = &controller->mcuq;

	/* Tries each of the fifteen numbers once. */
	for (tries = 0U;
	     tries < MT792X_MCUQ_SEQ_VALUES - 1U;
	     tries++) {
		candidate = drv_mt792x_mcu_seq_next(&mcuq->seq_counter);

		busy = mcuq_seq_busy(mcuq, candidate, now);
		if (busy != 0)
			continue;

		*seq = candidate;
		return 0;
	}

	/* Every number is held. */
	mcuq->seq_exhausted++;
	return ENOBUFS;
}

/*
 * Builds a command's header and writes header and payload to the MCU ring.
 *
 * A full ring is reclaimed once and the write tried again.
 */
static int
mcuq_transmit(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	uint8_t seq,
	const uint8_t *payload,
	size_t length)
{
	uint8_t header[MT792X_MCU_HEADER_MAX];
	size_t header_length;
	int error;

	/* Builds the command's descriptor and header. */
	error = drv_mt792x_mcu_encode(controller->row->gen, command, seq, length,
				      header, sizeof(header), &header_length);
	if (error != 0)
		return error;

	/* Writes the command to the MCU ring. */
	error = drv_mt792x_dma_tx_copy(controller, MT792X_RING_TX_MCU, header,
				       header_length, payload, length);
	if (error == ENOBUFS) {
		/* Frees the slots the chip has finished with and tries again. */
		error = drv_mt792x_dma_tx_reclaim(controller, MT792X_RING_TX_MCU);
		if (error != 0)
			return EIO;

		error = drv_mt792x_dma_tx_copy(controller, MT792X_RING_TX_MCU,
					       header, header_length, payload,
					       length);
	}

	if (error != 0)
		return error;

	/* Succeeded: the command is on the ring. */
	return 0;
}

/*
 * Waits one step of a waiting loop.
 *
 * Short waits spin; a loop that has waited a while yields the processor
 * instead of spinning on.
 */
static void
mcuq_pause(
	uint64_t start_ticks)
{
	uint64_t counter;
	uint64_t frequency;
	uint64_t origin;
	uint64_t step_ticks;
	uint64_t waited;
	bool counted;

	/* A loop that has waited a while gives the processor away. */
	waited = kern_ticks_to_us(clock_ticks() - start_ticks);
	if (waited >= MT792X_MCUQ_YIELD_AFTER_US) {
		kern_thread_yield();
		return;
	}

	/* Reads where the spin starts. */
	counted = kern_rtc_read_counter(&origin, &frequency);
	if (!counted)
		return;

	/* Converts the step into counter ticks, rounding up. */
	step_ticks = (frequency * MT792X_MCUQ_STEP_US + 999999U) / 1000000U;
	if (step_ticks == 0U)
		step_ticks = 1U;

	/* Spins until the counter has advanced by the step. */
	for (;;) {
		atomic_spin_hint();

		counted = kern_rtc_read_counter(&counter, &frequency);
		if (!counted)
			return;

		if (counter - origin >= step_ticks)
			return;
	}
}

/* Finds a free async slot, or NULL when all are in use. */
static struct mt792x_mcu_async *
mcuq_async_free(
	struct mt792x_mcuq *mcuq)
{
	unsigned index;

	/* Looks for an unused slot. */
	for (index = 0U;
	     index < MT792X_MCU_ASYNC_MAX;
	     index++) {
		if (mcuq->async[index].in_use == 0U)
			return &mcuq->async[index];
	}

	/* Every slot is in use. */
	return NULL;
}

/* Parks a sequence number until the given time. */
static void
mcuq_park(
	struct mt792x_mcuq *mcuq,
	uint8_t seq,
	uint64_t until)
{
	/* A number is parked by remembering when it comes free. */
	mcuq->seq_quiet_until[seq] = until;
}

/*
 * Leaves the waited command outstanding after its caller gave up.
 *
 * It takes an async slot of purpose ORPHAN; when no slot is free its number
 * is parked instead, which also drops the late answer.
 */
static void
mcuq_orphan(
	struct mt792x_controller *controller,
	uint64_t firmware_deadline)
{
	struct mt792x_mcu_async *slot;
	struct mt792x_mcuq *mcuq;

	mcuq = &controller->mcuq;

	/* The wait is over for the caller. */
	mcuq->waiting = 0U;

	/* Keeps the number held, so the late answer is not mistaken. */
	slot = mcuq_async_free(mcuq);
	if (slot == NULL) {
		mcuq_park(mcuq, mcuq->waited_seq, firmware_deadline);
		return;
	}

	slot->in_use = 1U;
	slot->seq = mcuq->waited_seq;
	slot->tid = MT792X_MCUQ_TID_NONE;
	slot->purpose = MT792X_MCU_PURPOSE_ORPHAN;
	slot->deadline_ticks = firmware_deadline;
	slot->generation = controller->connection.generation;
	slot->command = mcuq->waited_command;
}

/*
 * Finds the command an answer belongs to.
 *
 * Order: the waited command, the async slots and orphans, the parked
 * numbers; an answer nobody owns is dropped and counted.
 */
static void
mcuq_answer(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event)
{
	struct mt792x_mcu_async slot_copy;
	struct mt792x_mcuq *mcuq;
	enum mt792x_gen gen;
	uint64_t now;
	unsigned index;
	int32_t status;
	int error;

	mcuq = &controller->mcuq;
	gen = controller->row->gen;
	status = 0;

	/* The waited command comes first. */
	if (mcuq->waiting != 0U &&
	    mcuq->answer_ready == 0U &&
	    event->seq == mcuq->waited_seq) {
		error = drv_mt792x_mcu_answer_read(gen, &mcuq->waited_command,
						   mcuq->waited_seq, event, &status);
		if (error != EAGAIN) {
			mcuq_answer_store(mcuq, event, error, status);
			return;
		}
	}

	/* Then the async slots and orphans. */
	for (index = 0U;
	     index < MT792X_MCU_ASYNC_MAX;
	     index++) {
		if (mcuq->async[index].in_use == 0U)
			continue;
		if (mcuq->async[index].seq != event->seq)
			continue;

		error = drv_mt792x_mcu_answer_read(gen, &mcuq->async[index].command,
						   mcuq->async[index].seq, event,
						   &status);
		if (error == EAGAIN)
			continue;

		/* Frees the slot first, so the radio may send again. */
		slot_copy = mcuq->async[index];
		mcuq->async[index].in_use = 0U;

		/* The first answer of each unified command is logged, whoever it is for. */
		if (error == 0)
			mcuq_log_first_answer(controller, &slot_copy.command, event);

		/* An orphan's or an ignored command's answer is dropped. */
		if (slot_copy.purpose == MT792X_MCU_PURPOSE_ORPHAN)
			return;
		if (slot_copy.purpose == MT792X_MCU_PURPOSE_IGNORE)
			return;

		/* An answer too short to read is a failed command. */
		if (error != 0) {
			drv_mt792x_radio_async_done(controller, &slot_copy, EIO, 0);
			return;
		}

		drv_mt792x_radio_async_done(controller, &slot_copy, 0, status);
		return;
	}

	/* Then the parked numbers: the firmware answered, nothing more comes. */
	now = clock_ticks();
	if (event->seq < MT792X_MCUQ_SEQ_VALUES &&
	    mcuq->seq_quiet_until[event->seq] != 0U &&
	    now < mcuq->seq_quiet_until[event->seq]) {
		mcuq->seq_quiet_until[event->seq] = 0U;
		mcuq->quiet_answers++;
		return;
	}

	/* Nobody owns the answer. */
	mcuq->unmatched_answers++;
}

/* Keeps the waited command's answer for send_wait to collect. */
static void
mcuq_answer_store(
	struct mt792x_mcuq *mcuq,
	const struct mt792x_mcu_event *event,
	int error,
	int32_t status)
{
	size_t length;

	/* An answer that could not be read fails the command. */
	if (error != 0) {
		mcuq->answer_error = EIO;
		mcuq->answer_length = 0U;
		mcuq->waited_status = 0;
		mcuq->answer_ready = 1U;
		return;
	}

	/* Keeps the payload, as much as the buffer holds. */
	length = event->payload_length;
	if (length > sizeof(mcuq->answer))
		length = sizeof(mcuq->answer);

	if (length != 0U)
		kern_memcpy(mcuq->answer, event->payload, length);

	mcuq->answer_length = length;
	mcuq->waited_status = status;
	mcuq->answer_error = 0;
	mcuq->answer_ready = 1U;
}

/*
 * Handles a core dump event: logs its start once per epoch and latches the
 * fatal cause (which only acts while the controller is running).
 */
static void
mcuq_core_dump(
	struct mt792x_controller *controller,
	const uint8_t *packet,
	size_t length)
{
	struct mt792x_mcuq *mcuq;
	size_t logged;
	size_t offset;
	size_t line;

	mcuq = &controller->mcuq;

	/* Logs the start of the dump the first time it is seen. */
	if (mcuq->coredump_logged == 0U) {
		mcuq->coredump_logged = 1U;

		logged = length;
		if (logged > MT792X_MCUQ_COREDUMP_LOG_BYTES)
			logged = MT792X_MCUQ_COREDUMP_LOG_BYTES;

		kern_logf("mt792x: firmware core dump event, %u bytes, first %u:\n",
			  (unsigned)length, (unsigned)logged);

		/* Writes the bytes a line at a time. */
		for (offset = 0U;
		     offset < logged;
		     offset += MT792X_MCUQ_COREDUMP_LOG_LINE) {
			line = logged - offset;
			if (line > MT792X_MCUQ_COREDUMP_LOG_LINE)
				line = MT792X_MCUQ_COREDUMP_LOG_LINE;

			mcuq_log_hex(packet, offset, line);
		}
	}

	/* The firmware is gone. */
	drv_mt792x_recover_latch(controller, MT792X_FATAL_COREDUMP, 0);
}

/* Logs one line of bytes in lowercase hexadecimal. */
static void
mcuq_log_hex(
	const uint8_t *bytes,
	size_t offset,
	size_t length)
{
	static const char digits[] = "0123456789abcdef";
	char text[MT792X_MCUQ_COREDUMP_LOG_LINE * 2U + 1U];
	size_t index;

	/* Spells each byte as two hexadecimal digits. */
	for (index = 0U;
	     index < length;
	     index++) {
		text[index * 2U] = digits[bytes[offset + index] >> 4];
		text[index * 2U + 1U] = digits[bytes[offset + index] & 0x0fU];
	}

	text[length * 2U] = '\0';

	kern_logf("mt792x:   %03x %s\n", (unsigned)offset, text);
}

/*
 * Appends an unsolicited event to the queue.
 *
 * Only the first bytes of a long packet are kept; the oldest event is
 * dropped (and counted) when the queue is full.
 */
static void
mcuq_queue_push(
	struct mt792x_mcuq *mcuq,
	const uint8_t *packet,
	size_t length)
{
	unsigned index;

	/* Makes room by dropping the oldest event. */
	if (mcuq->event_count >= MT792X_MCU_EVENT_QUEUE_MAX) {
		mcuq->event_head = (mcuq->event_head + 1U) % MT792X_MCU_EVENT_QUEUE_MAX;
		mcuq->event_count--;
		mcuq->events_dropped++;
	}

	/* Keeps as much of the packet as an entry holds. */
	if (length > sizeof(mcuq->event_queue[0]))
		length = sizeof(mcuq->event_queue[0]);

	index = (mcuq->event_head + mcuq->event_count) % MT792X_MCU_EVENT_QUEUE_MAX;
	kern_memcpy(mcuq->event_queue[index], packet, length);
	mcuq->event_length[index] = length;
	mcuq->event_count++;
}

/*
 * Takes the oldest queued event of a kind and identifier out of the queue
 * and copies its payload.  The other events keep their order.
 */
static int
mcuq_queue_take(
	struct mt792x_controller *controller,
	enum mt792x_mcu_event_kind kind,
	uint8_t eid,
	uint8_t *payload,
	size_t capacity,
	size_t *length)
{
	struct mt792x_mcu_event event;
	struct mt792x_mcuq *mcuq;
	unsigned position;
	unsigned from;
	unsigned to;
	size_t copied;
	int error;

	mcuq = &controller->mcuq;

	/* Looks at the queued events, oldest first. */
	for (position = 0U;
	     position < mcuq->event_count;
	     position++) {
		from = (mcuq->event_head + position) % MT792X_MCU_EVENT_QUEUE_MAX;

		error = drv_mt792x_mcu_event_parse(controller->row->gen,
						   mcuq->event_queue[from],
						   mcuq->event_length[from],
						   &event);
		if (error != 0)
			continue;
		if (event.kind != kind)
			continue;
		if (event.eid != eid)
			continue;

		/* Gives the caller the payload, as much as fits. */
		copied = event.payload_length;
		if (copied > capacity)
			copied = capacity;

		if (copied != 0U)
			kern_memcpy(payload, event.payload, copied);

		*length = copied;

		/* Closes the gap the event leaves in the queue. */
		for (;
		     position + 1U < mcuq->event_count;
		     position++) {
			to = (mcuq->event_head + position) % MT792X_MCU_EVENT_QUEUE_MAX;
			from = (mcuq->event_head + position + 1U) % MT792X_MCU_EVENT_QUEUE_MAX;

			kern_memcpy(mcuq->event_queue[to], mcuq->event_queue[from],
				    mcuq->event_length[from]);
			mcuq->event_length[to] = mcuq->event_length[from];
		}

		mcuq->event_count--;

		/* Succeeded: the event is out of the queue. */
		return 0;
	}

	/* The event has not arrived. */
	return ENOENT;
}

/* Forgets every wait, slot, parked number and queued event. */
static void
mcuq_forget(
	struct mt792x_mcuq *mcuq)
{
	/* Forgets the waited command and its answer. */
	mcuq->waiting = 0U;
	mcuq->waited_seq = 0U;
	mcuq->answer_ready = 0U;
	mcuq->answer_length = 0U;
	mcuq->answer_error = 0;
	mcuq->waited_status = 0;

	/* Forgets the async slots, orphans and parked numbers. */
	kern_memset(mcuq->async, 0, sizeof(mcuq->async));
	kern_memset(mcuq->seq_quiet_until, 0, sizeof(mcuq->seq_quiet_until));

	/* Forgets the queued events. */
	mcuq->event_head = 0U;
	mcuq->event_count = 0U;
	kern_memset(mcuq->event_length, 0, sizeof(mcuq->event_length));

	/* A new epoch may report its own core dump. */
	mcuq->coredump_logged = 0U;
}

/*
 * Logs the event header length of the first few answers of an epoch, with
 * the length of the packet it came in, so the length field can be compared
 * with what the receive ring delivered.
 */
static void
mcuq_log_answer(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_event *event,
	size_t length)
{
	char name[24];

	/* Only the first answers of an epoch are logged. */
	if (controller->mcuq.answers_logged >= MT792X_MCUQ_ANSWER_LOG_MAX)
		return;
	controller->mcuq.answers_logged++;

	/* Names the interface, or the PCI function before there is one. */
	mcuq_name(controller, name, sizeof(name));

	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s event answer %u header len %u eid 0x%02x seq %u packet bytes %u\n",
		name, controller->mcuq.answers_logged, (unsigned)event->length,
		(unsigned)event->eid, (unsigned)event->seq, (unsigned)length);
}

/*
 * Logs the first answer of each unified command whose answer is matched by
 * its sequence number alone: the first payload byte and the 32-bit word at
 * offset 4, which show whether the firmware echoes the command number and
 * a status there (the transport reports such an answer's status as 0).
 * Each command number is logged once for the life of the controller.
 */
static void
mcuq_log_first_answer(
	struct mt792x_controller *controller,
	const struct mt792x_mcu_command *command,
	const struct mt792x_mcu_event *event)
{
	struct mt792x_mcuq *mcuq;
	char name[24];
	uint32_t status;
	unsigned index;

	mcuq = &controller->mcuq;

	/* Only the unified commands read by sequence number alone are of interest. */
	if (command->kind != MT792X_MCU_UNI)
		return;
	if (command->answer != MT792X_MCU_ANSWER_PAYLOAD)
		return;

	/* A command whose answer was already logged is not logged again. */
	for (index = 0U;
	     index < mcuq->answer_id_count;
	     index++) {
		if (mcuq->answer_ids_logged[index] == command->id)
			return;
	}

	/* The list of logged commands is full. */
	if (mcuq->answer_id_count >= MT792X_MCU_ANSWER_ID_MAX)
		return;
	mcuq->answer_ids_logged[mcuq->answer_id_count] = command->id;
	mcuq->answer_id_count++;

	mcuq_name(controller, name, sizeof(name));

	/* An answer too short to hold the status word is logged by its length. */
	if (event->payload_length < 8U) {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"mt792x: %s answer cid 0x%02x payload bytes %u\n", name,
			(unsigned)command->id, (unsigned)event->payload_length);
		return;
	}

	status = (uint32_t)event->payload[4] |
		 ((uint32_t)event->payload[5] << 8) |
		 ((uint32_t)event->payload[6] << 16) |
		 ((uint32_t)event->payload[7] << 24);

	kern_logf_debug(KERN_LOG_CLASS_NET,
		"mt792x: %s answer cid 0x%02x byte0 0x%02x status 0x%08x\n", name,
		(unsigned)command->id, (unsigned)event->payload[0], status);
}

/* Writes the interface name, or the PCI function before there is an interface. */
static void
mcuq_name(
	const struct mt792x_controller *controller,
	char *name,
	size_t capacity)
{
	/* Names the interface when the controller has one. */
	if (controller->net_device != NULL && controller->net_device->name[0] != '\0') {
		kern_snprintf(name, capacity, "%s", controller->net_device->name);
		return;
	}

	/* Names the PCI function otherwise. */
	kern_snprintf(name, capacity, "%04x:%02x:%02x.%x",
		      (unsigned)controller->identity.segment,
		      (unsigned)controller->identity.bus,
		      (unsigned)controller->identity.device,
		      (unsigned)controller->identity.function);
}

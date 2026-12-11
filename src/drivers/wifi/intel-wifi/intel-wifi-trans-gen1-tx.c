/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi first-generation PCIe transport: the transmit queues.
 *
 * The command queue is queue 0.  Its TFD ring has 256 TFDs, but only 32
 * command slots: the TFD at index i uses slot i & 31, so at most 31 commands
 * are outstanding and no two of them share a slot.  The host fills the TFD at
 * the write index, then tells the scheduler the new write index together with
 * the queue number through the transmit doorbell (HBUS_TARG_WRPTR).  The
 * firmware answers a command with the same sequence (queue << 8 | index), and
 * the host retires the commands in order.
 *
 * Values referenced: Linux v6.17 drivers/net/wireless/intel/iwlwifi/pcie/tx.c
 * (iwl_pcie_enqueue_hcmd and iwl_pcie_txq_inc_wr_ptr: the 20-byte first
 * buffer, the header forms, the sequence and the doorbell value),
 * iwl-trans.h (IWL_CMD_QUEUE_SIZE, 32) and fw/api/cmdhdr.h (the sequence).
 */

#include "intel-wifi-gen1-desc.h"
#include "intel-wifi-trans-gen1.h"
#include <kern/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/* The bytes of a command the device reads through the TFD's first buffer. */
#define IWIFI_GEN1_FIRST_BUFFER_SIZE	20U

/* The command group whose commands carry the 4-byte header. */
#define IWIFI_GEN1_GROUP_NARROW		0U

/* The commands outstanding at most: one slot fewer than the 32. */
#define IWIFI_GEN1_COMMAND_OUTSTANDING	(INTEL_WIFI_GEN1_COMMAND_SLOTS - 1U)

/* The TFD indices of a ring wrap at 256. */
#define IWIFI_GEN1_TFD_INDEX_MASK	(INTEL_WIFI_GEN1_TFD_RING_SIZE - 1U)

static int iwifi_gen1_command_usable(const struct intel_wifi_trans_gen1 *gen1);
static uint8_t *iwifi_gen1_command_tfd(struct intel_wifi_trans_gen1 *gen1, uint16_t index);
static uint8_t *iwifi_gen1_command_slot(struct intel_wifi_trans_gen1 *gen1, uint16_t index);
static void iwifi_gen1_command_scrub(struct intel_wifi_trans_gen1 *gen1, uint16_t index);
static int iwifi_gen1_command_matches(const struct intel_wifi_ring_token *token, uint16_t index);

/*
 * Empties the command queue over the memory of the running boot.
 */
int
drv_intel_wifi_trans_gen1_command_init(
	struct intel_wifi_trans_gen1 *gen1)
{
	struct intel_wifi_gen1_dma *dma;

	/* Refuses a transport without the memory of a boot. */
	if (gen1 == NULL || gen1->dma == NULL || !gen1->dma->prepared)
		return INTEL_WIFI_TRANS_INVALID;

	/* Clears the ring, the slots and the external buffer. */
	dma = gen1->dma;
	kern_memset(dma->tfd[0].address, 0, dma->tfd[0].size);
	kern_memset(dma->command_slots.address, 0, dma->command_slots.size);
	kern_memset(dma->command_external.address, 0, dma->command_external.size);

	/* Succeeded: an empty queue that takes commands. */
	kern_memset(&gen1->command, 0, sizeof(gen1->command));
	gen1->command.active = 1U;
	gen1->command_prepared = 0U;
	gen1->command_prepared_index = 0U;
	gen1->command_external_active = 0U;
	gen1->command_external_index = 0U;
	gen1->command_reset_required = 0U;
	gen1->command_reset_completed = 0U;
	gen1->quiesced = 0U;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Tells whether the command queue takes a new command.
 */
int
drv_intel_wifi_trans_gen1_command_ring_ready(
	const struct intel_wifi_trans_gen1 *gen1)
{
	int usable;

	/* An active queue with nothing prepared and no reset owed. */
	if (gen1 == NULL)
		return 0;
	usable = iwifi_gen1_command_usable(gen1);
	if (!usable || gen1->command_prepared || gen1->command_reset_required)
		return 0;
	return 1;
}

/*
 * Fills the TFD of one command without ringing the doorbell.
 */
int
drv_intel_wifi_trans_gen1_command_prepare(
	struct intel_wifi_trans_gen1 *gen1,
	const struct intel_wifi_command_id *command,
	const void *payload,
	size_t payload_length,
	struct intel_wifi_ring_token *token)
{
	struct intel_wifi_ring_token reserved;
	struct intel_wifi_tfd_buffer buffer[2];
	uint8_t *bytes;
	uint64_t address;
	size_t header_size;
	size_t total_length;
	size_t buffer_count;
	size_t clear_size;
	uint16_t index;
	int external;
	int usable;
	int result;

	/* Refuses missing arguments. */
	if (gen1 == NULL || command == NULL || token == NULL ||
	    (payload == NULL && payload_length != 0U)) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Requires a queue that takes commands. */
	usable = iwifi_gen1_command_usable(gen1);
	if (!usable || gen1->command_prepared || gen1->command_reset_required)
		return INTEL_WIFI_TRANS_ORDER;

	/* Refuses a full queue. */
	if (gen1->command.used >= IWIFI_GEN1_COMMAND_OUTSTANDING)
		return INTEL_WIFI_TRANS_FULL;

	/* The header form of the group. */
	header_size = INTEL_WIFI_WIDE_COMMAND_HEADER_SIZE;
	if (command->group == IWIFI_GEN1_GROUP_NARROW)
		header_size = INTEL_WIFI_NARROW_COMMAND_HEADER_SIZE;

	/* A command longer than a slot goes to the external buffer, if it is free. */
	total_length = header_size + payload_length;
	external = 0;
	if (payload_length > INTEL_WIFI_GEN1_COMMAND_INLINE_MAX) {
		if (payload_length > INTEL_WIFI_MAX_COMMAND_PAYLOAD)
			return INTEL_WIFI_TRANS_INVALID;
		if (gen1->command_external_active)
			return INTEL_WIFI_TRANS_FULL;
		external = 1;
	}

	/* Names the command by its TFD. */
	index = gen1->command.write_ptr;
	reserved.queue = (uint8_t)INTEL_WIFI_GEN1_COMMAND_QUEUE;
	reserved.index = (uint8_t)index;

	/* Locates the bytes of the command. */
	if (external) {
		bytes = gen1->dma->command_external.address;
		address = gen1->dma->command_external.device_address;
		clear_size = INTEL_WIFI_GEN1_COMMAND_EXTERNAL_SIZE;
	} else {
		bytes = iwifi_gen1_command_slot(gen1, index);
		address = gen1->dma->command_slots.device_address +
			  (uint64_t)(index & (INTEL_WIFI_GEN1_COMMAND_SLOTS - 1U)) *
			  INTEL_WIFI_GEN1_COMMAND_SLOT_SIZE;
		clear_size = INTEL_WIFI_GEN1_COMMAND_SLOT_SIZE;
	}
	kern_memset(bytes, 0, clear_size);

	/* Writes the header. */
	if (header_size == INTEL_WIFI_NARROW_COMMAND_HEADER_SIZE) {
		result = drv_intel_wifi_narrow_command_encode(bytes, command->opcode,
							      0U, &reserved);
	} else {
		result = drv_intel_wifi_wide_command_encode(bytes, command,
							    (uint16_t)payload_length,
							    &reserved);
	}
	if (result != INTEL_WIFI_SUCCESS) {
		kern_memset(bytes, 0, clear_size);
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Copies the payload after the header. */
	if (payload_length != 0U)
		kern_memcpy(bytes + header_size, payload, payload_length);

	/* The first 20 bytes, then the rest. */
	buffer[0].address = address;
	buffer[0].length = (uint16_t)total_length;
	buffer_count = 1U;
	if (total_length > IWIFI_GEN1_FIRST_BUFFER_SIZE) {
		buffer[0].length = IWIFI_GEN1_FIRST_BUFFER_SIZE;
		buffer[1].address = address + IWIFI_GEN1_FIRST_BUFFER_SIZE;
		buffer[1].length = (uint16_t)(total_length - IWIFI_GEN1_FIRST_BUFFER_SIZE);
		buffer_count = 2U;
	}

	/* Encodes the TFD; a failure clears the command again. */
	result = drv_intel_wifi_gen1_tfd_encode(iwifi_gen1_command_tfd(gen1, index),
						buffer, buffer_count);
	if (result != INTEL_WIFI_SUCCESS) {
		kern_memset(bytes, 0, clear_size);
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Reserves the TFD and the external buffer. */
	gen1->command.write_ptr = (uint16_t)((index + 1U) & IWIFI_GEN1_TFD_INDEX_MASK);
	gen1->command.used++;
	if (external) {
		gen1->command_external_active = 1U;
		gen1->command_external_index = index;
	}

	/* Succeeded: the command waits for its doorbell. */
	gen1->command_prepared = 1U;
	gen1->command_prepared_index = index;
	*token = reserved;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Rings the doorbell of the prepared command.
 */
int
drv_intel_wifi_trans_gen1_command_publish(
	struct intel_wifi_trans_gen1 *gen1,
	const struct intel_wifi_ring_token *token)
{
	uint32_t doorbell;
	int usable;
	int matches;
	int result;

	/* Refuses missing arguments. */
	if (gen1 == NULL || token == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/* Requires a prepared command. */
	usable = iwifi_gen1_command_usable(gen1);
	if (!usable || !gen1->command_prepared)
		return INTEL_WIFI_TRANS_ORDER;

	/* Refuses a token of another command. */
	matches = iwifi_gen1_command_matches(token, gen1->command_prepared_index);
	if (!matches)
		return INTEL_WIFI_TRANS_STALE;

	/* Tells the scheduler the write index after the command. */
	doorbell = (uint32_t)((gen1->command_prepared_index + 1U) & IWIFI_GEN1_TFD_INDEX_MASK) |
		   (INTEL_WIFI_GEN1_COMMAND_QUEUE << INTEL_WIFI_GEN1_TX_DOORBELL_QUEUE_SHIFT);
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_TX_DOORBELL,
						     doorbell);
	gen1->command_prepared = 0U;

	/* A failed write may have reached the device: only a reset tells. */
	if (result != INTEL_WIFI_TRANS_OK) {
		gen1->command_reset_required = 1U;
		return INTEL_WIFI_TRANS_AMBIGUOUS;
	}

	/* Succeeded: the device may read the command once. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Withdraws the prepared command whose doorbell was never rung.
 */
int
drv_intel_wifi_trans_gen1_command_abort_prepared(
	struct intel_wifi_trans_gen1 *gen1,
	const struct intel_wifi_ring_token *token)
{
	uint16_t index;
	int matches;

	/* Refuses missing arguments. */
	if (gen1 == NULL || token == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/* Requires a prepared command on a transport that has not failed. */
	if (!gen1->command_prepared || gen1->failed)
		return INTEL_WIFI_TRANS_ORDER;

	/* Refuses a token of another command. */
	index = gen1->command_prepared_index;
	matches = iwifi_gen1_command_matches(token, index);
	if (!matches)
		return INTEL_WIFI_TRANS_STALE;

	/* Clears the command, its TFD and the external buffer it held. */
	iwifi_gen1_command_scrub(gen1, index);

	/* Succeeded: the TFD is free again, the newest one. */
	gen1->command.write_ptr = index;
	gen1->command.used--;
	gen1->command_prepared = 0U;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Retires the oldest command, which token must name.
 */
int
drv_intel_wifi_trans_gen1_command_complete(
	struct intel_wifi_trans_gen1 *gen1,
	const struct intel_wifi_ring_token *token)
{
	uint16_t index;
	int matches;

	/* Refuses missing arguments. */
	if (gen1 == NULL || token == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/* Refuses a stopped or failed transport. */
	if (gen1->quiesced || gen1->failed || !gen1->command.active)
		return INTEL_WIFI_TRANS_ORDER;

	/* Refuses the prepared command: its doorbell has not rung. */
	matches = iwifi_gen1_command_matches(token, gen1->command_prepared_index);
	if (gen1->command_prepared && matches)
		return INTEL_WIFI_TRANS_ORDER;

	/* Refuses anything but the oldest outstanding command. */
	index = gen1->command.read_ptr;
	matches = iwifi_gen1_command_matches(token, index);
	if (gen1->command.used == 0U || !matches)
		return INTEL_WIFI_TRANS_STALE;

	/* Clears the command, its TFD and the external buffer it held. */
	iwifi_gen1_command_scrub(gen1, index);

	/* Succeeded: the TFD after it is the oldest now. */
	gen1->command.read_ptr = (uint16_t)((index + 1U) & IWIFI_GEN1_TFD_INDEX_MASK);
	gen1->command.used--;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Reports how many commands are outstanding, the prepared one included.
 */
size_t
drv_intel_wifi_trans_gen1_command_pending_count(
	const struct intel_wifi_trans_gen1 *gen1)
{
	/* A transport without a queue has none. */
	if (gen1 == NULL)
		return 0U;
	return gen1->command.used;
}

/*
 * Names the oldest outstanding command without retiring it.
 */
int
drv_intel_wifi_trans_gen1_command_oldest(
	const struct intel_wifi_trans_gen1 *gen1,
	struct intel_wifi_ring_token *token)
{
	/* Refuses missing arguments. */
	if (gen1 == NULL || token == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/* No command is outstanding. */
	if (gen1->command.used == 0U)
		return INTEL_WIFI_TRANS_STALE;

	/* Succeeded: the oldest command's token. */
	token->queue = (uint8_t)INTEL_WIFI_GEN1_COMMAND_QUEUE;
	token->index = (uint8_t)gen1->command.read_ptr;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Empties the command queue once a device reset made every earlier doorbell
 * unobservable.
 */
int
drv_intel_wifi_trans_gen1_command_after_device_reset(
	struct intel_wifi_trans_gen1 *gen1)
{
	int result;

	/* Refuses a missing transport. */
	if (gen1 == NULL)
		return INTEL_WIFI_TRANS_INVALID;

	/* Requires a stopped or failed transport. */
	if (!gen1->quiesced && !gen1->failed)
		return INTEL_WIFI_TRANS_ORDER;

	/* Clears the queue's memory and bookkeeping. */
	result = drv_intel_wifi_trans_gen1_command_init(gen1);
	if (result != INTEL_WIFI_TRANS_OK)
		return result;

	/* Succeeded: the queue stays stopped until the next start; the reset is noted. */
	gen1->command.active = 0U;
	gen1->quiesced = 1U;
	gen1->command_reset_completed = 1U;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Takes the note that a device reset emptied the command queue.
 */
int
drv_intel_wifi_trans_gen1_command_reset_take(
	struct intel_wifi_trans_gen1 *gen1)
{
	/* Requires an empty, clean queue whose reset completed. */
	if (gen1 == NULL ||
	    gen1->command.used != 0U ||
	    gen1->command_prepared ||
	    gen1->command_reset_required ||
	    !gen1->command_reset_completed) {
		return INTEL_WIFI_TRANS_FAILED;
	}

	/* Succeeded: the reset is forgotten. */
	gen1->command_reset_completed = 0U;
	return INTEL_WIFI_TRANS_OK;
}

/* Tells whether the command queue is set up and running. */
static int
iwifi_gen1_command_usable(
	const struct intel_wifi_trans_gen1 *gen1)
{
	/* An active queue on boot memory, neither stopped nor failed. */
	if (gen1->dma == NULL ||
	    !gen1->dma->prepared ||
	    !gen1->command.active ||
	    gen1->quiesced ||
	    gen1->failed) {
		return 0;
	}
	return 1;
}

/* The TFD of a command queue index. */
static uint8_t *
iwifi_gen1_command_tfd(
	struct intel_wifi_trans_gen1 *gen1,
	uint16_t index)
{
	uint8_t *ring;

	/* TFDs follow one another in the ring. */
	ring = gen1->dma->tfd[0].address;
	return ring + (size_t)index * INTEL_WIFI_GEN1_TFD_SIZE;
}

/* The slot of a command queue index. */
static uint8_t *
iwifi_gen1_command_slot(
	struct intel_wifi_trans_gen1 *gen1,
	uint16_t index)
{
	uint8_t *slots;

	/* Index i uses slot i & 31. */
	slots = gen1->dma->command_slots.address;
	return slots + (size_t)(index & (INTEL_WIFI_GEN1_COMMAND_SLOTS - 1U)) *
		       INTEL_WIFI_GEN1_COMMAND_SLOT_SIZE;
}

/*
 * Clears the slot and the TFD of a command, and the external buffer when the
 * command held it.
 */
static void
iwifi_gen1_command_scrub(
	struct intel_wifi_trans_gen1 *gen1,
	uint16_t index)
{
	/* Clears the slot and the TFD. */
	kern_memset(iwifi_gen1_command_slot(gen1, index), 0,
		    INTEL_WIFI_GEN1_COMMAND_SLOT_SIZE);
	kern_memset(iwifi_gen1_command_tfd(gen1, index), 0, INTEL_WIFI_GEN1_TFD_SIZE);

	/* Clears and frees the external buffer the command held. */
	if (gen1->command_external_active && gen1->command_external_index == index) {
		kern_memset(gen1->dma->command_external.address, 0,
			    INTEL_WIFI_GEN1_COMMAND_EXTERNAL_SIZE);
		gen1->command_external_active = 0U;
		gen1->command_external_index = 0U;
	}
}

/* Tells whether a token names the command queue's TFD at index. */
static int
iwifi_gen1_command_matches(
	const struct intel_wifi_ring_token *token,
	uint16_t index)
{
	/* The queue and the index must both be the command's. */
	if (token->queue != INTEL_WIFI_GEN1_COMMAND_QUEUE || token->index != index)
		return 0;
	return 1;
}

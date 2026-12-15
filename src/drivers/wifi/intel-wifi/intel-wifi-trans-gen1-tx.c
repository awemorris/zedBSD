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
 * the queue number through the transmit doorbell.  The
 * firmware answers a command with the same sequence (queue << 8 | index), and
 * the host retires the commands in order.
 *
 * The data queues 1, 4 and 5 work the same way, with 32 frame slots each (256
 * for queue 4, which may aggregate: its TFD index selects its slot), but
 * every frame also writes the scheduler's byte-count entry of its TFD, and
 * the firmware's transmit response retires frames by the sequence number of
 * the first TFD it has not finished: every TFD before it is reclaimed, and
 * its byte-count entry is set to one dword so the scheduler never counts the
 * frame again.  A queue starts at a sequence number; the firmware configures
 * the scheduler, the host only places its read and write index there.
 */

#include "intel-wifi-gen1-desc.h"
#include "intel-wifi-trans-gen1.h"
#include "intel-wifi-tx-ring.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The bytes of a command the device reads through the TFD's first buffer.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/internal.h
 * (IWL_FIRST_TB_SIZE).
 */
#define IWIFI_GEN1_FIRST_BUFFER_SIZE	20U

/* The command group whose commands carry the 4-byte header. */
#define IWIFI_GEN1_GROUP_NARROW		0U

/* The commands outstanding at most: one slot fewer than the 32. */
#define IWIFI_GEN1_COMMAND_OUTSTANDING	(INTEL_WIFI_GEN1_COMMAND_SLOTS - 1U)

/* The TFD indices of a ring wrap at 256. */
#define IWIFI_GEN1_TFD_INDEX_MASK	(INTEL_WIFI_GEN1_TFD_RING_SIZE - 1U)

/* The sequence numbers a queue starts at (12 bits). */
#define IWIFI_GEN1_SEQUENCE_MASK	0x0fffU

/*
 * The 8000 family's scheduler stalls on a write index move of a multiple of
 * this.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_trans_pcie_txq_enable: the 0x3f mask of the scheduler workaround).
 */
#define IWIFI_GEN1_SCHEDULER_STALL_MASK	0x3fU

/* The station the connection adds for its AP, which every frame goes to. */
#define IWIFI_GEN1_AP_STATION		0U

/*
 * The slots a queue that does not aggregate keeps free of data frames, for
 * the frames of the key handshake that share it.  A data frame is refused
 * once no more than this many slots are free, so the access point's key
 * exchange can always be answered while bulk data fills the queue: an eighth
 * of the queue's 32, as the Linux transport stops a queue's data.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_queue_init: high_mark is an eighth of the window, at least 2;
 * iwl_trans_pcie_tx: the queue stops below high_mark free entries).
 */
#define IWIFI_GEN1_HANDSHAKE_RESERVE	4U

static int iwifi_gen1_command_usable(const struct intel_wifi_trans_gen1 *gen1);
static int iwifi_gen1_data_queue(unsigned queue);
static int iwifi_gen1_path_validate(const struct intel_wifi_fw_api *api);
static int iwifi_gen1_path_allocate(void *state, struct drv_dma_device *dma_device, const struct intel_wifi_tx_ring_ops *ops, void *ops_argument);
static int iwifi_gen1_path_queue_add_build(const void *state, uint8_t station_id, uint8_t tid, struct intel_wifi_tx_queue_config *config);
static int iwifi_gen1_path_queue_add_complete(void *state, const struct intel_wifi_tx_queue_config *config, uint32_t hardware_generation, uint64_t connection_generation, const struct intel_wifi_protocol_message *message, const struct intel_wifi_protocol_pending_command *pending);
static int iwifi_gen1_path_submit(void *state, const struct intel_wifi_tx_request *request, uint64_t now, uint64_t timeout, struct intel_wifi_tx_ring_handle *handle);
static int iwifi_gen1_path_complete(void *state, const struct intel_wifi_protocol_message *message, struct intel_wifi_tx_ring_retired *retired);
static int iwifi_gen1_path_timeout_oldest(void *state, uint64_t now, struct intel_wifi_tx_ring_handle *handle);
static int iwifi_gen1_path_reset(void *state, int dma_quiesced);
static int iwifi_gen1_path_release(void *state, int dma_quiesced);
static int iwifi_gen1_path_enabled(const void *state);
static size_t iwifi_gen1_path_pending_count(const void *state);
static int iwifi_gen1_path_cookie_active(const struct intel_wifi_trans_gen1 *gen1, uint64_t cookie);
static void iwifi_gen1_path_handle(const struct intel_wifi_trans_gen1 *gen1, int data, uint16_t index, struct intel_wifi_tx_ring_handle *handle);
static int iwifi_gen1_path_codec_result(int result);
static int iwifi_gen1_path_number(struct intel_wifi_trans_gen1 *gen1, int data, uint8_t index, struct intel_wifi_tx_legacy_prepared *prepared);
static int iwifi_gen1_path_aggregate_response(const struct intel_wifi_trans_gen1 *gen1, const struct intel_wifi_protocol_message *message);
static int iwifi_gen1_path_complete_aggregate(struct intel_wifi_trans_gen1 *gen1, int data, const struct intel_wifi_tx_legacy_response *response, int decoded, struct intel_wifi_tx_ring_retired *retired);
static int iwifi_gen1_path_trans_result(int result);

/*
 * The data queues as the controller's data transmit path.
 *
 * The queues' memory comes with the boot memory of the running image, so the
 * path allocates nothing and frees nothing.  The path does not build the
 * older firmware's transmit and queue-setup commands, so it accepts no
 * firmware API and refuses every queue setup and frame; what it does is
 * empty the data queues when the device is reset and count what they hold.
 * The table lives as long as the kernel and is never modified.
 */
static const struct intel_wifi_tx_path_ops iwifi_gen1_path_operations = {
	iwifi_gen1_path_validate,
	iwifi_gen1_path_allocate,
	iwifi_gen1_path_queue_add_build,
	iwifi_gen1_path_queue_add_complete,
	iwifi_gen1_path_submit,
	iwifi_gen1_path_complete,
	iwifi_gen1_path_timeout_oldest,
	iwifi_gen1_path_reset,
	iwifi_gen1_path_release,
	iwifi_gen1_path_enabled,
	iwifi_gen1_path_pending_count
};
static uint16_t iwifi_gen1_slot_mask(const struct intel_wifi_gen1_txq *txq);
static uint16_t iwifi_gen1_sequence_distance(uint16_t position, uint16_t read);
static int iwifi_gen1_retire_oldest(struct intel_wifi_trans_gen1 *gen1, unsigned queue, int data, uint8_t acknowledged, struct intel_wifi_tx_ring_retired *retired);
static unsigned iwifi_gen1_data_index_base(const struct intel_wifi_trans_gen1 *gen1, int data);
static uint8_t *iwifi_gen1_data_tfd(struct intel_wifi_trans_gen1 *gen1, int data, uint16_t index);
static uint8_t *iwifi_gen1_data_slot(struct intel_wifi_trans_gen1 *gen1, int data, uint16_t index);
static void iwifi_gen1_data_retire(struct intel_wifi_trans_gen1 *gen1, unsigned queue, int data, uint16_t index);
static int iwifi_gen1_frame_valid(const struct intel_wifi_gen1_tx_frame *frame);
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
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_pcie_enqueue_hcmd: the first buffer of 20 bytes, the rest in the
 * second, the narrow header for group 0 and the wide one otherwise).
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/cmdhdr.h
 * (QUEUE_TO_SEQ and INDEX_TO_SEQ: the sequence).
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
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_pcie_txq_inc_wr_ptr: the doorbell value, write index | queue << 8).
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

/*
 * Empties every data queue of a new boot.
 */
int
drv_intel_wifi_trans_gen1_tx_init(
	struct intel_wifi_trans_gen1 *gen1)
{
	struct intel_wifi_gen1_dma *dma;
	size_t data;
	size_t offset;
	unsigned queue;
	int index;

	/* Refuses a transport without the memory of a boot. */
	if (gen1 == NULL || gen1->dma == NULL || !gen1->dma->prepared)
		return INTEL_WIFI_TRANS_INVALID;

	/* Refuses a running queue unless the transport stopped. */
	if (!gen1->quiesced && !gen1->failed) {
		for (data = 0U; data < INTEL_WIFI_GEN1_DATA_QUEUES; data++) {
			if (gen1->data[data].active)
				return INTEL_WIFI_TRANS_ORDER;
		}
	}

	/* Clears each queue's ring, slots and byte-count entries. */
	dma = gen1->dma;
	for (data = 0U; data < INTEL_WIFI_GEN1_DATA_QUEUES; data++) {
		kern_memset(dma->tfd[data + 1U].address, 0, dma->tfd[data + 1U].size);
		kern_memset(dma->data_slots[data].address, 0, dma->data_slots[data].size);
	}
	for (queue = 1U; queue < INTEL_WIFI_GEN1_BYTE_COUNT_QUEUES; queue++) {
		if (iwifi_gen1_data_queue(queue) < 0)
			continue;
		offset = (size_t)queue * INTEL_WIFI_GEN1_BYTE_COUNT_QUEUE_BYTES;
		kern_memset((uint8_t *)dma->byte_count.address + offset, 0,
			    INTEL_WIFI_GEN1_BYTE_COUNT_QUEUE_BYTES);
	}

	/* Succeeded: every queue idle at index 0. */
	kern_memset(gen1->data, 0, sizeof(gen1->data));

	/* Each data queue knows how many frame slots it has. */
	for (queue = 1U; queue < INTEL_WIFI_GEN1_BYTE_COUNT_QUEUES; queue++) {
		index = iwifi_gen1_data_queue(queue);
		if (index < 0)
			continue;
		gen1->data[index].slot_count =
			(uint16_t)drv_intel_wifi_gen1_dma_data_slot_count(queue);
	}
	kern_memset(gen1->data_slot, 0, sizeof(gen1->data_slot));
	kern_memset(gen1->data_reset_required, 0, sizeof(gen1->data_reset_required));
	gen1->tx_poisoned = 0U;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Starts a data queue at a sequence number.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_trans_pcie_txq_enable without a scheduler setup: the start index and
 * the 8000 family's scheduler workaround).
 */
int
drv_intel_wifi_trans_gen1_txq_enable(
	struct intel_wifi_trans_gen1 *gen1,
	unsigned queue,
	uint16_t ssn,
	uint16_t *start)
{
	struct intel_wifi_gen1_txq *txq;
	uint32_t doorbell;
	uint16_t first;
	int release_result;
	int data;
	int usable;
	int result;

	/* Refuses missing arguments, a queue that carries no data and a wide number. */
	data = iwifi_gen1_data_queue(queue);
	if (gen1 == NULL || start == NULL || data < 0 || ssn > IWIFI_GEN1_SEQUENCE_MASK)
		return INTEL_WIFI_TRANS_INVALID;

	/* Requires a running transport and an idle queue that owes no reset. */
	usable = iwifi_gen1_command_usable(gen1);
	txq = &gen1->data[data];
	if (!usable || txq->active || txq->used != 0U || gen1->data_reset_required[data])
		return INTEL_WIFI_TRANS_ORDER;

	/* The queue's frame slots are known only after tx_init. */
	if (txq->slot_count == 0U)
		return INTEL_WIFI_TRANS_ORDER;

	/*
	 * The 8000 family's scheduler stalls when its write index moves by a
	 * nonzero multiple of 64: the queue starts one later instead.
	 */
	first = ssn;
	if (gen1->device->rx_format == INTEL_WIFI_RX_SINGLE_QUEUE &&
	    ((uint16_t)(ssn - txq->write_ptr) & IWIFI_GEN1_SCHEDULER_STALL_MASK) == 0U &&
	    ssn != txq->write_ptr) {
		first = (uint16_t)((ssn + 1U) & IWIFI_GEN1_SEQUENCE_MASK);
	}

	/* Holds the device awake for the doorbell. */
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return drv_intel_wifi_trans_gen1_from_mmio(result);

	/* Places the read and write index at the first TFD. */
	doorbell = (uint32_t)(first & IWIFI_GEN1_TFD_INDEX_MASK) |
		   ((uint32_t)queue << INTEL_WIFI_GEN1_TX_DOORBELL_QUEUE_SHIFT);
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_TX_DOORBELL,
						     doorbell);
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);

	/* A failed write may have reached the device: only a reset tells. */
	if (result != INTEL_WIFI_TRANS_OK) {
		gen1->data_reset_required[data] = 1U;
		return INTEL_WIFI_TRANS_AMBIGUOUS;
	}

	/*
	 * The queue runs from the first TFD, and its 12-bit sequence numbers
	 * start at the number the TFD index came from.
	 *
	 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
	 * (iwl_trans_pcie_txq_enable: the start index is ssn & 0xff), IEEE Std
	 * 802.11-2020 (sequence number of 12 bits; section number unverified).
	 */
	txq->read_ptr = (uint16_t)(first & IWIFI_GEN1_TFD_INDEX_MASK);
	txq->write_ptr = txq->read_ptr;
	txq->read_sequence = first;
	txq->next_sequence = first;
	txq->aggregate = 0U;
	txq->active = 1U;
	*start = first;

	/* Reports a failed release; the queue runs all the same. */
	release_result = drv_intel_wifi_trans_gen1_from_mmio(release_result);
	if (release_result != INTEL_WIFI_TRANS_OK)
		return release_result;

	/* Succeeded. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Stops a data queue and drops the frames still outstanding.
 */
int
drv_intel_wifi_trans_gen1_txq_disable(
	struct intel_wifi_trans_gen1 *gen1,
	unsigned queue,
	uint64_t *cookies,
	size_t capacity,
	size_t *count)
{
	struct intel_wifi_gen1_txq *txq;
	size_t dropped;
	int data;

	/* Refuses missing arguments and a queue that carries no data. */
	data = iwifi_gen1_data_queue(queue);
	if (gen1 == NULL || count == NULL || data < 0 ||
	    (cookies == NULL && capacity != 0U)) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Requires the memory of a boot and a running queue. */
	txq = &gen1->data[data];
	if (gen1->dma == NULL || !gen1->dma->prepared || !txq->active)
		return INTEL_WIFI_TRANS_ORDER;

	/* Refuses too little room for the cookies. */
	if (capacity < txq->used)
		return INTEL_WIFI_TRANS_INVALID;

	/* Drops every outstanding frame, oldest first. */
	dropped = 0U;
	while (txq->used != 0U) {
		cookies[dropped++] = gen1->data_slot[data][txq->read_ptr &
			iwifi_gen1_slot_mask(txq)].cookie;
		iwifi_gen1_data_retire(gen1, queue, data, txq->read_ptr);
		txq->read_ptr = (uint16_t)((txq->read_ptr + 1U) & IWIFI_GEN1_TFD_INDEX_MASK);
		txq->read_sequence = (uint16_t)((txq->read_sequence + 1U) & IWIFI_GEN1_SEQUENCE_MASK);
		txq->used--;
	}

	/*
	 * Succeeded: the queue keeps its write index for the next start, which
	 * begins again without aggregation.
	 */
	txq->active = 0U;
	txq->aggregate = 0U;
	*count = dropped;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Fills the next TFD of a data queue with a frame and rings the doorbell.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_trans_pcie_tx: the first buffer of 20 bytes, the rest of the command
 * in the second and the body in the third, the byte-count entry, then the
 * doorbell).
 */
int
drv_intel_wifi_trans_gen1_tx_submit(
	struct intel_wifi_trans_gen1 *gen1,
	unsigned queue,
	const struct intel_wifi_gen1_tx_frame *frame,
	uint8_t *index)
{
	struct intel_wifi_tfd_buffer buffer[3];
	struct intel_wifi_gen1_txq *txq;
	struct intel_wifi_gen1_tx_slot *slot;
	uint8_t *bytes;
	uint64_t address;
	uint32_t doorbell;
	size_t buffer_count;
	uint16_t depth;
	uint16_t write;
	int data;
	int usable;
	int valid;
	int result;

	/* Refuses missing arguments, a queue that carries no data and a bad frame. */
	data = iwifi_gen1_data_queue(queue);
	if (gen1 == NULL || frame == NULL || index == NULL || data < 0)
		return INTEL_WIFI_TRANS_INVALID;
	valid = iwifi_gen1_frame_valid(frame);
	if (!valid)
		return INTEL_WIFI_TRANS_INVALID;

	/* Requires a running transport and a running queue that owes no reset. */
	usable = iwifi_gen1_command_usable(gen1);
	txq = &gen1->data[data];
	if (!usable || !txq->active || gen1->data_reset_required[data])
		return INTEL_WIFI_TRANS_ORDER;

	/*
	 * Refuses a full queue: a queue that aggregates holds one frame fewer
	 * than its slots, any other queue one fewer than the base slot count.
	 */
	if (txq->aggregate)
		depth = txq->slot_count;
	else
		depth = INTEL_WIFI_GEN1_DATA_SLOTS;
	if (txq->used >= depth - 1U)
		return INTEL_WIFI_TRANS_FULL;

	/* Copies the command and the body into the slot of the TFD. */
	write = txq->write_ptr;
	bytes = iwifi_gen1_data_slot(gen1, data, write);
	address = gen1->dma->data_slots[data].device_address +
		  (uint64_t)(write & iwifi_gen1_slot_mask(txq)) *
		  INTEL_WIFI_GEN1_DATA_SLOT_SIZE;
	kern_memset(bytes, 0, INTEL_WIFI_GEN1_DATA_COMMAND_MAX);
	kern_memcpy(bytes, frame->command, frame->command_length);
	if (frame->body_length != 0U) {
		kern_memcpy(bytes + INTEL_WIFI_GEN1_DATA_COMMAND_MAX, frame->body,
			    frame->body_length);
	}

	/* The first 20 command bytes, the rest of the command, then the body. */
	buffer[0].address = address;
	buffer[0].length = IWIFI_GEN1_FIRST_BUFFER_SIZE;
	buffer[1].address = address + IWIFI_GEN1_FIRST_BUFFER_SIZE;
	buffer[1].length = (uint16_t)(frame->command_length - IWIFI_GEN1_FIRST_BUFFER_SIZE);
	buffer_count = 2U;
	if (frame->body_length != 0U) {
		buffer[2].address = address + INTEL_WIFI_GEN1_DATA_COMMAND_MAX;
		buffer[2].length = (uint16_t)frame->body_length;
		buffer_count = 3U;
	}

	/* Encodes the TFD and the byte-count entry; a failure clears both. */
	result = drv_intel_wifi_gen1_tfd_encode(iwifi_gen1_data_tfd(gen1, data, write),
						buffer, buffer_count);
	if (result == INTEL_WIFI_SUCCESS) {
		result = drv_intel_wifi_gen1_byte_count_write(gen1->dma->byte_count.address,
							      gen1->dma->byte_count.size,
							      queue, write,
							      frame->frame_length,
							      frame->station, frame->ccmp);
	}
	if (result != INTEL_WIFI_SUCCESS) {
		iwifi_gen1_data_retire(gen1, queue, data, write);
		return INTEL_WIFI_TRANS_INVALID;
	}

	/*
	 * Counts the frame as outstanding; the next frame's 12-bit sequence
	 * number follows, so its low eight bits stay the write index.
	 */
	slot = &gen1->data_slot[data][write & iwifi_gen1_slot_mask(txq)];
	slot->cookie = frame->cookie;
	slot->station = frame->station;
	slot->active = 1U;
	txq->write_ptr = (uint16_t)((write + 1U) & IWIFI_GEN1_TFD_INDEX_MASK);
	txq->next_sequence = (uint16_t)((txq->next_sequence + 1U) & IWIFI_GEN1_SEQUENCE_MASK);
	txq->used++;
	*index = (uint8_t)write;

	/* Tells the scheduler the write index after the frame. */
	doorbell = (uint32_t)txq->write_ptr |
		   ((uint32_t)queue << INTEL_WIFI_GEN1_TX_DOORBELL_QUEUE_SHIFT);
	result = drv_intel_wifi_trans_gen1_csr_write(gen1, INTEL_WIFI_GEN1_TX_DOORBELL,
						     doorbell);

	/* A failed write may have reached the device: only a reset tells. */
	if (result != INTEL_WIFI_TRANS_OK) {
		gen1->data_reset_required[data] = 1U;
		return INTEL_WIFI_TRANS_AMBIGUOUS;
	}

	/* Succeeded: the device may read the frame. */
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Retires the frames of a data queue before the TFD a sequence number names.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_pcie_reclaim and iwl_txq_gen1_inval_byte_cnt_tbl: the range
 * reclaimed and the entry of a retired frame).
 */
int
drv_intel_wifi_trans_gen1_tx_reclaim(
	struct intel_wifi_trans_gen1 *gen1,
	unsigned queue,
	uint16_t ssn,
	uint64_t *cookies,
	size_t capacity,
	size_t *count)
{
	struct intel_wifi_gen1_txq *txq;
	uint16_t stop;
	uint16_t frames;
	size_t retired;
	int data;

	/* Refuses missing arguments and a queue that carries no data. */
	data = iwifi_gen1_data_queue(queue);
	if (gen1 == NULL || count == NULL || data < 0 ||
	    (cookies == NULL && capacity != 0U)) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Requires the memory of a boot and a running queue. */
	txq = &gen1->data[data];
	if (gen1->dma == NULL || !gen1->dma->prepared || !txq->active)
		return INTEL_WIFI_TRANS_ORDER;

	/* Nothing to retire when the oldest frame is the one named. */
	stop = (uint16_t)(ssn & IWIFI_GEN1_TFD_INDEX_MASK);
	frames = (uint16_t)((stop - txq->read_ptr) & IWIFI_GEN1_TFD_INDEX_MASK);
	if (frames == 0U) {
		*count = 0U;
		return INTEL_WIFI_TRANS_OK;
	}

	/* Refuses a TFD beyond the outstanding frames. */
	if (frames > txq->used)
		return INTEL_WIFI_TRANS_STALE;

	/* Refuses too little room for the cookies. */
	if (capacity < frames)
		return INTEL_WIFI_TRANS_INVALID;

	/* Retires the frames, oldest first. */
	retired = 0U;
	while (txq->read_ptr != stop) {
		cookies[retired++] = gen1->data_slot[data][txq->read_ptr &
			iwifi_gen1_slot_mask(txq)].cookie;
		iwifi_gen1_data_retire(gen1, queue, data, txq->read_ptr);
		txq->read_ptr = (uint16_t)((txq->read_ptr + 1U) & IWIFI_GEN1_TFD_INDEX_MASK);
		txq->read_sequence = (uint16_t)((txq->read_sequence + 1U) & IWIFI_GEN1_SEQUENCE_MASK);
		txq->used--;
	}

	/* Succeeded. */
	*count = retired;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Reports how many frames a data queue holds.
 */
size_t
drv_intel_wifi_trans_gen1_tx_pending_count(
	const struct intel_wifi_trans_gen1 *gen1,
	unsigned queue)
{
	int data;

	/* A missing transport or a queue that carries no data has none. */
	data = iwifi_gen1_data_queue(queue);
	if (gen1 == NULL || data < 0)
		return 0U;
	return gen1->data[data].used;
}

/*
 * Turns aggregation of a running, empty data queue on or off (see the
 * header for the contract).
 */
int
drv_intel_wifi_trans_gen1_txq_aggregate(
	struct intel_wifi_trans_gen1 *gen1,
	unsigned queue,
	uint8_t aggregate,
	uint16_t *next_sequence)
{
	struct intel_wifi_gen1_txq *txq;
	int data;

	/* Refuses a missing transport, a queue that cannot aggregate and a wide flag. */
	data = iwifi_gen1_data_queue(queue);
	if (gen1 == NULL || data < 0 || queue != INTEL_WIFI_GEN1_AGGREGATE_QUEUE ||
	    aggregate > 1U) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* The switch happens while the queue runs and holds no frame. */
	txq = &gen1->data[data];
	if (!txq->active || txq->used != 0U)
		return INTEL_WIFI_TRANS_ORDER;

	/* Succeeded: the scheduler's setup starts from the next sequence number. */
	txq->aggregate = aggregate;
	if (next_sequence != NULL)
		*next_sequence = txq->next_sequence;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Retires the oldest frame of a data queue that a firmware position has
 * passed (see the header for the contract).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_pcie_reclaim: a position outside the frames in flight retires
 * nothing) and drivers/net/wireless/intel/iwlwifi/mvm/tx.c
 * (iwl_mvm_tx_reclaim: the frames before the scheduler's position are
 * reported as acknowledged).  Values referenced: IEEE Std 802.11-2020
 * (sequence numbers of 12 bits, compared modulo 4096; section number
 * unverified).
 */
int
drv_intel_wifi_trans_gen1_path_retire_before(
	struct intel_wifi_trans_gen1 *gen1,
	unsigned queue,
	uint16_t sequence,
	struct intel_wifi_tx_ring_retired *retired)
{
	struct intel_wifi_gen1_txq *txq;
	uint16_t distance;
	int data;
	int result;

	/* Refuses missing arguments, a queue that carries no data and a wide number. */
	data = iwifi_gen1_data_queue(queue);
	if (gen1 == NULL || retired == NULL || data < 0 ||
	    sequence > IWIFI_GEN1_SEQUENCE_MASK) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Requires a bound connection and a running queue. */
	txq = &gen1->data[data];
	if (gen1->tx_hardware_generation == 0U || !txq->active)
		return INTEL_WIFI_TX_RING_NOT_READY;

	/* Refuses a path that lost track of a frame. */
	if (gen1->tx_poisoned)
		return INTEL_WIFI_TX_RING_POISONED;

	/* Measures how far past the oldest frame the position lies. */
	distance = iwifi_gen1_sequence_distance(sequence, txq->read_sequence);

	/* The oldest frame is the position itself: nothing to retire yet. */
	if (distance == 0U)
		return INTEL_WIFI_TX_RING_PENDING;

	/* A position beyond the frames in flight is no position of this queue. */
	if (distance > txq->used)
		return INTEL_WIFI_TX_RING_STALE;

	/* Retires the oldest frame as acknowledged. */
	result = iwifi_gen1_retire_oldest(gen1, queue, data, 1U, retired);
	return result;
}

/*
 * Tells the next TFD index of a running data queue and its slot's address.
 */
int
drv_intel_wifi_trans_gen1_tx_next(
	const struct intel_wifi_trans_gen1 *gen1,
	unsigned queue,
	uint8_t *index,
	uint64_t *address)
{
	const struct intel_wifi_gen1_txq *txq;
	int data;

	/* Refuses missing arguments and a queue that carries no data. */
	data = iwifi_gen1_data_queue(queue);
	if (gen1 == NULL || index == NULL || address == NULL || data < 0)
		return INTEL_WIFI_TRANS_INVALID;

	/* Requires the memory of a boot and a running queue. */
	txq = &gen1->data[data];
	if (gen1->dma == NULL || !gen1->dma->prepared || !txq->active)
		return INTEL_WIFI_TRANS_ORDER;

	/* The write index and the slot it uses. */
	*index = (uint8_t)txq->write_ptr;
	*address = gen1->dma->data_slots[data].device_address +
		   (uint64_t)(txq->write_ptr & iwifi_gen1_slot_mask(txq)) *
		   INTEL_WIFI_GEN1_DATA_SLOT_SIZE;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Names the firmware epoch and connection whose frames the data transmit path
 * takes, or clears them.
 */
int
drv_intel_wifi_trans_gen1_tx_bind(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t hardware_generation,
	uint64_t connection_generation)
{
	/* Refuses a missing transport and one name set without the other. */
	if (gen1 == NULL ||
	    (hardware_generation == 0U) != (connection_generation == 0U)) {
		return INTEL_WIFI_TRANS_INVALID;
	}

	/* Succeeded. */
	gen1->tx_hardware_generation = hardware_generation;
	gen1->tx_connection_generation = connection_generation;
	return INTEL_WIFI_TRANS_OK;
}

/*
 * Gives the data queues as the controller's data transmit path.
 */
const struct intel_wifi_tx_path_ops *
drv_intel_wifi_trans_gen1_tx_path_ops(
	void)
{
	return &iwifi_gen1_path_operations;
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

/* Gives the data[] index of a data queue, or -1. */
static int
iwifi_gen1_data_queue(
	unsigned queue)
{
	int index;

	/* The data queues follow the command queue in the boot memory. */
	if (queue == INTEL_WIFI_GEN1_COMMAND_QUEUE)
		return -1;
	index = drv_intel_wifi_gen1_dma_queue_index(queue);
	if (index < 1)
		return -1;
	return index - 1;
}

/* The mask that maps a TFD index to the frame slot of a data queue. */
static uint16_t
iwifi_gen1_slot_mask(
	const struct intel_wifi_gen1_txq *txq)
{
	/* The slot count is a power of two, so the slot is the low bits. */
	return (uint16_t)(txq->slot_count - 1U);
}

/*
 * Tells how many sequence numbers lie from the oldest frame's to a position,
 * modulo 4096.
 */
static uint16_t
iwifi_gen1_sequence_distance(
	uint16_t position,
	uint16_t read)
{
	/* The numbers are 12 bits, so the difference wraps at 4096. */
	return (uint16_t)((position - read) & IWIFI_GEN1_SEQUENCE_MASK);
}

/*
 * Retires the oldest frame of a data queue and describes it, with the given
 * acknowledgement, as a handle.
 *
 * Nothing changes when the oldest slot holds no frame.
 */
static int
iwifi_gen1_retire_oldest(
	struct intel_wifi_trans_gen1 *gen1,
	unsigned queue,
	int data,
	uint8_t acknowledged,
	struct intel_wifi_tx_ring_retired *retired)
{
	struct intel_wifi_gen1_txq *txq;
	struct intel_wifi_gen1_tx_slot *slot;

	/* The oldest frame's slot must hold a frame. */
	txq = &gen1->data[data];
	slot = &gen1->data_slot[data][txq->read_ptr & iwifi_gen1_slot_mask(txq)];
	if (!slot->active)
		return INTEL_WIFI_TX_RING_MALFORMED;

	/* Takes the outcome before the slot is cleared. */
	kern_memset(retired, 0, sizeof(*retired));
	iwifi_gen1_path_handle(gen1, data, txq->read_ptr, &retired->handle);
	retired->acknowledged = acknowledged;

	/* Clears the frame and moves the oldest position one on. */
	iwifi_gen1_data_retire(gen1, queue, data, txq->read_ptr);
	txq->read_ptr = (uint16_t)((txq->read_ptr + 1U) & IWIFI_GEN1_TFD_INDEX_MASK);
	txq->read_sequence = (uint16_t)((txq->read_sequence + 1U) & IWIFI_GEN1_SEQUENCE_MASK);
	txq->used--;
	return INTEL_WIFI_TX_RING_OK;
}

/*
 * The number a handle's index starts at for a data queue: the slots of the
 * queues before it in the data table.
 */
static unsigned
iwifi_gen1_data_index_base(
	const struct intel_wifi_trans_gen1 *gen1,
	int data)
{
	unsigned base;
	int before;

	/* Adds up the slots of each earlier queue. */
	base = 0U;
	for (before = 0; before < data; before++)
		base += gen1->data[before].slot_count;
	return base;
}

/* The TFD of a data queue index. */
static uint8_t *
iwifi_gen1_data_tfd(
	struct intel_wifi_trans_gen1 *gen1,
	int data,
	uint16_t index)
{
	uint8_t *ring;

	/* The ring after the command queue's. */
	ring = gen1->dma->tfd[data + 1].address;
	return ring + (size_t)index * INTEL_WIFI_GEN1_TFD_SIZE;
}

/* The frame slot of a data queue index. */
static uint8_t *
iwifi_gen1_data_slot(
	struct intel_wifi_trans_gen1 *gen1,
	int data,
	uint16_t index)
{
	uint8_t *slots;

	/* Index i uses slot i & (slot count - 1). */
	slots = gen1->dma->data_slots[data].address;
	return slots + (size_t)(index & iwifi_gen1_slot_mask(&gen1->data[data])) *
		       INTEL_WIFI_GEN1_DATA_SLOT_SIZE;
}

/*
 * Clears the TFD and the slot of a data frame, and sets its byte-count entry
 * to one dword of the frame's station.
 */
static void
iwifi_gen1_data_retire(
	struct intel_wifi_trans_gen1 *gen1,
	unsigned queue,
	int data,
	uint16_t index)
{
	struct intel_wifi_gen1_tx_slot *slot;

	/* The entry first, so the scheduler never counts the frame again. */
	slot = &gen1->data_slot[data][index & iwifi_gen1_slot_mask(&gen1->data[data])];
	(void)drv_intel_wifi_gen1_byte_count_invalidate(gen1->dma->byte_count.address,
							gen1->dma->byte_count.size,
							queue, index, slot->station);

	/* Clears the TFD, the slot's memory and its bookkeeping. */
	kern_memset(iwifi_gen1_data_tfd(gen1, data, index), 0, INTEL_WIFI_GEN1_TFD_SIZE);
	kern_memset(iwifi_gen1_data_slot(gen1, data, index), 0,
		    INTEL_WIFI_GEN1_DATA_SLOT_SIZE);
	kern_memset(slot, 0, sizeof(*slot));
}

/* Tells whether a frame fits the buffers of a slot. */
static int
iwifi_gen1_frame_valid(
	const struct intel_wifi_gen1_tx_frame *frame)
{
	/* The command spans two buffers and fits its part of the slot. */
	if (frame->command == NULL ||
	    frame->command_length <= IWIFI_GEN1_FIRST_BUFFER_SIZE ||
	    frame->command_length > INTEL_WIFI_GEN1_DATA_COMMAND_MAX) {
		return 0;
	}

	/* The body fits the rest of the slot. */
	if ((frame->body == NULL && frame->body_length != 0U) ||
	    frame->body_length > INTEL_WIFI_GEN1_DATA_BODY_MAX) {
		return 0;
	}

	/* The byte-count entry names a frame and a station of 4 bits. */
	if (frame->frame_length == 0U || frame->station > 0xfU)
		return 0;
	return 1;
}

/* Accepts a firmware API that speaks the first-generation transmit command. */
static int
iwifi_gen1_path_validate(
	const struct intel_wifi_fw_api *api)
{
	int result;

	/* Refuses a missing API. */
	if (api == NULL)
		return INTEL_WIFI_TX_RING_INVALID;

	/* Requires the command and response layouts built here. */
	result = drv_intel_wifi_tx_legacy_validate(api);
	if (result != INTEL_WIFI_TX_OK)
		return INTEL_WIFI_TX_RING_UNSUPPORTED;
	return INTEL_WIFI_TX_RING_OK;
}

/* Checks that the boot memory the data queues live in is there. */
static int
iwifi_gen1_path_allocate(
	void *state,
	struct drv_dma_device *dma_device,
	const struct intel_wifi_tx_ring_ops *ops,
	void *ops_argument)
{
	struct intel_wifi_trans_gen1 *gen1;

	(void)ops;
	(void)ops_argument;

	/* Refuses missing objects. */
	gen1 = state;
	if (gen1 == NULL || dma_device == NULL)
		return INTEL_WIFI_TX_RING_INVALID;

	/* The queues need the memory of a running boot on the same device. */
	if (gen1->dma == NULL || !gen1->dma->prepared)
		return INTEL_WIFI_TX_RING_NOT_READY;
	if (gen1->dma->device != dma_device)
		return INTEL_WIFI_TX_RING_INVALID;

	/* Succeeded: the queues use the boot memory. */
	return INTEL_WIFI_TX_RING_OK;
}

/*
 * Refuses a queue setup: the connection's steps start the first-generation
 * queues themselves.
 */
static int
iwifi_gen1_path_queue_add_build(
	const void *state,
	uint8_t station_id,
	uint8_t tid,
	struct intel_wifi_tx_queue_config *config)
{
	(void)station_id;
	(void)tid;

	/* Refuses missing objects. */
	if (state == NULL || config == NULL)
		return INTEL_WIFI_TX_RING_INVALID;
	return INTEL_WIFI_TX_RING_UNSUPPORTED;
}

/* Refuses the answer to a queue setup this path never sends. */
static int
iwifi_gen1_path_queue_add_complete(
	void *state,
	const struct intel_wifi_tx_queue_config *config,
	uint32_t hardware_generation,
	uint64_t connection_generation,
	const struct intel_wifi_protocol_message *message,
	const struct intel_wifi_protocol_pending_command *pending)
{
	(void)hardware_generation;
	(void)connection_generation;
	(void)message;
	(void)pending;

	/* Refuses missing objects. */
	if (state == NULL || config == NULL)
		return INTEL_WIFI_TX_RING_INVALID;
	return INTEL_WIFI_TX_RING_UNSUPPORTED;
}

/*
 * Builds the transmit command of a frame and queues it on its data queue.
 */
static int
iwifi_gen1_path_submit(
	void *state,
	const struct intel_wifi_tx_request *request,
	uint64_t now,
	uint64_t timeout,
	struct intel_wifi_tx_ring_handle *handle)
{
	struct intel_wifi_tx_legacy_prepared prepared;
	struct intel_wifi_gen1_tx_frame frame;
	struct intel_wifi_gen1_tx_slot *slot;
	struct intel_wifi_trans_gen1 *gen1;
	uint64_t address;
	uint8_t index;
	uint8_t written;
	int numbered;
	int data;
	int result;

	/* Refuses missing objects and a timeout that is zero or overflows. */
	gen1 = state;
	if (gen1 == NULL || request == NULL || handle == NULL || timeout == 0U ||
	    now > UINT64_MAX - timeout) {
		return INTEL_WIFI_TX_RING_INVALID;
	}

	/* Refuses a path that lost track of a frame. */
	if (gen1->tx_poisoned)
		return INTEL_WIFI_TX_RING_POISONED;

	/* Requires a bound connection, and refuses a frame of another. */
	if (gen1->tx_hardware_generation == 0U)
		return INTEL_WIFI_TX_RING_NOT_READY;
	if (request->connection_generation != gen1->tx_connection_generation)
		return INTEL_WIFI_TX_RING_STALE;

	/* Refuses a cookie already in flight. */
	if (iwifi_gen1_path_cookie_active(gen1, request->cookie))
		return INTEL_WIFI_TX_RING_DUPLICATE;

	/* Builds the transmit command for the AP's station. */
	result = drv_intel_wifi_tx_legacy_prepare(request,
						  IWIFI_GEN1_AP_STATION,
						  &prepared);
	if (result != INTEL_WIFI_TX_OK)
		return iwifi_gen1_path_codec_result(result);

	/*
	 * Refuses a data frame on a queue that does not aggregate once only
	 * the slots kept for the key handshake are free; the caller sees a
	 * full queue.
	 */
	data = iwifi_gen1_data_queue(prepared.queue);
	if (data >= 0 &&
	    request->frame_class == INTEL_WIFI_TX_FRAME_DATA &&
	    !gen1->data[data].aggregate &&
	    gen1->data[data].used + IWIFI_GEN1_HANDSHAKE_RESERVE >=
		    INTEL_WIFI_GEN1_DATA_SLOTS - 1U) {
		kern_memset(&prepared, 0, sizeof(prepared));
		return INTEL_WIFI_TX_RING_FULL;
	}

	/*
	 * Refuses a frame whose sender sends it again on a queue that
	 * aggregates, once INTEL_WIFI_TX_RING_YIELD_RESERVE slots short of the
	 * full queue, as the AX210-generation ring does: the last slots stay for
	 * the senders that do not send again.  A queue that does not aggregate
	 * holds 31 frames and keeps its handshake slots already; a reserve of
	 * that size would halve it, so it keeps the one rule above.
	 */
	if (data >= 0 &&
	    request->yield != 0U &&
	    gen1->data[data].aggregate &&
	    (size_t)gen1->data[data].used + INTEL_WIFI_TX_RING_YIELD_RESERVE >=
		    (size_t)gen1->data[data].slot_count - 1U) {
		kern_memset(&prepared, 0, sizeof(prepared));
		return INTEL_WIFI_TX_RING_FULL;
	}

	/* Takes the queue's next TFD and points the command at its slot. */
	result = drv_intel_wifi_trans_gen1_tx_next(gen1, prepared.queue, &index,
						   &address);
	if (result == INTEL_WIFI_TRANS_OK) {
		result = drv_intel_wifi_tx_legacy_place(
			&prepared, prepared.queue, index,
			address + drv_intel_wifi_tx_legacy_scratch_offset());
		if (result != INTEL_WIFI_TX_OK)
			result = INTEL_WIFI_TRANS_INVALID;
		else
			result = INTEL_WIFI_TRANS_OK;
	}

	/* An aggregating queue numbers its QoS data itself and refuses other frames. */
	if (result == INTEL_WIFI_TRANS_OK && gen1->data[data].aggregate) {
		numbered = iwifi_gen1_path_number(gen1, data, index, &prepared);
		if (numbered != INTEL_WIFI_TX_RING_OK) {
			kern_memset(&prepared, 0, sizeof(prepared));
			return numbered;
		}
	}

	/* Queues the command and the rest of the frame. */
	if (result == INTEL_WIFI_TRANS_OK) {
		kern_memset(&frame, 0, sizeof(frame));
		frame.command = prepared.command;
		frame.command_length = prepared.command_length;
		frame.body = request->frame + prepared.payload_offset;
		frame.body_length = prepared.payload_length;
		frame.frame_length = prepared.frame_length;
		frame.cookie = request->cookie;
		frame.station = IWIFI_GEN1_AP_STATION;
		frame.ccmp = prepared.ccmp;
		result = drv_intel_wifi_trans_gen1_tx_submit(gen1, prepared.queue,
							     &frame, &written);
	}
	kern_memset(&prepared, 0, sizeof(prepared));

	/* A failed doorbell leaves the frame's fate unknown. */
	if (result == INTEL_WIFI_TRANS_AMBIGUOUS)
		gen1->tx_poisoned = 1U;
	if (result != INTEL_WIFI_TRANS_OK && result != INTEL_WIFI_TRANS_AMBIGUOUS)
		return iwifi_gen1_path_trans_result(result);

	/* Records the frame in its slot and reports its handle. */
	slot = &gen1->data_slot[data][index & iwifi_gen1_slot_mask(&gen1->data[data])];
	slot->connection_generation = request->connection_generation;
	slot->key_generation = request->key_generation;
	slot->packet_number = request->packet_number;
	slot->deadline = now + timeout;
	slot->frame_length = (uint16_t)request->length;
	iwifi_gen1_path_handle(gen1, data, index, handle);
	if (result == INTEL_WIFI_TRANS_AMBIGUOUS)
		return INTEL_WIFI_TX_RING_KICK_FAILED;
	return INTEL_WIFI_TX_RING_OK;
}

/*
 * Retires the frame a transmit response names, which must be the oldest of
 * its queue, and reports its outcome.
 */
static int
iwifi_gen1_path_complete(
	void *state,
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_tx_ring_retired *retired)
{
	struct intel_wifi_tx_legacy_response response;
	struct intel_wifi_trans_gen1 *gen1;
	struct intel_wifi_gen1_txq *txq;
	struct intel_wifi_tx_ring_retired outcome;
	uint64_t cookie;
	size_t count;
	int aggregated;
	int decoded;
	int data;
	int result;

	/* Refuses missing objects. */
	gen1 = state;
	if (gen1 == NULL || message == NULL || retired == NULL)
		return INTEL_WIFI_TX_RING_INVALID;

	/* Ignores a response before a bound connection or of an older epoch. */
	if (gen1->tx_hardware_generation == 0U)
		return INTEL_WIFI_TX_RING_NOT_READY;
	if (message->generation != gen1->tx_hardware_generation)
		return INTEL_WIFI_TX_RING_STALE;

	/* Refuses a path that lost track of a frame. */
	if (gen1->tx_poisoned)
		return INTEL_WIFI_TX_RING_POISONED;

	/* A response for several frames retires nothing here. */
	aggregated = iwifi_gen1_path_aggregate_response(gen1, message);
	if (aggregated)
		return INTEL_WIFI_TX_RING_PENDING;

	/* Decodes the response; a failed frame is retired all the same. */
	decoded = drv_intel_wifi_tx_legacy_response_decode(message, &response);
	if (decoded != INTEL_WIFI_TX_OK && decoded != INTEL_WIFI_TX_FAILED)
		return iwifi_gen1_path_codec_result(decoded);

	/* Refuses a queue that carries no data, or one not running. */
	data = iwifi_gen1_data_queue(response.queue);
	if (data < 0)
		return INTEL_WIFI_TX_RING_MALFORMED;
	txq = &gen1->data[data];
	if (!txq->active)
		return INTEL_WIFI_TX_RING_STALE;

	/* An aggregating queue compares positions in the sequence window. */
	if (txq->aggregate) {
		result = iwifi_gen1_path_complete_aggregate(gen1, data, &response,
							    decoded, retired);
		return result;
	}

	/* With nothing in flight, or another oldest frame, it is stale. */
	if (txq->used == 0U || response.index != (uint8_t)txq->read_ptr) {
		if (txq->used != 0U &&
		    (uint8_t)(response.index - (uint8_t)txq->read_ptr) < txq->used)
			return INTEL_WIFI_TX_RING_OUT_OF_ORDER;
		return INTEL_WIFI_TX_RING_STALE;
	}

	/* The scheduler must have moved past exactly this frame. */
	if ((uint8_t)response.scheduler_sequence != (uint8_t)(response.index + 1U))
		return INTEL_WIFI_TX_RING_MALFORMED;

	/* Takes the outcome before the slot is cleared. */
	kern_memset(&outcome, 0, sizeof(outcome));
	iwifi_gen1_path_handle(gen1, data, response.index, &outcome.handle);
	outcome.sequence_control = response.sequence_control;
	outcome.byte_count = response.byte_count;
	outcome.acknowledged = response.acknowledged;
	outcome.rts_retries = response.rts_retries;
	outcome.frame_retries = response.frame_retries;

	/* Retires the frame. */
	result = drv_intel_wifi_trans_gen1_tx_reclaim(gen1, response.queue,
						      response.scheduler_sequence,
						      &cookie, 1U, &count);
	if (result != INTEL_WIFI_TRANS_OK || count != 1U)
		return INTEL_WIFI_TX_RING_MALFORMED;

	/* Succeeded: reports the frame and whether it was delivered. */
	*retired = outcome;
	if (decoded == INTEL_WIFI_TX_FAILED)
		return INTEL_WIFI_TX_RING_TX_FAILED;
	return INTEL_WIFI_TX_RING_OK;
}

/*
 * Numbers a QoS data frame of an aggregating queue with the queue's next
 * sequence number.
 *
 * The sequence number's low eight bits must be the frame's TFD index, which
 * the transport keeps by counting both together; a frame that is not QoS
 * data carrying data is refused, and nothing is written on a refusal.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c
 * (iwl_trans_pcie_tx: the low eight bits of the sequence number of a frame
 * on an aggregation queue equal its write index).
 */
static int
iwifi_gen1_path_number(
	struct intel_wifi_trans_gen1 *gen1,
	int data,
	uint8_t index,
	struct intel_wifi_tx_legacy_prepared *prepared)
{
	struct intel_wifi_gen1_txq *txq;
	int result;

	/* The sequence number and the TFD index must agree in their low bits. */
	txq = &gen1->data[data];
	if ((txq->next_sequence & IWIFI_GEN1_TFD_INDEX_MASK) != index)
		return INTEL_WIFI_TX_RING_MALFORMED;

	/* Writes the number into the copied MAC header of QoS data. */
	result = drv_intel_wifi_tx_legacy_sequence_set(prepared, txq->next_sequence);
	if (result != INTEL_WIFI_TX_OK)
		return INTEL_WIFI_TX_RING_INVALID;
	return INTEL_WIFI_TX_RING_OK;
}

/*
 * Tells whether a transmit response reports several frames of an aggregating
 * data queue.
 *
 * The response's first byte is the number of frames it reports; the
 * per-frame results of such a response are read elsewhere.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/tx.c
 * (iwl_mvm_rx_tx_cmd_agg: a response for more than one frame retires
 * nothing).
 */
static int
iwifi_gen1_path_aggregate_response(
	const struct intel_wifi_trans_gen1 *gen1,
	const struct intel_wifi_protocol_message *message)
{
	int data;

	/* Only the transmit response to the host carries a frame count. */
	if (message->group != INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC ||
	    message->opcode != INTEL_WIFI_TX_LEGACY_OPCODE ||
	    (message->queue & 0x80U) != 0U) {
		return 0;
	}

	/* A full response carries the count. */
	if (message->payload == NULL ||
	    message->payload_length < INTEL_WIFI_TX_LEGACY_RESPONSE_SIZE) {
		return 0;
	}

	/* A single frame is the ordinary response. */
	if (message->payload[0U] <= 1U)
		return 0;

	/* Only an aggregating queue takes such a response. */
	data = iwifi_gen1_data_queue(message->queue & 0x1fU);
	if (data < 0 || !gen1->data[data].aggregate)
		return 0;
	return 1;
}

/*
 * Retires the frame a single-frame response names on an aggregating queue,
 * when it is the oldest, and reports its outcome.
 *
 * The scheduler's position is compared in the 12-bit sequence window.  A
 * response that names a later frame retires nothing: the caller retires the
 * frames before it as acknowledged and asks again.  The frame's number is the
 * response's Sequence Control field.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/tx.c
 * (iwl_mvm_rx_tx_cmd_single: the frames before the scheduler's position are
 * reclaimed, the frame the response names with its own status) and
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx.c (iwl_pcie_reclaim: a
 * position outside the frames in flight retires nothing).
 */
static int
iwifi_gen1_path_complete_aggregate(
	struct intel_wifi_trans_gen1 *gen1,
	int data,
	const struct intel_wifi_tx_legacy_response *response,
	int decoded,
	struct intel_wifi_tx_ring_retired *retired)
{
	struct intel_wifi_tx_ring_retired outcome;
	struct intel_wifi_gen1_txq *txq;
	uint16_t window;
	uint16_t named;
	uint16_t number;
	int result;

	/* The scheduler's position decides whether the response says anything. */
	txq = &gen1->data[data];
	window = iwifi_gen1_sequence_distance(response->scheduler_sequence,
					      txq->read_sequence);
	if (window == 0U)
		return INTEL_WIFI_TX_RING_PENDING;
	if (window > txq->used)
		return INTEL_WIFI_TX_RING_STALE;

	/* A response that names a frame other than the oldest. */
	if (response->index != (uint8_t)txq->read_ptr) {
		/* The named frame must lie before the scheduler's position. */
		number = (uint16_t)(response->sequence_control >> 4);
		named = iwifi_gen1_sequence_distance(number, txq->read_sequence);
		if (named >= window)
			return INTEL_WIFI_TX_RING_MALFORMED;

		/* Its number must agree with the TFD the response names. */
		if ((number & IWIFI_GEN1_TFD_INDEX_MASK) != response->index)
			return INTEL_WIFI_TX_RING_MALFORMED;

		/* The frames before it go first. */
		return INTEL_WIFI_TX_RING_OUT_OF_ORDER;
	}

	/* Retires the oldest frame with the response's outcome. */
	result = iwifi_gen1_retire_oldest(gen1, response->queue, data,
					  response->acknowledged, &outcome);
	if (result != INTEL_WIFI_TX_RING_OK)
		return result;
	outcome.sequence_control = response->sequence_control;
	outcome.byte_count = response->byte_count;
	outcome.rts_retries = response->rts_retries;
	outcome.frame_retries = response->frame_retries;

	/* Succeeded: reports the frame and whether it was delivered. */
	*retired = outcome;
	if (decoded == INTEL_WIFI_TX_FAILED)
		return INTEL_WIFI_TX_RING_TX_FAILED;
	return INTEL_WIFI_TX_RING_OK;
}

/*
 * Reports the oldest frame in flight on any data queue, and whether its
 * deadline passed; a frame past its deadline poisons the path.
 */
static int
iwifi_gen1_path_timeout_oldest(
	void *state,
	uint64_t now,
	struct intel_wifi_tx_ring_handle *handle)
{
	struct intel_wifi_trans_gen1 *gen1;
	struct intel_wifi_gen1_tx_slot *slot;
	struct intel_wifi_gen1_tx_slot *oldest;
	size_t data;
	int oldest_data;
	uint16_t oldest_index;

	/* Refuses missing objects. */
	gen1 = state;
	if (gen1 == NULL || handle == NULL)
		return INTEL_WIFI_TX_RING_INVALID;

	/* Refuses a path that lost track of a frame. */
	if (gen1->tx_poisoned)
		return INTEL_WIFI_TX_RING_POISONED;

	/* Finds the frame with the earliest deadline among the queues' oldest. */
	oldest = NULL;
	oldest_data = 0;
	oldest_index = 0U;
	for (data = 0U; data < INTEL_WIFI_GEN1_DATA_QUEUES; data++) {
		if (!gen1->data[data].active || gen1->data[data].used == 0U)
			continue;
		slot = &gen1->data_slot[data][gen1->data[data].read_ptr &
					     iwifi_gen1_slot_mask(&gen1->data[data])];
		if (!slot->active)
			return INTEL_WIFI_TX_RING_MALFORMED;
		if (oldest == NULL || slot->deadline < oldest->deadline) {
			oldest = slot;
			oldest_data = (int)data;
			oldest_index = gen1->data[data].read_ptr;
		}
	}

	/* Nothing is in flight. */
	if (oldest == NULL)
		return INTEL_WIFI_TX_RING_NOT_READY;

	/* Reports the frame; it still has time until its deadline. */
	iwifi_gen1_path_handle(gen1, oldest_data, oldest_index, handle);
	if (now < oldest->deadline)
		return INTEL_WIFI_TX_RING_PENDING;

	/* The device may still own the frame: the queues need a reset. */
	gen1->tx_poisoned = 1U;
	return INTEL_WIFI_TX_RING_TIMEOUT;
}

/* Tells whether a cookie is in flight on any data queue. */
static int
iwifi_gen1_path_cookie_active(
	const struct intel_wifi_trans_gen1 *gen1,
	uint64_t cookie)
{
	size_t data;
	size_t slot;

	/* Looks at every active slot. */
	for (data = 0U; data < INTEL_WIFI_GEN1_DATA_QUEUES; data++) {
		for (slot = 0U; slot < gen1->data[data].slot_count; slot++) {
			if (gen1->data_slot[data][slot].active &&
			    gen1->data_slot[data][slot].cookie == cookie)
				return 1;
		}
	}
	return 0;
}

/*
 * Describes the frame at a TFD index of a data queue as a handle.
 *
 * The handle's index is unique over the data queues: each queue takes as many
 * numbers as it has slots, in data[] order (queue 1 from 0, queue 4 from 32,
 * queue 5 from 288).  Its scheduler sequence is the TFD index.
 */
static void
iwifi_gen1_path_handle(
	const struct intel_wifi_trans_gen1 *gen1,
	int data,
	uint16_t index,
	struct intel_wifi_tx_ring_handle *handle)
{
	const struct intel_wifi_gen1_tx_slot *slot;
	unsigned position;

	position = index & iwifi_gen1_slot_mask(&gen1->data[data]);
	slot = &gen1->data_slot[data][position];
	kern_memset(handle, 0, sizeof(*handle));
	handle->connection_generation = slot->connection_generation;
	handle->cookie = slot->cookie;
	handle->key_generation = slot->key_generation;
	handle->packet_number = slot->packet_number;
	handle->deadline = slot->deadline;
	handle->hardware_generation = gen1->tx_hardware_generation;
	handle->scheduler_sequence = (uint16_t)(index & IWIFI_GEN1_TFD_INDEX_MASK);
	handle->index = (uint16_t)(iwifi_gen1_data_index_base(gen1, data) + position);
}

/* Maps a result of the transmit codecs to the path's. */
static int
iwifi_gen1_path_codec_result(
	int result)
{
	if (result == INTEL_WIFI_TX_INVALID)
		return INTEL_WIFI_TX_RING_INVALID;
	if (result == INTEL_WIFI_TX_UNSUPPORTED)
		return INTEL_WIFI_TX_RING_UNSUPPORTED;
	if (result == INTEL_WIFI_TX_STALE)
		return INTEL_WIFI_TX_RING_STALE;
	if (result == INTEL_WIFI_TX_FAILED)
		return INTEL_WIFI_TX_RING_TX_FAILED;
	return INTEL_WIFI_TX_RING_MALFORMED;
}

/* Maps a result of the transport to the path's. */
static int
iwifi_gen1_path_trans_result(
	int result)
{
	if (result == INTEL_WIFI_TRANS_INVALID)
		return INTEL_WIFI_TX_RING_INVALID;
	if (result == INTEL_WIFI_TRANS_FULL)
		return INTEL_WIFI_TX_RING_FULL;
	if (result == INTEL_WIFI_TRANS_ORDER)
		return INTEL_WIFI_TX_RING_NOT_READY;
	return INTEL_WIFI_TX_RING_IO_ERROR;
}

/*
 * Empties the data queues once the device can no longer reach them.
 *
 * Without boot memory there is nothing to empty.
 */
static int
iwifi_gen1_path_reset(
	void *state,
	int dma_quiesced)
{
	struct intel_wifi_trans_gen1 *gen1;
	int result;

	/* Refuses a missing path and a device that may still read the queues. */
	gen1 = state;
	if (gen1 == NULL)
		return INTEL_WIFI_TX_RING_INVALID;
	if (!dma_quiesced)
		return INTEL_WIFI_TX_RING_BARRIER_REQUIRED;

	/* Nothing to empty without the memory of a boot. */
	if (gen1->dma == NULL || !gen1->dma->prepared)
		return INTEL_WIFI_TX_RING_OK;

	/* Empties every data queue. */
	result = drv_intel_wifi_trans_gen1_tx_init(gen1);
	if (result == INTEL_WIFI_TRANS_ORDER)
		return INTEL_WIFI_TX_RING_BARRIER_REQUIRED;
	if (result != INTEL_WIFI_TRANS_OK)
		return INTEL_WIFI_TX_RING_IO_ERROR;
	return INTEL_WIFI_TX_RING_OK;
}

/*
 * Empties the data queues for good; their memory goes with the boot memory.
 */
static int
iwifi_gen1_path_release(
	void *state,
	int dma_quiesced)
{
	return iwifi_gen1_path_reset(state, dma_quiesced);
}

/*
 * Tells whether a queue the path's frames go on runs: the connection's data
 * or management queue.  The auxiliary queue the firmware's first
 * configuration starts carries no frame of the host and does not count.
 */
static int
iwifi_gen1_path_enabled(
	const void *state)
{
	static const unsigned queues[2] = {
		INTEL_WIFI_TX_LEGACY_DATA_QUEUE,
		INTEL_WIFI_TX_LEGACY_MANAGEMENT_QUEUE
	};
	const struct intel_wifi_trans_gen1 *gen1;
	size_t index;
	int data;

	/* A missing path runs nothing. */
	gen1 = state;
	if (gen1 == NULL)
		return 0;

	/* Either connection queue counts. */
	for (index = 0U; index < 2U; index++) {
		data = iwifi_gen1_data_queue(queues[index]);
		if (data >= 0 && gen1->data[data].active)
			return 1;
	}
	return 0;
}

/* Counts the frames every data queue holds. */
static size_t
iwifi_gen1_path_pending_count(
	const void *state)
{
	const struct intel_wifi_trans_gen1 *gen1;
	size_t count;
	size_t data;

	/* A missing path holds none. */
	gen1 = state;
	if (gen1 == NULL)
		return 0U;

	/* Adds up the outstanding frames of the queues. */
	count = 0U;
	for (data = 0U; data < INTEL_WIFI_GEN1_DATA_QUEUES; data++)
		count += gen1->data[data].used;
	return count;
}

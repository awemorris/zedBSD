/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi two-image firmware bring-up (8000 and 9000 families).
 *
 * A run loads the firmware file, chooses the command layouts of its image,
 * prepares the boot memory, powers the device up, binds its interrupt, loads
 * the initialization image and waits for the image's ALIVE.  The transmit
 * side is then started on the scheduler base the device reports, the NVM is
 * read section by section and parsed, and the image calibrates the radio: it
 * is told the valid antennas and the PHY configuration and reports its
 * results into the PHY database until its initialization is complete.  The
 * device is then stopped and powered up again for the runtime image, whose
 * ALIVE is awaited the same way.  Last, the device is stopped again in the
 * order the newer families' first boot uses: the interrupt drained, the
 * device stopped and reset, bus mastering off, and only then the boot memory
 * released.
 */

#include "intel-wifi-boot-split.h"
#include "intel-wifi-gen1-regs.h"
#include "intel-wifi-mmio.h"
#include "intel-wifi-trans-gen1.h"
#include <kern/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The antennas in the firmware file's PHY SKU word, and the capability bit
 * (of the first capability word) of location-aware regulatory.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/file.h
 * (FW_PHY_CFG_TX_CHAIN_POS 16, FW_PHY_CFG_RX_CHAIN_POS 20, the 4-bit masks,
 * and IWL_UCODE_TLV_CAPA_LAR_SUPPORT, capability 1).
 */
#define IWIFI_SPLIT_PHY_TX_SHIFT	16U
#define IWIFI_SPLIT_PHY_RX_SHIFT	20U
#define IWIFI_SPLIT_PHY_ANTENNA_MASK	0xfU
#define IWIFI_SPLIT_CAPA_LAR		0x00000002U
#define IWIFI_SPLIT_PHY_CHAINS		0x00ff0000U

/* The queue bit of a packet the firmware sent on its own (a notification). */
#define IWIFI_SPLIT_QUEUE_NOTIFICATION	0x80U

static void iwifi_split_forget(struct intel_wifi_boot_split *split);
static int iwifi_split_load(struct intel_wifi_boot_split *split);
static int iwifi_split_start(struct intel_wifi_boot_split *split, struct intel_wifi_trans_gen1 *gen1);
static int iwifi_split_receive(struct intel_wifi_boot_split *split, uint64_t deadline, struct intel_wifi_protocol_message *message);
static int iwifi_split_receive_one(struct intel_wifi_boot_split *split, uint64_t deadline, struct intel_wifi_protocol_message *message);
static int iwifi_split_wait_alive(struct intel_wifi_boot_split *split, struct intel_wifi_protocol_alive *alive, uint8_t *valid, uint8_t step);
static void iwifi_split_other(struct intel_wifi_boot_split *split, const struct intel_wifi_protocol_message *message);
static int iwifi_split_calibrate(struct intel_wifi_boot_split *split);
static int iwifi_split_wait_init_complete(struct intel_wifi_boot_split *split);
static int iwifi_split_init_stop(struct intel_wifi_boot_split *split, struct intel_wifi_trans_gen1 *gen1);
static int iwifi_split_start_runtime(struct intel_wifi_boot_split *split, struct intel_wifi_trans_gen1 *gen1);
static void iwifi_split_step(struct intel_wifi_boot_split *split, uint8_t step);
static void iwifi_split_put_le32(uint8_t *bytes, uint32_t value);
static int iwifi_split_read_nvm(struct intel_wifi_boot_split *split, struct intel_wifi_trans_gen1 *gen1);
static int iwifi_split_parse_nvm(struct intel_wifi_boot_split *split, struct intel_wifi_trans_gen1 *gen1);
static int iwifi_split_command(struct intel_wifi_boot_split *split, uint8_t opcode, const void *payload, size_t length, size_t minimum, size_t maximum, uint8_t *response, size_t capacity, size_t *response_length);
static int iwifi_split_command_result(int result);
static void iwifi_split_cpu_status(struct intel_wifi_trans_gen1 *gen1, uint32_t *words, uint8_t *valid);
static int iwifi_split_stop(struct intel_wifi_boot_split *split);
static void iwifi_split_files_release(struct intel_wifi_boot_split *split);
static void iwifi_split_fail(struct intel_wifi_boot_split *split, int *result, int failure, uint8_t step);

/*
 * Prepares the coordinator for one bring-up of a two-image device.
 */
int
drv_intel_wifi_boot_split_init(
	struct intel_wifi_boot_split *split,
	const struct intel_wifi_boot_split_ops *ops,
	void *argument,
	struct drv_dma_device *dma_device,
	struct intel_wifi_trans *trans,
	const struct intel_wifi_device *device,
	uint32_t generation_seed)
{
	/* Refuses missing objects. */
	if (split == NULL ||
	    ops == NULL ||
	    dma_device == NULL ||
	    trans == NULL ||
	    device == NULL) {
		return INTEL_WIFI_BOOT_SPLIT_INVALID;
	}

	/* Refuses missing operations. */
	if (ops->receive_epoch_begin == NULL ||
	    ops->interrupt_bind == NULL ||
	    ops->receive_event == NULL ||
	    ops->interrupt_drain == NULL ||
	    ops->bus_master_disable == NULL ||
	    ops->clock_us == NULL) {
		return INTEL_WIFI_BOOT_SPLIT_INVALID;
	}

	/* Refuses a device of another bring-up or another transport. */
	if (device->boot_flow != INTEL_WIFI_BOOT_SPLIT ||
	    device->transport != INTEL_WIFI_TRANS_GEN1) {
		return INTEL_WIFI_BOOT_SPLIT_INVALID;
	}

	/* Keeps a coordinator that still owes a stop, with its memory. */
	if (split->state == INTEL_WIFI_BOOT_SPLIT_STATE_STOP_REQUIRED)
		return INTEL_WIFI_BOOT_SPLIT_INVALID;

	/* Succeeded: a coordinator ready to run. */
	kern_memset(split, 0, sizeof(*split));
	split->ops = ops;
	split->argument = argument;
	split->dma_device = dma_device;
	split->trans = trans;
	split->device = device;
	split->generation = generation_seed;
	split->state = INTEL_WIFI_BOOT_SPLIT_STATE_READY;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Brings the initialization image up, reads its NVM, runs its calibration,
 * brings the runtime image up to its ALIVE and stops the device.
 *
 * The run takes the next epoch, so a later run never shares an epoch with an
 * earlier one.  Every step after the power-up is followed by the stop, also
 * after a failure; a failed stop replaces the step's result.
 */
int
drv_intel_wifi_boot_split_run(
	struct intel_wifi_boot_split *split)
{
	struct intel_wifi_trans_gen1 *gen1;
	int stop_result;
	int result;

	/* Refuses a coordinator that is not prepared. */
	if (split == NULL || split->state != INTEL_WIFI_BOOT_SPLIT_STATE_READY)
		return INTEL_WIFI_BOOT_SPLIT_INVALID;

	/* Refuses a transport of another generation. */
	gen1 = drv_intel_wifi_trans_gen1_of(split->trans);
	if (gen1 == NULL)
		return INTEL_WIFI_BOOT_SPLIT_INVALID;

	/* Takes the next epoch, skipping zero, and forgets the last run. */
	split->generation++;
	if (split->generation == 0U)
		split->generation = 1U;
	iwifi_split_forget(split);

	/* Loads the file and chooses its layouts. */
	result = iwifi_split_load(split);

	/* Starts the device and loads the initialization image. */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK)
		result = iwifi_split_start(split, gen1);

	/* Waits for the image's ALIVE. */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK)
		result = iwifi_split_wait_alive(split, &split->alive, &split->alive_valid, INTEL_WIFI_BOOT_SPLIT_STEP_ALIVE);

	/* Records the secure-boot status of a device that was started. */
	if (split->hardware_touched)
		iwifi_split_cpu_status(gen1, split->cpu_status, &split->cpu_status_valid);

	/* Starts the transmit side on the scheduler base. */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK) {
		/* A failed start leaves the transport failed until the stop. */
		result = drv_intel_wifi_trans_gen1_after_alive(gen1, split->alive.lmac[0].scheduler_sram_base);
		if (result != INTEL_WIFI_TRANS_OK) {
			split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_TX_START;
			result = INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
		}
		split->init_scheduler_base = gen1->scheduler_base;
	}

	/* Reads and parses the NVM through the running image. */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK)
		result = iwifi_split_read_nvm(split, gen1);

	/* Lets the image calibrate the radio into the PHY database. */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK)
		result = iwifi_split_calibrate(split);

	/* Stops the initialization image; the PHY database stays. */
	split->phydb_open = 0U;
	if (result == INTEL_WIFI_BOOT_SPLIT_OK)
		result = iwifi_split_init_stop(split, gen1);

	/* Powers the device up again and loads the runtime image. */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK)
		result = iwifi_split_start_runtime(split, gen1);

	/* Waits for the runtime image's ALIVE and records its secure boot. */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK)
		result = iwifi_split_wait_alive(split, &split->runtime_alive, &split->runtime_alive_valid,
						INTEL_WIFI_BOOT_SPLIT_STEP_RT_ALIVE);
	if (split->runtime_started)
		iwifi_split_cpu_status(gen1, split->runtime_cpu_status, &split->runtime_cpu_status_valid);

	/* Starts the transmit side on the runtime image's scheduler base. */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK) {
		/* A failed start leaves the transport failed until the stop. */
		result = drv_intel_wifi_trans_gen1_after_alive(gen1, split->runtime_alive.lmac[0].scheduler_sram_base);
		if (result != INTEL_WIFI_TRANS_OK) {
			split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_RT_TX_START;
			result = INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
		}
	}

	/* Stops the device and releases what the run held. */
	stop_result = iwifi_split_stop(split);
	if (stop_result != INTEL_WIFI_BOOT_SPLIT_OK) {
		split->state = INTEL_WIFI_BOOT_SPLIT_STATE_STOP_REQUIRED;
		split->last_error = (uint8_t)stop_result;
		return stop_result;
	}

	/* Reports the failure of a step. */
	split->state = INTEL_WIFI_BOOT_SPLIT_STATE_DONE;
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		split->last_error = (uint8_t)result;
		return result;
	}

	/* Succeeded as far as the runtime image's ALIVE; it is not configured. */
	split->last_error = INTEL_WIFI_BOOT_SPLIT_UNSUPPORTED;
	return INTEL_WIFI_BOOT_SPLIT_UNSUPPORTED;
}

/*
 * Retries the stop a failed run owes.
 */
int
drv_intel_wifi_boot_split_cleanup(
	struct intel_wifi_boot_split *split)
{
	int result;

	/* Refuses a missing coordinator. */
	if (split == NULL)
		return INTEL_WIFI_BOOT_SPLIT_INVALID;

	/* Nothing is owed. */
	if (split->state != INTEL_WIFI_BOOT_SPLIT_STATE_STOP_REQUIRED)
		return INTEL_WIFI_BOOT_SPLIT_OK;

	/* Stops the device again; a failure keeps the memory. */
	result = iwifi_split_stop(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Succeeded: the device is stopped and the memory released. */
	split->state = INTEL_WIFI_BOOT_SPLIT_STATE_DONE;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/* Clears what the last run recorded. */
static void
iwifi_split_forget(
	struct intel_wifi_boot_split *split)
{
	/* Clears the layouts, the ALIVE values and the failure of the last run. */
	kern_memset(&split->api, 0, sizeof(split->api));
	kern_memset(&split->alive, 0, sizeof(split->alive));
	split->cpu_status[0] = 0U;
	split->cpu_status[1] = 0U;
	split->other_events = 0U;
	split->alive_valid = 0U;
	split->cpu_status_valid = 0U;
	split->nvm_valid = 0U;
	split->nvm_result = INTEL_WIFI_NVM_OK;
	split->wfmp_result = INTEL_WIFI_MMIO_OK;
	split->wfmp_raw[0] = 0U;
	split->wfmp_raw[1] = 0U;
	split->commands_started = 0U;
	kern_memset(&split->nvm, 0, sizeof(split->nvm));
	drv_intel_wifi_phydb_reset(&split->phydb);
	split->phydb_events = 0U;
	split->phydb_result = INTEL_WIFI_PHYDB_OK;
	split->phydb_open = 0U;
	split->tx_ant_sent = 0U;
	split->phy_config_sent = 0U;
	split->tx_ant_answer = 0U;
	split->phy_config_answer = 0U;
	split->init_complete = 0U;
	split->runtime_started = 0U;
	split->init_scheduler_base = 0U;
	kern_memset(&split->runtime_alive, 0, sizeof(split->runtime_alive));
	split->runtime_alive_valid = 0U;
	split->runtime_cpu_status[0] = 0U;
	split->runtime_cpu_status[1] = 0U;
	split->runtime_cpu_status_valid = 0U;
	split->last_other_group = 0U;
	split->last_other_opcode = 0U;
	split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_NONE;
	split->last_error = INTEL_WIFI_BOOT_SPLIT_OK;
}

/* Loads the firmware file and chooses the command layouts of its image. */
static int
iwifi_split_load(
	struct intel_wifi_boot_split *split)
{
	struct intel_wifi_protocol_command_table table;
	const struct intel_wifi_firmware_manifest *manifest;
	size_t offset;
	size_t length;
	int result;

	/* Loads the file the device row names; it carries both images. */
	result = drv_intel_wifi_firmware_files_load(&split->files, split->device);
	if (result != 0) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_FILES;
		return INTEL_WIFI_BOOT_SPLIT_FIRMWARE;
	}
	split->files_loaded = 1U;

	/* Requires the file's bytes and an initialization image. */
	manifest = &split->files.ucode_manifest;
	if (split->files.ucode_bytes == NULL ||
	    split->files.ucode_size == 0U ||
	    manifest->init_count == 0U) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_FILES;
		return INTEL_WIFI_BOOT_SPLIT_FIRMWARE;
	}

	/* Refuses a version table outside the file. */
	offset = manifest->command_versions_offset;
	length = manifest->command_versions_length;
	if (offset > split->files.ucode_size ||
	    length > split->files.ucode_size - offset) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_API;
		return INTEL_WIFI_BOOT_SPLIT_FIRMWARE;
	}

	/* Describes the version table, which stays in the loaded file. */
	result = drv_intel_wifi_protocol_command_table_parse(split->files.ucode_bytes + offset,
							     length,
							     &table);
	if (result != INTEL_WIFI_PROTOCOL_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_API;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Chooses the layouts of the commands the image speaks. */
	result = drv_intel_wifi_fwapi_select(&table, manifest, split->device, &split->api);
	if (result != INTEL_WIFI_PROTOCOL_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_API;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Succeeded: the file is loaded and its layouts chosen. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Admits the epoch, prepares the boot memory, powers the device up, binds
 * its interrupt and loads the initialization image.
 */
static int
iwifi_split_start(
	struct intel_wifi_boot_split *split,
	struct intel_wifi_trans_gen1 *gen1)
{
	const struct intel_wifi_firmware_manifest *manifest;
	struct intel_wifi_gen1_image image;
	int result;

	/* Admits the epoch's events. */
	result = split->ops->receive_epoch_begin(split->argument, split->generation);
	if (result != 0) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_EPOCH;
		return INTEL_WIFI_BOOT_SPLIT_IO;
	}

	/* Prepares the boot memory in the device row's receive format. */
	result = drv_intel_wifi_gen1_dma_prepare(&split->dma, split->dma_device, split->device->rx_format);
	if (result != INTEL_WIFI_TRANS_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_MEMORY;
		return INTEL_WIFI_BOOT_SPLIT_DMA;
	}
	split->dma_prepared = 1U;
	gen1->dma = &split->dma;

	/* Powers the device up; from here on the device must be stopped. */
	split->hardware_touched = 1U;
	result = drv_intel_wifi_trans_gen1_start_hw(gen1);
	if (result != INTEL_WIFI_TRANS_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_POWER;
		return INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
	}

	/* Binds the interrupt; bus mastering goes on with it. */
	result = split->ops->interrupt_bind(split->argument, split->generation);
	if (result != 0) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_INTERRUPT;
		return INTEL_WIFI_BOOT_SPLIT_IO;
	}
	split->interrupt_bound = 1U;

	/*
	 * Takes PHY database sections from here on: the image may report them
	 * before its ALIVE.
	 */
	split->phydb_open = 1U;

	/* Describes the initialization image inside the loaded file. */
	manifest = &split->files.ucode_manifest;
	kern_memset(&image, 0, sizeof(image));
	image.file = split->files.ucode_bytes;
	image.file_length = split->files.ucode_size;
	image.sections = manifest->init;
	image.section_count = manifest->init_count;
	image.phy_config = manifest->radio_profile;

	/* Loads the image; it starts on its own once the last section is in. */
	result = drv_intel_wifi_trans_gen1_load_firmware(gen1, &image);
	if (result == INTEL_WIFI_TRANS_TIMEOUT) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_LOAD;
		return INTEL_WIFI_BOOT_SPLIT_TIMEOUT;
	}
	if (result != INTEL_WIFI_TRANS_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_LOAD;
		return INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
	}

	/* Succeeded: the image runs and its ALIVE is due. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Receives the next packet of the epoch that is not a PHY database
 * notification of the initialization image; those go into the PHY database
 * on the way.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (iwl_run_init_mvm_ucode and iwl_wait_phy_db_entry: the wait for the PHY
 * database notifications is set up before the initialization image is
 * loaded, so every one of them is kept, whatever the driver waits for).
 */
static int
iwifi_split_receive(
	struct intel_wifi_boot_split *split,
	uint64_t deadline,
	struct intel_wifi_protocol_message *message)
{
	int result;

	/* Reads packets until one that is not for the PHY database. */
	for (;;) {
		/* Takes the next packet. */
		result = iwifi_split_receive_one(split, deadline, message);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK)
			return result;

		/* Hands back any packet the PHY database does not take. */
		if (!split->phydb_open ||
		    message->group != INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC ||
		    message->opcode != INTEL_WIFI_PHYDB_NOTIFICATION_OPCODE) {
			return INTEL_WIFI_BOOT_SPLIT_OK;
		}

		/* Bounds the sections one run takes. */
		if (split->phydb_events >= INTEL_WIFI_BOOT_SPLIT_PHYDB_LIMIT) {
			iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_PHY_DB);
			return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
		}
		split->phydb_events++;

		/* Keeps the section; a refused one fails the run. */
		result = drv_intel_wifi_phydb_store(&split->phydb, message->payload, message->payload_length);
		split->phydb_result = (uint8_t)result;
		if (result != INTEL_WIFI_PHYDB_OK) {
			iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_PHY_DB);
			return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
		}
	}
}

/* Receives one packet of the epoch and describes it as a message. */
static int
iwifi_split_receive_one(
	struct intel_wifi_boot_split *split,
	uint64_t deadline,
	struct intel_wifi_protocol_message *message)
{
	struct intel_wifi_boot_received_event received;
	struct intel_wifi_event event;
	uint64_t now;
	int result;

	/* Lets the controller copy the next notification into the buffer. */
	kern_memset(&received, 0, sizeof(received));
	result = split->ops->receive_event(split->argument, deadline, split->event_bytes,
					   sizeof(split->event_bytes), &received);
	if (result == INTEL_WIFI_BOOT_RECEIVE_TIMEOUT)
		return INTEL_WIFI_BOOT_SPLIT_TIMEOUT;
	if (result != INTEL_WIFI_BOOT_RECEIVE_OK)
		return INTEL_WIFI_BOOT_SPLIT_IO;

	/* Refuses an empty or oversized notification and one of another epoch. */
	if (received.length == 0U ||
	    received.length > sizeof(split->event_bytes) ||
	    received.generation != split->generation) {
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Refuses a controller that returned after the deadline. */
	result = split->ops->clock_us(split->argument, &now);
	if (result != 0)
		return INTEL_WIFI_BOOT_SPLIT_IO;
	if (now > deadline)
		return INTEL_WIFI_BOOT_SPLIT_TIMEOUT;

	/* Decodes the packet's header. */
	result = drv_intel_wifi_event_decode(split->event_bytes, received.length, &event);
	if (result != INTEL_WIFI_SUCCESS)
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;

	/* Refuses a payload that does not end where the packet ends. */
	if (event.payload_offset > received.length ||
	    event.payload_length != received.length - event.payload_offset) {
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Succeeded: describes the notification for the protocol layer. */
	kern_memset(message, 0, sizeof(*message));
	message->opcode = event.command.opcode;
	message->group = event.flags & (uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK;
	message->version = received.notification_version;
	message->flags = event.flags;
	message->queue = event.queue;
	message->index = event.index;
	message->generation = received.generation;
	message->payload = split->event_bytes + event.payload_offset;
	message->payload_length = event.payload_length;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Waits for an image's ALIVE, passing over the other notifications that
 * arrive before it, and keeps it in *alive with *valid set.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (iwl_mvm_load_ucode_wait_alive and iwl_alive_fn).
 */
static int
iwifi_split_wait_alive(
	struct intel_wifi_boot_split *split,
	struct intel_wifi_protocol_alive *alive,
	uint8_t *valid,
	uint8_t step)
{
	struct intel_wifi_protocol_message message;
	uint64_t deadline;
	uint64_t now;
	unsigned count;
	int result;

	/* Starts the wait's clock. */
	result = split->ops->clock_us(split->argument, &now);
	if (result != 0) {
		iwifi_split_step(split, step);
		return INTEL_WIFI_BOOT_SPLIT_IO;
	}
	deadline = now + INTEL_WIFI_BOOT_SPLIT_ALIVE_TIMEOUT_US;

	/* Reads notifications until ALIVE, a failure or the limit. */
	for (count = 0U; count < INTEL_WIFI_BOOT_SPLIT_EVENT_LIMIT; count++) {
		/* Takes the next notification. */
		result = iwifi_split_receive(split, deadline, &message);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
			iwifi_split_step(split, step);
			return result;
		}

		/* Counts and passes over a notification that is not ALIVE. */
		if (message.group != INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC ||
		    message.opcode != INTEL_WIFI_PROTOCOL_ALIVE_OPCODE) {
			iwifi_split_other(split, &message);
			continue;
		}

		/* Decodes ALIVE; an unhealthy status fails the run. */
		result = drv_intel_wifi_protocol_alive_decode_split(&message, split->generation, alive);
		if (result != INTEL_WIFI_PROTOCOL_OK) {
			iwifi_split_step(split, step);
			return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
		}

		/* Succeeded: the image is alive. */
		*valid = 1U;
		return INTEL_WIFI_BOOT_SPLIT_OK;
	}

	/* Too many notifications without ALIVE. */
	iwifi_split_step(split, step);
	return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
}

/*
 * Reads the NVM section by section through the initialization image and
 * parses it.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * fw.c (iwl_run_init_mvm_ucode: the NVM is read right after the ALIVE of the
 * initialization image, one command at a time) and mvm/nvm.c (iwl_nvm_init).
 */
static int
iwifi_split_read_nvm(
	struct intel_wifi_boot_split *split,
	struct intel_wifi_trans_gen1 *gen1)
{
	uint8_t request[INTEL_WIFI_NVM_ACCESS_SIZE];
	size_t answer_length;
	int result;

	/* Binds a one-command-at-a-time transaction to the run's epoch. */
	result = drv_intel_wifi_command_transaction_init(&split->commands, split->trans, 1U, split->generation);
	if (result != INTEL_WIFI_COMMAND_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_NVM;
		return INTEL_WIFI_BOOT_SPLIT_COMMAND;
	}
	split->commands_started = 1U;
	drv_intel_wifi_nvm_store_reset(&split->nvm_store);

	/*
	 * Asks for each chunk until every section was read; every answer
	 * either ends a section or moves on by a full chunk, and the store's
	 * bound ends an endless section.
	 */
	for (;;) {
		/* Builds the next request, or learns that the read is over. */
		result = drv_intel_wifi_nvm_next_request(&split->nvm_store, request);
		if (result == INTEL_WIFI_NVM_DONE)
			break;
		if (result != INTEL_WIFI_NVM_OK) {
			split->nvm_result = (uint8_t)result;
			split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_NVM;
			return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
		}

		/* Sends the request and waits for its answer. */
		answer_length = 0U;
		result = iwifi_split_command(split,
					     INTEL_WIFI_NVM_ACCESS_OPCODE,
					     request,
					     sizeof(request),
					     INTEL_WIFI_NVM_ANSWER_HEADER_SIZE,
					     INTEL_WIFI_NVM_ANSWER_MAX,
					     split->nvm_answer,
					     sizeof(split->nvm_answer),
					     &answer_length);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
			iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_NVM);
			return result;
		}

		/* Takes the answer into the store. */
		result = drv_intel_wifi_nvm_answer(&split->nvm_store, split->nvm_answer, answer_length);
		if (result != INTEL_WIFI_NVM_OK) {
			split->nvm_result = (uint8_t)result;
			split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_NVM;
			return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
		}
	}

	/* Parses the sections and finds the station address. */
	result = iwifi_split_parse_nvm(split, gen1);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_NVM;
		return result;
	}

	/* Succeeded: the NVM is parsed. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Parses the read sections with the firmware file's antennas and
 * location-aware-regulatory support, and reads the station address from the
 * WFMP registers when the NVM sends it there.
 */
static int
iwifi_split_parse_nvm(
	struct intel_wifi_boot_split *split,
	struct intel_wifi_trans_gen1 *gen1)
{
	const struct intel_wifi_firmware_manifest *manifest;
	struct intel_wifi_nvm_parse_input input;
	uint8_t address[6];
	int result;

	/* Takes the antennas and the regulatory support of the firmware file. */
	manifest = &split->files.ucode_manifest;
	kern_memset(&input, 0, sizeof(input));
	input.firmware_tx_chains = (uint8_t)((manifest->radio_profile >> IWIFI_SPLIT_PHY_TX_SHIFT) &
					     IWIFI_SPLIT_PHY_ANTENNA_MASK);
	input.firmware_rx_chains = (uint8_t)((manifest->radio_profile >> IWIFI_SPLIT_PHY_RX_SHIFT) &
					     IWIFI_SPLIT_PHY_ANTENNA_MASK);
	if ((manifest->capabilities[0] & IWIFI_SPLIT_CAPA_LAR) != 0U)
		input.lar_supported = 1U;

	/* Parses the sections. */
	result = drv_intel_wifi_nvm_parse(&split->nvm_store, &input, &split->nvm);
	split->nvm_result = (uint8_t)result;
	if (result != INTEL_WIFI_NVM_OK)
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;

	/* Reads the address from the WFMP registers when the NVM says so. */
	if (split->nvm.address_source == INTEL_WIFI_NVM_ADDRESS_WFMP) {
		/* A register pair without a usable address fails the NVM. */
		result = drv_intel_wifi_mmio_read_mac_prph(gen1->mmio,
							   INTEL_WIFI_GEN1_PRPH_WFMP_MAC_0,
							   INTEL_WIFI_GEN1_PRPH_WFMP_MAC_1,
							   address,
							   split->wfmp_raw);
		split->wfmp_result = (uint8_t)result;
		if (result != INTEL_WIFI_MMIO_OK)
			return INTEL_WIFI_BOOT_SPLIT_IO;
		kern_memcpy(split->nvm.address, address, sizeof(address));
	}

	/* Succeeded: the NVM and its station address are known. */
	split->nvm_valid = 1U;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Sends one command of the classic group and waits for its answer, passing
 * over the notifications that arrive meanwhile.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-trans.c and pcie/gen1_2/tx.c (iwl_trans_send_cmd and
 * iwl_pcie_send_hcmd_sync: one synchronous command waits for its answer).
 */
static int
iwifi_split_command(
	struct intel_wifi_boot_split *split,
	uint8_t opcode,
	const void *payload,
	size_t length,
	size_t minimum,
	size_t maximum,
	uint8_t *response,
	size_t capacity,
	size_t *response_length)
{
	struct intel_wifi_command_request request;
	struct intel_wifi_command_handle handle;
	struct intel_wifi_protocol_message message;
	uint64_t deadline;
	uint64_t now;
	unsigned count;
	int result;

	/* Describes the command and the bounds of its answer. */
	kern_memset(&request, 0, sizeof(request));
	request.command.opcode = opcode;
	request.command.group = INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC;
	request.command.version = 0U;
	request.payload = payload;
	request.payload_length = length;
	request.response_version = 0U;
	request.minimum_response_length = minimum;
	request.maximum_response_length = maximum;

	/* Fixes the answer's deadline. */
	result = split->ops->clock_us(split->argument, &now);
	if (result != 0)
		return INTEL_WIFI_BOOT_SPLIT_IO;
	deadline = now + INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US;

	/* Submits the command. */
	result = drv_intel_wifi_command_submit(&split->commands, &request, now, INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US, &handle);
	if (result != INTEL_WIFI_COMMAND_OK) {
		result = iwifi_split_command_result(result);
		return result;
	}

	/* Reads packets until the answer, a failure or the limit. */
	for (count = 0U; count < INTEL_WIFI_BOOT_SPLIT_EVENT_LIMIT; count++) {
		/* Takes the next packet of the epoch. */
		result = iwifi_split_receive(split, deadline, &message);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK)
			return result;

		/* Counts and passes over a notification. */
		if ((message.queue & IWIFI_SPLIT_QUEUE_NOTIFICATION) != 0U) {
			iwifi_split_other(split, &message);
			continue;
		}

		/* Lets the command layer match the answer to the command. */
		result = drv_intel_wifi_command_complete(&split->commands,
							  split->event_bytes,
							  message.payload_length + INTEL_WIFI_EVENT_HEADER_SIZE,
							  split->generation,
							  response,
							  capacity,
							  response_length);
		result = iwifi_split_command_result(result);
		return result;
	}

	/* Too many notifications without the answer. */
	return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
}

/*
 * Tells the initialization image the valid transmit antennas and the PHY
 * configuration, which starts its calibration, and waits until it reports
 * that its initialization is complete.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (iwl_run_init_mvm_ucode, iwl_send_tx_ant_cfg and iwl_send_phy_cfg_cmd: the
 * antennas are those of the file narrowed by the NVM, the PHY configuration
 * word is the file's with its antenna fields narrowed the same way, and the
 * triggers are the initialization image's default calibrations).  The 9000
 * family's shared-clock flag is not set here.
 */
static int
iwifi_split_calibrate(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_firmware_manifest *manifest;
	const struct intel_wifi_firmware_calibration *calibration;
	struct intel_wifi_protocol_command_table table;
	struct intel_wifi_protocol_command_version version;
	uint8_t payload[INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_SIZE];
	size_t answer_length;
	uint32_t chains;
	uint32_t phy_config;
	int result;

	/* Refuses a PHY configuration layout other than the first. */
	manifest = &split->files.ucode_manifest;
	result = drv_intel_wifi_protocol_command_table_parse(split->files.ucode_bytes +
							     manifest->command_versions_offset,
							     manifest->command_versions_length,
							     &table);
	if (result == INTEL_WIFI_PROTOCOL_OK)
		result = drv_intel_wifi_protocol_command_version_lookup(&table,
									INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
									INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_OPCODE,
									&version);
	if (result == INTEL_WIFI_PROTOCOL_OK &&
	    version.command_version > INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_LAYOUT) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_PHY_CONFIG;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Sends the valid transmit antennas. */
	split->tx_ant_sent = split->nvm.nvm.tx_chain_mask;
	iwifi_split_put_le32(payload, split->tx_ant_sent);
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_BOOT_SPLIT_TX_ANT_OPCODE,
				     payload,
				     INTEL_WIFI_BOOT_SPLIT_TX_ANT_SIZE,
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_TX_ANT);
		return result;
	}
	split->tx_ant_answer = (uint32_t)answer_length;

	/*
	 * Narrows the file's PHY configuration word to the valid antennas and
	 * adds the initialization image's calibration triggers.
	 */
	chains = (uint32_t)split->nvm.nvm.tx_chain_mask << IWIFI_SPLIT_PHY_TX_SHIFT |
		 (uint32_t)split->nvm.nvm.rx_chain_mask << IWIFI_SPLIT_PHY_RX_SHIFT;
	phy_config = manifest->radio_profile & (~IWIFI_SPLIT_PHY_CHAINS | chains);
	split->phy_config_sent = phy_config;
	calibration = &manifest->calibration[INTEL_WIFI_FIRMWARE_IMAGE_INIT];
	iwifi_split_put_le32(payload, phy_config);
	iwifi_split_put_le32(payload + 4U, calibration->present ? calibration->flow_trigger : 0U);
	iwifi_split_put_le32(payload + 8U, calibration->present ? calibration->event_trigger : 0U);

	/* Sends the PHY configuration, which starts the calibration. */
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_OPCODE,
				     payload,
				     INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_SIZE,
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_PHY_CONFIG);
		return result;
	}
	split->phy_config_answer = (uint32_t)answer_length;

	/* Keeps the results until the initialization is complete. */
	return iwifi_split_wait_init_complete(split);
}

/*
 * Waits for the initialization image's report that its initialization is
 * complete; the PHY database notifications before it are kept on the way.
 */
static int
iwifi_split_wait_init_complete(
	struct intel_wifi_boot_split *split)
{
	struct intel_wifi_protocol_message message;
	uint64_t deadline;
	uint64_t now;
	unsigned count;
	int result;

	/* Starts the wait's clock. */
	result = split->ops->clock_us(split->argument, &now);
	if (result != 0) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_CALIBRATION;
		return INTEL_WIFI_BOOT_SPLIT_IO;
	}
	deadline = now + INTEL_WIFI_BOOT_SPLIT_CALIB_TIMEOUT_US;

	/* Reads notifications until the report, a failure or the limit. */
	for (count = 0U; count < INTEL_WIFI_BOOT_SPLIT_EVENT_LIMIT; count++) {
		/* Takes the next notification. */
		result = iwifi_split_receive(split, deadline, &message);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
			iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_CALIBRATION);
			return result;
		}

		/* Succeeded: the initialization is complete. */
		if (message.group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
		    message.opcode == INTEL_WIFI_BOOT_SPLIT_INIT_COMPLETE_OPCODE) {
			split->init_complete = 1U;
			return INTEL_WIFI_BOOT_SPLIT_OK;
		}

		/* Counts and passes over any other notification. */
		iwifi_split_other(split, &message);
	}

	/* Too many notifications without the report. */
	split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_CALIBRATION;
	return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
}

/*
 * Stops the initialization image: no new command, the device stopped and
 * reset, and the command queue emptied for the runtime image.  The interrupt
 * stays bound and the boot memory stays prepared.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (iwl_mvm_load_rt_fw: the device is stopped after the initialization image
 * and started again for the runtime image).
 */
static int
iwifi_split_init_stop(
	struct intel_wifi_boot_split *split,
	struct intel_wifi_trans_gen1 *gen1)
{
	int result;

	/* Stops taking work; every command was answered. */
	result = drv_intel_wifi_trans_gen1_quiesce(gen1);
	if (result != INTEL_WIFI_TRANS_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_INIT_STOP;
		return INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
	}

	/* Stops and resets the device. */
	result = drv_intel_wifi_trans_gen1_stop_device(gen1);
	if (result != INTEL_WIFI_TRANS_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_INIT_STOP;
		return INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
	}

	/* Empties the command queue and takes the note of the reset. */
	if (split->commands_started) {
		result = drv_intel_wifi_trans_gen1_command_after_device_reset(gen1);
		if (result == INTEL_WIFI_TRANS_OK)
			result = drv_intel_wifi_trans_gen1_command_reset_take(gen1);
		if (result != INTEL_WIFI_TRANS_OK) {
			split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_INIT_STOP;
			return INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
		}
		split->commands_started = 0U;
	}

	/* Succeeded: the device is stopped with its memory kept. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Powers the device up again and loads the runtime image from the same
 * file; its ALIVE is due on return.
 */
static int
iwifi_split_start_runtime(
	struct intel_wifi_boot_split *split,
	struct intel_wifi_trans_gen1 *gen1)
{
	const struct intel_wifi_firmware_manifest *manifest;
	struct intel_wifi_gen1_image image;
	int result;

	/* Powers the device up. */
	result = drv_intel_wifi_trans_gen1_start_hw(gen1);
	if (result != INTEL_WIFI_TRANS_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_RT_POWER;
		return INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
	}

	/* Describes the runtime image inside the loaded file. */
	manifest = &split->files.ucode_manifest;
	kern_memset(&image, 0, sizeof(image));
	image.file = split->files.ucode_bytes;
	image.file_length = split->files.ucode_size;
	image.sections = manifest->runtime;
	image.section_count = manifest->runtime_count;
	image.phy_config = manifest->radio_profile;

	/* Loads the image; it starts on its own once the last section is in. */
	split->runtime_started = 1U;
	result = drv_intel_wifi_trans_gen1_load_firmware(gen1, &image);
	if (result == INTEL_WIFI_TRANS_TIMEOUT) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_RT_LOAD;
		return INTEL_WIFI_BOOT_SPLIT_TIMEOUT;
	}
	if (result != INTEL_WIFI_TRANS_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_RT_LOAD;
		return INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
	}

	/* Succeeded: the runtime image runs and its ALIVE is due. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/* Counts a notification the coordinator passes over and remembers its name. */
static void
iwifi_split_other(
	struct intel_wifi_boot_split *split,
	const struct intel_wifi_protocol_message *message)
{
	/* Keeps the last one for the log. */
	split->other_events++;
	split->last_other_group = message->group;
	split->last_other_opcode = message->opcode;
}

/* Records the failed step, unless a deeper step already did. */
static void
iwifi_split_step(
	struct intel_wifi_boot_split *split,
	uint8_t step)
{
	/* Keeps the first step recorded. */
	if (split->failed_step == INTEL_WIFI_BOOT_SPLIT_STEP_NONE)
		split->failed_step = step;
}

/* Writes a little-endian 32-bit word. */
static void
iwifi_split_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	/* The low byte comes first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/* Maps the result of a command transaction to the coordinator's. */
static int
iwifi_split_command_result(
	int result)
{
	/* A command success is a run success. */
	if (result == INTEL_WIFI_COMMAND_OK)
		return INTEL_WIFI_BOOT_SPLIT_OK;

	/* A command timeout is a run timeout. */
	if (result == INTEL_WIFI_COMMAND_TIMEOUT)
		return INTEL_WIFI_BOOT_SPLIT_TIMEOUT;

	/* A malformed, failed, repeated or misplaced answer is a protocol failure. */
	if (result == INTEL_WIFI_COMMAND_MALFORMED ||
	    result == INTEL_WIFI_COMMAND_FIRMWARE_FAILED ||
	    result == INTEL_WIFI_COMMAND_VERSION_MISMATCH ||
	    result == INTEL_WIFI_COMMAND_DUPLICATE ||
	    result == INTEL_WIFI_COMMAND_OUT_OF_ORDER ||
	    result == INTEL_WIFI_COMMAND_BUFFER_TOO_SMALL) {
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Any other outcome is a command failure. */
	return INTEL_WIFI_BOOT_SPLIT_COMMAND;
}

/*
 * Reads the secure-boot status of both CPUs, which tells how far the image
 * verification went; a failed read leaves the words unrecorded.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (iwl_mvm_load_ucode_wait_alive, the SecBoot status of the 8000 family).
 */
static void
iwifi_split_cpu_status(
	struct intel_wifi_trans_gen1 *gen1,
	uint32_t *words,
	uint8_t *valid)
{
	uint32_t first;
	uint32_t second;
	int result;
	int release_result;

	/* Holds the device awake for the reads. */
	first = 0U;
	second = 0U;
	result = drv_intel_wifi_mmio_wake_hold(gen1->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return;

	/* Reads both words and lets the device sleep again. */
	result = drv_intel_wifi_mmio_prph_read32(gen1->mmio, INTEL_WIFI_GEN1_PRPH_CPU1_STATUS, &first);
	if (result == INTEL_WIFI_MMIO_OK)
		result = drv_intel_wifi_mmio_prph_read32(gen1->mmio, INTEL_WIFI_GEN1_PRPH_CPU2_STATUS, &second);
	release_result = drv_intel_wifi_mmio_wake_release(gen1->mmio);

	/* Records the words only when every step succeeded. */
	if (result == INTEL_WIFI_MMIO_OK && release_result == INTEL_WIFI_MMIO_OK) {
		words[0] = first;
		words[1] = second;
		*valid = 1U;
	}
}

/*
 * Drains the interrupt, stops and resets the device, turns bus mastering off
 * and releases the boot memory and the file.  Each step runs only once the
 * one before it succeeded, so memory the device may still reach is kept.
 */
static int
iwifi_split_stop(
	struct intel_wifi_boot_split *split)
{
	struct intel_wifi_trans_gen1 *gen1;
	int result;

	/* Finds the transport. */
	gen1 = drv_intel_wifi_trans_gen1_of(split->trans);
	result = INTEL_WIFI_BOOT_SPLIT_OK;

	/* Drains and frees the interrupt; bus mastering stays on. */
	if (split->interrupt_bound) {
		/* The handler is gone once the drain succeeded. */
		result = split->ops->interrupt_drain(split->argument);
		if (result != 0) {
			iwifi_split_fail(split, &result, INTEL_WIFI_BOOT_SPLIT_STOP_REQUIRED, INTEL_WIFI_BOOT_SPLIT_STEP_STOP);
			return result;
		}
		split->interrupt_bound = 0U;
	}

	/* Stops and resets a device the run started. */
	if (split->hardware_touched) {
		/* The device no longer reaches the memory once the stop succeeded. */
		result = INTEL_WIFI_TRANS_INVALID;
		if (gen1 != NULL)
			result = drv_intel_wifi_trans_gen1_stop_device(gen1);
		if (result != INTEL_WIFI_TRANS_OK) {
			iwifi_split_fail(split, &result, INTEL_WIFI_BOOT_SPLIT_STOP_REQUIRED, INTEL_WIFI_BOOT_SPLIT_STEP_STOP);
			return result;
		}
	}

	/*
	 * Empties the command queue of a run that sent commands: the reset made
	 * every command still in it unobservable, and the next run's start
	 * requires an empty queue.
	 */
	if (split->commands_started && gen1 != NULL) {
		/* Stops taking commands, then empties the queue and takes the note. */
		(void)drv_intel_wifi_trans_gen1_quiesce(gen1);
		result = drv_intel_wifi_trans_gen1_command_after_device_reset(gen1);
		if (result == INTEL_WIFI_TRANS_OK)
			result = drv_intel_wifi_trans_gen1_command_reset_take(gen1);
		if (result != INTEL_WIFI_TRANS_OK) {
			iwifi_split_fail(split, &result, INTEL_WIFI_BOOT_SPLIT_STOP_REQUIRED, INTEL_WIFI_BOOT_SPLIT_STEP_STOP);
			return result;
		}
		split->commands_started = 0U;
	}

	/* Turns bus mastering off once the device is stopped. */
	if (split->hardware_touched) {
		/* Turns bus mastering off after the reset. */
		result = split->ops->bus_master_disable(split->argument);
		if (result != 0) {
			iwifi_split_fail(split, &result, INTEL_WIFI_BOOT_SPLIT_STOP_REQUIRED, INTEL_WIFI_BOOT_SPLIT_STEP_STOP);
			return result;
		}
		split->hardware_touched = 0U;
	}

	/* Releases the boot memory the device can no longer reach. */
	if (split->dma_prepared) {
		drv_intel_wifi_gen1_dma_release(&split->dma);
		split->dma_prepared = 0U;
	}
	if (gen1 != NULL && gen1->dma == &split->dma)
		gen1->dma = NULL;

	/* Releases the firmware file. */
	iwifi_split_files_release(split);

	/* Succeeded: nothing of the run is held. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/* Releases a loaded firmware file. */
static void
iwifi_split_files_release(
	struct intel_wifi_boot_split *split)
{
	/* Nothing is loaded. */
	if (!split->files_loaded)
		return;

	/* Frees the file's buffers. */
	drv_intel_wifi_firmware_files_release(&split->files);
	split->files_loaded = 0U;
}

/*
 * Sets the result of a failure and records its step, unless an earlier step
 * of the run already failed.
 */
static void
iwifi_split_fail(
	struct intel_wifi_boot_split *split,
	int *result,
	int failure,
	uint8_t step)
{
	/* Keeps the first failed step for the log. */
	*result = failure;
	if (split->failed_step == INTEL_WIFI_BOOT_SPLIT_STEP_NONE)
		split->failed_step = step;
}

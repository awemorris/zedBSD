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
 * ALIVE is awaited the same way.  The runtime image is then configured, one
 * command at a time: its paging memory, the shared-memory query, the
 * smart-FIFO state, the valid antennas, the kept PHY database, its PHY
 * configuration, coexistence, the platform, dynamic queue allocation, the
 * auxiliary station, the thermal, latency and power settings, the country
 * and the scan setup.  The configured image is then handed to the
 * controller running.  A check may run one passive scan on it: its pass
 * reports and the frames received during it are counted until it completes.
 * The stop, after a failed step or when the controller ends the image, runs
 * in the order the newer families' first boot uses: the interrupt drained,
 * the device stopped and reset, bus mastering off, and only then the boot
 * memory released.
 */

#include "intel-wifi-boot-split.h"
#include "intel-wifi-assoc-legacy.h"
#include "intel-wifi-gen1-regs.h"
#include "intel-wifi-mmio.h"
#include "intel-wifi-paging.h"
#include "intel-wifi-scan.h"
#include "intel-wifi-trans-gen1.h"
#include <drivers/kapi/kcrt.h>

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
static int iwifi_split_command(struct intel_wifi_boot_split *split, uint8_t group, uint8_t opcode, const void *payload, size_t length, size_t minimum, size_t maximum, uint8_t *response, size_t capacity, size_t *response_length);
static int iwifi_split_send_phy_config(struct intel_wifi_boot_split *split, unsigned image, uint32_t *sent, uint32_t *answer);
static int iwifi_split_configure_runtime(struct intel_wifi_boot_split *split, struct intel_wifi_trans_gen1 *gen1);
static int iwifi_split_paging(struct intel_wifi_boot_split *split);
static int iwifi_split_shared_memory(struct intel_wifi_boot_split *split);
static int iwifi_split_smart_fifo(struct intel_wifi_boot_split *split);
static int iwifi_split_send_phydb(struct intel_wifi_boot_split *split);
static int iwifi_split_send_phydb_section(struct intel_wifi_boot_split *split, uint16_t type, uint16_t group);
static int iwifi_split_dqa(struct intel_wifi_boot_split *split);
static int iwifi_split_has_bit(const uint32_t *words, size_t count, unsigned bit);
static int iwifi_split_send_fixed(struct intel_wifi_boot_split *split, uint8_t group, uint8_t opcode, const uint8_t *payload, size_t length, uint8_t step);
static int iwifi_split_coexistence(struct intel_wifi_boot_split *split);
static int iwifi_split_platform(struct intel_wifi_boot_split *split);
static int iwifi_split_aux_station(struct intel_wifi_boot_split *split, struct intel_wifi_trans_gen1 *gen1);
static int iwifi_split_device_settings(struct intel_wifi_boot_split *split);
static int iwifi_split_country(struct intel_wifi_boot_split *split);
static int iwifi_split_scan_config(struct intel_wifi_boot_split *split);
static int iwifi_split_check_scan(struct intel_wifi_boot_split *split);
static int iwifi_split_check_scan_wait(struct intel_wifi_boot_split *split, uint64_t start);
static void iwifi_split_put_le16(uint8_t *bytes, uint16_t value);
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

	/* Keeps a running coordinator and one that still owes a stop. */
	if (split->state == INTEL_WIFI_BOOT_SPLIT_STATE_RUNNING ||
	    split->state == INTEL_WIFI_BOOT_SPLIT_STATE_STOP_REQUIRED) {
		return INTEL_WIFI_BOOT_SPLIT_INVALID;
	}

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
 * brings the runtime image up to its ALIVE, configures it and leaves it
 * running.
 *
 * The run takes the next epoch, so a later run never shares an epoch with an
 * earlier one.  A failed step after the power-up is followed by the stop; a
 * failed stop replaces the step's result.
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

	/* Gives the runtime image its memory, calibration and configuration. */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK)
		result = iwifi_split_configure_runtime(split, gen1);

	/*
	 * Hands the configured runtime image over running.  Both images are in
	 * the device and the paged part in the paging memory, so the file is
	 * released; the boot memory stays until the stop.
	 */
	if (result == INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_files_release(split);
		split->state = INTEL_WIFI_BOOT_SPLIT_STATE_RUNNING;
		split->last_error = INTEL_WIFI_BOOT_SPLIT_OK;
		return INTEL_WIFI_BOOT_SPLIT_OK;
	}

	/* Stops the device and releases what the failed run held. */
	stop_result = iwifi_split_stop(split);
	if (stop_result != INTEL_WIFI_BOOT_SPLIT_OK) {
		split->state = INTEL_WIFI_BOOT_SPLIT_STATE_STOP_REQUIRED;
		split->last_error = (uint8_t)stop_result;
		return stop_result;
	}

	/* Reports the failure of the step. */
	split->state = INTEL_WIFI_BOOT_SPLIT_STATE_DONE;
	split->last_error = (uint8_t)result;
	return result;
}

/*
 * Runs one passive scan on the running runtime image and counts what it
 * reports.
 */
int
drv_intel_wifi_boot_split_check_scan(
	struct intel_wifi_boot_split *split)
{
	int result;

	/* Refuses a coordinator whose runtime image does not run. */
	if (split == NULL || split->state != INTEL_WIFI_BOOT_SPLIT_STATE_RUNNING)
		return INTEL_WIFI_BOOT_SPLIT_INVALID;

	/* Scans; a failure leaves the image running for the stop. */
	result = iwifi_split_check_scan(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		split->last_error = (uint8_t)result;
	return result;
}

/*
 * Stops the running runtime image, or retries the stop a failed run or an
 * earlier stop owes.
 */
int
drv_intel_wifi_boot_split_stop(
	struct intel_wifi_boot_split *split)
{
	int result;

	/* Refuses a missing coordinator. */
	if (split == NULL)
		return INTEL_WIFI_BOOT_SPLIT_INVALID;

	/* Nothing runs and nothing is owed. */
	if (split->state != INTEL_WIFI_BOOT_SPLIT_STATE_RUNNING &&
	    split->state != INTEL_WIFI_BOOT_SPLIT_STATE_STOP_REQUIRED) {
		return INTEL_WIFI_BOOT_SPLIT_OK;
	}

	/* Stops the device; a failure keeps the memory and owes the stop. */
	result = iwifi_split_stop(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		split->state = INTEL_WIFI_BOOT_SPLIT_STATE_STOP_REQUIRED;
		split->last_error = (uint8_t)result;
		return result;
	}

	/* Succeeded: the device is stopped and the memory released. */
	split->state = INTEL_WIFI_BOOT_SPLIT_STATE_DONE;
	return INTEL_WIFI_BOOT_SPLIT_OK;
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
	split->paging_flags = 0U;
	split->paging_blocks = 0U;
	split->smem_length = 0U;
	split->phydb_commands = 0U;
	split->runtime_phy_config_sent = 0U;
	split->runtime_phy_config_answer = 0U;
	split->sf_result = INTEL_WIFI_COMMAND_OK;
	split->command_result = INTEL_WIFI_COMMAND_OK;
	split->runtime_configured = 0U;
	split->runtime_sent = 0U;
	split->aux_station_status = 0U;
	split->aux_queue_start = 0U;
	kern_memset(&split->mcc, 0, sizeof(split->mcc));
	split->mcc_valid = 0U;
	split->mcc_result = INTEL_WIFI_RUNTIME_OK;
	split->mcc_source = 0U;
	split->scan_config_length = 0U;
	split->scan_config_channels = 0U;
	split->scan_request_length = 0U;
	split->scan_profile_channels = 0U;
	split->scan_passes = 0U;
	split->scan_channels = 0U;
	split->scan_rx_phy = 0U;
	split->scan_rx_frames = 0U;
	split->scan_other = 0U;
	split->scan_elapsed_us = 0U;
	split->scan_result = INTEL_WIFI_SCAN_OK;
	split->scan_status = 0U;
	split->scan_ebs_status = 0U;
	split->scan_last_channel = 0U;
	split->scan_done = 0U;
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
					     INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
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
 * Sends one command of a group and waits for its answer, passing over the
 * notifications that arrive meanwhile.  The raw result of the command layer
 * is kept in command_result.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-trans.c and pcie/gen1_2/tx.c (iwl_trans_send_cmd and
 * iwl_pcie_send_hcmd_sync: one synchronous command waits for its answer).
 */
static int
iwifi_split_command(
	struct intel_wifi_boot_split *split,
	uint8_t group,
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
	request.command.group = group;
	request.command.version = 0U;
	request.payload = payload;
	request.payload_length = length;
	request.response_version = 0U;
	request.minimum_response_length = minimum;
	request.maximum_response_length = maximum;

	/* Fixes the answer's deadline. */
	split->command_result = INTEL_WIFI_COMMAND_OK;
	result = split->ops->clock_us(split->argument, &now);
	if (result != 0)
		return INTEL_WIFI_BOOT_SPLIT_IO;
	deadline = now + INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US;

	/* Submits the command. */
	result = drv_intel_wifi_command_submit(&split->commands, &request, now, INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US, &handle);
	split->command_result = (uint8_t)result;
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
		split->command_result = (uint8_t)result;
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
	struct intel_wifi_protocol_command_table table;
	struct intel_wifi_protocol_command_version version;
	uint8_t payload[INTEL_WIFI_BOOT_SPLIT_TX_ANT_SIZE];
	size_t answer_length;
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
				     INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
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

	/* Sends the PHY configuration, which starts the calibration. */
	result = iwifi_split_send_phy_config(split,
					     INTEL_WIFI_FIRMWARE_IMAGE_INIT,
					     &split->phy_config_sent,
					     &split->phy_config_answer);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_PHY_CONFIG);
		return result;
	}

	/* Keeps the results until the initialization is complete. */
	result = iwifi_split_wait_init_complete(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Succeeded: the calibration results are kept. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Sends the PHY configuration to the running image: the file's PHY
 * configuration word with its antenna fields narrowed to the valid antennas,
 * and the calibration triggers of the image (an index of the file's
 * calibration records).  *sent is the word sent and *answer the length of
 * the answer.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (iwl_send_phy_cfg_cmd: the configuration word of iwl_mvm_get_phy_config
 * and the default calibration triggers of the current image).
 */
static int
iwifi_split_send_phy_config(
	struct intel_wifi_boot_split *split,
	unsigned image,
	uint32_t *sent,
	uint32_t *answer)
{
	const struct intel_wifi_firmware_manifest *manifest;
	const struct intel_wifi_firmware_calibration *calibration;
	uint8_t payload[INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_SIZE];
	size_t answer_length;
	uint32_t chains;
	uint32_t phy_config;
	uint32_t flow;
	uint32_t event;
	int result;

	/*
	 * Narrows the file's PHY configuration word to the valid antennas and
	 * takes the image's calibration triggers.
	 */
	manifest = &split->files.ucode_manifest;
	chains = (uint32_t)split->nvm.nvm.tx_chain_mask << IWIFI_SPLIT_PHY_TX_SHIFT |
		 (uint32_t)split->nvm.nvm.rx_chain_mask << IWIFI_SPLIT_PHY_RX_SHIFT;
	phy_config = manifest->radio_profile & (~IWIFI_SPLIT_PHY_CHAINS | chains);
	calibration = &manifest->calibration[image];
	flow = 0U;
	event = 0U;
	if (calibration->present) {
		flow = calibration->flow_trigger;
		event = calibration->event_trigger;
	}
	*sent = phy_config;

	/* Writes the word, then the flow and the event triggers. */
	iwifi_split_put_le32(payload, phy_config);
	iwifi_split_put_le32(payload + 4U, flow);
	iwifi_split_put_le32(payload + 8U, event);

	/* Sends the configuration and waits for its answer. */
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
				     INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_OPCODE,
				     payload,
				     INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_SIZE,
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Succeeded: the image took the configuration. */
	*answer = (uint32_t)answer_length;
	return INTEL_WIFI_BOOT_SPLIT_OK;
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

/*
 * Configures the running runtime image, one command at a time: its paging
 * memory, the shared-memory query, the smart-FIFO state, the valid antennas,
 * the kept PHY database, its PHY configuration, coexistence, the platform,
 * dynamic queue allocation, the auxiliary station, and the thermal, latency
 * and power settings.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (iwl_mvm_load_rt_fw: the paging right after the runtime ALIVE; iwl_mvm_up:
 * the shared memory, the smart FIFO, the antennas, the PHY database and the
 * PHY configuration of a two-image device, coexistence, the platform, the
 * queue allocation, the auxiliary station of the older station interface,
 * the temperature, latency tolerance and device power, in that order).
 */
static int
iwifi_split_configure_runtime(
	struct intel_wifi_boot_split *split,
	struct intel_wifi_trans_gen1 *gen1)
{
	uint8_t payload[INTEL_WIFI_BOOT_SPLIT_TX_ANT_SIZE];
	size_t answer_length;
	int result;

	/* Binds a new one-command-at-a-time transaction to the emptied queue. */
	result = drv_intel_wifi_command_transaction_init(&split->commands, split->trans, 1U, split->generation);
	if (result != INTEL_WIFI_COMMAND_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_RT_COMMANDS;
		return INTEL_WIFI_BOOT_SPLIT_COMMAND;
	}
	split->commands_started = 1U;

	/* Hands the image its paged part. */
	result = iwifi_split_paging(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Asks for the shared-memory layout. */
	result = iwifi_split_shared_memory(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Tells the smart-FIFO state. */
	result = iwifi_split_smart_fifo(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Tells the valid transmit antennas again. */
	iwifi_split_put_le32(payload, split->tx_ant_sent);
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
				     INTEL_WIFI_BOOT_SPLIT_TX_ANT_OPCODE,
				     payload,
				     INTEL_WIFI_BOOT_SPLIT_TX_ANT_SIZE,
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_RT_TX_ANT);
		return result;
	}

	/* Hands back the calibration results. */
	result = iwifi_split_send_phydb(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Sends the PHY configuration with the runtime image's triggers. */
	result = iwifi_split_send_phy_config(split,
					     INTEL_WIFI_FIRMWARE_IMAGE_RUNTIME,
					     &split->runtime_phy_config_sent,
					     &split->runtime_phy_config_answer);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_RT_PHY_CONFIG);
		return result;
	}

	/* Tells the coexistence and the platform settings. */
	result = iwifi_split_coexistence(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;
	result = iwifi_split_platform(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Switches the image to dynamic queue allocation. */
	result = iwifi_split_dqa(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Adds the auxiliary station with its queue. */
	result = iwifi_split_aux_station(split, gen1);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Tells the thermal, latency and power settings. */
	result = iwifi_split_device_settings(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Asks for the current country, then sets the scanner up. */
	result = iwifi_split_country(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;
	result = iwifi_split_scan_config(split);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Succeeded: every command of the first configuration was answered. */
	split->runtime_configured = 1U;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Allocates the paging blocks of an image that pages, copies its paged part
 * into them and tells the image where they are.  An image without a paging
 * record pages nothing.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/
 * paging.c (iwl_init_paging: only a paging record of the image makes the
 * driver page, the memory is allocated and filled before the command).
 */
static int
iwifi_split_paging(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_firmware_manifest *manifest;
	struct intel_wifi_paging_layout layout;
	uint8_t command[INTEL_WIFI_PAGING_COMMAND_SIZE];
	size_t answer_length;
	int result;

	/* An image that pages nothing needs no command. */
	manifest = &split->files.ucode_manifest;
	if (!split->api.uses_paging)
		return INTEL_WIFI_BOOT_SPLIT_OK;

	/* Finds the paged part of the runtime image. */
	result = drv_intel_wifi_paging_layout(manifest->runtime,
					      manifest->runtime_count,
					      split->files.ucode_size,
					      manifest->paging_size,
					      &layout);
	if (result != INTEL_WIFI_PAGING_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_PAGING;
		return INTEL_WIFI_BOOT_SPLIT_FIRMWARE;
	}

	/* Allocates the blocks; they stay with the boot memory. */
	result = drv_intel_wifi_gen1_dma_paging_allocate(&split->dma, manifest->paging_size);
	if (result != INTEL_WIFI_TRANS_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_PAGING;
		return INTEL_WIFI_BOOT_SPLIT_DMA;
	}

	/* Copies the paged part and encodes the command. */
	result = drv_intel_wifi_paging_fill(&split->dma, split->files.ucode_bytes, &layout);
	if (result == INTEL_WIFI_PAGING_OK)
		result = drv_intel_wifi_paging_encode(&split->dma, command);
	if (result != INTEL_WIFI_PAGING_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_PAGING;
		return INTEL_WIFI_BOOT_SPLIT_DMA;
	}
	split->paging_flags = (uint32_t)command[0] | (uint32_t)command[1] << 8 |
			      (uint32_t)command[2] << 16 | (uint32_t)command[3] << 24;
	split->paging_blocks = layout.blocks;

	/* Tells the image where its pages are. */
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_PAGING_COMMAND_GROUP,
				     INTEL_WIFI_PAGING_COMMAND_OPCODE,
				     command,
				     sizeof(command),
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_PAGING);
		return result;
	}

	/* Succeeded: the image pages from host memory. */
	split->runtime_sent |= INTEL_WIFI_BOOT_SPLIT_SENT_PAGING;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Asks the image for its shared-memory layout and keeps the answer for the
 * log.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/
 * smem.c (iwl_get_shared_mem_conf: the system-group query when the image
 * has the extended query, else the classic one).
 */
static int
iwifi_split_shared_memory(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_firmware_manifest *manifest;
	size_t answer_length;
	uint8_t group;
	uint8_t opcode;
	int extended;
	int result;

	/* Chooses the query the image knows. */
	manifest = &split->files.ucode_manifest;
	group = INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC;
	opcode = INTEL_WIFI_BOOT_SPLIT_SMEM_CLASSIC_OPCODE;
	extended = iwifi_split_has_bit(manifest->capabilities, 5U, INTEL_WIFI_BOOT_SPLIT_CAPA_EXTENDED_SMEM);
	if (extended) {
		group = INTEL_WIFI_BOOT_SPLIT_SMEM_GROUP;
		opcode = INTEL_WIFI_BOOT_SPLIT_SMEM_OPCODE;
	}

	/* Sends the query, which has no payload, and keeps the answer. */
	answer_length = 0U;
	result = iwifi_split_command(split,
				     group,
				     opcode,
				     NULL,
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_SMEM_MIN,
				     INTEL_WIFI_BOOT_SPLIT_SMEM_MAX,
				     split->smem_answer,
				     sizeof(split->smem_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_SHARED_MEMORY);
		return result;
	}

	/* Succeeded: the layout is kept for the log. */
	split->smem_length = (uint32_t)answer_length;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Tells the image the smart-FIFO state of a device with no bound interface.
 * An image that runs the smart FIFO itself needs no command; a rejection by
 * the firmware is kept in sf_result and passed over.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/sf.c
 * (iwl_mvm_sf_update and iwl_mvm_sf_config: no active interface is the
 * initial-off state) and mvm/fw.c (iwl_mvm_up: a failure is only logged).
 */
static int
iwifi_split_smart_fifo(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_firmware_manifest *manifest;
	uint8_t *bytes;
	size_t length;
	size_t answer_length;
	int offload;
	int result;

	/* An image that runs the smart FIFO itself needs no command. */
	manifest = &split->files.ucode_manifest;
	offload = iwifi_split_has_bit(manifest->api_changes, 4U, INTEL_WIFI_ASSOC_LEGACY_API_SMART_FIFO_OFFLOAD);
	if (offload)
		return INTEL_WIFI_BOOT_SPLIT_OK;

	/* Writes the initial-off state of no bound interface. */
	bytes = split->command_bytes;
	length = 0U;
	result = drv_intel_wifi_assoc_legacy_smart_fifo_encode(0U, bytes, sizeof(split->command_bytes), &length);
	if (result != INTEL_WIFI_ASSOC_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_SMART_FIFO);
		return INTEL_WIFI_BOOT_SPLIT_INVALID;
	}

	/* Sends the configuration. */
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
				     INTEL_WIFI_ASSOC_LEGACY_SMART_FIFO_OPCODE,
				     bytes,
				     length,
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	split->sf_result = split->command_result;

	/* A rejection by the firmware leaves the queue usable and is passed over. */
	if (result != INTEL_WIFI_BOOT_SPLIT_OK &&
	    split->command_result != INTEL_WIFI_COMMAND_FIRMWARE_FAILED) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_SMART_FIFO);
		return result;
	}

	/* Succeeded: the image knows the state, or refused it harmlessly. */
	split->runtime_sent |= INTEL_WIFI_BOOT_SPLIT_SENT_SMART_FIFO;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Hands every kept PHY database section back to the runtime image: the
 * configuration and the all-channel sections, which must be kept, then every
 * kept predistortion group and every kept transmit-power group in order.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/
 * iwl-phy-db.c (iwl_send_phy_db_data and
 * iwl_phy_db_send_all_channel_groups: empty groups are skipped).
 */
static int
iwifi_split_send_phydb(
	struct intel_wifi_boot_split *split)
{
	uint16_t group;
	int result;

	/* Requires the two sections without a group. */
	if (!split->phydb.cfg.present || !split->phydb.nch.present) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_PHY_DB_SEND;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Sends the configuration and the all-channel sections. */
	result = iwifi_split_send_phydb_section(split, INTEL_WIFI_PHYDB_TYPE_CFG, 0U);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;
	result = iwifi_split_send_phydb_section(split, INTEL_WIFI_PHYDB_TYPE_CALIB_NCH, 0U);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Sends the kept predistortion groups. */
	for (group = 0U; group < split->phydb.papd_count; group++) {
		/* A group that was not reported, or is empty, is skipped. */
		if (!split->phydb.papd[group].present || split->phydb.papd[group].size == 0U)
			continue;
		result = iwifi_split_send_phydb_section(split, INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_PAPD, group);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK)
			return result;
	}

	/* Sends the kept transmit-power groups. */
	for (group = 0U; group < split->phydb.txp_count; group++) {
		/* A group that was not reported, or is empty, is skipped. */
		if (!split->phydb.txp[group].present || split->phydb.txp[group].size == 0U)
			continue;
		result = iwifi_split_send_phydb_section(split, INTEL_WIFI_PHYDB_TYPE_CALIB_CHG_TXP, group);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK)
			return result;
	}

	/* Succeeded: the runtime image has the calibration results. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/* Sends one kept PHY database section and waits for its answer. */
static int
iwifi_split_send_phydb_section(
	struct intel_wifi_boot_split *split,
	uint16_t type,
	uint16_t group)
{
	size_t length;
	size_t answer_length;
	int result;

	/* Encodes the section's command. */
	length = 0U;
	result = drv_intel_wifi_phydb_command(&split->phydb, type, group, split->command_bytes,
					      sizeof(split->command_bytes), &length);
	if (result != INTEL_WIFI_PHYDB_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_PHY_DB_SEND;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Sends it. */
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
				     INTEL_WIFI_PHYDB_COMMAND_OPCODE,
				     split->command_bytes,
				     length,
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_PHY_DB_SEND);
		return result;
	}

	/* Succeeded: one more section was handed back. */
	split->phydb_commands++;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Switches an image that supports it to dynamic queue allocation, with the
 * command queue reserved.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (iwl_mvm_send_dqa_cmd and iwl_mvm_up: sent when the image has the
 * capability).
 */
static int
iwifi_split_dqa(
	struct intel_wifi_boot_split *split)
{
	uint8_t payload[INTEL_WIFI_BOOT_SPLIT_DQA_SIZE];
	size_t answer_length;
	int result;

	/* An image without the capability keeps its static queues. */
	if (!split->api.send_dqa_enable)
		return INTEL_WIFI_BOOT_SPLIT_OK;

	/* Sends the command queue, queue 0. */
	iwifi_split_put_le32(payload, INTEL_WIFI_GEN1_COMMAND_QUEUE);
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_BOOT_SPLIT_DQA_GROUP,
				     INTEL_WIFI_BOOT_SPLIT_DQA_OPCODE,
				     payload,
				     sizeof(payload),
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_DQA);
		return result;
	}

	/* Succeeded: the image allocates its queues dynamically. */
	split->runtime_sent |= INTEL_WIFI_BOOT_SPLIT_SENT_DQA;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Tells the image the coexistence with Bluetooth: the firmware shares the
 * antenna, with the multi-priority table when the image supports it.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * coex.c (iwl_mvm_send_bt_init_conf without a forced antenna mode).
 */
static int
iwifi_split_coexistence(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_firmware_manifest *manifest;
	uint8_t payload[INTEL_WIFI_BOOT_SPLIT_BT_SIZE];
	uint32_t modules;
	int mplut;
	int result;

	/* Chooses the modules; the table only when the image has it. */
	manifest = &split->files.ucode_manifest;
	modules = INTEL_WIFI_BOOT_SPLIT_BT_SYNC2SCO | INTEL_WIFI_BOOT_SPLIT_BT_HIGH_BAND;
	mplut = iwifi_split_has_bit(manifest->capabilities, 5U, INTEL_WIFI_BOOT_SPLIT_CAPA_MPLUT);
	if (mplut)
		modules |= INTEL_WIFI_BOOT_SPLIT_BT_MPLUT;

	/* Sends the mode and the modules. */
	iwifi_split_put_le32(payload, INTEL_WIFI_BOOT_SPLIT_BT_MODE);
	iwifi_split_put_le32(payload + 4U, modules);
	result = iwifi_split_send_fixed(split,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
					INTEL_WIFI_BOOT_SPLIT_BT_OPCODE,
					payload,
					sizeof(payload),
					INTEL_WIFI_BOOT_SPLIT_STEP_BT);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Succeeded: the image knows the coexistence. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Tells an image that asks for it the platform it runs on: discrete or
 * integrated, the low-latency crystal and the crystal's start-up latency of
 * the device row.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/
 * init.c (iwl_set_soc_latency: the discrete flag for a module that is not
 * integrated, the latency-tolerance delay of an integrated one, the
 * low-latency flag when the scan request is of the second layout or later).
 */
static int
iwifi_split_platform(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_device *device;
	uint8_t payload[INTEL_WIFI_BOOT_SPLIT_SOC_SIZE];
	uint32_t flags;
	int result;

	/* An image without the capability takes no platform settings. */
	if (!split->api.send_soc_config)
		return INTEL_WIFI_BOOT_SPLIT_OK;

	/* Builds the flags from the device row. */
	device = split->device;
	flags = 0U;
	if (!device->integrated)
		flags |= INTEL_WIFI_BOOT_SPLIT_SOC_DISCRETE;
	if (device->integrated && device->ltr_delay != 0U)
		flags |= (uint32_t)device->ltr_delay << INTEL_WIFI_BOOT_SPLIT_SOC_LTR_SHIFT;
	if (device->low_latency_xtal && split->api.scan_request_layout >= 2U)
		flags |= INTEL_WIFI_BOOT_SPLIT_SOC_LOW_LATENCY;

	/* Sends the flags and the crystal's latency. */
	iwifi_split_put_le32(payload, flags);
	iwifi_split_put_le32(payload + 4U, device->xtal_latency_us);
	result = iwifi_split_send_fixed(split,
					INTEL_WIFI_BOOT_SPLIT_SOC_GROUP,
					INTEL_WIFI_BOOT_SPLIT_SOC_OPCODE,
					payload,
					sizeof(payload),
					INTEL_WIFI_BOOT_SPLIT_STEP_SOC);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Succeeded: the image knows its platform. */
	split->runtime_sent |= INTEL_WIFI_BOOT_SPLIT_SENT_SOC;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Adds the auxiliary station that scanning uses: its queue is started on the
 * transport and set up in the firmware first, then the station is added with
 * that queue.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_add_aux_sta, iwl_mvm_add_int_sta_with_queue,
 * iwl_mvm_enable_aux_snif_queue, iwl_mvm_enable_txq and
 * iwl_mvm_add_int_sta_common: the queue before the station, the queue's
 * start as the scheduler's sequence number, every TID barred).
 */
static int
iwifi_split_aux_station(
	struct intel_wifi_boot_split *split,
	struct intel_wifi_trans_gen1 *gen1)
{
	struct intel_wifi_assoc_legacy_station station;
	struct intel_wifi_assoc_legacy_queue queue;
	uint8_t *bytes;
	size_t answer_length;
	size_t length;
	uint16_t start;
	int result;

	/* Starts the auxiliary queue on the transport. */
	start = 0U;
	result = drv_intel_wifi_trans_gen1_txq_enable(gen1, INTEL_WIFI_BOOT_SPLIT_AUX_QUEUE, 0U, &start);
	if (result != INTEL_WIFI_TRANS_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_AUX_QUEUE;
		return INTEL_WIFI_BOOT_SPLIT_TRANSPORT;
	}
	split->aux_queue_start = start;

	/* Encodes the queue's setup in the firmware's scheduler. */
	bytes = split->command_bytes;
	kern_memset(&queue, 0, sizeof(queue));
	queue.queue = INTEL_WIFI_BOOT_SPLIT_AUX_QUEUE;
	queue.station_id = INTEL_WIFI_BOOT_SPLIT_AUX_STATION;
	queue.tid = INTEL_WIFI_BOOT_SPLIT_AUX_TID;
	queue.enable = 1U;
	queue.fifo = INTEL_WIFI_BOOT_SPLIT_AUX_FIFO;
	queue.window = INTEL_WIFI_BOOT_SPLIT_AUX_WINDOW;
	queue.ssn = start;
	length = 0U;
	result = drv_intel_wifi_assoc_legacy_queue_encode(&queue,
							  bytes,
							  sizeof(split->command_bytes),
							  &length);
	if (result != INTEL_WIFI_ASSOC_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_AUX_QUEUE;
		return INTEL_WIFI_BOOT_SPLIT_INVALID;
	}

	/* Sets the queue up. */
	result = iwifi_split_send_fixed(split,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
					INTEL_WIFI_ASSOC_LEGACY_QUEUE_OPCODE,
					bytes,
					length,
					INTEL_WIFI_BOOT_SPLIT_STEP_AUX_QUEUE);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/*
	 * Encodes the station: every TID barred, the auxiliary MAC index, the
	 * station number and type, and the queue's mask.
	 */
	kern_memset(&station, 0, sizeof(station));
	station.station_id = INTEL_WIFI_BOOT_SPLIT_AUX_STATION;
	station.mac_id = INTEL_WIFI_ASSOC_LEGACY_AUX_MAC_ID;
	station.station_type = INTEL_WIFI_ASSOC_LEGACY_STA_TYPE_AUX;
	station.tid_disable_tx = 0xffffU;
	station.queue_mask = 1U << INTEL_WIFI_BOOT_SPLIT_AUX_QUEUE;
	length = 0U;
	result = drv_intel_wifi_assoc_legacy_station_encode(&station,
							    bytes,
							    sizeof(split->command_bytes),
							    &length);
	if (result != INTEL_WIFI_ASSOC_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_AUX_STATION;
		return INTEL_WIFI_BOOT_SPLIT_INVALID;
	}

	/* Adds the station; its answer carries a status word. */
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
				     INTEL_WIFI_ASSOC_LEGACY_STA_OPCODE,
				     bytes,
				     length,
				     INTEL_WIFI_ASSOC_LEGACY_STATUS_SIZE,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_AUX_STATION);
		return result;
	}

	/* Reads the status word of the answer. */
	result = drv_intel_wifi_assoc_legacy_status_decode(split->ack_answer,
							   answer_length,
							   &split->aux_station_status);
	if (result != INTEL_WIFI_ASSOC_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_AUX_STATION;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Refuses an addition the firmware did not report as a success. */
	if ((split->aux_station_status & INTEL_WIFI_ASSOC_LEGACY_STA_STATUS_MASK) !=
	    INTEL_WIFI_ASSOC_LEGACY_STA_SUCCESS) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_AUX_STATION;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Succeeded: scanning has its station. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Tells the thermal, latency and power settings: empty temperature
 * thresholds to an image that handles overheating itself, latency
 * tolerance when the link has it and the image does not set it itself, and
 * the device power command with power saving off.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (iwl_mvm_up and iwl_mvm_config_ltr), mvm/tt.c
 * (iwl_mvm_send_temp_report_ths_cmd without a thermal zone) and mvm/power.c
 * (iwl_mvm_power_update_device with the power-saving scheme off).
 */
static int
iwifi_split_device_settings(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_firmware_manifest *manifest;
	uint8_t *bytes;
	int thermal;
	int reporting;
	int self_ltr;
	int result;

	/* Hands the thermal shutdown to an image that can do it. */
	manifest = &split->files.ucode_manifest;
	bytes = split->command_bytes;
	thermal = iwifi_split_has_bit(manifest->capabilities, 5U, INTEL_WIFI_BOOT_SPLIT_CAPA_CT_KILL);
	reporting = iwifi_split_has_bit(manifest->capabilities, 5U, INTEL_WIFI_BOOT_SPLIT_CAPA_TEMP_REPORT);
	if (thermal && reporting) {
		/* Sends the empty thresholds. */
		kern_memset(bytes, 0, INTEL_WIFI_BOOT_SPLIT_TEMP_SIZE);
		result = iwifi_split_send_fixed(split,
						INTEL_WIFI_BOOT_SPLIT_TEMP_GROUP,
						INTEL_WIFI_BOOT_SPLIT_TEMP_OPCODE,
						bytes,
						INTEL_WIFI_BOOT_SPLIT_TEMP_SIZE,
						INTEL_WIFI_BOOT_SPLIT_STEP_TEMPERATURE);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK)
			return result;
		split->runtime_sent |= INTEL_WIFI_BOOT_SPLIT_SENT_TEMPERATURE;
	}

	/* Enables latency tolerance when the link has it. */
	self_ltr = iwifi_split_has_bit(manifest->capabilities, 5U, INTEL_WIFI_BOOT_SPLIT_CAPA_SELF_LTR);
	if (split->ltr_enabled && !self_ltr) {
		/* Sends the feature flag; the static values stay zero. */
		kern_memset(bytes, 0, INTEL_WIFI_BOOT_SPLIT_LTR_SIZE);
		iwifi_split_put_le32(bytes, INTEL_WIFI_BOOT_SPLIT_LTR_ENABLE);
		result = iwifi_split_send_fixed(split,
						INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
						INTEL_WIFI_BOOT_SPLIT_LTR_OPCODE,
						bytes,
						INTEL_WIFI_BOOT_SPLIT_LTR_SIZE,
						INTEL_WIFI_BOOT_SPLIT_STEP_LTR);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK)
			return result;
		split->runtime_sent |= INTEL_WIFI_BOOT_SPLIT_SENT_LTR;
	}

	/* Sends the device power command with power saving off. */
	kern_memset(bytes, 0, INTEL_WIFI_BOOT_SPLIT_POWER_SIZE);
	result = iwifi_split_send_fixed(split,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
					INTEL_WIFI_BOOT_SPLIT_POWER_OPCODE,
					bytes,
					INTEL_WIFI_BOOT_SPLIT_POWER_SIZE,
					INTEL_WIFI_BOOT_SPLIT_STEP_DEVICE_POWER);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;

	/* Succeeded: the device settings are told. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Asks the image for the current country when the NVM and the image both let
 * the firmware decide the regulatory domain, and keeps its answer: the
 * country code and the flags of every channel.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * fw.c (iwl_mvm_up: the country after the device power command),
 * mvm/nvm.c (iwl_mvm_init_mcc: only with the regulatory domain in the
 * firmware, the first update asks for "ZZ"), mvm/mac80211.c
 * (iwl_mvm_get_current_regdomain: the source that asks for the current
 * country when the image takes a country from Wi-Fi or several countries)
 * and mvm/mvm.h (iwl_mvm_is_lar_supported and
 * iwl_mvm_is_wifi_mcc_supported).  The country from the platform firmware
 * (ACPI) is not asked for.
 */
static int
iwifi_split_country(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_firmware_manifest *manifest;
	uint8_t *bytes;
	size_t answer_length;
	int wifi;
	int multiple;
	int result;

	/* Without the regulatory domain in the firmware, the NVM's channels stand. */
	if (!split->nvm.nvm.firmware_regulatory)
		return INTEL_WIFI_BOOT_SPLIT_OK;

	/* Chooses the source byte. */
	manifest = &split->files.ucode_manifest;
	wifi = iwifi_split_has_bit(manifest->api_changes, 4U, INTEL_WIFI_BOOT_SPLIT_API_WIFI_MCC);
	multiple = iwifi_split_has_bit(manifest->capabilities, 5U, INTEL_WIFI_BOOT_SPLIT_CAPA_MULTI_MCC);
	split->mcc_source = INTEL_WIFI_RUNTIME_COUNTRY_SOURCE_OLD;
	if (wifi || multiple)
		split->mcc_source = INTEL_WIFI_RUNTIME_COUNTRY_SOURCE_CURRENT;

	/* Asks for "ZZ", the current country. */
	bytes = split->command_bytes;
	kern_memset(bytes, 0, INTEL_WIFI_BOOT_SPLIT_MCC_SIZE);
	iwifi_split_put_le16(bytes, (uint16_t)('Z' << 8 | 'Z'));
	bytes[2] = split->mcc_source;
	answer_length = 0U;
	result = iwifi_split_command(split,
				     INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC,
				     INTEL_WIFI_BOOT_SPLIT_MCC_OPCODE,
				     bytes,
				     INTEL_WIFI_BOOT_SPLIT_MCC_SIZE,
				     INTEL_WIFI_RUNTIME_COUNTRY_LEGACY_HEADER,
				     INTEL_WIFI_BOOT_SPLIT_MCC_ANSWER_MAX,
				     split->mcc_answer,
				     sizeof(split->mcc_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_MCC);
		return result;
	}
	split->runtime_sent |= INTEL_WIFI_BOOT_SPLIT_SENT_MCC;

	/* Refuses an answer that is not a version 3 country answer. */
	result = drv_intel_wifi_runtime_mcc_decode_legacy(split->mcc_answer, answer_length, &split->mcc);
	split->mcc_result = (uint8_t)result;
	if (result != INTEL_WIFI_RUNTIME_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_MCC;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}

	/* Succeeded: the country and its channels are known. */
	split->mcc_valid = 1U;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Sets the scanner of an image that scans on its upper CPU up: the chains,
 * the auxiliary station, the station address and the channels.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * fw.c (iwl_mvm_up: the scan setup after the country, only with UMAC scan)
 * and mvm/scan.c (iwl_mvm_config_scan and iwl_mvm_legacy_config_scan: the
 * first version of the setup before the 22000 family, the valid antennas of
 * the NVM).
 */
static int
iwifi_split_scan_config(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_firmware_manifest *manifest;
	struct intel_wifi_scan_config_legacy config;
	size_t length;
	size_t channels;
	int result;

	/* An image that does not scan on its upper CPU takes no setup. */
	manifest = &split->files.ucode_manifest;
	if (!iwifi_split_has_bit(manifest->capabilities, 5U, INTEL_WIFI_BOOT_SPLIT_CAPA_UMAC_SCAN))
		return INTEL_WIFI_BOOT_SPLIT_OK;

	/* Builds the setup from the NVM and the auxiliary station. */
	kern_memset(&config, 0, sizeof(config));
	config.nvm = &split->nvm.nvm;
	kern_memcpy(config.station_address, split->nvm.address, sizeof(config.station_address));
	config.broadcast_station = INTEL_WIFI_BOOT_SPLIT_AUX_STATION;
	config.firmware_regulatory = split->nvm.nvm.firmware_regulatory ? 1U : 0U;
	config.tx_chains = split->nvm.nvm.tx_chain_mask;
	config.rx_chains = split->nvm.nvm.rx_chain_mask;
	config.channel_slots = split->api.scan_channel_slots;
	length = 0U;
	channels = 0U;
	result = drv_intel_wifi_scan_config_legacy_encode(&config,
							  split->command_bytes,
							  sizeof(split->command_bytes),
							  &length,
							  &channels);
	if (result != INTEL_WIFI_SCAN_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_SCAN_CONFIG;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}
	split->scan_config_length = (uint32_t)length;
	split->scan_config_channels = (uint32_t)channels;

	/* Sends the setup. */
	result = iwifi_split_send_fixed(split,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC_WIDE,
					INTEL_WIFI_BOOT_SPLIT_SCAN_CONFIG_OPCODE,
					split->command_bytes,
					length,
					INTEL_WIFI_BOOT_SPLIT_STEP_SCAN_CONFIG);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;
	split->runtime_sent |= INTEL_WIFI_BOOT_SPLIT_SENT_SCAN_CONFIG;

	/* Succeeded: the scanner is set up. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Runs one passive scan over the usable channels on the configured runtime
 * image and counts what it reports until the scan completes.  An image that
 * does not scan on its upper CPU is not checked.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * scan.c (iwl_mvm_reg_scan_start and iwl_mvm_scan_umac: a scan with no SSID
 * is passive, and lists the channels the regulatory domain allows).
 */
static int
iwifi_split_check_scan(
	struct intel_wifi_boot_split *split)
{
	const struct intel_wifi_runtime_mcc *mcc;
	struct intel_wifi_scan_profile profile;
	uint64_t start;
	size_t length;
	int result;

	/*
	 * An image that does not scan on its upper CPU is not checked; the file
	 * is released by now, so the capabilities are the kept copy's.
	 */
	if (!iwifi_split_has_bit(split->api.capability_words, 5U, INTEL_WIFI_BOOT_SPLIT_CAPA_UMAC_SCAN))
		return INTEL_WIFI_BOOT_SPLIT_OK;

	/* Lists the usable channels: the country answer's, or the NVM's. */
	mcc = NULL;
	if (split->mcc_valid)
		mcc = &split->mcc;
	result = drv_intel_wifi_scan_profile_from_nvm(&split->nvm.nvm, mcc, split->nvm.address, &profile);
	split->scan_result = (uint8_t)result;
	if (result != INTEL_WIFI_SCAN_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_SCAN;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}
	split->scan_profile_channels = (uint32_t)profile.channel_count;

	/* Builds the request in the image's layout. */
	length = 0U;
	result = drv_intel_wifi_scan_request_legacy_encode(&profile,
							   split->api.scan_request_layout,
							   split->api.scan_channel_slots,
							   split->command_bytes,
							   sizeof(split->command_bytes),
							   &length);
	split->scan_result = (uint8_t)result;
	if (result != INTEL_WIFI_SCAN_OK) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_SCAN;
		return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
	}
	split->scan_request_length = (uint32_t)length;

	/* Sends the request. */
	result = split->ops->clock_us(split->argument, &start);
	if (result != 0) {
		split->failed_step = INTEL_WIFI_BOOT_SPLIT_STEP_SCAN;
		return INTEL_WIFI_BOOT_SPLIT_IO;
	}
	result = iwifi_split_send_fixed(split,
					INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC_WIDE,
					INTEL_WIFI_BOOT_SPLIT_SCAN_REQUEST_OPCODE,
					split->command_bytes,
					length,
					INTEL_WIFI_BOOT_SPLIT_STEP_SCAN);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		return result;
	split->runtime_sent |= INTEL_WIFI_BOOT_SPLIT_SENT_SCAN;

	/* Waits for the completion, counting what arrives meanwhile. */
	result = iwifi_split_check_scan_wait(split, start);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK)
		iwifi_split_step(split, INTEL_WIFI_BOOT_SPLIT_STEP_SCAN);
	return result;
}

/*
 * Reads the packets of the running check scan until its completion: pass
 * reports, received PHY notifications and frames, and other notifications
 * are counted.  A completion that is not a finished scan, a malformed scan
 * notification, the deadline and the packet limit fail the check.
 */
static int
iwifi_split_check_scan_wait(
	struct intel_wifi_boot_split *split,
	uint64_t start)
{
	struct intel_wifi_protocol_message message;
	struct intel_wifi_scan_event event;
	uint64_t deadline;
	uint64_t now;
	unsigned count;
	int result;

	/* Reads packets until the completion, a failure or a limit. */
	deadline = start + INTEL_WIFI_BOOT_SPLIT_SCAN_TIMEOUT_US;
	for (count = 0U; count < INTEL_WIFI_BOOT_SPLIT_SCAN_PACKET_LIMIT; count++) {
		/* Takes the next packet of the epoch. */
		result = iwifi_split_receive(split, deadline, &message);
		if (result != INTEL_WIFI_BOOT_SPLIT_OK)
			return result;

		/* Counts the received PHY notifications and frames. */
		if (message.group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
		    message.opcode == INTEL_WIFI_BOOT_SPLIT_RX_PHY_OPCODE) {
			split->scan_rx_phy++;
			continue;
		}
		if (message.group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
		    message.opcode == INTEL_WIFI_BOOT_SPLIT_RX_FRAME_OPCODE) {
			split->scan_rx_frames++;
			continue;
		}

		/* Counts and passes over any other packet. */
		if (message.opcode != INTEL_WIFI_SCAN_FINISHED_OPCODE &&
		    message.opcode != INTEL_WIFI_SCAN_PASS_FINISHED_OPCODE) {
			split->scan_other++;
			continue;
		}

		/* Decodes the scan notification. */
		kern_memset(&event, 0, sizeof(event));
		result = drv_intel_wifi_scan_legacy_event_decode(&message, &event);
		split->scan_result = (uint8_t)result;

		/* A pass report: keeps its channel count and last channel. */
		if (result == INTEL_WIFI_SCAN_OK) {
			split->scan_passes++;
			split->scan_channels = (uint32_t)event.channel_count;
			split->scan_last_channel = event.last_channel;
			continue;
		}

		/* A completion: keeps its status, whatever it is. */
		if (result == INTEL_WIFI_SCAN_COMPLETE ||
		    result == INTEL_WIFI_SCAN_ABORTED ||
		    (result == INTEL_WIFI_SCAN_FAILED &&
		     event.kind == INTEL_WIFI_SCAN_EVENT_COMPLETE)) {
			split->scan_status = event.status;
			split->scan_ebs_status = event.energy_skip_status;
		}

		/* Anything but a finished scan fails the check. */
		if (result != INTEL_WIFI_SCAN_COMPLETE)
			return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;

		/* Succeeded: records the time the scan took. */
		result = split->ops->clock_us(split->argument, &now);
		if (result != 0)
			return INTEL_WIFI_BOOT_SPLIT_IO;
		split->scan_elapsed_us = (uint32_t)(now - start);
		split->scan_done = 1U;
		return INTEL_WIFI_BOOT_SPLIT_OK;
	}

	/* Too many packets without the completion. */
	return INTEL_WIFI_BOOT_SPLIT_PROTOCOL;
}

/*
 * Sends one command whose answer carries nothing the coordinator reads, and
 * records step when it fails.
 */
static int
iwifi_split_send_fixed(
	struct intel_wifi_boot_split *split,
	uint8_t group,
	uint8_t opcode,
	const uint8_t *payload,
	size_t length,
	uint8_t step)
{
	size_t answer_length;
	int result;

	/* Sends the command and waits for its answer. */
	answer_length = 0U;
	result = iwifi_split_command(split,
				     group,
				     opcode,
				     payload,
				     length,
				     0U,
				     INTEL_WIFI_BOOT_SPLIT_ACK_MAX,
				     split->ack_answer,
				     sizeof(split->ack_answer),
				     &answer_length);
	if (result != INTEL_WIFI_BOOT_SPLIT_OK) {
		iwifi_split_step(split, step);
		return result;
	}

	/* Succeeded: the image answered. */
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/* Writes a little-endian 16-bit word. */
static void
iwifi_split_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	/* The low byte comes first. */
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Tells whether a bit is set in an array of count 32-bit words. */
static int
iwifi_split_has_bit(
	const uint32_t *words,
	size_t count,
	unsigned bit)
{
	/* A bit beyond the words is clear. */
	if (bit / 32U >= count)
		return 0;

	/* The bit of its word. */
	if ((words[bit / 32U] & (1U << (bit % 32U))) != 0U)
		return 1;

	/* The bit is clear. */
	return 0;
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

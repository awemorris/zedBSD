/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private first-boot coordinator.
 */

#include "intel-wifi-boot.h"
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>

#include <uapi/errno.h>

/*
 * The notifications of the first boot, in the order they arrive; 0 is none of
 * them.
 */
enum iwifi_boot_notification {
	IWIFI_BOOT_NOTIFICATION_ALIVE = 1,
	IWIFI_BOOT_NOTIFICATION_PNVM = 2,
	IWIFI_BOOT_NOTIFICATION_INIT = 3
};

static int iwifi_boot_ops_valid(const struct intel_wifi_boot_ops *ops);
static void iwifi_boot_run_state_clear(struct intel_wifi_boot *boot);
static void iwifi_boot_generation_advance(struct intel_wifi_boot *boot);
static int iwifi_boot_load_and_pin(struct intel_wifi_boot *boot);
static const char *iwifi_boot_firmware_failure_reason(int error);
static void iwifi_boot_firmware_failure_log(const struct intel_wifi_boot *boot, int error);
static int iwifi_boot_protocol_result(int result);
static int iwifi_boot_finish(struct intel_wifi_boot *boot, int result, struct intel_wifi_protocol_nvm *nvm);
static void iwifi_boot_release_files(struct intel_wifi_boot *boot);
static int iwifi_boot_stop_and_release(struct intel_wifi_boot *boot);
static int iwifi_boot_prepare_dma(struct intel_wifi_boot *boot);
static int iwifi_boot_start_device(struct intel_wifi_boot *boot, int enable_interrupts);
static int iwifi_boot_top_reset_pass(struct intel_wifi_boot *boot, struct intel_wifi_protocol_nvm *nvm);
static int iwifi_boot_settle(struct intel_wifi_boot *boot, uint64_t duration);
static int iwifi_boot_wait_notification(struct intel_wifi_boot *boot, enum iwifi_boot_notification expected, uint64_t timeout);
static int iwifi_boot_deadline(struct intel_wifi_boot *boot, uint64_t timeout, uint64_t *now, uint64_t *deadline);
static int iwifi_boot_receive(struct intel_wifi_boot *boot, uint64_t deadline, struct intel_wifi_event *event, struct intel_wifi_protocol_message *message);
static int iwifi_boot_notification_kind(const struct intel_wifi_protocol_message *message);
static int iwifi_boot_notification_duplicate(const struct intel_wifi_boot *boot, int kind);
static int iwifi_boot_notification_accept(struct intel_wifi_boot *boot, int kind, const struct intel_wifi_protocol_message *message);
static int iwifi_boot_select_and_publish_pnvm(struct intel_wifi_boot *boot);
static int iwifi_boot_pnvm_absent(const struct intel_wifi_boot *boot);
static int iwifi_boot_sku_zero(const struct intel_wifi_boot *boot);
static int iwifi_boot_publish_pnvm_and_wait(struct intel_wifi_boot *boot);
static int iwifi_boot_prepare_pnvm(struct intel_wifi_boot *boot, const struct intel_wifi_pnvm_manifest *manifest);
static int iwifi_boot_run_nvm_commands(struct intel_wifi_boot *boot);
static int iwifi_boot_nvm_layout(const struct intel_wifi_boot *boot, uint8_t *version, size_t *size);
static int iwifi_boot_send_stage_select(struct intel_wifi_boot *boot);
static int iwifi_boot_command_result(int result);
static int iwifi_boot_wait_command(struct intel_wifi_boot *boot, uint64_t deadline, uint8_t *response, size_t response_capacity, size_t *response_length);
static uint32_t iwifi_boot_get_le32(const uint8_t bytes[4]);
static int iwifi_boot_send_nvm_handoff(struct intel_wifi_boot *boot);
static int iwifi_boot_send_nvm_query(struct intel_wifi_boot *boot);

/*
 * Initializes one controller-owned first-boot coordinator.
 */
int
drv_intel_wifi_boot_init(
	struct intel_wifi_boot *boot,
	const struct intel_wifi_boot_ops *ops,
	void *argument,
	struct drv_dma_device *dma_device,
	struct intel_wifi_mmio *mmio,
	struct intel_wifi_trans *trans,
	const struct intel_wifi_device *device,
	uint16_t hardware_revision,
	uint32_t generation_seed)
{
	uint16_t rf_type;
	uint16_t mac_type;
	int valid;

	/* Refuses a missing coordinator. */
	if (boot == NULL)
		return INTEL_WIFI_BOOT_INVALID;

	/* Refuses incomplete controller operations. */
	valid = iwifi_boot_ops_valid(ops);
	if (!valid)
		return INTEL_WIFI_BOOT_INVALID;

	/* Refuses missing controller objects and an unset generation seed. */
	if (dma_device == NULL ||
	    mmio == NULL ||
	    trans == NULL ||
	    device == NULL ||
	    generation_seed == 0U) {
		return INTEL_WIFI_BOOT_INVALID;
	}

	/* Refuses a transport of another generation than the AX210 one. */
	if (drv_intel_wifi_trans_gen2_of(trans) == NULL)
		return INTEL_WIFI_BOOT_INVALID;

	/*
	 * Takes the radio type the adapter's table row names, or for a row that
	 * chooses its board variant the radio the MMIO state was bound to.
	 */
	rf_type = device->rf_type;
	if (device->chooses_variant != 0U) {
		rf_type = mmio->profile.rf_type;

		/* Refuses a radio that has not been bound yet. */
		if (rf_type == INTEL_WIFI_ANY)
			return INTEL_WIFI_BOOT_INVALID;
	}

	/*
	 * Refuses a MAC type the row is not built for; a row that chooses its
	 * variant takes any here and the run checks the variant's.
	 */
	mac_type = (uint16_t)((hardware_revision & 0xfff0U) >> 4);
	valid = drv_intel_wifi_device_mac_accepted(device, NULL, mac_type);
	if (!valid)
		return INTEL_WIFI_BOOT_INVALID;

	/* Refuses an MMIO state bound to another MAC or radio. */
	if (mmio->profile.mac_type != mac_type ||
	    mmio->profile.rf_type != rf_type) {
		return INTEL_WIFI_BOOT_INVALID;
	}

	/* Publishes a fully initialized, otherwise empty coordinator. */
	kern_memset(boot, 0, sizeof(*boot));
	boot->ops = ops;
	boot->argument = argument;
	boot->dma_device = dma_device;
	boot->mmio = mmio;
	boot->trans = trans;
	boot->device = device;
	boot->hardware_revision = hardware_revision;
	boot->rf_type = rf_type;
	boot->generation = generation_seed;
	boot->state = INTEL_WIFI_BOOT_STATE_IDLE;

	/*
	 * Starts without a board variant, with the scratch MAC id taken from
	 * the silicon revision and no TOP reset asked for; the controller
	 * changes them between init and run.
	 */
	boot->variant = NULL;
	boot->scratch_revision = hardware_revision;
	boot->top_reset_pending = 0U;
	boot->top_reset_state = 0U;
	boot->command_version_length = 0U;
	boot->reset_handshake_done = 0U;

	/* Succeeded: the coordinator can run a first boot. */
	return INTEL_WIFI_BOOT_OK;
}

/*
 * Runs one bounded read-NVM firmware pass and then stops the device.
 */
int
drv_intel_wifi_boot_run(
	struct intel_wifi_boot *boot,
	struct intel_wifi_protocol_nvm *nvm)
{
	uint16_t mac_type;
	int valid;
	int result;

	/*
	 * Admits only a clean coordinator and keeps the output transactional.
	 */
	if (boot == NULL ||
	    nvm == NULL ||
	    (boot->state != INTEL_WIFI_BOOT_STATE_IDLE &&
	     boot->state != INTEL_WIFI_BOOT_STATE_COMPLETE) ||
	    boot->dma.device != NULL ||
	    boot->files_loaded) {
		return INTEL_WIFI_BOOT_INVALID;
	}

	/*
	 * Refuses a row that chooses its board variant when no variant is set
	 * or the silicon is not the variant's.
	 */
	if (boot->device->chooses_variant != 0U) {
		mac_type = (uint16_t)((boot->hardware_revision & 0xfff0U) >> 4);
		valid = drv_intel_wifi_device_mac_accepted(
			boot->device, boot->variant, mac_type);
		if (boot->variant == NULL || !valid)
			return INTEL_WIFI_BOOT_INVALID;
	}

	/* Starts a new run in a new hardware epoch. */
	iwifi_boot_run_state_clear(boot);
	boot->state = INTEL_WIFI_BOOT_STATE_RUNNING;
	iwifi_boot_generation_advance(boot);

	/* Loads exact files and pins the borrowed command-version table. */
	result = iwifi_boot_load_and_pin(boot);
	if (result != INTEL_WIFI_BOOT_OK) {
		result = iwifi_boot_finish(boot, result, nvm);
		return result;
	}

	/*
	 * Takes a TOP reset the firmware asked for, which ends in a stopped
	 * device and a new epoch; a refusal has already been finished.
	 */
	result = iwifi_boot_top_reset_pass(boot, nvm);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/*
	 * Copies all first-pass DMA objects before hardware can observe them.
	 */
	result = iwifi_boot_prepare_dma(boot);
	if (result != INTEL_WIFI_BOOT_OK) {
		result = iwifi_boot_finish(boot, result, nvm);
		return result;
	}

	/* Opens the controller's receive path for this epoch. */
	result = boot->ops->receive_epoch_begin(boot->argument,
						boot->generation);
	if (result != 0) {
		result = iwifi_boot_finish(boot, INTEL_WIFI_BOOT_IO, nvm);
		return result;
	}

	/* Starts the exact Gen3 transport. */
	result = iwifi_boot_start_device(boot, 1);
	if (result != INTEL_WIFI_BOOT_OK) {
		result = iwifi_boot_finish(boot, result, nvm);
		return result;
	}

	/* Accepts one ALIVE of this generation. */
	result = iwifi_boot_wait_notification(
		boot, IWIFI_BOOT_NOTIFICATION_ALIVE,
		INTEL_WIFI_BOOT_ALIVE_TIMEOUT_US);
	if (result != INTEL_WIFI_BOOT_OK) {
		result = iwifi_boot_finish(boot, result, nvm);
		return result;
	}

	/*
	 * Retires one-shot firmware images only after exact ALIVE acceptance.
	 */
	drv_intel_wifi_dma_release_boot_images(&boot->dma);

	/* Publishes the PNVM sections of the board ALIVE named. */
	result = iwifi_boot_select_and_publish_pnvm(boot);
	if (result != INTEL_WIFI_BOOT_OK) {
		result = iwifi_boot_finish(boot, result, nvm);
		return result;
	}

	/*
	 * Runs the exact API89 read-NVM command sequence and stops the device.
	 */
	result = iwifi_boot_run_nvm_commands(boot);
	result = iwifi_boot_finish(boot, result, nvm);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Succeeded: *nvm holds the NVM answer of a stopped device. */
	return INTEL_WIFI_BOOT_OK;
}

/*
 * Retries a previously failed IRQ-drain and reset boundary.
 */
int
drv_intel_wifi_boot_cleanup(
	struct intel_wifi_boot *boot)
{
	int result;

	/* Restricts retry cleanup to retained-DMA failure state. */
	if (boot == NULL ||
	    (boot->state != INTEL_WIFI_BOOT_STATE_STOP_REQUIRED &&
	     boot->state != INTEL_WIFI_BOOT_STATE_STOP_REQUIRED_NO_DMA) ||
	    (!boot->dma_prepared && !boot->hardware_touched)) {
		return INTEL_WIFI_BOOT_INVALID;
	}

	/* Repeats the complete checked stop boundary before releasing DMA. */
	result = iwifi_boot_stop_and_release(boot);
	if (result != INTEL_WIFI_BOOT_OK) {
		/* Records what the next retry still has to do. */
		if (boot->dma_prepared) {
			boot->state = INTEL_WIFI_BOOT_STATE_STOP_REQUIRED;
		} else if (boot->hardware_touched) {
			boot->state =
				INTEL_WIFI_BOOT_STATE_STOP_REQUIRED_NO_DMA;
		} else {
			boot->state = INTEL_WIFI_BOOT_STATE_IDLE;
		}

		/* Reports the failed stop. */
		return result;
	}

	/* Succeeded: the device is stopped and the DMA released. */
	boot->state = INTEL_WIFI_BOOT_STATE_IDLE;
	return INTEL_WIFI_BOOT_OK;
}

/*
 * Borrows the coordinator-owned exact API89 command-version table.
 */
int
drv_intel_wifi_boot_command_table(
	const struct intel_wifi_boot *boot,
	struct intel_wifi_protocol_command_table *table)
{
	int result;

	/* Exposes the pinned table only after a complete stopped first pass. */
	if (boot == NULL ||
	    table == NULL ||
	    boot->state != INTEL_WIFI_BOOT_STATE_COMPLETE ||
	    !boot->command_table_valid) {
		return INTEL_WIFI_BOOT_INVALID;
	}

	/* Describes the pinned bytes as a table. */
	result = drv_intel_wifi_protocol_command_table_parse(
		boot->command_version_bytes,
		boot->command_version_length, table);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_BOOT_PROTOCOL;

	/* Succeeded. */
	return INTEL_WIFI_BOOT_OK;
}

/*
 * Copies the firmware layouts the coordinator selected for its image.
 */
int
drv_intel_wifi_boot_firmware_api(
	const struct intel_wifi_boot *boot,
	struct intel_wifi_fw_api *api)
{
	/* Exposes the layouts only after a complete stopped first pass. */
	if (boot == NULL ||
	    api == NULL ||
	    boot->state != INTEL_WIFI_BOOT_STATE_COMPLETE ||
	    !boot->command_table_valid) {
		return INTEL_WIFI_BOOT_INVALID;
	}

	/* Copies the layouts. */
	*api = boot->api;

	/* Succeeded. */
	return INTEL_WIFI_BOOT_OK;
}

/*
 * Reports whether every controller-owned operation the coordinator calls is
 * present: 1 when it is, 0 when not.
 */
static int
iwifi_boot_ops_valid(
	const struct intel_wifi_boot_ops *ops)
{
	/* Rejects missing operations. */
	if (ops == NULL)
		return 0;

	/* Rejects operations without the receive path or the transport bind. */
	if (ops->receive_epoch_begin == NULL ||
	    ops->transport_bind == NULL ||
	    ops->receive_event == NULL) {
		return 0;
	}

	/*
	 * Rejects operations without the PNVM doorbell or the post-ALIVE step.
	 */
	if (ops->publish_pnvm == NULL || ops->after_alive == NULL)
		return 0;

	/* Rejects operations without the interrupt drain or the clock. */
	if (ops->interrupt_drain == NULL || ops->clock_us == NULL)
		return 0;

	/* Refuses ops which cannot end the DMA ownership after a reset. */
	if (ops->bus_master_disable == NULL)
		return 0;

	/* The operations are complete. */
	return 1;
}

/* Clears transient state without invalidating controller dependencies. */
static void
iwifi_boot_run_state_clear(
	struct intel_wifi_boot *boot)
{
	kern_memset(&boot->files, 0, sizeof(boot->files));
	kern_memset(&boot->dma, 0, sizeof(boot->dma));
	kern_memset(&boot->commands, 0, sizeof(boot->commands));
	kern_memset(&boot->alive, 0, sizeof(boot->alive));
	kern_memset(&boot->nvm, 0, sizeof(boot->nvm));
	kern_memset(boot->command_version_bytes, 0,
	       sizeof(boot->command_version_bytes));
	kern_memset(boot->event_bytes, 0, sizeof(boot->event_bytes));
	boot->command_version_length = 0U;
	boot->reset_handshake_done = 0U;
	boot->files_loaded = 0U;
	boot->dma_prepared = 0U;
	boot->dma_exposed = 0U;
	boot->hardware_touched = 0U;
	boot->transport_bound = 0U;
	boot->alive_accepted = 0U;
	boot->pnvm_accepted = 0U;
	boot->init_accepted = 0U;
	boot->command_table_valid = 0U;
	boot->nvm_valid = 0U;
	boot->last_error = INTEL_WIFI_BOOT_OK;
}

/* Advances the hardware epoch for every run and reserves zero as invalid. */
static void
iwifi_boot_generation_advance(
	struct intel_wifi_boot *boot)
{
	/* Skips zero when the counter wraps. */
	boot->generation++;
	if (boot->generation == 0U)
		boot->generation = 1U;
}

/*
 * Names why a firmware file could not be loaded, or NULL for a reason with
 * no wording of its own.
 */
static const char *
iwifi_boot_firmware_failure_reason(
	int error)
{
	/* A file the table names is not on the file system. */
	if (error == ENOENT)
		return "not found; install the intel-wifi-firmware package";

	/* A file whose size is not the accepted file's. */
	if (error == EINVAL)
		return "has an unexpected size";

	/* A file whose digest, form or version is not the accepted file's. */
	if (error == EILSEQ)
		return "does not match the accepted file (digest, form or "
		       "version)";

	/* Any other error has no wording of its own. */
	return NULL;
}

/*
 * Logs the file a failed firmware load wanted and why it failed.
 */
static void
iwifi_boot_firmware_failure_log(
	const struct intel_wifi_boot *boot,
	int error)
{
	char path[128];
	const char *reason;
	int named;

	/* Builds the name of the image, as a variant or a row spells it. */
	named = 0;
	if (boot->variant != NULL) {
		named = drv_intel_wifi_variant_firmware_name(
			boot->variant, path, sizeof(path)) == 0;
	} else if (boot->device != NULL &&
		   boot->device->firmware_prefix != NULL) {
		kern_snprintf(path, sizeof(path), "intel/iwlwifi/%s-%u..%u.ucode",
			      boot->device->firmware_prefix,
			      (unsigned int)boot->device->api_min,
			      (unsigned int)boot->device->api_max);
		named = 1;
	}
	if (!named)
		kern_snprintf(path, sizeof(path), "(unnamed)");

	/* Logs the file and the reason. */
	reason = iwifi_boot_firmware_failure_reason(error);
	if (reason != NULL) {
		kern_logf("intel-wifi: firmware file /lib/firmware/%s %s\n",
			  path, reason);
	} else {
		kern_logf("intel-wifi: firmware file /lib/firmware/%s could "
			  "not be loaded error=%d\n", path, error);
	}
}

/* Loads exact artifacts and copies every borrowed version byte. */
static int
iwifi_boot_load_and_pin(
	struct intel_wifi_boot *boot)
{
	struct intel_wifi_protocol_command_table table;
	const struct intel_wifi_firmware_image_id *image;
	size_t expected;
	size_t offset;
	size_t length;
	int result;

	/*
	 * Loads the board variant's pinned image, or the row's, and takes the
	 * length of the command-version record the pinned image has.
	 */
	expected = INTEL_WIFI_PROTOCOL_API89_COMMAND_BYTES;
	if (boot->variant != NULL) {
		image = drv_intel_wifi_firmware_variant_image(boot->variant);
		if (image == NULL || image->command_count == 0U)
			return INTEL_WIFI_BOOT_FIRMWARE;
		expected = (size_t)image->command_count * 4U;
		result = drv_intel_wifi_firmware_files_load_variant(
			&boot->files, boot->variant);
	} else {
		result = drv_intel_wifi_firmware_files_load(&boot->files,
							    boot->device);
	}

	/* Marks ownership before inspecting any borrowed member. */
	if (result != 0) {
		iwifi_boot_firmware_failure_log(boot, result);
		return INTEL_WIFI_BOOT_FIRMWARE;
	}
	boot->files_loaded = 1U;

	/* Requires the exact image buffer and the full version table. */
	if (boot->files.ucode_bytes == NULL ||
	    boot->files.ucode_size == 0U) {
		return INTEL_WIFI_BOOT_FIRMWARE;
	}

	/*
	 * Requires the exact PNVM buffer of every row but a variant whose
	 * firmware takes no platform data, which has none to load.
	 */
	if (!iwifi_boot_pnvm_absent(boot) &&
	    (boot->files.pnvm_bytes == NULL ||
	     boot->files.pnvm_size == 0U)) {
		return INTEL_WIFI_BOOT_FIRMWARE;
	}

	/*
	 * Refuses a version record of another length than the pinned image's,
	 * or one the coordinator's buffer cannot hold.
	 */
	offset = boot->files.ucode_manifest.command_versions_offset;
	length = boot->files.ucode_manifest.command_versions_length;
	if (length != expected ||
	    length > sizeof(boot->command_version_bytes)) {
		return INTEL_WIFI_BOOT_FIRMWARE;
	}

	/* Refuses a version record outside the image. */
	if (offset > boot->files.ucode_size ||
	    length > boot->files.ucode_size - offset) {
		return INTEL_WIFI_BOOT_FIRMWARE;
	}

	/* Pins the table before any path may release firmware-file storage. */
	kern_memcpy(boot->command_version_bytes, boot->files.ucode_bytes + offset,
	       length);
	boot->command_version_length = length;

	/* Describes the pinned bytes as a table. */
	result = drv_intel_wifi_protocol_command_table_parse(
		boot->command_version_bytes, length, &table);
	if (result != INTEL_WIFI_PROTOCOL_OK) {
		result = iwifi_boot_protocol_result(result);
		return result;
	}

	/* Selects the layouts of the commands the image lists. */
	result = drv_intel_wifi_fwapi_select(
		&table, &boot->files.ucode_manifest, boot->device, &boot->api);
	if (result != INTEL_WIFI_PROTOCOL_OK) {
		result = iwifi_boot_protocol_result(result);
		return result;
	}

	/* Succeeded: the table is pinned. */
	boot->command_table_valid = 1U;
	return INTEL_WIFI_BOOT_OK;
}

/* Maps all exact protocol rejections to the coordinator boundary. */
static int
iwifi_boot_protocol_result(
	int result)
{
	/* A protocol success is a boot success. */
	if (result == INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_BOOT_OK;

	/* A repeat stays a repeat. */
	if (result == INTEL_WIFI_PROTOCOL_DUPLICATE)
		return INTEL_WIFI_BOOT_DUPLICATE;

	/* Any other rejection is a protocol failure. */
	return INTEL_WIFI_BOOT_PROTOCOL;
}

/* Preserves the primary error while enforcing the checked stop boundary. */
static int
iwifi_boot_finish(
	struct intel_wifi_boot *boot,
	int result,
	struct intel_wifi_protocol_nvm *nvm)
{
	int cleanup_result;

	/*
	 * Releases immutable source files independently of device stop outcome.
	 */
	iwifi_boot_release_files(boot);
	boot->last_error = (uint8_t)result;

	/* A stop that must be retried is reported before anything else. */
	cleanup_result = iwifi_boot_stop_and_release(boot);
	if (cleanup_result == INTEL_WIFI_BOOT_STOP_REQUIRED)
		return cleanup_result;

	/* Reports the run's own failure. */
	if (result != INTEL_WIFI_BOOT_OK) {
		boot->state = INTEL_WIFI_BOOT_STATE_IDLE;
		return result;
	}

	/* Reports a failed cleanup of a successful run. */
	if (cleanup_result != INTEL_WIFI_BOOT_OK) {
		boot->state = INTEL_WIFI_BOOT_STATE_IDLE;
		return cleanup_result;
	}

	/* Refuses a run that ended without an NVM answer. */
	if (!boot->nvm_valid) {
		boot->state = INTEL_WIFI_BOOT_STATE_IDLE;
		return INTEL_WIFI_BOOT_PROTOCOL;
	}

	/*
	 * Publishes the copied NVM only after a complete checked device stop.
	 */
	*nvm = boot->nvm;
	boot->state = INTEL_WIFI_BOOT_STATE_COMPLETE;
	boot->last_error = INTEL_WIFI_BOOT_OK;

	/* Succeeded: the first boot is complete. */
	return INTEL_WIFI_BOOT_OK;
}

/* Releases source-file ownership exactly once. */
static void
iwifi_boot_release_files(
	struct intel_wifi_boot *boot)
{
	/* Nothing to release when no files are held. */
	if (!boot->files_loaded)
		return;

	/* Releases the files. */
	drv_intel_wifi_firmware_files_release(&boot->files);
	boot->files_loaded = 0U;
}

/*
 * Stops device ownership and releases DMA only across a proven safe boundary.
 */
static int
iwifi_boot_stop_and_release(
	struct intel_wifi_boot *boot)
{
	int after_reset_result;
	int bus_master_result;
	int drain_result;
	int handshake_result;
	int quiesce_result;
	int stop_result;

	/* A prior no-DMA failure still requires a checked controller reset. */
	if (!boot->dma_prepared) {
		/* Nothing to stop when the hardware was not touched. */
		if (!boot->hardware_touched)
			return INTEL_WIFI_BOOT_OK;

		/* Stops the device; a failure must be retried. */
		stop_result = drv_intel_wifi_mmio_stop(boot->mmio);
		if (stop_result != INTEL_WIFI_MMIO_OK) {
			boot->state =
				INTEL_WIFI_BOOT_STATE_STOP_REQUIRED_NO_DMA;
			return INTEL_WIFI_BOOT_STOP_REQUIRED;
		}

		/* The device is stopped. */
		boot->hardware_touched = 0U;
		return INTEL_WIFI_BOOT_OK;
	}

	/*
	 * Never-exposed DMA is safe to free, but reset failure remains sticky.
	 */
	if (!boot->dma_exposed && !boot->transport_bound) {
		/* Stops a touched device and frees the DMA. */
		stop_result = INTEL_WIFI_MMIO_OK;
		if (boot->hardware_touched)
			stop_result = drv_intel_wifi_mmio_stop(boot->mmio);
		drv_intel_wifi_dma_release(&boot->dma);
		boot->dma_prepared = 0U;

		/* A failed stop must be retried. */
		if (stop_result != INTEL_WIFI_MMIO_OK) {
			boot->state =
				INTEL_WIFI_BOOT_STATE_STOP_REQUIRED_NO_DMA;
			return INTEL_WIFI_BOOT_STOP_REQUIRED;
		}

		/* The device is stopped. */
		boot->hardware_touched = 0U;
		return INTEL_WIFI_BOOT_OK;
	}

	/*
	 * Stops submissions and RX before draining the sole interrupt handler.
	 */
	quiesce_result = drv_intel_wifi_trans_quiesce(boot->trans);
	drain_result = boot->ops->interrupt_drain(boot->argument);

	/*
	 * Lets a firmware that was running on the BZ register set finish its
	 * own reset first, once per run; a wait that runs out is logged and
	 * the stop goes on.
	 *
	 * Procedure referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c
	 * (_iwl_trans_pcie_fw_reset_handshake).
	 */
	if (boot->device->register_set == INTEL_WIFI_REGISTERS_BZ &&
	    boot->alive_accepted &&
	    !boot->reset_handshake_done) {
		boot->reset_handshake_done = 1U;
		handshake_result = drv_intel_wifi_trans_gen2_reset_handshake(
			drv_intel_wifi_trans_gen2_of(boot->trans),
			INTEL_WIFI_BOOT_RESET_HANDSHAKE_TIMEOUT_US);
		/* Only a wait that failed is told on the console. */
		if (handshake_result != 0) {
			kern_logf("intel-wifi: reset handshake result=%d\n",
				   handshake_result);
		} else {
			kern_logf_debug(KERN_LOG_CLASS_NET,
				"intel-wifi: reset handshake result=%d\n",
				handshake_result);
		}
	}

	/* Resets the device, which stops its DMA; bus mastering is still on. */
	stop_result = drv_intel_wifi_mmio_stop(boot->mmio);
	if (drain_result != 0 || stop_result != INTEL_WIFI_MMIO_OK) {
		boot->state = INTEL_WIFI_BOOT_STATE_STOP_REQUIRED;

		/*
		 * Failed: the DMA and bus mastering are retained for the retry.
		 */
		return INTEL_WIFI_BOOT_STOP_REQUIRED;
	}

	/*
	 * Ends the device's DMA ownership only after the reset, never while the
	 * firmware may still write DMA (BUG-158).
	 */
	bus_master_result = boot->ops->bus_master_disable(boot->argument);
	if (bus_master_result != 0) {
		boot->state = INTEL_WIFI_BOOT_STATE_STOP_REQUIRED;

		/* Failed: the DMA is retained until bus mastering is off. */
		return INTEL_WIFI_BOOT_STOP_REQUIRED;
	}

	/*
	 * Retires all command ownership only after bus-master stop completed.
	 */
	after_reset_result =
		drv_intel_wifi_trans_command_after_device_reset(boot->trans);
	drv_intel_wifi_dma_release(&boot->dma);
	boot->dma_prepared = 0U;
	boot->dma_exposed = 0U;
	boot->hardware_touched = 0U;
	boot->transport_bound = 0U;

	/* Reports a transport that failed to quiesce or to clean up. */
	if (quiesce_result != INTEL_WIFI_TRANS_OK ||
	    after_reset_result != INTEL_WIFI_TRANS_OK) {
		return INTEL_WIFI_BOOT_TRANSPORT;
	}

	/* Succeeded: the device is stopped and the DMA released. */
	return INTEL_WIFI_BOOT_OK;
}

/* Copies firmware and all runtime rings into controller-owned DMA. */
static int
iwifi_boot_prepare_dma(
	struct intel_wifi_boot *boot)
{
	struct intel_wifi_dma_image_limits limits;
	const struct intel_wifi_firmware_image_id *image;
	int result;

	/*
	 * Allocates and fills the DMA memory of the boot, with the sizes of
	 * the board variant's pinned image when the row chooses a variant.
	 */
	if (boot->variant != NULL) {
		image = drv_intel_wifi_firmware_variant_image(boot->variant);
		if (image == NULL)
			return INTEL_WIFI_BOOT_DMA;
		kern_memset(&limits, 0, sizeof(limits));
		limits.firmware_length = image->size;
		limits.loader_length = image->iml_length;
		limits.completion_ring_size =
			drv_intel_wifi_dma_rx_completion_ring_size(
				boot->device);
		limits.mac_type = boot->variant->mac_type;
		limits.mac_type_alternate = boot->variant->mac_type_alternate;
		result = drv_intel_wifi_dma_prepare_boot_limits(
			boot->dma_device, boot->files.ucode_bytes,
			boot->files.ucode_size, &boot->files.ucode_manifest,
			boot->scratch_revision, &limits, &boot->dma);
	} else {
		result = drv_intel_wifi_dma_prepare_boot(
			boot->dma_device, boot->files.ucode_bytes,
			boot->files.ucode_size, &boot->files.ucode_manifest,
			boot->hardware_revision, &boot->dma);
	}
	if (result != 0)
		return INTEL_WIFI_BOOT_DMA;

	/* Succeeded: the DMA memory is prepared. */
	boot->dma_prepared = 1U;
	return INTEL_WIFI_BOOT_OK;
}

/*
 * Starts one exact Gen3 firmware-loading transport; the firmware's interrupts
 * are enabled only when asked for.
 */
static int
iwifi_boot_start_device(
	struct intel_wifi_boot *boot,
	int enable_interrupts)
{
	struct intel_wifi_mmio_boot mmio_boot;
	const struct intel_wifi_firmware_image_id *image;
	struct intel_wifi_transport *transport;
	size_t iml_length;
	size_t index;
	int result;

	/* Executes the checked card-ready, reset, and APM sequence. */
	boot->hardware_touched = 1U;
	result = drv_intel_wifi_mmio_take_ownership(boot->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return INTEL_WIFI_BOOT_MMIO;

	/* Resets the device. */
	result = drv_intel_wifi_mmio_sw_reset(boot->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return INTEL_WIFI_BOOT_MMIO;

	/* Powers the MAC clock. */
	result = drv_intel_wifi_mmio_apm_init(boot->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return INTEL_WIFI_BOOT_MMIO;

	/* Binds the sole controller transport before exposing ring storage. */
	result = boot->ops->transport_bind(boot->argument, &boot->dma,
					   boot->mmio, boot->trans,
					   boot->generation);
	if (result != 0)
		return INTEL_WIFI_BOOT_TRANSPORT;
	boot->transport_bound = 1U;

	/* The ring setup before the firmware runs is the AX210 generation's. */
	transport = drv_intel_wifi_trans_gen2_of(boot->trans);
	if (transport == NULL)
		return INTEL_WIFI_BOOT_TRANSPORT;

	/* Routes the interrupts. */
	result = drv_intel_wifi_trans_gen2_configure_msix(transport);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return INTEL_WIFI_BOOT_TRANSPORT;

	/* Treats partial ring publication as device DMA ownership. */
	boot->dma_exposed = 1U;
	result = drv_intel_wifi_trans_gen2_initialize_rings(transport);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return INTEL_WIFI_BOOT_TRANSPORT;

	/* Refuses DMA memory without every receive buffer. */
	if (boot->dma.rx_buffer_count != INTEL_WIFI_RX_RING_SIZE)
		return INTEL_WIFI_BOOT_DMA;

	/* Publishes every exact RX buffer before firmware can configure RFH. */
	for (index = 0U; index < boot->dma.rx_buffer_count; index++) {
		/* Refuses a receive buffer without an address. */
		if (boot->dma.rx_buffer[index].address == NULL ||
		    boot->dma.rx_buffer[index].device_address == 0U) {
			return INTEL_WIFI_BOOT_DMA;
		}

		/* Publishes the buffer's descriptor. */
		result = drv_intel_wifi_trans_gen2_publish_rx_descriptor(
			transport, (uint16_t)index,
			boot->dma.rx_buffer[index].device_address);
		if (result != INTEL_WIFI_TRANSPORT_OK)
			return INTEL_WIFI_BOOT_TRANSPORT;
	}

	/*
	 * Enables the firmware's interrupts; the first RX credit waits for the
	 * hardware-ALIVE cause.  A TOP reset waits for its cause by polling
	 * and keeps them off.
	 */
	if (enable_interrupts) {
		result = drv_intel_wifi_trans_enable_interrupts(boot->trans,
								0);
		if (result != INTEL_WIFI_TRANS_OK)
			return INTEL_WIFI_BOOT_TRANSPORT;
	}

	/*
	 * Publishes context and IML only after rings and interrupts are ready.
	 */
	iml_length = INTEL_WIFI_MMIO_LOADER_IMAGE_SIZE;
	if (boot->variant != NULL) {
		image = drv_intel_wifi_firmware_variant_image(boot->variant);
		if (image == NULL)
			return INTEL_WIFI_BOOT_DMA;
		iml_length = image->iml_length;
	}
	if (boot->dma.context.device_address == 0U ||
	    boot->dma.iml.device_address == 0U ||
	    boot->dma.iml.size != iml_length) {
		return INTEL_WIFI_BOOT_DMA;
	}

	/* Describes the boot context and the loader to the MMIO layer. */
	kern_memset(&mmio_boot, 0, sizeof(mmio_boot));
	mmio_boot.context_address = boot->dma.context.device_address;
	mmio_boot.iml_address = boot->dma.iml.device_address;
	mmio_boot.iml_size = (uint32_t)boot->dma.iml.size;

	/* Starts the firmware. */
	result = drv_intel_wifi_mmio_publish_gen3(boot->mmio, &mmio_boot);
	if (result != INTEL_WIFI_MMIO_OK)
		return INTEL_WIFI_BOOT_MMIO;

	/* Succeeded: the firmware boots. */
	return INTEL_WIFI_BOOT_OK;
}

/*
 * Takes the TOP reset the firmware asked for, when the run is an Sc one that
 * was asked for it.
 *
 * Returns OK with the device stopped, the files still held and the epoch
 * advanced when the pass was taken, or with nothing done when none was asked
 * for; any other result has been finished already (files released, device
 * stopped or the stop left to the retry).
 *
 * Procedure referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c
 * (iwl_trans_pcie_gen2_start_fw, the TOP reset of its first start).
 * Linux does not stop the device between the reset and the second start:
 * it builds no new context information and wakes the hardware again.  This
 * driver binds its interrupt and rings to an epoch, so it goes through the
 * checked stop (interrupt drain, reset, bus master off, DMA returned) and
 * through the whole start a second time with a new generation.
 */
static int
iwifi_boot_top_reset_pass(
	struct intel_wifi_boot *boot,
	struct intel_wifi_protocol_nvm *nvm)
{
	struct intel_wifi_transport *transport;
	uint8_t state;
	int wait_result;
	int stop_result;
	int result;

	/* Takes the mark once, for whichever family the run is. */
	if (boot->top_reset_pending == 0U)
		return INTEL_WIFI_BOOT_OK;
	boot->top_reset_pending = 0U;

	/* Only the Sc family has a TOP reset to take. */
	if (boot->device->family != INTEL_WIFI_FAMILY_SC)
		return INTEL_WIFI_BOOT_OK;

	/* Copies the DMA objects of the pass, with the TOP reset flag set. */
	result = iwifi_boot_prepare_dma(boot);
	if (result == INTEL_WIFI_BOOT_OK &&
	    drv_intel_wifi_dma_scratch_top_reset(&boot->dma, 1) != 0) {
		result = INTEL_WIFI_BOOT_DMA;
	}
	if (result != INTEL_WIFI_BOOT_OK) {
		result = iwifi_boot_finish(boot, result, nvm);
		return result;
	}

	/* Opens the controller's receive path for the epoch of the pass. */
	result = boot->ops->receive_epoch_begin(boot->argument,
						boot->generation);
	if (result != 0) {
		result = iwifi_boot_finish(boot, INTEL_WIFI_BOOT_IO, nvm);
		return result;
	}

	/* Starts the transport and the firmware with the interrupts off. */
	result = iwifi_boot_start_device(boot, 0);
	if (result != INTEL_WIFI_BOOT_OK) {
		result = iwifi_boot_finish(boot, result, nvm);
		return result;
	}

	/* Waits for the reset to be done and for the state it ended in. */
	state = 0U;
	transport = drv_intel_wifi_trans_gen2_of(boot->trans);
	wait_result = drv_intel_wifi_trans_gen2_wait_reset_done(
		transport, INTEL_WIFI_BOOT_TOP_RESET_TIMEOUT_US, &state);
	boot->top_reset_state = state;
	/* A reset that did not end as it should is told on the console. */
	if (wait_result != INTEL_WIFI_TRANS_OK ||
	    state != INTEL_WIFI_TRANSPORT_IPC_RESET_TOP_READY) {
		kern_logf("intel-wifi: TOP reset result=%d state=%u\n", wait_result,
			   (unsigned)state);
	} else {
		kern_logf_debug(KERN_LOG_CLASS_NET,
			"intel-wifi: TOP reset result=%d state=%u\n", wait_result,
			(unsigned)state);
	}

	/*
	 * A reset that did not end in the TOP-ready state is refused; the
	 * finish stops the device.
	 */
	if (wait_result != INTEL_WIFI_TRANS_OK ||
	    state != INTEL_WIFI_TRANSPORT_IPC_RESET_TOP_READY) {
		result = iwifi_boot_finish(boot, INTEL_WIFI_BOOT_TOP_RESET,
					   nvm);
		return result;
	}

	/*
	 * Stops the device and returns its DMA; the firmware files stay held
	 * for the start that follows.
	 */
	stop_result = iwifi_boot_stop_and_release(boot);
	if (stop_result != INTEL_WIFI_BOOT_OK) {
		/* Reports the stop, which the retry repeats. */
		iwifi_boot_release_files(boot);
		boot->last_error = (uint8_t)stop_result;
		if (stop_result != INTEL_WIFI_BOOT_STOP_REQUIRED)
			boot->state = INTEL_WIFI_BOOT_STATE_IDLE;
		return stop_result;
	}

	/* Lets the hardware settle after the reset. */
	result = iwifi_boot_settle(boot, INTEL_WIFI_BOOT_TOP_RESET_SETTLE_US);
	if (result != INTEL_WIFI_BOOT_OK) {
		result = iwifi_boot_finish(boot, result, nvm);
		return result;
	}

	/*
	 * Advances to the epoch of the real start; the run prepares its DMA,
	 * opens the receive path and starts the device as any run does.
	 */
	iwifi_boot_generation_advance(boot);

	/* Succeeded: the run goes on with the device stopped. */
	return INTEL_WIFI_BOOT_OK;
}

/* Waits a duration on the controller's clock. */
static int
iwifi_boot_settle(
	struct intel_wifi_boot *boot,
	uint64_t duration)
{
	uint64_t now;
	uint64_t deadline;
	int result;

	/* Fixes the end of the wait. */
	result = iwifi_boot_deadline(boot, duration, &now, &deadline);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Reads the clock until the end. */
	while (now < deadline) {
		result = boot->ops->clock_us(boot->argument, &now);
		if (result != 0)
			return INTEL_WIFI_BOOT_IO;
	}

	/* Succeeded. */
	return INTEL_WIFI_BOOT_OK;
}

/* Waits finitely for one exact generation-tagged notification. */
static int
iwifi_boot_wait_notification(
	struct intel_wifi_boot *boot,
	enum iwifi_boot_notification expected,
	uint64_t timeout)
{
	struct intel_wifi_protocol_message message;
	struct intel_wifi_event event;
	uint64_t deadline;
	uint64_t now;
	size_t index;
	int kind;
	int duplicate;
	int result;

	/* Fixes one monotonic absolute deadline for the entire wait. */
	result = iwifi_boot_deadline(boot, timeout, &now, &deadline);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/*
	 * Discards stale generations but never extends the original deadline.
	 */
	for (index = 0U; index < INTEL_WIFI_BOOT_EVENT_LIMIT; index++) {
		/* Receives the next event. */
		result = iwifi_boot_receive(boot, deadline, &event, &message);
		if (result != INTEL_WIFI_BOOT_OK)
			return result;

		/* Skips an event of an earlier generation. */
		if (message.generation != boot->generation)
			continue;

		/* Refuses a command answer while a notification is awaited. */
		if ((event.queue & 0x80U) == 0U)
			return INTEL_WIFI_BOOT_PROTOCOL;

		/* Refuses a repeat of a notification already accepted. */
		kind = iwifi_boot_notification_kind(&message);
		duplicate = iwifi_boot_notification_duplicate(boot, kind);
		if (duplicate)
			return INTEL_WIFI_BOOT_DUPLICATE;

		/* Skips a notification that is not part of the boot order. */
		if (kind == 0)
			continue;

		/* Refuses a boot notification out of order. */
		if (kind != (int)expected)
			return INTEL_WIFI_BOOT_PROTOCOL;

		/* Validates and records the awaited notification. */
		result = iwifi_boot_notification_accept(boot, kind, &message);
		return result;
	}

	/* The event budget ran out. */
	return INTEL_WIFI_BOOT_TIMEOUT;
}

/* Reads one monotonic start time and computes a checked absolute deadline. */
static int
iwifi_boot_deadline(
	struct intel_wifi_boot *boot,
	uint64_t timeout,
	uint64_t *now,
	uint64_t *deadline)
{
	int result;

	/* Refuses a zero timeout and missing outputs. */
	if (timeout == 0U || now == NULL || deadline == NULL)
		return INTEL_WIFI_BOOT_INVALID;

	/* Reads the clock. */
	result = boot->ops->clock_us(boot->argument, now);
	if (result != 0)
		return INTEL_WIFI_BOOT_IO;

	/* Refuses a deadline that overflows the clock. */
	if (*now > UINT64_MAX - timeout)
		return INTEL_WIFI_BOOT_IO;

	/* Succeeded: reports the deadline. */
	*deadline = *now + timeout;
	return INTEL_WIFI_BOOT_OK;
}

/* Receives and decodes one bounded event without assigning ownership. */
static int
iwifi_boot_receive(
	struct intel_wifi_boot *boot,
	uint64_t deadline,
	struct intel_wifi_event *event,
	struct intel_wifi_protocol_message *message)
{
	struct intel_wifi_boot_received_event received;
	uint64_t now;
	int result;

	/* Lets the controller fill only the coordinator-owned fixed buffer. */
	kern_memset(&received, 0, sizeof(received));
	result = boot->ops->receive_event(boot->argument, deadline,
					  boot->event_bytes,
					  sizeof(boot->event_bytes), &received);
	if (result == INTEL_WIFI_BOOT_RECEIVE_TIMEOUT)
		return INTEL_WIFI_BOOT_TIMEOUT;
	if (result != INTEL_WIFI_BOOT_RECEIVE_OK)
		return INTEL_WIFI_BOOT_IO;

	/* Refuses an empty or oversized event and an unset generation. */
	if (received.length == 0U ||
	    received.length > sizeof(boot->event_bytes) ||
	    received.generation == 0U) {
		return INTEL_WIFI_BOOT_PROTOCOL;
	}

	/*
	 * Rejects a receiver which returned after the caller's fixed deadline.
	 */
	result = boot->ops->clock_us(boot->argument, &now);
	if (result != 0)
		return INTEL_WIFI_BOOT_IO;
	if (now > deadline)
		return INTEL_WIFI_BOOT_TIMEOUT;

	/* Decodes the common RX envelope before attaching private metadata. */
	result = drv_intel_wifi_event_decode(boot->event_bytes,
					      received.length, event);
	if (result != INTEL_WIFI_SUCCESS)
		return INTEL_WIFI_BOOT_PROTOCOL;

	/* Refuses a payload that does not end where the event ends. */
	if (event->payload_offset > received.length ||
	    event->payload_length != received.length - event->payload_offset) {
		return INTEL_WIFI_BOOT_PROTOCOL;
	}

	/* Builds the message the protocol layer validates. */
	kern_memset(message, 0, sizeof(*message));
	message->opcode = event->command.opcode;
	message->group = event->flags &
			 (uint8_t)~INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK;

	/*
	 * Takes the layout version of the image that runs: the controller's
	 * fixed value is the API 89 one.
	 */
	message->version = drv_intel_wifi_fwapi_notification_version(
		&boot->api, message->group, message->opcode,
		received.notification_version);
	message->flags = event->flags;
	message->queue = event->queue;
	message->index = event->index;
	message->generation = received.generation;
	message->payload = boot->event_bytes + event->payload_offset;
	message->payload_length = event->payload_length;

	/* Succeeded: the event is decoded. */
	return INTEL_WIFI_BOOT_OK;
}

/* Classifies only notifications which participate in the first-pass order. */
static int
iwifi_boot_notification_kind(
	const struct intel_wifi_protocol_message *message)
{
	/* The ALIVE notification. */
	if (message->group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
	    message->opcode == INTEL_WIFI_PROTOCOL_ALIVE_OPCODE) {
		return IWIFI_BOOT_NOTIFICATION_ALIVE;
	}

	/* The PNVM-accepted notification. */
	if (message->group == INTEL_WIFI_PROTOCOL_FAMILY_REGULATORY_STORE &&
	    message->opcode == INTEL_WIFI_PROTOCOL_PNVM_ACCEPTED_OPCODE) {
		return IWIFI_BOOT_NOTIFICATION_PNVM;
	}

	/* The init-finished notification. */
	if (message->group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
	    message->opcode == INTEL_WIFI_PROTOCOL_INIT_FINISHED_OPCODE) {
		return IWIFI_BOOT_NOTIFICATION_INIT;
	}

	/* Any other notification is not part of the boot order. */
	return 0;
}

/*
 * Reports whether a notification was already accepted in the current
 * generation: 1 when it was, 0 when not.
 */
static int
iwifi_boot_notification_duplicate(
	const struct intel_wifi_boot *boot,
	int kind)
{
	/* A second ALIVE. */
	if (kind == IWIFI_BOOT_NOTIFICATION_ALIVE && boot->alive_accepted)
		return 1;

	/* A second PNVM-accepted notification. */
	if (kind == IWIFI_BOOT_NOTIFICATION_PNVM && boot->pnvm_accepted)
		return 1;

	/* A second init-finished notification. */
	if (kind == IWIFI_BOOT_NOTIFICATION_INIT && boot->init_accepted)
		return 1;

	/* The notification is new. */
	return 0;
}

/* Validates and records one expected notification transactionally. */
static int
iwifi_boot_notification_accept(
	struct intel_wifi_boot *boot,
	int kind,
	const struct intel_wifi_protocol_message *message)
{
	int result;

	/* Validates the notification by its kind and records a valid one. */
	if (kind == IWIFI_BOOT_NOTIFICATION_ALIVE) {
		/*
		 * Decodes ALIVE into the coordinator.  A board variant's
		 * decoder also takes a SKU of all zeros, which means the
		 * board has no platform data.
		 */
		if (boot->variant != NULL) {
			result = drv_intel_wifi_protocol_alive_decode_variant(
				message, boot->generation, &boot->alive);
		} else if (message->version ==
			   INTEL_WIFI_PROTOCOL_ALIVE_V8_VERSION) {
			result = drv_intel_wifi_protocol_alive_decode_v8(
				message, boot->generation, &boot->alive);
		} else {
			result = drv_intel_wifi_protocol_alive_decode(
				message, boot->generation, &boot->alive);
		}
		if (result == INTEL_WIFI_PROTOCOL_OK)
			boot->alive_accepted = 1U;
	} else if (kind == IWIFI_BOOT_NOTIFICATION_PNVM) {
		/* Validates the PNVM-accepted notification. */
		result = drv_intel_wifi_protocol_pnvm_accepted(
			message, boot->generation);
		if (result == INTEL_WIFI_PROTOCOL_OK)
			boot->pnvm_accepted = 1U;
	} else if (kind == IWIFI_BOOT_NOTIFICATION_INIT) {
		/* Validates the init-finished notification. */
		result = drv_intel_wifi_init_finished_validate(
			message, boot->generation);
		if (result == INTEL_WIFI_PROTOCOL_OK)
			boot->init_accepted = 1U;
	} else {
		return INTEL_WIFI_BOOT_PROTOCOL;
	}

	/* Reports a rejected notification. */
	result = iwifi_boot_protocol_result(result);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Succeeded: the notification is recorded. */
	return INTEL_WIFI_BOOT_OK;
}

/*
 * Reports whether the board variant of this run has no platform data at all:
 * 1 for a variant whose firmware takes none, 0 for every other row.
 */
static int
iwifi_boot_pnvm_absent(
	const struct intel_wifi_boot *boot)
{
	/* A row without a variant always has its own PNVM. */
	if (boot->variant == NULL)
		return 0;

	/* Reports whether the variant is the one that takes none. */
	if (boot->variant->pnvm_source == INTEL_WIFI_PNVM_NONE)
		return 1;

	/* The variant has a PNVM file or an embedded one. */
	return 0;
}

/*
 * Reports whether a board variant's ALIVE named no SKU at all: 1 when the
 * variant is set and the three SKU words are all zero, 0 otherwise.
 *
 * Procedure referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/pnvm.c
 * (iwl_pnvm_load: a SKU of all zeros ends the platform-data step).
 */
static int
iwifi_boot_sku_zero(
	const struct intel_wifi_boot *boot)
{
	/* Only a row that chooses a board variant may have a zero SKU. */
	if (boot->variant == NULL)
		return 0;

	/* Any non-zero SKU word names a board. */
	if (boot->alive.sku[0] != 0U ||
	    boot->alive.sku[1] != 0U ||
	    boot->alive.sku[2] != 0U) {
		return 0;
	}

	/* The three words are all zero. */
	return 1;
}

/*
 * Selects the ALIVE SKU and publishes an exact copied PNVM image, or an
 * empty one, or none at all.
 *
 * Procedure referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/pnvm.c
 * (iwl_select_pnvm_source and iwl_pnvm_load: no step for a SKU of all zeros,
 * otherwise the doorbell is rung with or without sections).
 */
static int
iwifi_boot_select_and_publish_pnvm(
	struct intel_wifi_boot *boot)
{
	struct intel_wifi_pnvm_manifest manifest;
	struct intel_wifi_board_signature sku;
	int result;

	/*
	 * A board that named no SKU has no platform-data step: the files are
	 * released and the transport goes on as after a published PNVM.
	 */
	if (iwifi_boot_sku_zero(boot)) {
		iwifi_boot_release_files(boot);
		result = boot->ops->after_alive(boot->argument, &boot->alive);
		if (result != 0)
			return INTEL_WIFI_BOOT_IO;

		/* Succeeded: no radio tuning data is expected. */
		return INTEL_WIFI_BOOT_OK;
	}

	/*
	 * A variant whose firmware takes no platform data gets the doorbell
	 * with empty sections and no selection.
	 */
	if (iwifi_boot_pnvm_absent(boot)) {
		result = drv_intel_wifi_dma_prepare_pnvm_empty(&boot->dma);
		if (result != 0)
			return INTEL_WIFI_BOOT_DMA;
		iwifi_boot_release_files(boot);
		return iwifi_boot_publish_pnvm_and_wait(boot);
	}

	/* Selects only the exact three-word SKU from accepted ALIVE. */
	kern_memset(&sku, 0, sizeof(sku));
	sku.data[0] = boot->alive.sku[0];
	sku.data[1] = boot->alive.sku[1];
	sku.data[2] = boot->alive.sku[2];
	result = drv_intel_wifi_pnvm_select(
		boot->files.pnvm_bytes, boot->files.pnvm_size, &sku,
		boot->mmio->profile.mac_type, boot->rf_type, &manifest);

	/*
	 * An image's own PNVM that holds no data for this board's SKU goes on
	 * without sections, as the firmware accepts that; a PNVM file that
	 * holds none is refused.
	 */
	if ((result == INTEL_WIFI_MISSING ||
	     result == INTEL_WIFI_IDENTITY_MISMATCH) &&
	    boot->files.pnvm_embedded) {
		kern_logf("intel-wifi: no PNVM data for sku %08x %08x %08x; "
			   "continuing without\n",
			   (unsigned)sku.data[0], (unsigned)sku.data[1],
			   (unsigned)sku.data[2]);
		result = drv_intel_wifi_dma_prepare_pnvm_empty(&boot->dma);
		if (result != 0)
			return INTEL_WIFI_BOOT_DMA;
	} else if (result != INTEL_WIFI_SUCCESS) {
		return INTEL_WIFI_BOOT_FIRMWARE;
	} else {
		/*
		 * Copies every selected segment before releasing both source
		 * files.
		 */
		result = iwifi_boot_prepare_pnvm(boot, &manifest);
		if (result != 0)
			return INTEL_WIFI_BOOT_DMA;
	}
	iwifi_boot_release_files(boot);
	return iwifi_boot_publish_pnvm_and_wait(boot);
}

/*
 * Rings the PNVM doorbell, waits for the firmware to accept what the
 * doorbell announced, and applies the transport's post-ALIVE transition.
 */
static int
iwifi_boot_publish_pnvm_and_wait(
	struct intel_wifi_boot *boot)
{
	int result;

	/* Synchronizes and rings the controller-owned PNVM doorbell. */
	result = boot->ops->publish_pnvm(boot->argument, &boot->dma);
	if (result != 0)
		return INTEL_WIFI_BOOT_IO;

	/* Waits for the firmware to accept the sections. */
	result =
		iwifi_boot_wait_notification(boot, IWIFI_BOOT_NOTIFICATION_PNVM,
					     INTEL_WIFI_BOOT_PNVM_TIMEOUT_US);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Applies the transport's exact post-ALIVE hardware transition. */
	result = boot->ops->after_alive(boot->argument, &boot->alive);
	if (result != 0)
		return INTEL_WIFI_BOOT_IO;

	/* Succeeded: the firmware has its radio tuning data. */
	return INTEL_WIFI_BOOT_OK;
}

/* Copies the selected PNVM sections with the length the image pins. */
static int
iwifi_boot_prepare_pnvm(
	struct intel_wifi_boot *boot,
	const struct intel_wifi_pnvm_manifest *manifest)
{
	size_t expected;
	int result;

	/* Keeps the AX211's fixed PNVM file length for a row's own files. */
	if (boot->variant == NULL) {
		result = drv_intel_wifi_dma_prepare_pnvm(
			boot->files.pnvm_bytes, boot->files.pnvm_size,
			manifest, &boot->dma);
		return result;
	}

	/*
	 * Takes the payload length the image states for its own PNVM, and the
	 * length of the pinned file the loader read for a PNVM file.
	 */
	expected = boot->files.pnvm_size;
	if (boot->files.pnvm_embedded)
		expected = boot->files.ucode_manifest.pnvm_payload_length;

	/* Copies the sections. */
	result = drv_intel_wifi_dma_prepare_pnvm_length(
		boot->files.pnvm_bytes, boot->files.pnvm_size, expected,
		manifest, &boot->dma);
	return result;
}

/* Runs the four first-pass command/notification transitions. */
static int
iwifi_boot_run_nvm_commands(
	struct intel_wifi_boot *boot)
{
	int result;

	/* Binds one-command-at-a-time transactions to this hardware epoch. */
	result = drv_intel_wifi_command_transaction_init(
		&boot->commands, boot->trans, 1U, boot->generation);
	if (result != INTEL_WIFI_COMMAND_OK)
		return INTEL_WIFI_BOOT_COMMAND;

	/* Marks the firmware session as an exact read-NVM pass. */
	result = iwifi_boot_send_stage_select(boot);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Hands the NVM over. */
	result = iwifi_boot_send_nvm_handoff(boot);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Waits for the end of the initialization stage. */
	result =
		iwifi_boot_wait_notification(boot, IWIFI_BOOT_NOTIFICATION_INIT,
					     INTEL_WIFI_BOOT_INIT_TIMEOUT_US);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Retrieves and decodes one exact v4 NVM response. */
	result = iwifi_boot_send_nvm_query(boot);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Succeeded: the NVM answer is decoded. */
	return INTEL_WIFI_BOOT_OK;
}

/* Sends fixed-v1 INIT_EXTENDED_CFG and waits for its empty acknowledgement. */
static int
iwifi_boot_send_stage_select(
	struct intel_wifi_boot *boot)
{
	struct intel_wifi_command_request request;
	struct intel_wifi_command_handle handle;
	uint8_t payload[INTEL_WIFI_INIT_STAGE_SELECT_SIZE];
	uint8_t response[4];
	uint64_t deadline;
	uint64_t now;
	size_t response_length;
	uint32_t status;
	int result;

	/* Encodes the exact read-NVM profile. */
	result = drv_intel_wifi_init_stage_select_encode(
		INTEL_WIFI_INIT_PROFILE_STORE_READ, payload);
	if (result != INTEL_WIFI_PROTOCOL_OK) {
		result = iwifi_boot_protocol_result(result);
		return result;
	}

	/*
	 * Describes the command.  It sends zero in the wide-header wire-version
	 * byte, as API 89 accepts.
	 *
	 * Procedure referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
	 * (iwx_send_cmd).
	 */
	kern_memset(&request, 0, sizeof(request));
	request.command.opcode = INTEL_WIFI_INIT_STAGE_SELECT_OPCODE;
	request.command.group = INTEL_WIFI_INIT_FAMILY_PLATFORM;
	request.command.version = 0U;
	request.payload = payload;
	request.payload_length = sizeof(payload);
	request.response_version = 0U;
	request.minimum_response_length = sizeof(response);
	request.maximum_response_length = sizeof(response);

	/* Fixes one finite acknowledgement deadline. */
	result = iwifi_boot_deadline(boot, INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US,
				     &now, &deadline);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Submits the command. */
	result = drv_intel_wifi_command_submit(
		&boot->commands, &request, now,
		INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US, &handle);
	if (result != INTEL_WIFI_COMMAND_OK) {
		result = iwifi_boot_command_result(result);
		return result;
	}

	/* Waits for the one-word answer. */
	response_length = 0U;
	kern_memset(response, 0, sizeof(response));
	result = iwifi_boot_wait_command(boot, deadline, response,
					 sizeof(response), &response_length);
	if (result == INTEL_WIFI_BOOT_OK &&
	    response_length != sizeof(response))
		result = INTEL_WIFI_BOOT_PROTOCOL;

	/* A nonzero status word means the firmware refused the profile. */
	if (result == INTEL_WIFI_BOOT_OK) {
		/* Reads the status word. */
		status = iwifi_boot_get_le32(response);
		if (status != 0U)
			result = INTEL_WIFI_BOOT_COMMAND;
	}

	/* Clears the answer and reports the outcome. */
	kern_memset(response, 0, sizeof(response));
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Succeeded: the firmware will stop after reading its NVM. */
	return INTEL_WIFI_BOOT_OK;
}

/* Maps command transaction outcomes without weakening token validation. */
static int
iwifi_boot_command_result(
	int result)
{
	/* A command success is a boot success. */
	if (result == INTEL_WIFI_COMMAND_OK)
		return INTEL_WIFI_BOOT_OK;

	/* A command timeout is a boot timeout. */
	if (result == INTEL_WIFI_COMMAND_TIMEOUT)
		return INTEL_WIFI_BOOT_TIMEOUT;

	/* A repeat stays a repeat. */
	if (result == INTEL_WIFI_COMMAND_DUPLICATE)
		return INTEL_WIFI_BOOT_DUPLICATE;

	/*
	 * A malformed, failed, mismatched, misplaced or oversized answer is a
	 * protocol failure.
	 */
	if (result == INTEL_WIFI_COMMAND_MALFORMED ||
	    result == INTEL_WIFI_COMMAND_FIRMWARE_FAILED ||
	    result == INTEL_WIFI_COMMAND_VERSION_MISMATCH ||
	    result == INTEL_WIFI_COMMAND_OUT_OF_ORDER ||
	    result == INTEL_WIFI_COMMAND_BUFFER_TOO_SMALL) {
		return INTEL_WIFI_BOOT_PROTOCOL;
	}

	/* Any other outcome is a command failure. */
	return INTEL_WIFI_BOOT_COMMAND;
}

/* Waits finitely for the oldest exact command response. */
static int
iwifi_boot_wait_command(
	struct intel_wifi_boot *boot,
	uint64_t deadline,
	uint8_t *response,
	size_t response_capacity,
	size_t *response_length)
{
	struct intel_wifi_protocol_message message;
	struct intel_wifi_command_handle timed_out;
	struct intel_wifi_event event;
	uint64_t now;
	size_t index;
	int kind;
	int duplicate;
	int result;

	/*
	 * Consumes at most one bounded event budget before declaring timeout.
	 */
	for (index = 0U; index < INTEL_WIFI_BOOT_EVENT_LIMIT; index++) {
		/* Receives the next event. */
		result = iwifi_boot_receive(boot, deadline, &event, &message);
		if (result != INTEL_WIFI_BOOT_OK)
			return result;

		/* Skips an event of an earlier generation. */
		if (message.generation != boot->generation)
			continue;

		/*
		 * Rejects repeated accepted notifications in this generation.
		 */
		if ((event.queue & 0x80U) != 0U) {
			/*
			 * Refuses a repeat of a notification already accepted.
			 */
			kind = iwifi_boot_notification_kind(&message);
			duplicate = iwifi_boot_notification_duplicate(boot, kind);
			if (duplicate)
				return INTEL_WIFI_BOOT_DUPLICATE;

			/*
			 * Refuses a boot notification while an answer is
			 * awaited.
			 */
			if (kind != 0)
				return INTEL_WIFI_BOOT_PROTOCOL;

			/* Skips any other notification. */
			continue;
		}

		/*
		 * Lets the command layer validate token, version, size, and
		 * flags.
		 */
		result = drv_intel_wifi_command_complete(
			&boot->commands, boot->event_bytes,
			message.payload_length + INTEL_WIFI_EVENT_HEADER_SIZE,
			boot->generation, response, response_capacity,
			response_length);

		/* Reports the answer's outcome. */
		result = iwifi_boot_command_result(result);
		return result;
	}

	/* Poisons the outstanding token once the local event budget expires. */
	result = boot->ops->clock_us(boot->argument, &now);
	if (result == 0 && now < deadline)
		now = deadline;

	/* Times out the command; any other outcome is a command failure. */
	result = drv_intel_wifi_command_timeout_oldest(&boot->commands, now,
							&timed_out);
	if (result != INTEL_WIFI_COMMAND_TIMEOUT &&
	    result != INTEL_WIFI_COMMAND_POISONED) {
		return INTEL_WIFI_BOOT_COMMAND;
	}

	/* Reports the timeout. */
	return INTEL_WIFI_BOOT_TIMEOUT;
}

/* Decodes one exact little-endian generic firmware status. */
static uint32_t
iwifi_boot_get_le32(
	const uint8_t bytes[4])
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
	       (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

/* Sends fixed-v1 NVM_ACCESS_COMPLETE and waits for its acknowledgement. */
static int
iwifi_boot_send_nvm_handoff(
	struct intel_wifi_boot *boot)
{
	struct intel_wifi_command_handle handle;
	uint64_t deadline;
	uint64_t now;
	size_t response_length;
	int result;

	/* Fixes one finite acknowledgement deadline. */
	result = iwifi_boot_deadline(boot, INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US,
				     &now, &deadline);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/*
	 * Submits the 4-byte reserved request for a zero-payload
	 * acknowledgement.
	 */
	result = drv_intel_wifi_command_submit_nvm_handoff(
		&boot->commands, now, INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US,
		&handle);
	if (result != INTEL_WIFI_COMMAND_OK) {
		result = iwifi_boot_command_result(result);
		return result;
	}

	/* Waits for the acknowledgement. */
	response_length = 0U;
	result = iwifi_boot_wait_command(boot, deadline, NULL, 0U,
					 &response_length);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Refuses an acknowledgement with a payload. */
	if (response_length != 0U)
		return INTEL_WIFI_BOOT_PROTOCOL;

	/* Succeeded. */
	return INTEL_WIFI_BOOT_OK;
}

/*
 * Takes the version and the length of the NVM answer the image's command
 * table promises: 0 means the API 89 value.
 */
static int
iwifi_boot_nvm_layout(
	const struct intel_wifi_boot *boot,
	uint8_t *version,
	size_t *size)
{
	/* Takes the layout the selected profile names. */
	if (boot->api.nvm_info_layout == 0U ||
	    boot->api.nvm_info_layout == INTEL_WIFI_PROTOCOL_NVM_QUERY_VERSION) {
		*version = INTEL_WIFI_PROTOCOL_NVM_QUERY_VERSION;
		*size = INTEL_WIFI_PROTOCOL_NVM_QUERY_SIZE;
		return INTEL_WIFI_BOOT_OK;
	}
	if (boot->api.nvm_info_layout ==
	    INTEL_WIFI_PROTOCOL_NVM_QUERY_V5_VERSION) {
		*version = INTEL_WIFI_PROTOCOL_NVM_QUERY_V5_VERSION;
		*size = INTEL_WIFI_PROTOCOL_NVM_QUERY_V5_SIZE;
		return INTEL_WIFI_BOOT_OK;
	}

	/* Refuses a layout the driver does not read. */
	return INTEL_WIFI_BOOT_PROTOCOL;
}

/* Sends fixed-v1 NVM_GET_INFO and decodes the response of the image's layout. */
static int
iwifi_boot_send_nvm_query(
	struct intel_wifi_boot *boot)
{
	struct intel_wifi_protocol_pending_command pending;
	struct intel_wifi_protocol_message message;
	struct intel_wifi_command_request request;
	struct intel_wifi_command_handle handle;
	uint8_t response[INTEL_WIFI_PROTOCOL_NVM_QUERY_SIZE_MAX];
	uint8_t payload[4];
	uint64_t deadline;
	uint64_t now;
	size_t response_length;
	size_t answer_size;
	uint8_t answer_version;
	int result;

	/* Takes the answer version and length of the image. */
	result = iwifi_boot_nvm_layout(boot, &answer_version, &answer_size);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Fixes one finite response deadline. */
	result = iwifi_boot_deadline(boot, INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US,
				     &now, &deadline);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Encodes the exact four-byte request. */
	result = drv_intel_wifi_command_nvm_query_encode(payload);
	if (result != INTEL_WIFI_COMMAND_OK)
		return INTEL_WIFI_BOOT_COMMAND;

	/* Describes the command and the exact size of its answer. */
	kern_memset(&request, 0, sizeof(request));
	request.command.group = INTEL_WIFI_PROTOCOL_FAMILY_REGULATORY_STORE;
	request.command.opcode = INTEL_WIFI_PROTOCOL_NVM_QUERY_OPCODE;
	request.command.version = 0U;
	request.payload = payload;
	request.payload_length = sizeof(payload);
	request.response_version = answer_version;
	request.minimum_response_length = answer_size;
	request.maximum_response_length = answer_size;

	/* Submits it. */
	result = drv_intel_wifi_command_submit(
		&boot->commands, &request, now,
		INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US, &handle);
	if (result != INTEL_WIFI_COMMAND_OK) {
		result = iwifi_boot_command_result(result);
		return result;
	}

	/* Waits for the answer. */
	response_length = 0U;
	result = iwifi_boot_wait_command(boot, deadline, response,
					 sizeof(response), &response_length);
	if (result != INTEL_WIFI_BOOT_OK)
		return result;

	/* Refuses an answer of another length. */
	if (response_length != answer_size)
		return INTEL_WIFI_BOOT_PROTOCOL;

	/* Reconstructs the validated response envelope for the NVM codec. */
	kern_memset(&pending, 0, sizeof(pending));
	pending.opcode = INTEL_WIFI_PROTOCOL_NVM_QUERY_OPCODE;
	pending.group = INTEL_WIFI_PROTOCOL_FAMILY_REGULATORY_STORE;
	pending.response_version = answer_version;
	pending.queue = handle.token.queue;
	pending.index = handle.token.index;
	pending.generation = boot->generation;
	pending.minimum_response_length = answer_size;
	pending.maximum_response_length = answer_size;
	kern_memset(&message, 0, sizeof(message));
	message.opcode = pending.opcode;
	message.group = pending.group;
	message.version = pending.response_version;
	message.queue = pending.queue;
	message.index = pending.index;
	message.generation = pending.generation;
	message.payload = response;
	message.payload_length = response_length;

	/* Decodes the answer and clears the copy. */
	result = drv_intel_wifi_protocol_nvm_query_decode(
		&message, &pending, &boot->nvm);
	kern_memset(response, 0, sizeof(response));
	if (result != INTEL_WIFI_PROTOCOL_OK) {
		result = iwifi_boot_protocol_result(result);
		return result;
	}

	/* Succeeded: the NVM answer is decoded. */
	boot->nvm_valid = 1U;
	return INTEL_WIFI_BOOT_OK;
}

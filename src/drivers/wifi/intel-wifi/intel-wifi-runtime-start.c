/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private operational firmware coordinator.
 */

#include "intel-wifi-runtime-start.h"
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>

#include <uapi/errno.h>

/*
 * The largest country answer of versions 5 and 6: the 20-byte header and up
 * to 110 channel words.  The answer buffer is sized for the longer version-10
 * answer of the images that send it.
 *
 * Value referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h (struct
 * iwl_mcc_update_resp_v4).
 */
#define IWIFI_RUNTIME_START_MCC_V6_RESPONSE_MAX \
	(INTEL_WIFI_RUNTIME_START_MCC_RESPONSE_MIN + \
	 INTEL_WIFI_RUNTIME_COUNTRY_CHANNEL_LIMIT * 4U)

/*
 * The notifications of the operational start, in the order they arrive; 0 is
 * none of them.
 */
enum iwifi_runtime_start_notification {
	IWIFI_RUNTIME_START_NOTIFICATION_ALIVE = 1,
	IWIFI_RUNTIME_START_NOTIFICATION_PNVM = 2,
	IWIFI_RUNTIME_START_NOTIFICATION_INIT = 3
};

static int iwifi_runtime_start_ops_valid(const struct intel_wifi_runtime_start_ops *ops);
static int iwifi_runtime_start_table_count_valid(int chooses_variant, size_t count);
static int iwifi_runtime_start_table_pinned(const struct intel_wifi_protocol_command_table *table, int chooses_variant);
static void iwifi_runtime_start_run_state_clear(struct intel_wifi_runtime_start *session);
static uint32_t iwifi_runtime_start_next_generation(uint32_t generation);
static int iwifi_runtime_start_load_and_profile(struct intel_wifi_runtime_start *session);
static const char *iwifi_runtime_start_firmware_failure_reason(int error);
static void iwifi_runtime_start_firmware_failure_log(const struct intel_wifi_runtime_start *session, int error);
static int iwifi_runtime_start_runtime_result(int result);
static int iwifi_runtime_start_fail(struct intel_wifi_runtime_start *session, int result);
static void iwifi_runtime_start_release_files(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_stop_and_release(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_prepare_dma(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_device(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_wait_notification(struct intel_wifi_runtime_start *session, enum iwifi_runtime_start_notification expected, uint64_t timeout);
static int iwifi_runtime_start_deadline(struct intel_wifi_runtime_start *session, uint64_t timeout, uint64_t *now, uint64_t *deadline);
static int iwifi_runtime_start_receive(struct intel_wifi_runtime_start *session, uint64_t deadline, struct intel_wifi_event *event, struct intel_wifi_protocol_message *message);
static int iwifi_runtime_start_notification_kind(const struct intel_wifi_protocol_message *message);
static int iwifi_runtime_start_notification_duplicate(const struct intel_wifi_runtime_start *session, int kind);
static int iwifi_runtime_start_notification_accept(struct intel_wifi_runtime_start *session, int kind, const struct intel_wifi_protocol_message *message);
static int iwifi_runtime_start_protocol_result(int result);
static int iwifi_runtime_start_select_and_publish_pnvm(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_pnvm_absent(const struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_sku_zero(const struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_publish_pnvm_and_wait(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_prepare_pnvm(struct intel_wifi_runtime_start *session, const struct intel_wifi_pnvm_manifest *manifest);
static int iwifi_runtime_start_init_firmware(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_send_stage_select(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_submit(struct intel_wifi_runtime_start *session, const struct intel_wifi_command_request *request, struct intel_wifi_command_handle *handle, uint64_t *deadline);
static int iwifi_runtime_start_command_result(int result);
static int iwifi_runtime_start_wait_command(struct intel_wifi_runtime_start *session, uint64_t deadline, uint8_t *response, size_t response_capacity, size_t *response_length);
static uint32_t iwifi_runtime_start_get_le32(const uint8_t *bytes);
static int iwifi_runtime_start_send_nvm_handoff(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_commands(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_commands_locked(struct intel_wifi_runtime_start *session);
static int iwifi_runtime_start_send_step(struct intel_wifi_runtime_start *session, enum intel_wifi_runtime_step step, const struct intel_wifi_runtime_command *command);

/*
 * Copies the read-NVM outputs into one idle operational session.
 */
int
drv_intel_wifi_runtime_start_init(
	struct intel_wifi_runtime_start *session,
	const struct intel_wifi_runtime_start_ops *ops,
	void *argument,
	struct drv_dma_device *dma_device,
	struct intel_wifi_mmio *mmio,
	struct intel_wifi_trans *trans,
	const struct intel_wifi_device *device,
	uint16_t hardware_revision,
	const struct intel_wifi_protocol_command_table *command_table,
	const struct intel_wifi_protocol_nvm *nvm,
	int ltr_enabled,
	uint32_t generation_seed)
{
	struct intel_wifi_protocol_command_table copied_table;
	size_t table_length;
	uint16_t rf_type;
	uint16_t mac_type;
	int valid;
	int result;

	/* Refuses a missing session. */
	if (session == NULL)
		return INTEL_WIFI_RUNTIME_START_INVALID;

	/* Refuses incomplete controller operations. */
	valid = iwifi_runtime_start_ops_valid(ops);
	if (!valid)
		return INTEL_WIFI_RUNTIME_START_INVALID;

	/* Refuses missing controller objects and missing read-NVM outputs. */
	if (dma_device == NULL ||
	    mmio == NULL ||
	    trans == NULL ||
	    command_table == NULL ||
	    command_table->bytes == NULL ||
	    device == NULL ||
	    nvm == NULL) {
		return INTEL_WIFI_RUNTIME_START_INVALID;
	}

	/* Refuses a transport of another generation than the AX210 one. */
	if (drv_intel_wifi_trans_gen2_of(trans) == NULL)
		return INTEL_WIFI_RUNTIME_START_INVALID;

	/*
	 * Takes the radio type the adapter's table row names, or for a row that
	 * chooses its board variant the radio the MMIO state was bound to.
	 */
	rf_type = device->rf_type;
	if (device->chooses_variant != 0U) {
		rf_type = mmio->profile.rf_type;

		/* Refuses a radio that has not been bound yet. */
		if (rf_type == INTEL_WIFI_ANY)
			return INTEL_WIFI_RUNTIME_START_INVALID;
	}

	/* Refuses an LTR choice other than 0 or 1 and an unset seed. */
	if ((ltr_enabled != 0 && ltr_enabled != 1) ||
	    generation_seed == 0U) {
		return INTEL_WIFI_RUNTIME_START_INVALID;
	}

	/*
	 * Refuses a table of another size: a row without a variant has the one
	 * table length it always had, a row that chooses a variant takes the
	 * length of one of the pinned images, and the run compares it with the
	 * chosen variant's image.  The table must fit the session's buffer.
	 */
	valid = iwifi_runtime_start_table_count_valid(
		device->chooses_variant != 0U, command_table->count);
	if (!valid ||
	    (size_t)command_table->count * 4U >
		    sizeof(session->command_version_bytes)) {
		return INTEL_WIFI_RUNTIME_START_INVALID;
	}
	table_length = (size_t)command_table->count * 4U;

	/*
	 * Refuses a MAC type the row is not built for; a row that chooses its
	 * variant takes any here and the run checks the variant's.
	 */
	mac_type = (uint16_t)((hardware_revision & 0xfff0U) >> 4);
	valid = drv_intel_wifi_device_mac_accepted(device, NULL, mac_type);
	if (!valid)
		return INTEL_WIFI_RUNTIME_START_INVALID;

	/* Refuses an MMIO state bound to another MAC or radio. */
	if (mmio->profile.mac_type != mac_type ||
	    mmio->profile.rf_type != rf_type) {
		return INTEL_WIFI_RUNTIME_START_INVALID;
	}

	/*
	 * Owns the exact table instead of retaining the boot coordinator's
	 * view.
	 */
	kern_memset(session, 0, sizeof(*session));
	kern_memcpy(session->command_version_bytes, command_table->bytes,
	       table_length);

	/* Describes the copied bytes as a table. */
	result = drv_intel_wifi_protocol_command_table_parse(
		session->command_version_bytes, table_length, &copied_table);
	if (result != INTEL_WIFI_PROTOCOL_OK) {
		kern_memset(session, 0, sizeof(*session));
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;
	}

	/* Requires the table to be one of the pinned images'. */
	result = iwifi_runtime_start_table_pinned(
		&copied_table, device->chooses_variant != 0U);
	if (result != INTEL_WIFI_PROTOCOL_OK) {
		kern_memset(session, 0, sizeof(*session));
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;
	}

	/* Records everything the session runs against. */
	session->ops = ops;
	session->argument = argument;
	session->dma_device = dma_device;
	session->mmio = mmio;
	session->trans = trans;
	session->device = device;
	session->hardware_revision = hardware_revision;
	session->rf_type = rf_type;
	session->generation = generation_seed;
	session->nvm = *nvm;

	/*
	 * Starts without a board variant and with the scratch MAC id taken from
	 * the silicon revision; the controller changes them between init and
	 * run.
	 */
	session->variant = NULL;
	session->scratch_revision = hardware_revision;
	session->command_version_length = table_length;
	session->reset_handshake_done = 0U;

	/* Stores the LTR choice as a flag. */
	if (ltr_enabled)
		session->ltr_enabled = 1U;
	else
		session->ltr_enabled = 0U;

	/* Succeeded: the session can run. */
	session->state = INTEL_WIFI_RUNTIME_START_STATE_IDLE;
	return INTEL_WIFI_RUNTIME_START_OK;
}

/*
 * Starts a fresh operational image and retains its live session ownership.
 */
int
drv_intel_wifi_runtime_start_run(
	struct intel_wifi_runtime_start *session)
{
	uint16_t mac_type;
	int valid;
	int result;

	/* Admits only an idle session that holds no DMA and no files. */
	if (session == NULL ||
	    session->state != INTEL_WIFI_RUNTIME_START_STATE_IDLE ||
	    session->dma.device != NULL ||
	    session->files_loaded) {
		return INTEL_WIFI_RUNTIME_START_INVALID;
	}

	/*
	 * Refuses a row that chooses its board variant when no variant is set
	 * or the silicon is not the variant's.
	 */
	if (session->device->chooses_variant != 0U) {
		mac_type = (uint16_t)((session->hardware_revision & 0xfff0U) >> 4);
		valid = drv_intel_wifi_device_mac_accepted(
			session->device, session->variant, mac_type);
		if (session->variant == NULL || !valid)
			return INTEL_WIFI_RUNTIME_START_INVALID;
	}

	/* Starts a new run in a new hardware epoch. */
	iwifi_runtime_start_run_state_clear(session);
	session->state = INTEL_WIFI_RUNTIME_START_STATE_STARTING;
	session->generation =
		iwifi_runtime_start_next_generation(session->generation);

	/* Loads the files and builds the operational profile. */
	result = iwifi_runtime_start_load_and_profile(session);
	if (result != INTEL_WIFI_RUNTIME_START_OK) {
		result = iwifi_runtime_start_fail(session, result);
		return result;
	}

	/* Copies the firmware and the rings into DMA memory. */
	result = iwifi_runtime_start_prepare_dma(session);
	if (result != INTEL_WIFI_RUNTIME_START_OK) {
		result = iwifi_runtime_start_fail(session, result);
		return result;
	}

	/* Opens the controller's receive path for this epoch. */
	result = session->ops->boot.receive_epoch_begin(session->argument,
							session->generation);
	if (result != 0) {
		result = iwifi_runtime_start_fail(
			session, INTEL_WIFI_RUNTIME_START_IO);
		return result;
	}

	/* Starts the exact Gen3 transport. */
	result = iwifi_runtime_start_device(session);
	if (result != INTEL_WIFI_RUNTIME_START_OK) {
		result = iwifi_runtime_start_fail(session, result);
		return result;
	}

	/* Accepts one ALIVE of this generation. */
	result = iwifi_runtime_start_wait_notification(
		session, IWIFI_RUNTIME_START_NOTIFICATION_ALIVE,
		INTEL_WIFI_RUNTIME_START_ALIVE_TIMEOUT_US);
	if (result != INTEL_WIFI_RUNTIME_START_OK) {
		result = iwifi_runtime_start_fail(session, result);
		return result;
	}

	/* Firmware images are retired only after exact ALIVE acceptance. */
	drv_intel_wifi_dma_release_boot_images(&session->dma);

	/* Publishes the PNVM sections of the board ALIVE named. */
	result = iwifi_runtime_start_select_and_publish_pnvm(session);
	if (result != INTEL_WIFI_RUNTIME_START_OK) {
		result = iwifi_runtime_start_fail(session, result);
		return result;
	}

	/* Runs the operational initialization handshake. */
	result = iwifi_runtime_start_init_firmware(session);
	if (result != INTEL_WIFI_RUNTIME_START_OK) {
		result = iwifi_runtime_start_fail(session, result);
		return result;
	}

	/* Sends the runtime commands. */
	result = iwifi_runtime_start_commands(session);
	if (result != INTEL_WIFI_RUNTIME_START_OK) {
		result = iwifi_runtime_start_fail(session, result);
		return result;
	}

	/* Enables the interrupts of the running firmware. */
	result = drv_intel_wifi_trans_enable_interrupts(session->trans, 1);
	if (result != INTEL_WIFI_TRANS_OK) {
		result = iwifi_runtime_start_fail(
			session, INTEL_WIFI_RUNTIME_START_TRANSPORT);
		return result;
	}

	/* Succeeded: the firmware runs and the session keeps its ownership. */
	iwifi_runtime_start_release_files(session);
	session->state = INTEL_WIFI_RUNTIME_START_STATE_RUNNING;
	session->last_error = INTEL_WIFI_RUNTIME_START_OK;
	return INTEL_WIFI_RUNTIME_START_OK;
}

/*
 * Stops one live session across the checked IRQ/reset/DMA boundary.
 */
int
drv_intel_wifi_runtime_start_stop(
	struct intel_wifi_runtime_start *session)
{
	int result;

	/* Admits only a running session that holds its DMA. */
	if (session == NULL ||
	    session->state != INTEL_WIFI_RUNTIME_START_STATE_RUNNING ||
	    !session->dma_prepared) {
		return INTEL_WIFI_RUNTIME_START_INVALID;
	}

	/* A stop that must be retried leaves the session as it is. */
	result = iwifi_runtime_start_stop_and_release(session);
	if (result == INTEL_WIFI_RUNTIME_START_STOP_REQUIRED)
		return result;

	/* Reports a stop that ended with an error. */
	session->state = INTEL_WIFI_RUNTIME_START_STATE_IDLE;
	session->last_error = (uint8_t)result;
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Succeeded: the device is stopped and the DMA released. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/*
 * Retries a stop which retained DMA because drain/reset was not proven.
 */
int
drv_intel_wifi_runtime_start_cleanup(
	struct intel_wifi_runtime_start *session)
{
	int result;

	/* Admits only a session waiting for a stop retry. */
	if (session == NULL ||
	    (session->state != INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED &&
	     session->state !=
		     INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED_NO_DMA) ||
	    (!session->dma_prepared && !session->hardware_touched)) {
		return INTEL_WIFI_RUNTIME_START_INVALID;
	}

	/* A stop that must be retried again leaves the session as it is. */
	result = iwifi_runtime_start_stop_and_release(session);
	if (result == INTEL_WIFI_RUNTIME_START_STOP_REQUIRED)
		return result;

	/* Reports a stop that ended with an error. */
	session->state = INTEL_WIFI_RUNTIME_START_STATE_IDLE;
	session->last_error = (uint8_t)result;
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Succeeded: the device is stopped and the DMA released. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/*
 * Copies the retained MCC response only from a live completed session.
 */
int
drv_intel_wifi_runtime_start_mcc(
	const struct intel_wifi_runtime_start *session,
	struct intel_wifi_runtime_mcc *mcc)
{
	/* Refuses a session that is not running or holds no MCC response. */
	if (session == NULL ||
	    mcc == NULL ||
	    session->state != INTEL_WIFI_RUNTIME_START_STATE_RUNNING ||
	    !session->mcc_valid) {
		return INTEL_WIFI_RUNTIME_START_INVALID;
	}

	/* Succeeded: copies the response. */
	*mcc = session->mcc;
	return INTEL_WIFI_RUNTIME_START_OK;
}

/*
 * Reports whether every controller-owned operation the session calls is
 * present: 1 when it is, 0 when not.
 */
static int
iwifi_runtime_start_ops_valid(
	const struct intel_wifi_runtime_start_ops *ops)
{
	/* Rejects missing operations. */
	if (ops == NULL)
		return 0;

	/* Rejects operations without the receive path or the transport bind. */
	if (ops->boot.receive_epoch_begin == NULL ||
	    ops->boot.transport_bind == NULL ||
	    ops->boot.receive_event == NULL) {
		return 0;
	}

	/*
	 * Rejects operations without the PNVM doorbell or the post-ALIVE step.
	 */
	if (ops->boot.publish_pnvm == NULL || ops->boot.after_alive == NULL)
		return 0;

	/* Rejects operations without the interrupt drain or the clock. */
	if (ops->boot.interrupt_drain == NULL || ops->boot.clock_us == NULL)
		return 0;

	/* Rejects operations that cannot hold or release the NIC. */
	if (ops->wake_hold == NULL || ops->wake_release == NULL)
		return 0;

	/* Refuses ops which cannot end the DMA ownership after a reset. */
	if (ops->boot.bus_master_disable == NULL)
		return 0;

	/* The operations are complete. */
	return 1;
}

/*
 * Reports whether a table of this many entries can be one of the pinned
 * images': 1 when it can, 0 when not.  A row that chooses its variant takes
 * the entry count of any of the three pinned command sets, the others only
 * the first one's.
 */
static int
iwifi_runtime_start_table_count_valid(
	int chooses_variant,
	size_t count)
{
	/* Accepts the one count a row without a variant has. */
	if (count == INTEL_WIFI_PROTOCOL_API89_COMMAND_COUNT)
		return 1;

	/* Accepts the counts of the other two pinned command sets. */
	if (chooses_variant &&
	    (count == INTEL_WIFI_PROTOCOL_API100_COMMAND_COUNT ||
	     count == INTEL_WIFI_PROTOCOL_CORE107_COMMAND_COUNT)) {
		return 1;
	}

	/* Refuses any other count. */
	return 0;
}

/*
 * Checks a table against the pinned images' command sets: the API 89 one, and
 * for a row that chooses its variant also the API 100 one and the core 107 one
 * with the entry count that goes with it.  Returns an
 * INTEL_WIFI_PROTOCOL_* result.
 */
static int
iwifi_runtime_start_table_pinned(
	const struct intel_wifi_protocol_command_table *table,
	int chooses_variant)
{
	int result;

	/* Takes the API 89 table. */
	result = drv_intel_wifi_protocol_command_table_validate_api89(table);
	if (result == INTEL_WIFI_PROTOCOL_OK || !chooses_variant)
		return result;

	/* Takes the API 100 table. */
	result = drv_intel_wifi_protocol_command_table_validate_api100(table);
	if (result == INTEL_WIFI_PROTOCOL_OK &&
	    table->count == INTEL_WIFI_PROTOCOL_API100_COMMAND_COUNT) {
		return INTEL_WIFI_PROTOCOL_OK;
	}

	/* Takes the core 107 table. */
	result = drv_intel_wifi_protocol_command_table_validate_core107(table);
	if (result == INTEL_WIFI_PROTOCOL_OK &&
	    table->count == INTEL_WIFI_PROTOCOL_CORE107_COMMAND_COUNT) {
		return INTEL_WIFI_PROTOCOL_OK;
	}

	/* Refuses a table that is none of them. */
	return INTEL_WIFI_PROTOCOL_UNSUPPORTED;
}

/* Clears one stopped run without discarding copied read-NVM inputs. */
static void
iwifi_runtime_start_run_state_clear(
	struct intel_wifi_runtime_start *session)
{
	kern_memset(&session->files, 0, sizeof(session->files));
	kern_memset(&session->dma, 0, sizeof(session->dma));
	kern_memset(&session->commands, 0, sizeof(session->commands));
	kern_memset(&session->alive, 0, sizeof(session->alive));
	kern_memset(&session->profile, 0, sizeof(session->profile));
	kern_memset(&session->runtime, 0, sizeof(session->runtime));
	kern_memset(&session->mcc, 0, sizeof(session->mcc));
	kern_memset(session->event_bytes, 0, sizeof(session->event_bytes));
	kern_memset(session->response_bytes, 0, sizeof(session->response_bytes));
	session->files_loaded = 0U;
	session->dma_prepared = 0U;
	session->dma_exposed = 0U;
	session->hardware_touched = 0U;
	session->transport_bound = 0U;
	session->commands_initialized = 0U;
	session->alive_accepted = 0U;
	session->pnvm_accepted = 0U;
	session->init_accepted = 0U;
	session->profile_valid = 0U;
	session->mcc_valid = 0U;
	session->wake_held = 0U;
	session->reset_handshake_done = 0U;
	session->last_error = INTEL_WIFI_RUNTIME_START_OK;
}

/* Returns the hardware epoch after generation, skipping zero as invalid. */
static uint32_t
iwifi_runtime_start_next_generation(
	uint32_t generation)
{
	/* Skips zero when the counter wraps. */
	generation++;
	if (generation == 0U)
		generation = 1U;

	/* Reports the next epoch. */
	return generation;
}

/*
 * Names why a firmware file could not be loaded, or NULL for a reason with
 * no wording of its own.
 */
static const char *
iwifi_runtime_start_firmware_failure_reason(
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
iwifi_runtime_start_firmware_failure_log(
	const struct intel_wifi_runtime_start *session,
	int error)
{
	char path[128];
	const char *reason;
	int named;

	/* Builds the name of the image, as a variant or a row spells it. */
	named = 0;
	if (session->variant != NULL) {
		named = drv_intel_wifi_variant_firmware_name(
			session->variant, path, sizeof(path)) == 0;
	} else if (session->device != NULL &&
		   session->device->firmware_prefix != NULL) {
		kern_snprintf(path, sizeof(path), "intel/iwlwifi/%s-%u..%u.ucode",
			      session->device->firmware_prefix,
			      (unsigned int)session->device->api_min,
			      (unsigned int)session->device->api_max);
		named = 1;
	}
	if (!named)
		kern_snprintf(path, sizeof(path), "(unnamed)");

	/* Logs the file and the reason. */
	reason = iwifi_runtime_start_firmware_failure_reason(error);
	if (reason != NULL) {
		kern_logf("intel-wifi: firmware file /lib/firmware/%s %s\n",
			  path, reason);
	} else {
		kern_logf("intel-wifi: firmware file /lib/firmware/%s could "
			  "not be loaded error=%d\n", path, error);
	}
}

/* Reloads the exact artifact and builds a non-DQA operational profile. */
static int
iwifi_runtime_start_load_and_profile(
	struct intel_wifi_runtime_start *session)
{
	struct intel_wifi_protocol_command_table table;
	const struct intel_wifi_firmware_image_id *image;
	size_t length;
	size_t offset;
	int result;

	/*
	 * Loads the board variant's pinned image, or the row's; the variant's
	 * image has the entry count of the table the first boot read.
	 */
	if (session->variant != NULL) {
		image = drv_intel_wifi_firmware_variant_image(session->variant);
		if (image == NULL ||
		    image->command_count == 0U ||
		    (size_t)image->command_count * 4U !=
			    session->command_version_length) {
			return INTEL_WIFI_RUNTIME_START_FIRMWARE;
		}
		result = drv_intel_wifi_firmware_files_load_variant(
			&session->files, session->variant);
	} else {
		result = drv_intel_wifi_firmware_files_load(&session->files,
							    session->device);
	}

	/* Marks ownership before inspecting any borrowed member. */
	if (result != 0) {
		iwifi_runtime_start_firmware_failure_log(session, result);
		return INTEL_WIFI_RUNTIME_START_FIRMWARE;
	}
	session->files_loaded = 1U;

	/* Requires the exact image buffer. */
	if (session->files.ucode_bytes == NULL ||
	    session->files.ucode_size == 0U) {
		return INTEL_WIFI_RUNTIME_START_FIRMWARE;
	}

	/*
	 * Requires the exact PNVM buffer of every row but a variant whose
	 * firmware takes no platform data, which has none to load.
	 */
	if (!iwifi_runtime_start_pnvm_absent(session) &&
	    (session->files.pnvm_bytes == NULL ||
	     session->files.pnvm_size == 0U)) {
		return INTEL_WIFI_RUNTIME_START_FIRMWARE;
	}

	/* Refuses a version record of another length. */
	offset = session->files.ucode_manifest.command_versions_offset;
	length = session->files.ucode_manifest.command_versions_length;
	if (length != session->command_version_length)
		return INTEL_WIFI_RUNTIME_START_FIRMWARE;

	/* Refuses a version record outside the image. */
	if (offset > session->files.ucode_size ||
	    length > session->files.ucode_size - offset) {
		return INTEL_WIFI_RUNTIME_START_FIRMWARE;
	}

	/* Refuses an image whose versions differ from the first boot's. */
	result = kern_memcmp(session->files.ucode_bytes + offset,
			     session->command_version_bytes, length);
	if (result != 0)
		return INTEL_WIFI_RUNTIME_START_FIRMWARE;

	/* Describes the copied bytes as a table. */
	result = drv_intel_wifi_protocol_command_table_parse(
		session->command_version_bytes, length, &table);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;

	/* Builds the profile from the image and the NVM. */
	result = drv_intel_wifi_runtime_profile_from_manifest(
		&session->files.ucode_manifest, &session->nvm,
		session->ltr_enabled, &session->profile);
	if (result != INTEL_WIFI_RUNTIME_OK) {
		result = iwifi_runtime_start_runtime_result(result);
		return result;
	}

	/* Selects the layouts of the commands the reloaded image lists. */
	result = drv_intel_wifi_fwapi_select(
		&table, &session->files.ucode_manifest, session->device,
		&session->api);
	if (result != INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;

	/*
	 * Takes the country answer layout of the image that runs, for an image
	 * of a board variant; the row's own image keeps the API 89 one.
	 */
	if (session->variant != NULL) {
		session->profile.country_response_version =
			session->api.mcc_response_layout;
	}

	/* Succeeded: the profile is valid. */
	session->profile_valid = 1U;
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Maps the runtime layer's outcomes to the session's results. */
static int
iwifi_runtime_start_runtime_result(
	int result)
{
	/* A runtime success or completion is a session success. */
	if (result == INTEL_WIFI_RUNTIME_OK ||
	    result == INTEL_WIFI_RUNTIME_COMPLETE) {
		return INTEL_WIFI_RUNTIME_START_OK;
	}

	/* A runtime timeout is a session timeout. */
	if (result == INTEL_WIFI_RUNTIME_TIMEOUT)
		return INTEL_WIFI_RUNTIME_START_TIMEOUT;

	/* A repeat stays a repeat. */
	if (result == INTEL_WIFI_RUNTIME_DUPLICATE)
		return INTEL_WIFI_RUNTIME_START_DUPLICATE;

	/*
	 * A truncated, oversized or unsupported answer is a protocol failure.
	 */
	if (result == INTEL_WIFI_RUNTIME_TRUNCATED ||
	    result == INTEL_WIFI_RUNTIME_OVERSIZED ||
	    result == INTEL_WIFI_RUNTIME_UNSUPPORTED) {
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;
	}

	/* Any other outcome is a runtime failure. */
	return INTEL_WIFI_RUNTIME_START_RUNTIME;
}

/* Preserves the primary error while enforcing the checked stop boundary. */
static int
iwifi_runtime_start_fail(
	struct intel_wifi_runtime_start *session,
	int result)
{
	int cleanup_result;

	/*
	 * Releases immutable source files independently of device stop outcome.
	 */
	iwifi_runtime_start_release_files(session);
	session->last_error = (uint8_t)result;

	/* A stop that must be retried is reported before anything else. */
	cleanup_result = iwifi_runtime_start_stop_and_release(session);
	if (cleanup_result == INTEL_WIFI_RUNTIME_START_STOP_REQUIRED)
		return cleanup_result;
	session->state = INTEL_WIFI_RUNTIME_START_STATE_IDLE;

	/* Reports the run's own failure. */
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Reports a failed cleanup. */
	if (cleanup_result != INTEL_WIFI_RUNTIME_START_OK)
		return cleanup_result;

	/* Succeeded: the device is stopped and the DMA released. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Releases source-file ownership exactly once. */
static void
iwifi_runtime_start_release_files(
	struct intel_wifi_runtime_start *session)
{
	/* Nothing to release when no files are held. */
	if (!session->files_loaded)
		return;

	/* Releases the files. */
	drv_intel_wifi_firmware_files_release(&session->files);
	session->files_loaded = 0U;
}

/* Proves reset before retiring command metadata or releasing any DMA. */
static int
iwifi_runtime_start_stop_and_release(
	struct intel_wifi_runtime_start *session)
{
	uint32_t retired_generation;
	int command_result;
	int after_reset_result;
	int bus_master_result;
	int drain_result;
	int handshake_result;
	int wake_release_result;
	int quiesce_result;
	int stop_result;

	/* Releases the NIC if the session still holds it. */
	wake_release_result = 0;
	if (session->wake_held) {
		/* Marks the NIC released only when the release succeeded. */
		wake_release_result = session->ops->wake_release(session->argument);
		if (wake_release_result == 0)
			session->wake_held = 0U;
	}

	/* A prior no-DMA failure still requires a checked controller reset. */
	if (!session->dma_prepared) {
		/* Nothing to stop when the hardware was not touched. */
		if (!session->hardware_touched) {
			/* Reports a failed NIC release. */
			if (wake_release_result != 0)
				return INTEL_WIFI_RUNTIME_START_IO;

			/* Succeeded: there was nothing to stop. */
			return INTEL_WIFI_RUNTIME_START_OK;
		}

		/* Stops the device; a failure must be retried. */
		stop_result = drv_intel_wifi_mmio_stop(session->mmio);
		if (stop_result != INTEL_WIFI_MMIO_OK) {
			session->state =
				INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED_NO_DMA;
			return INTEL_WIFI_RUNTIME_START_STOP_REQUIRED;
		}

		/* The device is stopped; reports a failed NIC release. */
		session->hardware_touched = 0U;
		session->wake_held = 0U;
		if (wake_release_result != 0)
			return INTEL_WIFI_RUNTIME_START_IO;

		/* Succeeded: the device is stopped. */
		return INTEL_WIFI_RUNTIME_START_OK;
	}

	/*
	 * Never-exposed DMA is safe to free, but reset failure remains sticky.
	 */
	if (!session->dma_exposed && !session->transport_bound) {
		/* Stops a touched device and frees the DMA. */
		stop_result = INTEL_WIFI_MMIO_OK;
		if (session->hardware_touched)
			stop_result = drv_intel_wifi_mmio_stop(session->mmio);
		drv_intel_wifi_dma_release(&session->dma);
		session->dma_prepared = 0U;

		/* A failed stop must be retried. */
		if (stop_result != INTEL_WIFI_MMIO_OK) {
			session->state =
				INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED_NO_DMA;
			return INTEL_WIFI_RUNTIME_START_STOP_REQUIRED;
		}

		/* The device is stopped; reports a failed NIC release. */
		session->hardware_touched = 0U;
		session->wake_held = 0U;
		if (wake_release_result != 0)
			return INTEL_WIFI_RUNTIME_START_IO;

		/* Succeeded: the device is stopped and the DMA released. */
		return INTEL_WIFI_RUNTIME_START_OK;
	}

	/*
	 * Silences the interrupt handler and stops RX DMA on the device.  Bus
	 * mastering stays on here: the firmware may still be writing scan
	 * frames, and turning it off under that DMA hangs the integrated CNVi
	 * platform (BUG-158).
	 */
	drain_result = session->ops->boot.interrupt_drain(session->argument);
	quiesce_result = drv_intel_wifi_trans_quiesce(session->trans);

	/*
	 * Lets a firmware that was running on the BZ register set finish its
	 * own reset first, once per run; a wait that runs out is logged and
	 * the stop goes on.
	 *
	 * Procedure referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c
	 * (_iwl_trans_pcie_fw_reset_handshake).
	 */
	if (session->device->register_set == INTEL_WIFI_REGISTERS_BZ &&
	    session->alive_accepted &&
	    !session->reset_handshake_done) {
		session->reset_handshake_done = 1U;
		handshake_result = drv_intel_wifi_trans_gen2_reset_handshake(
			drv_intel_wifi_trans_gen2_of(session->trans),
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

	/*
	 * Resets the device; this stop's master-disable indication is observed
	 * afresh.
	 */
	session->mmio->master_disable_timed_out = 0;
	stop_result = drv_intel_wifi_mmio_stop(session->mmio);
	if (drain_result != 0 || stop_result != INTEL_WIFI_MMIO_OK) {
		session->state = INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED;

		/*
		 * Failed: the DMA and bus mastering are retained for the retry.
		 */
		return INTEL_WIFI_RUNTIME_START_STOP_REQUIRED;
	}

	/*
	 * Without the master-disable indication, a DMA write already issued may
	 * still land after the reset.  The first such stop keeps every DMA page
	 * and bus mastering and asks for a retry; by the retry, after another
	 * reset, nothing can be in flight (BUG-158).
	 */
	if (session->mmio->master_disable_timed_out &&
	    !session->dma_release_deferred) {
		session->dma_release_deferred = 1U;
		session->state = INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED;

		/* Failed: the DMA is retained for the retry. */
		return INTEL_WIFI_RUNTIME_START_STOP_REQUIRED;
	}

	/*
	 * Ends the device's DMA ownership now that the reset has stopped it.
	 * This is the barrier the DMA release below relies on.
	 */
	bus_master_result = session->ops->boot.bus_master_disable(
		session->argument);
	if (bus_master_result != 0) {
		session->state = INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED;

		/* Failed: the DMA is retained until bus mastering is off. */
		return INTEL_WIFI_RUNTIME_START_STOP_REQUIRED;
	}

	/* This stop frees the DMA, deferred before or not. */
	session->dma_release_deferred = 0U;

	/*
	 * A command still outstanding when the stop began is not a failure of
	 * the stop: RX DMA went idle and the reset made every doorbell
	 * unobservable, so the command reset below retires it.  Treating it as
	 * a failure left the recovery stop reporting EIO (BUG-158).
	 */
	if (quiesce_result == INTEL_WIFI_TRANS_FAILED)
		quiesce_result = INTEL_WIFI_TRANS_OK;

	/* Retires the transport's command ownership. */
	after_reset_result =
		drv_intel_wifi_trans_command_after_device_reset(session->trans);
	command_result = INTEL_WIFI_COMMAND_OK;

	/* Retires the command tokens once the transport is clean. */
	if (after_reset_result == INTEL_WIFI_TRANS_OK &&
	    session->commands_initialized) {
		retired_generation = iwifi_runtime_start_next_generation(
			session->generation);
		command_result = drv_intel_wifi_command_after_device_reset(
			&session->commands, retired_generation);
	}

	/* Frees the DMA and forgets every ownership of the run. */
	drv_intel_wifi_dma_release(&session->dma);
	session->dma_prepared = 0U;
	session->dma_exposed = 0U;
	session->hardware_touched = 0U;
	session->transport_bound = 0U;
	session->commands_initialized = 0U;
	session->wake_held = 0U;

	/* Reports a transport that failed to quiesce or to clean up. */
	if (quiesce_result != INTEL_WIFI_TRANS_OK ||
	    after_reset_result != INTEL_WIFI_TRANS_OK) {
		return INTEL_WIFI_RUNTIME_START_TRANSPORT;
	}

	/* Reports command tokens that failed to retire. */
	if (command_result != INTEL_WIFI_COMMAND_OK)
		return INTEL_WIFI_RUNTIME_START_COMMAND;

	/* Reports a failed NIC release. */
	if (wake_release_result != 0)
		return INTEL_WIFI_RUNTIME_START_IO;

	/* Succeeded: the device is stopped and the DMA released. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Copies firmware and all runtime rings into controller-owned DMA. */
static int
iwifi_runtime_start_prepare_dma(
	struct intel_wifi_runtime_start *session)
{
	struct intel_wifi_dma_image_limits limits;
	const struct intel_wifi_firmware_image_id *image;
	int result;

	/*
	 * Allocates and fills the DMA memory of the run, with the sizes of the
	 * board variant's pinned image when the row chooses a variant.
	 */
	if (session->variant != NULL) {
		image = drv_intel_wifi_firmware_variant_image(session->variant);
		if (image == NULL)
			return INTEL_WIFI_RUNTIME_START_DMA;
		kern_memset(&limits, 0, sizeof(limits));
		limits.firmware_length = image->size;
		limits.loader_length = image->iml_length;
		limits.completion_ring_size =
			drv_intel_wifi_dma_rx_completion_ring_size(
				session->device);
		limits.mac_type = session->variant->mac_type;
		limits.mac_type_alternate = session->variant->mac_type_alternate;
		result = drv_intel_wifi_dma_prepare_boot_limits(
			session->dma_device, session->files.ucode_bytes,
			session->files.ucode_size,
			&session->files.ucode_manifest,
			session->scratch_revision, &limits, &session->dma);
	} else {
		result = drv_intel_wifi_dma_prepare_boot(
			session->dma_device, session->files.ucode_bytes,
			session->files.ucode_size,
			&session->files.ucode_manifest,
			session->hardware_revision, &session->dma);
	}
	if (result != 0)
		return INTEL_WIFI_RUNTIME_START_DMA;

	/* Succeeded: the DMA memory is prepared. */
	session->dma_prepared = 1U;
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Starts the exact Gen3 transport for this operational epoch. */
static int
iwifi_runtime_start_device(
	struct intel_wifi_runtime_start *session)
{
	struct intel_wifi_mmio_boot mmio_boot;
	const struct intel_wifi_firmware_image_id *image;
	struct intel_wifi_transport *transport;
	size_t iml_length;
	size_t index;
	int result;

	/* Executes the checked card-ready, reset, and APM sequence. */
	session->hardware_touched = 1U;
	result = drv_intel_wifi_mmio_take_ownership(session->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return INTEL_WIFI_RUNTIME_START_MMIO;

	/* Resets the device. */
	result = drv_intel_wifi_mmio_sw_reset(session->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return INTEL_WIFI_RUNTIME_START_MMIO;

	/* Powers the MAC clock. */
	result = drv_intel_wifi_mmio_apm_init(session->mmio);
	if (result != INTEL_WIFI_MMIO_OK)
		return INTEL_WIFI_RUNTIME_START_MMIO;

	/* Binds the sole controller transport before exposing ring storage. */
	result = session->ops->boot.transport_bind(
		session->argument, &session->dma, session->mmio,
		session->trans, session->generation);
	if (result != 0)
		return INTEL_WIFI_RUNTIME_START_TRANSPORT;
	session->transport_bound = 1U;

	/* The ring setup before the firmware runs is the AX210 generation's. */
	transport = drv_intel_wifi_trans_gen2_of(session->trans);
	if (transport == NULL)
		return INTEL_WIFI_RUNTIME_START_TRANSPORT;

	/* Routes the interrupts. */
	result = drv_intel_wifi_trans_gen2_configure_msix(transport);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return INTEL_WIFI_RUNTIME_START_TRANSPORT;

	/* Treats partial ring publication as device DMA ownership. */
	session->dma_exposed = 1U;
	result = drv_intel_wifi_trans_gen2_initialize_rings(transport);
	if (result != INTEL_WIFI_TRANSPORT_OK)
		return INTEL_WIFI_RUNTIME_START_TRANSPORT;

	/* Refuses DMA memory without every receive buffer. */
	if (session->dma.rx_buffer_count != INTEL_WIFI_RX_RING_SIZE)
		return INTEL_WIFI_RUNTIME_START_DMA;

	/* Publishes every exact RX buffer before firmware can configure RFH. */
	for (index = 0U; index < session->dma.rx_buffer_count; index++) {
		/* Refuses a receive buffer without an address. */
		if (session->dma.rx_buffer[index].address == NULL ||
		    session->dma.rx_buffer[index].device_address == 0U) {
			return INTEL_WIFI_RUNTIME_START_DMA;
		}

		/* Publishes the buffer's descriptor. */
		result = drv_intel_wifi_trans_gen2_publish_rx_descriptor(
			transport, (uint16_t)index,
			session->dma.rx_buffer[index].device_address);
		if (result != INTEL_WIFI_TRANSPORT_OK)
			return INTEL_WIFI_RUNTIME_START_TRANSPORT;
	}

	/*
	 * Enables the firmware's interrupts; the first RX credit waits for the
	 * hardware-ALIVE cause.
	 */
	result = drv_intel_wifi_trans_enable_interrupts(session->trans, 0);
	if (result != INTEL_WIFI_TRANS_OK)
		return INTEL_WIFI_RUNTIME_START_TRANSPORT;

	/*
	 * Publishes context and IML only after rings and interrupts are ready.
	 */
	iml_length = INTEL_WIFI_MMIO_LOADER_IMAGE_SIZE;
	if (session->variant != NULL) {
		image = drv_intel_wifi_firmware_variant_image(session->variant);
		if (image == NULL)
			return INTEL_WIFI_RUNTIME_START_DMA;
		iml_length = image->iml_length;
	}
	if (session->dma.context.device_address == 0U ||
	    session->dma.iml.device_address == 0U ||
	    session->dma.iml.size != iml_length) {
		return INTEL_WIFI_RUNTIME_START_DMA;
	}

	/* Describes the boot context and the loader to the MMIO layer. */
	kern_memset(&mmio_boot, 0, sizeof(mmio_boot));
	mmio_boot.context_address = session->dma.context.device_address;
	mmio_boot.iml_address = session->dma.iml.device_address;
	mmio_boot.iml_size = (uint32_t)session->dma.iml.size;

	/* Starts the firmware. */
	result = drv_intel_wifi_mmio_publish_gen3(session->mmio, &mmio_boot);
	if (result != INTEL_WIFI_MMIO_OK)
		return INTEL_WIFI_RUNTIME_START_MMIO;

	/* Succeeded: the firmware boots. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Waits finitely for one expected notification in this hardware epoch. */
static int
iwifi_runtime_start_wait_notification(
	struct intel_wifi_runtime_start *session,
	enum iwifi_runtime_start_notification expected,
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
	result =
		iwifi_runtime_start_deadline(session, timeout, &now, &deadline);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/*
	 * Discards stale generations but never extends the original deadline.
	 */
	for (index = 0U; index < INTEL_WIFI_RUNTIME_START_EVENT_LIMIT;
	     index++) {
		/* Receives the next event. */
		result = iwifi_runtime_start_receive(session, deadline, &event,
						     &message);
		if (result != INTEL_WIFI_RUNTIME_START_OK)
			return result;

		/* Skips an event of an earlier generation. */
		if (message.generation != session->generation)
			continue;

		/* Refuses a command answer while a notification is awaited. */
		if ((event.queue & 0x80U) == 0U)
			return INTEL_WIFI_RUNTIME_START_PROTOCOL;

		/* Refuses a repeat of a notification already accepted. */
		kind = iwifi_runtime_start_notification_kind(&message);
		duplicate =
			iwifi_runtime_start_notification_duplicate(session, kind);
		if (duplicate)
			return INTEL_WIFI_RUNTIME_START_DUPLICATE;

		/* Skips a notification that is not part of the start order. */
		if (kind == 0)
			continue;

		/* Refuses a start notification out of order. */
		if (kind != (int)expected)
			return INTEL_WIFI_RUNTIME_START_PROTOCOL;

		/* Validates and records the awaited notification. */
		result = iwifi_runtime_start_notification_accept(
			session, kind, &message);
		return result;
	}

	/* The event budget ran out. */
	return INTEL_WIFI_RUNTIME_START_TIMEOUT;
}

/* Reads one monotonic start time and computes a checked absolute deadline. */
static int
iwifi_runtime_start_deadline(
	struct intel_wifi_runtime_start *session,
	uint64_t timeout,
	uint64_t *now,
	uint64_t *deadline)
{
	int result;

	/* Refuses a zero timeout and missing outputs. */
	if (timeout == 0U || now == NULL || deadline == NULL)
		return INTEL_WIFI_RUNTIME_START_INVALID;

	/* Reads the clock. */
	result = session->ops->boot.clock_us(session->argument, now);
	if (result != 0)
		return INTEL_WIFI_RUNTIME_START_IO;

	/* Refuses a deadline that overflows the clock. */
	if (*now > UINT64_MAX - timeout)
		return INTEL_WIFI_RUNTIME_START_IO;

	/* Succeeded: reports the deadline. */
	*deadline = *now + timeout;
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Receives and decodes one bounded event without assigning ownership. */
static int
iwifi_runtime_start_receive(
	struct intel_wifi_runtime_start *session,
	uint64_t deadline,
	struct intel_wifi_event *event,
	struct intel_wifi_protocol_message *message)
{
	struct intel_wifi_boot_received_event received;
	uint64_t now;
	int result;

	/* Lets the controller fill only the session-owned fixed buffer. */
	kern_memset(&received, 0, sizeof(received));
	result = session->ops->boot.receive_event(
		session->argument, deadline, session->event_bytes,
		sizeof(session->event_bytes), &received);
	if (result == INTEL_WIFI_BOOT_RECEIVE_TIMEOUT)
		return INTEL_WIFI_RUNTIME_START_TIMEOUT;
	if (result != INTEL_WIFI_BOOT_RECEIVE_OK)
		return INTEL_WIFI_RUNTIME_START_IO;

	/* Refuses an empty or oversized event and an unset generation. */
	if (received.length == 0U ||
	    received.length > sizeof(session->event_bytes) ||
	    received.generation == 0U) {
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;
	}

	/*
	 * Rejects a receiver which returned after the caller's fixed deadline.
	 */
	result = session->ops->boot.clock_us(session->argument, &now);
	if (result != 0)
		return INTEL_WIFI_RUNTIME_START_IO;
	if (now > deadline)
		return INTEL_WIFI_RUNTIME_START_TIMEOUT;

	/* Decodes the common RX envelope before attaching private metadata. */
	result = drv_intel_wifi_event_decode(session->event_bytes,
					      received.length, event);
	if (result != INTEL_WIFI_SUCCESS)
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;

	/* Refuses a payload that does not end where the event ends. */
	if (event->payload_offset > received.length ||
	    event->payload_length != received.length - event->payload_offset) {
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;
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
		&session->api, message->group, message->opcode,
		received.notification_version);
	message->flags = event->flags;
	message->queue = event->queue;
	message->index = event->index;
	message->generation = received.generation;
	message->payload = session->event_bytes + event->payload_offset;
	message->payload_length = event->payload_length;

	/* Succeeded: the event is decoded. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Classifies only notifications which participate in the start order. */
static int
iwifi_runtime_start_notification_kind(
	const struct intel_wifi_protocol_message *message)
{
	/* The ALIVE notification. */
	if (message->group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
	    message->opcode == INTEL_WIFI_PROTOCOL_ALIVE_OPCODE) {
		return IWIFI_RUNTIME_START_NOTIFICATION_ALIVE;
	}

	/* The PNVM-accepted notification. */
	if (message->group == INTEL_WIFI_PROTOCOL_FAMILY_REGULATORY_STORE &&
	    message->opcode == INTEL_WIFI_PROTOCOL_PNVM_ACCEPTED_OPCODE) {
		return IWIFI_RUNTIME_START_NOTIFICATION_PNVM;
	}

	/* The init-finished notification. */
	if (message->group == INTEL_WIFI_PROTOCOL_FAMILY_CLASSIC &&
	    message->opcode == INTEL_WIFI_PROTOCOL_INIT_FINISHED_OPCODE) {
		return IWIFI_RUNTIME_START_NOTIFICATION_INIT;
	}

	/* Any other notification is not part of the start order. */
	return 0;
}

/*
 * Reports whether a notification was already accepted in the current
 * generation: 1 when it was, 0 when not.
 */
static int
iwifi_runtime_start_notification_duplicate(
	const struct intel_wifi_runtime_start *session,
	int kind)
{
	/* A second ALIVE. */
	if (kind == IWIFI_RUNTIME_START_NOTIFICATION_ALIVE &&
	    session->alive_accepted) {
		return 1;
	}

	/* A second PNVM-accepted notification. */
	if (kind == IWIFI_RUNTIME_START_NOTIFICATION_PNVM &&
	    session->pnvm_accepted) {
		return 1;
	}

	/* A second init-finished notification. */
	if (kind == IWIFI_RUNTIME_START_NOTIFICATION_INIT &&
	    session->init_accepted) {
		return 1;
	}

	/* The notification is new. */
	return 0;
}

/* Validates and records one expected notification transactionally. */
static int
iwifi_runtime_start_notification_accept(
	struct intel_wifi_runtime_start *session,
	int kind,
	const struct intel_wifi_protocol_message *message)
{
	int result;

	/* Validates the notification by its kind and records a valid one. */
	if (kind == IWIFI_RUNTIME_START_NOTIFICATION_ALIVE) {
		/*
		 * Decodes ALIVE into the session.  A board variant's decoder
		 * also takes a SKU of all zeros, which means the board has no
		 * platform data.
		 */
		if (session->variant != NULL) {
			result = drv_intel_wifi_protocol_alive_decode_variant(
				message, session->generation, &session->alive);
		} else if (message->version ==
			   INTEL_WIFI_PROTOCOL_ALIVE_V8_VERSION) {
			result = drv_intel_wifi_protocol_alive_decode_v8(
				message, session->generation, &session->alive);
		} else {
			result = drv_intel_wifi_protocol_alive_decode(
				message, session->generation, &session->alive);
		}
		if (result == INTEL_WIFI_PROTOCOL_OK)
			session->alive_accepted = 1U;
	} else if (kind == IWIFI_RUNTIME_START_NOTIFICATION_PNVM) {
		/* Validates the PNVM-accepted notification. */
		result = drv_intel_wifi_protocol_pnvm_accepted(
			message, session->generation);
		if (result == INTEL_WIFI_PROTOCOL_OK)
			session->pnvm_accepted = 1U;
	} else if (kind == IWIFI_RUNTIME_START_NOTIFICATION_INIT) {
		/* Validates the init-finished notification. */
		result = drv_intel_wifi_init_finished_validate(
			message, session->generation);
		if (result == INTEL_WIFI_PROTOCOL_OK)
			session->init_accepted = 1U;
	} else {
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;
	}

	/* Reports a rejected notification. */
	result = iwifi_runtime_start_protocol_result(result);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Succeeded: the notification is recorded. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Maps all exact protocol rejections to the session's results. */
static int
iwifi_runtime_start_protocol_result(
	int result)
{
	/* A protocol success is a session success. */
	if (result == INTEL_WIFI_PROTOCOL_OK)
		return INTEL_WIFI_RUNTIME_START_OK;

	/* A repeat stays a repeat. */
	if (result == INTEL_WIFI_PROTOCOL_DUPLICATE)
		return INTEL_WIFI_RUNTIME_START_DUPLICATE;

	/* Any other rejection is a protocol failure. */
	return INTEL_WIFI_RUNTIME_START_PROTOCOL;
}

/*
 * Reports whether the board variant of this session has no platform data at
 * all: 1 for a variant whose firmware takes none, 0 for every other row.
 */
static int
iwifi_runtime_start_pnvm_absent(
	const struct intel_wifi_runtime_start *session)
{
	/* A row without a variant always has its own PNVM. */
	if (session->variant == NULL)
		return 0;

	/* Reports whether the variant is the one that takes none. */
	if (session->variant->pnvm_source == INTEL_WIFI_PNVM_NONE)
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
iwifi_runtime_start_sku_zero(
	const struct intel_wifi_runtime_start *session)
{
	/* Only a row that chooses a board variant may have a zero SKU. */
	if (session->variant == NULL)
		return 0;

	/* Any non-zero SKU word names a board. */
	if (session->alive.sku[0] != 0U ||
	    session->alive.sku[1] != 0U ||
	    session->alive.sku[2] != 0U) {
		return 0;
	}

	/* The three words are all zero. */
	return 1;
}

/*
 * Selects the accepted-ALIVE SKU and publishes copied PNVM segments, or an
 * empty set, or nothing at all.
 *
 * Procedure referenced: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/pnvm.c
 * (iwl_select_pnvm_source and iwl_pnvm_load: no step for a SKU of all zeros,
 * otherwise the doorbell is rung with or without sections).
 */
static int
iwifi_runtime_start_select_and_publish_pnvm(
	struct intel_wifi_runtime_start *session)
{
	struct intel_wifi_pnvm_manifest manifest;
	struct intel_wifi_board_signature sku;
	int result;

	/*
	 * A board that named no SKU has no platform-data step: the files are
	 * released and the transport goes on as after a published PNVM.
	 */
	if (iwifi_runtime_start_sku_zero(session)) {
		iwifi_runtime_start_release_files(session);
		result = session->ops->boot.after_alive(session->argument,
						       &session->alive);
		if (result != 0)
			return INTEL_WIFI_RUNTIME_START_IO;

		/* Succeeded: no radio tuning data is expected. */
		return INTEL_WIFI_RUNTIME_START_OK;
	}

	/*
	 * A variant whose firmware takes no platform data gets the doorbell
	 * with empty sections and no selection.
	 */
	if (iwifi_runtime_start_pnvm_absent(session)) {
		result = drv_intel_wifi_dma_prepare_pnvm_empty(&session->dma);
		if (result != 0)
			return INTEL_WIFI_RUNTIME_START_DMA;
		iwifi_runtime_start_release_files(session);
		return iwifi_runtime_start_publish_pnvm_and_wait(session);
	}

	/* Selects the platform image the reported SKU calls for. */
	kern_memset(&sku, 0, sizeof(sku));
	sku.data[0] = session->alive.sku[0];
	sku.data[1] = session->alive.sku[1];
	sku.data[2] = session->alive.sku[2];
	result = drv_intel_wifi_pnvm_select(
		session->files.pnvm_bytes, session->files.pnvm_size, &sku,
		session->mmio->profile.mac_type, session->rf_type, &manifest);

	/*
	 * An image's own PNVM that holds no data for this board's SKU goes on
	 * without sections, as the firmware accepts that; a PNVM file that
	 * holds none is refused.
	 */
	if ((result == INTEL_WIFI_MISSING ||
	     result == INTEL_WIFI_IDENTITY_MISMATCH) &&
	    session->files.pnvm_embedded) {
		kern_logf("intel-wifi: no PNVM data for sku %08x %08x %08x; "
			   "continuing without\n",
			   (unsigned)sku.data[0], (unsigned)sku.data[1],
			   (unsigned)sku.data[2]);
		result = drv_intel_wifi_dma_prepare_pnvm_empty(&session->dma);
		if (result != 0)
			return INTEL_WIFI_RUNTIME_START_DMA;
	} else if (result != INTEL_WIFI_SUCCESS) {
		return INTEL_WIFI_RUNTIME_START_FIRMWARE;
	} else {
		/*
		 * Copies every selected segment before releasing both source
		 * files.
		 */
		result = iwifi_runtime_start_prepare_pnvm(session, &manifest);
		if (result != 0)
			return INTEL_WIFI_RUNTIME_START_DMA;
	}
	iwifi_runtime_start_release_files(session);
	return iwifi_runtime_start_publish_pnvm_and_wait(session);
}

/*
 * Rings the PNVM doorbell, waits for the firmware to accept what the
 * doorbell announced, and applies the transport's post-ALIVE transition.
 */
static int
iwifi_runtime_start_publish_pnvm_and_wait(
	struct intel_wifi_runtime_start *session)
{
	int result;

	/* Synchronizes and rings the controller-owned PNVM doorbell. */
	result = session->ops->boot.publish_pnvm(session->argument,
						 &session->dma);
	if (result != 0)
		return INTEL_WIFI_RUNTIME_START_IO;

	/* Waits for the firmware to accept the sections. */
	result = iwifi_runtime_start_wait_notification(
		session, IWIFI_RUNTIME_START_NOTIFICATION_PNVM,
		INTEL_WIFI_RUNTIME_START_PNVM_TIMEOUT_US);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Applies the transport's exact post-ALIVE hardware transition. */
	result = session->ops->boot.after_alive(session->argument,
					       &session->alive);
	if (result != 0)
		return INTEL_WIFI_RUNTIME_START_IO;

	/* Succeeded: the firmware has its radio tuning data. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Copies the selected PNVM sections with the length the image pins. */
static int
iwifi_runtime_start_prepare_pnvm(
	struct intel_wifi_runtime_start *session,
	const struct intel_wifi_pnvm_manifest *manifest)
{
	size_t expected;
	int result;

	/* Keeps the AX211's fixed PNVM file length for a row's own files. */
	if (session->variant == NULL) {
		result = drv_intel_wifi_dma_prepare_pnvm(
			session->files.pnvm_bytes, session->files.pnvm_size,
			manifest, &session->dma);
		return result;
	}

	/*
	 * Takes the payload length the image states for its own PNVM, and the
	 * length of the pinned file the loader read for a PNVM file.
	 */
	expected = session->files.pnvm_size;
	if (session->files.pnvm_embedded)
		expected = session->files.ucode_manifest.pnvm_payload_length;

	/* Copies the sections. */
	result = drv_intel_wifi_dma_prepare_pnvm_length(
		session->files.pnvm_bytes, session->files.pnvm_size, expected,
		manifest, &session->dma);
	return result;
}

/* Performs the operational unified-firmware init/NVM handshake. */
static int
iwifi_runtime_start_init_firmware(
	struct intel_wifi_runtime_start *session)
{
	int result;

	/* Binds one-command-at-a-time transactions to this hardware epoch. */
	result = drv_intel_wifi_command_transaction_init(
		&session->commands, session->trans, 1U,
		session->generation);
	if (result != INTEL_WIFI_COMMAND_OK)
		return INTEL_WIFI_RUNTIME_START_COMMAND;
	session->commands_initialized = 1U;

	/* Selects the initialization stage. */
	result = iwifi_runtime_start_send_stage_select(session);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Hands the NVM over. */
	result = iwifi_runtime_start_send_nvm_handoff(session);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Waits for the end of the initialization stage. */
	result = iwifi_runtime_start_wait_notification(
		session, IWIFI_RUNTIME_START_NOTIFICATION_INIT,
		INTEL_WIFI_RUNTIME_START_INIT_TIMEOUT_US);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Requires the runtime layouts the encoders implement. */
	result = drv_intel_wifi_runtime_validate(&session->api,
						 &session->profile);
	if (result != INTEL_WIFI_RUNTIME_OK) {
		result = iwifi_runtime_start_runtime_result(result);
		return result;
	}

	/* Succeeded: the firmware is initialized. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Sends the stage-select command and checks its one-word status. */
static int
iwifi_runtime_start_send_stage_select(
	struct intel_wifi_runtime_start *session)
{
	struct intel_wifi_command_request request;
	struct intel_wifi_command_handle handle;
	uint8_t payload[INTEL_WIFI_INIT_STAGE_SELECT_SIZE];
	uint8_t response[INTEL_WIFI_RUNTIME_START_GENERIC_RESPONSE_SIZE];
	uint64_t deadline;
	size_t response_length;
	uint32_t status;
	int result;

	/* Encodes the exact read-NVM profile. */
	result = drv_intel_wifi_init_stage_select_encode(
		INTEL_WIFI_INIT_PROFILE_STORE_READ, payload);
	if (result != INTEL_WIFI_PROTOCOL_OK) {
		result = iwifi_runtime_start_protocol_result(result);
		return result;
	}

	/* Describes the command and its one-word answer. */
	kern_memset(&request, 0, sizeof(request));
	request.command.opcode = INTEL_WIFI_INIT_STAGE_SELECT_OPCODE;
	request.command.group = INTEL_WIFI_INIT_FAMILY_PLATFORM;
	request.command.version = 0U;
	request.payload = payload;
	request.payload_length = sizeof(payload);
	request.response_version = 0U;
	request.minimum_response_length = sizeof(response);
	request.maximum_response_length = sizeof(response);

	/* Submits the command. */
	result = iwifi_runtime_start_submit(session, &request, &handle,
					    &deadline);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Waits for the one-word answer. */
	response_length = 0U;
	kern_memset(response, 0, sizeof(response));
	result = iwifi_runtime_start_wait_command(session, deadline, response,
						  sizeof(response),
						  &response_length);
	if (result == INTEL_WIFI_RUNTIME_START_OK &&
	    response_length != sizeof(response))
		result = INTEL_WIFI_RUNTIME_START_PROTOCOL;

	/* A nonzero status word means the firmware refused the profile. */
	if (result == INTEL_WIFI_RUNTIME_START_OK) {
		/* Reads the status word. */
		status = iwifi_runtime_start_get_le32(response);
		if (status != 0U)
			result = INTEL_WIFI_RUNTIME_START_COMMAND;
	}

	/* Clears the answer and reports the outcome. */
	kern_memset(response, 0, sizeof(response));
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Succeeded: the firmware runs the selected stage. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Submits one command under a fresh one-command deadline. */
static int
iwifi_runtime_start_submit(
	struct intel_wifi_runtime_start *session,
	const struct intel_wifi_command_request *request,
	struct intel_wifi_command_handle *handle,
	uint64_t *deadline)
{
	uint64_t now;
	int result;

	/* Fixes one finite answer deadline. */
	result = iwifi_runtime_start_deadline(
		session, INTEL_WIFI_RUNTIME_START_COMMAND_TIMEOUT_US, &now,
		deadline);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Submits the command. */
	result = drv_intel_wifi_command_submit(
		&session->commands, request, now,
		INTEL_WIFI_RUNTIME_START_COMMAND_TIMEOUT_US, handle);
	if (result != INTEL_WIFI_COMMAND_OK) {
		result = iwifi_runtime_start_command_result(result);
		return result;
	}

	/* Succeeded: the command is outstanding. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Maps command transaction outcomes without weakening token validation. */
static int
iwifi_runtime_start_command_result(
	int result)
{
	/* A command success is a session success. */
	if (result == INTEL_WIFI_COMMAND_OK)
		return INTEL_WIFI_RUNTIME_START_OK;

	/* A command timeout is a session timeout. */
	if (result == INTEL_WIFI_COMMAND_TIMEOUT)
		return INTEL_WIFI_RUNTIME_START_TIMEOUT;

	/* A repeat stays a repeat. */
	if (result == INTEL_WIFI_COMMAND_DUPLICATE)
		return INTEL_WIFI_RUNTIME_START_DUPLICATE;

	/*
	 * A malformed, failed, mismatched, misplaced or oversized answer is a
	 * protocol failure.
	 */
	if (result == INTEL_WIFI_COMMAND_MALFORMED ||
	    result == INTEL_WIFI_COMMAND_FIRMWARE_FAILED ||
	    result == INTEL_WIFI_COMMAND_VERSION_MISMATCH ||
	    result == INTEL_WIFI_COMMAND_OUT_OF_ORDER ||
	    result == INTEL_WIFI_COMMAND_BUFFER_TOO_SMALL) {
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;
	}

	/* Any other outcome is a command failure. */
	return INTEL_WIFI_RUNTIME_START_COMMAND;
}

/* Waits for one exact oldest command without extending its deadline. */
static int
iwifi_runtime_start_wait_command(
	struct intel_wifi_runtime_start *session,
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
	for (index = 0U; index < INTEL_WIFI_RUNTIME_START_EVENT_LIMIT;
	     index++) {
		/* Receives the next event. */
		result = iwifi_runtime_start_receive(session, deadline, &event,
						     &message);
		if (result != INTEL_WIFI_RUNTIME_START_OK)
			return result;

		/* Skips an event of an earlier generation. */
		if (message.generation != session->generation)
			continue;

		/*
		 * Rejects repeated accepted notifications in this generation.
		 */
		if ((event.queue & 0x80U) != 0U) {
			/*
			 * Refuses a repeat of a notification already accepted.
			 */
			kind = iwifi_runtime_start_notification_kind(&message);
			duplicate = iwifi_runtime_start_notification_duplicate(
				session, kind);
			if (duplicate)
				return INTEL_WIFI_RUNTIME_START_DUPLICATE;

			/*
			 * Refuses a start notification while an answer is
			 * awaited.
			 */
			if (kind != 0)
				return INTEL_WIFI_RUNTIME_START_PROTOCOL;

			/* Skips any other notification. */
			continue;
		}

		/*
		 * Lets the command layer validate token, version, size, and
		 * flags.
		 */
		result = drv_intel_wifi_command_complete(
			&session->commands, session->event_bytes,
			message.payload_length + INTEL_WIFI_EVENT_HEADER_SIZE,
			session->generation, response, response_capacity,
			response_length);

		/* Reports the answer's outcome. */
		result = iwifi_runtime_start_command_result(result);
		return result;
	}

	/* Poisons the outstanding token once the local event budget expires. */
	result = session->ops->boot.clock_us(session->argument, &now);
	if (result == 0 && now < deadline)
		now = deadline;

	/* Times out the command; any other outcome is a command failure. */
	result = drv_intel_wifi_command_timeout_oldest(&session->commands, now,
							&timed_out);
	if (result != INTEL_WIFI_COMMAND_TIMEOUT &&
	    result != INTEL_WIFI_COMMAND_POISONED) {
		return INTEL_WIFI_RUNTIME_START_COMMAND;
	}

	/* Reports the timeout. */
	return INTEL_WIFI_RUNTIME_START_TIMEOUT;
}

/* Decodes one exact little-endian generic firmware status. */
static uint32_t
iwifi_runtime_start_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Sends the NVM handoff and waits for its empty acknowledgement. */
static int
iwifi_runtime_start_send_nvm_handoff(
	struct intel_wifi_runtime_start *session)
{
	struct intel_wifi_command_handle handle;
	uint64_t deadline;
	uint64_t now;
	size_t response_length;
	int result;

	/* Fixes one finite acknowledgement deadline. */
	result = iwifi_runtime_start_deadline(
		session, INTEL_WIFI_RUNTIME_START_COMMAND_TIMEOUT_US, &now,
		&deadline);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Submits the request for a zero-payload acknowledgement. */
	result = drv_intel_wifi_command_submit_nvm_handoff(
		&session->commands, now,
		INTEL_WIFI_RUNTIME_START_COMMAND_TIMEOUT_US, &handle);
	if (result != INTEL_WIFI_COMMAND_OK) {
		result = iwifi_runtime_start_command_result(result);
		return result;
	}

	/* Waits for the acknowledgement. */
	response_length = 0U;
	result = iwifi_runtime_start_wait_command(session, deadline, NULL, 0U,
						  &response_length);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Refuses an acknowledgement with a payload. */
	if (response_length != 0U)
		return INTEL_WIFI_RUNTIME_START_PROTOCOL;

	/* Succeeded. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Owns the NIC across the complete ordered runtime command transaction. */
static int
iwifi_runtime_start_commands(
	struct intel_wifi_runtime_start *session)
{
	int result;
	int unlock_result;

	/* Holds the NIC awake. */
	result = session->ops->wake_hold(session->argument);
	if (result != 0)
		return INTEL_WIFI_RUNTIME_START_IO;
	session->wake_held = 1U;

	/* Sends the commands. */
	result = iwifi_runtime_start_commands_locked(session);

	/* Releases the NIC, which a later stop retries if this fails. */
	unlock_result = session->ops->wake_release(session->argument);
	if (unlock_result == 0)
		session->wake_held = 0U;

	/* Reports a failed command sequence first. */
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Reports a failed NIC release. */
	if (unlock_result != 0)
		return INTEL_WIFI_RUNTIME_START_IO;

	/* Succeeded: every runtime command was answered. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Sends every runtime.c step serially under its own one-second deadline. */
static int
iwifi_runtime_start_commands_locked(
	struct intel_wifi_runtime_start *session)
{
	struct intel_wifi_runtime_command command;
	uint64_t now;
	int result;

	/* Reads the clock. */
	result = session->ops->boot.clock_us(session->argument, &now);
	if (result != 0)
		return INTEL_WIFI_RUNTIME_START_IO;

	/* Begins the runtime command sequence. */
	result = drv_intel_wifi_runtime_begin(&session->runtime, &session->api,
					       &session->profile,
					       session->generation, now);
	if (result != INTEL_WIFI_RUNTIME_OK) {
		result = iwifi_runtime_start_runtime_result(result);
		return result;
	}

	/* Sends one step at a time until the sequence ends. */
	while (session->runtime.active && !session->runtime.terminal) {
		/* Reads the clock. */
		result = session->ops->boot.clock_us(session->argument, &now);
		if (result != 0)
			return INTEL_WIFI_RUNTIME_START_IO;

		/* Builds the current step's command. */
		result = drv_intel_wifi_runtime_current(&session->runtime, now,
							 &command);
		if (result != INTEL_WIFI_RUNTIME_OK) {
			result = iwifi_runtime_start_runtime_result(result);
			return result;
		}

		/* Sends the command and waits for its answer. */
		result = iwifi_runtime_start_send_step(
			session, session->runtime.step, &command);
		if (result != INTEL_WIFI_RUNTIME_START_OK)
			return result;

		/* Reads the clock. */
		result = session->ops->boot.clock_us(session->argument, &now);
		if (result != 0)
			return INTEL_WIFI_RUNTIME_START_IO;

		/* Records the answer; the last one ends the sequence. */
		result = drv_intel_wifi_runtime_ack(
			&session->runtime, session->generation,
			session->runtime.step, now);
		if (result == INTEL_WIFI_RUNTIME_COMPLETE)
			break;
		if (result != INTEL_WIFI_RUNTIME_OK) {
			result = iwifi_runtime_start_runtime_result(result);
			return result;
		}
	}

	/* Refuses a sequence that did not reach its end. */
	if (!session->runtime.terminal ||
	    session->runtime.active ||
	    session->runtime.step != INTEL_WIFI_RUNTIME_STEP_DONE) {
		return INTEL_WIFI_RUNTIME_START_RUNTIME;
	}

	/* Refuses firmware regulation without a country answer. */
	if (session->profile.firmware_regulatory && !session->mcc_valid)
		return INTEL_WIFI_RUNTIME_START_RUNTIME;

	/* Succeeded: every step was answered. */
	return INTEL_WIFI_RUNTIME_START_OK;
}

/* Sends one runtime step and decodes the country answer it may carry. */
static int
iwifi_runtime_start_send_step(
	struct intel_wifi_runtime_start *session,
	enum intel_wifi_runtime_step step,
	const struct intel_wifi_runtime_command *command)
{
	struct intel_wifi_protocol_message message;
	struct intel_wifi_command_request request;
	struct intel_wifi_command_handle handle;
	uint8_t *response;
	uint64_t deadline;
	size_t response_capacity;
	size_t response_length;
	int result;

	/*
	 * Refuses a missing command, a wire version, and an oversized payload.
	 */
	if (command == NULL ||
	    command->wire_version != 0U ||
	    command->payload_length > sizeof(command->payload)) {
		return INTEL_WIFI_RUNTIME_START_RUNTIME;
	}

	/* Describes the command. */
	kern_memset(&request, 0, sizeof(request));
	request.command.group = command->group;
	request.command.opcode = command->opcode;
	request.command.version = command->wire_version;
	request.payload = command->payload;
	request.payload_length = command->payload_length;
	request.response_version = command->response_version;

	/*
	 * Only the country update has an answer; the others are acknowledged.
	 */
	if (step == INTEL_WIFI_RUNTIME_STEP_COUNTRY_UPDATE) {
		request.minimum_response_length =
			INTEL_WIFI_RUNTIME_START_MCC_RESPONSE_MIN;

		/*
		 * Takes the longest answer of the version the image sends:
		 * version 10 has the longer one, versions 5 and 6 share the
		 * shorter one.
		 */
		if (command->response_version ==
		    INTEL_WIFI_RUNTIME_COUNTRY_RESPONSE_V10_VERSION) {
			response_capacity =
				INTEL_WIFI_RUNTIME_START_MCC_RESPONSE_MAX;
		} else {
			response_capacity =
				IWIFI_RUNTIME_START_MCC_V6_RESPONSE_MAX;
		}
		request.maximum_response_length = response_capacity;
	} else {
		request.minimum_response_length = 0U;
		request.maximum_response_length = 0U;
		response_capacity = 0U;
	}

	/* Submits the command. */
	result = iwifi_runtime_start_submit(session, &request, &handle,
					    &deadline);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* Gives the answer a buffer only when one is expected. */
	if (response_capacity == 0U)
		response = NULL;
	else
		response = session->response_bytes;

	/* Waits for the answer. */
	response_length = 0U;
	result = iwifi_runtime_start_wait_command(session, deadline, response,
						  response_capacity,
						  &response_length);
	if (result != INTEL_WIFI_RUNTIME_START_OK)
		return result;

	/* An acknowledged step ends here. */
	if (step != INTEL_WIFI_RUNTIME_STEP_COUNTRY_UPDATE) {
		/* Refuses an acknowledgement with a payload. */
		if (response_length != 0U)
			return INTEL_WIFI_RUNTIME_START_PROTOCOL;

		/* Succeeded: the step was acknowledged. */
		return INTEL_WIFI_RUNTIME_START_OK;
	}

	/* Rebuilds the response as the message the decoder expects. */
	kern_memset(&message, 0, sizeof(message));
	message.group = command->group;
	message.opcode = command->opcode;
	message.version = command->response_version;
	message.queue = handle.token.queue;
	message.index = handle.token.index;
	message.generation = session->generation;
	message.payload = session->response_bytes;
	message.payload_length = response_length;

	/* Decodes the country answer and clears its buffer. */
	result = drv_intel_wifi_runtime_mcc_decode(
		&message, session->generation, &session->mcc);
	kern_memset(session->response_bytes, 0, sizeof(session->response_bytes));
	if (result != INTEL_WIFI_RUNTIME_OK) {
		result = iwifi_runtime_start_runtime_result(result);
		return result;
	}

	/* Succeeded: the country answer is held. */
	session->mcc_valid = 1U;
	return INTEL_WIFI_RUNTIME_START_OK;
}

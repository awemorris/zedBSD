/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private operational firmware coordinator.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_RUNTIME_START_H
#define KERN_DRIVERS_INTEL_WIFI_RUNTIME_START_H

#include "intel-wifi-boot.h"
#include "intel-wifi-runtime.h"

#include <stddef.h>
#include <stdint.h>

/*
 * zedBSD's bounds of the operational start: the size of one copied event, the
 * most events read while waiting for one, and the time each step may take.
 */
#define INTEL_WIFI_RUNTIME_START_EVENT_CAPACITY 4096U
#define INTEL_WIFI_RUNTIME_START_EVENT_LIMIT 64U
#define INTEL_WIFI_RUNTIME_START_ALIVE_TIMEOUT_US 1000000U
#define INTEL_WIFI_RUNTIME_START_COMMAND_TIMEOUT_US 1000000U
#define INTEL_WIFI_RUNTIME_START_PNVM_TIMEOUT_US 2000000U
#define INTEL_WIFI_RUNTIME_START_INIT_TIMEOUT_US 2000000U

/*
 * The sizes of the answers the start accepts: the smallest and largest country
 * answer, and the one-word status answer.  The largest country answer is that
 * of version 10, 24 header bytes and 110 channel words (464); version 6 has
 * 20 header bytes (at most 460).
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/nvm-reg.h (struct
 * iwl_mcc_update_resp_v8 and struct iwl_mcc_update_resp_v4).
 */
#define INTEL_WIFI_RUNTIME_START_MCC_RESPONSE_MIN 20U
#define INTEL_WIFI_RUNTIME_START_MCC_RESPONSE_MAX 464U
#define INTEL_WIFI_RUNTIME_START_GENERIC_RESPONSE_SIZE 4U

/* The results of the operational start coordinator. */
enum intel_wifi_runtime_start_result {
	INTEL_WIFI_RUNTIME_START_OK = 0,
	INTEL_WIFI_RUNTIME_START_INVALID = 1,
	INTEL_WIFI_RUNTIME_START_FIRMWARE = 2,
	INTEL_WIFI_RUNTIME_START_DMA = 3,
	INTEL_WIFI_RUNTIME_START_MMIO = 4,
	INTEL_WIFI_RUNTIME_START_TRANSPORT = 5,
	INTEL_WIFI_RUNTIME_START_PROTOCOL = 6,
	INTEL_WIFI_RUNTIME_START_COMMAND = 7,
	INTEL_WIFI_RUNTIME_START_TIMEOUT = 8,
	INTEL_WIFI_RUNTIME_START_DUPLICATE = 9,
	INTEL_WIFI_RUNTIME_START_IO = 10,
	INTEL_WIFI_RUNTIME_START_STOP_REQUIRED = 11,
	INTEL_WIFI_RUNTIME_START_RUNTIME = 12
};

/*
 * Where the session is; the two STOP_REQUIRED states await a cleanup retry.
 */
enum intel_wifi_runtime_start_state {
	INTEL_WIFI_RUNTIME_START_STATE_IDLE = 0,
	INTEL_WIFI_RUNTIME_START_STATE_STARTING = 1,
	INTEL_WIFI_RUNTIME_START_STATE_RUNNING = 2,
	INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED = 3,
	INTEL_WIFI_RUNTIME_START_STATE_STOP_REQUIRED_NO_DMA = 4
};

/*
 * The operational pass additionally serializes all runtime commands under
 * firmware NIC ownership.  boot supplies the checked hardware epoch and
 * transport seams; wake_hold/unlock must be finite and must not recurse.
 */
struct intel_wifi_runtime_start_ops {
	struct intel_wifi_boot_ops boot;
	int (*wake_hold)(void *argument);
	int (*wake_release)(void *argument);
};

/*
 * One PCI controller owns this session for its lifetime.  command_table and
 * NVM are copied at init.  A successful run intentionally retains DMA, IRQ,
 * transport, command, and firmware runtime ownership until stop succeeds.
 * STOP_REQUIRED retains DMA; STOP_REQUIRED_NO_DMA has released never-exposed
 * DMA but blocks every new run until a checked controller reset succeeds.
 */
struct intel_wifi_runtime_start {
	const struct intel_wifi_runtime_start_ops *ops;
	void *argument;
	struct drv_dma_device *dma_device;
	struct intel_wifi_mmio *mmio;
	struct intel_wifi_trans *trans;
	const struct intel_wifi_device *device;
	uint16_t hardware_revision;
	uint16_t rf_type;
	uint32_t generation;
	struct intel_wifi_protocol_nvm nvm;
	struct intel_wifi_firmware_files files;
	struct intel_wifi_dma_resources dma;
	struct intel_wifi_command_transaction commands;
	struct intel_wifi_protocol_alive alive;
	struct intel_wifi_runtime_profile profile;
	struct intel_wifi_runtime_state runtime;
	struct intel_wifi_runtime_mcc mcc;
	uint8_t command_version_bytes[INTEL_WIFI_PROTOCOL_COMMAND_BYTES_MAX];
	struct intel_wifi_fw_api api;
	uint8_t event_bytes[INTEL_WIFI_RUNTIME_START_EVENT_CAPACITY];
	uint8_t response_bytes[INTEL_WIFI_RUNTIME_START_MCC_RESPONSE_MAX];
	uint8_t files_loaded;
	uint8_t dma_prepared;
	uint8_t dma_exposed;
	uint8_t hardware_touched;
	uint8_t transport_bound;
	uint8_t commands_initialized;
	uint8_t alive_accepted;
	uint8_t pnvm_accepted;
	uint8_t init_accepted;
	uint8_t profile_valid;
	uint8_t mcc_valid;
	uint8_t ltr_enabled;
	uint8_t wake_held;

	/*
	 * A stop saw the master-disable indication time out and kept the DMA
	 * for one later retry instead of freeing pages the device may still be
	 * writing (BUG-158).  The retry, after another reset, frees it.
	 */
	uint8_t dma_release_deferred;
	uint8_t state;
	uint8_t last_error;

	/*
	 * The length in bytes of the table in command_version_bytes (the
	 * pinned image's command_count x 4; 0 when none), and whether the
	 * stop's reset handshake of the BZ register set was attempted in this
	 * run (0 at every run start, so a retried stop does not wait again).
	 */
	size_t command_version_length;
	uint8_t reset_handshake_done;

	/*
	 * The board variant (NULL for a row that does not choose one) and the
	 * revision written as the scratch MAC id.  Init sets NULL and the given
	 * revision; the controller sets them after init and before the run.
	 * For a row that chooses a variant, init takes the radio from
	 * mmio->profile.rf_type (refused while INTEL_WIFI_ANY) and accepts the
	 * MAC with drv_intel_wifi_device_mac_accepted(row, NULL, mac); the run
	 * refuses such a row whose variant is NULL or does not accept the MAC.
	 */
	const struct intel_wifi_variant *variant;
	uint32_t scratch_revision;
};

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
	uint32_t generation_seed);

int
drv_intel_wifi_runtime_start_run(
	struct intel_wifi_runtime_start *session);

int
drv_intel_wifi_runtime_start_stop(
	struct intel_wifi_runtime_start *session);

int
drv_intel_wifi_runtime_start_cleanup(
	struct intel_wifi_runtime_start *session);

int
drv_intel_wifi_runtime_start_mcc(
	const struct intel_wifi_runtime_start *session,
	struct intel_wifi_runtime_mcc *mcc);

#endif

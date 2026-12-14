/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi private first-boot coordinator.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_BOOT_H
#define KERN_DRIVERS_INTEL_WIFI_BOOT_H

#include "intel-wifi-command.h"
#include "intel-wifi-dma.h"
#include "intel-wifi-firmware.h"
#include "intel-wifi-fwapi.h"
#include "intel-wifi-init.h"
#include "intel-wifi-mmio.h"
#include "intel-wifi-protocol.h"
#include "intel-wifi-trans-gen2.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The size of one copied event, the most events read while waiting
 * for one, and the time each step may take.
 */
#define INTEL_WIFI_BOOT_EVENT_CAPACITY 4096U
#define INTEL_WIFI_BOOT_EVENT_LIMIT 64U
#define INTEL_WIFI_BOOT_ALIVE_TIMEOUT_US 1000000U
#define INTEL_WIFI_BOOT_COMMAND_TIMEOUT_US 1000000U
#define INTEL_WIFI_BOOT_PNVM_TIMEOUT_US 2000000U
#define INTEL_WIFI_BOOT_INIT_TIMEOUT_US 2000000U

/*
 * The waits of the BZ register set's stop and of the Sc family's TOP reset.
 *
 * The reset handshake before a stop waits up to 200 ms for RESET_DONE.  The
 * TOP-reset pass waits up to 250 ms for the TOP-ready state and then lets the
 * device settle for 10 ms before the next start.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/trans-gen2.c
 * (FW_RESET_TIMEOUT of HZ / 5, FW_TOP_RESET_TIMEOUT of HZ / 4 and
 * the 10 ms sleep after the TOP reset).
 */
#define INTEL_WIFI_BOOT_RESET_HANDSHAKE_TIMEOUT_US 200000U
#define INTEL_WIFI_BOOT_TOP_RESET_TIMEOUT_US 250000U
#define INTEL_WIFI_BOOT_TOP_RESET_SETTLE_US 10000U

/* The results of the first-boot coordinator. */
enum intel_wifi_boot_result {
	INTEL_WIFI_BOOT_OK = 0,
	INTEL_WIFI_BOOT_INVALID = 1,
	INTEL_WIFI_BOOT_FIRMWARE = 2,
	INTEL_WIFI_BOOT_DMA = 3,
	INTEL_WIFI_BOOT_MMIO = 4,
	INTEL_WIFI_BOOT_TRANSPORT = 5,
	INTEL_WIFI_BOOT_PROTOCOL = 6,
	INTEL_WIFI_BOOT_COMMAND = 7,
	INTEL_WIFI_BOOT_TIMEOUT = 8,
	INTEL_WIFI_BOOT_DUPLICATE = 9,
	INTEL_WIFI_BOOT_IO = 10,
	INTEL_WIFI_BOOT_STOP_REQUIRED = 11,
	INTEL_WIFI_BOOT_TOP_RESET = 12
};

/* The results of the controller's receive_event operation. */
enum intel_wifi_boot_receive_result {
	INTEL_WIFI_BOOT_RECEIVE_OK = 0,
	INTEL_WIFI_BOOT_RECEIVE_TIMEOUT = 1,
	INTEL_WIFI_BOOT_RECEIVE_IO = 2
};

/*
 * Where the coordinator is; the two STOP_REQUIRED states await a cleanup retry.
 */
enum intel_wifi_boot_state {
	INTEL_WIFI_BOOT_STATE_IDLE = 0,
	INTEL_WIFI_BOOT_STATE_RUNNING = 1,
	INTEL_WIFI_BOOT_STATE_STOP_REQUIRED = 2,
	INTEL_WIFI_BOOT_STATE_COMPLETE = 3,
	INTEL_WIFI_BOOT_STATE_STOP_REQUIRED_NO_DMA = 4
};

/*
 * What the controller reports about one event it copied into the coordinator's
 * buffer.
 */
struct intel_wifi_boot_received_event {
	size_t length;
	uint32_t generation;
	uint8_t notification_version;
};

/*
 * What the first-boot coordinator needs from the PCI controller.
 *
 * These operations are the controller-owned seams which existing private
 * subsystems cannot provide on their own.  receive_epoch_begin drains every
 * queued event and atomically stamps all later events with generation; failure
 * leaves delivery disabled.  transport_bind binds that same generation and
 * is transactional: failure leaves no IRQ or transport ownership.
 * receive_event must return no later than deadline_us.  publish_pnvm
 * synchronizes the PNVM table and sections before ringing the PNVM doorbell.
 * interrupt_drain masks, disestablishes, and drains the sole MSI-X handler
 * before returning success; it leaves PCI bus mastering on.
 * bus_master_disable turns PCI bus mastering off.  It is called only after
 * a successful controller reset (STOP_MASTER and SW_RESET), because turning
 * it off while the firmware still writes RX DMA hangs the integrated CNVi
 * platform (BUG-158).
 */
struct intel_wifi_boot_ops {
	int (*receive_epoch_begin)(void *argument, uint32_t generation);
	int (*transport_bind)(void *argument,
			      struct intel_wifi_dma_resources *dma,
			      struct intel_wifi_mmio *mmio,
			      struct intel_wifi_trans *trans,
			      uint32_t generation);
	int (*receive_event)(void *argument, uint64_t deadline_us,
			     uint8_t *bytes, size_t capacity,
			     struct intel_wifi_boot_received_event *event);
	int (*publish_pnvm)(void *argument,
			    struct intel_wifi_dma_resources *dma);
	int (*after_alive)(void *argument,
			  const struct intel_wifi_protocol_alive *alive);
	int (*interrupt_drain)(void *argument);
	int (*bus_master_disable)(void *argument);
	int (*clock_us)(void *argument, uint64_t *time_us);
};

/*
 * The first boot of the device: one read-NVM firmware pass, then a stop.
 *
 * The PCI controller owns one instance for its entire lifetime.  generation
 * begins as the caller's last retired epoch seed and advances for every run,
 * skipping zero after wrap.  The command table and NVM result remain valid
 * after a successful first pass; DMA and firmware-file storage do not.  If
 * state is STOP_REQUIRED, DMA deliberately remains owned until cleanup
 * confirms IRQ drain and reset.  STOP_REQUIRED_NO_DMA means never-exposed DMA
 * was safely released but a dirty controller still requires checked reset.
 *
 * command_version_bytes holds the pinned command-version table and
 * command_version_length its length in bytes (the pinned image's
 * command_count x 4, 868 for the AX211 image; 0 when none is pinned).
 * reset_handshake_done is 0 at every run start and set once the stop's reset
 * handshake was attempted, so a retried stop does not wait again.  variant is
 * the board variant (NULL for a row that does not choose one),
 * scratch_revision the revision written as the scratch MAC id, and
 * top_reset_pending asks the next run for the Sc family's TOP-reset pass;
 * drv_intel_wifi_boot_init() sets them to NULL, the given revision and 0,
 * and the controller sets them after init and before
 * drv_intel_wifi_boot_run().  top_reset_state is the IPC reset state the
 * TOP-reset pass saw, for the log.
 */
struct intel_wifi_boot {
	const struct intel_wifi_boot_ops *ops;
	void *argument;
	struct drv_dma_device *dma_device;
	struct intel_wifi_mmio *mmio;
	struct intel_wifi_trans *trans;
	const struct intel_wifi_device *device;
	uint16_t hardware_revision;
	uint16_t rf_type;
	uint32_t generation;
	struct intel_wifi_firmware_files files;
	struct intel_wifi_dma_resources dma;
	struct intel_wifi_command_transaction commands;
	struct intel_wifi_protocol_alive alive;
	struct intel_wifi_protocol_nvm nvm;
	uint8_t command_version_bytes[INTEL_WIFI_PROTOCOL_COMMAND_BYTES_MAX];
	struct intel_wifi_fw_api api;
	uint8_t event_bytes[INTEL_WIFI_BOOT_EVENT_CAPACITY];
	uint8_t files_loaded;
	uint8_t dma_prepared;
	uint8_t dma_exposed;
	uint8_t hardware_touched;
	uint8_t transport_bound;
	uint8_t alive_accepted;
	uint8_t pnvm_accepted;
	uint8_t init_accepted;
	uint8_t command_table_valid;
	uint8_t nvm_valid;
	uint8_t state;
	uint8_t last_error;
	size_t command_version_length;
	uint8_t reset_handshake_done;
	const struct intel_wifi_variant *variant;
	uint32_t scratch_revision;
	uint8_t top_reset_pending;
	uint8_t top_reset_state;
};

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
	uint32_t generation_seed);

int
drv_intel_wifi_boot_run(
	struct intel_wifi_boot *boot,
	struct intel_wifi_protocol_nvm *nvm);

int
drv_intel_wifi_boot_cleanup(
	struct intel_wifi_boot *boot);

int
drv_intel_wifi_boot_command_table(
	const struct intel_wifi_boot *boot,
	struct intel_wifi_protocol_command_table *table);

int
drv_intel_wifi_boot_firmware_api(
	const struct intel_wifi_boot *boot,
	struct intel_wifi_fw_api *api);

#endif

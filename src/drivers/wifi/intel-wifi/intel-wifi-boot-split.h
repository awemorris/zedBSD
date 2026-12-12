/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi two-image firmware bring-up (8000 and 9000 families).
 *
 * These devices carry two firmware images in one file.  The initialization
 * image runs first: it reports the NVM and calibrates the radio, and the
 * results are kept while the device is stopped.  The runtime image is then
 * loaded, given the calibration results back and configured for operation.
 * The coordinator drives both images over the first-generation transport and
 * hands the controller the same state the unified bring-up of the newer
 * families does: the NVM answer, the command-version table, the ALIVE values
 * and the DMA memory of the running image.
 *
 * The coordinator brings the initialization image up as far as its ALIVE
 * notification and the transmit side's start, reads and parses the NVM
 * through it, records what the firmware reported, and stops the device
 * again; the runtime image is not brought up yet, so a run that went that
 * far reports UNSUPPORTED.
 *
 * Ownership: the coordinator holds the firmware file and the boot memory only
 * during a run.  A run whose stop failed keeps the boot memory (the device may
 * still reach it) and leaves the coordinator in STOP_REQUIRED until a cleanup
 * stops the device and releases it.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_BOOT_SPLIT_H
#define KERN_DRIVERS_INTEL_WIFI_BOOT_SPLIT_H

#include <drivers/generic/dma.h>

#include "intel-wifi-boot.h"
#include "intel-wifi-command.h"
#include "intel-wifi-devices.h"
#include "intel-wifi-firmware.h"
#include "intel-wifi-fwapi.h"
#include "intel-wifi-gen1-dma.h"
#include "intel-wifi-nvm.h"
#include "intel-wifi-protocol.h"
#include "intel-wifi-trans.h"

#include <stddef.h>
#include <stdint.h>

/*
 * How long the initialization image may take to report ALIVE after its load,
 * and the most notifications read while waiting for it.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (MVM_UCODE_ALIVE_TIMEOUT).
 */
#define INTEL_WIFI_BOOT_SPLIT_ALIVE_TIMEOUT_US 2000000U
#define INTEL_WIFI_BOOT_SPLIT_EVENT_LIMIT 64U

/* The results of the two-image coordinator. */
enum intel_wifi_boot_split_result {
	INTEL_WIFI_BOOT_SPLIT_OK = 0,
	INTEL_WIFI_BOOT_SPLIT_INVALID = 1,
	INTEL_WIFI_BOOT_SPLIT_UNSUPPORTED = 2,
	INTEL_WIFI_BOOT_SPLIT_FIRMWARE = 3,
	INTEL_WIFI_BOOT_SPLIT_DMA = 4,
	INTEL_WIFI_BOOT_SPLIT_TRANSPORT = 5,
	INTEL_WIFI_BOOT_SPLIT_TIMEOUT = 6,
	INTEL_WIFI_BOOT_SPLIT_PROTOCOL = 7,
	INTEL_WIFI_BOOT_SPLIT_IO = 8,
	INTEL_WIFI_BOOT_SPLIT_STOP_REQUIRED = 9,
	INTEL_WIFI_BOOT_SPLIT_COMMAND = 10
};

/* Where the coordinator is. */
enum intel_wifi_boot_split_state {
	INTEL_WIFI_BOOT_SPLIT_STATE_IDLE = 0,
	INTEL_WIFI_BOOT_SPLIT_STATE_READY = 1,
	INTEL_WIFI_BOOT_SPLIT_STATE_DONE = 2,
	INTEL_WIFI_BOOT_SPLIT_STATE_STOP_REQUIRED = 3
};

/* The step of a run, for the log of a failure. */
enum intel_wifi_boot_split_step {
	INTEL_WIFI_BOOT_SPLIT_STEP_NONE = 0,
	INTEL_WIFI_BOOT_SPLIT_STEP_FILES = 1,
	INTEL_WIFI_BOOT_SPLIT_STEP_API = 2,
	INTEL_WIFI_BOOT_SPLIT_STEP_EPOCH = 3,
	INTEL_WIFI_BOOT_SPLIT_STEP_MEMORY = 4,
	INTEL_WIFI_BOOT_SPLIT_STEP_POWER = 5,
	INTEL_WIFI_BOOT_SPLIT_STEP_INTERRUPT = 6,
	INTEL_WIFI_BOOT_SPLIT_STEP_LOAD = 7,
	INTEL_WIFI_BOOT_SPLIT_STEP_ALIVE = 8,
	INTEL_WIFI_BOOT_SPLIT_STEP_TX_START = 9,
	INTEL_WIFI_BOOT_SPLIT_STEP_STOP = 10,
	INTEL_WIFI_BOOT_SPLIT_STEP_NVM = 11
};

/*
 * What the coordinator needs from the PCI controller.
 *
 * receive_epoch_begin, receive_event, interrupt_drain, bus_master_disable
 * and clock_us keep the contracts of the first-boot coordinator's operations
 * (intel-wifi-boot.h).  interrupt_bind turns bus mastering on and binds one
 * MSI vector to the controller's handler for the generation that
 * receive_epoch_begin admitted; it is transactional: a failure leaves no
 * vector and bus mastering off.
 */
struct intel_wifi_boot_split_ops {
	int (*receive_epoch_begin)(void *argument, uint32_t generation);
	int (*interrupt_bind)(void *argument, uint32_t generation);
	int (*receive_event)(void *argument, uint64_t deadline_us,
			     uint8_t *bytes, size_t capacity,
			     struct intel_wifi_boot_received_event *event);
	int (*interrupt_drain)(void *argument);
	int (*bus_master_disable)(void *argument);
	int (*clock_us)(void *argument, uint64_t *time_us);
};

/*
 * The two-image bring-up of one controller.
 *
 * The PCI controller owns one instance for its whole life and prepares it
 * before every bring-up.  The DMA device, the transport and the device row
 * belong to the controller and outlive the instance.  generation starts at
 * the controller's last epoch and advances with every run, skipping zero.
 *
 * After a run, alive holds the initialization image's ALIVE when alive_valid
 * is set, cpu_status the two secure-boot status words read after the wait
 * for it (when cpu_status_valid is set), failed_step the step that failed
 * and other_events the notifications that arrived before ALIVE or while a
 * command waited for its answer.
 *
 * The NVM read leaves the sections in nvm_store, the result of the reader or
 * the parser in nvm_result (an intel_wifi_nvm_result) and, once parsed, the
 * parse in nvm with nvm_valid set.  When the NVM sends the address to the
 * WFMP registers, wfmp_result holds the result of that read (an
 * intel_wifi_mmio_result), wfmp_raw the words as read, and a usable address
 * is copied into nvm.address.  commands is the command transaction of the
 * run's epoch; commands_started says the run sent commands, so the stop
 * empties the command queue.
 */
struct intel_wifi_boot_split {
	const struct intel_wifi_boot_split_ops *ops;
	void *argument;
	struct drv_dma_device *dma_device;
	struct intel_wifi_trans *trans;
	const struct intel_wifi_device *device;
	uint32_t generation;
	struct intel_wifi_firmware_files files;
	struct intel_wifi_gen1_dma dma;
	struct intel_wifi_fw_api api;
	struct intel_wifi_protocol_alive alive;
	uint32_t cpu_status[2];
	uint32_t other_events;
	uint8_t event_bytes[INTEL_WIFI_BOOT_EVENT_CAPACITY];
	struct intel_wifi_command_transaction commands;
	struct intel_wifi_nvm_store nvm_store;
	struct intel_wifi_nvm_parsed nvm;
	uint8_t nvm_answer[INTEL_WIFI_NVM_ANSWER_MAX];
	uint32_t wfmp_raw[2];
	uint8_t nvm_valid;
	uint8_t nvm_result;
	uint8_t wfmp_result;
	uint8_t commands_started;
	uint8_t files_loaded;
	uint8_t dma_prepared;
	uint8_t hardware_touched;
	uint8_t interrupt_bound;
	uint8_t alive_valid;
	uint8_t cpu_status_valid;
	uint8_t failed_step;
	uint8_t state;
	uint8_t last_error;
};

/*
 * Prepares the coordinator for one bring-up of a two-image device.
 *
 * Reports INVALID for a missing object or operation, for a row of another
 * bring-up, and for a coordinator whose earlier stop is still owed (it keeps
 * its memory and its state).
 */
int drv_intel_wifi_boot_split_init(struct intel_wifi_boot_split *split, const struct intel_wifi_boot_split_ops *ops, void *argument, struct drv_dma_device *dma_device, struct intel_wifi_trans *trans, const struct intel_wifi_device *device, uint32_t generation_seed);

/*
 * Brings the initialization image up to its ALIVE, reads its NVM and stops
 * the device.
 *
 * Reports INVALID when the coordinator is not prepared, UNSUPPORTED when the
 * image reported a healthy ALIVE, its NVM was parsed and the device was
 * stopped again (the runtime image is not brought up), STOP_REQUIRED when the stop failed, and
 * otherwise the failure of the step failed_step names, after the stop.
 */
int drv_intel_wifi_boot_split_run(struct intel_wifi_boot_split *split);

/*
 * Retries the stop a failed run owes.  Reports OK once the device is stopped
 * and the boot memory released, and also when nothing is owed.
 */
int drv_intel_wifi_boot_split_cleanup(struct intel_wifi_boot_split *split);

#endif

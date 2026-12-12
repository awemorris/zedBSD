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
 * The coordinator brings the initialization image up to its ALIVE, starts
 * the transmit side, reads and parses the NVM, tells the image the valid
 * transmit antennas and the PHY configuration, keeps the calibration results
 * (the PHY database) until the image reports that its initialization is
 * complete, and stops the device.  It then powers the device up again,
 * loads the runtime image, waits for its ALIVE and starts the transmit side
 * on it.  The runtime image is given its paging memory, asked for its shared
 * memory layout, told the smart-FIFO state, the valid antennas again, the
 * kept PHY database sections and its PHY configuration, and switched to
 * dynamic queue allocation.  The coordinator records what the firmware
 * reported and stops the device again; the runtime image is not brought
 * into operation yet, so a run that went that far reports UNSUPPORTED.
 *
 * While the initialization image runs, every PHY database notification the
 * coordinator receives, whatever it waits for, goes straight into the PHY
 * database and is not counted as another notification.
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
#include "intel-wifi-phydb.h"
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

/*
 * How long the initialization image may calibrate before it reports that its
 * initialization is complete, and the most PHY database notifications one
 * run takes.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/fw.c
 * (MVM_UCODE_CALIB_TIMEOUT).
 */
#define INTEL_WIFI_BOOT_SPLIT_CALIB_TIMEOUT_US 2000000U
#define INTEL_WIFI_BOOT_SPLIT_PHYDB_LIMIT 256U

/*
 * The commands and the notification of the initialization image's
 * calibration, all of the classic group: the valid transmit antennas (4
 * bytes: the antenna mask), the PHY configuration in its first layout (12
 * bytes: the PHY configuration word, then the flow and the event triggers
 * of the image's calibrations) and the notification that the initialization
 * is complete.  The PHY configuration word is the file's, with its antenna
 * fields narrowed to the valid antennas.  The answers of the two commands
 * carry no data the coordinator reads; ACK_MAX bounds them.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (TX_ANT_CONFIGURATION_CMD, PHY_CONFIGURATION_CMD,
 * INIT_COMPLETE_NOTIF), fw/api/config.h (struct iwl_tx_ant_cfg_cmd, struct
 * iwl_phy_cfg_cmd_v1, struct iwl_calib_ctrl), fw/file.h (enum
 * iwl_fw_phy_cfg) and mvm/mvm.h (iwl_mvm_get_phy_config).
 */
#define INTEL_WIFI_BOOT_SPLIT_TX_ANT_OPCODE 0x98U
#define INTEL_WIFI_BOOT_SPLIT_TX_ANT_SIZE 4U
#define INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_OPCODE 0x6aU
#define INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_SIZE 12U
#define INTEL_WIFI_BOOT_SPLIT_PHY_CONFIG_LAYOUT 1U
#define INTEL_WIFI_BOOT_SPLIT_INIT_COMPLETE_OPCODE 0x04U
#define INTEL_WIFI_BOOT_SPLIT_ACK_MAX 16U

/*
 * The commands that configure the runtime image before its operation.
 *
 * The shared-memory query has no payload; an image with the extended query
 * takes it in the system group, an older one in the classic group, and both
 * answer with the layout of the device's FIFOs (at least 68 bytes, 100 with
 * the extension; the coordinator only logs it).  The smart-FIFO
 * configuration is 92 bytes: the state, two watermarks, then an aging and an
 * idle timer for each of five traffic kinds, once for the long-delay state
 * and once for the full-on state.  The queue-allocation switch is 4 bytes of
 * the data-path group: the command queue.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (SYSTEM_GROUP, DATA_PATH_GROUP, SHARED_MEM_CFG,
 * REPLY_SF_CFG_CMD, SHARED_MEM_CFG_CMD), fw/api/datapath.h (DQA_ENABLE_CMD),
 * fw/api/config.h (struct iwl_dqa_enable_cmd), fw/api/txq.h
 * (IWL_MVM_DQA_CMD_QUEUE), fw/api/debug.h (struct iwl_shared_mem_cfg_v2),
 * fw/api/sf.h (struct iwl_sf_cfg_cmd) and fw/file.h
 * (IWL_UCODE_TLV_CAPA_EXTEND_SHARED_MEM_CFG, capability 80;
 * IWL_UCODE_TLV_API_SMART_FIFO_OFFLOAD, API 68).
 */
#define INTEL_WIFI_BOOT_SPLIT_SMEM_GROUP 2U
#define INTEL_WIFI_BOOT_SPLIT_SMEM_OPCODE 0x00U
#define INTEL_WIFI_BOOT_SPLIT_SMEM_CLASSIC_OPCODE 0x25U
#define INTEL_WIFI_BOOT_SPLIT_SMEM_MIN 68U
#define INTEL_WIFI_BOOT_SPLIT_SMEM_MAX 128U
#define INTEL_WIFI_BOOT_SPLIT_CAPA_EXTENDED_SMEM 80U
#define INTEL_WIFI_BOOT_SPLIT_SF_OPCODE 0xd1U
#define INTEL_WIFI_BOOT_SPLIT_SF_SIZE 92U
#define INTEL_WIFI_BOOT_SPLIT_API_SF_OFFLOAD 68U
#define INTEL_WIFI_BOOT_SPLIT_DQA_GROUP 5U
#define INTEL_WIFI_BOOT_SPLIT_DQA_OPCODE 0x00U
#define INTEL_WIFI_BOOT_SPLIT_DQA_SIZE 4U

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
	INTEL_WIFI_BOOT_SPLIT_STEP_NVM = 11,
	INTEL_WIFI_BOOT_SPLIT_STEP_TX_ANT = 12,
	INTEL_WIFI_BOOT_SPLIT_STEP_PHY_CONFIG = 13,
	INTEL_WIFI_BOOT_SPLIT_STEP_CALIBRATION = 14,
	INTEL_WIFI_BOOT_SPLIT_STEP_INIT_STOP = 15,
	INTEL_WIFI_BOOT_SPLIT_STEP_RT_POWER = 16,
	INTEL_WIFI_BOOT_SPLIT_STEP_RT_LOAD = 17,
	INTEL_WIFI_BOOT_SPLIT_STEP_RT_ALIVE = 18,
	INTEL_WIFI_BOOT_SPLIT_STEP_RT_TX_START = 19,
	INTEL_WIFI_BOOT_SPLIT_STEP_PHY_DB = 20,
	INTEL_WIFI_BOOT_SPLIT_STEP_RT_COMMANDS = 21,
	INTEL_WIFI_BOOT_SPLIT_STEP_PAGING = 22,
	INTEL_WIFI_BOOT_SPLIT_STEP_SHARED_MEMORY = 23,
	INTEL_WIFI_BOOT_SPLIT_STEP_SMART_FIFO = 24,
	INTEL_WIFI_BOOT_SPLIT_STEP_RT_TX_ANT = 25,
	INTEL_WIFI_BOOT_SPLIT_STEP_PHY_DB_SEND = 26,
	INTEL_WIFI_BOOT_SPLIT_STEP_RT_PHY_CONFIG = 27,
	INTEL_WIFI_BOOT_SPLIT_STEP_DQA = 28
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
 *
 * The calibration leaves the antenna mask and the PHY configuration word
 * sent in tx_ant_sent and phy_config_sent, the lengths of their answers in
 * tx_ant_answer and phy_config_answer, the sections in phydb (open for new
 * sections while phydb_open is set) with phydb_events the notifications
 * offered to it and phydb_result the result of the last one, and sets
 * init_complete once the image reported the end of its initialization.
 * last_other_group and last_other_opcode name the last notification counted
 * in other_events.  init_scheduler_base is the scheduler base the device
 * reported for the initialization image.  The runtime image's ALIVE is in runtime_alive when
 * runtime_alive_valid is set, its secure-boot status words in
 * runtime_cpu_status when runtime_cpu_status_valid is set; runtime_started is
 * set once the runtime image's load began.
 *
 * The configuration of the runtime image leaves the paging command's flags
 * and paged blocks in paging_flags and paging_blocks (zero when the image
 * pages nothing), the shared-memory answer in smem_answer (smem_length
 * bytes), sf_result the raw command result of the smart-FIFO configuration
 * (a rejection by the firmware is logged and passed over), phydb_commands
 * the PHY database sections handed back, runtime_phy_config_sent the PHY
 * configuration word sent to the runtime image (and the length of its answer
 * in runtime_phy_config_answer), and runtime_configured once
 * every command was answered.  command_result is the raw command result of
 * the last command sent; command_bytes holds the payload of a command being
 * built.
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
	uint8_t ack_answer[INTEL_WIFI_BOOT_SPLIT_ACK_MAX];
	struct intel_wifi_phydb phydb;
	uint32_t phydb_events;
	uint32_t tx_ant_sent;
	uint32_t phy_config_sent;
	uint32_t tx_ant_answer;
	uint32_t phy_config_answer;
	uint32_t init_scheduler_base;
	struct intel_wifi_protocol_alive runtime_alive;
	uint32_t runtime_cpu_status[2];
	uint8_t phydb_open;
	uint8_t phydb_result;
	uint8_t init_complete;
	uint8_t runtime_started;
	uint8_t runtime_alive_valid;
	uint8_t runtime_cpu_status_valid;
	uint8_t last_other_group;
	uint8_t last_other_opcode;
	uint32_t paging_flags;
	uint32_t paging_blocks;
	uint8_t smem_answer[INTEL_WIFI_BOOT_SPLIT_SMEM_MAX];
	uint32_t smem_length;
	uint32_t phydb_commands;
	uint32_t runtime_phy_config_sent;
	uint32_t runtime_phy_config_answer;
	uint8_t sf_result;
	uint8_t command_result;
	uint8_t runtime_configured;
	uint8_t command_bytes[INTEL_WIFI_MAX_COMMAND_PAYLOAD];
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
 * Brings the initialization image up, reads its NVM, runs its calibration,
 * brings the runtime image up to its ALIVE, gives it its paging memory, the
 * calibration results and its first configuration, and stops the device.
 *
 * Reports INVALID when the coordinator is not prepared, UNSUPPORTED when the
 * runtime image took its first configuration and the device was stopped
 * again (the runtime image is not brought into operation yet), STOP_REQUIRED when the stop
 * failed, and otherwise the failure of the step failed_step names, after the
 * stop.
 */
int drv_intel_wifi_boot_split_run(struct intel_wifi_boot_split *split);

/*
 * Retries the stop a failed run owes.  Reports OK once the device is stopped
 * and the boot memory released, and also when nothing is owed.
 */
int drv_intel_wifi_boot_split_cleanup(struct intel_wifi_boot_split *split);

#endif

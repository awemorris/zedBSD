/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi CCMP key commands contract: SEC_KEY and ADD_STA_KEY.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_KEY_H
#define KERN_DRIVERS_INTEL_WIFI_KEY_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-fwapi.h"
#include "intel-wifi-protocol.h"

/*
 * The key command.
 *
 * The command is 80 bytes; the wide header carries 0 in its version byte and
 * the answer has no version.  The command is opcode 0x18 of the data path
 * family 5, and command version 1 is the one the pinned API 89 image lists.  A
 * CCMP-128 key is 16 bytes, and the key index is 0 to 3.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/datapath.h (SEC_KEY_CMD and struct
 * iwl_sec_key_cmd) and IEEE Std 802.11-2020 12.5.3 (the CCMP-128 key length).
 */
#define INTEL_WIFI_KEY_FAMILY			5U
#define INTEL_WIFI_KEY_OPCODE			0x18U
#define INTEL_WIFI_KEY_COMMAND_VERSION		1U
#define INTEL_WIFI_KEY_WIRE_VERSION		0U
#define INTEL_WIFI_KEY_RESPONSE_VERSION	0U
#define INTEL_WIFI_KEY_COMMAND_SIZE		80U
#define INTEL_WIFI_KEY_BYTES			16U
#define INTEL_WIFI_KEY_INDEX_LIMIT		4U

enum intel_wifi_key_result {
	INTEL_WIFI_KEY_OK = 0,
	INTEL_WIFI_KEY_INVALID = 1,
	INTEL_WIFI_KEY_UNSUPPORTED = 2,
	INTEL_WIFI_KEY_STALE = 3,
	INTEL_WIFI_KEY_DUPLICATE = 4,
	INTEL_WIFI_KEY_MISSING = 5
};

enum intel_wifi_key_kind {
	INTEL_WIFI_KEY_PAIRWISE = 1,
	INTEL_WIFI_KEY_GROUP_KEY = 2
};

struct intel_wifi_key_request {
	uint64_t connection_generation;
	uint64_t key_generation;
	uint64_t receive_packet_number;
	uint8_t key[INTEL_WIFI_KEY_BYTES];
	enum intel_wifi_key_kind kind;
	uint8_t key_index;
	uint8_t reserved[3];
};

/* This state contains identifiers only; it never retains key bytes. */
struct intel_wifi_key_state {
	uint64_t connection_generation;
	uint64_t staged_pairwise;
	uint64_t staged_group[INTEL_WIFI_KEY_INDEX_LIMIT];
	uint64_t active_pairwise;
	uint64_t active_group[INTEL_WIFI_KEY_INDEX_LIMIT];
	uint32_t hardware_epoch;
	uint8_t active_group_index;
	uint8_t initialized;
	uint8_t reserved[2];
};

int
drv_intel_wifi_key_validate(
	const struct intel_wifi_fw_api *api);

int
drv_intel_wifi_key_add_encode(
	const struct intel_wifi_key_request *request,
	uint8_t output[INTEL_WIFI_KEY_COMMAND_SIZE]);

int
drv_intel_wifi_key_remove_encode(
	uint64_t connection_generation,
	uint64_t key_generation,
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint8_t output[INTEL_WIFI_KEY_COMMAND_SIZE]);

void
drv_intel_wifi_key_command_scrub(
	uint8_t command[INTEL_WIFI_KEY_COMMAND_SIZE]);

int
drv_intel_wifi_key_state_init(
	struct intel_wifi_key_state *state,
	uint32_t hardware_epoch,
	uint64_t connection_generation);

int
drv_intel_wifi_key_state_installed(
	struct intel_wifi_key_state *state,
	const struct intel_wifi_key_request *request,
	uint32_t hardware_epoch);

int
drv_intel_wifi_key_state_activate(
	struct intel_wifi_key_state *state,
	uint64_t connection_generation,
	uint64_t pairwise_generation,
	uint64_t group_generation,
	uint32_t hardware_epoch);

int
drv_intel_wifi_key_state_removed(
	struct intel_wifi_key_state *state,
	uint64_t connection_generation,
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint64_t key_generation,
	uint32_t hardware_epoch);

int
drv_intel_wifi_key_state_rx_generation(
	const struct intel_wifi_key_state *state,
	uint64_t connection_generation,
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint32_t hardware_epoch,
	uint64_t *key_generation);

int
drv_intel_wifi_key_state_tx_validate(
	const struct intel_wifi_key_state *state,
	uint64_t connection_generation,
	uint64_t key_generation,
	uint8_t key_index,
	uint64_t packet_number,
	uint32_t hardware_epoch);

/*
 * The station key command of the older (8000 and 9000) images: classic
 * opcode 0x17, the first layout of 64 bytes, answered with one status word
 * whose value is 1 on success.  The firmware keeps 16 key slots; the
 * pairwise key takes slot 0 and a group key of index i slot 1 + i.  A
 * caller that wants the key bytes cleared afterwards encodes into a buffer
 * of INTEL_WIFI_KEY_COMMAND_SIZE and hands it to
 * drv_intel_wifi_key_command_scrub().
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * commands.h (ADD_STA_KEY), fw/api/sta.h (struct
 * iwl_mvm_add_sta_key_cmd_v1, ADD_STA_SUCCESS, STA_KEY_MAX_NUM).
 */
#define INTEL_WIFI_KEY_LEGACY_OPCODE		0x17U
#define INTEL_WIFI_KEY_LEGACY_COMMAND_SIZE	64U
#define INTEL_WIFI_KEY_LEGACY_SUCCESS		1U
#define INTEL_WIFI_KEY_LEGACY_SLOTS		16U

/*
 * Encodes the older images' command that installs request's CCMP key for
 * firmware station station_id into output, and reports its length.
 * Reports INVALID for a malformed request, a station number of 16 or more
 * or missing arguments.
 */
int
drv_intel_wifi_key_legacy_add_encode(
	const struct intel_wifi_key_request *request,
	uint8_t station_id,
	uint8_t output[INTEL_WIFI_KEY_LEGACY_COMMAND_SIZE],
	size_t *length);

/*
 * Encodes the older images' command that removes the CCMP key of kind and
 * key_index from firmware station station_id into output, and reports its
 * length.  Reports INVALID for an impossible key, a station number of 16 or
 * more or missing arguments.
 */
int
drv_intel_wifi_key_legacy_remove_encode(
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint8_t station_id,
	uint8_t output[INTEL_WIFI_KEY_LEGACY_COMMAND_SIZE],
	size_t *length);

#endif

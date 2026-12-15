/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi CCMP key commands: SEC_KEY of the API 89 image and ADD_STA_KEY
 * of the older (8000 and 9000) images.
 */

#include "intel-wifi-key.h"
#include <drivers/kapi/kcrt.h>

#include <stdint.h>

/*
 * The fields of the key command.
 *
 * The command carries the action at byte 0 (1 adds, 3 removes), the mask of
 * stations the key applies to at byte 4 (bit 0, the access point's slot), the
 * key index at 8 and the flags at 12; for an add, the key itself follows from
 * byte 16 and the receive packet number of the key at byte 64.  The flags
 * select the cipher (2 is CCMP) and, with APPLIES_TO_GROUP (bit 6), mark a
 * group key rather than the pairwise one.  A CCMP packet number is 48 bits.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/datapath.h (struct iwl_sec_key_cmd
 * and enum iwl_sec_key_flags) and IEEE Std 802.11-2020 12.5.3.2 (the CCMP
 * packet number).
 */
#define IWIFI_KEY_ACTION_ADD		1U
#define IWIFI_KEY_ACTION_REMOVE		3U
#define IWIFI_KEY_STATION_MASK		1U
#define IWIFI_KEY_SUITE_CCMP		2U
#define IWIFI_KEY_APPLIES_TO_GROUP	0x40U
#define IWIFI_KEY_PACKET_NUMBER_MAX	UINT64_C(0x0000ffffffffffff)

/*
 * The fields of the older images' station key command.
 *
 * The station number at byte 0, the key slot at 1, the flags at 2 (16
 * bits), the key from 4 (32 bytes) and the receive packet number from 36
 * (16 bytes).  The flags hold the cipher (2 CCMP, 0 none), bit 3 (a key of
 * a station rather than a default WEP key), the key index from bit 8, bit 11
 * (the key is no longer valid) and bit 14 (a group key).  This first layout
 * keeps a hole in the receive packet number: its bytes 0 and 1 hold PN0 and
 * PN1, and bytes 4 to 7 PN2 to PN5.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/
 * sta.h (struct iwl_mvm_add_sta_key_common, enum iwl_sta_key_flag).
 */
#define IWIFI_KEY_LEGACY_SUITE_NONE	0x0000U
#define IWIFI_KEY_LEGACY_SUITE_CCMP	0x0002U
#define IWIFI_KEY_LEGACY_STATION_KEY	0x0008U
#define IWIFI_KEY_LEGACY_INDEX_SHIFT	8U
#define IWIFI_KEY_LEGACY_NOT_VALID	0x0800U
#define IWIFI_KEY_LEGACY_GROUP		0x4000U
#define IWIFI_KEY_LEGACY_KEY_OFFSET	4U
#define IWIFI_KEY_LEGACY_PN_OFFSET	36U

static int iwifi_key_request_valid(const struct intel_wifi_key_request *request);
static int iwifi_key_legacy_header(enum intel_wifi_key_kind kind, uint8_t key_index, uint8_t station_id, uint16_t flags, uint8_t *output);
static void iwifi_key_put_le32(uint8_t *bytes, uint32_t value);
static void iwifi_key_put_le64(uint8_t *bytes, uint64_t value);
static int iwifi_key_state_live(const struct intel_wifi_key_state *state, uint64_t connection_generation, uint32_t hardware_epoch);

/*
 * Checks that the selected firmware layout of the key command is the one
 * encoded here.
 */
int
drv_intel_wifi_key_validate(
	const struct intel_wifi_fw_api *api)
{
	/* Refuses a missing selection. */
	if (api == NULL)
		return INTEL_WIFI_KEY_INVALID;

	/* Refuses another key command layout. */
	if (api->key_layout != INTEL_WIFI_KEY_COMMAND_VERSION)
		return INTEL_WIFI_KEY_UNSUPPORTED;

	/* Succeeded: the image speaks the key command this driver encodes. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Encodes the command that installs a CCMP key.
 */
int
drv_intel_wifi_key_add_encode(
	const struct intel_wifi_key_request *request,
	uint8_t output[INTEL_WIFI_KEY_COMMAND_SIZE])
{
	uint32_t flags;
	int valid;

	/* Refuses a malformed request. */
	valid = iwifi_key_request_valid(request);
	if (!valid)
		return INTEL_WIFI_KEY_INVALID;

	/* Refuses a missing output buffer. */
	if (output == NULL)
		return INTEL_WIFI_KEY_INVALID;

	/* Starts from an all-zero command so that unused fields are zero. */
	kern_memset(output, 0, INTEL_WIFI_KEY_COMMAND_SIZE);

	/*
	 * Marks a group key so that the firmware applies it to group traffic.
	 */
	flags = IWIFI_KEY_SUITE_CCMP;
	if (request->kind == INTEL_WIFI_KEY_GROUP_KEY)
		flags |= IWIFI_KEY_APPLIES_TO_GROUP;

	/*
	 * Writes the add action, the station, the key index, the flags and the
	 * key.
	 */
	iwifi_key_put_le32(output, IWIFI_KEY_ACTION_ADD);
	iwifi_key_put_le32(output + 4U, IWIFI_KEY_STATION_MASK);
	iwifi_key_put_le32(output + 8U, request->key_index);
	iwifi_key_put_le32(output + 12U, flags);
	kern_memcpy(output + 16U, request->key, INTEL_WIFI_KEY_BYTES);
	iwifi_key_put_le64(output + 64U, request->receive_packet_number);

	/* Succeeded: the add command is ready to send. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Encodes the command that removes a CCMP key.
 */
int
drv_intel_wifi_key_remove_encode(
	uint64_t connection_generation,
	uint64_t key_generation,
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint8_t output[INTEL_WIFI_KEY_COMMAND_SIZE])
{
	uint32_t flags;

	/*
	 * Refuses a missing buffer, an unset generation or an impossible key
	 * slot.
	 */
	if (output == NULL ||
	    connection_generation == 0U ||
	    key_generation == 0U ||
	    key_index >= INTEL_WIFI_KEY_INDEX_LIMIT ||
	    (kind != INTEL_WIFI_KEY_PAIRWISE &&
	     kind != INTEL_WIFI_KEY_GROUP_KEY) ||
	    (kind == INTEL_WIFI_KEY_PAIRWISE && key_index != 0U)) {
		return INTEL_WIFI_KEY_INVALID;
	}

	/* Starts from an all-zero command so that unused fields are zero. */
	kern_memset(output, 0, INTEL_WIFI_KEY_COMMAND_SIZE);

	/* Marks a group key so that the firmware removes the group key. */
	flags = IWIFI_KEY_SUITE_CCMP;
	if (kind == INTEL_WIFI_KEY_GROUP_KEY)
		flags |= IWIFI_KEY_APPLIES_TO_GROUP;

	/*
	 * Writes the remove action, the station, the key index and the flags.
	 */
	iwifi_key_put_le32(output, IWIFI_KEY_ACTION_REMOVE);
	iwifi_key_put_le32(output + 4U, IWIFI_KEY_STATION_MASK);
	iwifi_key_put_le32(output + 8U, key_index);
	iwifi_key_put_le32(output + 12U, flags);

	/* Succeeded: the remove command is ready to send. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Clears a key command so that no key bytes stay in memory.
 */
void
drv_intel_wifi_key_command_scrub(
	uint8_t command[INTEL_WIFI_KEY_COMMAND_SIZE])
{
	volatile uint8_t *bytes;
	size_t index;

	/* Nothing to clear without a command. */
	if (command == NULL)
		return;

	/*
	 * Writes through a volatile pointer so the clearing is not optimized
	 * away.
	 */
	bytes = command;
	for (index = 0U; index < INTEL_WIFI_KEY_COMMAND_SIZE; index++)
		bytes[index] = 0U;
}

/*
 * Starts the key bookkeeping of one connection.
 */
int
drv_intel_wifi_key_state_init(
	struct intel_wifi_key_state *state,
	uint32_t hardware_epoch,
	uint64_t connection_generation)
{
	/* Refuses a missing state or an unset epoch or connection. */
	if (state == NULL || hardware_epoch == 0U ||
	    connection_generation == 0U) {
		return INTEL_WIFI_KEY_INVALID;
	}

	/* Records the epoch and the connection the keys will belong to. */
	kern_memset(state, 0, sizeof(*state));
	state->hardware_epoch = hardware_epoch;
	state->connection_generation = connection_generation;
	state->initialized = 1U;

	/* Succeeded: the state accepts keys of this connection. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Records a key installed in the firmware that waits to be activated.
 */
int
drv_intel_wifi_key_state_installed(
	struct intel_wifi_key_state *state,
	const struct intel_wifi_key_request *request,
	uint32_t hardware_epoch)
{
	uint64_t *slot;
	int valid;
	int result;

	/* Refuses a malformed request. */
	valid = iwifi_key_request_valid(request);
	if (!valid)
		return INTEL_WIFI_KEY_INVALID;

	/* Refuses a request of an old connection or firmware epoch. */
	result = iwifi_key_state_live(state, request->connection_generation,
				      hardware_epoch);
	if (result != INTEL_WIFI_KEY_OK)
		return result;

	/* Picks the staged slot of the key. */
	if (request->kind == INTEL_WIFI_KEY_PAIRWISE) {
		/* The pairwise key has one slot. */
		slot = &state->staged_pairwise;
	} else {
		/* A group key has one slot per key index. */
		slot = &state->staged_group[request->key_index];
	}

	/* Ignores a second report of the key already staged in the slot. */
	if (*slot == request->key_generation)
		return INTEL_WIFI_KEY_DUPLICATE;

	/* Refuses to overwrite a slot that holds another staged key. */
	if (*slot != 0U)
		return INTEL_WIFI_KEY_STALE;

	/* Stages the key in its slot until the keys are activated. */
	*slot = request->key_generation;

	/* Succeeded: the key is staged. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Makes a staged pairwise and group key the active pair.
 */
int
drv_intel_wifi_key_state_activate(
	struct intel_wifi_key_state *state,
	uint64_t connection_generation,
	uint64_t pairwise_generation,
	uint64_t group_generation,
	uint32_t hardware_epoch)
{
	uint8_t group_index;
	int pairwise_found;
	int found;
	int result;

	/* Refuses unset key generations. */
	if (pairwise_generation == 0U || group_generation == 0U)
		return INTEL_WIFI_KEY_INVALID;

	/* Refuses a request of an old connection or firmware epoch. */
	result = iwifi_key_state_live(state, connection_generation,
				      hardware_epoch);
	if (result != INTEL_WIFI_KEY_OK)
		return result;

	/* Ignores an activation of the pair that is already active. */
	if (state->active_pairwise == pairwise_generation) {
		/* Looks for the group key among the active group keys. */
		for (group_index = 0U;
		     group_index < INTEL_WIFI_KEY_INDEX_LIMIT; group_index++) {
			/* The group key is active too: nothing changes. */
			if (state->active_group[group_index] ==
			    group_generation) {
				return INTEL_WIFI_KEY_DUPLICATE;
			}
		}
	}

	/* Finds the pairwise key, staged or already active. */
	pairwise_found = 0;
	if (state->staged_pairwise == pairwise_generation)
		pairwise_found = 1;
	else if (state->active_pairwise == pairwise_generation)
		pairwise_found = 1;

	/* Refuses a pairwise key that was never installed. */
	if (!pairwise_found)
		return INTEL_WIFI_KEY_MISSING;

	/* Looks for the group key among the staged group keys. */
	found = 0;
	group_index = 0U;
	while (group_index < INTEL_WIFI_KEY_INDEX_LIMIT && !found) {
		/* Stops at the matching slot, or moves to the next one. */
		if (state->staged_group[group_index] == group_generation)
			found = 1;
		else
			group_index++;
	}

	/* Falls back to the active group keys when no staged one matches. */
	if (!found) {
		/* Looks for the group key among the active group keys. */
		group_index = 0U;
		while (group_index < INTEL_WIFI_KEY_INDEX_LIMIT && !found) {
			/*
			 * Stops at the matching slot, or moves to the next one.
			 */
			if (state->active_group[group_index] ==
			    group_generation) {
				found = 1;
			} else {
				group_index++;
			}
		}
	}

	/* Refuses a group key that was never installed. */
	if (!found)
		return INTEL_WIFI_KEY_MISSING;

	/* Makes the pair active and forgets every staged key. */
	kern_memset(state->active_group, 0, sizeof(state->active_group));
	state->active_pairwise = pairwise_generation;
	state->active_group[group_index] = group_generation;
	state->active_group_index = group_index;
	state->staged_pairwise = 0U;
	kern_memset(state->staged_group, 0, sizeof(state->staged_group));

	/* Succeeded: the pair is active. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Forgets a key that was removed from the firmware.
 */
int
drv_intel_wifi_key_state_removed(
	struct intel_wifi_key_state *state,
	uint64_t connection_generation,
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint64_t key_generation,
	uint32_t hardware_epoch)
{
	uint64_t *staged;
	uint64_t *active;
	int result;

	/* Refuses an unset generation or an impossible key slot. */
	if (key_generation == 0U ||
	    key_index >= INTEL_WIFI_KEY_INDEX_LIMIT ||
	    (kind != INTEL_WIFI_KEY_PAIRWISE &&
	     kind != INTEL_WIFI_KEY_GROUP_KEY) ||
	    (kind == INTEL_WIFI_KEY_PAIRWISE && key_index != 0U)) {
		return INTEL_WIFI_KEY_INVALID;
	}

	/* Refuses a request of an old connection or firmware epoch. */
	result = iwifi_key_state_live(state, connection_generation,
				      hardware_epoch);
	if (result != INTEL_WIFI_KEY_OK)
		return result;

	/* Picks the staged and the active slot of the key. */
	if (kind == INTEL_WIFI_KEY_PAIRWISE) {
		/* The pairwise key has one slot of each kind. */
		staged = &state->staged_pairwise;
		active = &state->active_pairwise;
	} else {
		/* A group key has one slot of each kind per key index. */
		staged = &state->staged_group[key_index];
		active = &state->active_group[key_index];
	}

	/* Refuses a key that is neither staged nor active. */
	if (*staged != key_generation && *active != key_generation)
		return INTEL_WIFI_KEY_MISSING;

	/* Clears the staged slot when it holds the key. */
	if (*staged == key_generation)
		*staged = 0U;

	/* Clears the active slot when it holds the key. */
	if (*active == key_generation)
		*active = 0U;

	/* Succeeded: the key is forgotten. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Reports the generation of the active key that decrypts received frames.
 */
int
drv_intel_wifi_key_state_rx_generation(
	const struct intel_wifi_key_state *state,
	uint64_t connection_generation,
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint32_t hardware_epoch,
	uint64_t *key_generation)
{
	uint64_t generation;
	int result;

	/* Refuses a missing output or an impossible key slot. */
	if (key_generation == NULL ||
	    key_index >= INTEL_WIFI_KEY_INDEX_LIMIT ||
	    (kind != INTEL_WIFI_KEY_PAIRWISE &&
	     kind != INTEL_WIFI_KEY_GROUP_KEY) ||
	    (kind == INTEL_WIFI_KEY_PAIRWISE && key_index != 0U)) {
		return INTEL_WIFI_KEY_INVALID;
	}

	/* Refuses a request of an old connection or firmware epoch. */
	result = iwifi_key_state_live(state, connection_generation,
				      hardware_epoch);
	if (result != INTEL_WIFI_KEY_OK)
		return result;

	/* Reads the active slot of the key. */
	if (kind == INTEL_WIFI_KEY_PAIRWISE) {
		/* The pairwise key has one active slot. */
		generation = state->active_pairwise;
	} else {
		/* A group key has one active slot per key index. */
		generation = state->active_group[key_index];
	}

	/* Refuses a key slot that holds no active key. */
	if (generation == 0U)
		return INTEL_WIFI_KEY_MISSING;

	/* Reports the active key's generation. */
	*key_generation = generation;

	/* Succeeded: the active key's generation is reported. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Checks that a frame to send names the active pairwise key and a usable packet number.
 */
int
drv_intel_wifi_key_state_tx_validate(
	const struct intel_wifi_key_state *state,
	uint64_t connection_generation,
	uint64_t key_generation,
	uint8_t key_index,
	uint64_t packet_number,
	uint32_t hardware_epoch)
{
	int result;

	/*
	 * Refuses an unset generation, a group key slot or a packet number out
	 * of range.
	 */
	if (key_generation == 0U ||
	    key_index != 0U ||
	    packet_number == 0U ||
	    packet_number > IWIFI_KEY_PACKET_NUMBER_MAX) {
		return INTEL_WIFI_KEY_INVALID;
	}

	/* Refuses a request of an old connection or firmware epoch. */
	result = iwifi_key_state_live(state, connection_generation,
				      hardware_epoch);
	if (result != INTEL_WIFI_KEY_OK)
		return result;

	/* Refuses a key that is no longer the active pairwise key. */
	if (state->active_pairwise != key_generation)
		return INTEL_WIFI_KEY_STALE;

	/* Succeeded: the frame may be encrypted with the key. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Encodes the older images' command that installs a CCMP key.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_send_sta_key: the key index, the station key bit, CCMP and
 * the group bit; the key bytes; the receive packet number with the hole of
 * the first layout; the first layout's length).
 */
int
drv_intel_wifi_key_legacy_add_encode(
	const struct intel_wifi_key_request *request,
	uint8_t station_id,
	uint8_t output[INTEL_WIFI_KEY_LEGACY_COMMAND_SIZE],
	size_t *length)
{
	uint8_t *packet_number;
	uint64_t value;
	int valid;
	int result;

	/* Refuses a malformed request and missing arguments. */
	valid = iwifi_key_request_valid(request);
	if (!valid || output == NULL || length == NULL)
		return INTEL_WIFI_KEY_INVALID;

	/* Writes the station, the slot and the flags. */
	result = iwifi_key_legacy_header(request->kind, request->key_index, station_id, IWIFI_KEY_LEGACY_SUITE_CCMP, output);
	if (result != INTEL_WIFI_KEY_OK)
		return result;

	/* Writes the key. */
	kern_memcpy(output + IWIFI_KEY_LEGACY_KEY_OFFSET, request->key, INTEL_WIFI_KEY_BYTES);

	/* Writes PN0 and PN1, then PN2 to PN5 after the two-byte hole. */
	packet_number = output + IWIFI_KEY_LEGACY_PN_OFFSET;
	value = request->receive_packet_number;
	packet_number[0] = (uint8_t)value;
	packet_number[1] = (uint8_t)(value >> 8);
	packet_number[4] = (uint8_t)(value >> 16);
	packet_number[5] = (uint8_t)(value >> 24);
	packet_number[6] = (uint8_t)(value >> 32);
	packet_number[7] = (uint8_t)(value >> 40);

	/* Succeeded: the add command is ready to send. */
	*length = INTEL_WIFI_KEY_LEGACY_COMMAND_SIZE;
	return INTEL_WIFI_KEY_OK;
}

/*
 * Encodes the older images' command that removes a CCMP key.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (__iwl_mvm_remove_sta_key: the key index, no cipher, the station key
 * bit, the not-valid bit and the group bit, the key's slot and station).
 */
int
drv_intel_wifi_key_legacy_remove_encode(
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint8_t station_id,
	uint8_t output[INTEL_WIFI_KEY_LEGACY_COMMAND_SIZE],
	size_t *length)
{
	int result;

	/* Refuses missing arguments. */
	if (output == NULL || length == NULL)
		return INTEL_WIFI_KEY_INVALID;

	/* Writes the station, the slot and the flags of an invalid key. */
	result = iwifi_key_legacy_header(kind, key_index, station_id, IWIFI_KEY_LEGACY_SUITE_NONE | IWIFI_KEY_LEGACY_NOT_VALID, output);
	if (result != INTEL_WIFI_KEY_OK)
		return result;

	/* Succeeded: the remove command is ready to send. */
	*length = INTEL_WIFI_KEY_LEGACY_COMMAND_SIZE;
	return INTEL_WIFI_KEY_OK;
}

/*
 * Reports whether a key request names a usable key: 1 when usable, 0 when not.
 */
static int
iwifi_key_request_valid(
	const struct intel_wifi_key_request *request)
{
	/*
	 * Rejects an unset generation, a packet number out of range or an
	 * impossible slot.
	 */
	if (request == NULL ||
	    request->connection_generation == 0U ||
	    request->key_generation == 0U ||
	    request->receive_packet_number > IWIFI_KEY_PACKET_NUMBER_MAX ||
	    request->key_index >= INTEL_WIFI_KEY_INDEX_LIMIT ||
	    (request->kind != INTEL_WIFI_KEY_PAIRWISE &&
	     request->kind != INTEL_WIFI_KEY_GROUP_KEY) ||
	    (request->kind == INTEL_WIFI_KEY_PAIRWISE &&
	     request->key_index != 0U)) {
		return 0;
	}

	/* The request names a usable key. */
	return 1;
}

/* Stores a 32-bit value in little-endian byte order. */
static void
iwifi_key_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0U] = (uint8_t)value;
	bytes[1U] = (uint8_t)(value >> 8);
	bytes[2U] = (uint8_t)(value >> 16);
	bytes[3U] = (uint8_t)(value >> 24);
}

/* Stores a 64-bit value in little-endian byte order. */
static void
iwifi_key_put_le64(
	uint8_t *bytes,
	uint64_t value)
{
	unsigned index;

	/* Writes the eight bytes from the least significant up. */
	for (index = 0U; index < 8U; index++)
		bytes[index] = (uint8_t)(value >> (index * 8U));
}

/*
 * Checks that a key operation belongs to the live connection and firmware
 * epoch.
 */
static int
iwifi_key_state_live(
	const struct intel_wifi_key_state *state,
	uint64_t connection_generation,
	uint32_t hardware_epoch)
{
	/* Refuses a missing or uninitialized state and unset identifiers. */
	if (state == NULL ||
	    !state->initialized ||
	    hardware_epoch == 0U ||
	    connection_generation == 0U) {
		return INTEL_WIFI_KEY_INVALID;
	}

	/* Refuses an operation of an earlier connection or firmware epoch. */
	if (state->hardware_epoch != hardware_epoch ||
	    state->connection_generation != connection_generation) {
		return INTEL_WIFI_KEY_STALE;
	}

	/* Succeeded: the operation belongs to the live connection. */
	return INTEL_WIFI_KEY_OK;
}

/*
 * Clears output and writes the older images' key command header: the
 * station, the key's slot (0 for the pairwise key, 1 + index for a group
 * key) and flags with the station key bit, the key index and, for a group
 * key, the group bit.
 */
static int
iwifi_key_legacy_header(
	enum intel_wifi_key_kind kind,
	uint8_t key_index,
	uint8_t station_id,
	uint16_t flags,
	uint8_t *output)
{
	uint8_t slot;

	/* Refuses an impossible key or station. */
	if (key_index >= INTEL_WIFI_KEY_INDEX_LIMIT ||
	    station_id >= INTEL_WIFI_KEY_LEGACY_SLOTS ||
	    (kind != INTEL_WIFI_KEY_PAIRWISE && kind != INTEL_WIFI_KEY_GROUP_KEY) ||
	    (kind == INTEL_WIFI_KEY_PAIRWISE && key_index != 0U)) {
		return INTEL_WIFI_KEY_INVALID;
	}

	/* The pairwise key's slot, or the group key's after it. */
	slot = 0U;
	flags |= IWIFI_KEY_LEGACY_STATION_KEY;
	flags |= (uint16_t)((uint16_t)key_index << IWIFI_KEY_LEGACY_INDEX_SHIFT);
	if (kind == INTEL_WIFI_KEY_GROUP_KEY) {
		slot = (uint8_t)(1U + key_index);
		flags |= IWIFI_KEY_LEGACY_GROUP;
	}

	/* Writes the header over a cleared command. */
	kern_memset(output, 0, INTEL_WIFI_KEY_LEGACY_COMMAND_SIZE);
	output[0] = station_id;
	output[1] = slot;
	output[2] = (uint8_t)flags;
	output[3] = (uint8_t)(flags >> 8);
	return INTEL_WIFI_KEY_OK;
}

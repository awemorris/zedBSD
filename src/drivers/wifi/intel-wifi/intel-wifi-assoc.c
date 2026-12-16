/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi association-session implementation.
 *
 * One engine runs the session of both command sets: it keeps the order of
 * the commands, their deadlines and answers, the objects the firmware has
 * created and their removal in the reverse order.  Steps 1 to 20 are the
 * newer images' MAC, link and station commands, encoded here; the older
 * images' steps come from intel-wifi-assoc-legacy.c.
 */

#include "intel-wifi-assoc.h"
#include "intel-wifi-assoc-legacy.h"
#include <drivers/kapi/kcrt.h>

/*
 * The firmware objects one association session has created, so that a
 * rollback removes exactly those, in the reverse order.  zedBSD's own bits.
 */
#define IWIFI_ASSOC_RESOURCE_PHY 0x01U
#define IWIFI_ASSOC_RESOURCE_MAC 0x02U
#define IWIFI_ASSOC_RESOURCE_LINK 0x04U
#define IWIFI_ASSOC_RESOURCE_LINK_ACTIVE 0x08U
#define IWIFI_ASSOC_RESOURCE_STATION 0x10U
#define IWIFI_ASSOC_RESOURCE_QUEUE 0x20U
#define IWIFI_ASSOC_RESOURCE_SESSION 0x40U

/*
 * Not an object but a state of the interface: the firmware was told it is
 * associated.  The rollback tells it the interface is not associated any
 * more before anything is removed, as a disconnection does, so that no
 * state of the association stays behind in the firmware for the next
 * interface of the same number.  The firmware failed at the next session's
 * time reservation when an associated interface was removed outright.
 */
#define IWIFI_ASSOC_RESOURCE_MAC_ASSOCIATED 0x80U

/*
 * The queue of TID 0 an association with a QoS link adds at the end of
 * its association stage.  It is above the bits of the older images'
 * objects (intel-wifi-assoc-legacy.c), which share the word.
 */
#define IWIFI_ASSOC_RESOURCE_DATA_QUEUE 0x00040000U

/*
 * The field values of the association commands.
 *
 * - Actions: 1 adds, 2 modifies and 3 removes an object; the same three
 *   codes serve the channel context, interface, link and time reservation.
 *   0xffffffff in the channel context field of a link means "no channel".
 * - Band codes of the channel context: 1 for 2.4 GHz and 0 for 5 GHz.
 * - Interface kind 5 is a client station of an access point.
 * - Receive filter: DELIVER_GROUP_FRAMES (bit 2) passes multicast and
 *   broadcast data, and DELIVER_BEACONS (bit 3) passes beacons to the host
 *   after association, which zedBSD needs because its link-liveness check
 *   is fed by delivered beacons.  NO_ACK_FOR_HOST is 1 in the interface's
 *   no-ACK field.
 * - Link change bits: ACTIVITY (bit 0) changes the active flag, ACK_RATES
 *   (bit 1) the rates and preamble, PROTECTION (bit 2) the protection
 *   word, ACCESS_PARAMETERS (bit 3) the QoS and EDCA entries, BEACON_CLOCK
 *   (bit 4) the beacon and DTIM intervals.  The driver activates the link
 *   with bits 0 and 1, updates it after association with bits 1, 3 and 4
 *   (and 2 when a link was agreed), and deactivates it with bit 0.
 * - Link protection: HT (bit 1) and 40 MHz (bit 2) together, as the
 *   firmware does not tell them apart.  Link QoS: use the EDCA entries
 *   (bit 0) and the link is HT (bit 1).
 * - Station kind 0 is a peer, here the access point.
 * - Queue operations: 0 adds and 1 removes; the firmware's queue numbers run
 *   from 1 to 511.  Management frames use TID 15, and the queue's size code
 *   5 announces 256 descriptors (log2 of the count minus 3).
 * - Time reservation configuration 0 is the reservation for joining a
 *   network; a notice with another configuration is ignored.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/mac-cfg.h (actions, interface
 * kinds, receive filter bits, link change bits and station kinds),
 * drivers/net/wireless/intel/iwlwifi/fw/api/phy-ctxt.h (band codes),
 * drivers/net/wireless/intel/iwlwifi/fw/api/datapath.h (queue operations) and
 * drivers/net/wireless/intel/iwlwifi/fw/api/time-event.h (the time reservation
 * configurations).
 */
#define IWIFI_ASSOC_ACTION_ADD 1U
#define IWIFI_ASSOC_ACTION_MODIFY 2U
#define IWIFI_ASSOC_ACTION_REMOVE 3U
#define IWIFI_ASSOC_INVALID_CONTEXT 0xffffffffU
#define IWIFI_ASSOC_CHANNEL_IN_5GHZ 0U
#define IWIFI_ASSOC_CHANNEL_IN_24GHZ 1U
#define IWIFI_ASSOC_INTERFACE_KIND_CLIENT 5U
#define IWIFI_ASSOC_DELIVER_GROUP_FRAMES 0x04U
#define IWIFI_ASSOC_DELIVER_BEACONS 0x08U
#define IWIFI_ASSOC_NO_ACK_FOR_HOST 1U
#define IWIFI_ASSOC_LINK_CHANGES_ACTIVITY 0x01U
#define IWIFI_ASSOC_LINK_CHANGES_ACK_RATES 0x02U
#define IWIFI_ASSOC_LINK_CHANGES_PROTECTION 0x04U
#define IWIFI_ASSOC_LINK_CHANGES_ACCESS_PARAMETERS 0x08U
#define IWIFI_ASSOC_LINK_CHANGES_BEACON_CLOCK 0x10U
#define IWIFI_ASSOC_LINK_CHANGES_HE 0x20U
#define IWIFI_ASSOC_PEER_KIND_ACCESS_POINT 0U
#define IWIFI_ASSOC_QUEUE_OPERATION_ADD 0U
#define IWIFI_ASSOC_QUEUE_OPERATION_REMOVE 1U
#define IWIFI_ASSOC_QUEUE_MIN 1U
#define IWIFI_ASSOC_QUEUE_MAX 511U
#define IWIFI_ASSOC_MANAGEMENT_TID 15U
#define IWIFI_ASSOC_QUEUE_CB_SIZE 5U
#define IWIFI_ASSOC_RESERVATION_FOR_JOIN 0U
#define IWIFI_ASSOC_LINK_PROTECTION_HT 0x06U
#define IWIFI_ASSOC_LINK_QOS_EDCA 0x01U
#define IWIFI_ASSOC_LINK_QOS_HT 0x02U
#define IWIFI_ASSOC_DATA_TID 0U

/*
 * The HE fields of the link and station commands of an HE association: the
 * BSS colour byte of the link command (the highest colour is 63), the flag
 * that marks the colour disabled, the TXOP duration RTS threshold that turns
 * the threshold off, and the packet extension constellations (7: no
 * extension, 0: BPSK) that together give a 16 microsecond extension for every
 * constellation.
 */
#define IWIFI_ASSOC_HE_COLOR_MAX 63U
#define IWIFI_ASSOC_HE_COLOR_DISABLED 0x01U
#define IWIFI_ASSOC_HE_RTS_THRESHOLD_OFF 1023U
#define IWIFI_ASSOC_HE_EXTENSION_NONE 7U
#define IWIFI_ASSOC_HE_EXTENSION_BPSK 0U
#define IWIFI_ASSOC_HE_EXTENSION_PAIRS 10U

/*
 * The largest codes of an agreed link: width code 3 (160 MHz), primary
 * position 7 (fourth channel above the centre), A-MPDU start spacing code 7
 * (16 microseconds) and A-MPDU length exponent 7 (1048575 bytes).
 */
/* The layout versions the newer images' commands add, by number. */
#define IWIFI_ASSOC_INTERFACE_SETUP_V4_VERSION 4U
#define IWIFI_ASSOC_LINK_SETUP_V8_VERSION 8U
#define IWIFI_ASSOC_PEER_SETUP_V2_VERSION 2U
#define IWIFI_ASSOC_PEER_SETUP_V3_VERSION 3U
#define IWIFI_ASSOC_LINK_WIDTH_CODE_MAX 3U
#define IWIFI_ASSOC_LINK_POSITION_MAX 7U
#define IWIFI_ASSOC_LINK_SPACING_MAX 7U
#define IWIFI_ASSOC_LINK_EXPONENT_MAX 7U


static int iwifi_assoc_address_valid(const uint8_t address[6]);
static void iwifi_assoc_put_le32(uint8_t *bytes, uint32_t value);
static void iwifi_assoc_put_le16(uint8_t *bytes, uint16_t value);
static uint32_t iwifi_assoc_get_le32(const uint8_t *bytes);
static int iwifi_assoc_profile_valid(const struct intel_wifi_assoc_profile *profile, const struct intel_wifi_fw_api *api);
static int iwifi_assoc_step_is_legacy(enum intel_wifi_assoc_step step);
static enum intel_wifi_assoc_step iwifi_assoc_rollback_select(const struct intel_wifi_assoc_state *state);
static int iwifi_assoc_stage_end(struct intel_wifi_assoc_state *state, enum intel_wifi_assoc_phase phase, int result);
static int iwifi_assoc_queue_prepare(struct intel_wifi_assoc_state *state, const struct intel_wifi_assoc_ops *ops, void *argument, uint64_t now_us);
static int iwifi_assoc_legacy_notice(struct intel_wifi_assoc_state *state, const struct intel_wifi_protocol_message *message);
static int iwifi_assoc_select_next(struct intel_wifi_assoc_state *state, enum intel_wifi_assoc_step next, uint64_t now_us);
static int iwifi_assoc_legacy_advance(struct intel_wifi_assoc_state *state, uint64_t now_us);
static int iwifi_assoc_set_step(struct intel_wifi_assoc_state *state, enum intel_wifi_assoc_step step, uint64_t now_us);
static uint32_t iwifi_assoc_next_sequence(uint32_t sequence);
static int iwifi_assoc_update_valid(const struct intel_wifi_assoc_profile *profile, const struct intel_wifi_assoc_update *update, uint8_t station_api);
static int iwifi_assoc_command_encode(const struct intel_wifi_assoc_state *state, struct intel_wifi_assoc_command *command);
static void iwifi_assoc_command_base(const struct intel_wifi_assoc_state *state, struct intel_wifi_assoc_command *command);
static void iwifi_assoc_mac_config_encode(const struct intel_wifi_assoc_state *state, uint32_t action, int associated, struct intel_wifi_assoc_command *command);
static void iwifi_assoc_link_config_encode(const struct intel_wifi_assoc_state *state, uint32_t action, uint32_t modify_mask, uint32_t active, uint32_t phy_id, struct intel_wifi_assoc_command *command);
static void iwifi_assoc_edca_encode(const struct intel_wifi_assoc_edca *categories, uint8_t *output);
static int iwifi_assoc_link_valid(const struct intel_wifi_assoc_link *link);
static void iwifi_assoc_he_packet_extension(uint8_t *field);
static int iwifi_assoc_edca_valid(const struct intel_wifi_assoc_edca *categories);
static const struct intel_wifi_assoc_link *iwifi_assoc_agreed_link(const struct intel_wifi_assoc_state *state);
static void iwifi_assoc_phy_encode(const struct intel_wifi_assoc_state *state, uint32_t action, struct intel_wifi_assoc_command *command);
static void iwifi_assoc_rlc_encode(const struct intel_wifi_assoc_state *state, struct intel_wifi_assoc_command *command);
static void iwifi_assoc_station_config_encode(const struct intel_wifi_assoc_state *state, int associated, struct intel_wifi_assoc_command *command);
static void iwifi_assoc_queue_encode(const struct intel_wifi_assoc_state *state, uint32_t operation, uint8_t tid, struct intel_wifi_assoc_command *command);
static void iwifi_assoc_put_le64(uint8_t *bytes, uint64_t value);
static void iwifi_assoc_session_encode(const struct intel_wifi_assoc_state *state, uint32_t action, struct intel_wifi_assoc_command *command);
static void iwifi_assoc_station_remove_encode(struct intel_wifi_assoc_command *command);
static int iwifi_assoc_command_matches(const struct intel_wifi_assoc_state *state, const struct intel_wifi_assoc_command *command);
static int iwifi_assoc_rollback_begin(struct intel_wifi_assoc_state *state, int failure, uint64_t now_us);
static enum intel_wifi_assoc_step iwifi_assoc_rollback_step(uint32_t resources);
static int iwifi_assoc_response_validate(const struct intel_wifi_assoc_command *command, const struct intel_wifi_assoc_reply *reply);
static uint16_t iwifi_assoc_get_le16(const uint8_t *bytes);
static void iwifi_assoc_mark_uncertain(struct intel_wifi_assoc_state *state, enum intel_wifi_assoc_step step);
static void iwifi_assoc_mark_success(struct intel_wifi_assoc_state *state, enum intel_wifi_assoc_step step);
static int iwifi_assoc_advance(struct intel_wifi_assoc_state *state, uint64_t now_us);
static int iwifi_assoc_exchange_failure(struct intel_wifi_assoc_state *state, int result, uint64_t now_us);

/*
 * Encodes the multicast filter that passes all multicast of the network named
 * by bssid.
 */
int
drv_intel_wifi_assoc_mcast_filter_encode(
	const uint8_t bssid[6],
	uint8_t *output,
	size_t output_capacity)
{
	int valid;

	/* Refuses missing arguments. */
	if (bssid == NULL || output == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses an unset or group address. */
	valid = iwifi_assoc_address_valid(bssid);
	if (!valid)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a buffer smaller than the command. */
	if (output_capacity < INTEL_WIFI_ASSOC_MULTICAST_LIST_SIZE)
		return INTEL_WIFI_ASSOC_BUFFER_TOO_SMALL;

	/* Succeeded: fills the command. */
	kern_memset(output, 0, INTEL_WIFI_ASSOC_MULTICAST_LIST_SIZE);
	output[0U] = 1U;
	output[3U] = 1U;
	kern_memcpy(output + 4U, bssid, 6U);
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the power-save command in layout 1: power save off and a
 * keep-alive period of three DTIM intervals.
 */
int
drv_intel_wifi_assoc_mac_power_encode(
	uint8_t dtim_period,
	uint32_t beacon_interval_ms,
	uint8_t *output,
	size_t output_capacity)
{
	size_t length;
	int result;

	/* Encodes layout 1; the length is the layout's fixed size. */
	result = drv_intel_wifi_assoc_mac_power_encode_layout(
		1U, dtim_period, beacon_interval_ms, output, output_capacity,
		&length);
	return result;
}

/*
 * Encodes the power-save command in a given layout: power save off and a
 * keep-alive period of three DTIM intervals.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/power.h (struct
 * iwl_mac_power_cmd_v2 for the 40 bytes of layout 1 and struct
 * iwl_mac_power_cmd for the 20 bytes of layout 3; the id and colour word at
 * byte 0, the flags at 4 and the keep-alive seconds at 6 are common).
 */
int
drv_intel_wifi_assoc_mac_power_encode_layout(
	uint8_t layout,
	uint8_t dtim_period,
	uint32_t beacon_interval_ms,
	uint8_t *output,
	size_t output_capacity,
	size_t *length)
{
	uint64_t keep_alive_milliseconds;
	uint64_t keep_alive_seconds;
	uint32_t effective_dtim;
	size_t size;

	/* Refuses missing arguments and a zero beacon interval. */
	if (output == NULL || length == NULL || beacon_interval_ms == 0U)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a layout this driver does not encode. */
	if (layout == 1U)
		size = INTEL_WIFI_ASSOC_POWER_SAVE_SIZE;
	else if (layout == 3U)
		size = INTEL_WIFI_ASSOC_POWER_SAVE_V3_SIZE;
	else
		return INTEL_WIFI_ASSOC_UNSUPPORTED;

	/* Refuses a buffer smaller than the command. */
	if (output_capacity < size)
		return INTEL_WIFI_ASSOC_BUFFER_TOO_SMALL;

	/* Treats an unknown DTIM period as every beacon. */
	if (dtim_period == 0U)
		effective_dtim = 1U;
	else
		effective_dtim = dtim_period;

	/* Rounds three DTIM intervals up to whole seconds. */
	keep_alive_milliseconds =
		UINT64_C(3) * effective_dtim * beacon_interval_ms;
	keep_alive_seconds =
		(keep_alive_milliseconds + UINT64_C(999)) / UINT64_C(1000);

	/* Raises a shorter period to the minimum. */
	if (keep_alive_seconds <
	    INTEL_WIFI_ASSOC_POWER_SAVE_KEEP_ALIVE_MIN_SECONDS) {
		keep_alive_seconds =
			INTEL_WIFI_ASSOC_POWER_SAVE_KEEP_ALIVE_MIN_SECONDS;
	}

	/* Refuses a period the 16-bit field cannot hold. */
	if (keep_alive_seconds > UINT16_MAX)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Succeeded: fills the command. */
	kern_memset(output, 0, size);
	iwifi_assoc_put_le32(output, INTEL_WIFI_ASSOC_INTERFACE_SLOT);
	iwifi_assoc_put_le16(output + 4U, 0U);
	iwifi_assoc_put_le16(output + 6U, (uint16_t)keep_alive_seconds);
	*length = size;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the power-save command in the layout the image speaks and names
 * the command version to send it with.
 */
int
drv_intel_wifi_assoc_mac_power_request_build(
	const struct intel_wifi_fw_api *api,
	uint8_t dtim_period,
	uint32_t beacon_interval_ms,
	uint8_t *output,
	size_t output_capacity,
	size_t *length,
	uint8_t *version)
{
	size_t encoded;
	uint8_t layout;
	int result;

	/* Refuses missing arguments. */
	if (api == NULL || output == NULL || length == NULL || version == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Names the layout; 0 is layout 1. */
	layout = api->mac_power_layout;
	if (layout == 0U)
		layout = INTEL_WIFI_ASSOC_POWER_SAVE_VERSION;

	/* Encodes it; the encoder refuses a layout it does not know. */
	result = drv_intel_wifi_assoc_mac_power_encode_layout(
		layout, dtim_period, beacon_interval_ms, output,
		output_capacity, &encoded);
	if (result != INTEL_WIFI_ASSOC_OK)
		return result;

	/* Succeeded: the command is sent with the layout as its version. */
	*length = encoded;
	*version = layout;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Checks the power-save command's answer.
 */
int
drv_intel_wifi_assoc_mac_power_response_validate(
	const uint8_t *response,
	size_t response_length)
{
	uint32_t status;

	/* Refuses a missing answer. */
	if (response == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/*
	 * API 89 may acknowledge MAC_PM_POWER_TABLE with no payload.  The
	 * command-response header remains the authoritative success result.
	 */
	if (response_length == 0U)
		return INTEL_WIFI_ASSOC_OK;

	/* Refuses an answer shorter than the status word. */
	if (response_length < INTEL_WIFI_ASSOC_POWER_SAVE_RESPONSE_SIZE)
		return INTEL_WIFI_ASSOC_TRUNCATED;

	/* Refuses an answer longer than the status word. */
	if (response_length > INTEL_WIFI_ASSOC_POWER_SAVE_RESPONSE_SIZE)
		return INTEL_WIFI_ASSOC_OVERSIZED;

	/* Refuses a nonzero status. */
	status = iwifi_assoc_get_le32(response);
	if (status != 0U)
		return INTEL_WIFI_ASSOC_FIRMWARE;

	/* Succeeded: the firmware accepted the command. */
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Checks that the selected firmware layouts are the association layouts
 * encoded here.
 */
int
drv_intel_wifi_assoc_validate(
	const struct intel_wifi_fw_api *api)
{
	int result;

	/* Refuses a missing selection. */
	if (api == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* The older images' commands are checked with their encoders. */
	if (api->station_api == INTEL_WIFI_STATION_API_LEGACY) {
		result = drv_intel_wifi_assoc_legacy_select(api, NULL);
		return result;
	}

	/* Refuses an image that does not speak the MAC, link and station API. */
	if (api->station_api != INTEL_WIFI_STATION_API_MLD)
		return INTEL_WIFI_ASSOC_UNSUPPORTED;

	/* Refuses another channel context layout. */
	if (api->phy_context_layout != INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_VERSION &&
	    api->phy_context_layout != INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_V6_VERSION) {
		return INTEL_WIFI_ASSOC_UNSUPPORTED;
	}

	/* Refuses another interface layout. */
	if (api->mac_config_layout != INTEL_WIFI_ASSOC_INTERFACE_SETUP_VERSION &&
	    api->mac_config_layout != INTEL_WIFI_ASSOC_INTERFACE_SETUP_V3_VERSION &&
	    api->mac_config_layout != IWIFI_ASSOC_INTERFACE_SETUP_V4_VERSION) {
		return INTEL_WIFI_ASSOC_UNSUPPORTED;
	}

	/* Refuses another link layout. */
	if (api->link_config_layout != INTEL_WIFI_ASSOC_LINK_SETUP_VERSION &&
	    api->link_config_layout != INTEL_WIFI_ASSOC_LINK_SETUP_V7_VERSION &&
	    api->link_config_layout != IWIFI_ASSOC_LINK_SETUP_V8_VERSION) {
		return INTEL_WIFI_ASSOC_UNSUPPORTED;
	}

	/* Refuses another station layout (0 is layout 1). */
	if (api->peer_setup_layout > IWIFI_ASSOC_PEER_SETUP_V3_VERSION)
		return INTEL_WIFI_ASSOC_UNSUPPORTED;

	/* Refuses another receive chains layout (0 is layout 2). */
	if (api->receive_chains_layout != 0U &&
	    api->receive_chains_layout != INTEL_WIFI_ASSOC_RECEIVE_CHAINS_VERSION &&
	    api->receive_chains_layout != INTEL_WIFI_FWAPI_LAYOUT_NOT_SENT) {
		return INTEL_WIFI_ASSOC_UNSUPPORTED;
	}

	/* Refuses another time reservation layout. */
	if (api->session_layout != INTEL_WIFI_ASSOC_TIME_RESERVATION_VERSION)
		return INTEL_WIFI_ASSOC_UNSUPPORTED;

	/* Refuses another power-save layout. */
	if (api->power_layout != 7U)
		return INTEL_WIFI_ASSOC_UNSUPPORTED;

	/* Succeeded: every association command is the one encoded here. */
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Starts an association session for profile and selects its first command.
 */
int
drv_intel_wifi_assoc_begin(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_fw_api *api,
	const struct intel_wifi_assoc_profile *profile,
	uint64_t common_generation,
	uint32_t hardware_epoch,
	uint64_t now_us)
{
	enum intel_wifi_assoc_step first;
	uint32_t next_sequence;
	uint32_t last_completed_sequence;
	int valid;
	int result;

	/* Refuses a missing state. */
	if (state == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a profile the commands cannot carry. */
	valid = iwifi_assoc_profile_valid(profile, api);
	if (!valid)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses an unset operation or firmware boot. */
	if (common_generation == 0U || hardware_epoch == 0U)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Requires every association command. */
	result = drv_intel_wifi_assoc_validate(api);
	if (result != INTEL_WIFI_ASSOC_OK)
		return result;

	/* Refuses a session while another one runs. */
	if (state->initialized && state->phase != INTEL_WIFI_ASSOC_PHASE_IDLE)
		return INTEL_WIFI_ASSOC_OUT_OF_ORDER;

	/* Refuses a second session of the same operation. */
	if (state->initialized &&
	    common_generation == state->last_common_generation) {
		return INTEL_WIFI_ASSOC_STALE;
	}

	/* Restarts the state machine but keeps the sequence numbering. */
	if (state->initialized) {
		next_sequence = state->next_sequence;
		last_completed_sequence = state->last_completed_sequence;
	} else {
		next_sequence = 1U;
		last_completed_sequence = 0U;
	}

	/* Clears the state and records the new session. */
	kern_memset(state, 0, sizeof(*state));
	state->profile = *profile;
	state->common_generation = common_generation;
	state->hardware_epoch = hardware_epoch;
	state->last_common_generation = common_generation;
	state->next_sequence = next_sequence;
	state->last_completed_sequence = last_completed_sequence;
	state->phase = INTEL_WIFI_ASSOC_PHASE_AUTH;
	state->failure = INTEL_WIFI_ASSOC_OK;
	state->initialized = 1U;
	state->station_api = api->station_api;
	state->layouts.phy = api->phy_context_layout;
	state->layouts.mac = api->mac_config_layout;
	state->layouts.link = api->link_config_layout;
	state->layouts.peer = api->peer_setup_layout;
	state->layouts.receive_chains = api->receive_chains_layout;

	/* The older images start with their MAC context and their choices. */
	first = INTEL_WIFI_ASSOC_STEP_MAC_ADD;
	if (api->station_api == INTEL_WIFI_STATION_API_LEGACY) {
		(void)drv_intel_wifi_assoc_legacy_select(api, &state->legacy);
		first = INTEL_WIFI_ASSOC_STEP_LEGACY_MAC_ADD;
	}

	/* Selects the first command; a failure leaves the state cleared. */
	result = iwifi_assoc_set_step(state, first, now_us);
	if (result != INTEL_WIFI_ASSOC_OK) {
		kern_memset(state, 0, sizeof(*state));
		return result;
	}

	/* Succeeded: the first command is ready. */
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Starts the association stage of an authenticated session with the access
 * point's answer.
 */
int
drv_intel_wifi_assoc_begin_update(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_assoc_update *update,
	uint64_t common_generation,
	uint32_t hardware_epoch,
	uint64_t now_us)
{
	enum intel_wifi_assoc_step first;
	int valid;
	int result;

	/* Refuses missing arguments and an unset operation or firmware boot. */
	if (state == NULL ||
	    !state->initialized ||
	    update == NULL ||
	    common_generation == 0U ||
	    hardware_epoch == 0U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses another operation or firmware boot. */
	if (common_generation != state->common_generation ||
	    hardware_epoch != state->hardware_epoch) {
		return INTEL_WIFI_ASSOC_STALE;
	}

	/* Admits only a session whose authentication stage is done. */
	if (state->phase != INTEL_WIFI_ASSOC_PHASE_AUTH_READY)
		return INTEL_WIFI_ASSOC_OUT_OF_ORDER;

	/* Refuses an answer the commands cannot carry. */
	valid = iwifi_assoc_update_valid(&state->profile, update, state->station_api);
	if (!valid)
		return INTEL_WIFI_ASSOC_INVALID;

	/*
	 * Selects the first command of the stage: the channel's widening when
	 * the agreed link is wider than 20 MHz, else the interface's
	 * association (the older images' station's association).
	 */
	first = INTEL_WIFI_ASSOC_STEP_MAC_ASSOCIATE;
	if (update->link.valid != 0U && update->link.width_code != 0U)
		first = INTEL_WIFI_ASSOC_STEP_PHY_WIDEN;
	if (state->station_api == INTEL_WIFI_STATION_API_LEGACY) {
		first = INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_ASSOCIATE;
		if (update->link.valid != 0U && update->link.width_code != 0U)
			first = INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_WIDEN;
	}
	result = iwifi_assoc_set_step(state, first, now_us);
	if (result != INTEL_WIFI_ASSOC_OK)
		return result;

	/* Succeeded: the association stage runs with the answer. */
	state->update = *update;
	state->update_valid = 1U;
	state->phase = INTEL_WIFI_ASSOC_PHASE_ASSOCIATING;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Encodes the session's current command, or reports where the session
 * stands.
 */
int
drv_intel_wifi_assoc_current(
	const struct intel_wifi_assoc_state *state,
	uint64_t now_us,
	struct intel_wifi_assoc_command *command)
{
	int result;

	/* Refuses missing arguments and an unstarted state. */
	if (state == NULL || command == NULL || !state->initialized)
		return INTEL_WIFI_ASSOC_INVALID;

	/* The authentication stage is done. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_AUTH_READY)
		return INTEL_WIFI_ASSOC_AUTH_READY;

	/* The association is done. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_ASSOCIATED)
		return INTEL_WIFI_ASSOC_COMPLETE;

	/* The rollback failed. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_FAILED)
		return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;

	/* An idle state either never started or has rolled back. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_IDLE) {
		/* Refuses a state that never failed. */
		if (state->failure == INTEL_WIFI_ASSOC_OK)
			return INTEL_WIFI_ASSOC_INVALID;

		/* Reports the finished rollback. */
		return INTEL_WIFI_ASSOC_ROLLED_BACK;
	}

	/* Refuses a running state without a command. */
	if (state->step == INTEL_WIFI_ASSOC_STEP_NONE ||
	    state->active_sequence == 0U) {
		return INTEL_WIFI_ASSOC_OUT_OF_ORDER;
	}

	/* The command's time ran out. */
	if (now_us >= state->deadline)
		return INTEL_WIFI_ASSOC_TIMEOUT;

	/* Encodes the command. */
	result = iwifi_assoc_command_encode(state, command);
	if (result != INTEL_WIFI_ASSOC_OK)
		return result;

	/* Succeeded: *command is the command to send. */
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Accepts the firmware's answer to the current command and selects the next
 * one.
 */
int
drv_intel_wifi_assoc_accept(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_assoc_command *command,
	const struct intel_wifi_assoc_reply *reply,
	uint64_t now_us)
{
	struct intel_wifi_assoc_legacy_time_answer time_answer;
	int matches;
	int result;

	/* Refuses missing arguments and an unstarted state. */
	if (state == NULL ||
	    command == NULL ||
	    reply == NULL ||
	    !state->initialized) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a command or answer of another operation or firmware boot. */
	if (command->common_generation != state->common_generation ||
	    command->hardware_epoch != state->hardware_epoch ||
	    reply->common_generation != state->common_generation ||
	    reply->hardware_epoch != state->hardware_epoch) {
		return INTEL_WIFI_ASSOC_STALE;
	}

	/* Refuses a repeat of the answer already accepted. */
	if (command->sequence == state->last_completed_sequence ||
	    reply->sequence == state->last_completed_sequence) {
		return INTEL_WIFI_ASSOC_DUPLICATE;
	}

	/* Refuses a command or answer of another step. */
	if (command->step != state->step ||
	    reply->step != state->step ||
	    command->sequence != state->active_sequence ||
	    reply->sequence != state->active_sequence) {
		return INTEL_WIFI_ASSOC_OUT_OF_ORDER;
	}

	/* Refuses a command that differs from the one the state encodes. */
	matches = iwifi_assoc_command_matches(state, command);
	if (!matches)
		return INTEL_WIFI_ASSOC_OUT_OF_ORDER;

	/* A late answer expires the command. */
	if (now_us >= state->deadline) {
		result = drv_intel_wifi_assoc_expire(state, now_us);
		return result;
	}

	/* A refused command ends the session. */
	if (reply->acknowledgement != 0) {
		/* A refusal during the rollback fails the rollback. */
		if (state->phase == INTEL_WIFI_ASSOC_PHASE_ROLLBACK) {
			state->phase = INTEL_WIFI_ASSOC_PHASE_FAILED;
			state->failure = INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
			return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
		}

		/* Starts the rollback and reports the refusal. */
		(void)iwifi_assoc_rollback_begin(
			state, INTEL_WIFI_ASSOC_FIRMWARE, now_us);
		return INTEL_WIFI_ASSOC_FIRMWARE;
	}

	/* A malformed answer ends the session. */
	result = iwifi_assoc_response_validate(command, reply);
	if (result != INTEL_WIFI_ASSOC_OK) {
		/* A malformed answer during the rollback fails the rollback. */
		if (state->phase == INTEL_WIFI_ASSOC_PHASE_ROLLBACK) {
			state->phase = INTEL_WIFI_ASSOC_PHASE_FAILED;
			state->failure = INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
			return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
		}

		/* Starts the rollback and reports the malformed answer. */
		iwifi_assoc_mark_uncertain(state, state->step);
		(void)iwifi_assoc_rollback_begin(state, result, now_us);
		return result;
	}

	/* Keeps the unique id of the older images' time event. */
	if (command->response_kind == INTEL_WIFI_ASSOC_RESPONSE_TIME_EVENT) {
		(void)drv_intel_wifi_assoc_legacy_time_answer_decode(reply->payload, reply->payload_length, &time_answer);
		state->legacy.time_event_id = time_answer.unique_id;
		state->legacy.time_event_valid = 1U;
	}

	/* Records the answer and selects the next command. */
	state->last_completed_sequence = state->active_sequence;
	iwifi_assoc_mark_success(state, state->step);
	result = iwifi_assoc_advance(state, now_us);

	/* Reports a session that could not go on. */
	if (result != INTEL_WIFI_ASSOC_PENDING &&
	    result != INTEL_WIFI_ASSOC_AUTH_READY &&
	    result != INTEL_WIFI_ASSOC_COMPLETE) {
		return result;
	}

	/* Succeeded: reports the next command or the end of a stage. */
	return result;
}

/*
 * Accepts the firmware's notice about the session's time reservation.
 */
int
drv_intel_wifi_assoc_session_event_accept(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_protocol_message *message,
	uint64_t common_generation,
	uint32_t hardware_epoch)
{
	uint32_t mac_id;
	uint32_t status;
	uint32_t start;
	uint32_t configuration_id;
	int result;

	/* Refuses missing arguments and unset generations. */
	if (state == NULL ||
	    message == NULL ||
	    !state->initialized ||
	    common_generation == 0U ||
	    hardware_epoch == 0U ||
	    message->generation == 0U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses a notice of another operation or firmware boot. */
	if (common_generation != state->common_generation ||
	    hardware_epoch != state->hardware_epoch ||
	    message->generation != hardware_epoch) {
		return INTEL_WIFI_ASSOC_STALE;
	}

	/* A session of the older images takes their time event notice. */
	if (state->station_api == INTEL_WIFI_STATION_API_LEGACY) {
		result = iwifi_assoc_legacy_notice(state, message);
		return result;
	}

	/* Refuses any other notification and another layout. */
	if (message->group != INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP ||
	    message->opcode != INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_OPCODE ||
	    message->version !=
		    INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_LAYOUT_VERSION) {
		return INTEL_WIFI_ASSOC_UNSUPPORTED;
	}

	/* Refuses a message the firmware marked as failed. */
	if ((message->flags & INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK) != 0U)
		return INTEL_WIFI_ASSOC_FIRMWARE;

	/* Refuses a command answer. */
	if ((message->queue & 0x80U) == 0U)
		return INTEL_WIFI_ASSOC_OUT_OF_ORDER;

	/* Refuses a notice without a payload. */
	if (message->payload == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Refuses a short notice. */
	if (message->payload_length <
	    INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_SIZE) {
		return INTEL_WIFI_ASSOC_TRUNCATED;
	}

	/* Refuses a long notice. */
	if (message->payload_length >
	    INTEL_WIFI_ASSOC_TIME_RESERVATION_NOTICE_SIZE) {
		return INTEL_WIFI_ASSOC_OVERSIZED;
	}

	/* Refuses a status or start flag other than 0 or 1. */
	mac_id = iwifi_assoc_get_le32(message->payload);
	status = iwifi_assoc_get_le32(message->payload + 4U);
	start = iwifi_assoc_get_le32(message->payload + 8U);
	configuration_id = iwifi_assoc_get_le32(message->payload + 12U);
	if (status > 1U || start > 1U)
		return INTEL_WIFI_ASSOC_FIRMWARE;

	/*
	 * Ignores another interface, another reservation, a failure, and the
	 * start of the reservation.
	 */
	if (mac_id != INTEL_WIFI_ASSOC_INTERFACE_SLOT ||
	    configuration_id != IWIFI_ASSOC_RESERVATION_FOR_JOIN ||
	    status != 1U ||
	    start != 0U) {
		return INTEL_WIFI_ASSOC_EVENT_IGNORED;
	}

	/* Refuses a second end of the reservation. */
	if (state->session_ended != 0U)
		return INTEL_WIFI_ASSOC_DUPLICATE;

	/* Succeeded: the reservation ended and needs no removal. */
	state->session_ended = 1U;
	state->resources &= ~IWIFI_ASSOC_RESOURCE_SESSION;
	return INTEL_WIFI_ASSOC_SESSION_EXPIRED;
}

/*
 * Ends the current command whose time ran out and starts the rollback.
 */
int
drv_intel_wifi_assoc_expire(
	struct intel_wifi_assoc_state *state,
	uint64_t now_us)
{
	/* Refuses a state without a command whose time ran out. */
	if (state == NULL ||
	    !state->initialized ||
	    state->step == INTEL_WIFI_ASSOC_STEP_NONE ||
	    now_us < state->deadline) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* A timeout during the rollback fails the rollback. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_ROLLBACK) {
		state->phase = INTEL_WIFI_ASSOC_PHASE_FAILED;
		state->failure = INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
		return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
	}

	/* Starts the rollback and reports the timeout. */
	iwifi_assoc_mark_uncertain(state, state->step);
	(void)iwifi_assoc_rollback_begin(state, INTEL_WIFI_ASSOC_TIMEOUT,
					 now_us);
	return INTEL_WIFI_ASSOC_TIMEOUT;
}

/*
 * Cancels a running session by starting its rollback.
 */
int
drv_intel_wifi_assoc_cancel(
	struct intel_wifi_assoc_state *state,
	uint64_t common_generation,
	uint32_t hardware_epoch,
	uint64_t now_us)
{
	int result;

	/* Refuses missing arguments and an unset operation or firmware boot. */
	if (state == NULL ||
	    !state->initialized ||
	    common_generation == 0U ||
	    hardware_epoch == 0U) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses another operation or firmware boot. */
	if (common_generation != state->common_generation ||
	    hardware_epoch != state->hardware_epoch) {
		return INTEL_WIFI_ASSOC_STALE;
	}

	/* The rollback already runs. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_ROLLBACK)
		return INTEL_WIFI_ASSOC_PENDING;

	/* The session has already rolled back. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_IDLE)
		return INTEL_WIFI_ASSOC_ROLLED_BACK;

	/* The rollback already failed. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_FAILED)
		return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;

	/* Starts the rollback. */
	iwifi_assoc_mark_uncertain(state, state->step);
	result = iwifi_assoc_rollback_begin(
		state, INTEL_WIFI_ASSOC_ROLLED_BACK, now_us);
	if (result == INTEL_WIFI_ASSOC_ROLLBACK_FAILED)
		return result;

	/* Succeeded: the rollback is pending or already done. */
	return result;
}

/*
 * Runs the session through ops until it reaches the end of a stage, rolls
 * back, or fails.
 */
int
drv_intel_wifi_assoc_drive(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_assoc_ops *ops,
	void *argument)
{
	struct intel_wifi_assoc_command command;
	struct intel_wifi_assoc_reply reply;
	uint64_t now_us;
	int result;
	unsigned int count;

	/* Refuses missing arguments and incomplete operations. */
	if (state == NULL ||
	    ops == NULL ||
	    ops->clock_us == NULL ||
	    ops->exchange == NULL) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Refuses an older images' session without the transport's queues. */
	if (state->station_api == INTEL_WIFI_STATION_API_LEGACY &&
	    (ops->queue_start == NULL || ops->queue_stop == NULL)) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Sends at most the command limit of one session. */
	for (count = 0U; count < INTEL_WIFI_ASSOC_COMMAND_LIMIT; count++) {
		/* Starts or stops the transport's queue a queue step names. */
		now_us = ops->clock_us(argument);
		result = iwifi_assoc_queue_prepare(state, ops, argument, now_us);
		if (result != INTEL_WIFI_ASSOC_OK)
			continue;

		/* Encodes the current command. */
		result = drv_intel_wifi_assoc_current(state, now_us, &command);

		/* Stops at the end of a stage, a rollback, or its failure. */
		if (result == INTEL_WIFI_ASSOC_AUTH_READY ||
		    result == INTEL_WIFI_ASSOC_COMPLETE ||
		    result == INTEL_WIFI_ASSOC_ROLLED_BACK ||
		    result == INTEL_WIFI_ASSOC_ROLLBACK_FAILED) {
			/* A rollback reports the failure that caused it. */
			if (result == INTEL_WIFI_ASSOC_ROLLED_BACK)
				return state->failure;

			/* Reports where the session stands. */
			return result;
		}

		/* Expires a command whose time ran out. */
		if (result == INTEL_WIFI_ASSOC_TIMEOUT) {
			(void)drv_intel_wifi_assoc_expire(state, now_us);
			continue;
		}

		/* Reports any other refusal. */
		if (result != INTEL_WIFI_ASSOC_OK)
			return result;

		/* Sends the command; a failed exchange starts the rollback. */
		kern_memset(&reply, 0, sizeof(reply));
		result = ops->exchange(argument, &command, &reply);
		now_us = ops->clock_us(argument);
		if (result != INTEL_WIFI_ASSOC_OK) {
			(void)iwifi_assoc_exchange_failure(state, result,
							   now_us);
			continue;
		}

		/* Stops at the end of a stage. */
		result = drv_intel_wifi_assoc_accept(state, &command, &reply,
						      now_us);
		if (result == INTEL_WIFI_ASSOC_AUTH_READY ||
		    result == INTEL_WIFI_ASSOC_COMPLETE) {
			return result;
		}

		/* Goes on with the next command or the rollback. */
		if (result == INTEL_WIFI_ASSOC_PENDING ||
		    result == INTEL_WIFI_ASSOC_FIRMWARE ||
		    result == INTEL_WIFI_ASSOC_TIMEOUT) {
			continue;
		}

		/* A rollback reports the failure that caused it. */
		if (result == INTEL_WIFI_ASSOC_ROLLED_BACK)
			return state->failure;

		/* Starts the rollback for an answer that does not fit. */
		if (result == INTEL_WIFI_ASSOC_STALE ||
		    result == INTEL_WIFI_ASSOC_OUT_OF_ORDER ||
		    result == INTEL_WIFI_ASSOC_DUPLICATE) {
			(void)iwifi_assoc_exchange_failure(state, result,
							   now_us);
			continue;
		}

		/* Reports any other failure. */
		return result;
	}

	/* The command limit ran out; the rollback failed. */
	state->phase = INTEL_WIFI_ASSOC_PHASE_FAILED;
	state->failure = INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
	return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
}

/*
 * Reports whether address is a set individual address: 1 when it is, 0 when
 * not.
 */
static int
iwifi_assoc_address_valid(
	const uint8_t address[6])
{
	size_t index;
	int any;

	/* Refuses a missing address and a group address. */
	if (address == NULL || (address[0] & 1U) != 0U)
		return 0;

	/* Looks for a nonzero byte. */
	any = 0;
	for (index = 0U; index < 6U; index++) {
		/* Notes a nonzero byte. */
		if (address[index] != 0U)
			any = 1;
	}

	/* Reports whether the address is set. */
	return any;
}

/* Stores a 32-bit value little-endian. */
static void
iwifi_assoc_put_le32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
	bytes[2] = (uint8_t)(value >> 16);
	bytes[3] = (uint8_t)(value >> 24);
}

/* Stores a 16-bit value little-endian. */
static void
iwifi_assoc_put_le16(
	uint8_t *bytes,
	uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

/* Reads a little-endian 32-bit value. */
static uint32_t
iwifi_assoc_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/*
 * Reports whether the commands can carry profile: 1 when they can, 0 when
 * not.
 */
static int
iwifi_assoc_profile_valid(
	const struct intel_wifi_assoc_profile *profile,
	const struct intel_wifi_fw_api *api)
{
	uint8_t channel;
	int channel_valid;
	int valid;
	int result;

	/* Refuses a missing profile. */
	if (profile == NULL)
		return 0;

	/* Refuses an unset or group own address. */
	valid = iwifi_assoc_address_valid(profile->station_address);
	if (!valid)
		return 0;

	/* Refuses an unset or group BSSID. */
	valid = iwifi_assoc_address_valid(profile->bssid);
	if (!valid)
		return 0;

	/* Refuses a BSSID equal to the own address. */
	result = kern_memcmp(profile->station_address, profile->bssid, 6U);
	if (result == 0)
		return 0;

	/* Accepts only a channel one of the bands defines. */
	channel = profile->channel;
	channel_valid = 0;
	if (channel >= 1U && channel <= 14U)
		channel_valid = 1;
	if (channel >= 36U && channel <= 144U && ((channel - 36U) % 4U) == 0U)
		channel_valid = 1;
	if (channel >= 149U && channel <= 181U &&
	    ((channel - 149U) % 4U) == 0U) {
		channel_valid = 1;
	}

	/* Refuses any other channel. */
	if (!channel_valid)
		return 0;

	/* Refuses another channel width and an unusable chain mask. */
	if (profile->channel_width_mhz != INTEL_WIFI_ASSOC_CHANNEL_WIDTH_MHZ ||
	    profile->rx_chain_mask == 0U ||
	    profile->rx_chain_mask > 7U) {
		return 0;
	}

	/* Refuses no ACK rate and flags other than 0 or 1. */
	if ((profile->cck_ack_rates | profile->ofdm_ack_rates) == 0U ||
	    profile->short_preamble > 1U ||
	    profile->short_slot > 1U ||
	    profile->qos > 1U) {
		return 0;
	}

	/* The older images' queues belong to the transport. */
	if (api != NULL && api->station_api == INTEL_WIFI_STATION_API_LEGACY) {
		/* Refuses a zero beacon interval. */
		if (profile->beacon_interval_tu == 0U)
			return 0;

		/* Checks the fields only the older images use. */
		valid = drv_intel_wifi_assoc_legacy_profile_valid(profile);
		if (!valid)
			return 0;
	} else {
		/* Refuses a zero beacon interval and unset queue addresses. */
		if (profile->beacon_interval_tu == 0U ||
		    profile->queue_byte_count_address == 0U ||
		    profile->queue_descriptor_address == 0U) {
			return 0;
		}

		/* Refuses misaligned queue addresses. */
		if ((profile->queue_byte_count_address & 3U) != 0U ||
		    (profile->queue_descriptor_address & 255U) != 0U) {
			return 0;
		}
	}

	/* Checks every access category's parameters. */
	valid = iwifi_assoc_edca_valid(profile->edca);
	if (!valid)
		return 0;

	/* The profile is valid. */
	return 1;
}

/*
 * Reports whether the commands can carry an agreed link: 1 when they can
 * (or no link was agreed), 0 when not.
 */
static int
iwifi_assoc_link_valid(
	const struct intel_wifi_assoc_link *link)
{
	int valid;

	/* An association without a link carries nothing more. */
	if (link->valid == 0U)
		return 1;

	/* Refuses codes beyond the commands' fields and flags other than 0 or 1. */
	if (link->width_code > IWIFI_ASSOC_LINK_WIDTH_CODE_MAX ||
	    link->position > IWIFI_ASSOC_LINK_POSITION_MAX ||
	    link->ampdu_spacing > IWIFI_ASSOC_LINK_SPACING_MAX ||
	    link->ampdu_exponent > IWIFI_ASSOC_LINK_EXPONENT_MAX ||
	    link->qos > 1U ||
	    link->ht > 1U ||
	    link->he > 1U ||
	    link->he_bss_color > IWIFI_ASSOC_HE_COLOR_MAX ||
	    link->he_color_disabled > 1U ||
	    link->protection > 1U ||
	    link->mimo > 1U ||
	    link->data_queue > 1U) {
		return 0;
	}

	/* A 20 MHz channel has its primary channel at the only position. */
	if (link->width_code == 0U && link->position != 0U)
		return 0;

	/* An HE link is also an HT link. */
	if (link->he != 0U && link->ht == 0U)
		return 0;

	/* QoS data needs the data queue, which only QoS data uses. */
	if (link->qos != link->data_queue)
		return 0;

	/* Refuses unset or misaligned addresses of the data queue. */
	if (link->data_queue != 0U) {
		if (link->data_queue_byte_count_address == 0U ||
		    link->data_queue_descriptor_address == 0U ||
		    (link->data_queue_byte_count_address & 3U) != 0U ||
		    (link->data_queue_descriptor_address & 255U) != 0U) {
			return 0;
		}
	}

	/* Checks the access point's parameters of the four categories. */
	if (link->qos != 0U) {
		valid = iwifi_assoc_edca_valid(link->edca);
		if (!valid)
			return 0;
	}

	/* The link is valid. */
	return 1;
}

/*
 * Reports whether four access categories' parameters fit the link command:
 * 1 when they do, 0 when not.
 */
static int
iwifi_assoc_edca_valid(
	const struct intel_wifi_assoc_edca *categories)
{
	const struct intel_wifi_assoc_edca *edca;
	size_t index;

	/* Checks every access category's parameters. */
	for (index = 0U; index < INTEL_WIFI_ASSOC_EDCA_COUNT; index++) {
		/* Refuses out-of-range values and a reversed window. */
		edca = &categories[index];
		if (edca->ecw_min > 15U ||
		    edca->ecw_max > 15U ||
		    edca->ecw_min > edca->ecw_max ||
		    edca->aifsn > 15U ||
		    edca->txop_32us > 2047U) {
			return 0;
		}
	}

	/* The parameters are valid. */
	return 1;
}

/*
 * Reports the link the session's association agreed, or NULL before the
 * association stage and when no link was agreed.
 */
static const struct intel_wifi_assoc_link *
iwifi_assoc_agreed_link(
	const struct intel_wifi_assoc_state *state)
{
	/* No answer of the access point yet, or no link in it. */
	if (!state->update_valid || state->update.link.valid == 0U)
		return NULL;

	/* Reports the link. */
	return &state->update.link;
}

/* Makes step the current command under a fresh sequence and deadline. */
static int
iwifi_assoc_set_step(
	struct intel_wifi_assoc_state *state,
	enum intel_wifi_assoc_step step,
	uint64_t now_us)
{
	uint64_t timeout_us;

	/*
	 * The older images' flush also has the transport's wait for the
	 * flushed queues; any other command has its second.
	 */
	timeout_us = INTEL_WIFI_ASSOC_COMMAND_TIMEOUT_US;
	if (step == INTEL_WIFI_ASSOC_STEP_LEGACY_TX_FLUSH)
		timeout_us = INTEL_WIFI_ASSOC_FLUSH_TIMEOUT_US;

	/* Refuses missing arguments and a deadline beyond the clock. */
	if (state == NULL ||
	    step == INTEL_WIFI_ASSOC_STEP_NONE ||
	    now_us > UINT64_MAX - timeout_us) {
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Succeeded: step is the current command. */
	state->step = step;
	state->active_sequence = state->next_sequence;
	state->next_sequence = iwifi_assoc_next_sequence(state->next_sequence);
	state->deadline = now_us + timeout_us;
	return INTEL_WIFI_ASSOC_OK;
}

/* Returns the sequence number after sequence, skipping zero as unset. */
static uint32_t
iwifi_assoc_next_sequence(
	uint32_t sequence)
{
	/* Skips zero when the counter wraps. */
	sequence++;
	if (sequence == 0U)
		sequence = 1U;

	/* Reports the next number. */
	return sequence;
}

/*
 * Reports whether the commands can carry update: 1 when they can, 0 when not.
 */
static int
iwifi_assoc_update_valid(
	const struct intel_wifi_assoc_profile *profile,
	const struct intel_wifi_assoc_update *update,
	uint8_t station_api)
{
	uint64_t dtim_offset;
	uint32_t interval;
	int valid;

	/* Refuses missing arguments and an association id out of range. */
	if (profile == NULL ||
	    update == NULL ||
	    update->association_id == 0U ||
	    update->association_id > 2007U) {
		return 0;
	}

	/* Refuses a link the session's command set cannot carry. */
	if (station_api == INTEL_WIFI_STATION_API_LEGACY)
		valid = drv_intel_wifi_assoc_legacy_link_valid(&update->link);
	else
		valid = iwifi_assoc_link_valid(&update->link);
	if (!valid)
		return 0;

	/*
	 * A probe response need not carry TIM.  Association is permitted
	 * without DTIM knowledge, and beacon delivery stays enabled.
	 *
	 * Procedure referenced: OpenBSD 0f464d413c50 sys/dev/pci/if_iwx.c
	 * (iwx_mac_ctxt_cmd_fill_sta).
	 */
	if (update->dtim_period == 0U) {
		/* Refuses a DTIM count without a DTIM period. */
		if (update->dtim_count != 0U)
			return 0;

		/* The update is valid without DTIM knowledge. */
		return 1;
	}

	/* Refuses a DTIM count beyond the period. */
	if (update->dtim_count >= update->dtim_period)
		return 0;

	/* Refuses a DTIM interval or offset the fields cannot hold. */
	interval = (uint32_t)profile->beacon_interval_tu *
		   (uint32_t)update->dtim_period;
	dtim_offset = (uint64_t)update->dtim_count *
		      (uint64_t)profile->beacon_interval_tu * UINT64_C(1024);
	if (interval < profile->beacon_interval_tu ||
	    dtim_offset > UINT32_MAX) {
		return 0;
	}

	/* The update is valid. */
	return 1;
}

/* Encodes the command of the state's current step. */
static int
iwifi_assoc_command_encode(
	const struct intel_wifi_assoc_state *state,
	struct intel_wifi_assoc_command *command)
{
	const struct intel_wifi_assoc_link *link;
	uint32_t changes;
	int result;

	/* Fills the fields every command shares. */
	iwifi_assoc_command_base(state, command);

	/* The older images' steps are encoded with their commands. */
	if (iwifi_assoc_step_is_legacy(state->step)) {
		result = drv_intel_wifi_assoc_legacy_step_encode(state, command);
		return result;
	}

	/* Encodes the step's command. */
	switch (state->step) {
	case INTEL_WIFI_ASSOC_STEP_MAC_ADD:
		iwifi_assoc_mac_config_encode(state, IWIFI_ASSOC_ACTION_ADD, 0,
					      command);
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ADD:
		iwifi_assoc_link_config_encode(
			state, IWIFI_ASSOC_ACTION_ADD, 0U, 0U,
			IWIFI_ASSOC_INVALID_CONTEXT, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_PHY_ADD:
		iwifi_assoc_phy_encode(state, IWIFI_ASSOC_ACTION_ADD, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_RECEIVE_CHAINS:
		iwifi_assoc_rlc_encode(state, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ASSIGN:
		iwifi_assoc_link_config_encode(state, IWIFI_ASSOC_ACTION_MODIFY,
					       0U, 0U, 0U, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ACTIVATE:
		iwifi_assoc_link_config_encode(
			state, IWIFI_ASSOC_ACTION_MODIFY,
			IWIFI_ASSOC_LINK_CHANGES_ACTIVITY |
				IWIFI_ASSOC_LINK_CHANGES_ACK_RATES,
			1U, 0U, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_STATION_ADD:
		iwifi_assoc_station_config_encode(state, 0, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_QUEUE_ENABLE:
		iwifi_assoc_queue_encode(state, IWIFI_ASSOC_QUEUE_OPERATION_ADD,
					 IWIFI_ASSOC_MANAGEMENT_TID, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_PHY_WIDEN:
		iwifi_assoc_phy_encode(state, IWIFI_ASSOC_ACTION_MODIFY, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_ENABLE:
		iwifi_assoc_queue_encode(state, IWIFI_ASSOC_QUEUE_OPERATION_ADD,
					 IWIFI_ASSOC_DATA_TID, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_REMOVE:
		iwifi_assoc_queue_encode(state,
					 IWIFI_ASSOC_QUEUE_OPERATION_REMOVE,
					 IWIFI_ASSOC_DATA_TID, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_SESSION_PROTECT:
		iwifi_assoc_session_encode(state, IWIFI_ASSOC_ACTION_ADD,
					   command);
		break;
	case INTEL_WIFI_ASSOC_STEP_MAC_ASSOCIATE:
		iwifi_assoc_mac_config_encode(state, IWIFI_ASSOC_ACTION_MODIFY,
					      1, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ASSOCIATE:
		/* An agreed link also changes the protection word. */
		changes = IWIFI_ASSOC_LINK_CHANGES_ACK_RATES |
			  IWIFI_ASSOC_LINK_CHANGES_ACCESS_PARAMETERS |
			  IWIFI_ASSOC_LINK_CHANGES_BEACON_CLOCK;
		link = iwifi_assoc_agreed_link(state);
		if (link != NULL)
			changes |= IWIFI_ASSOC_LINK_CHANGES_PROTECTION;

		/* An HE link also sends the HE parameters. */
		if (link != NULL && link->he != 0U)
			changes |= IWIFI_ASSOC_LINK_CHANGES_HE;
		iwifi_assoc_link_config_encode(state, IWIFI_ASSOC_ACTION_MODIFY,
					       changes, 1U, 0U, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_STATION_UPDATE:
		iwifi_assoc_station_config_encode(state, 1, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_MAC_DISASSOCIATE:
		iwifi_assoc_mac_config_encode(state, IWIFI_ASSOC_ACTION_MODIFY,
					      0, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_SESSION_REMOVE:
		iwifi_assoc_session_encode(state, IWIFI_ASSOC_ACTION_REMOVE,
					   command);
		break;
	case INTEL_WIFI_ASSOC_STEP_QUEUE_REMOVE:
		iwifi_assoc_queue_encode(
			state, IWIFI_ASSOC_QUEUE_OPERATION_REMOVE,
			IWIFI_ASSOC_MANAGEMENT_TID, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_STATION_REMOVE:
		iwifi_assoc_station_remove_encode(command);
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_DEACTIVATE:
		iwifi_assoc_link_config_encode(state, IWIFI_ASSOC_ACTION_MODIFY,
					       IWIFI_ASSOC_LINK_CHANGES_ACTIVITY,
					       0U, 0U, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_REMOVE:
		iwifi_assoc_link_config_encode(
			state, IWIFI_ASSOC_ACTION_REMOVE, 0U, 0U,
			IWIFI_ASSOC_INVALID_CONTEXT, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_MAC_REMOVE:
		iwifi_assoc_mac_config_encode(state, IWIFI_ASSOC_ACTION_REMOVE,
					      0, command);
		break;
	case INTEL_WIFI_ASSOC_STEP_PHY_REMOVE:
		iwifi_assoc_phy_encode(state, IWIFI_ASSOC_ACTION_REMOVE,
				       command);
		break;
	case INTEL_WIFI_ASSOC_STEP_NONE:
	default:
		/* Refuses a state without a command. */
		return INTEL_WIFI_ASSOC_INVALID;
	}

	/* Succeeded: *command is encoded. */
	return INTEL_WIFI_ASSOC_OK;
}

/* Fills the step, sequence, generations and deadline of a command. */
static void
iwifi_assoc_command_base(
	const struct intel_wifi_assoc_state *state,
	struct intel_wifi_assoc_command *command)
{
	kern_memset(command, 0, sizeof(*command));
	command->step = state->step;
	command->sequence = state->active_sequence;
	command->common_generation = state->common_generation;
	command->hardware_epoch = state->hardware_epoch;
	command->deadline = state->deadline;
}

/* Encodes the interface command for action. */
static void
iwifi_assoc_mac_config_encode(
	const struct intel_wifi_assoc_state *state,
	uint32_t action,
	int associated,
	struct intel_wifi_assoc_command *command)
{
	const struct intel_wifi_assoc_link *link;
	uint32_t filter;

	/* Builds the MAC configuration command. */
	command->header = INTEL_WIFI_ASSOC_HEADER_WIDE;
	command->group = INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP;
	command->opcode = INTEL_WIFI_ASSOC_INTERFACE_SETUP_OPCODE;
	command->wire_version = 0U;
	command->layout_version = state->layouts.mac;
	command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_EMPTY;
	command->payload_length = INTEL_WIFI_ASSOC_INTERFACE_SETUP_SIZE;

	/* Layout 4 adds four bytes after the client data (the NAN union). */
	if (state->layouts.mac == IWIFI_ASSOC_INTERFACE_SETUP_V4_VERSION)
		command->payload_length = INTEL_WIFI_ASSOC_INTERFACE_SETUP_V4_SIZE;
	iwifi_assoc_put_le32(command->payload, INTEL_WIFI_ASSOC_INTERFACE_SLOT);
	iwifi_assoc_put_le32(command->payload + 4U, action);

	/* A removal names only the interface. */
	if (action == IWIFI_ASSOC_ACTION_REMOVE)
		return;

	/* Describes the client interface. */
	iwifi_assoc_put_le32(command->payload + 8U,
			     IWIFI_ASSOC_INTERFACE_KIND_CLIENT);
	kern_memcpy(command->payload + 12U, state->profile.station_address, 6U);

	/*
	 * The common WLAN liveness contract is refreshed by delivered beacons.
	 * Keep them visible after association until a firmware missed-beacon
	 * notification is explicitly adapted to that contract.
	 */
	filter = IWIFI_ASSOC_DELIVER_GROUP_FRAMES |
		 IWIFI_ASSOC_DELIVER_BEACONS;
	iwifi_assoc_put_le32(command->payload + 20U, filter);
	iwifi_assoc_put_le32(command->payload + 32U,
			     IWIFI_ASSOC_NO_ACK_FOR_HOST);

	/* An associated interface carries its association id. */
	if (associated) {
		command->payload[36U] = 1U;
		iwifi_assoc_put_le16(command->payload + 40U,
				     state->update.association_id);

		/*
		 * An HE link tells the firmware the interface uses HE.
		 *
		 * Layout 2 holds he_support as a 16-bit word at byte 24;
		 * layouts 3 and 4 hold it as a byte there, followed by he_ap_support,
		 * eht_support and uhr_support (all 0) and a reserved word at 28.
		 * The bytes are the same in all three.
		 *
		 * Values referenced: Linux v7.3
		 * drivers/net/wireless/intel/iwlwifi/fw/api/mac-cfg.h (struct
		 * iwl_mac_config_cmd, struct iwl_mac_wifi_gen_support and
		 * struct iwl_mac_wifi_gen_support_v2, he_support at byte 24).
		 *
		 * Procedure referenced: Linux v7.2
		 * drivers/net/wireless/intel/iwlwifi/mvm/mld-mac.c
		 * (iwl_mvm_mld_set_he_support).
		 */
		link = iwifi_assoc_agreed_link(state);
		if (link != NULL && link->he != 0U)
			command->payload[24U] = 1U;
	} else {
		command->payload[36U] = 0U;
	}
}

/* Encodes the link command for action. */
static void
iwifi_assoc_link_config_encode(
	const struct intel_wifi_assoc_state *state,
	uint32_t action,
	uint32_t modify_mask,
	uint32_t active,
	uint32_t phy_id,
	struct intel_wifi_assoc_command *command)
{
	const struct intel_wifi_assoc_link *link;
	uint32_t protection;
	uint32_t qos;
	uint8_t dtim_period;

	/* Builds the link configuration command. */
	command->header = INTEL_WIFI_ASSOC_HEADER_WIDE;
	command->group = INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP;
	command->opcode = INTEL_WIFI_ASSOC_LINK_SETUP_OPCODE;
	command->wire_version = 0U;
	command->layout_version = state->layouts.link;
	command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_EMPTY;
	command->payload_length = INTEL_WIFI_ASSOC_LINK_SETUP_SIZE;
	iwifi_assoc_put_le32(command->payload, action);
	iwifi_assoc_put_le32(command->payload + 4U, INTEL_WIFI_ASSOC_LINK_SLOT);
	iwifi_assoc_put_le32(command->payload + 12U, phy_id);

	/* A removal names only the link and the channel context. */
	if (action == IWIFI_ASSOC_ACTION_REMOVE)
		return;

	/* Binds the link to the interface and the own address. */
	iwifi_assoc_put_le32(command->payload + 8U, INTEL_WIFI_ASSOC_INTERFACE_SLOT);
	kern_memcpy(command->payload + 16U, state->profile.station_address, 6U);

	/* An addition carries nothing more. */
	if (action == IWIFI_ASSOC_ACTION_ADD)
		return;

	/* Describes the changed fields, the rates and the slot time. */
	iwifi_assoc_put_le32(command->payload + 24U, modify_mask);
	iwifi_assoc_put_le32(command->payload + 28U, active);
	iwifi_assoc_put_le32(command->payload + 36U,
			     state->profile.cck_ack_rates);
	iwifi_assoc_put_le32(command->payload + 40U,
			     state->profile.ofdm_ack_rates);
	iwifi_assoc_put_le32(command->payload + 44U,
			     state->profile.short_preamble);
	iwifi_assoc_put_le32(command->payload + 48U, state->profile.short_slot);

	/*
	 * Describes QoS and the access categories: the agreed link's when the
	 * association agreed one, else the profile's.
	 */
	link = iwifi_assoc_agreed_link(state);
	if (link == NULL) {
		qos = 0U;
		if (state->profile.qos)
			qos = IWIFI_ASSOC_LINK_QOS_EDCA;
		iwifi_assoc_put_le32(command->payload + 56U, qos);
		iwifi_assoc_edca_encode(state->profile.edca,
					command->payload + 60U);
	} else {
		/* Uses the access point's EDCA on a QoS link. */
		qos = 0U;
		if (link->qos != 0U)
			qos |= IWIFI_ASSOC_LINK_QOS_EDCA;
		if (link->ht != 0U)
			qos |= IWIFI_ASSOC_LINK_QOS_HT;
		iwifi_assoc_put_le32(command->payload + 56U, qos);
		if (link->qos != 0U) {
			iwifi_assoc_edca_encode(link->edca,
						command->payload + 60U);
		} else {
			iwifi_assoc_edca_encode(state->profile.edca,
						command->payload + 60U);
		}

		/* Asks for HT protection when the access point does. */
		protection = 0U;
		if (link->protection != 0U)
			protection = IWIFI_ASSOC_LINK_PROTECTION_HT;
		iwifi_assoc_put_le32(command->payload + 52U, protection);
	}

	/*
	 * An HE association's modification sends the HE parameters: the BSS
	 * colour and whether it is disabled, and no TXOP duration RTS
	 * threshold.  The access point's own threshold is not carried, so the
	 * threshold is always off.  The MU EDCA, UORA and uplink MU data fields
	 * stay zero, and so does the trigger-based packet extension byte.
	 * Linux sends them only after the association too.
	 *
	 * Layouts 7 and 8 are the same 208-byte structure: the bytes at 32 to
	 * 35 (block_tx, modify_bandwidth), the NPCA parameters at 176 and the
	 * priority EDCA parameters at 184 stay 0.
	 *
	 * Values referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/fw/api/mac-cfg.h (struct
	 * iwl_link_config_cmd: htc_trig_based_pkt_ext at byte 100,
	 * frame_time_rts_th at 146, flags at 148, flags_mask at 152, bss_color
	 * at 165; enum iwl_link_ctx_modify_flags LINK_CONTEXT_MODIFY_HE_PARAMS;
	 * enum iwl_link_ctx_flags LINK_FLG_BSS_COLOR_DIS); include/linux/
	 * ieee80211-he.h (IEEE80211_HE_OPERATION_RTS_THRESHOLD_MASK, 1023 means
	 * the threshold is not used).
	 *
	 * Procedure referenced: Linux v7.2
	 * drivers/net/wireless/intel/iwlwifi/mvm/link.c (iwl_mvm_link_changed).
	 */
	if (link != NULL && link->he != 0U &&
	    (modify_mask & IWIFI_ASSOC_LINK_CHANGES_HE) != 0U) {
		command->payload[165U] = link->he_bss_color;
		iwifi_assoc_put_le16(command->payload + 146U,
				     IWIFI_ASSOC_HE_RTS_THRESHOLD_OFF);
		if (link->he_color_disabled != 0U) {
			iwifi_assoc_put_le32(command->payload + 148U,
					     IWIFI_ASSOC_HE_COLOR_DISABLED);

			/*
			 * Layouts 7 and 8 have no mask of changed flags (it
			 * was removed in layout 6); only layout 2 sends it.
			 */
			if (state->layouts.link ==
			    INTEL_WIFI_ASSOC_LINK_SETUP_VERSION) {
				iwifi_assoc_put_le32(
					command->payload + 152U,
					IWIFI_ASSOC_HE_COLOR_DISABLED);
			}
		}
	}

	/* Describes the beacon interval and the DTIM interval. */
	iwifi_assoc_put_le32(command->payload + 136U,
			     state->profile.beacon_interval_tu);
	if (state->update_valid)
		dtim_period = state->update.dtim_period;
	else
		dtim_period = state->profile.dtim_period;
	iwifi_assoc_put_le32(command->payload + 140U,
			     (uint32_t)state->profile.beacon_interval_tu *
				     (uint32_t)dtim_period);
}

/* Encodes the four access categories into the link command. */
static void
iwifi_assoc_edca_encode(
	const struct intel_wifi_assoc_edca *categories,
	uint8_t *output)
{
	const struct intel_wifi_assoc_edca *edca;
	uint8_t *entry;
	uint16_t cw_min;
	uint16_t cw_max;

	/*
	 * Where each access category goes in the link command.
	 *
	 * The caller lists the categories in the order of the WMM parameter
	 * element (best effort, background, video, voice); the firmware's
	 * array is background, best effort, video, voice, so ac_index swaps
	 * the first two.  fifo[] is the firmware transmit FIFO that serves
	 * each profile entry, written as a one-bit mask: best effort FIFO 2,
	 * background 1, video 3, voice 4.
	 *
	 * Values referenced: Linux v6.17
	 * drivers/net/wireless/intel/iwlwifi/fw/api/mac.h (the access category
	 * order of the firmware and the transmit FIFO numbers of struct
	 * iwl_ac_qos).
	 */
	static const uint8_t ac_index[INTEL_WIFI_ASSOC_EDCA_COUNT] = {1U, 0U,
								       2U, 3U};
	static const uint8_t fifo[INTEL_WIFI_ASSOC_EDCA_COUNT] = {2U, 1U, 3U,
								   4U};
	size_t index;

	/* Writes each category's window, AIFSN, FIFO and TXOP limit. */
	for (index = 0U; index < INTEL_WIFI_ASSOC_EDCA_COUNT; index++) {
		edca = &categories[index];
		entry = output + (size_t)ac_index[index] * 8U;
		cw_min = (uint16_t)((UINT32_C(1) << edca->ecw_min) - 1U);
		cw_max = (uint16_t)((UINT32_C(1) << edca->ecw_max) - 1U);
		iwifi_assoc_put_le16(entry, cw_min);
		iwifi_assoc_put_le16(entry + 2U, cw_max);
		entry[4U] = edca->aifsn;
		entry[5U] = (uint8_t)(UINT32_C(1) << fifo[index]);
		iwifi_assoc_put_le16(entry + 6U,
				     (uint16_t)(edca->txop_32us * 32U));
	}
}

/* Encodes the channel context command for action. */
static void
iwifi_assoc_phy_encode(
	const struct intel_wifi_assoc_state *state,
	uint32_t action,
	struct intel_wifi_assoc_command *command)
{
	const struct intel_wifi_assoc_link *link;

	/* Builds the channel context command. */
	command->header = INTEL_WIFI_ASSOC_HEADER_LEGACY;
	command->group = INTEL_WIFI_ASSOC_FAMILY_CLASSIC;
	command->opcode = INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_OPCODE;
	command->layout_version = state->layouts.phy;
	command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_EMPTY;
	command->payload_length = INTEL_WIFI_ASSOC_CHANNEL_CONTEXT_SIZE;
	iwifi_assoc_put_le32(command->payload + 4U, action);

	/*
	 * ULTRA_HB_CHANNELS selects the 32-byte PHY_CONTEXT v4 variant.  Its
	 * CHANNEL_CONFIG v2 stores channel as LE32, followed by
	 * band/width/control; lmac_id at offset 16 remains zero because this
	 * AX211 is not CDB.  Layout 6 has the same 32 bytes: the bytes at 20 to
	 * 23 (the former receive chain word) become the sub-band width and
	 * control position and the puncture mask, all 0, and the word at 24
	 * (DSP flags) stays 0.
	 *
	 * Values referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/fw/api/phy-ctxt.h (struct
	 * iwl_phy_context_cmd).
	 */
	iwifi_assoc_put_le32(command->payload + 8U, state->profile.channel);
	if (state->profile.channel <= 14U)
		command->payload[12U] = IWIFI_ASSOC_CHANNEL_IN_24GHZ;
	else
		command->payload[12U] = IWIFI_ASSOC_CHANNEL_IN_5GHZ;

	/*
	 * A widening carries the agreed link's width and the primary
	 * channel's position; the addition stays at 20 MHz, position 0.
	 */
	link = iwifi_assoc_agreed_link(state);
	if (action == IWIFI_ASSOC_ACTION_MODIFY && link != NULL) {
		command->payload[13U] = link->width_code;
		command->payload[14U] = link->position;
	}
}

/* Encodes the receive chain command. */
static void
iwifi_assoc_rlc_encode(
	const struct intel_wifi_assoc_state *state,
	struct intel_wifi_assoc_command *command)
{
	uint32_t chains;

	/* Builds the receive chain command. */
	command->header = INTEL_WIFI_ASSOC_HEADER_WIDE;
	command->group = INTEL_WIFI_ASSOC_FAMILY_TRAFFIC;
	command->opcode = INTEL_WIFI_ASSOC_RECEIVE_CHAINS_OPCODE;

	/*
	 * RLC_CONFIG is the API89 exception which selects v2 in the wide
	 * header.
	 */
	command->wire_version = INTEL_WIFI_ASSOC_RECEIVE_CHAINS_VERSION;
	command->layout_version = INTEL_WIFI_ASSOC_RECEIVE_CHAINS_VERSION;
	command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_EMPTY;
	command->payload_length = INTEL_WIFI_ASSOC_RECEIVE_CHAINS_SIZE;

	/* Writes the chain mask with bits 10 and 12. */
	chains = ((uint32_t)state->profile.rx_chain_mask << 1) |
		 (UINT32_C(1) << 10) | (UINT32_C(1) << 12);
	iwifi_assoc_put_le32(command->payload + 4U, chains);
}

/* Encodes the station command of the access point. */
static void
iwifi_assoc_station_config_encode(
	const struct intel_wifi_assoc_state *state,
	int associated,
	struct intel_wifi_assoc_command *command)
{
	const struct intel_wifi_assoc_link *link;

	/* Builds the station command. */
	command->header = INTEL_WIFI_ASSOC_HEADER_WIDE;
	command->group = INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP;
	command->opcode = INTEL_WIFI_ASSOC_PEER_SETUP_OPCODE;
	command->wire_version = 0U;
	command->layout_version = INTEL_WIFI_ASSOC_PEER_SETUP_VERSION;
	command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_EMPTY;
	command->payload_length = INTEL_WIFI_ASSOC_PEER_SETUP_SIZE;

	/*
	 * Layout 2 adds eight bytes (0) after the 96 of layout 1; layout 3
	 * adds eight bytes (0), the local NDI address (0) and two reserved
	 * bytes, and names the link by a mask at byte 4.
	 *
	 * Values referenced: Linux v7.3
	 * drivers/net/wireless/intel/iwlwifi/fw/api/mac-cfg.h (struct
	 * iwl_sta_cfg_cmd_v2 and struct iwl_sta_cfg_cmd).
	 */
	if (state->layouts.peer == IWIFI_ASSOC_PEER_SETUP_V2_VERSION) {
		command->layout_version = IWIFI_ASSOC_PEER_SETUP_V2_VERSION;
		command->payload_length = INTEL_WIFI_ASSOC_PEER_SETUP_V2_SIZE;
	} else if (state->layouts.peer == IWIFI_ASSOC_PEER_SETUP_V3_VERSION) {
		command->layout_version = IWIFI_ASSOC_PEER_SETUP_V3_VERSION;
		command->payload_length = INTEL_WIFI_ASSOC_PEER_SETUP_V3_SIZE;
	}
	iwifi_assoc_put_le32(command->payload, INTEL_WIFI_ASSOC_PEER_SLOT);
	if (state->layouts.peer == IWIFI_ASSOC_PEER_SETUP_V3_VERSION) {
		iwifi_assoc_put_le32(command->payload + 4U,
				     UINT32_C(1) << INTEL_WIFI_ASSOC_LINK_SLOT);
	} else {
		iwifi_assoc_put_le32(command->payload + 4U,
				     INTEL_WIFI_ASSOC_LINK_SLOT);
	}
	kern_memcpy(command->payload + 8U, state->profile.bssid, 6U);
	kern_memcpy(command->payload + 16U, state->profile.bssid, 6U);
	iwifi_assoc_put_le32(command->payload + 24U,
			     IWIFI_ASSOC_PEER_KIND_ACCESS_POINT);

	/* An associated station carries its association id. */
	if (associated) {
		iwifi_assoc_put_le32(command->payload + 28U,
				     state->update.association_id);
	}

	/*
	 * An associated station of an agreed link carries MIMO and the access
	 * point's A-MPDU limits.  MIMO protection stays off: the access point
	 * does not use dynamic SM power save toward us.
	 */
	link = iwifi_assoc_agreed_link(state);
	if (associated && link != NULL) {
		iwifi_assoc_put_le32(command->payload + 40U, link->mimo);
		iwifi_assoc_put_le32(command->payload + 44U, 0U);
		iwifi_assoc_put_le32(command->payload + 56U,
				     link->ampdu_spacing);
		iwifi_assoc_put_le32(command->payload + 60U,
				     link->ampdu_exponent);

		/* An HE peer takes the packet extension; the HT control stays off. */
		if (link->he != 0U)
			iwifi_assoc_he_packet_extension(command->payload + 72U);
	}
}

/*
 * Fills the 20 bytes of the station command's packet extension: for each of
 * the two stream counts and five widths, the lower constellation's extension
 * is none and the higher one's is BPSK, which is a 16 microsecond extension
 * for every constellation.
 *
 * Values referenced: Linux v7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/mac-cfg.h (struct
 * iwl_sta_cfg_cmd pkt_ext, struct iwl_he_pkt_ext_v2 pkt_ext_qam_th[2][5][2]
 * at byte 72) and fw/api/mac.h (IWL_HE_PKT_EXT_BPSK 0, IWL_HE_PKT_EXT_NONE
 * 7).
 *
 * Procedure referenced: Linux v7.2
 * drivers/net/wireless/intel/iwlwifi/mvm/mac80211.c
 * (iwl_mvm_set_pkt_ext_from_nominal_padding: a 16 microsecond nominal
 * padding gives none for the low and BPSK for the high threshold).
 */
static void
iwifi_assoc_he_packet_extension(
	uint8_t *field)
{
	size_t index;

	/* Writes the low and the high threshold of every stream count and width. */
	for (index = 0U; index < IWIFI_ASSOC_HE_EXTENSION_PAIRS; index++) {
		field[index * 2U] = IWIFI_ASSOC_HE_EXTENSION_NONE;
		field[index * 2U + 1U] = IWIFI_ASSOC_HE_EXTENSION_BPSK;
	}
}

/*
 * Encodes the queue command of TID tid for operation: the management
 * queue (TID 15) at the profile's addresses or the data queue (TID 0) at
 * the agreed link's.
 */
static void
iwifi_assoc_queue_encode(
	const struct intel_wifi_assoc_state *state,
	uint32_t operation,
	uint8_t tid,
	struct intel_wifi_assoc_command *command)
{
	uint64_t byte_count_address;
	uint64_t descriptor_address;

	/* Builds the queue command; only an addition's answer is checked. */
	command->header = INTEL_WIFI_ASSOC_HEADER_WIDE;
	command->group = INTEL_WIFI_ASSOC_FAMILY_TRAFFIC;
	command->opcode = INTEL_WIFI_ASSOC_QUEUE_SETUP_OPCODE;
	command->layout_version = INTEL_WIFI_ASSOC_QUEUE_SETUP_VERSION;
	command->response_version = INTEL_WIFI_ASSOC_QUEUE_RESPONSE_VERSION;
	if (operation == IWIFI_ASSOC_QUEUE_OPERATION_ADD)
		command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_QUEUE;
	else
		command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_IGNORED;
	command->payload_length = INTEL_WIFI_ASSOC_QUEUE_SETUP_SIZE;
	iwifi_assoc_put_le32(command->payload, operation);
	iwifi_assoc_put_le32(command->payload + 4U, 1U);

	/* Takes the addresses of the queue of the TID. */
	if (tid == IWIFI_ASSOC_MANAGEMENT_TID) {
		byte_count_address = state->profile.queue_byte_count_address;
		descriptor_address = state->profile.queue_descriptor_address;
	} else {
		byte_count_address =
			state->update.link.data_queue_byte_count_address;
		descriptor_address =
			state->update.link.data_queue_descriptor_address;
	}

	/* An addition describes the queue; a removal names its TID. */
	if (operation == IWIFI_ASSOC_QUEUE_OPERATION_ADD) {
		command->payload[8U] = tid;
		iwifi_assoc_put_le32(command->payload + 16U,
				     IWIFI_ASSOC_QUEUE_CB_SIZE);
		iwifi_assoc_put_le64(command->payload + 20U, byte_count_address);
		iwifi_assoc_put_le64(command->payload + 28U, descriptor_address);
	} else {
		iwifi_assoc_put_le32(command->payload + 8U, tid);
	}
}

/* Stores a 64-bit value little-endian. */
static void
iwifi_assoc_put_le64(
	uint8_t *bytes,
	uint64_t value)
{
	iwifi_assoc_put_le32(bytes, (uint32_t)value);
	iwifi_assoc_put_le32(bytes + 4U, (uint32_t)(value >> 32));
}

/* Encodes the time reservation command for action. */
static void
iwifi_assoc_session_encode(
	const struct intel_wifi_assoc_state *state,
	uint32_t action,
	struct intel_wifi_assoc_command *command)
{
	/* Builds the time reservation command. */
	command->header = INTEL_WIFI_ASSOC_HEADER_WIDE;
	command->group = INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP;
	command->opcode = INTEL_WIFI_ASSOC_TIME_RESERVATION_OPCODE;
	command->layout_version = INTEL_WIFI_ASSOC_TIME_RESERVATION_VERSION;
	command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_EMPTY;
	command->payload_length = INTEL_WIFI_ASSOC_TIME_RESERVATION_SIZE;
	iwifi_assoc_put_le32(command->payload, INTEL_WIFI_ASSOC_INTERFACE_SLOT);
	iwifi_assoc_put_le32(command->payload + 4U, action);
	iwifi_assoc_put_le32(command->payload + 8U,
			     IWIFI_ASSOC_RESERVATION_FOR_JOIN);

	/* An addition reserves nine beacon intervals. */
	if (action == IWIFI_ASSOC_ACTION_ADD) {
		iwifi_assoc_put_le32(
			command->payload + 12U,
			(uint32_t)state->profile.beacon_interval_tu * 9U);
	}
}

/* Encodes the removal of the access point's station. */
static void
iwifi_assoc_station_remove_encode(
	struct intel_wifi_assoc_command *command)
{
	command->header = INTEL_WIFI_ASSOC_HEADER_WIDE;
	command->group = INTEL_WIFI_ASSOC_FAMILY_LINK_SETUP;
	command->opcode = INTEL_WIFI_ASSOC_PEER_REMOVE_OPCODE;
	command->wire_version = 0U;
	command->layout_version = INTEL_WIFI_ASSOC_PEER_REMOVE_VERSION;
	command->response_kind = INTEL_WIFI_ASSOC_RESPONSE_EMPTY;
	command->payload_length = INTEL_WIFI_ASSOC_PEER_REMOVE_SIZE;
	iwifi_assoc_put_le32(command->payload, INTEL_WIFI_ASSOC_PEER_SLOT);
}

/*
 * Reports whether command is exactly the one the state encodes: 1 when it
 * is, 0 when not.
 */
static int
iwifi_assoc_command_matches(
	const struct intel_wifi_assoc_state *state,
	const struct intel_wifi_assoc_command *command)
{
	struct intel_wifi_assoc_command expected;
	int result;

	/* Refuses missing arguments. */
	if (state == NULL || command == NULL)
		return 0;

	/* Encodes the expected command. */
	result = iwifi_assoc_command_encode(state, &expected);
	if (result != INTEL_WIFI_ASSOC_OK)
		return 0;

	/* Compares the step, the kinds and the command's identity. */
	if (command->step != expected.step ||
	    command->header != expected.header ||
	    command->response_kind != expected.response_kind ||
	    command->group != expected.group ||
	    command->opcode != expected.opcode) {
		return 0;
	}

	/* Compares the versions. */
	if (command->wire_version != expected.wire_version ||
	    command->layout_version != expected.layout_version ||
	    command->response_version != expected.response_version) {
		return 0;
	}

	/* Compares the sequence, the generations and the deadline. */
	if (command->sequence != expected.sequence ||
	    command->common_generation != expected.common_generation ||
	    command->hardware_epoch != expected.hardware_epoch ||
	    command->deadline != expected.deadline) {
		return 0;
	}

	/* Compares the payload's length. */
	if (command->payload_length != expected.payload_length)
		return 0;

	/* Compares the payload. */
	result = kern_memcmp(command->payload, expected.payload,
			     expected.payload_length);
	if (result != 0)
		return 0;

	/* The command matches. */
	return 1;
}

/* Starts removing the firmware objects of the session, newest first. */
static int
iwifi_assoc_rollback_begin(
	struct intel_wifi_assoc_state *state,
	int failure,
	uint64_t now_us)
{
	enum intel_wifi_assoc_step step;
	int result;

	/* The rollback already runs. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_ROLLBACK)
		return INTEL_WIFI_ASSOC_PENDING;
	state->failure = failure;

	/* Nothing to remove: the session is rolled back. */
	step = iwifi_assoc_rollback_select(state);
	if (step == INTEL_WIFI_ASSOC_STEP_NONE) {
		state->phase = INTEL_WIFI_ASSOC_PHASE_IDLE;
		state->step = INTEL_WIFI_ASSOC_STEP_NONE;
		state->active_sequence = 0U;
		state->deadline = 0U;
		return INTEL_WIFI_ASSOC_ROLLED_BACK;
	}

	/* Selects the first removal; a failure fails the rollback. */
	state->phase = INTEL_WIFI_ASSOC_PHASE_ROLLBACK;
	result = iwifi_assoc_set_step(state, step, now_us);
	if (result != INTEL_WIFI_ASSOC_OK) {
		state->phase = INTEL_WIFI_ASSOC_PHASE_FAILED;
		state->failure = INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
		return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
	}

	/* Succeeded: the first removal is pending. */
	return INTEL_WIFI_ASSOC_PENDING;
}

/*
 * Selects the removal of the newest firmware object in resources, or none.
 */
static enum intel_wifi_assoc_step
iwifi_assoc_rollback_step(
	uint32_t resources)
{
	/* An associated interface is first told it is not associated. */
	if ((resources & IWIFI_ASSOC_RESOURCE_MAC_ASSOCIATED) != 0U)
		return INTEL_WIFI_ASSOC_STEP_MAC_DISASSOCIATE;

	/* Then the time reservation is removed. */
	if ((resources & IWIFI_ASSOC_RESOURCE_SESSION) != 0U)
		return INTEL_WIFI_ASSOC_STEP_SESSION_REMOVE;

	/* Then the data queue, the newest object. */
	if ((resources & IWIFI_ASSOC_RESOURCE_DATA_QUEUE) != 0U)
		return INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_REMOVE;

	/* Then the queue. */
	if ((resources & IWIFI_ASSOC_RESOURCE_QUEUE) != 0U)
		return INTEL_WIFI_ASSOC_STEP_QUEUE_REMOVE;

	/* Then the station. */
	if ((resources & IWIFI_ASSOC_RESOURCE_STATION) != 0U)
		return INTEL_WIFI_ASSOC_STEP_STATION_REMOVE;

	/* Then the link's activity. */
	if ((resources & IWIFI_ASSOC_RESOURCE_LINK_ACTIVE) != 0U)
		return INTEL_WIFI_ASSOC_STEP_LINK_DEACTIVATE;

	/* Then the link. */
	if ((resources & IWIFI_ASSOC_RESOURCE_LINK) != 0U)
		return INTEL_WIFI_ASSOC_STEP_LINK_REMOVE;

	/* Then the interface. */
	if ((resources & IWIFI_ASSOC_RESOURCE_MAC) != 0U)
		return INTEL_WIFI_ASSOC_STEP_MAC_REMOVE;

	/* Then the channel context. */
	if ((resources & IWIFI_ASSOC_RESOURCE_PHY) != 0U)
		return INTEL_WIFI_ASSOC_STEP_PHY_REMOVE;

	/* Nothing is left. */
	return INTEL_WIFI_ASSOC_STEP_NONE;
}

/* Checks an answer against the kind of answer its command expects. */
static int
iwifi_assoc_response_validate(
	const struct intel_wifi_assoc_command *command,
	const struct intel_wifi_assoc_reply *reply)
{
	struct intel_wifi_assoc_legacy_time_answer time_answer;
	uint32_t status;
	uint16_t queue;
	uint16_t reserved;
	int result;

	/* Refuses missing arguments, a long answer and another version. */
	if (command == NULL ||
	    reply == NULL ||
	    reply->payload_length > INTEL_WIFI_ASSOC_RESPONSE_MAX ||
	    reply->response_version != command->response_version) {
		return INTEL_WIFI_ASSOC_FIRMWARE;
	}

	/* Checks the answer by the kind the command expects. */
	switch (command->response_kind) {
	case INTEL_WIFI_ASSOC_RESPONSE_EMPTY:
		/* Refuses an answer with a payload. */
		if (reply->payload_length != 0U)
			return INTEL_WIFI_ASSOC_FIRMWARE;

		/* Succeeded: the answer is empty. */
		return INTEL_WIFI_ASSOC_OK;
	case INTEL_WIFI_ASSOC_RESPONSE_STATUS_ZERO:
		/* Refuses an answer that is not one status word. */
		if (reply->payload_length != 4U)
			return INTEL_WIFI_ASSOC_FIRMWARE;

		/* Refuses a nonzero status. */
		status = iwifi_assoc_get_le32(reply->payload);
		if (status != 0U)
			return INTEL_WIFI_ASSOC_FIRMWARE;

		/* Succeeded: the status is zero. */
		return INTEL_WIFI_ASSOC_OK;
	case INTEL_WIFI_ASSOC_RESPONSE_QUEUE:
		/* Refuses an answer of another size. */
		if (reply->payload_length !=
		    INTEL_WIFI_ASSOC_QUEUE_RESPONSE_SIZE) {
			return INTEL_WIFI_ASSOC_FIRMWARE;
		}

		/* Refuses a queue number out of range. */
		queue = iwifi_assoc_get_le16(reply->payload);
		if (queue < IWIFI_ASSOC_QUEUE_MIN ||
		    queue > IWIFI_ASSOC_QUEUE_MAX) {
			return INTEL_WIFI_ASSOC_FIRMWARE;
		}

		/* Refuses a nonzero reserved field. */
		reserved = iwifi_assoc_get_le16(reply->payload + 6U);
		if (reserved != 0U)
			return INTEL_WIFI_ASSOC_FIRMWARE;

		/*
		 * The response flags are not a completion status and are
		 * ignored here.
		 *
		 * Procedure referenced: Linux v6.17
		 * drivers/net/wireless/intel/iwlwifi/pcie/gen1_2/tx-gen2.c
		 * (iwl_pcie_txq_alloc_response) and OpenBSD 0f464d413c50
		 * sys/dev/pci/if_iwx.c (iwx_enable_txq).
		 */
		return INTEL_WIFI_ASSOC_OK;
	case INTEL_WIFI_ASSOC_RESPONSE_IGNORED:
		/* Succeeded: the answer is not checked. */
		return INTEL_WIFI_ASSOC_OK;
	case INTEL_WIFI_ASSOC_RESPONSE_STATION:
		/* Refuses an answer that is not one status word. */
		result = drv_intel_wifi_assoc_legacy_status_decode(reply->payload, reply->payload_length, &status);
		if (result != INTEL_WIFI_ASSOC_OK)
			return INTEL_WIFI_ASSOC_FIRMWARE;

		/* Refuses a station the firmware did not take. */
		if ((status & INTEL_WIFI_ASSOC_LEGACY_STA_STATUS_MASK) != INTEL_WIFI_ASSOC_LEGACY_STA_SUCCESS)
			return INTEL_WIFI_ASSOC_FIRMWARE;

		/* Succeeded: the station is taken. */
		return INTEL_WIFI_ASSOC_OK;
	case INTEL_WIFI_ASSOC_RESPONSE_TIME_EVENT:
		/* Refuses an answer of another length. */
		result = drv_intel_wifi_assoc_legacy_time_answer_decode(reply->payload, reply->payload_length, &time_answer);
		if (result != INTEL_WIFI_ASSOC_OK)
			return INTEL_WIFI_ASSOC_FIRMWARE;

		/*
		 * Refuses the answer to another event type; the status is
		 * not read.
		 *
		 * Procedure referenced: Linux 7.2
		 * drivers/net/wireless/intel/iwlwifi/mvm/time-event.c
		 * (iwl_mvm_time_event_response).
		 */
		if (time_answer.event_type != INTEL_WIFI_ASSOC_LEGACY_EVENT_ASSOC)
			return INTEL_WIFI_ASSOC_FIRMWARE;

		/* Succeeded: the answer names the event. */
		return INTEL_WIFI_ASSOC_OK;
	default:
		/* Refuses an unknown kind. */
		return INTEL_WIFI_ASSOC_FIRMWARE;
	}
}

/* Reads a little-endian 16-bit value. */
static uint16_t
iwifi_assoc_get_le16(
	const uint8_t *bytes)
{
	/* Assembles the value from its two bytes, least significant first. */
	return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

/*
 * Records the object a command without a clear answer may have created, so
 * that the rollback removes it.
 */
static void
iwifi_assoc_mark_uncertain(
	struct intel_wifi_assoc_state *state,
	enum intel_wifi_assoc_step step)
{
	/* The older images' steps mark their own objects. */
	if (iwifi_assoc_step_is_legacy(step)) {
		drv_intel_wifi_assoc_legacy_step_mark(state, step, 0);
		return;
	}

	/* Marks the object the step creates. */
	switch (step) {
	case INTEL_WIFI_ASSOC_STEP_MAC_ADD:
		state->resources |= IWIFI_ASSOC_RESOURCE_MAC;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ADD:
		state->resources |= IWIFI_ASSOC_RESOURCE_LINK;
		break;
	case INTEL_WIFI_ASSOC_STEP_PHY_ADD:
		state->resources |= IWIFI_ASSOC_RESOURCE_PHY;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ACTIVATE:
		state->resources |= IWIFI_ASSOC_RESOURCE_LINK_ACTIVE;
		break;
	case INTEL_WIFI_ASSOC_STEP_STATION_ADD:
		state->resources |= IWIFI_ASSOC_RESOURCE_STATION;
		break;
	case INTEL_WIFI_ASSOC_STEP_QUEUE_ENABLE:
		state->resources |= IWIFI_ASSOC_RESOURCE_QUEUE;
		break;
	case INTEL_WIFI_ASSOC_STEP_SESSION_PROTECT:
		/* A reservation that already ended needs no removal. */
		if (state->session_ended == 0U)
			state->resources |= IWIFI_ASSOC_RESOURCE_SESSION;
		break;
	case INTEL_WIFI_ASSOC_STEP_MAC_ASSOCIATE:
		/* The firmware may have taken the interface as associated. */
		state->resources |= IWIFI_ASSOC_RESOURCE_MAC_ASSOCIATED;
		break;
	case INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_ENABLE:
		state->resources |= IWIFI_ASSOC_RESOURCE_DATA_QUEUE;
		break;
	default:
		break;
	}
}

/* Records the object an accepted command created or removed. */
static void
iwifi_assoc_mark_success(
	struct intel_wifi_assoc_state *state,
	enum intel_wifi_assoc_step step)
{
	/* The older images' steps mark their own objects. */
	if (iwifi_assoc_step_is_legacy(step)) {
		drv_intel_wifi_assoc_legacy_step_mark(state, step, 1);
		return;
	}

	/* Marks or clears the object of the step. */
	switch (step) {
	case INTEL_WIFI_ASSOC_STEP_MAC_ADD:
		state->resources |= IWIFI_ASSOC_RESOURCE_MAC;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ADD:
		state->resources |= IWIFI_ASSOC_RESOURCE_LINK;
		break;
	case INTEL_WIFI_ASSOC_STEP_PHY_ADD:
		state->resources |= IWIFI_ASSOC_RESOURCE_PHY;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ACTIVATE:
		state->resources |= IWIFI_ASSOC_RESOURCE_LINK_ACTIVE;
		break;
	case INTEL_WIFI_ASSOC_STEP_STATION_ADD:
		state->resources |= IWIFI_ASSOC_RESOURCE_STATION;
		break;
	case INTEL_WIFI_ASSOC_STEP_QUEUE_ENABLE:
		state->resources |= IWIFI_ASSOC_RESOURCE_QUEUE;
		break;
	case INTEL_WIFI_ASSOC_STEP_SESSION_PROTECT:
		/* A reservation that already ended needs no removal. */
		if (state->session_ended == 0U)
			state->resources |= IWIFI_ASSOC_RESOURCE_SESSION;
		break;
	case INTEL_WIFI_ASSOC_STEP_MAC_ASSOCIATE:
		state->resources |= IWIFI_ASSOC_RESOURCE_MAC_ASSOCIATED;
		break;
	case INTEL_WIFI_ASSOC_STEP_MAC_DISASSOCIATE:
		state->resources &= ~IWIFI_ASSOC_RESOURCE_MAC_ASSOCIATED;
		break;
	case INTEL_WIFI_ASSOC_STEP_SESSION_REMOVE:
		state->resources &= ~IWIFI_ASSOC_RESOURCE_SESSION;
		state->session_ended = 1U;
		break;
	case INTEL_WIFI_ASSOC_STEP_QUEUE_REMOVE:
		state->resources &= ~IWIFI_ASSOC_RESOURCE_QUEUE;
		break;
	case INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_ENABLE:
		state->resources |= IWIFI_ASSOC_RESOURCE_DATA_QUEUE;
		break;
	case INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_REMOVE:
		state->resources &= ~IWIFI_ASSOC_RESOURCE_DATA_QUEUE;
		break;
	case INTEL_WIFI_ASSOC_STEP_STATION_REMOVE:
		state->resources &= ~IWIFI_ASSOC_RESOURCE_STATION;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_DEACTIVATE:
		state->resources &= ~IWIFI_ASSOC_RESOURCE_LINK_ACTIVE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_REMOVE:
		state->resources &= ~(IWIFI_ASSOC_RESOURCE_LINK |
				      IWIFI_ASSOC_RESOURCE_LINK_ACTIVE);
		break;
	case INTEL_WIFI_ASSOC_STEP_MAC_REMOVE:
		state->resources &= ~IWIFI_ASSOC_RESOURCE_MAC;
		break;
	case INTEL_WIFI_ASSOC_STEP_PHY_REMOVE:
		state->resources &= ~IWIFI_ASSOC_RESOURCE_PHY;
		break;
	case INTEL_WIFI_ASSOC_STEP_NONE:
	case INTEL_WIFI_ASSOC_STEP_RECEIVE_CHAINS:
	case INTEL_WIFI_ASSOC_STEP_LINK_ASSIGN:
	case INTEL_WIFI_ASSOC_STEP_STATION_UPDATE:
	case INTEL_WIFI_ASSOC_STEP_LINK_ASSOCIATE:
	case INTEL_WIFI_ASSOC_STEP_PHY_WIDEN:
	default:
		break;
	}
}

/*
 * Selects the command after the accepted one, or ends a stage or the
 * rollback.
 */
static int
iwifi_assoc_advance(
	struct intel_wifi_assoc_state *state,
	uint64_t now_us)
{
	const struct intel_wifi_assoc_link *link;
	enum intel_wifi_assoc_step next;
	int result;

	/* An older images' step has its own order. */
	if (iwifi_assoc_step_is_legacy(state->step)) {
		result = iwifi_assoc_legacy_advance(state, now_us);
		return result;
	}

	/* Finds the next step of the stage or of the rollback. */
	switch (state->step) {
	case INTEL_WIFI_ASSOC_STEP_MAC_ADD:
		next = INTEL_WIFI_ASSOC_STEP_LINK_ADD;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ADD:
		next = INTEL_WIFI_ASSOC_STEP_PHY_ADD;
		break;
	case INTEL_WIFI_ASSOC_STEP_PHY_ADD:
		/* The firmware that offloads the receive chains is not told. */
		if (state->layouts.receive_chains ==
		    INTEL_WIFI_FWAPI_LAYOUT_NOT_SENT) {
			next = INTEL_WIFI_ASSOC_STEP_LINK_ASSIGN;
		} else {
			next = INTEL_WIFI_ASSOC_STEP_RECEIVE_CHAINS;
		}
		break;
	case INTEL_WIFI_ASSOC_STEP_RECEIVE_CHAINS:
		next = INTEL_WIFI_ASSOC_STEP_LINK_ASSIGN;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ASSIGN:
		next = INTEL_WIFI_ASSOC_STEP_LINK_ACTIVATE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ACTIVATE:
		next = INTEL_WIFI_ASSOC_STEP_STATION_ADD;
		break;
	case INTEL_WIFI_ASSOC_STEP_STATION_ADD:
		next = INTEL_WIFI_ASSOC_STEP_QUEUE_ENABLE;
		break;
	case INTEL_WIFI_ASSOC_STEP_QUEUE_ENABLE:
		next = INTEL_WIFI_ASSOC_STEP_SESSION_PROTECT;
		break;
	case INTEL_WIFI_ASSOC_STEP_SESSION_PROTECT:
		/* Succeeded: the authentication stage is done. */
		state->phase = INTEL_WIFI_ASSOC_PHASE_AUTH_READY;
		state->step = INTEL_WIFI_ASSOC_STEP_NONE;
		state->active_sequence = 0U;
		state->deadline = 0U;
		return INTEL_WIFI_ASSOC_AUTH_READY;
	case INTEL_WIFI_ASSOC_STEP_MAC_ASSOCIATE:
		next = INTEL_WIFI_ASSOC_STEP_LINK_ASSOCIATE;
		break;
	case INTEL_WIFI_ASSOC_STEP_LINK_ASSOCIATE:
		next = INTEL_WIFI_ASSOC_STEP_STATION_UPDATE;
		break;
	case INTEL_WIFI_ASSOC_STEP_PHY_WIDEN:
		next = INTEL_WIFI_ASSOC_STEP_MAC_ASSOCIATE;
		break;
	case INTEL_WIFI_ASSOC_STEP_STATION_UPDATE:
		/* A QoS link adds its data queue last. */
		link = iwifi_assoc_agreed_link(state);
		if (link != NULL && link->data_queue != 0U) {
			next = INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_ENABLE;
			break;
		}

		/* Succeeded: the association is done. */
		state->phase = INTEL_WIFI_ASSOC_PHASE_ASSOCIATED;
		state->step = INTEL_WIFI_ASSOC_STEP_NONE;
		state->active_sequence = 0U;
		state->deadline = 0U;
		return INTEL_WIFI_ASSOC_COMPLETE;
	case INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_ENABLE:
		/* Succeeded: the association is done. */
		state->phase = INTEL_WIFI_ASSOC_PHASE_ASSOCIATED;
		state->step = INTEL_WIFI_ASSOC_STEP_NONE;
		state->active_sequence = 0U;
		state->deadline = 0U;
		return INTEL_WIFI_ASSOC_COMPLETE;
	case INTEL_WIFI_ASSOC_STEP_MAC_DISASSOCIATE:
	case INTEL_WIFI_ASSOC_STEP_SESSION_REMOVE:
	case INTEL_WIFI_ASSOC_STEP_QUEUE_REMOVE:
	case INTEL_WIFI_ASSOC_STEP_DATA_QUEUE_REMOVE:
	case INTEL_WIFI_ASSOC_STEP_STATION_REMOVE:
	case INTEL_WIFI_ASSOC_STEP_LINK_DEACTIVATE:
	case INTEL_WIFI_ASSOC_STEP_LINK_REMOVE:
	case INTEL_WIFI_ASSOC_STEP_MAC_REMOVE:
	case INTEL_WIFI_ASSOC_STEP_PHY_REMOVE:
		/* The rollback ends when nothing is left to remove. */
		next = iwifi_assoc_rollback_select(state);
		if (next == INTEL_WIFI_ASSOC_STEP_NONE) {
			state->phase = INTEL_WIFI_ASSOC_PHASE_IDLE;
			state->step = INTEL_WIFI_ASSOC_STEP_NONE;
			state->active_sequence = 0U;
			state->deadline = 0U;
			state->update_valid = 0U;
			return INTEL_WIFI_ASSOC_ROLLED_BACK;
		}

		break;
	case INTEL_WIFI_ASSOC_STEP_NONE:
	default:
		/* Refuses a state without a command. */
		return INTEL_WIFI_ASSOC_OUT_OF_ORDER;
	}

	/* Selects the next command. */
	result = iwifi_assoc_select_next(state, next, now_us);
	return result;
}

/*
 * Makes next the current command, or ends the session when that fails, and
 * reports PENDING or the failure.
 */
static int
iwifi_assoc_select_next(
	struct intel_wifi_assoc_state *state,
	enum intel_wifi_assoc_step next,
	uint64_t now_us)
{
	int result;

	/* Selects the next command. */
	result = iwifi_assoc_set_step(state, next, now_us);
	if (result != INTEL_WIFI_ASSOC_OK) {
		/* A failure during the rollback fails the rollback. */
		if (state->phase == INTEL_WIFI_ASSOC_PHASE_ROLLBACK) {
			state->phase = INTEL_WIFI_ASSOC_PHASE_FAILED;
			state->failure = INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
			return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
		}

		/* Starts the rollback and reports the failure. */
		(void)iwifi_assoc_rollback_begin(state, result, now_us);
		return result;
	}

	/* Succeeded: the next command is pending. */
	return INTEL_WIFI_ASSOC_PENDING;
}

/*
 * Selects the command after an accepted older images' step, or ends its
 * stage or the rollback.
 */
static int
iwifi_assoc_legacy_advance(
	struct intel_wifi_assoc_state *state,
	uint64_t now_us)
{
	enum intel_wifi_assoc_step next;
	int result;

	/* The rollback goes on with the newest object left, or ends. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_ROLLBACK) {
		/* Nothing left: the session is idle again. */
		next = iwifi_assoc_rollback_select(state);
		if (next == INTEL_WIFI_ASSOC_STEP_NONE) {
			state->update_valid = 0U;
			result = iwifi_assoc_stage_end(state, INTEL_WIFI_ASSOC_PHASE_IDLE, INTEL_WIFI_ASSOC_ROLLED_BACK);
			return result;
		}

		/* Selects the next removal. */
		result = iwifi_assoc_select_next(state, next, now_us);
		return result;
	}

	/* The authentication stage ends with its last step. */
	next = drv_intel_wifi_assoc_legacy_step_next(state);
	if (next == INTEL_WIFI_ASSOC_STEP_NONE &&
	    state->phase == INTEL_WIFI_ASSOC_PHASE_AUTH) {
		result = iwifi_assoc_stage_end(state, INTEL_WIFI_ASSOC_PHASE_AUTH_READY, INTEL_WIFI_ASSOC_AUTH_READY);
		return result;
	}

	/* The association stage ends with its last step. */
	if (next == INTEL_WIFI_ASSOC_STEP_NONE) {
		result = iwifi_assoc_stage_end(state, INTEL_WIFI_ASSOC_PHASE_ASSOCIATED, INTEL_WIFI_ASSOC_COMPLETE);
		return result;
	}

	/* Selects the next command of the stage. */
	result = iwifi_assoc_select_next(state, next, now_us);
	return result;
}

/*
 * Reports whether step is one of the older images' steps: 1 when it is, 0
 * when not.
 */
static int
iwifi_assoc_step_is_legacy(
	enum intel_wifi_assoc_step step)
{
	/* The older images' steps follow the newer images' ones. */
	if (step >= INTEL_WIFI_ASSOC_STEP_LEGACY_FIRST &&
	    step <= INTEL_WIFI_ASSOC_STEP_LEGACY_LAST) {
		return 1;
	}

	/* Their widening of the channel context lies beyond that range. */
	if (step == INTEL_WIFI_ASSOC_STEP_LEGACY_PHY_WIDEN)
		return 1;

	/* So does their data queue's setup for aggregation. */
	if (step == INTEL_WIFI_ASSOC_STEP_LEGACY_DATA_QUEUE_AGGREGATE)
		return 1;

	/* So do the steps of their rollback that empty the queues. */
	if (step == INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_DRAIN ||
	    step == INTEL_WIFI_ASSOC_STEP_LEGACY_TX_FLUSH ||
	    step == INTEL_WIFI_ASSOC_STEP_LEGACY_STATION_UNDRAIN)
		return 1;

	/* Any other step belongs to the newer images. */
	return 0;
}

/*
 * Selects the first removal of a rollback: the newest object of the
 * session's command set, or none.
 */
static enum intel_wifi_assoc_step
iwifi_assoc_rollback_select(
	const struct intel_wifi_assoc_state *state)
{
	enum intel_wifi_assoc_step step;

	/* The older images' objects come off in their own order. */
	if (state->station_api == INTEL_WIFI_STATION_API_LEGACY) {
		step = drv_intel_wifi_assoc_legacy_rollback_step(state);
		return step;
	}

	/* The newer images' objects. */
	step = iwifi_assoc_rollback_step(state->resources);
	return step;
}

/*
 * Ends a stage or the rollback in phase with no command pending, and
 * reports result.
 */
static int
iwifi_assoc_stage_end(
	struct intel_wifi_assoc_state *state,
	enum intel_wifi_assoc_phase phase,
	int result)
{
	/* No command is pending. */
	state->phase = phase;
	state->step = INTEL_WIFI_ASSOC_STEP_NONE;
	state->active_sequence = 0U;
	state->deadline = 0U;
	return result;
}

/*
 * Starts or stops the transport's queue that the current step of an older
 * images' session enables or disables, once, before its command is encoded.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/
 * sta.c (iwl_mvm_enable_txq: the transport's queue is enabled first and its
 * start is the first sequence number the firmware is told;
 * iwl_mvm_disable_txq: the transport's queue is disabled before the
 * firmware's).
 */
static int
iwifi_assoc_queue_prepare(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_assoc_ops *ops,
	void *argument,
	uint64_t now_us)
{
	uint16_t ssn;
	uint8_t queue;
	uint8_t index;
	uint8_t bit;
	uint8_t enable;
	int is_queue;
	int result;

	/* Only a pending queue step of a running session needs the transport. */
	if (!state->initialized ||
	    (state->phase != INTEL_WIFI_ASSOC_PHASE_AUTH &&
	     state->phase != INTEL_WIFI_ASSOC_PHASE_ROLLBACK) ||
	    state->active_sequence == 0U ||
	    now_us >= state->deadline) {
		return INTEL_WIFI_ASSOC_OK;
	}

	/* Any other step needs nothing. */
	is_queue = drv_intel_wifi_assoc_legacy_step_queue(state->step, &queue, &index, &enable);
	if (!is_queue)
		return INTEL_WIFI_ASSOC_OK;
	bit = (uint8_t)(1U << index);

	/* An enable starts the queue once and keeps its first sequence. */
	if (enable) {
		/* Already started. */
		if ((state->legacy.queue_started & bit) != 0U)
			return INTEL_WIFI_ASSOC_OK;

		/* A failed start leaves the queue stopped; the session ends. */
		ssn = 0U;
		result = ops->queue_start(argument, queue, &ssn);
		if (result != INTEL_WIFI_ASSOC_OK) {
			(void)iwifi_assoc_rollback_begin(state, INTEL_WIFI_ASSOC_IO, now_us);
			return INTEL_WIFI_ASSOC_IO;
		}

		/* Succeeded: the queue runs from ssn. */
		state->legacy.queue_ssn[index] = ssn;
		state->legacy.queue_started |= bit;
		return INTEL_WIFI_ASSOC_OK;
	}

	/* Already stopped. */
	if ((state->legacy.queue_stopped & bit) != 0U)
		return INTEL_WIFI_ASSOC_OK;

	/* A failed stop fails the rollback. */
	result = ops->queue_stop(argument, queue);
	if (result != INTEL_WIFI_ASSOC_OK) {
		state->phase = INTEL_WIFI_ASSOC_PHASE_FAILED;
		state->failure = INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
		return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
	}

	/* Succeeded: the queue holds nothing more. */
	state->legacy.queue_stopped |= bit;
	return INTEL_WIFI_ASSOC_OK;
}

/*
 * Accepts the older images' time event notice for a session of theirs.
 */
static int
iwifi_assoc_legacy_notice(
	struct intel_wifi_assoc_state *state,
	const struct intel_wifi_protocol_message *message)
{
	int result;

	/* Refuses any other notification. */
	if (message->group != INTEL_WIFI_ASSOC_FAMILY_CLASSIC ||
	    message->opcode != INTEL_WIFI_ASSOC_LEGACY_TIME_NOTICE_OPCODE) {
		return INTEL_WIFI_ASSOC_UNSUPPORTED;
	}

	/* Refuses a message the firmware marked as failed. */
	if ((message->flags & INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK) != 0U)
		return INTEL_WIFI_ASSOC_FIRMWARE;

	/* Refuses a command answer. */
	if ((message->queue & 0x80U) == 0U)
		return INTEL_WIFI_ASSOC_OUT_OF_ORDER;

	/* Refuses a notice without a payload. */
	if (message->payload == NULL)
		return INTEL_WIFI_ASSOC_INVALID;

	/* Hands the notice to the older images' session. */
	result = drv_intel_wifi_assoc_legacy_notice_accept(state, message->payload, message->payload_length);
	return result;
}

/*
 * Starts the rollback after a failed exchange and reports the failure it
 * records.
 */
static int
iwifi_assoc_exchange_failure(
	struct intel_wifi_assoc_state *state,
	int result,
	uint64_t now_us)
{
	int failure;

	/* Keeps a known failure; any other becomes an I/O failure. */
	switch (result) {
	case INTEL_WIFI_ASSOC_TIMEOUT:
	case INTEL_WIFI_ASSOC_STALE:
	case INTEL_WIFI_ASSOC_DUPLICATE:
	case INTEL_WIFI_ASSOC_OUT_OF_ORDER:
	case INTEL_WIFI_ASSOC_FIRMWARE:
	case INTEL_WIFI_ASSOC_IO:
		failure = result;
		break;
	default:
		failure = INTEL_WIFI_ASSOC_IO;
		break;
	}

	/* A failure during the rollback fails the rollback. */
	if (state->phase == INTEL_WIFI_ASSOC_PHASE_ROLLBACK) {
		state->phase = INTEL_WIFI_ASSOC_PHASE_FAILED;
		state->failure = INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
		return INTEL_WIFI_ASSOC_ROLLBACK_FAILED;
	}

	/* Starts the rollback and reports the recorded failure. */
	iwifi_assoc_mark_uncertain(state, state->step);
	(void)iwifi_assoc_rollback_begin(state, failure, now_us);
	return failure;
}

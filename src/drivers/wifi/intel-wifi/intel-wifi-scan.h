/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi passive-scan contract: the unified API 89 image and the
 * two-image (8000 and 9000) images.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_SCAN_H
#define KERN_DRIVERS_INTEL_WIFI_SCAN_H

#include <stddef.h>
#include <stdint.h>

#include "intel-wifi-fwapi.h"
#include "intel-wifi-protocol.h"
#include "intel-wifi-runtime.h"

/*
 * The scan commands and notifications of the upper CPU.
 *
 * The versions are those the pinned API 89 image lists.  The driver sends the
 * commands in family 1 and receives both notifications, version 1, in family
 * 0: SCAN_START (0x0d, request v17, 1940 bytes), SCAN_CANCEL (0x0e, v1, 8
 * bytes), SCAN_FINISHED (0x0f), which ends a scan, and SCAN_PASS_FINISHED
 * (0xb5, at most 912 bytes), which reports one pass over the channel list.
 * The scan setup command of version 5 is sent once at runtime start
 * (intel-wifi-runtime.h).
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/commands.h (opcodes) and
 * drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (layouts).
 */
#define INTEL_WIFI_SCAN_FAMILY_CLASSIC_WIDE 1U
#define INTEL_WIFI_SCAN_FAMILY_CLASSIC 0U
#define INTEL_WIFI_SCAN_REQUEST_OPCODE 0x0dU
#define INTEL_WIFI_SCAN_CANCEL_OPCODE 0x0eU
#define INTEL_WIFI_SCAN_FINISHED_OPCODE 0x0fU
#define INTEL_WIFI_SCAN_PASS_FINISHED_OPCODE 0xb5U

#define INTEL_WIFI_SCAN_CONFIG_VERSION 5U
#define INTEL_WIFI_SCAN_REQUEST_VERSION 17U
#define INTEL_WIFI_SCAN_CANCEL_VERSION 1U
#define INTEL_WIFI_SCAN_NOTIFICATION_VERSION 1U

/*
 * The parameters of one scan request, and its sizes.
 *
 * The driver runs one scan at a time with scan id 0, which the firmware echoes
 * in every scan notification; a notification with another id is not ours.
 * Precedence 6 is written both as the request's out-of-channel priority and as
 * the scan priority of the general section.  The firmware stays 10 TU on a
 * channel when probing and 110 TU when only listening, with an adaptive budget
 * of 300 TU.  The request has room for 67 channel entries; the driver lists at
 * most 51 (14 at 2.4 GHz and 37 at 5 GHz), and the probe template has 512
 * bytes.  A pass report holds a 16-byte header and up to 112 8-byte channel
 * results, 912 bytes in all.  The time limits are zedBSD's: one second for the
 * firmware to acknowledge a command, five seconds for a scan to finish.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (struct
 * iwl_scan_req_umac_v17 and its parts).
 */
#define INTEL_WIFI_SCAN_UID 0U
#define INTEL_WIFI_SCAN_PRECEDENCE 6U
#define INTEL_WIFI_SCAN_PROBING_STAY_TU 10U
#define INTEL_WIFI_SCAN_LISTENING_STAY_TU 110U
#define INTEL_WIFI_SCAN_ADAPTIVE_BUDGET 300U
#define INTEL_WIFI_SCAN_CHANNEL_WIDTH_MHZ 20U
#define INTEL_WIFI_SCAN_CHANNEL_LIMIT 51U
#define INTEL_WIFI_SCAN_FIRMWARE_CHANNEL_LIMIT 67U
#define INTEL_WIFI_SCAN_PROBE_LIMIT 512U
#define INTEL_WIFI_SCAN_REQUEST_SIZE 1940U
#define INTEL_WIFI_SCAN_ITERATION_NOTIFICATION_SIZE 912U
#define INTEL_WIFI_SCAN_CANCEL_SIZE 8U
#define INTEL_WIFI_SCAN_ACK_TIMEOUT_US 1000000U
#define INTEL_WIFI_SCAN_WATCHDOG_US 5000000U

/*
 * The scan request of the core 107 images: version 18, 1948 bytes, with 68
 * channel slots instead of 67.  The request buffer of a scan session holds
 * the larger of the two layouts.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (struct
 * iwl_scan_req_umac_v17 and struct iwl_scan_req_umac_v18).
 */
#define INTEL_WIFI_SCAN_REQUEST_V18_VERSION 18U
#define INTEL_WIFI_SCAN_REQUEST_V18_SIZE 1948U
#define INTEL_WIFI_SCAN_REQUEST_SIZE_MAX 1948U

/*
 * The scan setup of the two-image devices (version 1, family 1, opcode
 * 0x0c).
 *
 * The command is a 36-byte header (flags at 0, transmit chains at 4, receive
 * chains at 8, legacy rates at 12, out-of-channel time at 16, suspend time
 * at 20, four dwell bytes at 24, the station address at 28, the broadcast
 * station at 34, the channel flags at 35) followed by one byte per channel
 * slot of the image (TLV 31; 52 for the 8265 and 9260 images, 88 bytes in
 * all).  The flags activate the scanner, allow hub requests and set the
 * chains, the auxiliary station, all times, the channel flags, the legacy
 * rates and the address, clear fragmented scanning, and carry the channel
 * count in bits 31:26.  The rates are every legacy rate, as basic (bits
 * 11:0) and supported (bits 27:16).  Without an associated interface the
 * times are zero.  The dwells are 10 (active), 110 (passive), 44
 * (fragmented) and 90 (channels 1, 6 and 11) TU.  The channel flags enable
 * energy-based scanning (EBS), its accurate and additive modes, and the
 * passive-to-active change.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (struct
 * iwl_scan_config_v1, struct iwl_scan_dwell, enum scan_config_flags,
 * SCAN_CONFIG_N_CHANNELS, enum scan_config_rates,
 * SCAN_CONFIG_SUPPORTED_RATE and enum iwl_channel_flags) and mvm/scan.c
 * (IWL_SCAN_DWELL_ACTIVE, IWL_SCAN_DWELL_PASSIVE,
 * IWL_SCAN_DWELL_FRAGMENTED, IWL_SCAN_DWELL_EXTENDED and the
 * IWL_SCAN_TYPE_UNASSOC row of scan_timing).
 */
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_VERSION 1U
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_HEADER 36U
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_SLOT_LIMIT 63U
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_FLAGS 0x0002ef09U
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_COUNT_SHIFT 26U
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_RATES 0x0fff0fffU
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_DWELL_ACTIVE 10U
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_DWELL_PASSIVE 110U
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_DWELL_FRAGMENTED 44U
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_DWELL_EXTENDED 90U
#define INTEL_WIFI_SCAN_CONFIG_LEGACY_CHANNEL_FLAGS 0x0fU

/*
 * The scan request of the two-image devices (family 1, opcode 0x0d):
 * version 7 (adaptive stays) with a 48-byte header, or version 8 (adaptive
 * stays with per-band stays) with a 52-byte header.  The header is followed
 * by one 8-byte channel entry per channel slot of the image and by a
 * 1220-byte tail: two 4-byte schedule plans, the 2-byte delay and 2 reserved
 * bytes, the probe template with four 4-byte segment descriptors and its
 * 512-byte frame area, and 20 directed SSID elements of 34 bytes.  With the
 * 52 slots of the 8265 and 9260 images the request has 1684 or 1688 bytes.
 *
 * Values referenced: Linux 7.2
 * drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (struct
 * iwl_scan_req_umac and its v7 and v8 parts, IWL_SCAN_REQ_UMAC_SIZE_V7,
 * struct iwl_scan_umac_chan_param, struct iwl_scan_channel_cfg_umac,
 * struct iwl_scan_req_umac_tail_v1, struct iwl_scan_umac_schedule, struct
 * iwl_scan_probe_req_v1, struct iwl_ssid_ie and PROBE_OPTION_MAX).
 */
#define INTEL_WIFI_SCAN_REQUEST_LEGACY_V7 7U
#define INTEL_WIFI_SCAN_REQUEST_LEGACY_V8 8U
#define INTEL_WIFI_SCAN_REQUEST_LEGACY_V7_HEADER 48U
#define INTEL_WIFI_SCAN_REQUEST_LEGACY_V8_HEADER 52U
#define INTEL_WIFI_SCAN_REQUEST_LEGACY_ENTRY 8U
#define INTEL_WIFI_SCAN_REQUEST_LEGACY_TAIL 1220U
#define INTEL_WIFI_SCAN_REQUEST_LEGACY_SLOT_LIMIT 255U

/* The results of the scan codecs and of the scan bookkeeping. */
enum intel_wifi_scan_result {
	INTEL_WIFI_SCAN_OK = 0,
	INTEL_WIFI_SCAN_INVALID = 1,
	INTEL_WIFI_SCAN_UNSUPPORTED = 2,
	INTEL_WIFI_SCAN_TRUNCATED = 3,
	INTEL_WIFI_SCAN_OVERSIZED = 4,
	INTEL_WIFI_SCAN_STALE = 5,
	INTEL_WIFI_SCAN_DUPLICATE = 6,
	INTEL_WIFI_SCAN_OUT_OF_ORDER = 7,
	INTEL_WIFI_SCAN_TIMED_OUT = 8,
	INTEL_WIFI_SCAN_COMPLETE = 9,
	INTEL_WIFI_SCAN_ABORTED = 10,
	INTEL_WIFI_SCAN_FAILED = 11
};

/*
 * Where a scan is: not started, waiting for its acknowledgment, running, or
 * ended.
 */
enum intel_wifi_scan_phase {
	INTEL_WIFI_SCAN_PHASE_IDLE = 0,
	INTEL_WIFI_SCAN_PHASE_WAIT_ACK = 1,
	INTEL_WIFI_SCAN_PHASE_RUNNING = 2,
	INTEL_WIFI_SCAN_PHASE_TERMINAL = 3
};

/* The two scan notifications: the completion and a pass report. */
enum intel_wifi_scan_event_kind {
	INTEL_WIFI_SCAN_EVENT_COMPLETE = 1,
	INTEL_WIFI_SCAN_EVENT_ITERATION_COMPLETE = 2
};

/*
 * What a scan sends: the station address, the channel width and the channels.
 */
struct intel_wifi_scan_profile {
	uint8_t station_address[6];
	uint8_t channel_width_mhz;
	uint8_t channel[INTEL_WIFI_SCAN_CHANNEL_LIMIT];
	size_t channel_count;
};

/*
 * What the scan setup of a two-image device is built from: the NVM's
 * channels, whether the firmware decides the regulatory domain (then every
 * channel of an enabled band is listed, and the country update decides
 * which may be used), the station address, the auxiliary station, the
 * chains and the image's channel slots.
 */
struct intel_wifi_scan_config_legacy {
	const struct intel_wifi_protocol_nvm *nvm;
	uint8_t station_address[6];
	uint8_t broadcast_station;
	uint8_t firmware_regulatory;
	uint32_t tx_chains;
	uint32_t rx_chains;
	size_t channel_slots;
};

/* The result of one channel in a pass report. */
struct intel_wifi_scan_channel_result {
	uint8_t channel;
	uint8_t probe_result;
	uint8_t probe_not_sent;
	uint32_t duration;
};

/* One decoded scan notification. */
struct intel_wifi_scan_event {
	enum intel_wifi_scan_event_kind kind;
	uint8_t status;
	uint8_t energy_skip_status;
	uint8_t final_schedule;
	uint8_t last_iteration;
	uint8_t last_channel;
	uint8_t bluetooth_status;
	uint64_t tsf;
	size_t channel_count;
	struct intel_wifi_scan_channel_result
		channel[INTEL_WIFI_SCAN_CHANNEL_LIMIT];
};

/*
 * The bookkeeping of one scan of one firmware epoch: its deadlines, the
 * channels it asked for, and whether it must be cancelled.
 */
struct intel_wifi_scan_state {
	uint32_t generation;
	uint64_t acknowledgement_deadline;
	uint64_t scan_deadline;
	uint8_t requested_channels[32U];
	enum intel_wifi_scan_phase phase;
	uint8_t abort_required;
};

int
drv_intel_wifi_scan_profile_from_nvm(
	const struct intel_wifi_protocol_nvm *nvm,
	const struct intel_wifi_runtime_mcc *mcc,
	const uint8_t station_address[6],
	struct intel_wifi_scan_profile *profile);

/*
 * Encodes the scan setup of a two-image device into payload: the header and
 * one byte per channel slot, the listed channels first and zeros after.
 *
 * Reports INVALID for missing arguments, missing chains, no channel slot or
 * more slots than the channel count field holds, OVERSIZED when the
 * payload's capacity is smaller than the command, and UNSUPPORTED when no
 * channel can be listed.  The length and the number of listed channels are
 * returned on success only.
 */
int
drv_intel_wifi_scan_config_legacy_encode(
	const struct intel_wifi_scan_config_legacy *config,
	uint8_t *payload,
	size_t capacity,
	size_t *length,
	size_t *channel_count);

/* Accepts an image whose scan request layout is 17 or 18. */
int
drv_intel_wifi_scan_validate(
	const struct intel_wifi_fw_api *api);

int
drv_intel_wifi_scan_request_encode(
	const struct intel_wifi_scan_profile *profile,
	uint8_t output[INTEL_WIFI_SCAN_REQUEST_SIZE]);

/*
 * Encodes the scan request of the unified images in a given layout.
 *
 * Input: profile (must not be NULL) as for
 * drv_intel_wifi_scan_request_encode(); layout is 17 or 18; payload (must
 * not be NULL) and capacity; length (must not be NULL) receives the encoded
 * length.
 * Output: OK with the request in payload[0 .. *length): layout 17 gives the
 * 1940 bytes of drv_intel_wifi_scan_request_encode() with 67 channel slots,
 * layout 18 the 1948-byte request with 68 channel slots.  On error payload
 * and *length are not written.
 * Preconditions: none.  Pure apart from the outputs.
 * Errors: INTEL_WIFI_SCAN_INVALID for NULL arguments or a profile the layout
 * cannot carry; INTEL_WIFI_SCAN_UNSUPPORTED for another layout;
 * INTEL_WIFI_SCAN_OVERSIZED when capacity is below the layout's size.
 * Spec: Linux v7.3 drivers/net/wireless/intel/iwlwifi/fw/api/scan.h (struct
 * iwl_scan_req_umac_v17 and struct iwl_scan_req_umac_v18).
 * Untrusted input: every write is within the layout's size, which is checked
 * against capacity first.
 */
int
drv_intel_wifi_scan_request_encode_layout(
	const struct intel_wifi_scan_profile *profile,
	uint8_t layout,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Encodes the passive scan request of a two-image device into payload, in
 * layout 7 or 8, with one entry per channel slot of the image (the
 * profile's channels first, zeros after).
 *
 * Reports INVALID for missing arguments, an unusable profile, no slot, more
 * slots than the count field holds or more channels than slots, UNSUPPORTED
 * for another layout, and OVERSIZED when the payload's capacity is smaller
 * than the request.  The length is returned on success only.
 */
int
drv_intel_wifi_scan_request_legacy_encode(
	const struct intel_wifi_scan_profile *profile,
	unsigned layout,
	size_t channel_slots,
	uint8_t *payload,
	size_t capacity,
	size_t *length);

/*
 * Decodes one scan notification of a two-image device: the completion
 * (opcode 0x0f, 16 bytes) or a pass report (opcode 0xb5, 16 bytes and 8 per
 * channel).  The images send them in family 0 or 1 and without a version.
 *
 * Reports OK for a pass report; COMPLETE, ABORTED or FAILED for a
 * completion by its status; FAILED for a notification the firmware marked
 * as failed; and INVALID, UNSUPPORTED, TRUNCATED, OVERSIZED or OUT_OF_ORDER
 * (another scan id) when it cannot be taken.  *event is written for a
 * decoded notification only.
 */
int
drv_intel_wifi_scan_legacy_event_decode(
	const struct intel_wifi_protocol_message *message,
	struct intel_wifi_scan_event *event);

int
drv_intel_wifi_scan_abort_encode(
	uint8_t output[INTEL_WIFI_SCAN_CANCEL_SIZE]);

int
drv_intel_wifi_scan_begin(
	struct intel_wifi_scan_state *state,
	const struct intel_wifi_fw_api *api,
	const struct intel_wifi_scan_profile *profile,
	uint32_t generation,
	uint64_t now_us);

int
drv_intel_wifi_scan_request_ack(
	struct intel_wifi_scan_state *state,
	uint32_t generation,
	uint64_t now_us);

int
drv_intel_wifi_scan_event_accept(
	struct intel_wifi_scan_state *state,
	const struct intel_wifi_protocol_message *message,
	uint64_t now_us,
	struct intel_wifi_scan_event *event);

/*
 * Takes one scan notification of a two-image device for a running scan:
 * checks its epoch, the scan's phase and watchdog as
 * drv_intel_wifi_scan_event_accept() does, then decodes it as
 * drv_intel_wifi_scan_legacy_event_decode() does.  A completion, a cancel or
 * a failure ends the scan; a watchdog that ran out ends it and asks for a
 * cancel (TIMED_OUT).
 */
int
drv_intel_wifi_scan_legacy_event_accept(
	struct intel_wifi_scan_state *state,
	const struct intel_wifi_protocol_message *message,
	uint64_t now_us,
	struct intel_wifi_scan_event *event);

int
drv_intel_wifi_scan_expire(
	struct intel_wifi_scan_state *state,
	uint64_t now_us);

#endif

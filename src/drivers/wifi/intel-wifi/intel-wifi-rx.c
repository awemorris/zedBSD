/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi receive notifications: the frame notification with its 64-byte
 * descriptor (API 89 image), with the 48-byte descriptor (9000 family), and
 * the 8000 family's pair of a PHY notification and a frame notification.
 */

#include "intel-wifi-rx.h"
#include "intel-wifi-rate.h"
#include <drivers/kapi/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * The status word of the receive descriptor (bytes 12 to 15).
 *
 * A frame is delivered only when FCS_GOOD (bit 0, the frame check sequence was
 * right) and NO_OVERRUN (bit 1) are both set; a frame with REPEATED_FRAME (bit
 * 22, the firmware's duplicate detection) is dropped.  Bits 10:8 name the
 * cipher the firmware applied: 0 none, 2 CCMP.  A CCMP frame is accepted only
 * with PLAINTEXT_RESTORED (bit 11, the firmware decrypted it) and MIC_GOOD
 * (bit 6, its integrity check passed).
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/rx.h (enum iwl_mvm_rx_status).
 */
#define IWIFI_RX_CHECK_FCS_GOOD 0x00000001U
#define IWIFI_RX_CHECK_NO_OVERRUN 0x00000002U
#define IWIFI_RX_CHECK_MIC_GOOD 0x00000040U
#define IWIFI_RX_CIPHER_FIELD_MASK 0x00000700U
#define IWIFI_RX_CIPHER_FIELD_NONE 0x00000000U
#define IWIFI_RX_CIPHER_FIELD_CCMP 0x00000200U
#define IWIFI_RX_PLAINTEXT_RESTORED 0x00000800U
#define IWIFI_RX_REPEATED_FRAME 0x00400000U

/*
 * The MAC flags and radio information of the receive descriptor.
 *
 * Byte 3: PADDING (bit 5) says the firmware inserted two bytes after the MAC
 * header (and the CCMP header) to align the body, which the driver removes;
 * AMSDU (bit 6) marks a frame of an aggregate, which the driver does not
 * accept.  Bits 7:4 of byte 2 give the length of the trailer the hardware left
 * at the end, in units of two bytes; the driver cuts it off and appends a
 * zeroed 8-byte MIC field in its place for a CCMP frame, so the frame handed
 * on has the usual 802.11 shape.  The 16-bit radio information at bytes 5 and
 * 6 has RADIO_TIME_REPLACED (bit 8) set when the 64-bit word at byte 48 holds
 * something other than the TSF; only otherwise is the TSF used.  The other
 * fields used are the two antennas' energies at bytes 40 and 41 (turned into a
 * signal strength), the channel at byte 42 and, at byte 44, the device clock
 * at the moment the frame started on the air.
 *
 * Values referenced: Linux v6.17
 * drivers/net/wireless/intel/iwlwifi/fw/api/rx.h (the MAC flag bytes and the
 * PHY information word of struct iwl_rx_mpdu_desc).
 */
#define IWIFI_RX_MAC_FLAG_PADDING 0x20U
#define IWIFI_RX_MAC_FLAG_AMSDU 0x40U
#define IWIFI_RX_MAC_FLAG1_MIC_CRC_LENGTH_MASK 0xf0U
#define IWIFI_RX_MAC_FLAG1_MIC_CRC_LENGTH_SHIFT 3U
#define IWIFI_RX_RADIO_TIME_REPLACED 0x0100U

/*
 * The 802.11 frame control field.
 *
 * The driver uses them to find the header length of a received frame.
 *
 * Values referenced: IEEE Std 802.11-2020 9.2.4.1 (frame control: protocol
 * version, type in bits 3:2, subtype in bits 7:4, To DS, From DS, Protected
 * Frame and +HTC/Order) and 9.2.4.1.3 (the control subtypes CTS 12 and ACK
 * 13).
 */
#define IWIFI_FRAME_TYPE_MASK 0x000cU
#define IWIFI_FRAME_TYPE_MANAGEMENT 0x0000U
#define IWIFI_FRAME_TYPE_CONTROL 0x0004U
#define IWIFI_FRAME_TYPE_DATA 0x0008U
#define IWIFI_FRAME_SUBTYPE_MASK 0x00f0U
#define IWIFI_FRAME_SUBTYPE_QOS 0x0080U
#define IWIFI_FRAME_TO_DS 0x0100U
#define IWIFI_FRAME_FROM_DS 0x0200U
#define IWIFI_FRAME_PROTECTED 0x4000U
#define IWIFI_FRAME_ORDER 0x8000U
#define IWIFI_FRAME_CONTROL_CTS 0x00c0U
#define IWIFI_FRAME_CONTROL_ACK 0x00d0U

/*
 * The CCMP header and MIC.
 *
 * Values referenced: IEEE Std 802.11-2020 12.5.3.2 (the 8-byte CCMP header
 * with the Ext IV bit, bit 5 of its fourth byte, always set, and the 8-byte
 * MIC of CCMP-128).
 */
#define IWIFI_CCMP_HEADER_SIZE 8U
#define IWIFI_CCMP_TAG_SIZE 8U
#define IWIFI_CCMP_EXTENDED_IV 0x20U

/*
 * Where the energies, channel, air clock and TSF start in each descriptor.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/rx.h
 * (struct iwl_rx_mpdu_desc_v1 and struct iwl_rx_mpdu_desc_v3 after the 20
 * common bytes of struct iwl_rx_mpdu_desc).
 */
#define IWIFI_RX_RADIO_OFFSET_64 40U
#define IWIFI_RX_RADIO_OFFSET_48 32U

/*
 * The rate word lies in the 4 bytes before the energies in both
 * descriptors; the byte that holds the band is byte 7, bits 7:6 (0 is 5 GHz,
 * 1 is 2.4 GHz, 2 is 6 GHz).  The notification of version 6 and later
 * carries the rate word in format 3.
 *
 * Values referenced: Linux v7.3
 * drivers/net/wireless/intel/iwlwifi/fw/api/rx.h (struct iwl_rx_mpdu_desc,
 * struct iwl_rx_mpdu_desc_v1 and struct iwl_rx_mpdu_desc_v3: rate_n_flags;
 * enum iwl_rx_mpdu_mac_phy_band: IWL_RX_MPDU_MAC_PHY_BAND_BAND_MASK) and
 * fw/api/phy-ctxt.h (PHY_BAND_5, PHY_BAND_24 and PHY_BAND_6).
 */
#define IWIFI_RX_RATE_BEFORE_RADIO 4U
#define IWIFI_RX_BAND_BYTE 7U
#define IWIFI_RX_BAND_MASK 0xc0U
#define IWIFI_RX_BAND_SHIFT 6U
#define IWIFI_RX_BAND_6GHZ 2U
#define IWIFI_RX_RATE_FORMAT3_VERSION 6

/*
 * Where the reorder word lies in both descriptors: the 32-bit word after the
 * status word.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/rx.h
 * (reorder_data of struct iwl_rx_mpdu_desc).
 */
#define IWIFI_RX_REORDER_OFFSET 16U

/* The fields of the 8000 family's PHY notification and frame notification. */
#define IWIFI_RX_PHY_DEVICE_CLOCK_OFFSET 4U
#define IWIFI_RX_PHY_TSF_OFFSET 8U
#define IWIFI_RX_PHY_FLAGS_OFFSET 20U
#define IWIFI_RX_PHY_CHANNEL_OFFSET 22U
#define IWIFI_RX_PHY_ENERGY_OFFSET 28U
#define IWIFI_RX_PHY_RATE_OFFSET 56U
#define IWIFI_RX_PAIR_ASSIST_AMSDU 0x4000U

static int iwifi_rx_descriptor_decode(const struct intel_wifi_protocol_message *message, uint32_t generation, int version, size_t descriptor_size, size_t radio, uint8_t *output, size_t output_capacity, struct intel_wifi_rx_delivery *mpdu);
static uint16_t iwifi_rx_get_le16(const uint8_t *bytes);
static uint32_t iwifi_rx_get_le32(const uint8_t *bytes);
static int32_t iwifi_rx_rssi(uint8_t energy_a, uint8_t energy_b);
static uint64_t iwifi_rx_get_le64(const uint8_t *bytes);
static int iwifi_rx_header_length(const uint8_t *frame, size_t length, size_t *header_length);
static int iwifi_rx_security(struct intel_wifi_rx_delivery *mpdu, const uint8_t *frame, size_t length, size_t header_length);

/*
 * Checks that the selected firmware layout of the received-frame notification
 * is one decoded here: the 64-byte descriptor of the newer images, or one of
 * the older images' two (the PHY notification and frame pair, or the 48-byte
 * descriptor).
 */
int
drv_intel_wifi_rx_validate(
	const struct intel_wifi_fw_api *api)
{
	/* Refuses a missing selection. */
	if (api == NULL)
		return INTEL_WIFI_RX_INVALID;

	/* The older images: the pair or the 48-byte descriptor. */
	if (api->station_api == INTEL_WIFI_STATION_API_LEGACY) {
		if (api->rx_layout != INTEL_WIFI_FWAPI_RX_PHY_PAIR &&
		    api->rx_layout != INTEL_WIFI_FWAPI_RX_DESCRIPTOR_48) {
			return INTEL_WIFI_RX_UNSUPPORTED;
		}
		return INTEL_WIFI_RX_OK;
	}

	/* Refuses another notification layout. */
	if (api->rx_layout != INTEL_WIFI_RX_FRAME_NOTIFICATION_VERSION &&
	    api->rx_layout != INTEL_WIFI_RX_FRAME_NOTIFICATION_V9_VERSION)
		return INTEL_WIFI_RX_UNSUPPORTED;

	/* Succeeded: the image speaks the notification this driver decodes. */
	return INTEL_WIFI_RX_OK;
}

/*
 * Decodes one received 802.11 frame into the caller's buffer.
 *
 * The frame leaves in its usual shape: the padding the firmware inserted is
 * removed, the hardware trailer is cut off, and a CCMP frame gets a zeroed
 * 8-byte MIC field in its place.  A notification of version 9 also reports
 * the band, and a frame of the 6 GHz band is refused.
 */
int
drv_intel_wifi_rx_mpdu_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	uint8_t *output,
	size_t output_capacity,
	struct intel_wifi_rx_delivery *mpdu)
{
	int version;

	/* The 64-byte descriptor is that of version 5 or of version 9. */
	version = INTEL_WIFI_RX_FRAME_NOTIFICATION_VERSION;
	if (message != NULL &&
	    message->version == INTEL_WIFI_RX_FRAME_NOTIFICATION_V9_VERSION) {
		version = INTEL_WIFI_RX_FRAME_NOTIFICATION_V9_VERSION;
	}

	/* The 64-byte descriptor has its radio fields at 40. */
	return iwifi_rx_descriptor_decode(message, generation, version,
					  INTEL_WIFI_RX_FRAME_DESCRIPTOR_SIZE,
					  IWIFI_RX_RADIO_OFFSET_64, output,
					  output_capacity, mpdu);
}

/*
 * Decodes one received 802.11 frame of the 9000 family's 48-byte descriptor
 * into the caller's buffer, in the same shape as the 64-byte one.
 */
int
drv_intel_wifi_rx_mpdu_decode_48(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	uint8_t *output,
	size_t output_capacity,
	struct intel_wifi_rx_delivery *mpdu)
{
	/*
	 * The 48-byte descriptor has its radio fields at 32; its narrow
	 * header carries no version.
	 */
	return iwifi_rx_descriptor_decode(message, generation, -1,
					  INTEL_WIFI_RX_FRAME_DESCRIPTOR_48_SIZE,
					  IWIFI_RX_RADIO_OFFSET_48, output,
					  output_capacity, mpdu);
}

/*
 * Decodes one received frame after a descriptor of descriptor_size bytes
 * whose energies, channel, air clock and TSF start at radio; version is the
 * notification version required, or -1 for none.
 */
static int
iwifi_rx_descriptor_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	int version,
	size_t descriptor_size,
	size_t radio,
	uint8_t *output,
	size_t output_capacity,
	struct intel_wifi_rx_delivery *mpdu)
{
	struct intel_wifi_rx_delivery decoded;
	const uint8_t *descriptor;
	const uint8_t *frame;
	size_t frame_length;
	size_t header_length;
	size_t hardware_trailer_length;
	size_t common_trailer_length;
	size_t copied_length;
	size_t normalized_length;
	size_t padding_offset;
	uint16_t frame_control;
	uint16_t phy_info;
	uint8_t mac_flags;
	int result;

	/* Refuses missing buffers and unset epochs. */
	if (message == NULL ||
	    output == NULL ||
	    mpdu == NULL ||
	    generation == 0U ||
	    message->generation == 0U) {
		return INTEL_WIFI_RX_INVALID;
	}

	/* Refuses a message of an earlier firmware epoch. */
	if (message->generation != generation)
		return INTEL_WIFI_RX_STALE;

	/* Refuses a message other than the received-frame notification. */
	if (message->group != INTEL_WIFI_RX_FRAME_FAMILY ||
	    message->opcode != INTEL_WIFI_RX_FRAME_OPCODE ||
	    (version >= 0 && message->version != (uint8_t)version)) {
		return INTEL_WIFI_RX_UNSUPPORTED;
	}

	/* Reports a notification the firmware marked as failed. */
	if ((message->flags & INTEL_WIFI_PROTOCOL_COMMAND_FAILED_MASK) != 0U)
		return INTEL_WIFI_RX_FAILED;

	/* Refuses a missing payload. */
	if (message->payload == NULL)
		return INTEL_WIFI_RX_INVALID;

	/* Refuses a payload shorter than the descriptor. */
	if (message->payload_length < descriptor_size)
		return INTEL_WIFI_RX_TRUNCATED;

	/* Refuses a frame longer than an 802.11 frame can be. */
	descriptor = message->payload;
	frame_length = iwifi_rx_get_le16(descriptor);
	if (frame_length > INTEL_WIFI_RX_FRAME_BODY_MAX)
		return INTEL_WIFI_RX_OVERSIZED;

	/* Refuses a frame that runs past the payload. */
	if (message->payload_length - descriptor_size < frame_length) {
		return INTEL_WIFI_RX_TRUNCATED;
	}

	/*
	 * The transport may round an RX packet up and leave bytes after the
	 * descriptor-declared MPDU.  They are not part of the 802.11 frame.
	 */
	if (frame_length < 2U)
		return INTEL_WIFI_RX_TRUNCATED;

	/* Refuses a frame whose check sequence failed or that overran. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.status = iwifi_rx_get_le32(descriptor + 12U);
	if ((decoded.status &
	     (IWIFI_RX_CHECK_FCS_GOOD | IWIFI_RX_CHECK_NO_OVERRUN)) !=
	    (IWIFI_RX_CHECK_FCS_GOOD | IWIFI_RX_CHECK_NO_OVERRUN)) {
		return INTEL_WIFI_RX_FAILED;
	}

	/* Drops a frame the firmware recognised as a repeat. */
	if ((decoded.status & IWIFI_RX_REPEATED_FRAME) != 0U)
		return INTEL_WIFI_RX_DUPLICATE;

	/* Refuses a frame of an aggregate. */
	mac_flags = descriptor[3U];
	if ((mac_flags & IWIFI_RX_MAC_FLAG_AMSDU) != 0U)
		return INTEL_WIFI_RX_UNSUPPORTED;

	/*
	 * Takes the band of a version-9 notification and refuses a frame of
	 * the 6 GHz band; the other descriptors do not report the band.
	 */
	decoded.band = INTEL_WIFI_RX_BAND_UNKNOWN;
	if (version >= IWIFI_RX_RATE_FORMAT3_VERSION) {
		decoded.band = (uint8_t)((descriptor[IWIFI_RX_BAND_BYTE] &
					  IWIFI_RX_BAND_MASK) >>
					 IWIFI_RX_BAND_SHIFT);
		if (decoded.band == IWIFI_RX_BAND_6GHZ)
			return INTEL_WIFI_RX_UNSUPPORTED;
	}

	/*
	 * Takes the rate word, converted to format 2 from version 6 on,
	 * where it is in format 3.
	 */
	decoded.rate_flags = iwifi_rx_get_le32(
		descriptor + radio - IWIFI_RX_RATE_BEFORE_RADIO);
	if (version >= IWIFI_RX_RATE_FORMAT3_VERSION) {
		decoded.rate_flags = drv_intel_wifi_rate_to_v2(
			decoded.rate_flags, INTEL_WIFI_RATE_WORD_FORMAT_V3);
	}

	/* Takes the reorder word, which both descriptor sizes carry. */
	decoded.reorder = iwifi_rx_get_le32(descriptor + IWIFI_RX_REORDER_OFFSET);
	decoded.reorder_valid = 1U;

	/*
	 * Takes the signal strength and the channel; a frame needs a channel.
	 */
	decoded.rssi_dbm = iwifi_rx_rssi(descriptor[radio],
					 descriptor[radio + 1U]);
	decoded.channel = descriptor[radio + 2U];
	if (decoded.channel == 0U)
		return INTEL_WIFI_RX_FAILED;

	/* Takes the start time on the air. */
	decoded.air_start_clock = iwifi_rx_get_le32(descriptor + radio + 4U);

	/* Takes the TSF unless the radio replaced that word. */
	phy_info = iwifi_rx_get_le16(descriptor + 5U);
	if ((phy_info & IWIFI_RX_RADIO_TIME_REPLACED) == 0U) {
		decoded.tsf = iwifi_rx_get_le64(descriptor + radio + 8U);
		decoded.tsf_valid = 1U;
	}

	/* Finds the MAC header length of the frame as the firmware wrote it. */
	frame = descriptor + descriptor_size;
	result = iwifi_rx_header_length(frame, frame_length, &header_length);
	if (result != INTEL_WIFI_RX_OK)
		return result;

	/* Refuses a hardware trailer longer than the frame. */
	hardware_trailer_length =
		(descriptor[2U] & IWIFI_RX_MAC_FLAG1_MIC_CRC_LENGTH_MASK) >>
		IWIFI_RX_MAC_FLAG1_MIC_CRC_LENGTH_SHIFT;
	if (hardware_trailer_length > frame_length)
		return INTEL_WIFI_RX_TRUNCATED;

	/* A CCMP frame gets an 8-byte MIC field at its end; others get none. */
	if ((decoded.status & IWIFI_RX_CIPHER_FIELD_MASK) ==
	    IWIFI_RX_CIPHER_FIELD_CCMP) {
		common_trailer_length = IWIFI_CCMP_TAG_SIZE;
	} else {
		common_trailer_length = 0U;
	}

	/* Takes the frame without the hardware trailer. */
	copied_length = frame_length - hardware_trailer_length;

	/* The padding follows the MAC header, and the CCMP header if any. */
	padding_offset = header_length;
	if ((decoded.status & IWIFI_RX_CIPHER_FIELD_MASK) ==
	    IWIFI_RX_CIPHER_FIELD_CCMP) {
		/* Refuses a CCMP frame too short for the CCMP header. */
		if (padding_offset > copied_length ||
		    copied_length - padding_offset < IWIFI_CCMP_HEADER_SIZE) {
			return INTEL_WIFI_RX_TRUNCATED;
		}

		/* Places the padding after the CCMP header. */
		padding_offset += IWIFI_CCMP_HEADER_SIZE;
	}

	/* Leaves the two bytes of padding out of the copy. */
	if ((mac_flags & IWIFI_RX_MAC_FLAG_PADDING) != 0U) {
		/* Refuses a frame too short for the padding. */
		if (padding_offset > copied_length ||
		    copied_length - padding_offset < 2U) {
			return INTEL_WIFI_RX_TRUNCATED;
		}

		/* The copy is two bytes shorter. */
		copied_length -= 2U;
	}

	/* Refuses a length that overflows with the MIC field. */
	if (copied_length > SIZE_MAX - common_trailer_length)
		return INTEL_WIFI_RX_OVERSIZED;

	/* Refuses a frame that does not fit the caller's buffer. */
	normalized_length = copied_length + common_trailer_length;
	if (normalized_length > output_capacity)
		return INTEL_WIFI_RX_BUFFER_TOO_SMALL;

	/* Copies the frame around the padding, or whole when there is none. */
	if ((mac_flags & IWIFI_RX_MAC_FLAG_PADDING) != 0U) {
		kern_memcpy(output, frame, padding_offset);
		kern_memcpy(output + padding_offset, frame + padding_offset + 2U,
		       copied_length - padding_offset);
	} else {
		kern_memcpy(output, frame, copied_length);
	}

	/* Writes the zeroed MIC field. */
	if (common_trailer_length != 0U)
		kern_memset(output + copied_length, 0, common_trailer_length);

	/* Finds the MAC header length of the frame in its final shape. */
	frame_control = iwifi_rx_get_le16(output);
	result = iwifi_rx_header_length(output, normalized_length,
					&header_length);
	if (result != INTEL_WIFI_RX_OK)
		return result;

	/* Decodes the protection of the frame. */
	decoded.frame = output;
	decoded.length = normalized_length;
	result = iwifi_rx_security(&decoded, output, normalized_length,
				   header_length);
	if (result != INTEL_WIFI_RX_OK)
		return result;

	/* Refuses a decrypted frame that is not marked protected. */
	if ((frame_control & IWIFI_FRAME_PROTECTED) == 0U &&
	    decoded.cipher != INTEL_WIFI_RX_PROTECTION_NONE) {
		return INTEL_WIFI_RX_FAILED;
	}

	/* Succeeded: publishes the decoded frame. */
	*mpdu = decoded;
	return INTEL_WIFI_RX_OK;
}

/*
 * Stores the radio information of the 8000 family's PHY notification for the
 * frame notification that follows it: the clocks, the channel, the signal,
 * and the PHY flags and rate word the scan diagnostics log.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/rx.c
 * (iwl_mvm_rx_rx_phy_cmd, iwl_mvm_get_signal_strength: the stored PHY
 * information and the stronger of the two energies).
 * Values referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/fw/api/rx.h
 * (struct iwl_rx_phy_info: phy_flags and rate_n_flags).
 */
int
drv_intel_wifi_rx_phy_decode(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	struct intel_wifi_rx_phy *phy)
{
	struct intel_wifi_rx_phy decoded;
	const uint8_t *bytes;

	/* Refuses missing arguments and unset epochs. */
	if (message == NULL || phy == NULL || generation == 0U ||
	    message->generation == 0U) {
		return INTEL_WIFI_RX_INVALID;
	}

	/* Refuses a message of an earlier firmware epoch. */
	if (message->generation != generation)
		return INTEL_WIFI_RX_STALE;

	/* Refuses a message other than the PHY notification. */
	if (message->group != INTEL_WIFI_RX_FRAME_FAMILY ||
	    message->opcode != INTEL_WIFI_RX_PHY_OPCODE) {
		return INTEL_WIFI_RX_UNSUPPORTED;
	}

	/* Refuses a missing or short payload. */
	if (message->payload == NULL)
		return INTEL_WIFI_RX_INVALID;
	if (message->payload_length < INTEL_WIFI_RX_PHY_SIZE)
		return INTEL_WIFI_RX_TRUNCATED;

	/* Takes the clock, the TSF, the channel and the signal. */
	bytes = message->payload;
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.generation = generation;
	decoded.device_clock = iwifi_rx_get_le32(bytes +
						 IWIFI_RX_PHY_DEVICE_CLOCK_OFFSET);
	decoded.tsf = iwifi_rx_get_le64(bytes + IWIFI_RX_PHY_TSF_OFFSET);
	decoded.phy_flags = iwifi_rx_get_le16(bytes + IWIFI_RX_PHY_FLAGS_OFFSET);
	decoded.rate_flags = iwifi_rx_get_le32(bytes + IWIFI_RX_PHY_RATE_OFFSET);
	decoded.channel = (uint8_t)iwifi_rx_get_le16(bytes +
						     IWIFI_RX_PHY_CHANNEL_OFFSET);
	decoded.rssi_dbm = iwifi_rx_rssi(bytes[IWIFI_RX_PHY_ENERGY_OFFSET],
					 bytes[IWIFI_RX_PHY_ENERGY_OFFSET + 1U]);
	decoded.valid = 1U;

	/* Succeeded. */
	*phy = decoded;
	return INTEL_WIFI_RX_OK;
}

/*
 * Decodes one frame notification of the 8000 family with the radio
 * information of the PHY notification before it.
 *
 * The frame keeps its CCMP header and the 8-byte MIC the hardware leaves at
 * its end, which is the shape the other decoders give.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/intel/iwlwifi/mvm/rx.c
 * (iwl_mvm_rx_rx_mpdu and iwl_mvm_set_mac80211_rx_flag: the frame length,
 * the status word after the frame, and the checks of a CCMP frame).
 */
int
drv_intel_wifi_rx_mpdu_decode_pair(
	const struct intel_wifi_protocol_message *message,
	uint32_t generation,
	const struct intel_wifi_rx_phy *phy,
	uint8_t *output,
	size_t output_capacity,
	struct intel_wifi_rx_delivery *mpdu)
{
	struct intel_wifi_rx_delivery decoded;
	const uint8_t *frame;
	size_t frame_length;
	size_t header_length;
	uint16_t frame_control;
	uint16_t assist;
	int result;

	/* Refuses missing buffers and unset epochs. */
	if (message == NULL || phy == NULL || output == NULL || mpdu == NULL ||
	    generation == 0U || message->generation == 0U) {
		return INTEL_WIFI_RX_INVALID;
	}

	/* Refuses a message of an earlier firmware epoch. */
	if (message->generation != generation)
		return INTEL_WIFI_RX_STALE;

	/* Refuses a message other than the frame notification. */
	if (message->group != INTEL_WIFI_RX_FRAME_FAMILY ||
	    message->opcode != INTEL_WIFI_RX_FRAME_OPCODE) {
		return INTEL_WIFI_RX_UNSUPPORTED;
	}

	/* A frame without a PHY notification of this epoch has no channel. */
	if (!phy->valid || phy->generation != generation)
		return INTEL_WIFI_RX_FAILED;

	/* Refuses a missing payload and one shorter than the head and status. */
	if (message->payload == NULL)
		return INTEL_WIFI_RX_INVALID;
	if (message->payload_length <
	    INTEL_WIFI_RX_PAIR_HEAD_SIZE + INTEL_WIFI_RX_PAIR_STATUS_SIZE) {
		return INTEL_WIFI_RX_TRUNCATED;
	}

	/* Refuses a frame longer than an 802.11 frame or than the payload. */
	frame_length = iwifi_rx_get_le16(message->payload);
	if (frame_length > INTEL_WIFI_RX_FRAME_BODY_MAX)
		return INTEL_WIFI_RX_OVERSIZED;
	if (message->payload_length - INTEL_WIFI_RX_PAIR_HEAD_SIZE -
		    INTEL_WIFI_RX_PAIR_STATUS_SIZE < frame_length) {
		return INTEL_WIFI_RX_TRUNCATED;
	}
	if (frame_length < 2U)
		return INTEL_WIFI_RX_TRUNCATED;

	/* Refuses a frame of an aggregate. */
	assist = iwifi_rx_get_le16(message->payload + 2U);
	if ((assist & IWIFI_RX_PAIR_ASSIST_AMSDU) != 0U)
		return INTEL_WIFI_RX_UNSUPPORTED;

	/* Refuses a frame whose check sequence failed or that overran. */
	kern_memset(&decoded, 0, sizeof(decoded));
	decoded.band = INTEL_WIFI_RX_BAND_UNKNOWN;
	frame = message->payload + INTEL_WIFI_RX_PAIR_HEAD_SIZE;
	decoded.status = iwifi_rx_get_le32(frame + frame_length);
	if ((decoded.status &
	     (IWIFI_RX_CHECK_FCS_GOOD | IWIFI_RX_CHECK_NO_OVERRUN)) !=
	    (IWIFI_RX_CHECK_FCS_GOOD | IWIFI_RX_CHECK_NO_OVERRUN)) {
		return INTEL_WIFI_RX_FAILED;
	}

	/* Takes the radio information; a frame needs a channel. */
	decoded.rssi_dbm = phy->rssi_dbm;
	decoded.channel = phy->channel;
	decoded.air_start_clock = phy->device_clock;
	decoded.tsf = phy->tsf;
	decoded.tsf_valid = 1U;
	if (decoded.channel == 0U)
		return INTEL_WIFI_RX_FAILED;

	/* Finds the MAC header length; a CCMP frame must hold its MIC. */
	result = iwifi_rx_header_length(frame, frame_length, &header_length);
	if (result != INTEL_WIFI_RX_OK)
		return result;
	if ((decoded.status & IWIFI_RX_CIPHER_FIELD_MASK) ==
		    IWIFI_RX_CIPHER_FIELD_CCMP &&
	    frame_length < header_length + IWIFI_CCMP_HEADER_SIZE +
				   IWIFI_CCMP_TAG_SIZE) {
		return INTEL_WIFI_RX_TRUNCATED;
	}

	/* Refuses a frame that does not fit the caller's buffer. */
	if (frame_length > output_capacity)
		return INTEL_WIFI_RX_BUFFER_TOO_SMALL;

	/* Copies the frame as it is. */
	kern_memcpy(output, frame, frame_length);
	frame_control = iwifi_rx_get_le16(output);

	/* Decodes the protection of the frame. */
	decoded.frame = output;
	decoded.length = frame_length;
	result = iwifi_rx_security(&decoded, output, frame_length,
				   header_length);
	if (result != INTEL_WIFI_RX_OK)
		return result;

	/* Refuses a decrypted frame that is not marked protected. */
	if ((frame_control & IWIFI_FRAME_PROTECTED) == 0U &&
	    decoded.cipher != INTEL_WIFI_RX_PROTECTION_NONE) {
		return INTEL_WIFI_RX_FAILED;
	}

	/* Succeeded: publishes the decoded frame. */
	*mpdu = decoded;
	return INTEL_WIFI_RX_OK;
}

/* Reads a 16-bit little-endian value. */
static uint16_t
iwifi_rx_get_le16(
	const uint8_t *bytes)
{
	/* Assembles the value from its two bytes, least significant first. */
	return (uint16_t)((uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8));
}

/* Reads a 32-bit little-endian value. */
static uint32_t
iwifi_rx_get_le32(
	const uint8_t *bytes)
{
	/* Assembles the word from its four bytes, least significant first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
	       ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Turns the energies of the two antennas into the stronger signal in dBm. */
static int32_t
iwifi_rx_rssi(
	uint8_t energy_a,
	uint8_t energy_b)
{
	int32_t signal_a;
	int32_t signal_b;

	/* An energy of zero means the antenna received nothing. */
	signal_a = energy_a == 0U ? -256 : -(int32_t)energy_a;
	signal_b = energy_b == 0U ? -256 : -(int32_t)energy_b;

	/* Reports the stronger of the two. */
	return signal_a > signal_b ? signal_a : signal_b;
}

/* Reads a 64-bit little-endian value. */
static uint64_t
iwifi_rx_get_le64(
	const uint8_t *bytes)
{
	uint64_t value;

	/* Assembles the value from its two words, the low word first. */
	value = (uint64_t)iwifi_rx_get_le32(bytes) |
		((uint64_t)iwifi_rx_get_le32(bytes + 4U) << 32);

	/* Reports the value. */
	return value;
}

/* Finds the length of the MAC header of an 802.11 frame. */
static int
iwifi_rx_header_length(
	const uint8_t *frame,
	size_t length,
	size_t *header_length)
{
	uint16_t frame_control;
	uint16_t subtype;
	uint16_t type;
	size_t required;

	/* Refuses missing arguments and a frame without frame control. */
	if (frame == NULL || header_length == NULL || length < 2U)
		return INTEL_WIFI_RX_INVALID;

	/* Takes the type and the subtype of the frame. */
	frame_control = iwifi_rx_get_le16(frame);
	type = frame_control & IWIFI_FRAME_TYPE_MASK;
	subtype = frame_control & IWIFI_FRAME_SUBTYPE_MASK;

	/* Measures the header by type: management, control or data. */
	if (type == IWIFI_FRAME_TYPE_MANAGEMENT) {
		required = 24U;
	} else if (type == IWIFI_FRAME_TYPE_CONTROL) {
		/*
		 * CTS and ACK carry one address, the other control frames two.
		 */
		if (subtype == IWIFI_FRAME_CONTROL_CTS ||
		    subtype == IWIFI_FRAME_CONTROL_ACK) {
			required = 10U;
		} else {
			required = 16U;
		}
	} else if (type == IWIFI_FRAME_TYPE_DATA) {
		/*
		 * A frame between two distribution systems has a fourth
		 * address.
		 */
		required = 24U;
		if ((frame_control &
		     (IWIFI_FRAME_TO_DS | IWIFI_FRAME_FROM_DS)) ==
		    (IWIFI_FRAME_TO_DS | IWIFI_FRAME_FROM_DS))
			required += 6U;

		/* A QoS data frame carries the QoS control field. */
		if ((subtype & IWIFI_FRAME_SUBTYPE_QOS) != 0U) {
			required += 2U;

			/* With +HTC/Order set it also carries HT control. */
			if ((frame_control & IWIFI_FRAME_ORDER) != 0U)
				required += 4U;
		}
	} else {
		return INTEL_WIFI_RX_UNSUPPORTED;
	}

	/* Refuses a frame shorter than its header. */
	if (length < required)
		return INTEL_WIFI_RX_TRUNCATED;

	/* Succeeded: reports the header length. */
	*header_length = required;
	return INTEL_WIFI_RX_OK;
}

/* Decodes the protection of a received frame and its CCMP packet number. */
static int
iwifi_rx_security(
	struct intel_wifi_rx_delivery *mpdu,
	const uint8_t *frame,
	size_t length,
	size_t header_length)
{
	const uint8_t *ccmp;
	uint16_t frame_control;
	uint32_t security;

	/* Takes the cipher the firmware applied. */
	frame_control = iwifi_rx_get_le16(frame);
	security = mpdu->status & IWIFI_RX_CIPHER_FIELD_MASK;

	/* A plain frame must not be marked protected. */
	if (security == IWIFI_RX_CIPHER_FIELD_NONE) {
		/* Refuses a protected frame the firmware did not decrypt. */
		if ((frame_control & IWIFI_FRAME_PROTECTED) != 0U)
			return INTEL_WIFI_RX_FAILED;

		/* Succeeded: the frame is plain. */
		return INTEL_WIFI_RX_OK;
	}

	/* Ciphers other than CCMP are not handled. */
	if (security != IWIFI_RX_CIPHER_FIELD_CCMP)
		return INTEL_WIFI_RX_UNSUPPORTED;

	/*
	 * Refuses a CCMP frame not marked protected, not decrypted or not
	 * checked.
	 */
	if ((frame_control & IWIFI_FRAME_PROTECTED) == 0U ||
	    (mpdu->status &
	     (IWIFI_RX_PLAINTEXT_RESTORED | IWIFI_RX_CHECK_MIC_GOOD)) !=
		    (IWIFI_RX_PLAINTEXT_RESTORED | IWIFI_RX_CHECK_MIC_GOOD)) {
		return INTEL_WIFI_RX_FAILED;
	}

	/* Refuses a frame too short for the CCMP header. */
	if (length < header_length + IWIFI_CCMP_HEADER_SIZE)
		return INTEL_WIFI_RX_TRUNCATED;

	/*
	 * Refuses a CCMP header with a nonzero reserved byte or without Ext IV.
	 */
	ccmp = frame + header_length;
	if (ccmp[2U] != 0U || (ccmp[3U] & IWIFI_CCMP_EXTENDED_IV) == 0U)
		return INTEL_WIFI_RX_FAILED;

	/* Assembles the 48-bit packet number from bytes 0, 1 and 4 to 7. */
	mpdu->packet_number =
		(uint64_t)ccmp[0U] | ((uint64_t)ccmp[1U] << 8) |
		((uint64_t)ccmp[4U] << 16) | ((uint64_t)ccmp[5U] << 24) |
		((uint64_t)ccmp[6U] << 32) | ((uint64_t)ccmp[7U] << 40);

	/* Refuses a zero packet number. */
	if (mpdu->packet_number == 0U)
		return INTEL_WIFI_RX_FAILED;

	/* Records the key index and the protection. */
	mpdu->key_index = (uint8_t)((ccmp[3U] >> 6) & 0x03U);
	mpdu->cipher = INTEL_WIFI_RX_PROTECTION_CCMP;
	mpdu->decrypted = 1U;

	/* Succeeded: the frame was decrypted and checked. */
	return INTEL_WIFI_RX_OK;
}

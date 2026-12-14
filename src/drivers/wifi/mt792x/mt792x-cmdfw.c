/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x firmware-stage and chip-wide command builders.
 *
 * Declared in mt792x-cmdfw.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-bytes.h"
#include "mt792x-cmdfw.h"

/*
 * The bare command numbers of the firmware download stage and of the power
 * control.
 *
 * TARGET_ADDRESS opens the download of a section at an address; FIRMWARE
 * START starts the downloaded firmware; NIC POWER switches the chip's power
 * mode; PATCH START opens a patch section (a patch is downloaded to one of
 * two fixed addresses); PATCH FINISH ends the patch; PATCH LOCK takes and
 * gives back the patch semaphore; SCATTER is a download body.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (the bare command number table) and mt76_connac_mcu.c
 * (mt76_connac_mcu_init_download, which picks the command by address; the
 * connac3 patch address 0xe0002800 is its PATCH_START address).
 */
#define COMMAND_TARGET_ADDRESS 0x01U
#define COMMAND_FIRMWARE_START 0x02U
#define COMMAND_NIC_POWER 0x04U
#define COMMAND_PATCH_START 0x05U
#define COMMAND_PATCH_FINISH 0x07U
#define COMMAND_PATCH_LOCK 0x10U
#define COMMAND_SCATTER 0xeeU
#define PATCH_ADDRESS_FIRST 0x200000UL
#define PATCH_ADDRESS_SECOND 0x900000UL
#define PATCH_ADDRESS_CONNAC3 0xe0002800UL

/*
 * The payload values of the download stage.
 *
 * The patch lock payload is one word: 1 takes the lock, 0 gives it back.
 * The power control payload is a power mode byte (1 powers the chip on)
 * and 3 reserved bytes.  The patch finish payload is a "check CRC" byte
 * (0) and 3 reserved bytes.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_patch_sem_ctrl, mt76_connac_mcu_restart,
 * mt76_connac_mcu_start_patch) and mt76_connac_mcu.h (patch semaphore
 * operation enum).
 */
#define PATCH_LOCK_OPERATION_TAKE 1U
#define PATCH_LOCK_OPERATION_GIVE_BACK 0U
#define POWER_MODE_ON 1U

/*
 * The extended command numbers, sent under the bare number 0xed.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (extended command table, MCU_CMD_EXT_CID).
 */
#define COMMAND_EXTENDED 0xedU
#define EXTENDED_EFUSE_ACCESS 0x01U
#define EXTENDED_LED_CONTROL 0x05U
#define EXTENDED_EFUSE_BUFFER_MODE 0x21U
#define EXTENDED_PROTECT_CONTROL 0x3eU
#define EXTENDED_MAC_INIT_CONTROL 0x46U

/*
 * The efuse access layout: the efuse is read in blocks of 16 bytes.  The
 * request and the answer share one layout, a word with the block's address,
 * a word that says the block is valid, and the 16 data bytes.  The
 * request carries all of it (24 bytes) with the address filled in.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mt7921.h (MT7921_EEPROM_BLOCK_SIZE), mt7921/mcu.h (struct
 * mt7921_mcu_eeprom_info) and mt7921/mcu.c (mt7921_mcu_read_eeprom).
 */
#define EFUSE_BLOCK_BYTES 16U
#define EFUSE_ACCESS_BYTES 24U
#define EFUSE_DATA_OFFSET 8U

/*
 * The efuse buffer mode payload: use the chip's efuse (mode 0) in the
 * whole-image format (1), with a zero length.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (the buffer mode and format enums) and mt7921/mcu.c
 * (mt7921_mcu_set_eeprom).
 */
#define EFUSE_MODE_CHIP 0U
#define EFUSE_FORMAT_WHOLE_IMAGE 1U

/*
 * The MAC enable payload (enable byte, band byte, 2 reserved) and the RTS
 * threshold payload (protection index 1, band, 2 reserved, the length
 * threshold word, the packet threshold word 2).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_set_mac_enable,
 * mt76_connac_mcu_set_rts_thresh).
 */
#define MAC_ENABLE_BYTES 4U
#define RTS_THRESHOLD_BYTES 12U
#define RTS_PROTECTION_INDEX 1U
#define RTS_PACKET_THRESHOLD 2UL

/*
 * The radio LED control payload: the control value and 3 reserved bytes.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mcu.c (mt7921_mcu_radio_led_ctrl).
 */
#define LED_CONTROL_BYTES 4U

/*
 * The NIC capability query.
 *
 * Connac2 sends the "CE" command 0x8a with no payload.  Connac3 sends the
 * unified chip-configuration command 0x0e with a payload of 4 reserved
 * bytes, the tag 3 (NIC capability) and a tag length of 4; that command
 * is sent without asking for the generic acknowledgement (option 0x06).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MCU_CE_CMD_GET_NIC_CAPAB, MCU_UNI_CMD_CHIP_CONFIG),
 * mt7925/mcu.h (UNI_CHIP_CONFIG_NIC_CAPA) and mt7925/mcu.c
 * (mt7925_mcu_get_nic_capability, mt7925_mcu_fill_message).
 */
#define COMMAND_CE_NIC_CAPABILITY 0x8aU
#define COMMAND_UNI_CHIP_CONFIG 0x0eU
#define CHIP_CONFIG_TAG_NIC_CAPABILITY 3U
#define CHIP_CONFIG_TAG_LENGTH 4U
#define CHIP_CONFIG_QUERY_BYTES 8U
#define CHIP_CONFIG_OPTION 0x06U

/*
 * The NIC capability answer of connac2.
 *
 * The answer is a header (element count, 2 reserved bytes) and elements of
 * a type word, a length word and that many data bytes.  The elements read
 * here: the MAC address (type 7, 6 bytes), the PHY capability (type 8,
 * 12 bytes: HT, VHT, 5 GHz, maximum bandwidth, stream count, DBDC, 2 LDPC
 * bytes, 2 STBC bytes, hardware path bits (bit 0 for 2.4 GHz, bit 1 for
 * 5 GHz), HE), the 6 GHz flag (type 0x18, 1 byte) and the chip capability
 * (type 0x20, 8 bytes).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (MT_NIC_CAP_* element types) and mt7921/mcu.c
 * (mt7921_mcu_get_nic_capability, mt7921_mcu_parse_phy_cap).
 */
#define NIC_HEADER_BYTES 4U
#define NIC_ELEMENT_HEADER_BYTES 8U
#define NIC_ELEMENT_MAC_ADDRESS 0x07U
#define NIC_ELEMENT_PHY 0x08U
#define NIC_ELEMENT_6GHZ 0x18U
#define NIC_ELEMENT_CHIP_CAPABILITY 0x20U
#define NIC_PHY_BYTES 12U
#define NIC_PHY_STREAMS 4U
#define NIC_PHY_PATHS 10U
#define NIC_PHY_HE 11U
#define NIC_PATH_2GHZ 0x01U
#define NIC_PATH_5GHZ 0x02U
#define NIC_STREAMS_MAX 4U

/*
 * The NIC capability answer of connac3: the same header, then elements of a
 * 16-bit tag and a 16-bit length that counts the 4 header bytes too.  The PHY
 * element has 13 fields (the connac2 ones and the EHT byte).  The tag numbers
 * are those of the capability enum (7 MAC address, 8 PHY, 0x18 6 GHz, 0x20
 * chip capability, counted from MT_NIC_CAP_TX_RESOURCE = 0).
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_get_nic_capability, mt7925_mcu_parse_phy_cap)
 * and mt76_connac_mcu.h (MT_NIC_CAP_*).
 */
#define NIC3_ELEMENT_HEADER_BYTES 4U
#define NIC3_PHY_BYTES 13U

/*
 * The unified efuse commands of connac3.
 *
 * The read request is 4 reserved bytes, the access tag (1), the tag length
 * (28), the block address, a valid word and 16 data bytes (32 bytes).  The
 * answer is 4 reserved bytes, a tag and a length, six words (version,
 * address, valid, size, magic, type), 16 reserved bytes, then the data; the
 * first 16 data bytes are the block (48 + 16 bytes).  The buffer mode setting
 * is the tag 2 with {mode 0, format 1, 2 length bytes}.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_read_eeprom, mt7925_mcu_set_eeprom),
 * mt7925/mcu.h (UNI_EFUSE_BUFFER_MODE) and mt76_connac_mcu.h
 * (MCU_UNI_CMD_EFUSE_CTRL).
 */
#define COMMAND_UNI_EFUSE_CTRL 0x2dU
#define EFUSE3_TAG_ACCESS 1U
#define EFUSE3_TAG_BUFFER_MODE 2U
#define EFUSE3_REQUEST_BYTES 32U
#define EFUSE3_REQUEST_TAG_LENGTH 28U
#define EFUSE3_MODE_BYTES 12U
#define EFUSE3_MODE_TAG_LENGTH 8U
#define EFUSE3_DATA_OFFSET 48U
#define EFUSE3_ANSWER_MIN_BYTES 64U

/*
 * The unified band configuration of connac3: RTS threshold tag 8 with band
 * 0, the length threshold and a packet threshold of 2.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_set_rts_thresh), mt7925/mcu.h
 * (UNI_BAND_CONFIG_RTS_THRESHOLD) and mt76_connac_mcu.h
 * (MCU_UNI_CMD_BAND_CONFIG).
 */
#define COMMAND_UNI_BAND_CONFIG 0x08U
#define BAND3_TAG_RTS_THRESHOLD 8U
#define BAND3_RTS_BYTES 16U
#define BAND3_RTS_TAG_LENGTH 12U

/*
 * The connac3 chip configuration text, the dual-band setting and the
 * firmware log control.
 *
 * The text is carried in a 332-byte tag (2) of {le16 id, type, response
 * type, le16 data size, 2 reserved, 320 data bytes}.  The dual-band tag (0)
 * is {enable, band, 2 pad} after a header whose bytes 2..3 count the tags
 * (1).  The firmware log tag (0) is {control, interval, 2 reserved}.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_chip_config, mt7925_mcu_set_dbdc,
 * mt7925_mcu_fw_log_2_host), mt7925/mcu.h (UNI_CHIP_CONFIG_CHIP_CFG,
 * UNI_MBMC_SETTING, UNI_WSYS_CONFIG_FW_LOG_CTRL), mt76_connac_mcu.h
 * (struct mt76_connac_config, MCU_UNI_CMD_SET_DBDC_PARMS,
 * MCU_UNI_CMD_WSYS_CONFIG) and mt76_connac_mcu.c
 * (mt76_connac_mcu_add_nested_tlv).
 */
#define CHIP_CONFIG_TAG_TEXT 2U
#define CHIP_CONFIG_TEXT_TAG_LENGTH 332U
#define CHIP_CONFIG_TEXT_BYTES 336U
#define CHIP_CONFIG_TEXT_SIZE_OFFSET 12U
#define CHIP_CONFIG_TEXT_DATA_OFFSET 16U
#define COMMAND_UNI_SET_DBDC_PARMS 0x28U
#define DBDC_BYTES 12U
#define DBDC_TAG_LENGTH 8U
#define DBDC_TLV_COUNT 1U
#define COMMAND_UNI_WSYS_CONFIG 0x0bU
#define FW_LOG_BYTES 12U
#define FW_LOG_TAG_LENGTH 8U

static int cmdfw_check_arguments(enum mt792x_gen gen, const uint8_t *out, const size_t *length, const struct mt792x_mcu_command *command);
static int cmdfw_check_room(size_t capacity, size_t needed);
static void cmdfw_describe(struct mt792x_mcu_command *command, enum mt792x_mcu_kind kind, uint16_t id, uint8_t ext_id, uint8_t query, uint8_t option, enum mt792x_mcu_answer answer);
static void cmdfw_zero(uint8_t *bytes, size_t length);
static void cmdfw_caps_clear(struct mt792x_nic_caps *caps);
static void cmdfw_caps_read_element(struct mt792x_nic_caps *caps, uint32_t type, const uint8_t *data, uint32_t length);
static void cmdfw_nic_walk_connac3(const uint8_t *payload, size_t length, struct mt792x_nic_caps *caps);
static void cmdfw_uni_head(uint8_t *out, size_t length, uint16_t tag, uint16_t tag_length);
static int cmdfw_uni_efuse_mode(uint8_t *out, size_t capacity, size_t *length, struct mt792x_mcu_command *command);
static int cmdfw_uni_efuse_read(uint32_t offset, uint8_t *out, size_t capacity, size_t *length, struct mt792x_mcu_command *command);
static int cmdfw_uni_rts_threshold(uint32_t bytes, uint8_t *out, size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/*
 * Builds the power control command.
 *
 * The payload is power mode 1 and 3 reserved bytes; the firmware does not
 * answer.
 */
int
drv_mt792x_cmd_power_on_build(
	enum mt792x_gen gen,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, 4U);
	if (error != 0)
		return error;

	/* Writes the payload: power mode on, then 3 reserved bytes. */
	cmdfw_zero(out, 4U);
	out[0] = POWER_MODE_ON;

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_LEGACY, COMMAND_NIC_POWER, 0, 0, 0, MT792X_MCU_ANSWER_NONE);
	*length = 4U;

	/* Succeeded: the power command is built. */
	return 0;
}

/*
 * Builds the patch semaphore command.
 *
 * The payload is one word, 1 to take and 0 to give back; the answer is a
 * status byte (see the MT792X_PATCH_LOCK_* values).
 */
int
drv_mt792x_cmd_patch_lock_build(
	enum mt792x_gen gen,
	int take,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	uint32_t operation;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, 4U);
	if (error != 0)
		return error;

	/* Chooses between taking the lock and giving it back. */
	operation = PATCH_LOCK_OPERATION_GIVE_BACK;
	if (take != 0)
		operation = PATCH_LOCK_OPERATION_TAKE;

	/* Writes the operation word. */
	mt792x_le32_store(out, operation);

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_LEGACY, COMMAND_PATCH_LOCK, 0, 0, 0, MT792X_MCU_ANSWER_STATUS_BYTE);
	*length = 4U;

	/* Succeeded: the lock command is built. */
	return 0;
}

/*
 * Builds the command that opens the download of one section.
 *
 * The payload is the address, the length and the mode word.  A download at
 * one of the two patch addresses opens with the patch start command, any
 * other address with the target address command.
 */
int
drv_mt792x_cmd_download_open_build(
	enum mt792x_gen gen,
	uint32_t address,
	uint32_t length,
	uint32_t mode,
	uint8_t *out,
	size_t capacity,
	size_t *length_out,
	struct mt792x_mcu_command *command)
{
	int error;
	uint16_t number;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length_out, command);
	if (error != 0)
		return error;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, 12U);
	if (error != 0)
		return error;

	/* Writes the address, the section length and the mode word. */
	mt792x_le32_store(out, address);
	mt792x_le32_store(out + 4, length);
	mt792x_le32_store(out + 8, mode);

	/* Picks the opening command from the address. */
	number = COMMAND_TARGET_ADDRESS;
	if (address == PATCH_ADDRESS_FIRST || address == PATCH_ADDRESS_SECOND)
		number = COMMAND_PATCH_START;
	if (gen == MT792X_GEN_CONNAC3 && address == PATCH_ADDRESS_CONNAC3)
		number = COMMAND_PATCH_START;

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_LEGACY, number, 0, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length_out = 12U;

	/* Succeeded: the open command is built. */
	return 0;
}

/*
 * Fills the identity of a download body.
 *
 * A body goes to the firmware download ring without any header, so only
 * the command is described.
 */
int
drv_mt792x_cmd_scatter_command(
	struct mt792x_mcu_command *command)
{
	/* Refuses a missing destination. */
	if (command == NULL)
		return EINVAL;

	/* Names the command: no header, no answer. */
	cmdfw_describe(command, MT792X_MCU_SCATTER, COMMAND_SCATTER, 0, 0, 0, MT792X_MCU_ANSWER_NONE);

	/* Succeeded: the identity is filled. */
	return 0;
}

/*
 * Builds the patch finish command.
 *
 * The payload is a "check CRC" byte of 0 and 3 reserved bytes; the answer
 * is a status byte.
 */
int
drv_mt792x_cmd_patch_finish_build(
	enum mt792x_gen gen,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, 4U);
	if (error != 0)
		return error;

	/* Writes the payload: no CRC check and 3 reserved bytes. */
	cmdfw_zero(out, 4U);

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_LEGACY, COMMAND_PATCH_FINISH, 0, 0, 0, MT792X_MCU_ANSWER_STATUS_BYTE);
	*length = 4U;

	/* Succeeded: the finish command is built. */
	return 0;
}

/*
 * Builds the firmware start command.
 *
 * The payload is the option word and then the override address.
 */
int
drv_mt792x_cmd_firmware_start_build(
	enum mt792x_gen gen,
	uint32_t override_address,
	uint32_t option,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, 8U);
	if (error != 0)
		return error;

	/* Writes the option word and the override address. */
	mt792x_le32_store(out, option);
	mt792x_le32_store(out + 4, override_address);

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_LEGACY, COMMAND_FIRMWARE_START, 0, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = 8U;

	/* Succeeded: the start command is built. */
	return 0;
}

/*
 * Builds the NIC capability query.
 *
 * Connac2 sends a command without payload; connac3 sends the unified
 * chip-configuration command asking for the NIC capability tag.
 */
int
drv_mt792x_cmd_nic_capability_build(
	enum mt792x_gen gen,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Connac2 asks with a bare "CE" command that has no payload. */
	if (gen == MT792X_GEN_CONNAC2) {
		cmdfw_describe(command, MT792X_MCU_CE, COMMAND_CE_NIC_CAPABILITY, 0, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
		*length = 0;

		/* Succeeded: the empty query is built. */
		return 0;
	}

	/* Refuses a destination that cannot hold the unified request. */
	error = cmdfw_check_room(capacity, CHIP_CONFIG_QUERY_BYTES);
	if (error != 0)
		return error;

	/* Writes 4 reserved bytes, the tag and the tag's own length. */
	cmdfw_zero(out, CHIP_CONFIG_QUERY_BYTES);
	mt792x_le16_store(out + 4, CHIP_CONFIG_TAG_NIC_CAPABILITY);
	mt792x_le16_store(out + 6, CHIP_CONFIG_TAG_LENGTH);

	/* Names the command: unified, sent without the generic acknowledgement. */
	cmdfw_describe(command, MT792X_MCU_UNI, COMMAND_UNI_CHIP_CONFIG, 0, 0, CHIP_CONFIG_OPTION, MT792X_MCU_ANSWER_PAYLOAD);
	*length = CHIP_CONFIG_QUERY_BYTES;

	/* Succeeded: the unified query is built. */
	return 0;
}

/*
 * Reads the NIC capability answer.
 *
 * Elements the firmware reports are copied to *caps and every other field
 * stays 0.  A short element ends the walk; what was read before it is kept.
 */
int
drv_mt792x_cmd_nic_capability_parse(
	enum mt792x_gen gen,
	const uint8_t *payload,
	size_t length,
	struct mt792x_nic_caps *caps)
{
	uint32_t type;
	uint32_t element_length;
	size_t position;
	size_t remaining;
	unsigned int count;
	unsigned int index;

	/* Refuses a missing argument or an unknown generation. */
	if (payload == NULL || caps == NULL)
		return EINVAL;
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Refuses an answer shorter than its header. */
	if (length < NIC_HEADER_BYTES)
		return EINVAL;

	/* Connac3 numbers its elements with 16-bit tags and lengths. */
	if (gen == MT792X_GEN_CONNAC3) {
		cmdfw_nic_walk_connac3(payload, length, caps);

		/* Succeeded: *caps holds what the firmware reported. */
		return 0;
	}

	/* Starts from "nothing reported" and reads the element count. */
	cmdfw_caps_clear(caps);
	count = mt792x_le16_load(payload);
	position = NIC_HEADER_BYTES;

	/* Walks the elements, stopping at the first one that does not fit. */
	for (index = 0; index < count; index++) {
		/* Stops when not even an element header is left. */
		remaining = length - position;
		if (remaining < NIC_ELEMENT_HEADER_BYTES)
			break;

		/* Reads the element's type and data length. */
		type = mt792x_le32_load(payload + position);
		element_length = mt792x_le32_load(payload + position + 4U);
		position += NIC_ELEMENT_HEADER_BYTES;

		/* Stops when the element's data runs past the answer. */
		remaining = length - position;
		if (element_length > remaining)
			break;

		/* Takes what this element says about the radio. */
		cmdfw_caps_read_element(caps, type, payload + position, element_length);
		position += element_length;
	}

	/* Succeeded: *caps holds what the firmware reported. */
	return 0;
}

/*
 * Builds the efuse buffer mode command.
 *
 * The payload tells the firmware to use the chip's own efuse as the
 * configuration source.
 */
int
drv_mt792x_cmd_efuse_mode_build(
	enum mt792x_gen gen,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Connac3 sends the unified form of the same setting. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = cmdfw_uni_efuse_mode(out, capacity, length, command);
		if (error != 0)
			return error;

		/* Succeeded: the unified command is built. */
		return 0;
	}

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, 4U);
	if (error != 0)
		return error;

	/* Writes the mode, the format and a zero 16-bit length. */
	cmdfw_zero(out, 4U);
	out[0] = EFUSE_MODE_CHIP;
	out[1] = EFUSE_FORMAT_WHOLE_IMAGE;

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_EXT, COMMAND_EXTENDED, EXTENDED_EFUSE_BUFFER_MODE, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = 4U;

	/* Succeeded: the buffer mode command is built. */
	return 0;
}

/*
 * Builds the command that switches the MAC of band 0 on or off.
 *
 * The payload is the enable byte, the band byte (0) and 2 reserved bytes.
 */
int
drv_mt792x_cmd_mac_enable_build(
	enum mt792x_gen gen,
	int enable,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a generation whose chip commands are not built. */
	if (gen != MT792X_GEN_CONNAC2)
		return ENOTSUP;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, MAC_ENABLE_BYTES);
	if (error != 0)
		return error;

	/* Writes the enable byte; the band byte and the padding stay 0. */
	cmdfw_zero(out, MAC_ENABLE_BYTES);
	if (enable != 0)
		out[0] = 1;

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_EXT, COMMAND_EXTENDED, EXTENDED_MAC_INIT_CONTROL, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = MAC_ENABLE_BYTES;

	/* Succeeded: the MAC enable command is built. */
	return 0;
}

/*
 * Builds the radio LED control command.
 *
 * The payload is the control value (MT792X_LED_*) and 3 reserved bytes.
 * The command drives the LED and does not switch the radio.  The firmware
 * does not answer.
 */
int
drv_mt792x_cmd_led_build(
	enum mt792x_gen gen,
	uint8_t control,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Refuses a generation whose chip commands are not built. */
	if (gen != MT792X_GEN_CONNAC2)
		return ENOTSUP;

	/* Refuses a control value the firmware has no meaning for. */
	if (control < MT792X_LED_CONTROL_ENABLE || control > MT792X_LED_OFF)
		return EINVAL;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, LED_CONTROL_BYTES);
	if (error != 0)
		return error;

	/* Writes the control value and 3 reserved bytes. */
	cmdfw_zero(out, LED_CONTROL_BYTES);
	out[0] = control;

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_EXT, COMMAND_EXTENDED, EXTENDED_LED_CONTROL, 0, 0, MT792X_MCU_ANSWER_NONE);
	*length = LED_CONTROL_BYTES;

	/* Succeeded: the LED command is built. */
	return 0;
}

/*
 * Builds the command that reads one efuse block.
 *
 * The block is the 16-byte block that holds offset.  The request has the
 * same layout as the answer, with only the block address filled in.
 */
int
drv_mt792x_cmd_efuse_read_build(
	enum mt792x_gen gen,
	uint32_t offset,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	uint32_t block;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Connac3 sends the unified form of the same query. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = cmdfw_uni_efuse_read(offset, out, capacity, length, command);
		if (error != 0)
			return error;

		/* Succeeded: the unified command is built. */
		return 0;
	}

	/* Refuses a destination that cannot hold the request. */
	error = cmdfw_check_room(capacity, EFUSE_ACCESS_BYTES);
	if (error != 0)
		return error;

	/* Rounds the offset down to the start of its block. */
	block = offset - (offset % EFUSE_BLOCK_BYTES);

	/* Writes the block address; the valid word and the data stay 0. */
	cmdfw_zero(out, EFUSE_ACCESS_BYTES);
	mt792x_le32_store(out, block);

	/* Names the command: an extended query whose answer carries the block. */
	cmdfw_describe(command, MT792X_MCU_EXT, COMMAND_EXTENDED, EXTENDED_EFUSE_ACCESS, 1, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = EFUSE_ACCESS_BYTES;

	/* Succeeded: the read command is built. */
	return 0;
}

/*
 * Picks one byte out of an efuse read answer.
 *
 * The answer must be for the block that holds offset.
 */
int
drv_mt792x_cmd_efuse_read_parse(
	enum mt792x_gen gen,
	uint32_t offset,
	const uint8_t *payload,
	size_t length,
	uint8_t *value)
{
	uint32_t block;
	uint32_t answered;

	/* Refuses a missing argument or an unknown generation. */
	if (payload == NULL || value == NULL)
		return EINVAL;
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Connac3 answers with a longer layout whose block address is not compared. */
	if (gen == MT792X_GEN_CONNAC3) {
		if (length < EFUSE3_ANSWER_MIN_BYTES)
			return EINVAL;

		*value = payload[EFUSE3_DATA_OFFSET + (offset % EFUSE_BLOCK_BYTES)];

		/* Succeeded: *value holds the efuse byte. */
		return 0;
	}

	/* Refuses an answer too short to hold a whole block. */
	if (length < EFUSE_ACCESS_BYTES)
		return EINVAL;

	/* Refuses an answer for another block. */
	block = offset - (offset % EFUSE_BLOCK_BYTES);
	answered = mt792x_le32_load(payload);
	if (answered != block)
		return EINVAL;

	/* Picks the byte at the offset's place in the block. */
	*value = payload[EFUSE_DATA_OFFSET + (offset % EFUSE_BLOCK_BYTES)];

	/* Succeeded: *value holds the efuse byte. */
	return 0;
}

/*
 * Builds the RTS threshold command for band 0.
 *
 * The payload is the protection index, the band, 2 reserved bytes, the
 * length threshold in bytes and the packet threshold.
 */
int
drv_mt792x_cmd_rts_threshold_build(
	enum mt792x_gen gen,
	uint32_t bytes,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Connac3 sends the unified form of the same setting. */
	if (gen == MT792X_GEN_CONNAC3) {
		error = cmdfw_uni_rts_threshold(bytes, out, capacity, length, command);
		if (error != 0)
			return error;

		/* Succeeded: the unified command is built. */
		return 0;
	}

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, RTS_THRESHOLD_BYTES);
	if (error != 0)
		return error;

	/* Writes the protection index, band 0, the length and packet thresholds. */
	cmdfw_zero(out, RTS_THRESHOLD_BYTES);
	out[0] = RTS_PROTECTION_INDEX;
	mt792x_le32_store(out + 4, bytes);
	mt792x_le32_store(out + 8, (uint32_t)RTS_PACKET_THRESHOLD);

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_EXT, COMMAND_EXTENDED, EXTENDED_PROTECT_CONTROL, 0, 0, MT792X_MCU_ANSWER_NONE);
	*length = RTS_THRESHOLD_BYTES;

	/* Succeeded: the RTS command is built. */
	return 0;
}

/* Refuses a missing pointer and a generation value that names no generation. */
static int
cmdfw_check_arguments(
	enum mt792x_gen gen,
	const uint8_t *out,
	const size_t *length,
	const struct mt792x_mcu_command *command)
{
	/* A builder needs its destination, its length and its identity. */
	if (out == NULL || length == NULL || command == NULL)
		return EINVAL;

	/* Only the two generations of the family exist. */
	if (gen != MT792X_GEN_CONNAC2 && gen != MT792X_GEN_CONNAC3)
		return EINVAL;

	/* Succeeded: the arguments are usable. */
	return 0;
}

/* Refuses a destination that is smaller than the payload. */
static int
cmdfw_check_room(
	size_t capacity,
	size_t needed)
{
	/* A payload that does not fit is not written at all. */
	if (capacity < needed)
		return ENOBUFS;

	/* Succeeded: the payload fits. */
	return 0;
}

/* Fills every field of a command identity. */
static void
cmdfw_describe(
	struct mt792x_mcu_command *command,
	enum mt792x_mcu_kind kind,
	uint16_t id,
	uint8_t ext_id,
	uint8_t query,
	uint8_t option,
	enum mt792x_mcu_answer answer)
{
	/* Names the command. */
	command->kind = kind;
	command->id = id;
	command->ext_id = ext_id;
	command->query = query;
	command->option = option;

	/* Clears the padding so a copy compares equal byte for byte. */
	command->reserved[0] = 0;
	command->reserved[1] = 0;
	command->reserved[2] = 0;

	/* Says how the answer is read. */
	command->answer = answer;
}

/* Clears a byte range. */
static void
cmdfw_zero(
	uint8_t *bytes,
	size_t length)
{
	size_t index;

	/* Clears every byte. */
	for (index = 0; index < length; index++)
		bytes[index] = 0;
}

/* Sets every capability to "not reported". */
static void
cmdfw_caps_clear(
	struct mt792x_nic_caps *caps)
{
	unsigned int index;

	/* Clears the MAC address. */
	for (index = 0; index < 6U; index++)
		caps->mac_address[index] = 0;

	/* Clears the flags and counts. */
	caps->has_mac_address = 0;
	caps->has_2ghz = 0;
	caps->has_5ghz = 0;
	caps->has_6ghz = 0;
	caps->tx_streams = 0;
	caps->rx_streams = 0;
	caps->has_160mhz = 0;
	caps->has_he = 0;
	caps->reserved[0] = 0;
	caps->reserved[1] = 0;
	caps->chip_capabilities = 0;
}

/*
 * Takes one NIC capability element into *caps.
 *
 * An element shorter than the fields it should carry, and an element of an
 * unknown type, change nothing.  The 160 MHz capability is left unreported
 * because the answer's maximum bandwidth value has no confirmed meaning.
 */
static void
cmdfw_caps_read_element(
	struct mt792x_nic_caps *caps,
	uint32_t type,
	const uint8_t *data,
	uint32_t length)
{
	unsigned int index;
	uint32_t low;
	uint32_t high;
	uint8_t streams;

	/* Picks the fields the element type carries. */
	switch (type) {
	case NIC_ELEMENT_MAC_ADDRESS:
		/* Takes the 6-byte MAC address. */
		if (length < 6U)
			break;
		for (index = 0; index < 6U; index++)
			caps->mac_address[index] = data[index];
		caps->has_mac_address = 1;
		break;
	case NIC_ELEMENT_6GHZ:
		/* Takes the 6 GHz flag, which is one byte. */
		if (length < 1U)
			break;
		if (data[0] != 0)
			caps->has_6ghz = 1;
		break;
	case NIC_ELEMENT_PHY:
		/* Refuses a PHY element shorter than its 12 fields. */
		if (length < NIC_PHY_BYTES)
			break;

		/* Takes the bands from the hardware path bits. */
		if ((data[NIC_PHY_PATHS] & NIC_PATH_2GHZ) != 0)
			caps->has_2ghz = 1;
		if ((data[NIC_PHY_PATHS] & NIC_PATH_5GHZ) != 0)
			caps->has_5ghz = 1;

		/* Takes the stream count when it is a plausible 1..4. */
		streams = data[NIC_PHY_STREAMS];
		if (streams >= 1U && streams <= NIC_STREAMS_MAX) {
			caps->tx_streams = streams;
			caps->rx_streams = streams;
		}

		/* Takes the HE flag. */
		if (data[NIC_PHY_HE] != 0)
			caps->has_he = 1;
		break;
	case NIC_ELEMENT_CHIP_CAPABILITY:
		/* Takes the 64-bit chip capability word, little endian. */
		if (length < 8U)
			break;
		low = mt792x_le32_load(data);
		high = mt792x_le32_load(data + 4);
		caps->chip_capabilities = ((uint64_t)high << 32) | (uint64_t)low;
		break;
	default:
		break;
	}
}

/*
 * Builds a chip configuration text command (connac3 only).
 *
 * The text is copied up to its NUL; the rest of the 320 data bytes is 0.
 * The length is counted here, never past the longest accepted text.
 */
int
drv_mt792x_cmd_chip_config_build(
	enum mt792x_gen gen,
	const char *text,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	size_t count;
	size_t index;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;
	if (text == NULL)
		return EINVAL;

	/* Connac2 has no such command. */
	if (gen != MT792X_GEN_CONNAC3)
		return ENOTSUP;

	/* Counts the text up to its NUL or the limit, without reading past the limit. */
	count = 0;
	while (count < MT792X_CHIP_CONFIG_TEXT_MAX && text[count] != '\0')
		count++;

	/* Refuses an empty text and one that fills the limit. */
	if (count == 0U)
		return EINVAL;
	if (count >= MT792X_CHIP_CONFIG_TEXT_MAX)
		return EINVAL;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, CHIP_CONFIG_TEXT_BYTES);
	if (error != 0)
		return error;

	/* Writes the tag and the data size; the rest stays 0. */
	cmdfw_uni_head(out, CHIP_CONFIG_TEXT_BYTES, CHIP_CONFIG_TAG_TEXT, CHIP_CONFIG_TEXT_TAG_LENGTH);
	mt792x_le16_store(out + CHIP_CONFIG_TEXT_SIZE_OFFSET, (uint16_t)(count + 1U));

	/* Copies the text, without its NUL, behind the configuration header. */
	for (index = 0; index < count; index++)
		out[CHIP_CONFIG_TEXT_DATA_OFFSET + index] = (uint8_t)text[index];

	/* Names the command: unified, sent without the generic acknowledgement. */
	cmdfw_describe(command, MT792X_MCU_UNI, COMMAND_UNI_CHIP_CONFIG, 0, 0, CHIP_CONFIG_OPTION, MT792X_MCU_ANSWER_NONE);
	*length = CHIP_CONFIG_TEXT_BYTES;

	/* Succeeded: the text command is built. */
	return 0;
}

/*
 * Builds the dual-band mode command (connac3 only).
 *
 * The header's bytes 2..3 hold the tag count, which the reference's tag helper
 * leaves there.
 */
int
drv_mt792x_cmd_dbdc_build(
	enum mt792x_gen gen,
	int enable,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Connac2 has no such command. */
	if (gen != MT792X_GEN_CONNAC3)
		return ENOTSUP;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, DBDC_BYTES);
	if (error != 0)
		return error;

	/* Writes the tag count, the tag (0) and the enable byte; band and padding stay 0. */
	cmdfw_uni_head(out, DBDC_BYTES, 0U, DBDC_TAG_LENGTH);
	mt792x_le16_store(out + 2, DBDC_TLV_COUNT);
	if (enable != 0)
		out[8] = 1;

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_UNI, COMMAND_UNI_SET_DBDC_PARMS, 0, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = DBDC_BYTES;

	/* Succeeded: the dual-band command is built. */
	return 0;
}

/*
 * Builds the firmware log control command (connac3 only).
 *
 * The payload is 4 reserved bytes, the log tag (0), its length, the control
 * byte, the interval (0) and 2 reserved bytes.
 */
int
drv_mt792x_cmd_fw_log_build(
	enum mt792x_gen gen,
	int enable,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a missing pointer or an unknown generation. */
	error = cmdfw_check_arguments(gen, out, length, command);
	if (error != 0)
		return error;

	/* Connac2 has no such command. */
	if (gen != MT792X_GEN_CONNAC3)
		return ENOTSUP;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, FW_LOG_BYTES);
	if (error != 0)
		return error;

	/* Writes the tag and the control byte; the interval and padding stay 0. */
	cmdfw_uni_head(out, FW_LOG_BYTES, 0U, FW_LOG_TAG_LENGTH);
	if (enable != 0)
		out[8] = 1;

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_UNI, COMMAND_UNI_WSYS_CONFIG, 0, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = FW_LOG_BYTES;

	/* Succeeded: the log command is built. */
	return 0;
}

/*
 * Clears a unified payload and writes its tag header.
 *
 * The 4 bytes before the tag are reserved; the tag and its length follow.
 */
static void
cmdfw_uni_head(
	uint8_t *out,
	size_t length,
	uint16_t tag,
	uint16_t tag_length)
{
	/* Clears the payload, then names the tag and its length. */
	cmdfw_zero(out, length);
	mt792x_le16_store(out + 4, tag);
	mt792x_le16_store(out + 6, tag_length);
}

/* Builds the unified efuse buffer mode setting of connac3. */
static int
cmdfw_uni_efuse_mode(
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, EFUSE3_MODE_BYTES);
	if (error != 0)
		return error;

	/* Writes the tag, the mode and the format; the length stays 0. */
	cmdfw_uni_head(out, EFUSE3_MODE_BYTES, EFUSE3_TAG_BUFFER_MODE, EFUSE3_MODE_TAG_LENGTH);
	out[8] = EFUSE_MODE_CHIP;
	out[9] = EFUSE_FORMAT_WHOLE_IMAGE;

	/* Names the command and its answer kind. */
	cmdfw_describe(command, MT792X_MCU_UNI, COMMAND_UNI_EFUSE_CTRL, 0, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = EFUSE3_MODE_BYTES;

	/* Succeeded: the buffer mode command is built. */
	return 0;
}

/* Builds the unified efuse block query of connac3. */
static int
cmdfw_uni_efuse_read(
	uint32_t offset,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;
	uint32_t block;

	/* Refuses a destination that cannot hold the request. */
	error = cmdfw_check_room(capacity, EFUSE3_REQUEST_BYTES);
	if (error != 0)
		return error;

	/* Writes the tag and the block address; the valid word and the data stay 0. */
	block = offset - (offset % EFUSE_BLOCK_BYTES);
	cmdfw_uni_head(out, EFUSE3_REQUEST_BYTES, EFUSE3_TAG_ACCESS, EFUSE3_REQUEST_TAG_LENGTH);
	mt792x_le32_store(out + 8, block);

	/* Names the command: a unified query whose answer carries the block. */
	cmdfw_describe(command, MT792X_MCU_UNI, COMMAND_UNI_EFUSE_CTRL, 0, 1, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = EFUSE3_REQUEST_BYTES;

	/* Succeeded: the read command is built. */
	return 0;
}

/* Builds the unified RTS threshold setting of connac3. */
static int
cmdfw_uni_rts_threshold(
	uint32_t bytes,
	uint8_t *out,
	size_t capacity,
	size_t *length,
	struct mt792x_mcu_command *command)
{
	int error;

	/* Refuses a destination that cannot hold the payload. */
	error = cmdfw_check_room(capacity, BAND3_RTS_BYTES);
	if (error != 0)
		return error;

	/* Writes band 0, the tag, the length threshold and the packet threshold. */
	cmdfw_uni_head(out, BAND3_RTS_BYTES, BAND3_TAG_RTS_THRESHOLD, BAND3_RTS_TAG_LENGTH);
	mt792x_le32_store(out + 8, bytes);
	mt792x_le32_store(out + 12, (uint32_t)RTS_PACKET_THRESHOLD);

	/* Names the command and its answer kind (the answer is matched by sequence only). */
	cmdfw_describe(command, MT792X_MCU_UNI, COMMAND_UNI_BAND_CONFIG, 0, 0, 0, MT792X_MCU_ANSWER_PAYLOAD);
	*length = BAND3_RTS_BYTES;

	/* Succeeded: the RTS command is built. */
	return 0;
}

/*
 * Reads the elements of a connac3 NIC capability answer.
 *
 * An element whose length is below its header or runs past the answer ends
 * the walk; what was read before it is kept.  A PHY element shorter than its
 * 13 fields is not read.
 */
static void
cmdfw_nic_walk_connac3(
	const uint8_t *payload,
	size_t length,
	struct mt792x_nic_caps *caps)
{
	size_t position;
	size_t remaining;
	uint32_t tag;
	uint32_t element_length;
	uint32_t data_length;
	unsigned int count;
	unsigned int index;

	/* Starts from "nothing reported" and reads the element count. */
	cmdfw_caps_clear(caps);
	count = mt792x_le16_load(payload);
	position = NIC_HEADER_BYTES;

	/* Walks the elements. */
	for (index = 0; index < count; index++) {
		/* Stops when not even an element header is left. */
		remaining = length - position;
		if (remaining < NIC3_ELEMENT_HEADER_BYTES)
			break;

		/* Reads the tag and the length, which counts the header. */
		tag = mt792x_le16_load(payload + position);
		element_length = mt792x_le16_load(payload + position + 2U);

		/* Stops at a length too small for its header or past the answer. */
		if (element_length < NIC3_ELEMENT_HEADER_BYTES)
			break;
		if (element_length > remaining)
			break;

		/* Leaves a PHY element too short for its 13 fields unread. */
		data_length = element_length - NIC3_ELEMENT_HEADER_BYTES;
		if (tag == NIC_ELEMENT_PHY && data_length < NIC3_PHY_BYTES) {
			position += element_length;
			continue;
		}

		/* Takes what the element says about the radio. */
		cmdfw_caps_read_element(caps, tag, payload + position + NIC3_ELEMENT_HEADER_BYTES, data_length);
		position += element_length;
	}
}

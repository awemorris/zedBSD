/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MT792x commands of the firmware download stage and of the chip as a whole.
 *
 * Each builder writes one command's payload into the caller's buffer and
 * fills the command's identity; mt792x-mcu adds the headers.  The payload
 * layouts are the firmware's ABI and are cited per block in the .c file.
 * Builders of a generation not brought up yet return ENOTSUP.  A builder
 * whose comment says "connac3: no such command" returns ENOTSUP for
 * connac3 permanently: that generation's firmware has no equivalent, and
 * the caller skips the step (it is not an error).  Pure.
 *
 * Common contract of every drv_mt792x_cmd_*_build() function:
 *   out/capacity: destination; *length: payload bytes written;
 *   *command: kind, id, ext_id, query, option and answer kind.
 *   Returns 0; EINVAL for a NULL pointer or an input outside its range;
 *   ENOBUFS when capacity is too small (nothing written); ENOTSUP for a
 *   generation the command is not built for.
 *
 * An answer kind of NONE means only that the driver does not wait for an
 * answer.  The firmware may still send one: it acknowledges every EXT
 * command (the command header asks for it), and the transport drops such an
 * answer because the command's sequence number stays parked
 * (mt792x-hw.h, sequence numbers).
 *
 * Connac3 answers: the firmware answers every unified command whose option
 * asks for an acknowledgement.  The driver reads the echoed command number
 * and status (answer kind UNI_STATUS) only for the device information, BSS
 * information and station record commands (mt792x-cmdbss.h); a connac3
 * builder of any other unified set command reports answer kind PAYLOAD, so
 * the answer is matched by its sequence number alone and its status is not
 * read (see drv_mt792x_cmd_rts_threshold_build() for the source).
 */

#ifndef KERN_DRIVERS_MT792X_CMDFW_H
#define KERN_DRIVERS_MT792X_CMDFW_H

#include <stddef.h>
#include <stdint.h>

#include "mt792x-caps.h"
#include "mt792x-devices.h"
#include "mt792x-mcu.h"

/*
 * The patch lock answers (status byte): refused, the patch is already in
 * the chip (skip the patch and do not give the lock back), taken, given
 * back.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (patch semaphore answer enum).
 */
#define MT792X_PATCH_LOCK_REFUSED 0U
#define MT792X_PATCH_LOCK_LOADED 1U
#define MT792X_PATCH_LOCK_TAKEN 2U
#define MT792X_PATCH_LOCK_GIVEN_BACK 3U

/*
 * The firmware start option bit that makes the firmware start at the given
 * address (a RAM region carried the override feature bit).
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.h (FW_START_OVERRIDE).
 */
#define MT792X_FW_START_USE_ADDRESS 0x01U

/*
 * The efuse byte that holds the module's hardware type, whose bit 0 says
 * which CLC power tables apply.
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mt7921.h (MT_EE_HW_TYPE).
 */
#define MT792X_EFUSE_HW_TYPE 0x55bU

/*
 * The connac3 efuse byte of the module's hardware type, whose bits 1:0 say
 * which CLC power tables apply (drv_mt792x_fwfile_clc3_table_applies()).
 *
 * Value referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mt7925.h (MT_EE_HW_TYPE, MT_EE_HW_TYPE_ENCAP).
 */
#define MT792X_EFUSE_HW_TYPE_CONNAC3 0xa71U

/* The longest text drv_mt792x_cmd_chip_config_build() sends, with its NUL. */
#define MT792X_CHIP_CONFIG_TEXT_MAX 64U

/* The radio LED controls: enable LED control, LED on, LED off. */
#define MT792X_LED_CONTROL_ENABLE 1U
#define MT792X_LED_ON 2U
#define MT792X_LED_OFF 3U

/*
 * Power control: power_mode 1, no answer.  The firmware download commands
 * below (power control, patch lock, download open, scatter, patch finish,
 * firmware start) have the same payload on both generations; only the
 * descriptor and header differ, which mt792x-mcu writes.
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt792x_core.c (mt792x_load_firmware) and mt7925/mcu.c
 * (mt7925_mcu_fill_message).
 */
int drv_mt792x_cmd_power_on_build(enum mt792x_gen gen, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/* Patch lock: take (take = 1) or give back (0); status-byte answer. */
int drv_mt792x_cmd_patch_lock_build(enum mt792x_gen gen, int take,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Opens the download of one section or region at address, length bytes,
 * mode word (drv_mt792x_fwfile_*_mode()).  The command is PATCH_START when
 * address is one of the generation's patch addresses (connac2 0x200000 and
 * 0x900000; connac3 also 0xe0002800) and TARGET_ADDRESS otherwise: the
 * rule of drv_mt792x_fwfile_download_start(), which this builder applies
 * itself from gen and address (it does not call that function).  Answer:
 * payload (the reference driver checks only that one arrives).
 */
int drv_mt792x_cmd_download_open_build(enum mt792x_gen gen, uint32_t address,
	uint32_t length, uint32_t mode, uint8_t *out, size_t capacity,
	size_t *length_out, struct mt792x_mcu_command *command);

/*
 * The identity of a download body (scatter): fills *command only; the body
 * bytes are the firmware's, sent in pieces of at most MT792X_SCATTER_MAX.
 */
#define MT792X_SCATTER_MAX 4096U
int drv_mt792x_cmd_scatter_command(struct mt792x_mcu_command *command);

/* Patch finish (check_crc 0); status-byte answer. */
int drv_mt792x_cmd_patch_finish_build(enum mt792x_gen gen, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/* Firmware start with override address and option bits; payload answer. */
int drv_mt792x_cmd_firmware_start_build(enum mt792x_gen gen,
	uint32_t override_address, uint32_t option, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/*
 * The NIC capability query (connac2: CE GET_NIC_CAPAB with no payload;
 * connac3: unified CHIP_CONFIG, tag NIC capability).  Payload answer.
 */
int drv_mt792x_cmd_nic_capability_build(enum mt792x_gen gen, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/*
 * Parses the NIC capability answer payload.
 *
 * Connac2: a header {u16 element count, 2 reserved} then elements
 * {le32 type, le32 length, data}; a short element ends the walk.  Connac3:
 * the same header, then elements {le16 tag, le16 length, data} whose
 * length counts the 4-byte element header too (an element whose length is
 * below 4 or past the payload ends the walk); its PHY element is {ht, vht,
 * 5g, max_bw, nss, dbdc, tx_ldpc, rx_ldpc, tx_stbc, rx_stbc, hw_path, he,
 * eht} (one byte each), streams from nss and bands from hw_path bits 0 and
 * 1 as on connac2, has_he from he, has_160mhz 0 (as connac2).  The type
 * numbers are the same on both.  The 6 GHz, MAC address, PHY and chip
 * capability elements are read; the others are skipped.  Returns 0 with
 * *caps written (unreported fields 0); EINVAL for NULL or a payload shorter
 * than the header.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_get_nic_capability, mt7925_mcu_parse_phy_cap)
 * and mt76_connac_mcu.h (MT_NIC_CAP_*).
 */
int drv_mt792x_cmd_nic_capability_parse(enum mt792x_gen gen,
	const uint8_t *payload, size_t length, struct mt792x_nic_caps *caps);

/*
 * EFUSE buffer mode: use the chip's efuse (no host EEPROM).  Payload answer.
 * Connac3: unified EFUSE_CTRL with the buffer-mode tag {mode efuse,
 * format whole, length 0}.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_set_eeprom).
 */
int drv_mt792x_cmd_efuse_mode_build(enum mt792x_gen gen, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/*
 * The MAC of band 0 on or off (connac2: EXT MAC_INIT_CTRL).  Payload answer.
 * Connac3: no such command (the reference driver enables nothing here).
 */
int drv_mt792x_cmd_mac_enable_build(enum mt792x_gen gen, int enable,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * The radio LED control (connac2: EXT ID_RADIO_ON_OFF_CTRL with one of the
 * MT792X_LED_* values; it does not switch the radio).  Open sends
 * CONTROL_ENABLE then ON, close sends OFF.  Answer kind NONE (the
 * firmware's acknowledgement of this EXT command is dropped by its parked
 * sequence number, see above).  Connac3: no such command.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7921/mt7921.h (EXT_CMD_RADIO_*) and mt7921/mcu.c
 * (mt7921_mcu_radio_led_ctrl).
 */
int drv_mt792x_cmd_led_build(enum mt792x_gen gen, uint8_t control,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Reads one efuse block (connac2: EXT EFUSE_ACCESS query of the 16-byte
 * block holding offset; connac3: unified EFUSE_CTRL query, access tag,
 * {le32 block address, le32 valid 0, 16 data bytes 0}).  Payload answer.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_read_eeprom).
 */
int drv_mt792x_cmd_efuse_read_build(enum mt792x_gen gen, uint32_t offset,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Picks the byte at offset from an efuse read answer payload.  Connac3:
 * the answer is {4 reserved, le16 tag, le16 length, le32 version, le32
 * address, le32 valid, le32 size, le32 magic, le32 type, 16 reserved, 32
 * data bytes}; the byte is data[offset % 16] (the block address is not
 * compared: the reference driver does not, and whether the firmware echoes
 * it is unverified).  Returns 0 with *value; EINVAL for NULL, a short
 * payload or (connac2) an answer for another block.
 */
int drv_mt792x_cmd_efuse_read_parse(enum mt792x_gen gen, uint32_t offset,
	const uint8_t *payload, size_t length, uint8_t *value);

/*
 * The RTS threshold of band 0 in bytes (connac2: EXT PROTECT_CTRL).  Answer
 * kind NONE: the driver does not wait, although the reference driver waits
 * for the firmware's acknowledgement of this EXT command; that answer
 * arrives with the command's sequence number and the transport drops it
 * (see above).
 *
 * Connac3: unified BAND_CONFIG, RTS-threshold tag, band index 0, the length
 * threshold bytes and a packet threshold of 2; answer kind PAYLOAD (see
 * the head of this file; the reference driver waits for the answer and,
 * as for every unified command other than device information, BSS
 * information, station record, offload and suspend, reads neither the
 * echoed command number nor the status).
 *
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_set_rts_thresh,
 * mt76_connac2_mcu_fill_message) and mt7925/mcu.c
 * (mt7925_mcu_set_rts_thresh, mt7925_mcu_parse_response).
 */
int drv_mt792x_cmd_rts_threshold_build(enum mt792x_gen gen, uint32_t bytes,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * A chip configuration text command (connac3 only: unified CHIP_CONFIG,
 * chip-configuration tag, {le16 id 0, type 0, response type 0, le16 data
 * size = strlen(text) + 1, 2 reserved, 320 data bytes holding text and its
 * NUL}).  Used for "KeepFullPwr 1" (the firmware's deep sleep off) and the
 * two thermal protection lines.  Option 0x06 (no acknowledgement, as the
 * reference driver sends it) and answer kind NONE.  EINVAL for NULL, an
 * empty text or one of MT792X_CHIP_CONFIG_TEXT_MAX bytes or more;
 * connac2: ENOTSUP.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_chip_config, mt7925_mcu_set_deep_sleep,
 * mt7925_mcu_set_thermal_protect) and mt76_connac_mcu.h
 * (struct mt76_connac_config).
 */
int drv_mt792x_cmd_chip_config_build(enum mt792x_gen gen, const char *text,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Turns the dual-band concurrent mode on or off (connac3 only: unified
 * SET_DBDC_PARMS, a 4-byte header whose bytes 2..3 hold the TLV count
 * (le16 1, as the reference's TLV helper leaves it), then the MBMC setting
 * tag {enable, band 0, 2 pad}); answer kind PAYLOAD.  Sent once after the
 * MAC setup on a chip whose row has band_mode MT792X_BAND_DBDC.  Connac2:
 * ENOTSUP.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_set_dbdc), mt7925/mcu.h (struct
 * mbmc_set_req, struct mbmc_conf_tlv, UNI_MBMC_SETTING) and
 * mt76_connac_mcu.c (mt76_connac_mcu_add_nested_tlv).
 */
int drv_mt792x_cmd_dbdc_build(enum mt792x_gen gen, int enable, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/*
 * Tells the firmware whether to send its log to the host (connac3 only:
 * unified WSYS_CONFIG, {4 reserved} then the firmware-log tag {control =
 * enable ? 1 : 0, interval 0, 2 reserved}); answer kind PAYLOAD.  The
 * driver sends enable 0 once per firmware start, after the capability and
 * efuse queries, so that the firmware does not fill the event ring with
 * its log.
 * Connac2: ENOTSUP.
 *
 * Values referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt7925/mcu.c (mt7925_mcu_fw_log_2_host), mt7925/mcu.h
 * (UNI_WSYS_CONFIG_FW_LOG_CTRL) and mt76_connac_mcu.h
 * (MCU_UNI_CMD_WSYS_CONFIG).
 */
int drv_mt792x_cmd_fw_log_build(enum mt792x_gen gen, int enable,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

#endif

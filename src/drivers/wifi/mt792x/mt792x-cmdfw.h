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
 * Builders of a generation not brought up yet return ENOTSUP.  Pure.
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

/* The radio LED controls: enable LED control, LED on, LED off. */
#define MT792X_LED_CONTROL_ENABLE 1U
#define MT792X_LED_ON 2U
#define MT792X_LED_OFF 3U

/* Power control: power_mode 1, no answer. */
int drv_mt792x_cmd_power_on_build(enum mt792x_gen gen, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/* Patch lock: take (take = 1) or give back (0); status-byte answer. */
int drv_mt792x_cmd_patch_lock_build(enum mt792x_gen gen, int take,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Opens the download of one section or region at address, length bytes,
 * mode word (drv_mt792x_fwfile_*_mode()).  The command is PATCH_START when
 * address is one of the patch addresses (0x200000, 0x900000) and
 * TARGET_ADDRESS otherwise: the connac2 rule of
 * drv_mt792x_fwfile_download_start(), which this builder applies itself
 * from address (it does not call that function).  Connac3 is not built
 * here (ENOTSUP).  Answer: payload (the reference driver checks only that
 * one arrives).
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
 * {le32 type, le32 length, data}; a short element ends the walk.  The 6 GHz,
 * MAC address, PHY and chip capability elements are read; the
 * others are skipped.  Returns 0 with *caps written (unreported fields 0);
 * EINVAL for NULL or a payload shorter than the header.
 */
int drv_mt792x_cmd_nic_capability_parse(enum mt792x_gen gen,
	const uint8_t *payload, size_t length, struct mt792x_nic_caps *caps);

/* EFUSE buffer mode: use the chip's efuse (no host EEPROM).  Payload answer. */
int drv_mt792x_cmd_efuse_mode_build(enum mt792x_gen gen, uint8_t *out,
	size_t capacity, size_t *length, struct mt792x_mcu_command *command);

/* The MAC of band 0 on or off (connac2: EXT MAC_INIT_CTRL).  Payload answer. */
int drv_mt792x_cmd_mac_enable_build(enum mt792x_gen gen, int enable,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * The radio LED control (connac2: EXT ID_RADIO_ON_OFF_CTRL with one of the
 * MT792X_LED_* values; it does not switch the radio).  Open sends
 * CONTROL_ENABLE then ON, close sends OFF.  Answer kind NONE (the
 * firmware's acknowledgement of this EXT command is dropped by its parked
 * sequence number, see above).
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
 * block holding offset).  Payload answer.
 */
int drv_mt792x_cmd_efuse_read_build(enum mt792x_gen gen, uint32_t offset,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

/*
 * Picks the byte at offset from an efuse read answer payload.  Returns 0
 * with *value; EINVAL for NULL, a short payload or an answer for another
 * block.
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
 * Procedure referenced: Linux 7.2 drivers/net/wireless/mediatek/mt76/
 * mt76_connac_mcu.c (mt76_connac_mcu_set_rts_thresh,
 * mt76_connac2_mcu_fill_message).
 */
int drv_mt792x_cmd_rts_threshold_build(enum mt792x_gen gen, uint32_t bytes,
	uint8_t *out, size_t capacity, size_t *length,
	struct mt792x_mcu_command *command);

#endif

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registers of the CS42L43 codec that identify it and describe the
 * firmware of its processor.
 *
 * Every address is a 32-bit SoundWire register address; a value is carried
 * as a 32-bit little-endian word.  The file holds constants only.
 *
 * Value(s) referenced: Linux 7.1 include/linux/mfd/cs42l43-regs.h
 * (CS42L43_DEVID, CS42L43_DEVID_VAL, CS42L43B_DEVID_VAL, CS42L43_REVID,
 * CS42L43_RELID, CS42L43_OTP_REVISION_ID, CS42L43_MCU_SW_REV,
 * CS42L43_BOOT_STATUS, CS42L43_BOOT_CONTROL, CS42L43_LOCK_HW_STS_MASK,
 * CS42L43_OSC_DIV_SEL, CS42L43_OSC_DIV2_EN_MASK and the CS42L43_FW_*_REV and
 * CS42L43_BIOS_*_REV field masks) and Linux 7.1 drivers/mfd/cs42l43.c
 * (CS42L43_MCU_ROM_REV, CS42L43_MCU_ROM_BIOS_REV,
 * CS42L43_MCU_SHADOW_REGS_REQUIRED_REV, CS42L43_BIOS_SHADOW_REGS_REQUIRED_REV
 * and the packing of the two revisions in cs42l43_mcu_update_step).
 */

#ifndef CS42L43_REGS_H
#define CS42L43_REGS_H

#include <stdint.h>

/* The identification registers. */
#define CS42L43_REG_DEVID		0x00003000U
#define CS42L43_REG_REVID		0x00003004U
#define CS42L43_REG_RELID		0x0000300CU
#define CS42L43_REG_OTP_REVISION_ID	0x0000B02CU

/* The device id of the supported part and of the variant that is not. */
#define CS42L43_DEVID_VALUE		0x00042A43U
#define CS42L43B_DEVID_VALUE		0x0042A43BU

/*
 * The oscillator divider select: the hardware requires it to be 1 before any
 * SoundWire read while the clock is not running.
 */
#define CS42L43_REG_OSC_DIV_SEL		0x00007068U
#define CS42L43_OSC_DIV2_EN		0x00000001U

/* The processor's firmware state. */
#define CS42L43_REG_MCU_SW_REV		0x00114000U
#define CS42L43_REG_BOOT_STATUS		0x0011401CU
#define CS42L43_REG_BOOT_CONTROL	0x00101000U
#define CS42L43_BOOT_CONTROL_HW_LOCK	0x00000002U

/*
 * The fields of the revision word: the firmware's major (bits 3:0), minor
 * (bits 7:4) and subminor (bits 15:8) numbers and the BIOS's major (bits
 * 19:16), minor (bits 23:20) and subminor (bits 31:24) numbers.
 */
#define CS42L43_FW_MAJOR_MASK		0x0000000FU
#define CS42L43_FW_MINOR_MASK		0x000000F0U
#define CS42L43_FW_SUBMINOR_MASK	0x0000FF00U
#define CS42L43_BIOS_MAJOR_MASK		0x000F0000U
#define CS42L43_BIOS_MINOR_MASK		0x00F00000U
#define CS42L43_BIOS_SUBMINOR_MASK	0xFF000000U

/*
 * The revisions of the processor's ROM, which a patched processor differs
 * from, and the revisions from which the shadow registers are required.
 */
#define CS42L43_MCU_ROM_REV		0x2001U
#define CS42L43_MCU_ROM_BIOS_REV	0x0000U
#define CS42L43_MCU_SHADOW_REV		0x2200U
#define CS42L43_BIOS_SHADOW_REV		0x1002U

#endif

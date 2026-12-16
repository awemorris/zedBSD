/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registers of the CS35L56 amplifier that identify it and tell what its
 * firmware is doing, and the values the reset procedure uses.
 *
 * Every address is a 32-bit register address of the amplifier's control
 * port; a value is a 32-bit word.  The file holds constants only.  Two
 * silicon revisions place the firmware's status words differently: the B0
 * table and the B2 table below, of which a revision other than B0 uses the
 * second.
 *
 * Value(s) referenced: Linux 7.1 include/sound/cs35l56.h (CS35L56_DEVID,
 * CS35L56_REVID, CS35L56_OTPID, CS35L56_IRQ1_STATUS, CS35L56_DSP_MBOX_1_RAW,
 * CS35L56_DSP_VIRTUAL1_MBOX_1, CS35L56_DSP_VIRTUAL1_MBOX_2,
 * CS35L56_DSP_RESTRICT_STS1, CS35L56_DSP1_FW_VER, CS35L56_DSP1_HALO_STATE,
 * CS35L56_B2_DSP1_HALO_STATE, CS35L56_DSP1_PM_CUR_STATE,
 * CS35L56_B2_DSP1_PM_CUR_STATE, CS35L56_PROTECTION_STATUS,
 * CS35L56_DEVID_MASK, CS35L56_AREVID_MASK, CS35L56_MTLREVID_MASK,
 * CS35L56_REVID_B0, CS35L56_RESTRICTED_MASK, CS35L56_FIRMWARE_MISSING,
 * CS35L56_HALO_STATE_BOOT_DONE, CS35L56_MBOX_CMD_PING,
 * CS35L56_MBOX_CMD_SYSTEM_RESET and the timing constants) and Linux 7.1
 * sound/soc/codecs/cs35l56-shared.c (cs35l56_hw_init, cs35l56_fw_reg and
 * cs35l56_b2_fw_reg, cs35l56_wait_for_firmware_boot, the reset stages).
 */

#ifndef CS35L56_REGS_H
#define CS35L56_REGS_H

#include <stdint.h>

/* The identification registers. */
#define CS35L56_REG_DEVID		0x00000000U
#define CS35L56_REG_REVID		0x00000004U
#define CS35L56_REG_OTPID		0x00000010U

/* A read of this register wakes the amplifier from its low power state. */
#define CS35L56_REG_IRQ1_STATUS		0x0000E004U

/* The device id is in the low 24 bits; the supported parts are these. */
#define CS35L56_DEVID_MASK		0x00FFFFFFU
#define CS35L56_DEVID_35A54		0x00035A54U
#define CS35L56_DEVID_35A56		0x00035A56U
#define CS35L56_DEVID_35A57		0x00035A57U

/*
 * The revision is the low byte of REVID: the analogue revision in bits 7:4
 * and the metal revision in bits 3:0.
 */
#define CS35L56_REVID_MASK		0x000000FFU
#define CS35L56_REVID_B0		0x000000B0U
/*
 * The later revision.  Linux has no name for it: every revision but B0 uses
 * the later table.  A revision that is neither is logged by the driver.
 */
#define CS35L56_REVID_B2		0x000000B2U

/* The mailbox: commands are written to the first word, which returns to 0 when done. */
#define CS35L56_REG_MBOX_1_RAW		0x00011000U
#define CS35L56_REG_MBOX_1		0x00011020U
#define CS35L56_REG_MBOX_2		0x00011024U
#define CS35L56_MBOX_CMD_PING		0x0A000000U
#define CS35L56_MBOX_CMD_SYSTEM_RESET	0x02000007U

/* Any of the low three bits set means a bus of the amplifier is restricted. */
#define CS35L56_REG_DSP_RESTRICT_STS1	0x000190F0U
#define CS35L56_RESTRICTED_MASK		0x00000007U

/* The firmware's version word. */
#define CS35L56_REG_FW_VER		0x02800010U

/* The protection status: the first bit says no firmware is loaded. */
#define CS35L56_REG_PROTECTION_STATUS	0x034000D8U
#define CS35L56_FIRMWARE_MISSING	0x00000001U

/* The B0 revision's status words. */
#define CS35L56_B0_REG_HALO_STATE	0x028021E0U
#define CS35L56_B0_REG_PM_CUR_STATE	0x02804308U

/* The status words of every later revision. */
#define CS35L56_B2_REG_HALO_STATE	0x02803D20U
#define CS35L56_B2_REG_PM_CUR_STATE	0x02804678U

/*
 * The firmware's state word after a boot: 2 or more, and below 0xFFFF (an
 * unreadable bus returns all ones).
 */
#define CS35L56_HALO_STATE_BOOT_DONE	2U
#define CS35L56_HALO_STATE_LIMIT	0xFFFFU

/*
 * The times, in microseconds: the gap of the two wake reads, the time the
 * control port needs to be ready, the time after each reset write (the port
 * is ready after 2.2 ms and the SPI path needs 2.5 ms more), the poll step
 * of a boot and its limit.
 */
#define CS35L56_WAKE_HOLD_US		1000U
#define CS35L56_CONTROL_PORT_READY_US	2200U
#define CS35L56_RESET_SETTLE_US		4700U
#define CS35L56_BOOT_POLL_US		1000U
#define CS35L56_BOOT_TIMEOUT_US		250000U

#endif

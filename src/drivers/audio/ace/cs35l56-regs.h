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

/*
 * Value(s) referenced: Linux 7.1 include/sound/cs35l56.h (the ASP1, SWIRE_DP3,
 * IRQ1_MASK, IRQ1_EINT, OTP_MEM, MAIN_RENDER and TRANSDUCER_ACTUAL_PS
 * registers, the mailbox commands, CS35L56_HALO_STATE_SHUTDOWN, the PS0 and
 * PS3 states, the mailbox, PS0 and PS3 poll times and
 * CS35L56_MAIN_RENDER_USER_VOLUME_*), Linux 7.1
 * sound/soc/codecs/cs35l56-shared.c (cs35l56_patch, cs35l56_patch_fw,
 * cs35l56_asp_patch, cs35l56_dsp1_regions, cs35l56_read_silicon_uid) and
 * Linux 7.1 drivers/firmware/cirrus/cs_dsp.c (the Halo memory regions).
 */

/* The mixer inputs that route the serial port and the monitors. */
#define CS35L56_REG_SWIRE_DP3_CH1_INPUT	0x00004C70U
#define CS35L56_REG_SWIRE_DP3_CH2_INPUT	0x00004C74U
#define CS35L56_REG_SWIRE_DP3_CH3_INPUT	0x00004C78U
#define CS35L56_REG_SWIRE_DP3_CH4_INPUT	0x00004C7CU
#define CS35L56_SWIRE_DP3_CH1_DEFAULT	0x00000018U
#define CS35L56_SWIRE_DP3_CH2_DEFAULT	0x00000019U
#define CS35L56_SWIRE_DP3_CH3_DEFAULT	0x00000029U
#define CS35L56_SWIRE_DP3_CH4_DEFAULT	0x00000028U

/* The interrupt registers: the status latches and the masks. */
#define CS35L56_REG_IRQ1_EINT_1		0x0000E010U
#define CS35L56_REG_IRQ1_EINT_4		0x0000E01CU
#define CS35L56_REG_IRQ1_EINT_8		0x0000E02CU
#define CS35L56_REG_IRQ1_MASK_1		0x0000E090U
#define CS35L56_REG_IRQ1_MASK_8		0x0000E0ACU
#define CS35L56_REG_IRQ1_MASK_18	0x0000E0D4U
#define CS35L56_REG_IRQ1_MASK_20	0x0000E0DCU
#define CS35L56_IRQ1_MASK_18_VALUE	0x1F7DF0FFU
#define CS35L56_IRQ1_MASK_ALL		0xFFFFFFFFU

/* The amplifier short and over-temperature latches, and the boot-done latch. */
#define CS35L56_AMP_SHORT_ERR		0x80000000U
#define CS35L56_TEMP_ERR		0x80000000U
#define CS35L56_OTP_BOOT_DONE		0x00000002U

/* The protection events that a check reports. */
#define CS35L56_EVENT_AMP_SHORT		0x00000001U
#define CS35L56_EVENT_OVERTEMP		0x00000002U

/* The unique silicon identifier: three words of one-time-programmable memory. */
#define CS35L56_REG_OTP_MEM_53		0x000300D4U
#define CS35L56_OTP_BYTES		12U

/* The levels the firmware's rendering stage keeps across a reset. */
#define CS35L56_REG_MAIN_RENDER_USER_MUTE	0x03400024U
#define CS35L56_REG_MAIN_RENDER_USER_VOLUME	0x0340002CU
#define CS35L56_REG_MAIN_POSTURE_NUMBER		0x03400094U

/* The volume is a signed 10-bit number of quarter decibels in bits 15:6. */
#define CS35L56_VOLUME_MASK		0x0000FFC0U
#define CS35L56_VOLUME_SHIFT		6U
#define CS35L56_VOLUME_FIELD_MASK	0x000003FFU
#define CS35L56_VOLUME_MIN_QUARTER_DB	(-400)
#define CS35L56_VOLUME_MAX_QUARTER_DB	0

/* The firmware's power state of the transducer: 0 plays, 3 and up is idle. */
#define CS35L56_REG_TRANSDUCER_ACTUAL_PS	0x03400150U
#define CS35L56_PS0			0U
#define CS35L56_PS3			3U

/* The serial port. */
#define CS35L56_REG_ASP1_ENABLES1	0x00004800U
#define CS35L56_REG_ASP1_CONTROL1	0x00004804U
#define CS35L56_REG_ASP1_CONTROL2	0x00004808U
#define CS35L56_REG_ASP1_CONTROL3	0x0000480CU
#define CS35L56_REG_ASP1_FRAME_CONTROL1	0x00004810U
#define CS35L56_REG_ASP1_FRAME_CONTROL5	0x00004820U
#define CS35L56_REG_ASP1_DATA_CONTROL1	0x00004830U
#define CS35L56_REG_ASP1_DATA_CONTROL5	0x00004840U
#define CS35L56_REG_ASP1TX1_INPUT	0x00004C20U
#define CS35L56_REG_ASP1TX2_INPUT	0x00004C24U
#define CS35L56_REG_ASP1TX3_INPUT	0x00004C28U
#define CS35L56_REG_ASP1TX4_INPUT	0x00004C2CU

/* The receive channels 1 and 2 of the serial port. */
#define CS35L56_ASP1_RX_ENABLES		0x00030000U

/* The low two bits of ASP1_CONTROL3 keep the data output high impedance when idle. */
#define CS35L56_ASP1_DOUT_HIZ_MASK	0x00000003U

/*
 * The serial port of this wiring: four 16-bit slots at a 3.072 MHz bit clock
 * in the I2S format with both clocks inverted, the two receive channels in
 * slots 0 and 1, and a 16-bit receive word.
 */
#define CS35L56_ASP1_CONTROL1_VALUE	0x00000021U
#define CS35L56_ASP1_CONTROL2_VALUE	0x10100244U
#define CS35L56_ASP1_CONTROL3_VALUE	0x00000003U
#define CS35L56_ASP1_FRAME_CONTROL1_VALUE	0x3F3F0100U
#define CS35L56_ASP1_FRAME_CONTROL5_VALUE	0x003F0100U
#define CS35L56_ASP1_DATA_CONTROL1_VALUE	0x00000018U
#define CS35L56_ASP1_DATA_CONTROL5_VALUE	0x00000010U

/* The mailbox commands. */
#define CS35L56_MBOX_CMD_AUDIO_PLAY		0x0B000001U
#define CS35L56_MBOX_CMD_AUDIO_PAUSE		0x0B000002U
#define CS35L56_MBOX_CMD_AUDIO_REINIT		0x0B000003U
#define CS35L56_MBOX_CMD_PREVENT_AUTO_HIBERNATE	0x02000003U
#define CS35L56_MBOX_CMD_SHUTDOWN		0x02000005U

/* The firmware's power state word after a shutdown. */
#define CS35L56_HALO_STATE_SHUTDOWN	1U

/*
 * The poll times of the firmware's answers, in microseconds: the mailbox
 * returning to 0, the transducer reaching PS0 and reaching PS3, and the
 * shutdown state.
 */
#define CS35L56_MBOX_POLL_US		250U
#define CS35L56_MBOX_TIMEOUT_US		5000U
#define CS35L56_PS0_POLL_US		500U
#define CS35L56_PS0_TIMEOUT_US		50000U
#define CS35L56_PS3_POLL_US		500U
#define CS35L56_PS3_TIMEOUT_US		300000U
#define CS35L56_STATE_POLL_US		1000U
#define CS35L56_STATE_TIMEOUT_US	250000U

/*
 * The most bytes of one write to the amplifier's memory, so a stop request is
 * seen between transfers.
 */
#define CS35L56_TRANSFER_BYTES		1024U

/* The base addresses of the firmware's memory spaces, for the reference of the parsers. */
#define CS35L56_ALG_LIST_ADDRESS	0x02800000U

#endif

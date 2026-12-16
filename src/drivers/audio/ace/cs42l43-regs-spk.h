/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registers of the CS42L43 codec that bring the part of the sound for the
 * tweeters back from the speaker amplifiers: the receive side of the serial
 * port toward the amplifiers and the codec's own class D amplifiers.
 *
 * Every address is a 32-bit SoundWire register address; a value is carried
 * as a 32-bit little-endian word.  The file holds constants only.
 *
 * Value(s) referenced: Linux 7.1 include/linux/mfd/cs42l43-regs.h
 * (CS42L43_ASP_RX_EN, CS42L43_ASP_RX_CH1_CTRL, CS42L43_ASP_RX_CH2_CTRL,
 * CS42L43_AMP1MIX_INPUT1, CS42L43_AMP2MIX_INPUT1, CS42L43_INTP_VOLUME_CTRL1,
 * CS42L43_INTP_VOLUME_CTRL2, CS42L43_BLOCK_EN10, CS42L43_CLASS_D_AMP_INT_SHADOW
 * and the field masks of those) and Linux 7.1 sound/soc/codecs/cs42l43.c (the
 * ASPRX widgets, the amplifier widgets, the mixer source numbers of
 * cs42l43_mixer_values and the amplifier start-up and shut-down reports).
 */

#ifndef CS42L43_REGS_SPK_H
#define CS42L43_REGS_SPK_H

#include <stdint.h>

/*
 * The receive side of the serial port: the amplifiers send the part of the
 * sound for the tweeters back, in the same two 16-bit slots as the transmit
 * channels.  Each of the two receive channels is 16 bits wide (the field
 * holds the width less one in bits 20:16) at slot position 0, the right one
 * on the second phase.
 */
#define CS42L43_REG_ASP_RX_EN		0x0000A020U
#define CS42L43_ASP_RX_BOTH		0x00000003U
#define CS42L43_REG_ASP_RX_CH1_CTRL	0x0000A028U
#define CS42L43_ASP_RX_CH1_VALUE	0x000F0000U
#define CS42L43_REG_ASP_RX_CH2_CTRL	0x0000A02CU
#define CS42L43_ASP_RX_CH2_VALUE	0x000F0001U

/*
 * The codec's own class D amplifiers, which drive the tweeters.  Their
 * mixers take the two receive channels of the serial port (sources 0x20 and
 * 0x21) at 0 dB.  The volume registers of the two interpolators default to
 * 0x180 and are muted by bit 8; bit 9 of the first latches the volume of
 * both.  BLOCK_EN10 enables the two amplifiers, and the shadow of the
 * amplifier status reports their start-up (bits 6 and 7) and shut-down
 * (bits 8 and 9).
 */
#define CS42L43_REG_AMP1MIX_INPUT1	0x0000C620U
#define CS42L43_REG_AMP2MIX_INPUT1	0x0000C630U
#define CS42L43_MIXER_SRC_ASPRX1	0x00000020U
#define CS42L43_MIXER_SRC_ASPRX2	0x00000021U
#define CS42L43_REG_INTP_VOLUME_CTRL1	0x00009008U
#define CS42L43_REG_INTP_VOLUME_CTRL2	0x0000900CU
#define CS42L43_INTP_VOLUME_0DB		0x00000080U
#define CS42L43_INTP_VOLUME_MUTE	0x00000180U
#define CS42L43_INTP_VOLUME_UPDATE	0x00000200U
#define CS42L43_REG_BLOCK_EN10		0x00010124U
#define CS42L43_BLOCK_EN10_AMPS		0x00000003U
#define CS42L43_REG_CLASS_D_AMP_INT_SHADOW	0x0001B330U
#define CS42L43_CLASS_D_STARTUP_DONE	0x000000C0U
#define CS42L43_CLASS_D_SHUTDOWN_DONE	0x00000300U
#define CS42L43_CLASS_D_POLL_MS		5U
#define CS42L43_CLASS_D_TIMEOUT_MS	100U

#endif

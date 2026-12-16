/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registers of the CS35L56 amplifier that send the part of the sound for
 * the tweeters back to the codec: the transmit channels of the serial port.
 *
 * Every address is a 32-bit register address; a value is carried as a
 * 32-bit word.  The file holds constants only.
 *
 * Value(s) referenced: Linux 7.1 include/sound/cs35l56.h
 * (CS35L56_ASP1_ENABLES1, CS35L56_ASP1_TX1_EN_MASK, CS35L56_ASP1_TX2_EN_MASK,
 * CS35L56_ASP1TX1_INPUT, CS35L56_ASP1TX2_INPUT and CS35L56_INPUT_SRC_DSP1TX1)
 * and Linux 7.1 sound/soc/codecs/cs35l56.c (the ASP1 TX source controls).
 */

#ifndef CS35L56_REGS_TX_H
#define CS35L56_REGS_TX_H

#include <stdint.h>

/*
 * The amplifier sends the part of the sound for the tweeters back to the
 * codec on one transmit channel, the first channel for the left amplifier
 * and the second for the right one.  The source of a transmit channel is the
 * first transmit output of the firmware's signal processor.
 */
#define CS35L56_ASP1_TX1_ENABLE		0x00000001U
#define CS35L56_ASP1_TX2_ENABLE		0x00000002U
#define CS35L56_INPUT_SRC_DSP1TX1	0x00000032U

#endif

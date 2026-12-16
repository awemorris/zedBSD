/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registers of the CS42L43 codec that record sound and detect what is
 * plugged into the jack: the analog and digital microphone inputs, the
 * decimators, the capture port of the SoundWire interface, the headset bias,
 * the plug and type detection and the interrupt status registers.
 *
 * Every address is a 32-bit SoundWire register address; a value is carried
 * as a 32-bit little-endian word.  The file holds constants only.
 *
 * Value(s) referenced: Linux 7.1 include/linux/mfd/cs42l43-regs.h
 * (CS42L43_GEN_INT_STAT_1, CS42L43_GEN_INT_MASK_1, CS42L43_INT_STAT_GEN1_MASK,
 * CS42L43_DECIM_INT to CS42L43_HPOUT_INT, CS42L43_MSM_MASK, the
 * CS42L43_*_INT_MASK bits of CS42L43_MSM_INT, CS42L43_PDM_CONTROL,
 * CS42L43_ADC_B_CTRL1, CS42L43_ADC_B_CTRL2, CS42L43_DECIM_VOL_CTRL_CH1_CH2,
 * CS42L43_DECIM_VOL_CTRL_CH3_CH4, the DECIM mute and ramp field masks,
 * CS42L43_BLOCK_EN3 and its bits, CS42L43_SWIRE_DP1_CH1_INPUT,
 * CS42L43_SWIRE_DP1_CH2_INPUT, CS42L43_TIPSENSE_DEB_CTRL,
 * CS42L43_TIP_RING_SENSE_INTERRUPT_STATUS, CS42L43_HS2, CS42L43_HS_STAT,
 * CS42L43_STEREO_MIC_CTRL, CS42L43_STEREO_MIC_CLAMP_CTRL,
 * CS42L43_MIC_DETECT_CONTROL_1, CS42L43_HS_BIAS_SENSE_AND_CLAMP_AUTOCONTROL
 * and the field masks of those), Linux 7.1 drivers/mfd/cs42l43.c (the reset
 * values of the decimator volume, the headset detect and the interrupt mask
 * registers and the attach step that writes CS42L43_GEN_INT_MASK_1), Linux
 * 7.1 sound/soc/codecs/cs42l43.c (cs42l43_mixer_values, the decimator and
 * PDM routes of cs42l43_a_routes and cs42l43_mic_ev) and Linux 7.1
 * sound/soc/codecs/cs42l43-jack.c (the default accessory-detect settings of
 * cs42l43_set_jack and the headset bias, type detect and clear procedures).
 */

#ifndef CS42L43_REGS_IN_H
#define CS42L43_REGS_IN_H

#include <stdint.h>

/*
 * The general interrupt registers of the SoundWire interface: the mask that
 * lets the interrupt reach the bus and the status that is acknowledged by
 * writing the bit back.
 */
#define CS42L43_REG_GEN_INT_STAT_1	0x000000C0U
#define CS42L43_REG_GEN_INT_MASK_1	0x000000C1U
#define CS42L43_GEN_INT_BIT		0x00000001U

/*
 * The 16 interrupt status registers, read to clear, and the one that holds
 * the headset events (the sixth after the first).
 */
#define CS42L43_REG_INT_FIRST		0x0001B000U
#define CS42L43_INT_COUNT		16U
#define CS42L43_INT_STRIDE		4U
#define CS42L43_INT_MSM_INDEX		6U

/* The mask register of the headset events, a set bit masks, and the bits. */
#define CS42L43_REG_MSM_MASK		0x0001B0B8U
#define CS42L43_MSM_MASK_RESET		0x00000FFFU
#define CS42L43_MSM_TIP_PLUG		0x00000004U
#define CS42L43_MSM_TIP_UNPLUG		0x00000008U
#define CS42L43_MSM_HSDET_DONE		0x00000200U
#define CS42L43_MSM_JACK_BITS		(CS42L43_MSM_TIP_PLUG | CS42L43_MSM_TIP_UNPLUG | CS42L43_MSM_HSDET_DONE)

/*
 * The microphone inputs.
 *
 * The digital microphones come in as two PDM inputs of two channels each,
 * clocked by PDM_CONTROL (a divider of 0 is 3.072 MHz); the analog input is
 * ADC 1, whose input pair is chosen by bit 4 of ADC_B_CTRL1 (0 is the first).
 * BLOCK_EN3 enables the inputs: bit 0 ADC 1, bits 2 and 3 the first PDM
 * input's left and right, bits 4 and 5 the second's.
 */
#define CS42L43_REG_PDM_CONTROL		0x0000704CU
#define CS42L43_PDM_CLOCK_3072KHZ	0x00000000U
#define CS42L43_REG_ADC_B_CTRL1		0x00008000U
#define CS42L43_REG_ADC_B_CTRL2		0x00008004U
#define CS42L43_ADC_WIDESWING		0x00000080U
#define CS42L43_ADC_INPUT1		0x00000000U
#define CS42L43_REG_BLOCK_EN3		0x00010108U
#define CS42L43_BLOCK_EN3_OFF		0x00000000U
#define CS42L43_BLOCK_EN3_ADC1		0x00000001U
#define CS42L43_BLOCK_EN3_PDM1		0x0000000CU
#define CS42L43_BLOCK_EN3_PDM2		0x00000030U

/*
 * The decimator volume registers: two decimators each, the first in bits
 * 15:0 and the second in bits 31:16 with the mute bit on top of each half
 * and the volume-down ramp in bits 5:3 of each half.  The reset value is the
 * unmuted 0 dB with a ramp of 2 in both directions; the muted value clears
 * the volume-down ramp and sets the mute bits, so that the decimator comes
 * up without a click.
 */
#define CS42L43_REG_DECIM_VOL_12	0x00008050U
#define CS42L43_REG_DECIM_VOL_34	0x00008054U
#define CS42L43_DECIM_VOL_RESET		0x20122012U
#define CS42L43_DECIM_VOL_MUTED		0xA002A002U

/*
 * The capture port's channel inputs: the sources are the decimators of the
 * mixer's source numbering (decimator 1 is 0x10).
 */
#define CS42L43_REG_DP1_CH1_INPUT	0x0000C280U
#define CS42L43_REG_DP1_CH2_INPUT	0x0000C290U
#define CS42L43_DP1_SRC_NONE		0x00000000U
#define CS42L43_DP1_SRC_DECIM1		0x00000010U
#define CS42L43_DP1_SRC_DECIM2		0x00000011U
#define CS42L43_DP1_SRC_DECIM3		0x00000012U
#define CS42L43_DP1_SRC_DECIM4		0x00000013U

/*
 * Which PDM input the built-in digital microphone is wired to: 1 or 2.  The
 * second input's decimators (3 and 4) are not shared with the analog input,
 * which uses decimator 1.
 */
#define CS42L43_DMIC_PDM		2U

/*
 * The jack: the debounce of the tip contact, the headset detect, the
 * automatic bias and clamp control and the status of the plug and of the
 * detected type.
 *
 * TIPSENSE_DEB_CTRL: bit 7 inverts the signal, bits 5:3 are the unplug
 * debounce and bits 2:0 the plug debounce, both at index 3 of the table of
 * 0, 125, 250, 500, 750, 1000, 1250 and 1500 ms (500 ms).
 *
 * HS2: bit 28 disables the clamp, bits 27:26 are the bias ramp at index 3 of
 * 10, 40, 90 and 170 ms, bits 16:15 the detect mode (2 is the idle mode, 3
 * runs the type detect), bits 14:13 the manual mode and bits 10:8 the time
 * the automatic detect takes at index 4 of 20 us, 100 us, 1 ms, 10 ms, 50 ms,
 * 75 ms, 100 ms and 200 ms (50 ms).
 *
 * The automatic control register: bits 31:30 the detect mode of the tip pin
 * (3 senses it with the pull-up), bit 23 stops the converter from muting on
 * a button, bit 7 the bias sense, bit 6 the automatic clamp and bits 2:0 the
 * sense trip (index 0, 14 microamps).
 */
#define CS42L43_REG_TIPSENSE_DEB_CTRL	0x00010020U
#define CS42L43_TIPSENSE_DEB_VALUE	0x0000009BU
#define CS42L43_REG_TIP_RING_STATUS	0x00010028U
#define CS42L43_TIP_STATUS_SHIFT	2U
#define CS42L43_TIP_STATUS_MASK		0x00000003U
#define CS42L43_TIP_PRESENT		0x00000003U
#define CS42L43_REG_HS2			0x00010040U
#define CS42L43_HS2_CLAMP_DISABLE	0x10000000U
#define CS42L43_HS2_RAMP_MASK		0x0C000000U
#define CS42L43_HS2_RAMP_170MS		0x0C000000U
#define CS42L43_HS2_MODE_MASK		0x00018000U
#define CS42L43_HS2_MODE_IDLE		0x00010000U
#define CS42L43_HS2_MODE_DETECT		0x00018000U
#define CS42L43_HS2_MANUAL_MASK		0x00006000U
#define CS42L43_HS2_TIME_MASK		0x00000700U
#define CS42L43_HS2_TIME_50MS		0x00000400U
#define CS42L43_REG_HS_STAT		0x00010048U
#define CS42L43_HS_STAT_TYPE_MASK	0x00000007U
#define CS42L43_REG_AUTOCONTROL		0x00011090U
#define CS42L43_AUTO_JACKDET_MASK	0xC0000000U
#define CS42L43_AUTO_JACKDET_PULLUP	0xC0000000U
#define CS42L43_AUTO_ADCMUTE_DISABLE	0x00800000U
#define CS42L43_AUTO_TRIP_MASK		0x00000007U
#define CS42L43_AUTO_SENSE_EN		0x00000080U
#define CS42L43_AUTO_CLAMP_EN		0x00000040U

/*
 * The headset type the detect reports in HS_STAT bits 2:0: 0 is the CTIA
 * wiring and 1 the OMTP, 4 a headset too; they all carry a microphone.  2 is
 * a plug of three poles, 3 an open circuit.
 */
#define CS42L43_HS_TYPE_CTIA		0U
#define CS42L43_HS_TYPE_OMTP		1U
#define CS42L43_HS_TYPE_3POLE		2U
#define CS42L43_HS_TYPE_OPEN		3U
#define CS42L43_HS_TYPE_HEADSET		4U

/*
 * The headset microphone's bias: MIC_DETECT_CONTROL_1 bits 2:1 are the bias
 * mode (1 is off, 3 is on), and the stereo microphone control and clamp
 * registers set up the pins for a plug.  The values the detect procedure
 * takes are the waits in milliseconds: the bias ramp and the detect's own
 * limit (twice the 50 ms of the detect time and 200 ms more).
 */
#define CS42L43_REG_MIC_DETECT_CTRL1	0x00011074U
#define CS42L43_MIC_BIAS_MASK		0x00000006U
#define CS42L43_MIC_BIAS_OFF		0x00000002U
#define CS42L43_MIC_BIAS_ON		0x00000006U
#define CS42L43_REG_STEREO_MIC_CTRL	0x000100A4U
#define CS42L43_STEREO_CONFIG_MASK	0x00000003U
#define CS42L43_REG_STEREO_MIC_CLAMP	0x000100C4U
#define CS42L43_SMIC_CLAMP_FRC		0x00000001U
#define CS42L43_SMIC_CLAMP_FRC_VAL	0x00000002U
#define CS42L43_JACK_BIAS_RAMP_MS	170U
#define CS42L43_JACK_DETECT_TIMEOUT_MS	300U
#define CS42L43_JACK_POLL_MS		10U

#endif

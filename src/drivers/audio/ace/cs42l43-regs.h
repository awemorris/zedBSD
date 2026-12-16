/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The registers of the CS42L43 codec: the ones that identify it, run its
 * processor's boot, start its clock, route its headphone output, drive its SPI
 * master and drive the serial port toward the speaker amplifiers.
 *
 * Every address is a 32-bit SoundWire register address; a value is carried
 * as a 32-bit little-endian word.  The file holds constants only.
 *
 * Value(s) referenced: Linux 7.1 include/linux/mfd/cs42l43-regs.h
 * (CS42L43_DEVID, CS42L43_DEVID_VAL, CS42L43B_DEVID_VAL, CS42L43_REVID,
 * CS42L43_RELID, CS42L43_OTP_REVISION_ID, CS42L43_MCU_SW_REV,
 * CS42L43_BOOT_STATUS, CS42L43_BOOT_CONTROL, CS42L43_LOCK_HW_STS_MASK,
 * CS42L43_OSC_DIV_SEL, CS42L43_OSC_DIV2_EN_MASK, the CS42L43_FW_*_REV and
 * CS42L43_BIOS_*_REV field masks, CS42L43_SFT_RESET, CS42L43_SFT_RESET_VAL,
 * CS42L43_SOFT_INT, CS42L43_SOFT_INT_SHADOW, CS42L43_NEED_CONFIGS,
 * CS42L43_FW_SH_BOOT_CFG_NEED_CONFIGS, CS42L43_PATCH_START_ADDR,
 * CS42L43_MCU_SW_INTERRUPT, CS42L43_FW_MISSION_CTRL_*, CS42L43_MCLK_SRC_SEL,
 * CS42L43_CCM_BLK_CLK_CONTROL, CS42L43_PLL_CONTROL, CS42L43_CTRL_REG,
 * CS42L43_FDIV_FRAC, CS42L43_CAL_RATIO, CS42L43_PLL_INT,
 * CS42L43_PLL_INT_SHADOW, CS42L43_MSM_INT, CS42L43_MSM_INT_SHADOW,
 * CS42L43_BLOCK_EN6, CS42L43_BLOCK_EN8, CS42L43_AMP3MIX_INPUT1,
 * CS42L43_AMP4MIX_INPUT1, CS42L43_HPPATHVOL, CS42L43_DACCNFG2,
 * CS42L43_MIC_DETECT_CONTROL_ANDROID, CS42L43_SPI_CLK_CONFIG1,
 * CS42L43_SPI_CONFIG1 to CONFIG4, CS42L43_TRAN_CONFIG1 to CONFIG8,
 * CS42L43_TRAN_STATUS1, CS42L43_TX_DATA, CS42L43_RX_DATA, CS42L43_BLOCK_EN2,
 * CS42L43_GPIO_CTRL1, CS42L43_GPIO_FN_SEL, CS42L43_ASP_CLK_CONFIG1,
 * CS42L43_ASP_CLK_CONFIG2, CS42L43_ASP_CTRL, CS42L43_ASP_FSYNC_CTRL1,
 * CS42L43_ASP_FSYNC_CTRL3, CS42L43_ASP_FSYNC_CTRL4, CS42L43_ASP_DATA_CTRL,
 * CS42L43_ASP_TX_EN, CS42L43_ASP_TX_CH1_CTRL, CS42L43_ASP_TX_CH2_CTRL,
 * CS42L43_ASPTX1_INPUT, CS42L43_ASPTX2_INPUT and the field masks of those),
 * Linux 7.1 drivers/mfd/cs42l43.c (CS42L43_MCU_ROM_REV,
 * CS42L43_MCU_ROM_BIOS_REV, CS42L43_MCU_SHADOW_REGS_REQUIRED_REV,
 * CS42L43_BIOS_SHADOW_REGS_REQUIRED_REV, CS42L43_MCU_SUPPORTED_REV,
 * CS42L43_MCU_SUPPORTED_BIOS_REV, CS42L43_MCU_UPDATE_FORMAT,
 * CS42L43_MCU_UPDATE_OFFSET, CS42L43_MCU_BOOT_STAGE*, CS42L43_MCU_POLL_US,
 * the register patch cs42l43_reva_patch, the packing of the two revisions in
 * cs42l43_mcu_update_step and the patch header layout), Linux 7.1
 * sound/soc/codecs/cs42l43.c (cs42l43_pll_configs, CS42L43_PLL_TIMEOUT_MS
 * and the mixer source numbers of cs42l43_mixer_values, cs42l43_asp_hw_params,
 * cs42l43_asp_set_fmt and the power sequence of the FSYNC, BCLK and ASPTX
 * widgets), Linux 7.1 sound/soc/codecs/cs42l43.h (CS42L43_INTERNAL_SYSCLK),
 * Linux 7.1 drivers/mfd/cs42l43.c (the reset values of CS42L43_ASP_CTRL and
 * CS42L43_ASP_DATA_CTRL), Linux 7.1 sound/soc/sdw_utils/
 * soc_sdw_bridge_cs35l56.c (the format of the serial port toward the
 * amplifiers) and Linux 7.1 drivers/spi/spi-cs42l43.c (the root clock, the
 * divider table and the FIFO size).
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

/* The soft reset: the value that resets the whole codec when written. */
#define CS42L43_REG_SFT_RESET		0x00003020U
#define CS42L43_SFT_RESET_VALUE		0x5A000000U

/*
 * The software interrupt status, which clears when read, and its shadow,
 * which does not.  The two bits the boot waits for.
 */
#define CS42L43_REG_SOFT_INT		0x0001B010U
#define CS42L43_REG_SOFT_INT_SHADOW	0x0001B310U
#define CS42L43_SOFT_INT_PATCH_APPLIED	0x00000001U
#define CS42L43_SOFT_INT_CONTROL_APPLIED 0x00000010U

/* The processor's patch loader and the configuration request registers. */
#define CS42L43_REG_NEED_CONFIGS	0x0011400CU
#define CS42L43_REG_SHADOW_NEED_CONFIGS	0x0011F8F8U
#define CS42L43_REG_PATCH_START_ADDR	0x00114004U
#define CS42L43_REG_MCU_SW_INTERRUPT	0x00010094U
#define CS42L43_MCU_INTERRUPT_PATCH	0x00000001U
#define CS42L43_MCU_INTERRUPT_CONTROL	0x00000004U
#define CS42L43_REG_FW_NEED_CONFIGS	0x0011FE00U
#define CS42L43_REG_FW_HAVE_CONFIGS	0x0011FE04U
#define CS42L43_FW_PATCH_NEED_CFG	0x80000000U
#define CS42L43_REG_MM_CTRL_SELECTION	0x0011FE0CU
#define CS42L43_MM_CTRL_MCU_SEL		0x00000001U
#define CS42L43_REG_MM_MCU_CFG		0x0011FE10U
#define CS42L43_MM_MCU_CFG_DISABLE	0xF05AA50FU

/*
 * The processor firmware from which the processor can be released: either
 * revision at or above its limit is enough.
 */
#define CS42L43_MCU_SUPPORTED_REV	0x2105U
#define CS42L43_MCU_SUPPORTED_BIOS_REV	0x0001U

/*
 * The boot stages the processor reports in BOOT_STATUS.  The wait times are
 * in milliseconds.
 */
#define CS42L43_BOOT_STAGE2		2U
#define CS42L43_BOOT_STAGE3		3U
#define CS42L43_BOOT_STAGE4		4U
#define CS42L43_MCU_POLL_MS		5U
#define CS42L43_MCU_CMD_TIMEOUT_MS	20U
#define CS42L43_MCU_UPDATE_TIMEOUT_MS	500U
#define CS42L43_MCU_UPDATE_RETRIES	5U

/*
 * The reset sequence: the wait before looking at the bus, the wait for the
 * codec to leave it and the wait for it to come back.
 */
#define CS42L43_RESET_DELAY_MS		20U
#define CS42L43_DETACH_TIMEOUT_MS	100U
#define CS42L43_ATTACH_TIMEOUT_MS	5000U

/*
 * The patch file: the header is 32 bytes with the format number in the first
 * 16 bits and the load address in the last 32 bits; the file is written
 * above the load address by the offset.
 */
#define CS42L43_PATCH_FORMAT		3U
#define CS42L43_PATCH_HEADER_SIZE	32U
#define CS42L43_PATCH_LOAD_ADDR_OFFSET	28U
#define CS42L43_PATCH_WRITE_OFFSET	0x00100000U
#define CS42L43_ADDRESS_LIMIT		0x48000000U

/* The registers the register patch writes. */
#define CS42L43_REG_UNLOCK		0x00004000U
#define CS42L43_UNLOCK_KEY1		0x00000055U
#define CS42L43_UNLOCK_KEY2		0x000000AAU
#define CS42L43_REG_PATCH_10084		0x00010084U
#define CS42L43_REG_PATCH_1741C		0x0001741CU
#define CS42L43_PATCH_1741C_VALUE	0x00CD2000U
#define CS42L43_REG_PATCH_1718C		0x0001718CU
#define CS42L43_PATCH_1718C_VALUE	0x00000003U
#define CS42L43_REG_CCM_BLK_CLK_CONTROL	0x00007010U
#define CS42L43_CCM_BLK_CLK_VALUE	0x00000002U
#define CS42L43_REG_DACCNFG2		0x00017004U
#define CS42L43_DACCNFG2_VALUE		0x00000005U
#define CS42L43_REG_MIC_DETECT_CONTROL	0x000110B0U
#define CS42L43_MIC_DETECT_VALUE	0x80790079U
#define CS42L43_RELID_MARK		0x0000000FU

/* The clock: the source select, the PLL and its interrupt status. */
#define CS42L43_REG_MCLK_SRC_SEL	0x00007004U
#define CS42L43_MCLK_SRC_PLL		0x00000001U
#define CS42L43_REG_PLL_CONTROL		0x00007034U
#define CS42L43_PLL_REFCLK_SRC_MASK	0x00000001U
#define CS42L43_PLL_REFCLK_DIV_MASK	0x00000006U
#define CS42L43_PLL_REFCLK_DIV_SHIFT	1U
#define CS42L43_PLL_REFCLK_EN		0x00000008U
#define CS42L43_PLL_SOURCE_SOUNDWIRE	1U
#define CS42L43_REG_PLL_CTRL		0x00014000U
#define CS42L43_PLL_EN			0x00000001U
#define CS42L43_PLL_MODE_MASK		0x00000006U
#define CS42L43_PLL_MODE_SHIFT		1U
#define CS42L43_REG_PLL_FDIV_FRAC	0x00014004U
#define CS42L43_REG_PLL_CAL_RATIO	0x00014008U
#define CS42L43_PLL_CAL_RATIO_MASK	0x000000FFU
#define CS42L43_REG_PLL_INT		0x0001B00CU
#define CS42L43_REG_PLL_INT_SHADOW	0x0001B30CU
#define CS42L43_PLL_READY		0x00000001U
#define CS42L43_PLL_TIMEOUT_MS		200U
#define CS42L43_PLL_POLL_MS		5U
#define CS42L43_PLL_SWITCH_DELAY_US	5U

/* The headphone route: the mixer core, the mixers, the amplifier and the volume. */
#define CS42L43_REG_BLOCK_EN6		0x00010114U
#define CS42L43_REG_BLOCK_EN8		0x0001011CU
#define CS42L43_REG_AMP3MIX_INPUT1	0x0000C640U
#define CS42L43_REG_AMP4MIX_INPUT1	0x0000C650U
#define CS42L43_MIXER_VOL_0DB		0x00800000U
#define CS42L43_MIXER_SRC_DP5RX1	0x00000028U
#define CS42L43_MIXER_SRC_DP5RX2	0x00000029U
#define CS42L43_MIXER_SRC_DP6RX1	0x0000002AU
#define CS42L43_MIXER_SRC_DP6RX2	0x0000002BU
#define CS42L43_REG_HPPATHVOL		0x0001700CU
#define CS42L43_HPPATHVOL_MUTE		0x011B011BU
#define CS42L43_HPPATHVOL_RIGHT_SHIFT	16U
#define CS42L43_HPPATHVOL_STEP_MASK	0x000001FFU
#define CS42L43_HPPATHVOL_STEPS_BELOW	229U

/* The register code of the lowest volume step, which stands for silence. */
#define CS42L43_VOLUME_LOWEST_CODE	0x0000011BU

/* The status of the headphone amplifier's start and stop. */
#define CS42L43_REG_MSM_INT		0x0001B018U
#define CS42L43_REG_MSM_INT_SHADOW	0x0001B318U
#define CS42L43_HP_STARTUP_DONE		0x00000800U
#define CS42L43_HP_SHUTDOWN_DONE	0x00000400U
#define CS42L43_HP_POLL_MS		10U
#define CS42L43_HP_TIMEOUT_MS		2000U

/*
 * The serial port toward the speaker amplifiers: the codec provides the bit
 * clock and the frame clock, in I2S format, four 16-bit slots of a frame at
 * 48 kHz, so the bit clock is 3.072 MHz.
 *
 * The bit clock is the internal 24.576 MHz clock times N over M, with N = 1
 * and M = 8 in the clock configuration register's fields (bits 25:16 and
 * 9:0).  The frame clock register holds the frame length in bit clocks, 64,
 * and the register that counts bit clocks per frame holds it shifted left by
 * one.  Both frame clock polarities are inverted.  The data control register
 * keeps its reset bits 5:4 and sets the start delay to 2 (the I2S delay).
 * Each of the two transmit channels is 16 bits wide (the field holds the
 * width less one in bits 20:16) at slot position 0, the right one on the
 * second phase.
 */
#define CS42L43_REG_ASP_CLK_CONFIG1	0x00007058U
#define CS42L43_ASP_CLK_CONFIG1_VALUE	0x00010008U
#define CS42L43_REG_ASP_CLK_CONFIG2	0x0000705CU
#define CS42L43_ASP_PROVIDER		0x00000002U
#define CS42L43_REG_ASP_CTRL		0x0000A000U
#define CS42L43_ASP_CTRL_I2S		0x00000000U
#define CS42L43_ASP_FSYNC_EN		0x00000001U
#define CS42L43_ASP_BCLK_EN		0x00000002U
#define CS42L43_REG_ASP_FSYNC_CTRL1	0x0000A004U
#define CS42L43_ASP_FRAME_BCLKS		64U
#define CS42L43_REG_ASP_FSYNC_CTRL3	0x0000A00CU
#define CS42L43_ASP_FSYNC_INVERT	0x00000003U
#define CS42L43_REG_ASP_FSYNC_CTRL4	0x0000A010U
#define CS42L43_ASP_BCLKS_SHIFT		1U
#define CS42L43_REG_ASP_DATA_CTRL	0x0000A018U
#define CS42L43_ASP_DATA_CTRL_VALUE	0x00000032U
#define CS42L43_REG_ASP_TX_EN		0x0000A024U
#define CS42L43_ASP_TX_BOTH		0x00000003U
#define CS42L43_REG_ASP_TX_CH1_CTRL	0x0000A068U
#define CS42L43_ASP_TX_CH1_VALUE	0x000F0000U
#define CS42L43_REG_ASP_TX_CH2_CTRL	0x0000A06CU
#define CS42L43_ASP_TX_CH2_VALUE	0x000F0001U

/*
 * The transmit inputs of the serial port and the sources the speaker takes
 * from the playback port.  The speaker takes the same playback port as the
 * headphone (port 5); to take port 6 instead, the two source values below
 * are the only constants to change.
 */
#define CS42L43_REG_ASPTX1_INPUT	0x0000C200U
#define CS42L43_REG_ASPTX2_INPUT	0x0000C210U
#define CS42L43_SPEAKER_SRC_LEFT	CS42L43_MIXER_SRC_DP5RX1
#define CS42L43_SPEAKER_SRC_RIGHT	CS42L43_MIXER_SRC_DP5RX2
#define CS42L43_ASPTX_SRC_NONE		0x00000000U

/*
 * What the boot procedure does next: nothing more (done), load the patch,
 * release the processor to its next stage, hand the processor over to the
 * host and reset, or ask the processor for a patch and reset.
 */
#define CS42L43_BOOT_ACTION_DONE	0U
#define CS42L43_BOOT_ACTION_LOAD_PATCH	1U
#define CS42L43_BOOT_ACTION_RELEASE	2U
#define CS42L43_BOOT_ACTION_DISABLE	3U
#define CS42L43_BOOT_ACTION_REQUEST	4U

/*
 * The SPI master block.
 *
 * The master clocks the two speaker amplifiers.  BLOCK_EN2 enables it.  Its
 * transfers go through a 16-byte FIFO in each direction, one transfer being
 * a write phase or a read phase with its own length.
 */
#define CS42L43_REG_BLOCK_EN2		0x00010104U
#define CS42L43_SPI_MSTR_EN		0x00000001U

#define CS42L43_REG_SPI_CLK_CONFIG1	0x00016004U
#define CS42L43_REG_SPI_CONFIG1		0x00016010U
#define CS42L43_REG_SPI_CONFIG2		0x00016014U
#define CS42L43_REG_SPI_CONFIG3		0x00016018U
#define CS42L43_REG_SPI_CONFIG4		0x00016024U
#define CS42L43_REG_TRAN_CONFIG1	0x00016200U
#define CS42L43_REG_TRAN_CONFIG3	0x00016208U
#define CS42L43_REG_TRAN_CONFIG4	0x0001620CU
#define CS42L43_REG_TRAN_CONFIG5	0x00016220U
#define CS42L43_REG_TRAN_CONFIG6	0x00016224U
#define CS42L43_REG_TRAN_CONFIG7	0x00016228U
#define CS42L43_REG_TRAN_CONFIG8	0x0001622CU
#define CS42L43_REG_TRAN_STATUS1	0x00016300U
#define CS42L43_REG_TX_DATA		0x00016400U
#define CS42L43_REG_RX_DATA		0x00016600U

/* SPI_CONFIG1: the internal chip select the master drives, in bits 2:0. */
#define CS42L43_SPI_SS_SEL_NATIVE	0x00000000U
#define CS42L43_SPI_SS_SEL_NONE		0x00000001U

/* SPI_CONFIG2: forces the selected internal chip select active. */
#define CS42L43_SPI_SS_FRC		0x00000001U

/* SPI_CONFIG4: lets the master stall the clock when a FIFO is not ready. */
#define CS42L43_SPI_STALL_ENA		0x00010000U

/* TRAN_CONFIG1: starts the transfer whose length and command are set. */
#define CS42L43_SPI_START		0x00000001U

/* TRAN_CONFIG3: the command of a transfer, 0 for a write and 1 for a read. */
#define CS42L43_SPI_CMD_WRITE		0x00000000U
#define CS42L43_SPI_CMD_READ		0x00000001U

/* TRAN_CONFIG8: tells the master a block of the FIFO is filled or emptied. */
#define CS42L43_SPI_TX_DONE		0x00000001U
#define CS42L43_SPI_RX_DONE		0x00000010U

/* TRAN_STATUS1: the master asks for the next transmit block or has a receive block. */
#define CS42L43_SPI_TX_REQUEST		0x00000001U
#define CS42L43_SPI_RX_REQUEST		0x00000010U

/*
 * The master's clock: the index of the divider that brings the 49.152 MHz
 * root under the amplifiers' 11 MHz limit (49.152 MHz divided by 6 is
 * 8.192 MHz), the FIFO size and the longest transfer.
 */
#define CS42L43_SPI_CLK_DIV_INDEX	3U
#define CS42L43_SPI_FIFO_BYTES		16U
#define CS42L43_SPI_MAX_BYTES		65532U

/*
 * The pins: GPIO1 acts as the chip select of the first amplifier.  FN_SEL
 * bit 0 makes the pin a GPIO, and GPIO_CTRL1 holds its direction (bit 0, 0
 * for an output) and its level (bit 8, which is 0 while the chip is selected).
 */
#define CS42L43_REG_GPIO_CTRL1		0x00006034U
#define CS42L43_REG_GPIO_FN_SEL		0x00006040U
#define CS42L43_GPIO1_FN_SEL		0x00000001U
#define CS42L43_GPIO1_DIR		0x00000001U
#define CS42L43_GPIO1_LVL		0x00000100U

#endif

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
 *
 * The SPI master block at the end of the file follows Linux 7.1
 * include/linux/mfd/cs42l43-regs.h (CS42L43_SPI_CLK_CONFIG1,
 * CS42L43_SPI_CONFIG1 to CONFIG4, CS42L43_TRAN_CONFIG1 to CONFIG8,
 * CS42L43_TRAN_STATUS1, CS42L43_TX_DATA, CS42L43_RX_DATA, CS42L43_BLOCK_EN2,
 * CS42L43_GPIO_CTRL1, CS42L43_GPIO_FN_SEL and their field masks) and
 * drivers/spi/spi-cs42l43.c (the root clock, the divider table and the FIFO
 * size).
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

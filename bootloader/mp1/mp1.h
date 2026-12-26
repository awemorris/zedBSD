/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The addresses, card layout, hand-off formats and functions that the two
 * stages of the Moonphaser SoC v1 boot loader share.
 *
 * Every number of the memory map and the card layout here is also in the two
 * linker scripts or in tools/mp1-stage.py; change them together.
 */

#ifndef KERN_BOOTLOADER_MP1_MP1_H
#define KERN_BOOTLOADER_MP1_MP1_H

#include <stddef.h>
#include <stdint.h>

/*
 * The devices of the SoC that the loader touches.
 *
 * Values referenced: Lumiere GPU b74b1723 fw/bootrom-moonphaser/bootrom.c
 * (UART0_BASE, SYSREGS_BASE, SDIO_BASE),
 * rtl/soc/mp1/sysregs/mp_sysregs.v (the register map) and
 * rtl/soc/mp1/mpu/mpu-ultrascale+/interrupt/sukuna_clint.v (the mtime offset,
 * and that mtime counts the CPU clock).
 */
#define MP1_UART_BASE			0x10000000UL
#define MP1_SYSREGS_LED			0x1001000CUL
#define MP1_SYSREGS_CPU_HZ		0x10010018UL
#define MP1_SYSREGS_PERIPH_HZ		0x1001001CUL
#define MP1_SDIO_BASE			0x10020000UL
#define MP1_CLINT_MTIME			0x0200BFF8UL

/* The LED register takes the pattern from software while this bit is set. */
#define MP1_LED_SOFTWARE		0x100U

/*
 * The SysRegs report the clock rates.  A report outside this range is not
 * believed: the loader assumes a rate above the current one instead, so that
 * the time limits come out longer and the card clock slower, never the other
 * way, and the device tree keeps the rate it has.
 *
 * Values referenced: Lumiere GPU b74b1723
 * boards/soc-mp1-xcku5p/lib/moonphaser_clk.v (CPU_DIVIDE and PER_DIVIDE, the
 * current 200 MHz and 100 MHz).
 */
#define MP1_CLOCK_HZ_MIN		10000000U
#define MP1_CLOCK_HZ_MAX		1000000000U
#define MP1_CPU_HZ_ASSUMED		400000000U
#define MP1_PERIPH_HZ_ASSUMED		200000000U

/*
 * The card layout in 512-byte blocks: the ROM's blocks 64 to 95 (stage 1),
 * stage 2 at 96, its copy at 1056, each slot up to 960 blocks, and the first
 * partition at 2048.  All of it lies past the entries of a GPT of 128
 * partitions.
 */
#define MP1_STAGE2_LBA			96U
#define MP1_STAGE2_COPY_LBA		1056U
#define MP1_STAGE2_MAX_BYTES		491520U
#define MP1_PARTITION_LBA		2048U
#define MP1_BLOCK_BYTES			512U

/*
 * Where stage 2 puts the system, and the most bytes each part may take.  The
 * firmware takes the first MiB of the memory, the device tree the half MiB
 * after it less 4 KiB that the firmware may add to it, the kernel begins at
 * 2 MiB, and the ramdisk ends below the loader at 0xBF000000.  The kernel's
 * file has no limit of its own, because it carries its symbols; the memory it
 * takes is bounded by the check of its ELF headers (16 MiB).
 */
#define MP1_SBI_ADDRESS			0x80000000ULL
#define MP1_SBI_MAX_BYTES		1048576U
#define MP1_DEVICE_TREE_ADDRESS		0x80100000ULL
#define MP1_DEVICE_TREE_MAX_BYTES	520192U
#define MP1_KERNEL_ADDRESS		0x80200000ULL
#define MP1_RAMDISK_ADDRESS		0x88000000ULL
#define MP1_RAMDISK_MAX_BYTES		922746880U
#define MP1_CONFIG_MAX_BYTES		4096U

/* The memory the two stages use. */
#define MP1_RECORD_ADDRESS		0xBF010000UL
#define MP1_STAGE2_LOAD			0xBF020000UL

/* The stage 2 header: magic "MPS2", version 1, 64 bytes at the image's start. */
#define MP1_STAGE2_MAGIC		0x3253504DU
#define MP1_STAGE2_VERSION		1U
#define MP1_STAGE2_HEADER_BYTES		64U
#define MP1_STAGE2_HEADER_CRC_BYTES	60U

/* The record stage 1 hands to stage 2: magic "MPH1", version 1. */
#define MP1_RECORD_MAGIC		0x3148504DU
#define MP1_RECORD_VERSION		1U

/* The LED codes of the two stages; each names what stopped the boot. */
#define MP1_LED_STAGE1_SD		0xB1U
#define MP1_LED_STAGE2			0xB2U
#define MP1_LED_SD_READ			0xC1U
#define MP1_LED_PARTITION		0xC2U
#define MP1_LED_CONFIG			0xC3U
#define MP1_LED_FILE			0xC4U
#define MP1_LED_KERNEL			0xC5U
#define MP1_LED_DEVICE_TREE		0xC6U
#define MP1_LED_EXCEPTION		0xCFU

/*
 * The first 64 bytes of a stage 2 image, little endian.  The header checksum
 * covers the bytes before it, the payload checksum the bytes after the header
 * up to size.
 */
struct mp1_stage2_header {
	uint32_t magic;
	uint32_t version;
	uint32_t size;
	uint32_t entry;
	uint32_t load_low;
	uint32_t load_high;
	uint32_t payload_crc;
	uint32_t reserved[8];
	uint32_t header_crc;
};

/*
 * What stage 1 learned about the card and passes to stage 2 in memory, so that
 * stage 2 goes on without initializing the card again.
 */
struct mp1_record {
	uint32_t magic;
	uint32_t version;
	uint32_t size;
	uint32_t block_addressed;
	uint32_t rca;
	uint32_t copy;
};

/*
 * A card that has been initialized: how it is addressed, its relative address
 * and what the controller was told last.
 */
struct mp1_sd_card {
	uint32_t block_addressed;
	uint32_t rca;
	uint32_t control;
	uint32_t clock_hz;
};

/* The outcome of an SD call; every value but OK is a failure. */
enum mp1_sd_result {
	MP1_SD_OK = 0,
	MP1_SD_BAD_ARGUMENT,
	MP1_SD_HOST_ERROR,
	MP1_SD_NO_CARD,
	MP1_SD_NO_RESPONSE,
	MP1_SD_RESPONSE_CRC,
	MP1_SD_DATA_TIMEOUT,
	MP1_SD_DATA_CRC,
	MP1_SD_CARD_ERROR,
	MP1_SD_UNUSABLE_CARD,
	MP1_SD_NOT_READY
};

/* The device accesses. */

/* Reads one 32-bit device register. */
static __inline uint32_t
mp1_read32(
	uintptr_t address)
{
	/* The register is read once, in the order of the program. */
	return *(volatile uint32_t *)address;
}

/* Writes one 32-bit device register. */
static __inline void
mp1_write32(
	uintptr_t address,
	uint32_t value)
{
	/* The register is written once, in the order of the program. */
	*(volatile uint32_t *)address = value;
}

/* Reads the free-running time counter. */
static __inline uint64_t
mp1_time(void)
{
	/* The counter is 64 bits wide and never wraps in a boot. */
	return *(volatile uint64_t *)MP1_CLINT_MTIME;
}

/* The clocks of the SoC. */

/* Reads a clock rate from the SysRegs, or the assumed rate if it is not one. */
static __inline uint32_t
mp1_clock_hz(
	uintptr_t address,
	uint32_t assumed)
{
	uint32_t hz;

	/* A rate that no clock of the SoC can have is replaced. */
	hz = mp1_read32(address);
	if (hz < MP1_CLOCK_HZ_MIN || hz > MP1_CLOCK_HZ_MAX)
		return assumed;

	/* The rate the hardware reports. */
	return hz;
}

/* Converts milliseconds to ticks of mtime, which counts the CPU clock. */
static __inline uint64_t
mp1_ticks(
	uint32_t milliseconds)
{
	uint32_t hz;

	/* The counter runs at the reported CPU rate. */
	hz = mp1_clock_hz(MP1_SYSREGS_CPU_HZ, MP1_CPU_HZ_ASSUMED);

	/* Whole ticks per millisecond are exact enough for a time limit. */
	return (uint64_t)milliseconds * (hz / 1000U);
}

/* The serial console (uart.c). */
void mp1_uart_putc(char character);
void mp1_uart_puts(const char *text);
void mp1_uart_put_decimal(uint64_t value);
void mp1_uart_put_hex(uint64_t value, uint32_t digits);

/* The checksum of the stage 2 image (crc32.c). */
uint32_t mp1_crc32(const void *data, size_t bytes);

/* Stopping (stop.c); only mp1_stop_begin() returns. */
void mp1_wait(void) __attribute__((noreturn));
void mp1_halt(uint32_t led) __attribute__((noreturn));
void mp1_stop(uint32_t led, const char *what, const char *how) __attribute__((noreturn));
void mp1_stop_begin(uint32_t led);	/* returns; the caller writes its line and calls mp1_wait() */
void mp1_trap(uint64_t cause, uint64_t pc, uint64_t value) __attribute__((noreturn));

/* The SD card (sd.c); mp1_sd_read has the shape of the file system reader's block read. */
int mp1_sd_init(struct mp1_sd_card *card);
void mp1_sd_resume(struct mp1_sd_card *card, uint32_t block_addressed, uint32_t rca);
int mp1_sd_read(void *context, uint64_t lba, uint32_t blocks, void *buffer);
const char *mp1_sd_result_name(int result);

#endif

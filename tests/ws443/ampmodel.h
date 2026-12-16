/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake CS35L56 amplifier and the codec's SPI master.
 *
 * An amp keeps a table of 32-bit registers by address.  A soft reset
 * returns every register to its default, so a value written before the reset
 * is seen gone.  A transfer that arrives while the reset is in progress is a
 * test failure.  Time is the fake kernel's virtual clock.  The SPI master and
 * the two amplifiers behind it are further down.
 */

#ifndef ACE_TEST_AMPMODEL_H
#define ACE_TEST_AMPMODEL_H

#include <stddef.h>
#include <stdint.h>

#define AMPMODEL_REGISTERS_MAX	128U

/*
 * The amplifier's memory windows: ranges of addresses whose words read as
 * written (0 before the first write), standing for the program and data
 * memories the firmware downloads write.  MEM_MAX words can be written in all.
 */
#define AMPMODEL_WINDOWS_MAX	8U
#define AMPMODEL_MEM_MAX	4096U

struct ampmodel_register {
	uint32_t address;
	uint32_t value;
	uint32_t reset_value;
	int present;
};

struct ampmodel_window {
	uint32_t base;
	uint32_t size;
};

struct ampmodel_word {
	uint32_t address;
	uint32_t value;
};

struct ampmodel {
	struct ampmodel_register reg[AMPMODEL_REGISTERS_MAX];
	unsigned reg_count;
	struct ampmodel_window window[AMPMODEL_WINDOWS_MAX];
	unsigned window_count;
	struct ampmodel_word mem[AMPMODEL_MEM_MAX];
	unsigned mem_count;
	uint64_t reset_until_us;
	unsigned transfers;
};

void
ampmodel_init(
	struct ampmodel *model);

/*
 * Declares a register with the value it has after a reset.
 */
void
ampmodel_define(
	struct ampmodel *model,
	uint32_t address,
	uint32_t reset_value);

/*
 * Declares a memory window of size bytes at base.  A word of a window that no
 * register covers reads the value last written, 0 if none.
 */
void
ampmodel_window_define(
	struct ampmodel *model,
	uint32_t base,
	uint32_t size);

/*
 * The value last written to a word of a window, 0 if none, and whether the
 * word was written at all.
 */
uint32_t
ampmodel_mem_value(
	const struct ampmodel *model,
	uint32_t address,
	int *written);

/*
 * Reads and writes a register.  An address that is not defined, and a
 * transfer during a reset, are failures.  Returns 0 or an errno.
 */
int
ampmodel_read(
	struct ampmodel *model,
	uint32_t address,
	uint32_t *value);

int
ampmodel_write(
	struct ampmodel *model,
	uint32_t address,
	uint32_t value);

/*
 * Starts a soft reset: every register returns to its default and transfers
 * are refused for duration_us of virtual time.
 */
void
ampmodel_soft_reset(
	struct ampmodel *model,
	unsigned duration_us);

/*
 * Sets a register without a transfer: the test's way to give a register a
 * value before the driver runs.  An address that is not defined is a failure.
 */
void
ampmodel_set(
	struct ampmodel *model,
	uint32_t address,
	uint32_t value);

/*
 * The SPI master of the codec and the two amplifiers behind it.
 *
 * The master is the register block the codec's SoundWire peripheral exposes
 * at 0x16004 to 0x16600 (with the enable at 0x10104 and the pin registers at
 * 0x6034 and 0x6040).  The model gives those registers the meaning the
 * hardware does: a transfer starts with TRAN_CONFIG1, the FIFO moves a block
 * of at most 16 bytes at a time, the master answers each block after a
 * delay, a chip select is the level of GPIO1 (the first amplifier, active
 * low) or the master's own select forced by SPI_CONFIG2 (the second), and a
 * frame is what was clocked between the chip select going active and
 * inactive.  Every rule the driver must keep is a test failure here: a start
 * with the master not enabled or not set up, no chip or two chips selected,
 * a TX_DATA write before the master took the previous block, more than four
 * words in a block, a block that was not filled or emptied completely.
 *
 * A frame to an amplifier is decoded as the amplifier's SPI protocol: a write
 * is a 32-bit big-endian address, two bytes of padding and one or more
 * 32-bit big-endian values for the consecutive registers; a read is the
 * address with the top bit set and the padding, then the values.  In raw mode
 * a frame is only recorded, and a read returns the bytes seed, seed + 1, ...
 * The transfers of either amplifier during a reset are a failure.
 */
#define AMPSPI_FRAME_BYTES	2048U
#define AMPSPI_RECORD_BYTES	64U
#define AMPSPI_FRAMES_MAX	512U
#define AMPSPI_WRITES_MAX	2048U
#define AMPSPI_ACCESSES_MAX	16384U

struct sdwmodel;
struct mutex;

/* One frame: the bytes sent and how many were received. */
struct ampspi_frame {
	unsigned cs;
	unsigned complete;
	size_t tx_len;
	size_t rx_len;
	uint8_t tx[AMPSPI_RECORD_BYTES];
	unsigned tx_sum;
	uint64_t time_us;
};

/* One write to a register of the master, in order. */
struct ampspi_write {
	uint32_t address;
	uint32_t value;
};

/* One register access to an amplifier, in order. */
struct ampspi_access {
	unsigned amp;
	unsigned write;
	uint32_t address;
	uint32_t value;
	uint64_t time_us;
	uint64_t begin_us;
};

/* What a test says about one amplifier. */
struct ampspi_amp_config {
	uint32_t devid;
	uint32_t revid;
	uint32_t otpid;
	uint32_t restrict_sts;
	uint32_t protection_before;
	uint32_t protection_after;
	uint32_t fw_ver_before;
	uint32_t fw_ver_after;
	uint32_t halo_before;
	uint32_t halo_after;
	unsigned mbox_delay_us;
	unsigned boot_delay_us;
	unsigned halo_delay_us;
	uint32_t mbox_answer;
	int asleep;

	/*
	 * The firmware's behaviour after boot, 0 for the simple form.
	 * cmd_delay_us: how long a mailbox command stays in MBOX_1 before the
	 * firmware takes it.  ps_delay_us: how long the power state takes to
	 * change after a play or a pause.  mbox_stuck: the firmware never takes
	 * a command.  ps_stuck: the power state never changes.  shutdown_stuck:
	 * the shutdown state never comes.  patched_protection and
	 * patched_protection_set: the protection status after a reset that
	 * followed a write into the program memory.
	 */
	unsigned cmd_delay_us;
	unsigned ps_delay_us;
	int mbox_stuck;
	int ps_stuck;
	int shutdown_stuck;
	uint32_t patched_protection;
	int patched_protection_set;

	/* The 12 bytes of the one-time-programmable unique identifier, in the order they are read. */
	uint8_t otp[12];
};

#define AMPSPI_EVENTS_MAX	8U

/* A register change that happens at a time: a command taken, a state reached. */
struct ampspi_event {
	int active;
	uint64_t at_us;
	uint32_t address;
	uint32_t value;
};

struct ampspi_chip {
	struct ampspi_amp_config config;
	struct ampspi_event event[AMPSPI_EVENTS_MAX];
	unsigned patched;
	unsigned down;
	unsigned reinits;
	unsigned plays;
	unsigned pauses;
	unsigned configured;
	unsigned awake;
	unsigned wake_seen;
	uint64_t wake_first_us;
	uint64_t ready_at_us;
	unsigned reset_started;
	unsigned boot_pending;
	uint64_t mbox_at_us;
	uint64_t halo_at_us;
	uint32_t halo_reg;
	uint32_t pm_reg;
	unsigned first_boot_pending;
	uint64_t first_boot_at_us;
};

struct ampspi {
	struct sdwmodel *sdw;
	unsigned slot;
	struct ampmodel amp[2];
	struct ampspi_chip chip[2];

	/* The stored registers of the master. */
	uint32_t reg[16];

	/* The delay of the master's answer to each block, and a stuck master. */
	unsigned block_delay_us;
	int stuck;

	/* Raw mode and the byte a raw read starts with. */
	int raw;
	uint8_t raw_seed;

	/* The transfer in progress. */
	int selected;
	int phase;
	int frame_read;
	size_t frame_len;
	size_t frame_rx_len;
	uint8_t frame[AMPSPI_FRAME_BYTES];
	unsigned frame_sum;
	size_t tx_total;
	size_t tx_done;
	unsigned tx_words;
	uint8_t tx_block[16];
	uint64_t tx_ack_at_us;
	int tx_ack;
	size_t rx_total;
	size_t rx_done;
	unsigned rx_words_read;
	uint64_t rx_ready_at_us;
	int rx_ready;
	uint8_t rx_data[AMPSPI_FRAME_BYTES];
	uint8_t rx_block[16];
	uint32_t word_cache;

	/* The lock every register access of the master must be made under, or NULL. */
	struct mutex *lock;

	/* The times of the status reads (the first 512), and of the last end-of-block write. */
	uint64_t status_times[512];
	unsigned status_count;
	uint64_t done_us;
	uint64_t frame_begin_us;

	/* What the amplifier work must not run into. */
	uint64_t quiet_until_us;

	/* The record. */
	struct ampspi_frame frames[AMPSPI_FRAMES_MAX];
	unsigned frame_count;
	struct ampspi_write writes[AMPSPI_WRITES_MAX];
	unsigned write_count;
	struct ampspi_access accesses[AMPSPI_ACCESSES_MAX];
	unsigned access_count;
	unsigned started;
};

/*
 * Puts the model behind the peripheral in a slot of the SoundWire model.
 * The registers of the master start at their reset values: every one 0
 * except the pin control, whose pin is an input.
 */
void
ampspi_init(
	struct ampspi *spi,
	struct sdwmodel *sdw,
	unsigned slot);

/*
 * Defines the registers of one amplifier from what the test gives: the B0
 * revision has the B0 status words and every other revision the later ones.
 * A register of the other table is not in the amplifier.
 */
void
ampspi_amp_setup(
	struct ampspi *spi,
	unsigned index,
	const struct ampspi_amp_config *config);

/*
 * The stored value of a register of the master, and of an amplifier.
 */
uint32_t
ampspi_reg(
	const struct ampspi *spi,
	uint32_t address);

uint32_t
ampspi_amp_value(
	const struct ampspi *spi,
	unsigned index,
	uint32_t address);

#endif

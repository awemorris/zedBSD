/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS42L43 SPI master of the Intel ACE audio driver.
 *
 * Every register of the master is a 32-bit register of the codec, reached
 * through the SoundWire bus.  A transfer is a chip select that is raised for
 * the whole of it, a write phase, a read phase and the release of the chip
 * select.
 *
 * Procedure referenced: Linux 7.1 drivers/spi/spi-cs42l43.c
 * (cs42l43_spi_probe, cs42l43_prepare_message, cs42l43_set_cs,
 * cs42l43_transfer_one, cs42l43_spi_tx, cs42l43_spi_rx) and
 * drivers/pinctrl/cirrus/pinctrl-cs42l43.c (cs42l43_pin_set_mux,
 * cs42l43_gpio_set, cs42l43_gpio_set_direction).
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "ace-fn.h"
#include "ace-internal.h"
#include "cs42l43-fn.h"
#include "cs42l43-regs.h"
#include "cs42l43-spi.h"

/* The time the master has to ask for the next block of a transfer, in microseconds. */
#define SPI_BLOCK_TIMEOUT_US	5000U

/* The first part of a wait is a busy wait of this length, in microseconds. */
#define SPI_SPIN_BUDGET_US	400U

/* The pause of a busy wait step and of a sleeping wait step, in microseconds. */
#define SPI_SPIN_STEP_US	20U
#define SPI_SLEEP_STEP_US	1000U

/* The chip selects the master drives. */
#define SPI_CS_COUNT		2U

/* The hooks of the control bus, which the table below names. */
static void spi_ctrl_lock(void *context);
static int spi_ctrl_trylock(void *context);
static void spi_ctrl_unlock(void *context);
static int spi_ctrl_transfer(void *context, unsigned select, const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len);
static const struct drv_ace_io *spi_ctrl_io(void *context);

/*
 * The control bus the codec lends to the amplifiers beneath it.
 *
 * The hooks act on the codec that a copy of this record names as its context;
 * the record itself is constant and has none.
 */
const struct ace_ctrl_bus cs42l43_spi_ctrl_bus = {
	spi_ctrl_lock,
	spi_ctrl_trylock,
	spi_ctrl_unlock,
	spi_ctrl_transfer,
	spi_ctrl_io,
	NULL
};

/* Forward declarations of the static functions. */
static int spi_read(struct cs42l43 *codec, uint32_t address, uint32_t *value);
static int spi_write(struct cs42l43 *codec, uint32_t address, uint32_t value);
static int spi_status_wait(struct cs42l43 *codec, uint32_t mask);
static int spi_setup_locked(struct cs42l43 *codec);
static int spi_select(struct cs42l43 *codec, unsigned cs);
static int spi_deselect(struct cs42l43 *codec, unsigned cs);
static int spi_release_held(struct cs42l43 *codec);
static int spi_write_phase(struct cs42l43 *codec, const uint8_t *tx, size_t length);
static int spi_read_phase(struct cs42l43 *codec, uint8_t *rx, size_t length);
static uint32_t spi_word_pack(const uint8_t *bytes, size_t count);
static void spi_word_unpack(uint32_t word, uint8_t *bytes, size_t count);

/*
 * Sets up the SPI master.
 */
int
cs42l43_spi_init(
	struct cs42l43 *codec)
{
	int error;

	/* Refuses a codec that is not bound to a bus. */
	if (codec == NULL || codec->bus == NULL)
		return EINVAL;

	/* The master's registers are written under the bus lock of the master. */
	mutex_lock(&codec->spi_mutex);

	error = spi_setup_locked(codec);

	mutex_unlock(&codec->spi_mutex);

	/* Reports the register access that failed. */
	if (error != 0)
		return error;

	/* Succeeded: the master is enabled and its pins are set up. */
	return 0;
}

/*
 * Takes the SPI bus.
 */
void
cs42l43_spi_lock(
	struct cs42l43 *codec)
{
	/* Waits for whoever is using the bus. */
	mutex_lock(&codec->spi_mutex);
}

/*
 * Releases the SPI bus.
 */
void
cs42l43_spi_unlock(
	struct cs42l43 *codec)
{
	/* Lets the next user in. */
	mutex_unlock(&codec->spi_mutex);
}

/*
 * Tries to take the SPI bus without waiting.
 */
int
cs42l43_spi_trylock(
	struct cs42l43 *codec)
{
	int taken;

	/* Takes the bus only if nobody is using it. */
	taken = mutex_trylock(&codec->spi_mutex);
	if (taken == 0)
		return EBUSY;

	/* Succeeded: the caller holds the bus. */
	return 0;
}

/*
 * Performs one half-duplex SPI transfer: it sends tx, then receives rx.
 */
int
cs42l43_spi_transfer(
	struct cs42l43 *codec,
	unsigned cs,
	const uint8_t *tx,
	size_t tx_len,
	uint8_t *rx,
	size_t rx_len)
{
	int error;
	int release;

	/* Refuses a transfer to a chip select the master does not have. */
	if (codec == NULL || codec->bus == NULL || cs >= SPI_CS_COUNT)
		return EINVAL;

	/* Each part is bounded first, so the sum cannot overflow. */
	if (tx_len > CS42L43_SPI_MAX_BYTES || rx_len > CS42L43_SPI_MAX_BYTES)
		return EINVAL;

	/* An empty transfer and one over the master's limit are refused. */
	if (tx_len + rx_len == 0U || tx_len + rx_len > CS42L43_SPI_MAX_BYTES)
		return EINVAL;

	/* A part with bytes needs a buffer. */
	if ((tx_len != 0U && tx == NULL) || (rx_len != 0U && rx == NULL))
		return EINVAL;

	/* The caller keeps the bus for the whole transfer. */
	ACE_ASSERT_HELD(&codec->spi_mutex);

	/* An amplifier an earlier transfer left selected would take this frame for the rest of that one. */
	error = spi_release_held(codec);
	if (error != 0)
		return error;

	/* Raises the chip select of the amplifier. */
	error = spi_select(codec, cs);
	if (error != 0)
		return error;

	/* Sends the bytes that address the register or carry its value. */
	if (tx_len != 0U)
		error = spi_write_phase(codec, tx, tx_len);

	/* Then receives the bytes of a read. */
	if (error == 0 && rx_len != 0U)
		error = spi_read_phase(codec, rx, rx_len);

	/*
	 * The chip select is released after a failure too, so the amplifier
	 * does not stay selected.  A codec that left the bus does not take the
	 * release, and one that comes back without a reset still has the
	 * select asserted, so the release stays owed.
	 */
	release = spi_deselect(codec, cs);
	if (release == 0)
		codec->spi_held &= ~(1U << cs);
	if (error == 0)
		error = release;

	/* Reports the first failure. */
	if (error != 0)
		return error;

	/* Succeeded: the amplifier saw one complete frame. */
	return 0;
}

/*
 * Reads a register of the codec through the bus.
 */
static int
spi_read(
	struct cs42l43 *codec,
	uint32_t address,
	uint32_t *value)
{
	int error;

	/* Reads the register on the codec's device number. */
	error = sdw_bus_read32(codec->bus, codec->dev_num, address, value);
	if (error != 0)
		return error;

	/* Succeeded: *value holds the register. */
	return 0;
}

/*
 * Writes a register of the codec through the bus.
 */
static int
spi_write(
	struct cs42l43 *codec,
	uint32_t address,
	uint32_t value)
{
	int error;

	/* Writes the register on the codec's device number. */
	error = sdw_bus_write32(codec->bus, codec->dev_num, address, value);
	if (error != 0)
		return error;

	/* Succeeded: the register was written. */
	return 0;
}

/*
 * Waits until a bit of the transfer status is set.
 *
 * The status is read first and the clock looked at after, with one more read
 * once the time is up: a sleep can step over the end of the time, and the
 * condition may have been met while the caller slept.
 */
static int
spi_status_wait(
	struct cs42l43 *codec,
	uint32_t mask)
{
	const struct drv_ace_io *io;
	uint64_t started;
	uint64_t now;
	uint32_t status;
	int expired;
	int error;

	/* The time is measured with the bus's clock. */
	io = codec->bus->io;
	started = io->now_us(io->context);
	expired = 0;

	/* Reads the status until the bit is set or the time is up. */
	for (;;) {
		error = spi_read(codec, CS42L43_REG_TRAN_STATUS1, &status);
		if (error != 0)
			return error;

		/* Succeeded: the master is ready for the next block. */
		if ((status & mask) != 0U)
			return 0;

		/* The last look after the time ran out found nothing. */
		if (expired != 0)
			return ETIMEDOUT;

		/* The time is up: one more look, without waiting. */
		now = io->now_us(io->context);
		if (now - started >= SPI_BLOCK_TIMEOUT_US) {
			expired = 1;

			continue;
		}

		/* A block normally completes within a few microseconds, so wait busily first. */
		if (now - started < SPI_SPIN_BUDGET_US)
			io->spin_us(io->context, SPI_SPIN_STEP_US);
		else
			io->sleep_us(io->context, SPI_SLEEP_STEP_US);
	}
}

/*
 * Writes the master's configuration with the spi_mutex held.
 *
 * The block is enabled last, so a transfer cannot start before the rest is
 * in place.
 */
static int
spi_setup_locked(
	struct cs42l43 *codec)
{
	uint32_t word;
	int error;

	/* Sets the size of the two FIFO blocks. */
	error = spi_write(codec, CS42L43_REG_TRAN_CONFIG6, CS42L43_SPI_FIFO_BYTES - 1U);
	if (error != 0)
		return error;

	error = spi_write(codec, CS42L43_REG_TRAN_CONFIG7, CS42L43_SPI_FIFO_BYTES - 1U);
	if (error != 0)
		return error;

	/* Turns the watchdog off and lets the master stall the clock for a FIFO. */
	error = spi_write(codec, CS42L43_REG_SPI_CONFIG3, 0U);
	if (error != 0)
		return error;

	error = spi_write(codec, CS42L43_REG_SPI_CONFIG4, CS42L43_SPI_STALL_ENA);
	if (error != 0)
		return error;

	/* Divides the root clock so the amplifiers see 8.192 MHz. */
	error = spi_write(codec, CS42L43_REG_SPI_CLK_CONFIG1, CS42L43_SPI_CLK_DIV_INDEX);
	if (error != 0)
		return error;

	/* Gives GPIO1 to the first amplifier's chip select, keeping the other pins' functions. */
	error = spi_read(codec, CS42L43_REG_GPIO_FN_SEL, &word);
	if (error != 0)
		return error;

	error = spi_write(codec, CS42L43_REG_GPIO_FN_SEL, word | CS42L43_GPIO1_FN_SEL);
	if (error != 0)
		return error;

	/* Raises the level of the pin before it becomes an output, so the amplifier is not selected. */
	error = spi_read(codec, CS42L43_REG_GPIO_CTRL1, &word);
	if (error != 0)
		return error;

	word |= CS42L43_GPIO1_LVL;
	error = spi_write(codec, CS42L43_REG_GPIO_CTRL1, word);
	if (error != 0)
		return error;

	word &= ~CS42L43_GPIO1_DIR;
	error = spi_write(codec, CS42L43_REG_GPIO_CTRL1, word);
	if (error != 0)
		return error;

	/* The register value with the chip select idle is what a transfer starts from. */
	codec->spi_gpio = word;

	/* Releases the master's own chip select, which the second amplifier uses. */
	error = spi_write(codec, CS42L43_REG_SPI_CONFIG2, 0U);
	if (error != 0)
		return error;

	/* Both selects are released by the writes above. */
	codec->spi_held = 0;

	/* Enables the master. */
	error = spi_write(codec, CS42L43_REG_BLOCK_EN2, CS42L43_SPI_MSTR_EN);
	if (error != 0)
		return error;

	/* Succeeded: the master is ready for transfers. */
	return 0;
}

/*
 * Raises the chip select of an amplifier.
 *
 * The first amplifier is selected by the level of GPIO1, active low, and the
 * master's own select is moved to one that has no pin, so that pin stays
 * quiet.  The second amplifier is selected by the master's own select.
 */
static int
spi_select(
	struct cs42l43 *codec,
	unsigned cs)
{
	int error;

	/* Chip select 0 is the GPIO. */
	if (cs == 0U) {
		error = spi_write(codec, CS42L43_REG_SPI_CONFIG1, CS42L43_SPI_SS_SEL_NONE);
		if (error != 0)
			return error;

		/* The write may be taken even when it fails, so the release is owed from here. */
		codec->spi_held |= 1U << cs;
		error = spi_write(codec, CS42L43_REG_GPIO_CTRL1, codec->spi_gpio & ~CS42L43_GPIO1_LVL);
		if (error != 0)
			return error;

		/* Succeeded: the first amplifier is selected. */
		return 0;
	}

	/* Chip select 1 is the master's own. */
	error = spi_write(codec, CS42L43_REG_SPI_CONFIG1, CS42L43_SPI_SS_SEL_NATIVE);
	if (error != 0)
		return error;

	/* The write may be taken even when it fails, so the release is owed from here. */
	codec->spi_held |= 1U << cs;
	error = spi_write(codec, CS42L43_REG_SPI_CONFIG2, CS42L43_SPI_SS_FRC);
	if (error != 0)
		return error;

	/* Succeeded: the second amplifier is selected. */
	return 0;
}

/*
 * Releases the chip select of an amplifier.
 */
static int
spi_deselect(
	struct cs42l43 *codec,
	unsigned cs)
{
	int error;

	/* Chip select 0 goes back to the idle level of the pin. */
	if (cs == 0U) {
		error = spi_write(codec, CS42L43_REG_GPIO_CTRL1, codec->spi_gpio);
		if (error != 0)
			return error;

		/* Succeeded: the first amplifier is released. */
		return 0;
	}

	/* Chip select 1 is released by clearing the force bit. */
	error = spi_write(codec, CS42L43_REG_SPI_CONFIG2, 0U);
	if (error != 0)
		return error;

	/* Succeeded: the second amplifier is released. */
	return 0;
}

/*
 * Releases the chip selects that earlier transfers could not release.
 */
static int
spi_release_held(
	struct cs42l43 *codec)
{
	unsigned cs;
	int error;

	/* Releases each select that is owed; one that fails again stays owed. */
	for (cs = 0;
	     cs < SPI_CS_COUNT;
	     cs++) {
		if ((codec->spi_held & (1U << cs)) == 0U)
			continue;

		error = spi_deselect(codec, cs);
		if (error != 0)
			return error;

		codec->spi_held &= ~(1U << cs);
	}

	/* Succeeded: no amplifier is selected. */
	return 0;
}

/*
 * Packs up to four bytes into a FIFO word, the first byte lowest.
 */
static uint32_t
spi_word_pack(
	const uint8_t *bytes,
	size_t count)
{
	uint32_t word;
	size_t index;

	/* Bytes beyond count stay 0. */
	word = 0;
	for (index = 0;
	     index < count;
	     index++)
		word |= (uint32_t)bytes[index] << (8U * (unsigned)index);

	/* Succeeded: the packed word. */
	return word;
}

/*
 * Unpacks count bytes of a FIFO word, the first byte lowest.
 */
static void
spi_word_unpack(
	uint32_t word,
	uint8_t *bytes,
	size_t count)
{
	size_t index;

	/* Takes the bytes from the low end. */
	for (index = 0;
	     index < count;
	     index++)
		bytes[index] = (uint8_t)((word >> (8U * (unsigned)index)) & 0xFFU);
}

/*
 * Sends bytes: the length is set, the transfer started and the FIFO filled
 * block by block, each block being acknowledged before the next.
 */
static int
spi_write_phase(
	struct cs42l43 *codec,
	const uint8_t *tx,
	size_t length)
{
	size_t offset;
	size_t block;
	size_t part;
	size_t count;
	uint32_t word;
	int error;

	/* Sets the command and the length of the transfer, then starts it. */
	error = spi_write(codec, CS42L43_REG_TRAN_CONFIG3, CS42L43_SPI_CMD_WRITE);
	if (error != 0)
		return error;

	error = spi_write(codec, CS42L43_REG_TRAN_CONFIG4, (uint32_t)(length - 1U));
	if (error != 0)
		return error;

	error = spi_write(codec, CS42L43_REG_TRAN_CONFIG1, CS42L43_SPI_START);
	if (error != 0)
		return error;

	/* Fills the FIFO one block at a time. */
	offset = 0;
	while (offset < length) {
		block = length - offset;
		if (block > CS42L43_SPI_FIFO_BYTES)
			block = CS42L43_SPI_FIFO_BYTES;

		/* The block goes in as words, the last of which may be short. */
		for (part = 0;
		     part < block;
		     part += 4U) {
			count = block - part;
			if (count > 4U)
				count = 4U;

			word = spi_word_pack(tx + offset + part, count);
			error = spi_write(codec, CS42L43_REG_TX_DATA, word);
			if (error != 0)
				return error;
		}

		/* Tells the master the block is filled and waits for it to take it. */
		error = spi_write(codec, CS42L43_REG_TRAN_CONFIG8, CS42L43_SPI_TX_DONE);
		if (error != 0)
			return error;

		error = spi_status_wait(codec, CS42L43_SPI_TX_REQUEST);
		if (error != 0)
			return error;

		offset += block;
	}

	/* Succeeded: every byte was clocked out. */
	return 0;
}

/*
 * Receives bytes: the length is set, the transfer started and the FIFO
 * emptied block by block.
 */
static int
spi_read_phase(
	struct cs42l43 *codec,
	uint8_t *rx,
	size_t length)
{
	size_t offset;
	size_t block;
	size_t part;
	size_t count;
	uint32_t word;
	int error;

	/* Sets the command and the length of the transfer, then starts it. */
	error = spi_write(codec, CS42L43_REG_TRAN_CONFIG3, CS42L43_SPI_CMD_READ);
	if (error != 0)
		return error;

	error = spi_write(codec, CS42L43_REG_TRAN_CONFIG5, (uint32_t)(length - 1U));
	if (error != 0)
		return error;

	error = spi_write(codec, CS42L43_REG_TRAN_CONFIG1, CS42L43_SPI_START);
	if (error != 0)
		return error;

	/* Empties the FIFO one block at a time. */
	offset = 0;
	while (offset < length) {
		block = length - offset;
		if (block > CS42L43_SPI_FIFO_BYTES)
			block = CS42L43_SPI_FIFO_BYTES;

		/* Waits for the master to have the block. */
		error = spi_status_wait(codec, CS42L43_SPI_RX_REQUEST);
		if (error != 0)
			return error;

		/* The block comes out as words, the last of which may be short. */
		for (part = 0;
		     part < block;
		     part += 4U) {
			count = block - part;
			if (count > 4U)
				count = 4U;

			error = spi_read(codec, CS42L43_REG_RX_DATA, &word);
			if (error != 0)
				return error;

			spi_word_unpack(word, rx + offset + part, count);
		}

		/* Tells the master the block was taken. */
		error = spi_write(codec, CS42L43_REG_TRAN_CONFIG8, CS42L43_SPI_RX_DONE);
		if (error != 0)
			return error;

		offset += block;
	}

	/* Succeeded: every byte was received. */
	return 0;
}

/*
 * Takes the codec's SPI bus for a child of the codec.
 */
static void
spi_ctrl_lock(
	void *context)
{
	/* The context is the codec whose master the child reaches. */
	cs42l43_spi_lock((struct cs42l43 *)context);
}

/*
 * Tries to take the codec's SPI bus for a child without waiting.
 */
static int
spi_ctrl_trylock(
	void *context)
{
	int error;

	/* The context is the codec whose master the child reaches. */
	error = cs42l43_spi_trylock((struct cs42l43 *)context);
	if (error != 0)
		return error;

	/* Succeeded: the child holds the bus. */
	return 0;
}

/*
 * Releases the codec's SPI bus for a child.
 */
static void
spi_ctrl_unlock(
	void *context)
{
	/* The context is the codec whose master the child reaches. */
	cs42l43_spi_unlock((struct cs42l43 *)context);
}

/*
 * Performs one transfer on the codec's SPI bus for a child.
 */
static int
spi_ctrl_transfer(
	void *context,
	unsigned select,
	const uint8_t *tx,
	size_t tx_len,
	uint8_t *rx,
	size_t rx_len)
{
	int error;

	/* The context is the codec whose master the child reaches. */
	error = cs42l43_spi_transfer((struct cs42l43 *)context, select, tx, tx_len, rx, rx_len);
	if (error != 0)
		return error;

	/* Succeeded: the transfer completed. */
	return 0;
}

/*
 * Gives the clock and sleep port of the bus the codec sits on.
 *
 * The port is read when a child needs it, because the codec is bound to its
 * bus after the child was bound to the codec.
 */
static const struct drv_ace_io *
spi_ctrl_io(
	void *context)
{
	struct cs42l43 *codec;

	/* The codec's bus holds the port; a codec not yet bound has none. */
	codec = (struct cs42l43 *)context;
	if (codec->bus == NULL)
		return NULL;

	/* The port the codec's bus uses. */
	return codec->bus->io;
}

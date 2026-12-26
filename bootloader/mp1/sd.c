/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SD card of the loader: initialization and single-block reads through the
 * SoC's SD controller, by polling, with every wait bounded by the time counter.
 */

#include "mp1.h"

/*
 * The controller's registers.
 *
 * Values referenced: Lumiere GPU b74b1723 rtl/soc/mp1/sdio/mp_sdio.v (the
 * register map).
 */
#define SD_CTRL			(MP1_SDIO_BASE + 0x00UL)
#define SD_CLKDIV		(MP1_SDIO_BASE + 0x04UL)
#define SD_CMD			(MP1_SDIO_BASE + 0x08UL)
#define SD_ARG			(MP1_SDIO_BASE + 0x0CUL)
#define SD_BLKSIZE		(MP1_SDIO_BASE + 0x10UL)
#define SD_BLKCNT		(MP1_SDIO_BASE + 0x14UL)
#define SD_STATUS		(MP1_SDIO_BASE + 0x18UL)
#define SD_IRQ_STAT		(MP1_SDIO_BASE + 0x1CUL)
#define SD_IRQ_EN		(MP1_SDIO_BASE + 0x20UL)
#define SD_RESP0		(MP1_SDIO_BASE + 0x24UL)
#define SD_DATA			(MP1_SDIO_BASE + 0x34UL)
#define SD_TIMEOUT		(MP1_SDIO_BASE + 0x38UL)

/*
 * The bits of the control, command, status and interrupt registers.
 *
 * Values referenced: Lumiere GPU b74b1723 rtl/soc/mp1/sdio/mp_sdio.v (the
 * register map and status_word).
 */
#define SD_CTRL_CLK_EN		0x0001U
#define SD_CTRL_BUS4		0x0002U
#define SD_CTRL_SW_RESET	0x0004U
#define SD_CTRL_TX_CLR		0x0008U
#define SD_CTRL_RX_CLR		0x0010U
#define SD_CTRL_INIT_CLKS	0x0020U

#define SD_CMD_SHORT		0x0040U
#define SD_CMD_LONG		0x0080U
#define SD_CMD_CHECK_CRC	0x0100U
#define SD_CMD_CHECK_BUSY	0x0200U
#define SD_CMD_DATA		0x0400U
#define SD_CMD_START		0x8000U

#define SD_STATUS_CMD_BUSY	0x00000001U
#define SD_STATUS_DAT_BUSY	0x00000002U
#define SD_STATUS_DAT_DONE	0x00000010U
#define SD_STATUS_CMD_TIMEOUT	0x00000020U
#define SD_STATUS_CMD_CRC	0x00000040U
#define SD_STATUS_DAT_TIMEOUT	0x00000080U
#define SD_STATUS_DAT_CRC	0x00000100U
#define SD_STATUS_TX_EMPTY	0x00000400U
#define SD_STATUS_RX_EMPTY	0x00001000U
#define SD_STATUS_INIT_BUSY	0x00004000U
#define SD_STATUS_BUSY_DROP	0x00008000U
#define SD_STATUS_RX_SHIFT	24U

#define SD_IRQ_CMD_DONE		0x1U
#define SD_IRQ_ALL		0x7U

/*
 * The fastest card clocks the loader uses.  The controller divides the
 * peripheral clock: rate = source / (2 * (divider + 1)).
 *
 * A card answers from the falling edge and the controller samples on the next
 * rising edge.  The transfer limit is below the 25 MHz of the card, so that the
 * answer has time to come back over the board: 16.7 MHz from a 100 MHz source.
 */
#define SD_HZ_IDENTIFY		400000U
#define SD_HZ_TRANSFER		17000000U

/*
 * The hardware time limits in card clocks: a command without data or busy
 * needs few, one with data or busy gets about a second.
 */
#define SD_LIMIT_SHORT		1024U
#define SD_LIMIT_MAX		0x00FFFFFFU

/* The software time limits in milliseconds, each longer than the hardware's. */
#define SD_IDLE_MS		10U
#define SD_RESPONSE_MS		100U
#define SD_DATA_MS		2000U
#define SD_POWER_UP_MS		1000U
#define SD_RECOVER_MS		1000U

/* How many times the card is initialized, and one block read, before failing. */
#define SD_INIT_ATTEMPTS	3U
#define SD_READ_ATTEMPTS	3U

/*
 * The card's status in an R1 response: the bits that fail a command, the bit
 * that says the next command is an application one, and the state field.
 *
 * ILLEGAL_COMMAND and COM_CRC_ERROR (bits 22 and 23) are left out on purpose:
 * they report the command before this one, and a version 1 card shows one after
 * CMD8, as any card does after a CMD12 it did not need.
 *
 * Values referenced: SD Physical Layer Simplified Specification (the card
 * status table).
 */
#define SD_R1_ERRORS		0xE4380000U
#define SD_R1_APP_CMD		0x00000020U
#define SD_R1_READY_FOR_DATA	0x00000100U
#define SD_R1_STATE_SHIFT	9U
#define SD_R1_STATE_MASK	0xFU
#define SD_R1_STATE_TRANSFER	4U

/*
 * The arguments of the card's identification.
 *
 * Values referenced: SD Physical Layer Simplified Specification (CMD8,
 * ACMD41 and ACMD6).
 */
#define SD_CMD8_PATTERN		0x1AAU
#define SD_OCR_VOLTAGES		0x00300000U
#define SD_OCR_HIGH_CAPACITY	0x40000000U
#define SD_OCR_POWERED_UP	0x80000000U
#define SD_BUS_WIDTH_FOUR	2U

static int sd_bring_up(struct mp1_sd_card *card);
static void sd_set_clock(struct mp1_sd_card *card, uint32_t limit_hz);
static void sd_delay(uint64_t ticks);
static int sd_wait_idle(void);
static void sd_stop_engine(const struct mp1_sd_card *card);
static int sd_issue(const struct mp1_sd_card *card, uint32_t command, uint32_t argument, uint32_t *response);
static int sd_command(const struct mp1_sd_card *card, uint32_t command, uint32_t argument, uint32_t *response);
static int sd_checked_command(const struct mp1_sd_card *card, uint32_t command, uint32_t argument);
static int sd_announce_application(const struct mp1_sd_card *card);
static int sd_reset_controller(struct mp1_sd_card *card);
static int sd_power_up(struct mp1_sd_card *card, int version2);
static int sd_fault(uint32_t status);
static int sd_drain(uint32_t *words);
static int sd_read_once(const struct mp1_sd_card *card, uint32_t address, uint32_t *words);
static void sd_recover(const struct mp1_sd_card *card);

/*
 * Initializes the card from a controller in any state.
 *
 * The card is left selected, four bits wide, at no more than 17 MHz.  A lost
 * or damaged response is not fatal: the whole sequence starts over, from the
 * reset of the controller, up to three times.
 */
int
mp1_sd_init(
	struct mp1_sd_card *card)
{
	uint32_t attempt;
	int error;

	/* Repeats the whole sequence until it works. */
	error = MP1_SD_OK;
	for (attempt = 0; attempt < SD_INIT_ATTEMPTS; attempt++) {
		error = sd_bring_up(card);
		if (error == MP1_SD_OK)
			break;
	}

	/* The failure of the last attempt is the one reported. */
	if (error != MP1_SD_OK)
		return error;

	/* Succeeded: the card takes reads. */
	return MP1_SD_OK;
}

/*
 * Takes over a card that an earlier stage initialized.
 */
void
mp1_sd_resume(
	struct mp1_sd_card *card,
	uint32_t block_addressed,
	uint32_t rca)
{
	/* The controller is as mp1_sd_init leaves it. */
	card->block_addressed = block_addressed;
	card->rca = rca;
	card->control = SD_CTRL_CLK_EN | SD_CTRL_BUS4;
	sd_set_clock(card, SD_HZ_TRANSFER);
}

/*
 * Reads blocks from the card, one command per block.
 *
 * The buffer must be aligned to four bytes.  A byte-addressed card cannot
 * take a block whose byte address does not fit 32 bits.
 */
int
mp1_sd_read(
	void *context,
	uint64_t lba,
	uint32_t blocks,
	void *buffer)
{
	const struct mp1_sd_card *card;
	uint32_t *words;
	uint64_t block;
	uint32_t address;
	uint32_t index;
	uint32_t attempt;
	int error;

	/* The controller's data register moves whole 32-bit words. */
	card = context;
	if (((uintptr_t)buffer & 3U) != 0U)
		return MP1_SD_BAD_ARGUMENT;
	if (lba > 0xFFFFFFFFULL)
		return MP1_SD_BAD_ARGUMENT;

	/* Reads the blocks in order. */
	words = buffer;
	for (index = 0; index < blocks; index++) {
		/* A block-addressed card takes the number, a byte-addressed one the offset. */
		block = lba + index;
		if (card->block_addressed != 0U) {
			if (block > 0xFFFFFFFFULL)
				return MP1_SD_BAD_ARGUMENT;
			address = (uint32_t)block;
		} else {
			if (block > 0xFFFFFFFFULL / MP1_BLOCK_BYTES)
				return MP1_SD_BAD_ARGUMENT;
			address = (uint32_t)(block * MP1_BLOCK_BYTES);
		}

		/* A failed read is tried again after the card is brought back. */
		error = MP1_SD_OK;
		for (attempt = 0; attempt < SD_READ_ATTEMPTS; attempt++) {
			error = sd_read_once(card, address, words);
			if (error == MP1_SD_OK)
				break;
			sd_recover(card);
		}

		/* The last failure is the one reported. */
		if (error != MP1_SD_OK)
			return error;

		words += MP1_BLOCK_BYTES / 4U;
	}

	/* Succeeded: the buffer holds the blocks. */
	return MP1_SD_OK;
}

/*
 * Names a result for the console.
 */
const char *
mp1_sd_result_name(
	int result)
{
	/* One short phrase per result. */
	switch (result) {
	case MP1_SD_OK:
		return "ok";
	case MP1_SD_BAD_ARGUMENT:
		return "bad read address";
	case MP1_SD_HOST_ERROR:
		return "controller error";
	case MP1_SD_NO_CARD:
		return "no card";
	case MP1_SD_NO_RESPONSE:
		return "no response";
	case MP1_SD_RESPONSE_CRC:
		return "response CRC error";
	case MP1_SD_DATA_TIMEOUT:
		return "data timeout";
	case MP1_SD_DATA_CRC:
		return "data CRC error";
	case MP1_SD_CARD_ERROR:
		return "card reports an error";
	case MP1_SD_UNUSABLE_CARD:
		return "unusable card";
	case MP1_SD_NOT_READY:
		return "card did not become ready";
	default:
		break;
	}

	/* A value from outside the list. */
	return "unknown error";
}

/*
 * Brings the card from any state to four bits wide at the transfer clock.
 *
 * Procedure referenced: Lumiere GPU b74b1723 fw/bootrom-moonphaser/bootrom.c
 * (sd_init), and SD Physical Layer Simplified Specification (the card
 * identification and data transfer modes).
 */
static int
sd_bring_up(
	struct mp1_sd_card *card)
{
	uint32_t response;
	int version2;
	int error;

	/* Starts the controller over, so that nothing the ROM left matters. */
	error = sd_reset_controller(card);
	if (error != MP1_SD_OK)
		return error;

	/* Puts the card in the idle state. */
	error = sd_command(card, 0U, 0U, NULL);
	if (error != MP1_SD_OK)
		return error;

	/* Asks for the interface condition; a version 1 card does not answer. */
	response = 0;
	version2 = 1;
	error = sd_command(card, 8U | SD_CMD_SHORT | SD_CMD_CHECK_CRC, SD_CMD8_PATTERN, &response);
	if (error == MP1_SD_NO_RESPONSE)
		version2 = 0;
	else if (error != MP1_SD_OK)
		return error;
	else if ((response & 0xFFFU) != SD_CMD8_PATTERN)
		return MP1_SD_UNUSABLE_CARD;

	/* Waits until the card has powered up and says how it is addressed. */
	error = sd_power_up(card, version2);
	if (error != MP1_SD_OK)
		return error;

	/* Moves the card to the identification state, and asks for its address. */
	error = sd_command(card, 2U | SD_CMD_LONG | SD_CMD_CHECK_CRC, 0U, NULL);
	if (error != MP1_SD_OK)
		return error;
	error = sd_command(card, 3U | SD_CMD_SHORT | SD_CMD_CHECK_CRC, 0U, &response);
	if (error != MP1_SD_OK)
		return error;
	card->rca = response >> 16;
	if (card->rca == 0U)
		return MP1_SD_UNUSABLE_CARD;

	/* Selects the card; it may hold the data line while it gets ready. */
	error = sd_checked_command(card, 7U | SD_CMD_SHORT | SD_CMD_CHECK_CRC | SD_CMD_CHECK_BUSY, card->rca << 16);
	if (error != MP1_SD_OK)
		return error;

	/* Fixes the block length a byte-addressed card reads. */
	error = sd_checked_command(card, 16U | SD_CMD_SHORT | SD_CMD_CHECK_CRC, MP1_BLOCK_BYTES);
	if (error != MP1_SD_OK)
		return error;

	/* Switches the card to four data lines. */
	error = sd_announce_application(card);
	if (error != MP1_SD_OK)
		return error;
	error = sd_checked_command(card, 6U | SD_CMD_SHORT | SD_CMD_CHECK_CRC, SD_BUS_WIDTH_FOUR);
	if (error != MP1_SD_OK)
		return error;

	/* Switches the controller to the same, and to the transfer clock. */
	error = sd_wait_idle();
	if (error != MP1_SD_OK)
		return error;
	card->control = SD_CTRL_CLK_EN | SD_CTRL_BUS4;
	mp1_write32(SD_CTRL, card->control);
	sd_set_clock(card, SD_HZ_TRANSFER);

	/* Succeeded: the card takes reads. */
	return MP1_SD_OK;
}

/*
 * Sets the card clock to the fastest one not above limit_hz, and waits for it
 * to take effect.  The controller must be idle.
 */
static void
sd_set_clock(
	struct mp1_sd_card *card,
	uint32_t limit_hz)
{
	uint32_t source_hz;
	uint32_t divider;

	/* The peripheral clock the controller divides. */
	source_hz = mp1_clock_hz(MP1_SYSREGS_PERIPH_HZ, MP1_PERIPH_HZ_ASSUMED);

	/* Rounds the divider up, so that the card is never faster than asked. */
	divider = (source_hz + 2U * limit_hz - 1U) / (2U * limit_hz) - 1U;
	mp1_write32(SD_CLKDIV, divider);
	card->clock_hz = source_hz / (2U * (divider + 1U));

	/* Lets the new clock run for 10 microseconds. */
	sd_delay(mp1_ticks(1U) / 100U);
}

/* Waits for a number of time counter ticks. */
static void
sd_delay(
	uint64_t ticks)
{
	uint64_t deadline;
	uint64_t now;

	/* Spins on the counter until the time has come. */
	deadline = mp1_time() + ticks;
	do {
		now = mp1_time();
	} while (now < deadline);
}

/* Waits until the controller's command, data and power-up engines are idle. */
static int
sd_wait_idle(void)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t status;

	/* Polls until no engine is busy. */
	deadline = mp1_time() + mp1_ticks(SD_IDLE_MS);
	for (;;) {
		status = mp1_read32(SD_STATUS);
		if ((status & (SD_STATUS_CMD_BUSY | SD_STATUS_DAT_BUSY | SD_STATUS_INIT_BUSY)) == 0U)
			break;
		now = mp1_time();
		if (now >= deadline)
			return MP1_SD_HOST_ERROR;
	}

	/* Succeeded: the controller takes a new command. */
	return MP1_SD_OK;
}

/*
 * Leaves the controller idle, with empty FIFOs and no pending events.
 *
 * The soft reset is used only when something is left, because it cuts the
 * card clock at once and starts the divider again.  With the clock left on,
 * the next rising edge could come before a full clock period, so the reset is
 * written with the clock off and the clock is turned on again afterwards.
 */
static void
sd_stop_engine(
	const struct mp1_sd_card *card)
{
	uint32_t status;
	uint32_t clean;

	/* Sees whether anything is running or left in a FIFO. */
	status = mp1_read32(SD_STATUS);
	clean = SD_STATUS_TX_EMPTY | SD_STATUS_RX_EMPTY;
	if ((status & (SD_STATUS_CMD_BUSY | SD_STATUS_DAT_BUSY)) != 0U || (status & clean) != clean) {
		mp1_write32(SD_CTRL, (card->control & ~SD_CTRL_CLK_EN) | SD_CTRL_SW_RESET);
		(void)sd_wait_idle();
		mp1_write32(SD_CTRL, card->control);
	}

	mp1_write32(SD_IRQ_STAT, SD_IRQ_ALL);
}

/* Starts one command and waits for the end of its response and busy. */
static int
sd_issue(
	const struct mp1_sd_card *card,
	uint32_t command,
	uint32_t argument,
	uint32_t *response)
{
	uint64_t deadline;
	uint64_t now;
	uint64_t wait_ticks;
	uint32_t limit;
	uint32_t status;
	uint32_t events;
	int error;

	/* A START the controller cannot take would be lost. */
	error = sd_wait_idle();
	if (error != MP1_SD_OK)
		return error;

	/* A command with data or busy waits longer, in card clocks and in time. */
	limit = SD_LIMIT_SHORT;
	wait_ticks = mp1_ticks(SD_RESPONSE_MS);
	if ((command & (SD_CMD_DATA | SD_CMD_CHECK_BUSY)) != 0U) {
		limit = card->clock_hz;
		if (limit > SD_LIMIT_MAX)
			limit = SD_LIMIT_MAX;
		wait_ticks = mp1_ticks(SD_DATA_MS);
	}

	/* Clears the old events, so that the new ones are this command's. */
	mp1_write32(SD_IRQ_STAT, SD_IRQ_ALL);
	mp1_write32(SD_TIMEOUT, limit);
	mp1_write32(SD_ARG, argument);
	mp1_write32(SD_CMD, command | SD_CMD_START);

	/* Makes sure the controller took the START. */
	status = mp1_read32(SD_STATUS);
	events = mp1_read32(SD_IRQ_STAT);
	if ((status & SD_STATUS_BUSY_DROP) != 0U)
		return MP1_SD_HOST_ERROR;
	if ((status & (SD_STATUS_CMD_BUSY | SD_STATUS_DAT_BUSY)) == 0U && (events & SD_IRQ_CMD_DONE) == 0U)
		return MP1_SD_HOST_ERROR;

	/* Waits for the command engine, which also covers a busy response. */
	deadline = mp1_time() + wait_ticks;
	for (;;) {
		status = mp1_read32(SD_STATUS);
		if ((status & SD_STATUS_CMD_BUSY) == 0U)
			break;
		now = mp1_time();
		if (now >= deadline) {
			if ((command & SD_CMD_CHECK_BUSY) != 0U)
				return MP1_SD_DATA_TIMEOUT;
			return MP1_SD_NO_RESPONSE;
		}
	}

	/* Takes the faults of the response and of the busy that follows it. */
	error = sd_fault(status);
	if (error != MP1_SD_OK)
		return error;

	/* Hands back the response of a command that asked for one. */
	if (response != NULL)
		*response = mp1_read32(SD_RESP0);

	/* Succeeded: the response is in hand. */
	return MP1_SD_OK;
}

/* Sends a command and leaves the controller idle if it fails. */
static int
sd_command(
	const struct mp1_sd_card *card,
	uint32_t command,
	uint32_t argument,
	uint32_t *response)
{
	int error;

	/* Issues the command; on failure nothing may stay running. */
	error = sd_issue(card, command, argument, response);
	if (error != MP1_SD_OK) {
		sd_stop_engine(card);
		return error;
	}

	/* Succeeded: the command is complete. */
	return MP1_SD_OK;
}

/* Sends a command whose R1 response must carry no error bit. */
static int
sd_checked_command(
	const struct mp1_sd_card *card,
	uint32_t command,
	uint32_t argument)
{
	uint32_t response;
	int error;

	/* Sends the command. */
	response = 0;
	error = sd_command(card, command, argument, &response);
	if (error != MP1_SD_OK)
		return error;

	/* Refuses a card that reports an error. */
	if ((response & SD_R1_ERRORS) != 0U)
		return MP1_SD_CARD_ERROR;

	/* Succeeded: the card accepted the command. */
	return MP1_SD_OK;
}

/* Tells the card that the next command is an application command (CMD55). */
static int
sd_announce_application(
	const struct mp1_sd_card *card)
{
	uint32_t response;
	int error;

	/* Sends CMD55 to the card's address, which is zero before it has one. */
	response = 0;
	error = sd_command(card, 55U | SD_CMD_SHORT | SD_CMD_CHECK_CRC, card->rca << 16, &response);
	if (error != MP1_SD_OK)
		return error;
	if ((response & SD_R1_ERRORS) != 0U)
		return MP1_SD_CARD_ERROR;
	if ((response & SD_R1_APP_CMD) == 0U)
		return MP1_SD_CARD_ERROR;

	/* Succeeded: the next command is read as an application one. */
	return MP1_SD_OK;
}

/* Resets the controller and sends the card its first clocks at 400 kHz. */
static int
sd_reset_controller(
	struct mp1_sd_card *card)
{
	int error;

	/* Nothing is known of the card yet. */
	card->block_addressed = 0;
	card->rca = 0;
	card->control = 0;
	card->clock_hz = 0;

	/* Empties the controller. */
	mp1_write32(SD_CTRL, SD_CTRL_SW_RESET);
	error = sd_wait_idle();
	if (error != MP1_SD_OK)
		return error;
	mp1_write32(SD_IRQ_EN, 0U);
	mp1_write32(SD_IRQ_STAT, SD_IRQ_ALL);

	/* Runs the clock at the identification rate, one data line. */
	sd_set_clock(card, SD_HZ_IDENTIFY);
	card->control = SD_CTRL_CLK_EN;
	mp1_write32(SD_CTRL, card->control);
	sd_delay(mp1_ticks(1U));

	/* Sends the 80 clocks a card needs after power up. */
	mp1_write32(SD_CTRL, card->control | SD_CTRL_INIT_CLKS);
	error = sd_wait_idle();
	if (error != MP1_SD_OK)
		return error;

	/* Succeeded: the card is ready for CMD0. */
	return MP1_SD_OK;
}

/* Repeats ACMD41 until the card has powered up, and records its capacity class. */
static int
sd_power_up(
	struct mp1_sd_card *card,
	int version2)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t argument;
	uint32_t ocr;
	int error;

	/* Offers the supply voltage, and high capacity to a version 2 card. */
	argument = SD_OCR_VOLTAGES;
	if (version2 != 0)
		argument |= SD_OCR_HIGH_CAPACITY;

	/* Asks until the card says it is done, for at most a second. */
	deadline = mp1_time() + mp1_ticks(SD_POWER_UP_MS);
	for (;;) {
		/* A card that does not answer at all is not there. */
		error = sd_announce_application(card);
		if (error == MP1_SD_NO_RESPONSE)
			return MP1_SD_NO_CARD;
		if (error != MP1_SD_OK)
			return error;

		/* R3 carries no CRC to check. */
		ocr = 0;
		error = sd_command(card, 41U | SD_CMD_SHORT, argument, &ocr);
		if (error != MP1_SD_OK)
			return error;
		if ((ocr & SD_OCR_POWERED_UP) != 0U)
			break;
		now = mp1_time();
		if (now >= deadline)
			return MP1_SD_NOT_READY;

		sd_delay(mp1_ticks(10U));
	}

	/* Only a version 2 card can be addressed by block. */
	if (version2 != 0 && (ocr & SD_OCR_HIGH_CAPACITY) != 0U)
		card->block_addressed = 1;

	/* Succeeded: the card is ready to be identified. */
	return MP1_SD_OK;
}

/* Turns the fault bits of the status register into a result. */
static int
sd_fault(
	uint32_t status)
{
	/* The first set bit in this order names the failure. */
	if ((status & SD_STATUS_BUSY_DROP) != 0U)
		return MP1_SD_HOST_ERROR;
	if ((status & SD_STATUS_CMD_TIMEOUT) != 0U)
		return MP1_SD_NO_RESPONSE;
	if ((status & SD_STATUS_CMD_CRC) != 0U)
		return MP1_SD_RESPONSE_CRC;
	if ((status & SD_STATUS_DAT_TIMEOUT) != 0U)
		return MP1_SD_DATA_TIMEOUT;
	if ((status & SD_STATUS_DAT_CRC) != 0U)
		return MP1_SD_DATA_CRC;

	/* Succeeded: no fault. */
	return MP1_SD_OK;
}

/*
 * Moves one block from the receive FIFO and waits for the transfer to end.
 *
 * The FIFO holds a whole block, so the card is never made to wait, and an
 * empty FIFO is never read.
 */
static int
sd_drain(
	uint32_t *words)
{
	uint64_t deadline;
	uint64_t progress;
	uint64_t now;
	uint64_t limit_ticks;
	uint32_t status;
	uint32_t count;
	uint32_t taken;
	int error;

	/* Takes what the FIFO holds until the whole block is in. */
	limit_ticks = mp1_ticks(SD_DATA_MS);
	taken = 0;
	progress = mp1_time();
	while (taken < MP1_BLOCK_BYTES / 4U) {
		status = mp1_read32(SD_STATUS);
		error = sd_fault(status);
		if (error != MP1_SD_OK)
			return error;

		/* Waits while nothing arrives, but not for ever. */
		count = status >> SD_STATUS_RX_SHIFT;
		if (count == 0U) {
			now = mp1_time();
			if (now - progress >= limit_ticks)
				return MP1_SD_DATA_TIMEOUT;
			continue;
		}

		/* Reads as many words as the FIFO has, up to the end of the block. */
		for (;
		     count != 0U && taken < MP1_BLOCK_BYTES / 4U;
		     count--) {
			words[taken] = mp1_read32(SD_DATA);
			taken++;
		}

		progress = mp1_time();
	}

	/* The last checks are made after the data engine has stopped. */
	deadline = mp1_time() + limit_ticks;
	for (;;) {
		status = mp1_read32(SD_STATUS);
		if ((status & (SD_STATUS_CMD_BUSY | SD_STATUS_DAT_BUSY)) == 0U)
			break;
		now = mp1_time();
		if (now >= deadline)
			return MP1_SD_DATA_TIMEOUT;
	}

	/* The CRC of the block is judged at its end. */
	error = sd_fault(status);
	if (error != MP1_SD_OK)
		return error;
	if ((status & SD_STATUS_DAT_DONE) == 0U)
		return MP1_SD_HOST_ERROR;

	/* Succeeded: the block is in the buffer. */
	return MP1_SD_OK;
}

/* Reads one block with CMD17. */
static int
sd_read_once(
	const struct mp1_sd_card *card,
	uint32_t address,
	uint32_t *words)
{
	uint32_t response;
	int error;

	/* Empties both FIFOs, which a START does not do. */
	error = sd_wait_idle();
	if (error != MP1_SD_OK)
		return error;
	mp1_write32(SD_CTRL, card->control | SD_CTRL_TX_CLR | SD_CTRL_RX_CLR);
	mp1_write32(SD_BLKSIZE, MP1_BLOCK_BYTES);
	mp1_write32(SD_BLKCNT, 1U);

	/* Sends the read; the data follows the response. */
	response = 0;
	error = sd_command(card, 17U | SD_CMD_SHORT | SD_CMD_CHECK_CRC | SD_CMD_DATA, address, &response);
	if (error != MP1_SD_OK)
		return error;

	/* A card that refuses the read sends no data, so its status comes first. */
	if ((response & SD_R1_ERRORS) != 0U) {
		sd_stop_engine(card);
		return MP1_SD_CARD_ERROR;
	}

	/* Takes the data, and leaves the controller clean either way. */
	error = sd_drain(words);
	sd_stop_engine(card);
	if (error != MP1_SD_OK)
		return error;

	/* Succeeded: the block is read. */
	return MP1_SD_OK;
}

/* Brings the card back to the transfer state after a failed read. */
static void
sd_recover(
	const struct mp1_sd_card *card)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t response;
	uint32_t state;
	int error;

	/* Ends any transfer the card is still in; it refuses this if there is none. */
	sd_stop_engine(card);
	(void)sd_command(card, 12U | SD_CMD_SHORT | SD_CMD_CHECK_CRC | SD_CMD_CHECK_BUSY, 0U, NULL);

	/* Waits until the card takes data again, for at most a second. */
	deadline = mp1_time() + mp1_ticks(SD_RECOVER_MS);
	for (;;) {
		response = 0;
		error = sd_command(card, 13U | SD_CMD_SHORT | SD_CMD_CHECK_CRC, card->rca << 16, &response);
		if (error != MP1_SD_OK)
			break;
		state = (response >> SD_R1_STATE_SHIFT) & SD_R1_STATE_MASK;
		if (state == SD_R1_STATE_TRANSFER && (response & SD_R1_READY_FOR_DATA) != 0U)
			break;
		now = mp1_time();
		if (now >= deadline)
			break;

		sd_delay(mp1_ticks(1U));
	}
}

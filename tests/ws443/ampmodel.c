/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fake CS35L56 amplifier.  See ampmodel.h.
 */

#include <errno.h>
#include <string.h>

#include "ampmodel.h"
#include "fake-kern.h"
#include "sdwmodel.h"

void
ampmodel_init(
	struct ampmodel *model)
{
	memset(model, 0, sizeof(*model));
}

void
ampmodel_define(
	struct ampmodel *model,
	uint32_t address,
	uint32_t reset_value)
{
	struct ampmodel_register *entry;

	if (model->reg_count == AMPMODEL_REGISTERS_MAX) {
		fake_fail(__FILE__, __LINE__, "too many registers");
		return;
	}
	entry = &model->reg[model->reg_count++];
	entry->address = address;
	entry->value = reset_value;
	entry->reset_value = reset_value;
	entry->present = 1;
}

static struct ampmodel_register *
find(
	struct ampmodel *model,
	uint32_t address)
{
	unsigned index;

	for (index = 0; index < model->reg_count; index++) {
		if (model->reg[index].address == address)
			return &model->reg[index];
	}
	return NULL;
}

static int
in_window(
	const struct ampmodel *model,
	uint32_t address)
{
	unsigned index;

	for (index = 0; index < model->window_count; index++) {
		if (address >= model->window[index].base &&
		    address - model->window[index].base < model->window[index].size)
			return 1;
	}
	return 0;
}

static struct ampmodel_word *
mem_find(
	struct ampmodel *model,
	uint32_t address)
{
	unsigned index;

	for (index = 0; index < model->mem_count; index++) {
		if (model->mem[index].address == address)
			return &model->mem[index];
	}
	return NULL;
}

void
ampmodel_window_define(
	struct ampmodel *model,
	uint32_t base,
	uint32_t size)
{
	if (model->window_count == AMPMODEL_WINDOWS_MAX) {
		fake_fail(__FILE__, __LINE__, "too many windows");
		return;
	}
	model->window[model->window_count].base = base;
	model->window[model->window_count].size = size;
	model->window_count++;
}

uint32_t
ampmodel_mem_value(
	const struct ampmodel *model,
	uint32_t address,
	int *written)
{
	unsigned index;

	for (index = 0; index < model->mem_count; index++) {
		if (model->mem[index].address == address) {
			if (written != NULL)
				*written = 1;
			return model->mem[index].value;
		}
	}
	if (written != NULL)
		*written = 0;
	return 0;
}

static int
transfer_begin(
	struct ampmodel *model,
	uint32_t address,
	struct ampmodel_register **entry)
{
	if (fake_clock_us() < model->reset_until_us) {
		fake_fail(__FILE__, __LINE__, "transfer during the reset");
		return EBUSY;
	}
	*entry = find(model, address);
	if (*entry == NULL && !in_window(model, address)) {
		fake_fail(__FILE__, __LINE__, "register 0x%x is not in the "
			  "amp", (unsigned)address);
		return EIO;
	}
	model->transfers++;
	return 0;
}

int
ampmodel_read(
	struct ampmodel *model,
	uint32_t address,
	uint32_t *value)
{
	struct ampmodel_register *entry;
	struct ampmodel_word *word;
	int error;

	error = transfer_begin(model, address, &entry);
	if (error != 0)
		return error;
	if (entry != NULL) {
		*value = entry->value;
		return 0;
	}
	word = mem_find(model, address);
	*value = word != NULL ? word->value : 0U;
	return 0;
}

int
ampmodel_write(
	struct ampmodel *model,
	uint32_t address,
	uint32_t value)
{
	struct ampmodel_register *entry;
	struct ampmodel_word *word;
	int error;

	error = transfer_begin(model, address, &entry);
	if (error != 0)
		return error;
	if (entry != NULL) {
		entry->value = value;
		return 0;
	}
	word = mem_find(model, address);
	if (word == NULL) {
		if (model->mem_count == AMPMODEL_MEM_MAX) {
			fake_fail(__FILE__, __LINE__, "too many memory words");
			return ENOSPC;
		}
		word = &model->mem[model->mem_count++];
		word->address = address;
	}
	word->value = value;
	return 0;
}

void
ampmodel_soft_reset(
	struct ampmodel *model,
	unsigned duration_us)
{
	unsigned index;

	for (index = 0; index < model->reg_count; index++)
		model->reg[index].value = model->reg[index].reset_value;
	model->reset_until_us = fake_clock_us() + duration_us;
}

void
ampmodel_set(
	struct ampmodel *model,
	uint32_t address,
	uint32_t value)
{
	struct ampmodel_register *entry;

	entry = find(model, address);
	if (entry == NULL) {
		fake_fail(__FILE__, __LINE__, "register 0x%x is not in the "
			  "amp", (unsigned)address);
		return;
	}
	entry->value = value;
}

/*
 * The SPI master and the amplifiers.  The numbers below are the hardware's,
 * written out here and not taken from the driver.
 */
/* The registers of the master. */
enum {
	R_BLOCK_EN2,
	R_CLK_CONFIG1,
	R_CONFIG1,
	R_CONFIG2,
	R_CONFIG3,
	R_CONFIG4,
	R_TRAN1,
	R_TRAN3,
	R_TRAN4,
	R_TRAN5,
	R_TRAN6,
	R_TRAN7,
	R_TRAN8,
	R_GPIO_CTRL1,
	R_GPIO_FN_SEL,
	R_STORED,
	R_STATUS1 = R_STORED,
	R_TX_DATA,
	R_RX_DATA,
	R_COUNT
};

static const uint32_t reg_address[R_COUNT] = {
	0x00010104U, 0x00016004U, 0x00016010U, 0x00016014U, 0x00016018U,
	0x00016024U, 0x00016200U, 0x00016208U, 0x0001620CU, 0x00016220U,
	0x00016224U, 0x00016228U, 0x0001622CU, 0x00006034U, 0x00006040U,
	0x00016300U, 0x00016400U, 0x00016600U
};

enum {
	PHASE_NONE,
	PHASE_TX,
	PHASE_RX
};

#define STATUS_TX_REQUEST	0x01U
#define STATUS_RX_REQUEST	0x10U
#define FIFO_BYTES		16U
#define MAX_TRANSFER		65532U
#define RESET_US		4700U
#define WAKE_GAP_US		1000U
#define WAKE_READY_US		2200U

/* The amplifier's registers. */
#define AMP_DEVID		0x00000000U
#define AMP_REVID		0x00000004U
#define AMP_OTPID		0x00000010U
#define AMP_IRQ1_STATUS		0x0000E004U
#define AMP_MBOX_1_RAW		0x00011000U
#define AMP_MBOX_1		0x00011020U
#define AMP_MBOX_2		0x00011024U
#define AMP_RESTRICT_STS1	0x000190F0U
#define AMP_FW_VER		0x02800010U
#define AMP_PROTECTION_STATUS	0x034000D8U
#define AMP_B0_HALO_STATE	0x028021E0U
#define AMP_B0_PM_CUR_STATE	0x02804308U
#define AMP_B2_HALO_STATE	0x02803D20U
#define AMP_B2_PM_CUR_STATE	0x02804678U
#define AMP_CMD_SYSTEM_RESET	0x02000007U
#define AMP_CMD_PING		0x0A000000U
#define AMP_CMD_PREVENT		0x02000003U
#define AMP_CMD_SHUTDOWN	0x02000005U
#define AMP_CMD_PLAY		0x0B000001U
#define AMP_CMD_PAUSE		0x0B000002U
#define AMP_CMD_REINIT		0x0B000003U
#define AMP_EINT_1		0x0000E010U
#define AMP_EINT_4		0x0000E01CU
#define AMP_EINT_8		0x0000E02CU
#define AMP_MASK_1		0x0000E090U
#define AMP_MASK_8		0x0000E0ACU
#define AMP_MASK_18		0x0000E0D4U
#define AMP_MASK_20		0x0000E0DCU
#define AMP_DP3_1		0x00004C70U
#define AMP_MUTE		0x03400024U
#define AMP_VOLUME		0x0340002CU
#define AMP_POSTURE		0x03400094U
#define AMP_PS			0x03400150U
#define AMP_ASP_ENABLES1	0x00004800U
#define AMP_OTP_FIRST		0x000300D4U
#define AMP_PM_WINDOW		0x03800000U
#define AMP_PM_WINDOW_SIZE	0x00020000U
#define AMP_WINDOW_SIZE		0x00020000U

static int
reg_index(
	uint32_t address)
{
	unsigned index;

	for (index = 0; index < R_COUNT; index++) {
		if (reg_address[index] == address)
			return (int)index;
	}
	return -1;
}

static unsigned
words_of(
	size_t bytes)
{
	return (unsigned)((bytes + 3U) / 4U);
}

static uint32_t
be32(
	const uint8_t *bytes)
{
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
	       ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

static void
put_be32(
	uint8_t *bytes,
	uint32_t value)
{
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

static void
chip_progress(
	struct ampspi *spi,
	unsigned index)
{
	struct ampspi_chip *chip;
	uint64_t now;
	unsigned item;

	chip = &spi->chip[index];
	now = fake_clock_us();
	for (item = 0; item < AMPSPI_EVENTS_MAX; item++) {
		if (chip->event[item].active && now >= chip->event[item].at_us) {
			ampmodel_set(&spi->amp[index], chip->event[item].address,
				     chip->event[item].value);
			chip->event[item].active = 0;
		}
	}
	if (chip->first_boot_pending && now >= chip->first_boot_at_us) {
		ampmodel_set(&spi->amp[index], chip->halo_reg, chip->config.halo_before);
		chip->first_boot_pending = 0;
	}
	if (!chip->boot_pending)
		return;
	if (now >= chip->mbox_at_us)
		ampmodel_set(&spi->amp[index], AMP_MBOX_2,
			     chip->config.mbox_answer != 0U ? chip->config.mbox_answer : 1U);
	if (now >= chip->halo_at_us) {
		ampmodel_set(&spi->amp[index], chip->halo_reg, chip->config.halo_after);
		if (now >= chip->mbox_at_us)
			chip->boot_pending = 0;
	}
}

/*
 * Makes a register change now, or at a time: the firmware taking a command,
 * the power state moving.
 */
static void
chip_event(
	struct ampspi *spi,
	unsigned index,
	unsigned delay_us,
	uint32_t address,
	uint32_t value)
{
	struct ampspi_chip *chip;
	unsigned item;

	chip = &spi->chip[index];
	if (delay_us == 0U) {
		ampmodel_set(&spi->amp[index], address, value);
		return;
	}
	for (item = 0; item < AMPSPI_EVENTS_MAX; item++) {
		if (!chip->event[item].active) {
			chip->event[item].active = 1;
			chip->event[item].at_us = fake_clock_us() + delay_us;
			chip->event[item].address = address;
			chip->event[item].value = value;
			return;
		}
	}
	fake_fail(__FILE__, __LINE__, "too many pending events");
}

/*
 * The firmware's answer to a command written to the first mailbox word.
 */
static void
chip_command(
	struct ampspi *spi,
	unsigned index,
	uint32_t command)
{
	struct ampspi_chip *chip;

	chip = &spi->chip[index];
	switch (command) {
	case AMP_CMD_PREVENT:
		break;
	case AMP_CMD_REINIT:
		chip->reinits++;
		break;
	case AMP_CMD_SHUTDOWN:
		chip->down = 1;
		if (!chip->config.shutdown_stuck)
			chip_event(spi, index, chip->config.cmd_delay_us, chip->pm_reg, 1);
		break;
	case AMP_CMD_PLAY:
		chip->plays++;
		if (!chip->config.ps_stuck)
			chip_event(spi, index, chip->config.ps_delay_us, AMP_PS, 0);
		break;
	case AMP_CMD_PAUSE:
		chip->pauses++;
		if (!chip->config.ps_stuck)
			chip_event(spi, index, chip->config.ps_delay_us, AMP_PS, 3);
		break;
	default:
		fake_fail(__FILE__, __LINE__, "amp %u: unknown mailbox command 0x%x",
			  index, (unsigned)command);
		return;
	}
	if (!chip->config.mbox_stuck)
		chip_event(spi, index, chip->config.cmd_delay_us, AMP_MBOX_1, 0);
}

/*
 * One register access of an amplifier, with its wake-up, its reset and its
 * boot.
 */
static int
chip_access_inner(
	struct ampspi *spi,
	unsigned index,
	unsigned write,
	uint32_t address,
	uint32_t *value)
{
	struct ampspi_chip *chip;
	uint64_t now;
	int error;

	chip = &spi->chip[index];
	now = fake_clock_us();
	if (!chip->configured) {
		fake_fail(__FILE__, __LINE__, "amp %u is not set up", index);
		return EIO;
	}
	if (now < spi->quiet_until_us) {
		fake_fail(__FILE__, __LINE__, "transfer to amp %u during a reset", index);
		return EBUSY;
	}
	chip_progress(spi, index);

	/* An amplifier that sleeps wakes on two reads of one register, a millisecond apart. */
	if (chip->config.asleep && !chip->awake) {
		if (write || address != AMP_IRQ1_STATUS) {
			fake_fail(__FILE__, __LINE__, "amp %u is asleep: %s of 0x%x",
				  index, write ? "write" : "read", (unsigned)address);
			return EIO;
		}
		if (!chip->wake_seen) {
			chip->wake_seen = 1;
			chip->wake_first_us = now;
			*value = 0xFFFFFFFFU;
			return 0;
		}
		if (now - chip->wake_first_us < WAKE_GAP_US) {
			fake_fail(__FILE__, __LINE__, "amp %u: the second wake read came after %u us",
				  index, (unsigned)(now - chip->wake_first_us));
			return EIO;
		}
		chip->awake = 1;
		chip->ready_at_us = now + WAKE_READY_US;
		*value = 0;
		return 0;
	}
	if (chip->config.asleep && now < chip->ready_at_us) {
		fake_fail(__FILE__, __LINE__, "amp %u: control port not ready, %u us after the wake read",
			  index, (unsigned)(now - (chip->ready_at_us - WAKE_READY_US)));
		return EIO;
	}

	if (!write)
		return ampmodel_read(&spi->amp[index], address, value);

	if (address == AMP_MBOX_1 && *value == AMP_CMD_SYSTEM_RESET) {
		error = ampmodel_write(&spi->amp[index], address, *value);
		ampmodel_soft_reset(&spi->amp[index], RESET_US);
		if (chip->patched && chip->config.patched_protection_set)
			ampmodel_set(&spi->amp[index], AMP_PROTECTION_STATUS,
				     chip->config.patched_protection);
		memset(chip->event, 0, sizeof(chip->event));
		chip->down = 0;
		spi->quiet_until_us = now + RESET_US;
		chip->reset_started = 1;
		chip->boot_pending = 0;
		return error;
	}
	error = ampmodel_write(&spi->amp[index], address, *value);
	if (error == 0 && address >= AMP_PM_WINDOW && address - AMP_PM_WINDOW < AMP_PM_WINDOW_SIZE)
		chip->patched = 1;
	if (error == 0 && address == AMP_MBOX_1 && *value != AMP_CMD_SYSTEM_RESET)
		chip_command(spi, index, *value);
	if (address == AMP_MBOX_1_RAW && *value == AMP_CMD_PING && chip->reset_started) {
		spi->quiet_until_us = now + RESET_US;
		chip->boot_pending = 1;
		chip->mbox_at_us = now + RESET_US + chip->config.mbox_delay_us;
		chip->halo_at_us = now + RESET_US + chip->config.boot_delay_us;
		chip->reset_started = 0;
	}
	return error;
}

/*
 * Makes the access and records it, with the value read.
 */
static int
chip_access(
	struct ampspi *spi,
	unsigned index,
	unsigned write,
	uint32_t address,
	uint32_t *value)
{
	unsigned item;
	int error;

	item = spi->access_count++;
	error = chip_access_inner(spi, index, write, address, value);
	if (item < AMPSPI_ACCESSES_MAX) {
		spi->accesses[item].amp = index;
		spi->accesses[item].write = write;
		spi->accesses[item].address = address;
		spi->accesses[item].value = *value;
		spi->accesses[item].time_us = fake_clock_us();
		spi->accesses[item].begin_us = spi->frame_begin_us;
	}
	return error;
}

static void
frame_record(
	struct ampspi *spi,
	unsigned complete)
{
	struct ampspi_frame *frame;

	if (spi->frame_count < AMPSPI_FRAMES_MAX) {
		frame = &spi->frames[spi->frame_count];
		frame->cs = (unsigned)spi->selected;
		frame->complete = complete;
		frame->tx_len = spi->frame_len;
		frame->rx_len = spi->frame_rx_len;
		memcpy(frame->tx, spi->frame, spi->frame_len < AMPSPI_RECORD_BYTES ?
		       spi->frame_len : AMPSPI_RECORD_BYTES);
		frame->tx_sum = spi->frame_sum;
		frame->time_us = fake_clock_us();
	}
	spi->frame_count++;
}

/*
 * Chip select went inactive: the frame is over.  A write is applied to the
 * amplifier now.
 */
static void
frame_finish(
	struct ampspi *spi)
{
	unsigned complete;
	size_t count;
	size_t index;
	uint32_t address;
	uint32_t value;

	complete = spi->phase == PHASE_NONE ? 0U : 1U;
	if (spi->phase == PHASE_TX && (spi->tx_done != spi->tx_total || !spi->tx_ack))
		complete = 0;
	if (spi->phase == PHASE_RX && spi->rx_done != spi->rx_total)
		complete = 0;
	if (spi->frame_len == 0U && spi->frame_rx_len == 0U) {
		spi->phase = PHASE_NONE;
		return;
	}

	/* The header of a read and nothing after it: a read cut short, which does nothing to the amplifier. */
	if (!spi->raw && !spi->frame_read && spi->frame_len == 6U && (spi->frame[0] & 0x80U) != 0U)
		complete = 0;
	frame_record(spi, complete);

	if (spi->raw || spi->frame_read || !complete)
		goto out;
	if (spi->frame_len < 10U || (spi->frame_len - 6U) % 4U != 0U ||
	    spi->frame_len > AMPSPI_FRAME_BYTES) {
		fake_fail(__FILE__, __LINE__, "write frame of %u bytes", (unsigned)spi->frame_len);
		goto out;
	}
	if ((spi->frame[0] & 0x80U) != 0U || spi->frame[4] != 0U || spi->frame[5] != 0U) {
		fake_fail(__FILE__, __LINE__, "write frame header %02x %02x %02x %02x %02x %02x",
			  spi->frame[0], spi->frame[1], spi->frame[2], spi->frame[3],
			  spi->frame[4], spi->frame[5]);
		goto out;
	}
	address = be32(spi->frame);
	count = (spi->frame_len - 6U) / 4U;
	for (index = 0; index < count; index++) {
		value = be32(spi->frame + 6U + 4U * index);
		(void)chip_access(spi, (unsigned)spi->selected, 1, address + (uint32_t)(4U * index), &value);
	}
out:
	spi->phase = PHASE_NONE;
}

static int
selection_of(
	const struct ampspi *spi)
{
	int first;
	int second;

	first = (spi->reg[R_GPIO_FN_SEL] & 1U) != 0U && (spi->reg[R_GPIO_CTRL1] & 1U) == 0U &&
		(spi->reg[R_GPIO_CTRL1] & 0x100U) == 0U;
	second = (spi->reg[R_CONFIG2] & 1U) != 0U && (spi->reg[R_CONFIG1] & 7U) == 0U;
	if (first && second)
		return -2;
	if (first)
		return 0;
	if (second)
		return 1;
	return -1;
}

static void
selection_update(
	struct ampspi *spi)
{
	int now_sel;

	now_sel = selection_of(spi);
	if (now_sel == -2) {
		fake_fail(__FILE__, __LINE__, "both amplifiers are selected");
		now_sel = -1;
	}
	if (now_sel == spi->selected)
		return;
	if (spi->selected >= 0)
		frame_finish(spi);
	spi->selected = now_sel;
	spi->frame_begin_us = fake_clock_us();
	spi->phase = PHASE_NONE;
	spi->frame_len = 0;
	spi->frame_rx_len = 0;
	spi->frame_sum = 0;
	spi->frame_read = 0;
	spi->tx_ack = 0;
	spi->rx_ready = 0;
	spi->tx_total = 0;
	spi->tx_done = 0;
	spi->rx_total = 0;
	spi->rx_done = 0;
}

static void
transfer_start(
	struct ampspi *spi)
{
	uint32_t address;
	size_t count;
	size_t index;
	uint32_t value;
	unsigned amp;

	if ((spi->reg[R_BLOCK_EN2] & 1U) == 0U) {
		fake_fail(__FILE__, __LINE__, "transfer started with the master off");
		return;
	}
	if (spi->reg[R_TRAN6] != 15U || spi->reg[R_TRAN7] != 15U || spi->reg[R_CLK_CONFIG1] != 3U ||
	    spi->reg[R_CONFIG3] != 0U || spi->reg[R_CONFIG4] != 0x10000U) {
		fake_fail(__FILE__, __LINE__, "transfer started with the master not set up "
			  "(blocks %u/%u clock %u config3 %u config4 0x%x)",
			  (unsigned)spi->reg[R_TRAN6], (unsigned)spi->reg[R_TRAN7],
			  (unsigned)spi->reg[R_CLK_CONFIG1], (unsigned)spi->reg[R_CONFIG3],
			  (unsigned)spi->reg[R_CONFIG4]);
		return;
	}
	if (spi->selected < 0) {
		fake_fail(__FILE__, __LINE__, "transfer started with no amplifier selected");
		return;
	}
	spi->started++;

	if ((spi->reg[R_TRAN3] & 1U) == 0U) {
		spi->tx_total = (size_t)spi->reg[R_TRAN4] + 1U;
		if (spi->tx_total > MAX_TRANSFER) {
			fake_fail(__FILE__, __LINE__, "write of %u bytes", (unsigned)spi->tx_total);
			return;
		}
		if (spi->phase != PHASE_NONE) {
			fake_fail(__FILE__, __LINE__, "a second write phase in one chip select");
			return;
		}
		spi->phase = PHASE_TX;
		spi->tx_done = 0;
		spi->tx_words = 0;
		spi->tx_ack = 1;
		spi->tx_ack_at_us = fake_clock_us();
		return;
	}

	spi->rx_total = (size_t)spi->reg[R_TRAN5] + 1U;
	if (spi->rx_total > MAX_TRANSFER) {
		fake_fail(__FILE__, __LINE__, "read of %u bytes", (unsigned)spi->rx_total);
		return;
	}
	if (spi->phase == PHASE_TX && spi->tx_done != spi->tx_total) {
		fake_fail(__FILE__, __LINE__, "read phase after a write phase that is not over");
		return;
	}
	spi->phase = PHASE_RX;
	spi->rx_done = 0;
	spi->rx_words_read = 0;
	spi->frame_rx_len = spi->rx_total;
	spi->frame_read = 1;
	spi->rx_ready = 1;
	spi->rx_ready_at_us = fake_clock_us() + spi->block_delay_us;

	if (spi->raw)
		return;
	if (spi->frame_len != 6U || (spi->frame[0] & 0x80U) == 0U || spi->frame[4] != 0U ||
	    spi->frame[5] != 0U) {
		fake_fail(__FILE__, __LINE__, "read frame header of %u bytes: %02x %02x %02x %02x %02x %02x",
			  (unsigned)spi->frame_len, spi->frame[0], spi->frame[1], spi->frame[2],
			  spi->frame[3], spi->frame[4], spi->frame[5]);
		spi->rx_total = 0;
		return;
	}
	if (spi->rx_total % 4U != 0U || spi->rx_total > AMPSPI_FRAME_BYTES) {
		fake_fail(__FILE__, __LINE__, "amplifier read of %u bytes", (unsigned)spi->rx_total);
		spi->rx_total = 0;
		return;
	}
	address = be32(spi->frame) & 0x7FFFFFFFU;
	count = spi->rx_total / 4U;
	amp = (unsigned)spi->selected;
	for (index = 0; index < count; index++) {
		value = 0;
		(void)chip_access(spi, amp, 0, address + (uint32_t)(4U * index), &value);
		put_be32(spi->rx_data + 4U * index, value);
	}
}

static void
tx_data_write(
	struct ampspi *spi,
	uint32_t word)
{
	unsigned index;

	if (spi->phase != PHASE_TX || spi->tx_done >= spi->tx_total) {
		fake_fail(__FILE__, __LINE__, "TX_DATA written with no write block to fill");
		return;
	}
	if (fake_clock_us() < spi->tx_ack_at_us || !spi->tx_ack) {
		fake_fail(__FILE__, __LINE__, "TX_DATA written before the master took the last block");
		return;
	}
	if (spi->tx_words >= 4U) {
		fake_fail(__FILE__, __LINE__, "more than four words in one block");
		return;
	}
	for (index = 0; index < 4U; index++)
		spi->tx_block[4U * spi->tx_words + index] = (uint8_t)(word >> (8U * index));
	spi->tx_words++;
}

static void
tran8_write(
	struct ampspi *spi,
	uint32_t value)
{
	size_t block;
	size_t index;

	if (value == 0x01U) {
		if (spi->phase != PHASE_TX || spi->tx_done >= spi->tx_total) {
			fake_fail(__FILE__, __LINE__, "TX_DONE with no write block");
			return;
		}
		block = spi->tx_total - spi->tx_done;
		if (block > FIFO_BYTES)
			block = FIFO_BYTES;
		if (spi->tx_words != words_of(block)) {
			fake_fail(__FILE__, __LINE__, "TX_DONE after %u words for a block of %u bytes",
				  spi->tx_words, (unsigned)block);
			return;
		}
		for (index = 0; index < block; index++) {
			if (spi->frame_len < AMPSPI_FRAME_BYTES)
				spi->frame[spi->frame_len] = spi->tx_block[index];
			spi->frame_len++;
			spi->frame_sum += spi->tx_block[index];
		}
		spi->tx_done += block;
		spi->tx_words = 0;
		spi->tx_ack = 1;
		spi->tx_ack_at_us = fake_clock_us() + spi->block_delay_us;
		if (spi->stuck)
			spi->tx_ack = 0;
		return;
	}
	if (value == 0x10U) {
		if (spi->phase != PHASE_RX || spi->rx_done >= spi->rx_total) {
			fake_fail(__FILE__, __LINE__, "RX_DONE with no read block");
			return;
		}
		block = spi->rx_total - spi->rx_done;
		if (block > FIFO_BYTES)
			block = FIFO_BYTES;
		if (spi->rx_words_read != words_of(block)) {
			fake_fail(__FILE__, __LINE__, "RX_DONE after %u words for a block of %u bytes",
				  spi->rx_words_read, (unsigned)block);
			return;
		}
		spi->rx_done += block;
		spi->rx_words_read = 0;
		spi->rx_ready_at_us = fake_clock_us() + spi->block_delay_us;
		spi->rx_ready = spi->rx_done < spi->rx_total;
		return;
	}
	fake_fail(__FILE__, __LINE__, "TRAN_CONFIG8 written with 0x%x", (unsigned)value);
}

static uint32_t
rx_data_read(
	struct ampspi *spi)
{
	size_t block;
	size_t offset;
	size_t index;
	uint32_t word;

	if (spi->phase != PHASE_RX || !spi->rx_ready || spi->rx_done >= spi->rx_total) {
		fake_fail(__FILE__, __LINE__, "RX_DATA read with no read block");
		return 0;
	}
	if (fake_clock_us() < spi->rx_ready_at_us) {
		fake_fail(__FILE__, __LINE__, "RX_DATA read before the master had the block");
		return 0;
	}
	block = spi->rx_total - spi->rx_done;
	if (block > FIFO_BYTES)
		block = FIFO_BYTES;
	if (spi->rx_words_read >= words_of(block)) {
		fake_fail(__FILE__, __LINE__, "more words read than the block holds");
		return 0;
	}
	offset = spi->rx_done + 4U * spi->rx_words_read;
	word = 0;
	for (index = 0; index < 4U; index++) {
		if (offset + index >= spi->rx_done + block)
			break;
		if (spi->raw)
			word |= (uint32_t)(uint8_t)(spi->raw_seed + offset + index) << (8U * index);
		else if (offset + index < AMPSPI_FRAME_BYTES)
			word |= (uint32_t)spi->rx_data[offset + index] << (8U * index);
	}
	spi->rx_words_read++;
	return word;
}

static void
master_write(
	struct ampspi *spi,
	int reg,
	uint32_t value)
{
	if (spi->write_count < AMPSPI_WRITES_MAX) {
		spi->writes[spi->write_count].address = reg_address[reg];
		spi->writes[spi->write_count].value = value;
	}
	spi->write_count++;

	if (reg == R_TX_DATA) {
		tx_data_write(spi, value);
		return;
	}
	if (reg == R_STATUS1 || reg == R_RX_DATA) {
		fake_fail(__FILE__, __LINE__, "write to the read-only register 0x%x", (unsigned)reg_address[reg]);
		return;
	}
	spi->reg[reg] = value;
	switch (reg) {
	case R_CONFIG1:
	case R_CONFIG2:
	case R_GPIO_CTRL1:
	case R_GPIO_FN_SEL:
		selection_update(spi);
		break;
	case R_TRAN1:
		if ((value & 1U) != 0U)
			transfer_start(spi);
		break;
	case R_TRAN8:
		spi->done_us = fake_clock_us();
		tran8_write(spi, value);
		break;
	default:
		break;
	}
}

static uint32_t
master_read(
	struct ampspi *spi,
	int reg)
{
	uint32_t status;
	uint64_t now;

	if (reg == R_STATUS1) {
		now = fake_clock_us();
		if (spi->status_count < 512U)
			spi->status_times[spi->status_count] = now;
		spi->status_count++;
		status = 0;
		if (spi->tx_ack && now >= spi->tx_ack_at_us && spi->phase != PHASE_NONE)
			status |= STATUS_TX_REQUEST;
		if (spi->phase == PHASE_RX && spi->rx_ready && !spi->stuck && now >= spi->rx_ready_at_us)
			status |= STATUS_RX_REQUEST;
		return status;
	}
	if (reg == R_RX_DATA)
		return rx_data_read(spi);
	if (reg == R_TX_DATA) {
		fake_fail(__FILE__, __LINE__, "read of TX_DATA");
		return 0;
	}
	return spi->reg[reg];
}

static void
spi_hook(
	void *context,
	unsigned write,
	uint32_t address,
	uint8_t *value)
{
	struct ampspi *spi;
	int reg;
	unsigned lane;
	uint32_t base;

	spi = context;
	base = address & ~3U;
	lane = address & 3U;
	reg = reg_index(base);
	if (reg < 0)
		return;
	if (lane == 0U && spi->lock != NULL && !mutex_owned(spi->lock))
		fake_fail(__FILE__, __LINE__, "register 0x%x of the SPI master used without its lock",
			  (unsigned)base);
	if (write) {
		spi->word_cache &= ~((uint32_t)0xFFU << (8U * lane));
		spi->word_cache |= (uint32_t)*value << (8U * lane);
		if (lane == 3U)
			master_write(spi, reg, spi->word_cache);
		return;
	}
	if (lane == 0U)
		spi->word_cache = master_read(spi, reg);
	*value = (uint8_t)(spi->word_cache >> (8U * lane));
}

void
ampspi_init(
	struct ampspi *spi,
	struct sdwmodel *sdw,
	unsigned slot)
{
	memset(spi, 0, sizeof(*spi));
	spi->sdw = sdw;
	spi->slot = slot;
	spi->selected = -1;
	spi->reg[R_GPIO_CTRL1] = 1U;
	ampmodel_init(&spi->amp[0]);
	ampmodel_init(&spi->amp[1]);
	sdwmodel_peripheral_set_hook(sdw, slot, spi_hook, spi);
}

void
ampspi_amp_setup(
	struct ampspi *spi,
	unsigned index,
	const struct ampspi_amp_config *config)
{
	struct ampmodel *amp;
	struct ampspi_chip *chip;
	uint32_t halo;
	uint32_t pm;
	unsigned word;

	if (index >= 2U) {
		fake_fail(__FILE__, __LINE__, "amp %u", index);
		return;
	}
	amp = &spi->amp[index];
	chip = &spi->chip[index];
	ampmodel_init(amp);
	memset(chip, 0, sizeof(*chip));
	chip->config = *config;
	chip->configured = 1;
	if ((config->revid & 0xFFU) == 0xB0U) {
		halo = AMP_B0_HALO_STATE;
		pm = AMP_B0_PM_CUR_STATE;
	} else {
		halo = AMP_B2_HALO_STATE;
		pm = AMP_B2_PM_CUR_STATE;
	}
	chip->halo_reg = halo;
	chip->pm_reg = pm;

	ampmodel_define(amp, AMP_DEVID, config->devid);
	ampmodel_define(amp, AMP_REVID, config->revid);
	ampmodel_define(amp, AMP_OTPID, config->otpid);
	ampmodel_define(amp, AMP_IRQ1_STATUS, 0);
	ampmodel_define(amp, AMP_MBOX_1_RAW, 0);
	ampmodel_define(amp, AMP_MBOX_1, 0);
	ampmodel_define(amp, AMP_MBOX_2, 0);
	ampmodel_define(amp, AMP_RESTRICT_STS1, config->restrict_sts);
	ampmodel_define(amp, AMP_FW_VER, config->fw_ver_after);
	ampmodel_define(amp, AMP_PROTECTION_STATUS, config->protection_after);
	ampmodel_define(amp, halo, 0);
	ampmodel_define(amp, pm, 0);

	/* The registers the driver sets up, at values a reset leaves and the driver must change. */
	ampmodel_define(amp, AMP_EINT_1, 0);
	ampmodel_define(amp, AMP_EINT_4, 0);
	ampmodel_define(amp, AMP_EINT_8, 0);
	ampmodel_define(amp, AMP_MASK_1, 0xFFFFFFFFU);
	ampmodel_define(amp, AMP_MASK_8, 0xFFFFFFFFU);
	ampmodel_define(amp, AMP_MASK_18, 0xFFFFFFFFU);
	ampmodel_define(amp, AMP_MASK_20, 0xFFFFFFFFU);
	for (word = 0; word < 4U; word++)
		ampmodel_define(amp, AMP_DP3_1 + 4U * word, 0);
	ampmodel_define(amp, AMP_MUTE, 1);
	ampmodel_define(amp, AMP_VOLUME, 0x0000FC00U);
	ampmodel_define(amp, AMP_POSTURE, 7);
	ampmodel_define(amp, AMP_PS, 3);
	ampmodel_define(amp, AMP_ASP_ENABLES1, 0);
	ampmodel_define(amp, 0x00004804U, 0x00000028U);
	ampmodel_define(amp, 0x00004808U, 0x18180200U);
	ampmodel_define(amp, 0x0000480CU, 0x00000002U);
	ampmodel_define(amp, 0x00004810U, 0x03020100U);
	ampmodel_define(amp, 0x00004820U, 0x00020100U);
	ampmodel_define(amp, 0x00004830U, 0x00000018U);
	ampmodel_define(amp, 0x00004840U, 0x00000018U);
	for (word = 0; word < 4U; word++)
		ampmodel_define(amp, 0x00004C20U + 4U * word, 0x00000008U);
	for (word = 0; word < 3U; word++)
		ampmodel_define(amp, AMP_OTP_FIRST + 4U * word,
				((uint32_t)config->otp[4U * word] << 24) |
				((uint32_t)config->otp[4U * word + 1U] << 16) |
				((uint32_t)config->otp[4U * word + 2U] << 8) |
				(uint32_t)config->otp[4U * word + 3U]);

	/* The memories a download writes. */
	ampmodel_window_define(amp, 0x02000000U, AMP_WINDOW_SIZE);
	ampmodel_window_define(amp, 0x02800000U, AMP_WINDOW_SIZE);
	ampmodel_window_define(amp, 0x02C00000U, AMP_WINDOW_SIZE);
	ampmodel_window_define(amp, 0x03400000U, AMP_WINDOW_SIZE);
	ampmodel_window_define(amp, AMP_PM_WINDOW, AMP_PM_WINDOW_SIZE);

	ampmodel_set(amp, AMP_FW_VER, config->fw_ver_before);
	ampmodel_set(amp, AMP_PROTECTION_STATUS, config->protection_before);
	ampmodel_set(amp, halo, config->halo_before);
	if (config->halo_delay_us != 0U) {
		ampmodel_set(amp, halo, 0);
		chip->first_boot_pending = 1;
		chip->first_boot_at_us = fake_clock_us() + config->halo_delay_us;
	}
}

uint32_t
ampspi_reg(
	const struct ampspi *spi,
	uint32_t address)
{
	int reg;

	reg = reg_index(address);
	if (reg < 0 || reg >= R_STORED)
		return 0;
	return spi->reg[reg];
}

uint32_t
ampspi_amp_value(
	const struct ampspi *spi,
	unsigned index,
	uint32_t address)
{
	unsigned item;

	if (index >= 2U)
		return 0;
	for (item = 0; item < spi->amp[index].reg_count; item++) {
		if (spi->amp[index].reg[item].address == address)
			return spi->amp[index].reg[item].value;
	}
	return 0;
}

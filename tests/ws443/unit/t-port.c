/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the SoundWire data ports and the bank switch, run against the
 * manager and peripheral model.
 *
 * Every expected value is worked out by hand.  A command word is the
 * operation in bits 30:28 (2 reads, 3 writes), the device number in bits
 * 27:24, the address on the wire in bits 23:8 and the data in bits 7:0, and
 * bit 31 is the stream sync tag; the codec is device 1 and a broadcast is
 * device 15.  The transport values are those of the fixed layout: playback is
 * manager port 2 and codec port 5, recording is manager port 3 and codec port
 * 1, both 2 channels of 16 bits in columns 6 and 7, at offsets 1 and 33, with
 * a sample interval of 400.  So the codec's word length register holds 15,
 * its sample interval registers 399 = 0x018F (low byte 0x8F, high byte 0x01),
 * its offset registers 1 or 33 = 0x21, its horizontal control register
 * 6 << 4 | 7 = 0x67, and its block control 3 register 0.  The registers of the
 * codec's port n are at 0x100 * n plus: port control 0x02, block control 1
 * 0x03, prepare status 0x04, prepare control 0x05, and, in bank 0, channel
 * enable 0x20, sample interval 0x22 and 0x23, offset 0x24 and 0x25, horizontal
 * control 0x26, block control 3 0x27; bank 1 lies 0x10 above bank 0.  The
 * clock scale of the codec is at 0x62 (bank 0) and 0x72 (bank 1) and holds 2,
 * the exponent plus one of the ratio 19.2 MHz over the bus clock of 9.6 MHz.
 * The frame control register is at 0x60 (bank 0) and 0x70 (bank 1); a bank
 * switch writes 0x0B (row index 1 in bits 7:3, column index 3 in bits 2:0)
 * to the frame control register of the inactive bank, as a broadcast with
 * the sync tag.  The manager's registers of port p in bank b are at 0x100 +
 * 0x18 * b + 0x80 * p plus: configuration 0, channel enable 4, sample
 * interval 8, offset 0xC, horizontal control 0x10.  Its port control is at
 * 0x130 + 0x80 * p, and its interface configuration of number n at 0x1100 +
 * 0x10 * n.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "ace-internal.h"
#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

/*
 * The functions of the lock-held interface are declared again here because
 * the skeleton check lets only the data port layer include their header.
 */
void sdw_bus_lock(struct sdw_bus *bus);
void sdw_bus_unlock(struct sdw_bus *bus);

/* The manager's window in the offsets of the io table. */
#define WINDOW		0x30100U

#define BASE		SDWMODEL_SPACE_BASE

/* The command FIFO of the manager, which the test wrapper watches. */
#define FIFO_FIRST	(WINDOW + 0x4000U + 0x80U)
#define FIFO_END	(WINDOW + 0x4000U + 0xA0U)

/* The identity the firmware describes for the codec. */
static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

/* What the wrapper does to the next bank switch write. */
enum frame_hook {
	FRAME_NONE = 0,
	FRAME_NAK,
	FRAME_TIMEOUT,
	FRAME_TIMEOUT_NO_SWITCH
};

/* The world one test runs in. */
static struct sdwmodel model;
static struct sdw_cdns cdns;
static struct sdw_bus bus;
static struct sdw_bus_shape shape;
static struct sdw_adr expected;
static struct drv_ace_io wrap;
static struct sdw_ports ports;
static struct sdw_dp_layout play;
static struct sdw_dp_layout capture;

/* How many bank switch writes pass before the hook acts, and what it does. */
static unsigned frame_skip;
static enum frame_hook frame_hook;

/* Clears a status byte of the codec when the nth sleep of a millisecond happens. */
static unsigned sleep_count;
static unsigned sleep_clear_at;
static uint32_t sleep_clear_address;

/*
 * Clears a status byte of the codec at the first reading of the clock after
 * the model has been given the stated number of command words.
 */
static uint32_t now_clear_address;
static unsigned now_clear_count;

/* When the last two reads of the status register of the codec's port 5 were sent. */
static uint64_t status_read_at[2];

/* How many writes and reads reached the manager, and how many spins of 50 microseconds happened. */
static unsigned write32_count;
static unsigned read32_count;
static unsigned spin50_count;

static uint8_t
wrap_read8(void *context, uint32_t offset)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	return real->read8(real->context, offset);
}

static void
wrap_write8(void *context, uint32_t offset, uint8_t value)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	real->write8(real->context, offset, value);
}

static uint16_t
wrap_read16(void *context, uint32_t offset)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	return real->read16(real->context, offset);
}

static void
wrap_write16(void *context, uint32_t offset, uint16_t value)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	real->write16(real->context, offset, value);
}

static uint32_t
wrap_read32(void *context, uint32_t offset)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	read32_count++;
	return real->read32(real->context, offset);
}

/*
 * Tells whether a command word is a broadcast write of the frame control
 * register of either bank.
 */
static int
is_frame_write(uint32_t word)
{
	unsigned op;
	unsigned dev;
	unsigned address;

	op = (word >> 28) & 7U;
	dev = (word >> 24) & 15U;
	address = (word >> 8) & 0xFFFFU;
	if (op != 3U || dev != 15U)
		return 0;
	if (address != 0x60U && address != 0x70U)
		return 0;
	return 1;
}

static void
wrap_write32(void *context, uint32_t offset, uint32_t value)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);
	enum frame_hook hook;

	(void)context;
	write32_count++;
	if (offset >= FIFO_FIRST && offset < FIFO_END && value == 0x21050400U) {
		status_read_at[0] = status_read_at[1];
		status_read_at[1] = fake_clock_us();
	}
	if (offset < FIFO_FIRST || offset >= FIFO_END ||
	    frame_hook == FRAME_NONE || !is_frame_write(value)) {
		real->write32(real->context, offset, value);
		return;
	}

	/* Lets the first writes pass, then acts on one. */
	if (frame_skip != 0U) {
		frame_skip--;
		real->write32(real->context, offset, value);
		return;
	}
	hook = frame_hook;
	frame_hook = FRAME_NONE;

	if (hook == FRAME_NAK) {
		/* A refusal means the switch did not take place. */
		model.bank_no_switch = 1;
		real->write32(real->context, offset, value);
		model.bank_no_switch = 0;
		model.rx[model.rx_count - 1U].word = 2U;
	} else if (hook == FRAME_TIMEOUT) {
		/* The switch takes place and no response comes back. */
		model.drop_responses = 1;
		real->write32(real->context, offset, value);
		model.drop_responses = 0;
	} else {
		/* No switch and no response. */
		model.bank_no_switch = 1;
		model.drop_responses = 1;
		real->write32(real->context, offset, value);
		model.drop_responses = 0;
		model.bank_no_switch = 0;
	}
}

static void
wrap_update_shared32(void *context, uint32_t offset, uint32_t mask, uint32_t value)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	real->update_shared32(real->context, offset, mask, value);
}

static void
wrap_spin_us(void *context, unsigned microseconds)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	if (microseconds == 50U)
		spin50_count++;
	real->spin_us(real->context, microseconds);
}

static void
wrap_sleep_us(void *context, unsigned microseconds)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	if (microseconds == 1000U) {
		sleep_count++;
		if (sleep_clear_at != 0U && sleep_count == sleep_clear_at)
			sdwmodel_peripheral_set_byte(&model, 0, sleep_clear_address, 0);
	}
	real->sleep_us(real->context, microseconds);
}

static uint64_t
wrap_now_us(void *context)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	uint64_t now;

	(void)context;
	now = real->now_us(real->context);
	if (now_clear_address != 0U && sdwmodel_command_count(&model) >= now_clear_count) {
		sdwmodel_peripheral_set_byte(&model, 0, now_clear_address, 0);
		now_clear_address = 0U;
	}
	return now;
}

static void
world_init(void)
{
	struct sdw_bus_hooks hooks;

	fake_log_clear();
	frame_skip = 0;
	frame_hook = FRAME_NONE;
	sleep_count = 0;
	sleep_clear_at = 0;
	sleep_clear_address = 0;
	now_clear_address = 0;
	now_clear_count = 0;
	status_read_at[0] = 0;
	status_read_at[1] = 0;
	write32_count = 0;
	read32_count = 0;
	spin50_count = 0;

	memset(&cdns, 0, sizeof(cdns));
	memset(&bus, 0, sizeof(bus));
	memset(&ports, 0, sizeof(ports));
	sdwmodel_init(&model);
	sdwmodel_cadence_init(&model, WINDOW);

	/* The data port registers of the manager are in the model's window too. */
	sdwmodel_allow(&model, BASE, 0x100U, 0x400U);
	sdwmodel_allow(&model, BASE, 0x1100U, 0x1200U);

	wrap.context = NULL;
	wrap.read8 = wrap_read8;
	wrap.write8 = wrap_write8;
	wrap.read16 = wrap_read16;
	wrap.write16 = wrap_write16;
	wrap.read32 = wrap_read32;
	wrap.write32 = wrap_write32;
	wrap.update_shared32 = wrap_update_shared32;
	wrap.spin_us = wrap_spin_us;
	wrap.sleep_us = wrap_sleep_us;
	wrap.now_us = wrap_now_us;

	hooks.trouble = NULL;
	hooks.context = NULL;
	CHECK_EQ_INT(sdw_bus_init(&bus, &cdns, &wrap, WINDOW, &hooks), 0);

	memset(&shape, 0, sizeof(shape));
	shape.rows = 50;
	shape.columns = 8;
	shape.frame_rate_hz = 48000;
	shape.mclk_hz = 19200000;
	shape.clock_hz = 19200000;

	memset(&expected, 0, sizeof(expected));
	expected.link = 0;
	expected.version = 3;
	expected.unique = 0;
	expected.manufacturer = 0x01FA;
	expected.part = 0x4243;
	expected.class_code = 1;

	sdwmodel_attach(&model, 0, codec_id);

	CHECK_EQ_INT(sdw_alloc_fixed(&shape, 5, &play, &capture), 0);
}

static void
world_free(void)
{
	sdwmodel_free(&model);
}

/*
 * Brings the bus up with the codec numbered and initialised, the mirror
 * initialised, and the banks put right the way the worker does after an
 * enumeration.  The codec's port control registers hold a value with the
 * mode bits set, so that the change of the modes alone is seen.
 */
static void
brought_up(void)
{
	unsigned dev_num;

	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	CHECK_EQ_INT(dev_num, 1);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	CHECK_EQ_INT(sdw_port_realign(&ports), 0);
	sdwmodel_peripheral_set_byte(&model, 0, 0x502U, 0xFD);
	sdwmodel_peripheral_set_byte(&model, 0, 0x102U, 0xFD);
	CHECK_EQ_INT(ports.curr, 0);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(model.peripheral[0].bank, 0);
}

/* The channel enable register of the manager's port in a bank. */
static uint32_t
mgr_chen(unsigned port, unsigned bank)
{
	return sdwmodel_peek(&model, BASE, 0x104U + 0x18U * bank + 0x80U * port);
}

/* The channel enable register of the codec's port in a bank. */
static uint8_t
per_chen(unsigned port, unsigned bank)
{
	return sdwmodel_peripheral_get_byte(&model, 0, 0x100U * port + 0x20U + 0x10U * bank);
}

/*
 * Checks the registers of the bank that is active on the manager: the banks
 * of the manager, the codec and the mirror agree, and the channel enables of
 * the four ports are those given.
 */
static void
check_active(unsigned play_mask, unsigned capture_mask)
{
	unsigned bank;

	bank = (unsigned)model.mgr_bank;
	CHECK_EQ_INT(model.peripheral[0].bank, bank);
	CHECK_EQ_INT(ports.curr, bank);
	CHECK_EQ_U32(per_chen(5, bank), play_mask);
	CHECK_EQ_U32(per_chen(1, bank), capture_mask);
	CHECK_EQ_U32(mgr_chen(2, bank), play_mask);
	CHECK_EQ_U32(mgr_chen(3, bank), capture_mask);
}

/* Checks that the four channel enables of a bank are as given. */
static void
check_bank(unsigned bank, unsigned play_mask, unsigned capture_mask)
{
	CHECK_EQ_U32(per_chen(5, bank), play_mask);
	CHECK_EQ_U32(per_chen(1, bank), capture_mask);
	CHECK_EQ_U32(mgr_chen(2, bank), play_mask);
	CHECK_EQ_U32(mgr_chen(3, bank), capture_mask);
}

static void
check_words(unsigned first, const uint32_t *want, unsigned count)
{
	unsigned index;

	CHECK_EQ_INT(sdwmodel_command_count(&model), first + count);
	for (index = 0; index < count; index++) {
		CHECK_EQ_U32(sdwmodel_command_word(&model, first + index), want[index]);
		if (sdwmodel_command_word(&model, first + index) != want[index])
			fprintf(stderr, "word %u differs\n", index);
	}
}

/* The words of the operations of the crossing sequence, worked out by hand. */
static const uint32_t words_play_prepare[] = {
	0x21050200U, 0x310502F0U, 0x3105030FU,
	0x3105328FU, 0x31053301U, 0x31053401U, 0x31053500U, 0x31053667U, 0x31053700U, 0x31053000U,
	0x31013000U, 0x31007202U,
	0xBF00700BU,
	0x31050503U, 0x21050400U
};

static const uint32_t words_play_enable[] = {
	0x3105228FU, 0x31052301U, 0x31052401U, 0x31052500U, 0x31052667U, 0x31052700U, 0x31052003U,
	0x31012000U, 0x31006202U, 0xBF00600BU
};

static const uint32_t words_capture_prepare[] = {
	0x21010200U, 0x310102F0U, 0x3101030FU,
	0x3105328FU, 0x31053301U, 0x31053401U, 0x31053500U, 0x31053667U, 0x31053700U, 0x31053003U,
	0x3101328FU, 0x31013301U, 0x31013421U, 0x31013500U, 0x31013667U, 0x31013700U, 0x31013000U,
	0x31007202U, 0xBF00700BU,
	0x31010503U, 0x21010400U
};

static const uint32_t words_capture_enable[] = {
	0x3105228FU, 0x31052301U, 0x31052401U, 0x31052500U, 0x31052667U, 0x31052700U, 0x31052003U,
	0x3101228FU, 0x31012301U, 0x31012421U, 0x31012500U, 0x31012667U, 0x31012700U, 0x31012003U,
	0x31006202U, 0xBF00600BU
};

static const uint32_t words_play_disable[] = {
	0x3105328FU, 0x31053301U, 0x31053401U, 0x31053500U, 0x31053667U, 0x31053700U, 0x31053000U,
	0x3101328FU, 0x31013301U, 0x31013421U, 0x31013500U, 0x31013667U, 0x31013700U, 0x31013003U,
	0x31007202U, 0xBF00700BU,
	0x31052000U
};

static const uint32_t words_play_deprepare[] = {
	0x31050500U, 0x21050400U
};

static const uint32_t words_capture_disable[] = {
	0x31052000U,
	0x3101228FU, 0x31012301U, 0x31012421U, 0x31012500U, 0x31012667U, 0x31012700U, 0x31012000U,
	0x31006202U, 0xBF00600BU,
	0x31013000U
};

static const uint32_t words_capture_deprepare[] = {
	0x31010500U, 0x21010400U
};

#define COUNT_OF(array)	((unsigned)(sizeof(array) / sizeof((array)[0])))

/* Brings both pairs to enabled, playback first; the manager ends on bank 0. */
static void
both_enabled(void)
{
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 1), 0);
	CHECK_EQ_INT(sdw_port_enable(&ports, 1), 0);
	check_active(3, 3);
	CHECK_EQ_INT(ports.curr, 0);
}

/*
 * The data port registers of the manager, written directly.
 */
static void
test_manager_registers(void)
{
	struct sdw_dp_layout layout;
	size_t before;

	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	before = sdwmodel_trace_count(&model);

	sdw_bus_lock(&bus);

	/* Playback interface 2 with 2 channels: the direction bit goes, the rest stays. */
	sdwmodel_poke(&model, BASE, 0x230U, 0x0001FF80U);
	CHECK_EQ_INT(sdw_cdns_pdi_config(&cdns, 2, 2, 0), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x230U), 0x0001FF00U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x1120U), 0x01000302U);

	/* Recording interface 3: the direction bit is set, the rest stays. */
	sdwmodel_poke(&model, BASE, 0x2B0U, 0x00000011U);
	CHECK_EQ_INT(sdw_cdns_pdi_config(&cdns, 3, 2, 1), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x2B0U), 0x00000091U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x1130U), 0x01000303U);

	/* One channel is mask 1; eight channels are mask 0xFF. */
	CHECK_EQ_INT(sdw_cdns_pdi_config(&cdns, 2, 1, 0), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x1120U), 0x01000102U);
	CHECK_EQ_INT(sdw_cdns_pdi_config(&cdns, 2, 8, 0), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x1120U), 0x0100FF02U);

	/* A port of the playback layout in bank 0, with bits around the fields set. */
	sdwmodel_poke(&model, BASE, 0x200U, 0xFFFFFFFFU);
	sdwmodel_poke(&model, BASE, 0x204U, 0x00000077U);
	sdwmodel_poke(&model, BASE, 0x218U, 0x55555555U);
	sdwmodel_poke(&model, BASE, 0x220U, 0x55555555U);
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &play, 0), 0);

	/* The word length 15 in bits 12:8; flow, data mode, group and package cleared. */
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x200U), 0xFFF8EFF0U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x204U), 0x00000077U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x208U), 399U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x20CU), 1U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x210U), 0x67U);

	/* The other bank was not touched. */
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x218U), 0x55555555U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x220U), 0x55555555U);

	/* The recording layout in bank 1 of port 3. */
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 3, &capture, 1), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x298U), 0x00000F00U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x2A0U), 399U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x2A4U), 0x21U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x2A8U), 0x67U);

	/* An offset of two bytes goes into both bytes of the offset register. */
	layout = play;
	layout.offset = 0x1234U;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x20CU), 0x1234U);

	/* Channel enables: bank 1 of port 2, bank 0 of port 3, zero again. */
	sdw_cdns_channel_enable(&cdns, 2, 1, 3);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x21CU), 3U);
	sdw_cdns_channel_enable(&cdns, 3, 0, 0xFF);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x284U), 0xFFU);
	sdw_cdns_channel_enable(&cdns, 2, 1, 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x21CU), 0U);

	/* The active bank is the bank bit of the manager's status. */
	model.mgr_bank = 0;
	CHECK_EQ_U32(sdw_cdns_active_bank(&cdns), 0U);
	model.mgr_bank = 1;
	CHECK_EQ_U32(sdw_cdns_active_bank(&cdns), 1U);
	model.mgr_bank = 0;

	/* What cannot be written is refused or ignored with no access at all. */
	before = sdwmodel_trace_count(&model);
	CHECK_EQ_INT(sdw_cdns_pdi_config(&cdns, 15, 2, 0), EINVAL);
	CHECK_EQ_INT(sdw_cdns_pdi_config(&cdns, 2, 0, 0), EINVAL);
	CHECK_EQ_INT(sdw_cdns_pdi_config(&cdns, 2, 9, 0), EINVAL);
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 15, &play, 0), EINVAL);
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &play, 2), EINVAL);
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, NULL, 0), EINVAL);
	layout = play;
	layout.bits = 0;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = play;
	layout.bits = 33;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = play;
	layout.sample_interval = 0;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = play;
	layout.sample_interval = 0x10001U;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = play;
	layout.hstart = 16;
	layout.hstop = 16;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = play;
	layout.hstart = 7;
	layout.hstop = 6;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	layout = play;
	layout.offset = 0x10000U;
	CHECK_EQ_INT(sdw_cdns_port_write(&cdns, 2, &layout, 0), EINVAL);
	sdw_cdns_channel_enable(&cdns, 15, 0, 3);
	sdw_cdns_channel_enable(&cdns, 2, 2, 3);
	CHECK_EQ_INT(sdwmodel_trace_count(&model), before);

	sdw_bus_unlock(&bus);
	world_free();
}

static void
test_init_arguments(void)
{
	struct sdw_dp_layout bad_play;
	struct sdw_dp_layout bad_capture;

	world_init();
	CHECK_EQ_INT(sdw_port_init(NULL, &bus, &play, &capture), EINVAL);
	CHECK_EQ_INT(sdw_port_init(&ports, NULL, &play, &capture), EINVAL);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, NULL, &capture), EINVAL);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, NULL), EINVAL);

	/* The two directions are not interchangeable. */
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &capture, &play), EINVAL);

	/* Both pairs need their own data ports on both sides. */
	bad_play = play;
	bad_capture = capture;
	bad_capture.manager_port = play.manager_port;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &bad_capture), EINVAL);
	bad_capture = capture;
	bad_capture.peripheral_port = play.peripheral_port;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &bad_capture), EINVAL);

	/* A field that does not fit its register is an inconsistent layout. */
	bad_play = play;
	bad_play.channels = 0;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.bits = 33;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.hstart = 0;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.manager_port = 15;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);

	/* The direction flags are checked: a playback pair does not record, and the other way round. */
	bad_play = play;
	bad_play.capture = 1;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_capture = capture;
	bad_capture.capture = 0;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &bad_capture), EINVAL);

	/* Each field is refused just outside its range and accepted at the edge. */
	bad_play = play;
	bad_play.manager_port = 0;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.manager_port = 14;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), 0);
	bad_play = play;
	bad_play.peripheral_port = 0;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.peripheral_port = 15;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.peripheral_port = 14;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), 0);
	bad_play = play;
	bad_play.channels = 9;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.channels = 8;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), 0);
	bad_play = play;
	bad_play.bits = 0;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.bits = 32;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), 0);
	bad_play = play;
	bad_play.hstart = 8;
	bad_play.hstop = 7;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.hstop = 16;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.hstop = 15;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), 0);
	bad_play = play;
	bad_play.offset = 0;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.offset = 0x10000U;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.offset = 0xFFFFU;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), 0);
	bad_play = play;
	bad_play.sample_interval = 0;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.sample_interval = 0x10001U;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), EINVAL);
	bad_play = play;
	bad_play.sample_interval = 0x10000U;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &bad_play, &capture), 0);

	/* A good pair is accepted, and everything is idle on bank 0. */
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	CHECK(ports.bus == &bus);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_U32(ports.state[1], 0);
	CHECK_EQ_U32(ports.curr, 0);
	CHECK_EQ_U32(ports.layout[0].peripheral_port, 5);
	CHECK_EQ_U32(ports.layout[1].offset, 33);

	/* A missing mirror is refused by every operation. */
	CHECK_EQ_INT(sdw_port_prepare(NULL, 0), EINVAL);
	CHECK_EQ_INT(sdw_port_enable(NULL, 0), EINVAL);
	CHECK_EQ_INT(sdw_port_disable(NULL, 0), EINVAL);
	CHECK_EQ_INT(sdw_port_deprepare(NULL, 0), EINVAL);
	CHECK_EQ_INT(sdw_port_realign(NULL), EINVAL);
	world_free();
}

/*
 * The banks of the manager and the codec are put on bank 0 with every channel
 * off, wherever they start.
 */
static void
test_realign(void)
{
	static const uint32_t from_zero[] = {
		0x31053000U, 0x31013000U, 0x31007202U, 0xBF00700BU,
		0x31052000U, 0x31012000U, 0x31006202U, 0xBF00600BU
	};
	static const uint32_t from_one[] = {
		0x31052000U, 0x31012000U, 0x31006202U, 0xBF00600BU,
		0x31053000U, 0x31013000U, 0x31007202U
	};
	unsigned first;
	unsigned bank;
	unsigned port;

	/* Both sides start on bank 0: bank 1 first, then back to bank 0. */
	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &first), 0);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	for (bank = 0; bank < 2; bank++) {
		for (port = 1; port < 6; port++)
			sdwmodel_peripheral_set_byte(&model, 0, 0x100U * port + 0x20U + 0x10U * bank, 0xFF);
		for (port = 2; port < 4; port++)
			sdwmodel_poke(&model, BASE, 0x104U + 0x18U * bank + 0x80U * port, 0xFF);
	}
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_realign(&ports), 0);
	check_words(first, from_zero, COUNT_OF(from_zero));
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(model.peripheral[0].bank, 0);
	CHECK_EQ_INT(model.bank_switches, 2);
	CHECK_EQ_INT(ports.curr, 0);
	CHECK_EQ_INT(ports.epoch, bus.epoch);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);
	CHECK_EQ_INT(fake_log_count("sdw: bank"), 0);
	world_free();

	/* Both sides start on bank 1: one switch to bank 0, then bank 1 is cleared. */
	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &first), 0);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	model.mgr_bank = 1;
	model.peripheral[0].bank = 1;
	for (bank = 0; bank < 2; bank++) {
		sdwmodel_peripheral_set_byte(&model, 0, 0x520U + 0x10U * bank, 3);
		sdwmodel_peripheral_set_byte(&model, 0, 0x120U + 0x10U * bank, 3);
		sdwmodel_poke(&model, BASE, 0x204U + 0x18U * bank, 3);
		sdwmodel_poke(&model, BASE, 0x284U + 0x18U * bank, 3);
	}
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_realign(&ports), 0);
	check_words(first, from_one, COUNT_OF(from_one));
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(model.peripheral[0].bank, 0);
	CHECK_EQ_INT(model.bank_switches, 1);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);
	world_free();

	/* The manager is on bank 0 and the codec on bank 1: two switches meet on bank 0. */
	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &first), 0);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	model.mgr_bank = 0;
	model.peripheral[0].bank = 1;
	CHECK_EQ_INT(sdw_port_realign(&ports), 0);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(model.peripheral[0].bank, 0);
	CHECK_EQ_INT(ports.curr, 0);
	world_free();

	/* The manager is on bank 1 and the codec on bank 0: one switch is enough. */
	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &first), 0);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	model.mgr_bank = 1;
	model.peripheral[0].bank = 0;
	CHECK_EQ_INT(sdw_port_realign(&ports), 0);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(model.peripheral[0].bank, 0);
	CHECK_EQ_INT(ports.curr, 0);
	world_free();

	/* Without a started manager nothing is touched. */
	world_init();
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	CHECK_EQ_INT(sdw_port_realign(&ports), EINVAL);
	CHECK_EQ_INT(sdwmodel_trace_count(&model), 0);
	world_free();
}

/*
 * Playback and recording started and stopped one inside the other: the words
 * of each step are as worked out, and the channel enables of the pair that is
 * not being changed survive every switch.
 */
static void
test_crossing(void)
{
	unsigned first;

	brought_up();

	/* Playback prepare: fixed registers, bank 1 with the channels off, switch, prepare. */
	sdwmodel_poke(&model, BASE, 0x218U, 0x00040003U);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	check_words(first, words_play_prepare, COUNT_OF(words_play_prepare));
	CHECK_EQ_U32(ports.state[0], 1);
	check_active(0, 0);
	CHECK_EQ_INT(model.mgr_bank, 1);

	/* The codec's port 5 holds the modes cleared, the word length 15 and the channels prepared. */
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x502U), 0xF0U);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x503U), 15U);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x505U), 3U);

	/* The manager's port 2 in bank 1: word length 15 and the package bit cleared. */
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x218U), 0x00000F00U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x220U), 399U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x224U), 1U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x228U), 0x67U);

	/* Playback enable: the channels go on in bank 0 and it becomes active. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	check_words(first, words_play_enable, COUNT_OF(words_play_enable));
	CHECK_EQ_U32(ports.state[0], 2);
	check_active(3, 0);
	check_bank(1, 0, 0);

	/* Recording prepare: the playback channels are on in the bank that is written. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 1), 0);
	check_words(first, words_capture_prepare, COUNT_OF(words_capture_prepare));
	CHECK_EQ_U32(ports.state[1], 1);
	check_active(3, 0);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x102U), 0xF0U);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x103U), 15U);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x105U), 3U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x298U), 0x00000F00U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x2A4U), 0x21U);

	/* Recording enable: both pairs are on in both banks' turn. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_enable(&ports, 1), 0);
	check_words(first, words_capture_enable, COUNT_OF(words_capture_enable));
	CHECK_EQ_U32(ports.state[1], 2);
	check_active(3, 3);

	/* Playback disable: off in the new bank and in the bank that was active. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), 0);
	check_words(first, words_play_disable, COUNT_OF(words_play_disable));
	CHECK_EQ_U32(ports.state[0], 1);
	check_active(0, 3);
	check_bank(0, 0, 3);

	/* Playback deprepare: the channels are released and the banks are left alone. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), 0);
	check_words(first, words_play_deprepare, COUNT_OF(words_play_deprepare));
	CHECK_EQ_U32(ports.state[0], 0);
	check_active(0, 3);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x505U), 0U);

	/* Recording disable: everything is off in both banks. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_disable(&ports, 1), 0);
	check_words(first, words_capture_disable, COUNT_OF(words_capture_disable));
	CHECK_EQ_U32(ports.state[1], 1);
	check_active(0, 0);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);

	/* Recording deprepare ends it. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 1), 0);
	check_words(first, words_capture_deprepare, COUNT_OF(words_capture_deprepare));
	CHECK_EQ_U32(ports.state[1], 0);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x105U), 0U);
	CHECK_EQ_INT(fake_log_count("sdw: bank"), 0);
	world_free();
}

/*
 * The same in the other order, with the channel enables checked after every step.
 */
static void
test_crossing_reverse(void)
{
	brought_up();

	CHECK_EQ_INT(sdw_port_prepare(&ports, 1), 0);
	check_active(0, 0);
	CHECK_EQ_INT(sdw_port_enable(&ports, 1), 0);
	check_active(0, 3);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	check_active(0, 3);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	check_active(3, 3);
	CHECK_EQ_INT(sdw_port_disable(&ports, 1), 0);
	check_active(3, 0);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 1), 0);
	check_active(3, 0);
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), 0);
	check_active(0, 0);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), 0);
	check_active(0, 0);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);
	CHECK_EQ_INT(fake_log_count("sdw: bank"), 0);

	/* Prepare, release and prepare again are each a whole round. */
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), 0);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_U32(ports.state[0], 1);
	check_active(0, 0);
	world_free();
}

/*
 * What an operation does to a pair in a state it does not suit.
 */
static void
test_wrong_states(void)
{
	unsigned first;
	unsigned writes;

	brought_up();

	/* Nothing to enable, disable or release in idle: no access at all. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), EIO);
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), 0);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first);
	CHECK_EQ_U32(ports.state[0], 0);

	/* A pair that is only prepared is not disabled, and prepares again as a whole round. */
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + COUNT_OF(words_play_prepare));
	CHECK_EQ_U32(ports.state[0], 1);

	/* An enabled pair is not prepared again, and enabling it again is nothing. */
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), EBUSY);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first);
	CHECK_EQ_U32(ports.state[0], 2);

	/* Releasing an enabled pair turns it off first. */
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), 0);
	CHECK_EQ_U32(ports.state[0], 0);
	check_active(0, 0);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);
	world_free();

	/* A manager that is not running is not touched, and a stop still lowers the mirror. */
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	sdw_bus_stop(&bus);
	first = sdwmodel_command_count(&model);
	writes = write32_count;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 1), EINVAL);
	CHECK_EQ_INT(sdw_port_enable(&ports, 1), EINVAL);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first);
	CHECK_EQ_INT(ports.state[1], 0);
	CHECK_EQ_INT(ports.state[0], 2);
	CHECK_EQ_U32(write32_count, writes);

	/* A disable lowers the mirror and writes nothing, not even the manager's registers. */
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), EINVAL);
	CHECK_EQ_INT(ports.state[0], 1);
	CHECK_EQ_U32(write32_count, writes);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), EINVAL);
	CHECK_EQ_INT(ports.state[0], 0);
	CHECK_EQ_U32(write32_count, writes);
	world_free();

	/* Any nonzero direction is the recording pair. */
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 2), 0);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_U32(ports.state[1], 1);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, -1), 0);
	CHECK_EQ_U32(ports.state[1], 0);
	world_free();
}

/*
 * A prepare that fails leaves the pair idle.
 */
static void
test_prepare_failures(void)
{
	unsigned first;
	unsigned word;
	unsigned reads;
	uint64_t start;

	/* A refusal in the middle of the bank writes: nothing is switched. */
	brought_up();
	first = sdwmodel_command_count(&model);
	model.peripheral[0].fail_skip = 4;
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), EIO);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 5);
	CHECK_EQ_INT(model.bank_switches, 2);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(ports.curr, 0);

	/* The retry is a whole prepare. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + COUNT_OF(words_play_prepare));
	CHECK_EQ_U32(ports.state[0], 1);
	world_free();

	/* A refusal of the prepare request, after the switch: idle, on the new bank. */
	brought_up();
	model.peripheral[0].fail_skip = 13;
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), EIO);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_INT(model.mgr_bank, 1);
	check_active(0, 0);
	world_free();

	/*
	 * A refusal of any one write or read before the bank switch leaves the
	 * pair idle and the banks where they were: the fifteen words of the
	 * prepare are, up to the switch, the three of the fixed registers, the
	 * seven of the playback pair and the one of the recording pair's
	 * channel enable, and the clock scale.
	 */
	for (word = 0; word < 12U; word++) {
		brought_up();
		model.peripheral[0].fail_skip = word;
		model.peripheral[0].nak_count = 1;
		CHECK_EQ_INT(sdw_port_prepare(&ports, 0), EIO);
		CHECK_EQ_U32(ports.state[0], 0);
		CHECK_EQ_INT(model.mgr_bank, 0);
		CHECK_EQ_INT(ports.curr, 0);
		world_free();
	}

	/* A status bit of a channel the pair does not use is no reason to wait. */
	brought_up();
	sdwmodel_peripheral_set_byte(&model, 0, 0x504U, 0x04);
	start = fake_clock_us();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK(fake_clock_us() - start < 10000U);
	CHECK_EQ_U32(ports.state[0], 1);
	world_free();

	/*
	 * A channel that becomes ready after the last status read before the
	 * 100 ms are up is seen by one more read: the status is read on every
	 * step, and the last read is the one after the deadline.
	 */
	brought_up();
	sdwmodel_peripheral_set_byte(&model, 0, 0x504U, 3);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), ETIMEDOUT);
	reads = sdwmodel_command_count(&model) - first;
	CHECK(reads > 100U);

	/*
	 * The reads before the deadline are a sleep of 1 ms apart.  The last
	 * one follows the check that found the deadline passed, with no sleep
	 * in between, so it comes less than 1 ms after the one before.
	 */
	CHECK(status_read_at[1] - status_read_at[0] < 1000U);
	world_free();
	brought_up();
	sdwmodel_peripheral_set_byte(&model, 0, 0x504U, 3);
	first = sdwmodel_command_count(&model);
	now_clear_address = 0x504U;
	now_clear_count = first + reads - 1U;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(now_clear_address, 0);
	world_free();

	/* A channel that never becomes ready: the wait ends at 100 ms. */
	brought_up();
	sdwmodel_peripheral_set_byte(&model, 0, 0x504U, 3);
	start = fake_clock_us();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), ETIMEDOUT);
	CHECK(fake_clock_us() - start >= 100000U);
	CHECK(fake_clock_us() - start < 110000U);
	CHECK_EQ_U32(ports.state[0], 0);
	check_active(0, 0);
	world_free();

	/* A channel that becomes ready after 30 ms is waited for, and no longer. */
	brought_up();
	sdwmodel_peripheral_set_byte(&model, 0, 0x504U, 3);
	sleep_count = 0;
	sleep_clear_at = 30;
	sleep_clear_address = 0x504U;
	start = fake_clock_us();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK(fake_clock_us() - start >= 30000U);
	CHECK(fake_clock_us() - start < 40000U);
	CHECK_EQ_U32(ports.state[0], 1);
	world_free();

	/* The release waits the same way and ends idle even when it times out. */
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	sdwmodel_peripheral_set_byte(&model, 0, 0x504U, 3);
	start = fake_clock_us();
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), ETIMEDOUT);
	CHECK(fake_clock_us() - start >= 100000U);
	CHECK(fake_clock_us() - start < 110000U);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x505U), 0U);
	world_free();
}

/*
 * An enable that fails leaves the pair prepared, with its channels off.
 */
static void
test_enable_failures(void)
{
	unsigned first;
	unsigned switches;

	/* A refusal while the bank is written: the pair stays prepared and nothing switched. */
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	switches = (unsigned)model.bank_switches;
	model.peripheral[0].fail_skip = 2;
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), EIO);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.bank_switches, switches);
	check_active(0, 0);

	/* The retry enables it. */
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	CHECK_EQ_U32(ports.state[0], 2);
	check_active(3, 0);
	world_free();

	/* A refusal of the bank switch: the bank did not switch, the pair is prepared. */
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	switches = (unsigned)model.bank_switches;
	frame_hook = FRAME_NAK;
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), EIO);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.bank_switches, switches);
	CHECK_EQ_INT(model.mgr_bank, 1);
	CHECK_EQ_INT(ports.curr, 1);
	check_active(0, 0);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	check_active(3, 0);
	world_free();

	/*
	 * A timeout of the bank switch that did switch: the manager's bank decides,
	 * the pair is prepared, and the channels that came on are turned off at once.
	 */
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	frame_hook = FRAME_TIMEOUT;
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), ETIMEDOUT);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(ports.curr, 0);
	check_active(0, 0);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	check_active(3, 0);
	world_free();

	/* A timeout of the bank switch that did not switch: the bank stays. */
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	frame_hook = FRAME_TIMEOUT_NO_SWITCH;
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), ETIMEDOUT);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.mgr_bank, 1);
	CHECK_EQ_INT(ports.curr, 1);
	check_active(0, 0);
	world_free();

	/* A prepare whose bank switch timed out but took place keeps the new bank. */
	brought_up();
	frame_hook = FRAME_TIMEOUT;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), ETIMEDOUT);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_INT(model.mgr_bank, 1);
	CHECK_EQ_INT(ports.curr, 1);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + COUNT_OF(words_play_prepare));
	CHECK_EQ_INT(model.mgr_bank, 0);
	check_active(0, 0);
	world_free();
}

/*
 * A disable that fails part of the way still leaves the stopped pair off in
 * both banks once the next operation has run.
 */
static void
test_disable_failures(void)
{
	/* A refusal on the first write of the inactive bank: the active bank is written directly. */
	both_enabled();
	CHECK_EQ_U32(per_chen(5, 1), 3U);
	CHECK_EQ_U32(per_chen(1, 1), 0U);
	model.peripheral[0].fail_skip = 0;
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), EIO);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(ports.curr, 0);
	check_active(0, 3);

	/* The inactive bank still has the stopped pair on; the next operation clears it. */
	CHECK_EQ_U32(per_chen(5, 1), 3U);
	CHECK_EQ_INT(sdw_port_disable(&ports, 1), 0);
	check_active(0, 0);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);
	world_free();

	/* A refusal of the bank switch: the active bank is written directly, nothing switched. */
	both_enabled();
	frame_hook = FRAME_NAK;
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), EIO);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.mgr_bank, 0);
	check_active(0, 3);
	CHECK_EQ_INT(sdw_port_disable(&ports, 1), 0);
	check_active(0, 0);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);
	world_free();

	/* A refusal of the switch, then no answer to the direct clearing: the refusal is reported. */
	both_enabled();
	frame_hook = FRAME_NAK;
	model.peripheral[0].fail_skip = 16;
	model.peripheral[0].silent_count = 1;
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), EIO);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.mgr_bank, 0);
	world_free();

	/* No answer to the clearing of the old bank: only logged, and cleared later. */
	both_enabled();
	model.peripheral[0].fail_skip = 16;
	model.peripheral[0].silent_count = 1;
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), ENODATA);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.mgr_bank, 1);
	check_active(0, 3);
	CHECK_EQ_U32(per_chen(5, 0), 3U);
	CHECK_EQ_INT(sdw_port_disable(&ports, 1), 0);
	check_active(0, 0);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);
	world_free();

	/* A timeout of the bank switch that took place: the old bank is cleared too. */
	both_enabled();
	frame_hook = FRAME_TIMEOUT;
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), ETIMEDOUT);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.mgr_bank, 1);
	check_active(0, 3);
	CHECK_EQ_U32(per_chen(5, 0), 0U);
	CHECK_EQ_U32(mgr_chen(2, 0), 0U);
	world_free();

	/* A timeout of the bank switch that did not take place: the active bank is written. */
	both_enabled();
	frame_hook = FRAME_TIMEOUT_NO_SWITCH;
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), ETIMEDOUT);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.mgr_bank, 0);
	check_active(0, 3);
	world_free();

	/* A deprepare of an enabled pair goes through the same steps and ends idle. */
	both_enabled();
	frame_hook = FRAME_NAK;
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), EIO);
	CHECK_EQ_U32(ports.state[0], 0);
	check_active(0, 3);
	world_free();
}

/*
 * A change of the bus epoch makes the mirror stale.
 */
static void
test_epoch(void)
{
	unsigned first;
	unsigned switches;

	/* A disable and a deprepare after a change only forget, and touch nothing. */
	both_enabled();
	bus.epoch++;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), 0);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_U32(ports.state[1], 0);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 1), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first);
	world_free();

	/*
	 * An enable after a change puts the banks right first, which turns the
	 * channels that were left on off in both banks, and then finds the pair
	 * idle.
	 */
	both_enabled();
	bus.epoch++;
	switches = (unsigned)model.bank_switches;
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), EIO);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_U32(ports.state[1], 0);
	CHECK_EQ_INT(model.bank_switches, switches + 2);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(model.peripheral[0].bank, 0);
	CHECK_EQ_INT(ports.curr, 0);
	CHECK_EQ_INT(ports.epoch, bus.epoch);
	check_bank(0, 0, 0);
	check_bank(1, 0, 0);
	world_free();

	/* A prepare after a change puts the banks right and then prepares. */
	both_enabled();
	bus.epoch++;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 1), 0);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_U32(ports.state[1], 1);
	check_active(0, 0);
	CHECK_EQ_INT(model.mgr_bank, 1);
	world_free();

	/*
	 * A prepare whose realignment is refused stops there: it reports the
	 * refusal, writes nothing more, leaves the pair idle and the epoch
	 * unseen, so the next prepare aligns again and succeeds.
	 */
	brought_up();
	bus.epoch++;
	first = sdwmodel_command_count(&model);
	model.peripheral[0].fail_skip = 0;
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 1);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK(ports.epoch != bus.epoch);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(ports.epoch, bus.epoch);
	world_free();

	/* An enable whose realignment is refused reports the refusal, not an idle pair. */
	both_enabled();
	bus.epoch++;
	first = sdwmodel_command_count(&model);
	model.peripheral[0].fail_skip = 0;
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 1);
	CHECK(ports.epoch != bus.epoch);
	world_free();

	/* The codec sits on the other bank than the manager: the prepare meets it on bank 0 first. */
	brought_up();
	model.mgr_bank = 1;
	model.peripheral[0].bank = 0;
	bus.epoch++;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(model.mgr_bank, 1);
	CHECK_EQ_INT(model.peripheral[0].bank, 1);
	CHECK_EQ_INT(ports.curr, 1);
	check_active(0, 0);
	world_free();

	/* A bus that was started again is a change too. */
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	CHECK(ports.epoch != bus.epoch);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), 0);
	CHECK_EQ_U32(ports.state[0], 0);
	world_free();
}

/*
 * A codec that is not attached and initialised is left out, and the manager is
 * still written and switched.
 */
static void
test_absent_peripheral(void)
{
	static const uint32_t switch_to_one[] = { 0xBF00700BU };
	unsigned first;

	brought_up();
	bus.dev[1].state = SDW_DEV_ABSENT;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	check_words(first, switch_to_one, 1);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(model.mgr_bank, 1);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x218U), 0x00000F00U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x220U), 399U);

	/* Enable and disable are the same: the manager's channel enable and one switch each. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 1);
	CHECK_EQ_U32(mgr_chen(2, 0), 3U);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 1);
	CHECK_EQ_U32(mgr_chen(2, 0), 0U);
	CHECK_EQ_U32(mgr_chen(2, 1), 0U);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 1);
	world_free();

	/* A codec that is numbered and not initialised is left out as well. */
	brought_up();
	bus.dev[1].state = SDW_DEV_NUMBERED;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 1);
	world_free();

	/* A codec that asks for service is written to like an initialised one. */
	brought_up();
	bus.dev[1].state = SDW_DEV_ALERT;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + COUNT_OF(words_play_prepare));
	world_free();

	/* The banks of an absent codec are put right on the manager's side alone. */
	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_realign(&ports), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 2);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(ports.curr, 0);
	world_free();
}

/*
 * A bank switch that the manager does not show is logged and carried on with.
 */
static void
test_bank_log(void)
{
	unsigned first;
	unsigned reads;

	brought_up();
	reads = read32_count;
	model.bank_no_switch = 1;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(ports.curr, 1);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(fake_log_count("sdw: bank 0 -> 1 stat 0\n"), 1);

	/* The manager was read 21 times, 50 microseconds apart: 20 spins. */
	CHECK_EQ_U32(spin50_count, 20U);
	reads = read32_count - reads;
	model.bank_no_switch = 0;
	world_free();

	/* The manager that does show the bank leaves no line, costs no wait and 20 reads less. */
	brought_up();
	spin50_count = 0;
	first = read32_count;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(fake_log_count("sdw: bank"), 0);
	CHECK_EQ_U32(spin50_count, 0U);
	CHECK_EQ_U32(reads - (read32_count - first), 20U);
	world_free();
}

/*
 * A realign forgets what the mirror held, and the first operation of a mirror
 * that was never aligned aligns it.
 */
static void
test_first_alignment(void)
{
	unsigned dev_num;

	/* A realign called by hand lowers a prepared pair to idle. */
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_U32(ports.state[0], 1);
	CHECK_EQ_INT(sdw_port_realign(&ports), 0);
	CHECK_EQ_U32(ports.state[0], 0);
	CHECK_EQ_U32(ports.state[1], 0);
	check_active(0, 0);
	CHECK_EQ_INT(model.mgr_bank, 0);
	world_free();

	/* The codec is on the other bank, and nobody called the realign: the prepare does. */
	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	model.mgr_bank = 1;
	model.peripheral[0].bank = 0;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(model.peripheral[0].bank, model.mgr_bank);
	CHECK_EQ_INT(ports.curr, model.mgr_bank);
	CHECK_EQ_INT(ports.epoch, bus.epoch);
	CHECK_EQ_U32(ports.state[0], 1);
	world_free();

	/* The same with no codec yet: the manager alone is put right, and one switch follows. */
	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &play, &capture), 0);
	model.mgr_bank = 1;
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_INT(model.bank_switches, 2);
	CHECK_EQ_INT(model.mgr_bank, 1);
	CHECK_EQ_INT(ports.curr, 1);
	CHECK_EQ_INT(ports.epoch, bus.epoch);
	world_free();
}

/*
 * A layout whose numbers do not fit in one byte reaches both sides in two.
 */
static void
test_wide_layout(void)
{
	struct sdw_dp_layout wide;
	unsigned dev_num;

	world_init();
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	wide = play;
	wide.offset = 0x0123U;
	wide.sample_interval = 0x1234U;
	wide.bits = 24;
	wide.hstart = 5;
	wide.hstop = 12;
	CHECK_EQ_INT(sdw_port_init(&ports, &bus, &wide, &capture), 0);
	CHECK_EQ_INT(sdw_port_realign(&ports), 0);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);

	/* The codec's bank 1 registers of port 5: the interval is 0x1233, the offset 0x0123. */
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x503U), 23U);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x532U), 0x33U);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x533U), 0x12U);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x534U), 0x23U);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x535U), 0x01U);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x536U), 0x5CU);

	/* The manager's port 2 in bank 1: configuration, interval, offset, columns. */
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x218U), 0x00001700U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x220U), 0x1233U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x224U), 0x0123U);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x228U), 0x5CU);
	world_free();
}

/*
 * A frame the bank switch value cannot name is refused before the switch.
 */
static void
test_frame_shape(void)
{
	unsigned first;
	unsigned index;
	unsigned rows[3];
	unsigned columns[3];

	/* Rows other than 50, and columns that are odd, none or more than 16, have no value. */
	rows[0] = 64;
	columns[0] = 8;
	rows[1] = 50;
	columns[1] = 7;
	rows[2] = 50;
	columns[2] = 18;
	for (index = 0; index < 3; index++) {
		brought_up();
		bus.shape.rows = rows[index];
		bus.shape.columns = columns[index];
		CHECK_EQ_INT(sdw_port_prepare(&ports, 0), EINVAL);
		CHECK_EQ_U32(ports.state[0], 0);
		CHECK_EQ_INT(model.mgr_bank, 0);
		CHECK_EQ_INT(ports.curr, 0);
		world_free();
	}

	/* The smallest and the largest column count carry their own index. */
	brought_up();
	bus.shape.columns = 2;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_U32(sdwmodel_command_word(&model, first + 12U), 0xBF007008U);
	world_free();
	brought_up();
	bus.shape.columns = 16;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_U32(sdwmodel_command_word(&model, first + 12U), 0xBF00700FU);
	world_free();
}

/*
 * The operations take the bus lock inside and leave no lock behind.
 */
static void
test_locking(void)
{
	brought_up();
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), 0);
	CHECK_EQ_U32(fake_locks_held(), 0U);
	CHECK_EQ_INT(sdw_port_enable(&ports, 0), 0);
	CHECK_EQ_U32(fake_locks_held(), 0U);
	CHECK_EQ_INT(sdw_port_disable(&ports, 0), 0);
	CHECK_EQ_U32(fake_locks_held(), 0U);
	CHECK_EQ_INT(sdw_port_deprepare(&ports, 0), 0);
	CHECK_EQ_U32(fake_locks_held(), 0U);
	CHECK_EQ_INT(sdw_port_realign(&ports), 0);
	CHECK_EQ_U32(fake_locks_held(), 0U);

	/* A failing operation leaves none either. */
	sdw_bus_stop(&bus);
	CHECK_EQ_INT(sdw_port_prepare(&ports, 0), EINVAL);
	CHECK_EQ_U32(fake_locks_held(), 0U);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	world_free();
}

typedef void (*test_function_t)(void);

struct test_case {
	const char *name;
	test_function_t run;
};

static const struct test_case cases[] = {
	{ "manager-registers", test_manager_registers },
	{ "init-arguments", test_init_arguments },
	{ "realign", test_realign },
	{ "crossing", test_crossing },
	{ "crossing-reverse", test_crossing_reverse },
	{ "wrong-states", test_wrong_states },
	{ "prepare-failures", test_prepare_failures },
	{ "enable-failures", test_enable_failures },
	{ "disable-failures", test_disable_failures },
	{ "epoch", test_epoch },
	{ "absent-peripheral", test_absent_peripheral },
	{ "bank-log", test_bank_log },
	{ "first-alignment", test_first_alignment },
	{ "wide-layout", test_wide_layout },
	{ "frame-shape", test_frame_shape },
	{ "locking", test_locking }
};

int
main(void)
{
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-port: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}

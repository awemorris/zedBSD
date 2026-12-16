/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the codec's boot, clock, headphone and speaker routes, volume
 * and mute and of the register tables and decisions behind them, against the
 * SoundWire manager model with one peripheral that plays the codec.
 *
 * The expected register writes are worked out by hand from the codec's
 * register map and the vendor's procedures, apart from the driver's
 * constants, so that a wrong constant in the driver shows up as a failure:
 *   - a 32-bit register access is four byte commands at address, address + 1,
 *     + 2 and + 3, the least significant byte first;
 *   - the revision register packs the firmware as 0xMmss in bits 15:0 with
 *     the major in bits 3:0, the minor in bits 7:4 and the subminor in bits
 *     15:8: 0x0102 is the ROM (2.0.1), 0x0512 is 2.1.5 (the first firmware
 *     that can be handed over), 0x0012 is 2.1.0, 0x0022 is 2.2.0 (the first
 *     firmware that needs the shadow registers); the BIOS packs the same way
 *     in bits 31:16, so 0x01000102 is the ROM firmware with BIOS 0.0.1;
 *   - the volume steps are half decibels: the register holds 0x200 plus the
 *     step as a 9-bit two's complement, 0 dB being 0 and the lowest step
 *     (-114.5 dB) 0x11B; 25 % is -30 dB (step -60, 0x1C4), 50 % is -15 dB
 *     (step -30, 0x1E2), 75 % is -6.02 dB (step -12, 0x1F4), 10 % is -50 dB
 *     (step -100, 0x19C);
 *   - the speaker takes the playback port's two channels (sources 0x28 and
 *     0x29) on the serial port's two transmit inputs (0xC200 and 0xC210,
 *     the source number alone in the register); the serial port is
 *     configured as the provider in I2S with 4 slots of 16 bits at 48 kHz:
 *     the frame is 4 * 16 = 64 bit clocks so the bit clock is 48000 * 64 =
 *     3.072 MHz, which is 1/8 of the internal 24.576 MHz clock (the
 *     greatest common divisor of the two is 3.072 MHz, so N = 1 and M = 8:
 *     0x00010008); the frame length 64 is 0x40 in the frame register and 64
 *     shifted left by one, 0x80, in the register that counts bit clocks; the
 *     data control register of 0x3A at reset with its low nibble replaced by
 *     the I2S delay 2 is 0x32; each channel is 16 bits wide, which the
 *     field holds as 15 in bits 20:16, at slot position 0, the second one
 *     on the second phase (bit 0): 0x000F0000 and 0x000F0001; the frame
 *     clock is enabled (bit 0) before the bit clock (bit 1), and the two
 *     transmit channels last (0x3);
 *   - the speaker's level is not a register of the codec: it is a level
 *     the amplifiers will use, never above 0 dB, and a channel at 0 % takes
 *     nothing into the serial port;
 *   - the codec model's reactions are applied by the test after each access
 *     to the manager: a reset write moves the boot stage on, an interrupt
 *     request is answered in the shadow status, the PLL enable and the
 *     amplifier enable are answered by their ready bits.
 */

#include <errno.h>
#include <string.h>

#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

#include "ace-internal.h"

#define WINDOW		0x30100U
#define EVENTS_MAX	400U

static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

static struct sdwmodel model;
static struct sdw_cdns cdns;
static struct sdw_bus bus;
static struct cs42l43 codec;
static unsigned trouble_calls;

/* The io table the bus sees: the model's, with the codec model's reactions. */
static const struct drv_ace_io *real_io;
static struct drv_ace_io wrapped_io;

/* What the codec model does. */
struct scenario {
	unsigned status_after[8];	/* the boot status after reset n */
	uint32_t mcu_after[8];		/* the revision register after reset n, 0 for unchanged */
	unsigned status_count;
	unsigned patch_status;		/* the boot status after a patch is applied, 0 for unchanged */
	uint32_t patch_mcu;		/* the revision register after a patch is applied */
	int patch_silent;		/* the patch is never reported applied */
	int release_silent;		/* the release never moves the stage on */
	int control_silent;		/* the hand-over is never reported applied */
	int pll_silent;			/* the PLL never reports ready */
	int hp_silent;			/* the amplifier never reports its start or stop */
	int spk_silent;			/* the tweeter amplifiers never report their start or stop */
	int hsdet_silent;		/* the headset detect never reports its end */
	int unplug_on_detect;		/* the plug is pulled once the detect starts */
	unsigned resets;
	int interrupt_armed;
	int reset_latched;
	uint64_t latch_us;		/* when the reset write reached the codec */
	uint64_t first_look_us;		/* when the manager's peripheral status was first read after it */
	unsigned spins_5us_locked;	/* the same, made with the bus lock held */
	unsigned spins_5us;		/* how many busy waits of 5 microseconds were made */
	unsigned hp_delay_us;		/* how long the amplifier takes to report */
	uint64_t hp_due_us;
	unsigned max_timeouts;		/* the most commands in a row the bus saw time out */
	int silent_reset;		/* only the first byte of the reset write is answered */
	unsigned bad_state;		/* how often the codec was not BOOTING_RESET while resetting */
	int cancel_on_patch_start;	/* a stop is requested once the patch's start address is written */
	unsigned last_hp;
	unsigned last_spk;
};

static struct scenario scenario;

/* The time from which the stop port asks to stop, 0 for never. */
static uint64_t cancel_at_us;

/* One decoded register access. */
struct event {
	char kind;
	uint32_t address;
	uint32_t value;
};

struct evlist {
	struct event event[EVENTS_MAX];
	unsigned count;
};

static void
hook_trouble(
	void *context,
	unsigned dev_num)
{
	(void)context;
	(void)dev_num;
	trouble_calls++;
}

static uint32_t
peripheral_word(
	uint32_t address)
{
	return sdwmodel_peripheral_get_word(&model, 0, address);
}

static void
set_word(
	uint32_t address,
	uint32_t value)
{
	sdwmodel_peripheral_set_word(&model, 0, address, value);
}

/*
 * Plays the codec: looks at the registers the driver wrote and answers.
 */
static void
react(void)
{
	uint32_t word;

	/* The bus's count of timeouts in a row is watched. */
	if (bus.dev[1].timeouts > scenario.max_timeouts)
		scenario.max_timeouts = bus.dev[1].timeouts;

	/* While the codec is away resetting, its state says so. */
	if (model.peripheral[0].reset_pending && codec.state != CS42L43_BOOTING_RESET)
		scenario.bad_state++;

	/* A reset write: the codec starts again at the next boot stage. */
	if (!model.peripheral[0].reset_pending)
		scenario.reset_latched = 0;
	if (model.peripheral[0].reset_pending && !scenario.reset_latched) {
		scenario.reset_latched = 1;
		scenario.latch_us = fake_clock_us();
		scenario.first_look_us = 0;
		set_word(0x3020, 0);
		if (scenario.resets < scenario.status_count) {
			set_word(0x11401C, scenario.status_after[scenario.resets]);
			if (scenario.mcu_after[scenario.resets] != 0)
				set_word(0x114000, scenario.mcu_after[scenario.resets]);
		}
		set_word(0x300C, 0);
		scenario.resets++;
	}

	/* An interrupt request: the patch or the hand-over is applied. */
	word = peripheral_word(0x10094);
	if (word == 1 && !scenario.interrupt_armed) {
		scenario.interrupt_armed = 1;
		if (!scenario.patch_silent) {
			set_word(0x1B310, peripheral_word(0x1B310) | 1);
			if (scenario.patch_mcu != 0)
				set_word(0x114000, scenario.patch_mcu);
			if (scenario.patch_status != 0)
				set_word(0x11401C, scenario.patch_status);
		}
	} else if (word == 4 && !scenario.interrupt_armed) {
		scenario.interrupt_armed = 1;
		if (!scenario.control_silent)
			set_word(0x1B310, peripheral_word(0x1B310) | 0x10);
	} else if (word == 0) {
		scenario.interrupt_armed = 0;
	}

	/* The release: the processor moves on to its third stage. */
	if (peripheral_word(0x11400C) == 0) {
		set_word(0x11400C, 0xFFFFFFFFU);
		if (!scenario.release_silent)
			set_word(0x11401C, 3);
	}
	if (peripheral_word(0x11F8F8) == 0) {
		set_word(0x11F8F8, 0xFFFFFFFFU);
		if (!scenario.release_silent)
			set_word(0x11401C, 3);
	}

	/* The last identity byte was read: the reset write's answers are lost from now until just after it. */
	if (scenario.silent_reset == 1 && sdwmodel_command_count(&model) != 0 &&
	    sdwmodel_command_count(&model) <= SDWMODEL_COMMANDS_MAX &&
	    sdwmodel_command_word(&model, sdwmodel_command_count(&model) - 1) == 0x21005500U) {
		scenario.silent_reset = 2;
		model.drop_responses = 1;
	}
	if (scenario.silent_reset == 2 && scenario.reset_latched && fake_clock_us() > scenario.latch_us + 1000) {
		scenario.silent_reset = 3;
		model.drop_responses = 0;
	}

	/* The patch's start address was written: a stop is requested from now on. */
	if (scenario.cancel_on_patch_start && peripheral_word(0x114004) != 0)
		cancel_at_us = 1;

	/* The PLL enable: the PLL reports ready. */
	if ((peripheral_word(0x14000) & 1) != 0 && !scenario.pll_silent)
		set_word(0x1B30C, 1);

	/* The headset detect mode: the end is reported while the detect runs and not after. */
	if ((peripheral_word(0x10040) & 0x18000) == 0x18000) {
		if (!scenario.hsdet_silent)
			set_word(0x1B318, peripheral_word(0x1B318) | 0x200);
		if (scenario.unplug_on_detect)
			set_word(0x10028, 0);
	} else {
		set_word(0x1B318, peripheral_word(0x1B318) & ~0x200U);
	}

	/* The amplifier enable and disable: the start and stop are reported. */
	word = peripheral_word(0x1011C) & 1;
	if (word != scenario.last_hp) {
		scenario.last_hp = (unsigned)word;
		scenario.hp_due_us = fake_clock_us() + scenario.hp_delay_us;
	}
	/* The tweeter amplifiers' enable and disable: their start and stop are reported. */
	word = peripheral_word(0x10124) & 3;
	if (word != scenario.last_spk) {
		scenario.last_spk = (unsigned)word;
		if (!scenario.spk_silent)
			set_word(0x1B330, word != 0 ? 0xC0 : 0x300);
	}
	if (scenario.hp_due_us != 0 && fake_clock_us() >= scenario.hp_due_us) {
		scenario.hp_due_us = 0;
		if (!scenario.hp_silent)
			set_word(0x1B318, scenario.last_hp != 0 ? 0x800 : 0x400);
	}
}

static uint32_t
wrap_read32(void *context, uint32_t offset)
{
	uint32_t value;

	(void)context;
	value = real_io->read32(real_io->context, offset);
	if (offset == WINDOW + 0x50U && scenario.reset_latched && scenario.first_look_us == 0)
		scenario.first_look_us = fake_clock_us();
	react();
	return value;
}

static void
wrap_write32(void *context, uint32_t offset, uint32_t value)
{
	(void)context;
	real_io->write32(real_io->context, offset, value);
	react();
}

static void
wrap_spin_us(void *context, unsigned microseconds)
{
	(void)context;
	if (microseconds == 5) {
		scenario.spins_5us++;
		if (fake_lock_held_by_me(&bus.lock))
			scenario.spins_5us_locked++;
	}
	real_io->spin_us(real_io->context, microseconds);
	react();
}

static void
wrap_sleep_us(void *context, unsigned microseconds)
{
	(void)context;
	real_io->sleep_us(real_io->context, microseconds);
	react();
}

static uint64_t
wrap_now_us(void *context)
{
	(void)context;
	return real_io->now_us(real_io->context);
}

/* A stop port that asks to stop from a time on. */

static int
cancel_requested(void *context)
{
	(void)context;
	return cancel_at_us != 0 && fake_clock_us() >= cancel_at_us;
}

static const struct ace_cancel cancel_port = { cancel_requested, NULL };

/* What the codec shows when the test starts. */
struct preset {
	uint32_t mcu;
	uint32_t lock;
	uint32_t status;
	uint32_t relid;
};

/*
 * Builds the world: a started bus with the codec numbered 1, the registers
 * the boot looks at holding the values the test gives, and the codec probed
 * so that it is IDENTIFIED.
 */
static void
world(
	const struct preset *preset)
{
	struct cs42l43_identity identity;
	struct sdw_bus_hooks hooks;
	struct sdw_bus_shape shape;
	struct sdw_adr expected;
	unsigned dev_num;

	fake_log_clear();
	memset(&cdns, 0, sizeof(cdns));
	memset(&bus, 0, sizeof(bus));
	memset(&codec, 0, sizeof(codec));
	memset(&scenario, 0, sizeof(scenario));
	trouble_calls = 0;
	cancel_at_us = 0;
	sdwmodel_init(&model);
	sdwmodel_cadence_init(&model, WINDOW);
	sdwmodel_attach(&model, 0, codec_id);

	real_io = sdwmodel_io(&model);
	wrapped_io = *real_io;
	wrapped_io.read32 = wrap_read32;
	wrapped_io.write32 = wrap_write32;
	wrapped_io.spin_us = wrap_spin_us;
	wrapped_io.sleep_us = wrap_sleep_us;
	wrapped_io.now_us = wrap_now_us;

	hooks.trouble = hook_trouble;
	hooks.context = NULL;
	CHECK_EQ_INT(sdw_bus_init(&bus, &cdns, &wrapped_io, WINDOW, &hooks), 0);

	memset(&shape, 0, sizeof(shape));
	shape.rows = 50;
	shape.columns = 8;
	shape.frame_rate_hz = 48000;
	shape.mclk_hz = 19200000;
	shape.clock_hz = 19200000;
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);

	memset(&expected, 0, sizeof(expected));
	expected.version = 3;
	expected.manufacturer = 0x01FA;
	expected.part = 0x4243;
	expected.class_code = 1;
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	CHECK_EQ_INT(dev_num, 1);

	set_word(0x3000, 0x00042A43U);
	set_word(0x3004, 7);
	set_word(0xB02C, 3);
	set_word(0x114000, preset->mcu);
	set_word(0x101000, preset->lock);
	set_word(0x11401C, preset->status);
	set_word(0x300C, preset->relid);
	set_word(0x10040, 0x050106F3U);
	set_word(0x11090, 0x02000003U);
	set_word(0x100C4, 0x00000001U);
	set_word(0x11400C, 0xFFFFFFFFU);
	set_word(0x11F8F8, 0xFFFFFFFFU);

	codec.hs_bias = 5;
	cs42l43_bind(&codec, &bus, dev_num);
	CHECK_EQ_INT(codec.hs_bias, 0);
	CHECK_EQ_INT(cs42l43_probe(&codec, &identity), 0);
	CHECK_EQ_INT(codec.state, CS42L43_IDENTIFIED);
}

static void
world_free(void)
{
	sdwmodel_free(&model);
}

/* Starts a codec that boots at once, so that it is READY. */
static void
world_ready(void)
{
	static const struct preset ready = { 0x00000512U, 0, 4, 0x0F };

	world(&ready);
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), 0);
	CHECK_EQ_INT(codec.state, CS42L43_READY);
}

/* Appends one decoded access to a list. */
static void
ev(
	struct evlist *list,
	char kind,
	uint32_t address,
	uint32_t value)
{
	if (list->count >= EVENTS_MAX) {
		fake_fail(__FILE__, __LINE__, "too many events");
		return;
	}
	list->event[list->count].kind = kind;
	list->event[list->count].address = address;
	list->event[list->count].value = value;
	list->count++;
}

/* Appends the four reads of one boot observation. */
static void
ev_observe(
	struct evlist *list)
{
	ev(list, 'R', 0x1B010, 0);
	ev(list, 'R', 0x11401C, 0);
	ev(list, 'R', 0x114000, 0);
	ev(list, 'R', 0x101000, 0);
}

/* Appends the register patch the boot ends with. */
static void
ev_register_patch(
	struct evlist *list)
{
	ev(list, 'W', 0x4000, 0x55);
	ev(list, 'W', 0x4000, 0xAA);
	ev(list, 'W', 0x10084, 0);
	ev(list, 'W', 0x1741C, 0x00CD2000U);
	ev(list, 'W', 0x1718C, 3);
	ev(list, 'W', 0x4000, 0);
	ev(list, 'W', 0x7010, 2);
	ev(list, 'W', 0x1700C, 0x011B011BU);
	ev(list, 'W', 0x7068, 1);
	ev(list, 'W', 0x17004, 5);
	ev(list, 'W', 0x110B0, 0x80790079U);
	ev(list, 'W', 0x300C, 0x0F);
}

/*
 * Appends the jack detection's set-up the boot follows the patch with: the
 * detect timing and the automatic control are fields of registers that hold
 * more (the reset values 0x050106F3 and 0x02000003 are kept outside them:
 * bias ramp index 3 in bits 27:26, detect mode 2 in bits 16:15, detect time
 * index 4 in bits 10:8; tip detect mode 3 in bits 31:30, no mute on a button
 * in bit 23, sense trip 0 in bits 2:0), the interrupt gate is the byte
 * register 0xC1 set to 1, the tip debounce is 0x9B (inverted, 500 ms both
 * ways) and the headset events are unmasked in the mask register, whose
 * reset value 0xFFF loses bits 2, 3 and 9.
 */
static void
ev_jack_config(
	struct evlist *list)
{
	ev(list, 'R', 0x10040, 0);
	ev(list, 'W', 0x10040, 0x0D0104F3U);
	ev(list, 'R', 0x11090, 0);
	ev(list, 'W', 0x11090, 0xC2800000U);
	ev(list, 'w', 0xC1, 1);
	ev(list, 'W', 0x10020, 0x9B);
	ev(list, 'W', 0x1B0B8, 0xDF3);
}

/* Appends what a route with no input ends its table with: the capture port and the inputs off. */
static void
ev_capture_off(
	struct evlist *list)
{
	ev(list, 'W', 0xC280, 0);
	ev(list, 'W', 0xC290, 0);
	ev(list, 'W', 0x10108, 0);
}

/* Appends the hand-over of the processor to the host and the reset after it. */
static void
ev_disable_and_reset(
	struct evlist *list)
{
	ev(list, 'W', 0x11FE10, 0xF05AA50FU);
	ev(list, 'W', 0x11FE0C, 1);
	ev(list, 'W', 0x10094, 4);
	ev(list, 'W', 0x10094, 0);
	ev(list, 'R', 0x1B310, 0);
	ev(list, 'W', 0x3020, 0x5A000000U);
	ev(list, 'W', 0x7068, 1);
}

/*
 * Decodes the commands the model saw from index first on into register
 * accesses: a byte command at a codec address (0x100 and above) starts a
 * 32-bit access of four consecutive byte commands, the page registers are
 * followed, and the control port's own registers are left out.
 */
static void
decode(
	unsigned first,
	struct evlist *list)
{
	unsigned total;
	unsigned index;
	unsigned part;
	unsigned op;
	unsigned dev;
	unsigned wire;
	unsigned data;
	uint32_t word;
	uint32_t value;
	uint32_t address;
	unsigned page1;
	unsigned page2;

	list->count = 0;
	total = sdwmodel_command_count(&model);
	if (total > SDWMODEL_COMMANDS_MAX) {
		fake_fail(__FILE__, __LINE__, "%u commands do not fit the model's record", total);
		return;
	}
	page1 = 0;
	page2 = 0;
	for (index = 0; index < total; index++) {
		word = sdwmodel_command_word(&model, index);
		op = (word >> 28) & 0xF;
		dev = (word >> 24) & 0xF;
		wire = (word >> 8) & 0xFFFF;
		data = word & 0xFF;
		if (dev != 1 || (op != 2 && op != 3))
			continue;
		if (op == 3 && wire == 0x48) {
			page1 = data;
			continue;
		}
		if (op == 3 && wire == 0x49) {
			page2 = data;
			continue;
		}
		if (wire < 0x100) {
			/* The two one-byte registers of the codec's interrupt gate are kept, in lower case. */
			if ((wire == 0xC0 || wire == 0xC1) && index >= first)
				ev(list, op == 3 ? 'w' : 'r', wire, op == 3 ? data : 0);
			continue;
		}
		address = wire;
		if ((wire & 0x8000) != 0)
			address = ((uint32_t)page1 << 23) | ((uint32_t)page2 << 15) | (wire & 0x7FFF);
		value = 0;
		for (part = 0; part < 4 && index + part < total; part++) {
			word = sdwmodel_command_word(&model, index + part);
			if (((word >> 28) & 0xF) != op || (((word >> 8) & 0x7FFF) != ((wire & 0x7FFF) + part)))
				fake_fail(__FILE__, __LINE__, "command %u is not the byte %u of the access at 0x%x",
					  index + part, part, (unsigned)address);
			value |= (uint32_t)(word & 0xFF) << (8 * part);
		}
		if (index >= first)
			ev(list, op == 3 ? 'W' : 'R', address, op == 3 ? value : 0);
		index += 3;
	}
}

/* Compares the accesses since first with the expected list. */
static void
check_events(
	const char *what,
	unsigned first,
	const struct evlist *want)
{
	static struct evlist got;
	unsigned index;
	unsigned limit;
	int bad;

	decode(first, &got);
	bad = 0;
	if (got.count != want->count)
		bad = 1;
	limit = got.count < want->count ? got.count : want->count;
	for (index = 0; index < limit; index++) {
		if (got.event[index].kind != want->event[index].kind ||
		    got.event[index].address != want->event[index].address ||
		    got.event[index].value != want->event[index].value) {
			bad = 1;
			fake_fail(__FILE__, __LINE__, "%s: access %u is %c 0x%x 0x%x, want %c 0x%x 0x%x",
				  what, index, got.event[index].kind, (unsigned)got.event[index].address,
				  (unsigned)got.event[index].value, want->event[index].kind,
				  (unsigned)want->event[index].address, (unsigned)want->event[index].value);
			break;
		}
	}
	if (got.count != want->count)
		fake_fail(__FILE__, __LINE__, "%s: %u accesses, want %u", what, got.count, want->count);
	if (bad) {
		for (index = 0; index < got.count && index < 60; index++)
			fprintf(stderr, "  got %u: %c 0x%x 0x%x\n", index, got.event[index].kind,
				(unsigned)got.event[index].address, (unsigned)got.event[index].value);
	}
}

/* Counts the write accesses since first. */
static unsigned
count_writes(
	unsigned first)
{
	static struct evlist got;
	unsigned index;
	unsigned writes;

	decode(first, &got);
	writes = 0;
	for (index = 0; index < got.count; index++) {
		if (got.event[index].kind == 'W')
			writes++;
	}
	return writes;
}

/* Fills a patch file: the format, the load address and a few payload words. */
static void
make_patch(
	uint8_t *file,
	size_t size,
	unsigned format,
	uint32_t load)
{
	size_t index;

	memset(file, 0, size);
	file[0] = (uint8_t)format;
	file[1] = (uint8_t)(format >> 8);
	if (size >= 32) {
		file[28] = (uint8_t)load;
		file[29] = (uint8_t)(load >> 8);
		file[30] = (uint8_t)(load >> 16);
		file[31] = (uint8_t)(load >> 24);
	}
	for (index = 32; index < size; index++)
		file[index] = (uint8_t)(0xA0 + index);
}

/* The little-endian word at a byte offset of a patch file. */
static uint32_t
patch_word(
	const uint8_t *file,
	size_t offset)
{
	return (uint32_t)file[offset] | ((uint32_t)file[offset + 1] << 8) |
	       ((uint32_t)file[offset + 2] << 16) | ((uint32_t)file[offset + 3] << 24);
}

/* Appends the load of a patch file: its start address, its words, the request and the wait. */
static void
ev_patch_load(
	struct evlist *list,
	const uint8_t *file,
	size_t size,
	uint32_t load)
{
	size_t offset;

	ev(list, 'W', 0x114004, load);
	for (offset = 0; offset + 4 <= size; offset += 4)
		ev(list, 'W', load + 0x100000U + (uint32_t)offset, patch_word(file, offset));
	ev(list, 'W', 0x10094, 1);
	ev(list, 'W', 0x10094, 0);
	ev(list, 'R', 0x1B310, 0);
}

/* The percent-to-step table the volume code follows, computed with a series for the logarithm. */
static double
series_ln(
	double x)
{
	double y;
	double power;
	double sum;
	unsigned term;

	y = (x - 1.0) / (x + 1.0);
	power = y;
	sum = 0.0;
	for (term = 0; term < 40000; term++) {
		sum += power / (double)(2 * term + 1);
		power *= y * y;
	}
	return 2.0 * sum;
}

/*
 * The pure tables: the register patch, the routes, the boot decision and the
 * volume conversion.
 */
static void
test_tables(void)
{
	static const uint32_t patch_want[12][2] = {
		{ 0x4000, 0x55 }, { 0x4000, 0xAA }, { 0x10084, 0 },
		{ 0x1741C, 0x00CD2000U }, { 0x1718C, 3 }, { 0x4000, 0 },
		{ 0x7010, 2 }, { 0x1700C, 0x011B011BU }, { 0x7068, 1 },
		{ 0x17004, 5 }, { 0x110B0, 0x80790079U }, { 0x300C, 0x0F }
	};
	static const uint32_t asp_want[15][2] = {
		{ 0xA000, 0x00 }, { 0xA018, 0x32 }, { 0x705C, 0x02 },
		{ 0xA00C, 0x03 }, { 0x7058, 0x00010008U }, { 0xA004, 0x40 },
		{ 0xA010, 0x80 }, { 0xA068, 0x000F0000U }, { 0xA06C, 0x000F0001U },
		{ 0xA028, 0x000F0000U }, { 0xA02C, 0x000F0001U },
		{ 0xA000, 0x01 }, { 0xA000, 0x03 }, { 0xA024, 0x03 }, { 0xA020, 0x03 }
	};
	struct sdw_seq_step steps[16];
	struct cs42l43_boot_state state;
	struct cs42l43_boot_step step;
	unsigned count;
	unsigned index;
	uint32_t code;
	int want_step;
	double ratio;

	/* The register patch is the twelve writes in order, with no waits. */
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_patch(steps, 16, &count), 0);
	CHECK_EQ_INT(count, 12);
	for (index = 0; index < 12; index++) {
		CHECK_EQ_U32(steps[index].address, patch_want[index][0]);
		CHECK_EQ_U32(steps[index].value, patch_want[index][1]);
		CHECK_EQ_INT(steps[index].delay_us, 0);
	}
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_patch(steps, 11, &count), ENOMEM);
	CHECK_EQ_INT(count, 99);
	CHECK_EQ_INT(cs42l43_seq_patch(steps, 12, &count), 0);
	CHECK_EQ_INT(cs42l43_seq_patch(NULL, 16, &count), EINVAL);
	CHECK_EQ_INT(cs42l43_seq_patch(steps, 16, NULL), EINVAL);

	/* The headphone route: the mixer core, then the two amplifier mixers at 0 dB. */
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, steps, 16, &count), 0);
	CHECK_EQ_INT(count, 6);
	CHECK_EQ_U32(steps[0].address, 0x10114);
	CHECK_EQ_U32(steps[0].value, 1);
	CHECK_EQ_U32(steps[1].address, 0xC640);
	CHECK_EQ_U32(steps[1].value, 0x00800028U);
	CHECK_EQ_U32(steps[2].address, 0xC650);
	CHECK_EQ_U32(steps[2].value, 0x00800029U);

	/* With no input the capture port takes nothing and the inputs are disabled, after the output's writes. */
	CHECK_EQ_U32(steps[3].address, 0xC280);
	CHECK_EQ_U32(steps[3].value, 0);
	CHECK_EQ_U32(steps[4].address, 0xC290);
	CHECK_EQ_U32(steps[4].value, 0);
	CHECK_EQ_U32(steps[5].address, 0x10108);
	CHECK_EQ_U32(steps[5].value, 0);

	/* No output: the mixers listen to nothing and the core is off. */
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_NONE, CS42L43_IN_NONE, steps, 16, &count), 0);
	CHECK_EQ_INT(count, 6);
	CHECK_EQ_U32(steps[0].address, 0xC640);
	CHECK_EQ_U32(steps[0].value, 0x00800000U);
	CHECK_EQ_U32(steps[1].address, 0xC650);
	CHECK_EQ_U32(steps[1].value, 0x00800000U);
	CHECK_EQ_U32(steps[2].address, 0x10114);
	CHECK_EQ_U32(steps[2].value, 0);
	CHECK_EQ_U32(steps[3].address, 0xC280);
	CHECK_EQ_U32(steps[4].address, 0xC290);
	CHECK_EQ_U32(steps[5].address, 0x10108);

	/* The speaker route: the core on, the headphone mixers silent, the two transmit inputs on the playback port. */
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, steps, 16, &count), 0);
	CHECK_EQ_INT(count, 8);
	CHECK_EQ_U32(steps[0].address, 0x10114);
	CHECK_EQ_U32(steps[0].value, 1);
	CHECK_EQ_U32(steps[1].address, 0xC640);
	CHECK_EQ_U32(steps[1].value, 0x00800000U);
	CHECK_EQ_U32(steps[2].address, 0xC650);
	CHECK_EQ_U32(steps[2].value, 0x00800000U);
	CHECK_EQ_U32(steps[3].address, 0xC200);
	CHECK_EQ_U32(steps[3].value, 0x28);
	CHECK_EQ_U32(steps[4].address, 0xC210);
	CHECK_EQ_U32(steps[4].value, 0x29);
	CHECK_EQ_U32(steps[5].address, 0xC280);
	CHECK_EQ_U32(steps[6].address, 0xC290);
	CHECK_EQ_U32(steps[7].address, 0x10108);
	for (index = 0; index < 8; index++)
		CHECK_EQ_INT(steps[index].delay_us, 0);

	/* Both outputs: the headphone mixers take the playback port too. */
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_BOTH, CS42L43_IN_NONE, steps, 16, &count), 0);
	CHECK_EQ_INT(count, 8);
	CHECK_EQ_U32(steps[0].address, 0x10114);
	CHECK_EQ_U32(steps[0].value, 1);
	CHECK_EQ_U32(steps[1].address, 0xC640);
	CHECK_EQ_U32(steps[1].value, 0x00800028U);
	CHECK_EQ_U32(steps[2].address, 0xC650);
	CHECK_EQ_U32(steps[2].value, 0x00800029U);
	CHECK_EQ_U32(steps[3].address, 0xC200);
	CHECK_EQ_U32(steps[3].value, 0x28);
	CHECK_EQ_U32(steps[4].address, 0xC210);
	CHECK_EQ_U32(steps[4].value, 0x29);
	CHECK_EQ_U32(steps[5].address, 0xC280);
	CHECK_EQ_U32(steps[6].address, 0xC290);
	CHECK_EQ_U32(steps[7].address, 0x10108);
	for (index = 0; index < 8; index++)
		CHECK_EQ_INT(steps[index].delay_us, 0);

	/* The serial port's table: the set-up while it is off, then the frame clock, the bit clock and the channels. */
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_asp(steps, 16, &count), 0);
	CHECK_EQ_INT(count, 15);
	for (index = 0; index < 15; index++) {
		CHECK_EQ_U32(steps[index].address, asp_want[index][0]);
		CHECK_EQ_U32(steps[index].value, asp_want[index][1]);
		CHECK_EQ_INT(steps[index].delay_us, 0);
	}
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_asp(steps, 14, &count), ENOMEM);
	CHECK_EQ_INT(count, 99);
	CHECK_EQ_INT(cs42l43_seq_asp(steps, 15, &count), 0);
	CHECK_EQ_INT(cs42l43_seq_asp(NULL, 16, &count), EINVAL);
	CHECK_EQ_INT(cs42l43_seq_asp(steps, 16, NULL), EINVAL);

	/* The array that is too small, the inputs and bad values. */
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, steps, 2, &count), ENOMEM);
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, steps, 4, &count), ENOMEM);
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_BOTH, CS42L43_IN_NONE, steps, 4, &count), ENOMEM);
	CHECK_EQ_INT(cs42l43_seq_route((enum cs42l43_out)9, CS42L43_IN_NONE, steps, 16, &count), EINVAL);
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_NONE, (enum cs42l43_in)9, steps, 16, &count), EINVAL);
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_NONE, CS42L43_IN_NONE, NULL, 16, &count), EINVAL);
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_NONE, CS42L43_IN_NONE, steps, 16, NULL), EINVAL);

	/* Anchors of the volume curve worked out by hand. */
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, 100, &code), 0);
	CHECK_EQ_U32(code, 0x000);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, 0, &code), 0);
	CHECK_EQ_U32(code, 0x11B);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, 50, &code), 0);
	CHECK_EQ_U32(code, 0x1E2);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, 25, &code), 0);
	CHECK_EQ_U32(code, 0x1C4);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, 75, &code), 0);
	CHECK_EQ_U32(code, 0x1F4);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, 10, &code), 0);
	CHECK_EQ_U32(code, 0x19C);

	/*
	 * Every percentage from 1 to 99: the step is the integer nearest to
	 * 100 times the common logarithm of the percentage over 100, a
	 * lower step by 1 for each half decibel.
	 */
	for (index = 1; index <= 100; index++) {
		ratio = series_ln((double)index / 100.0) / 2.302585092994046 * 100.0;
		want_step = (int)(ratio < 0 ? ratio - 0.5 : ratio + 0.5);
		CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, index, &code), 0);
		CHECK_EQ_U32(code, (uint32_t)(0x200 + want_step) & 0x1FF);
	}

	/* The codes never rise with the percentage going down. */
	for (index = 1; index <= 100; index++) {
		uint32_t above;
		uint32_t below;

		cs42l43_volume_code(CS42L43_OUT_HEADPHONE, index, &above);
		cs42l43_volume_code(CS42L43_OUT_HEADPHONE, index - 1, &below);
		CHECK((above - 0x11B) >= (below - 0x11B) || above == 0);
	}

	/*
	 * The speaker follows the same curve and never goes above 0 dB: its code
	 * is 0 or has bit 8 set (a negative step), and 0 % is the lowest step.
	 */
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_SPEAKER, 100, &code), 0);
	CHECK_EQ_U32(code, 0x000);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_SPEAKER, 0, &code), 0);
	CHECK_EQ_U32(code, 0x11B);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_SPEAKER, 50, &code), 0);
	CHECK_EQ_U32(code, 0x1E2);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_SPEAKER, 25, &code), 0);
	CHECK_EQ_U32(code, 0x1C4);
	for (index = 0; index <= 100; index++) {
		uint32_t speaker;
		uint32_t headphone;

		CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_SPEAKER, index, &speaker), 0);
		CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, index, &headphone), 0);
		CHECK_EQ_U32(speaker, headphone);
		CHECK(speaker == 0 || (speaker & 0x100) != 0);
	}
	code = 0xDEAD;
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_SPEAKER, 101, &code), EINVAL);
	CHECK_EQ_U32(code, 0xDEAD);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_SPEAKER, 50, NULL), EINVAL);

	/* A percentage above 100, another output and NULL are refused. */
	code = 0xDEAD;
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, 101, &code), EINVAL);
	CHECK_EQ_U32(code, 0xDEAD);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_NONE, 50, &code), EINVAL);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_BOTH, 50, &code), EINVAL);
	CHECK_EQ_INT(cs42l43_volume_code(CS42L43_OUT_HEADPHONE, 50, NULL), EINVAL);

	/* The boot decision: every status of a patched, supported processor. */
	memset(&state, 0, sizeof(state));
	state.mcu_rev = 0x2105;
	state.bios_rev = 0;
	state.status = 4;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 0);
	state.status = 2;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 2);
	CHECK_EQ_INT(step.shadow, 0);
	state.status = 3;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 3);
	state.status = 1;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), EIO);
	state.status = 5;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), EIO);
	state.status = 0;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), EIO);

	/* The shadow image releases through the shadow register. */
	state.status = 2;
	state.mcu_rev = 0x2200;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 2);
	CHECK_EQ_INT(step.shadow, 1);
	state.mcu_rev = 0x21FF;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.shadow, 0);
	state.mcu_rev = 0x2001;
	state.bios_rev = 0x1002;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.shadow, 1);
	state.bios_rev = 0x1001;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.shadow, 0);

	/* The ROM processor loads a patch in its second stage and goes back for it in the third. */
	state.mcu_rev = 0x2001;
	state.bios_rev = 0;
	state.hw_lock = 0;
	state.status = 2;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 1);
	state.status = 3;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 4);

	/* The hardware lock refuses an unpatched processor in every status. */
	state.hw_lock = 1;
	state.status = 2;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), EPERM);
	state.status = 3;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), EPERM);
	state.status = 4;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), EPERM);
	state.status = 9;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), EPERM);

	/* A patched processor behind the lock is fine. */
	state.mcu_rev = 0x2105;
	state.status = 4;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 0);

	/* The hand-over needs either revision at its limit. */
	state.hw_lock = 0;
	state.status = 3;
	state.mcu_rev = 0x2104;
	state.bios_rev = 0;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), ENOTSUP);
	state.mcu_rev = 0x2100;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), ENOTSUP);
	state.mcu_rev = 0x2105;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 3);
	state.mcu_rev = 0x2104;
	state.bios_rev = 1;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 3);
	state.mcu_rev = 0x2001;
	state.bios_rev = 1;
	CHECK_EQ_INT(cs42l43_boot_decide(&state, &step), 0);
	CHECK_EQ_INT(step.action, 3);

	/* NULL arguments are refused. */
	CHECK_EQ_INT(cs42l43_boot_decide(NULL, &step), EINVAL);
	CHECK_EQ_INT(cs42l43_boot_decide(&state, NULL), EINVAL);
}

/*
 * A codec that is already at its last stage: the boot reads the processor's
 * state and ends with the register patch.
 */
static void
test_boot_done(void)
{
	static const struct preset patched = { 0x00000512U, 0, 4, 0x0F };
	static const struct preset locked_patched = { 0x00000512U, 2, 4, 0x0F };
	static struct evlist want;
	unsigned first;

	/* A patched processor at stage 4 with the reset mark set: the reads, then the patch. */
	world(&patched);
	codec.pll_refs = 2;
	codec.jack_pll = 1;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), 0);
	want.count = 0;
	ev(&want, 'R', 0x300C, 0);
	ev_observe(&want);
	ev_register_patch(&want);
	ev_jack_config(&want);
	check_events("boot done", first, &want);
	CHECK_EQ_INT(codec.state, CS42L43_READY);
	CHECK_EQ_INT(codec.pll_refs, 2);
	CHECK_EQ_INT(codec.jack_pll, 1);
	CHECK_EQ_INT(trouble_calls, 0);
	CHECK_EQ_INT(fake_locks_held(), 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: reset with clock references"), 0);

	/* A second boot of a ready codec is refused without touching it. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), EINVAL);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	CHECK_EQ_INT(codec.state, CS42L43_READY);
	world_free();

	/* The hardware lock does not matter once the processor is patched. */
	world(&locked_patched);
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), 0);
	world_free();

	/* A reset indicator of 0 drops the clock references and the amplifier. */
	{
		static const struct preset was_reset = { 0x00000512U, 0, 4, 0 };

		world(&was_reset);
		codec.pll_refs = 2;
		codec.jack_pll = 1;
		codec.hp_on = 1;
		codec.hs_bias = 1;
		CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), 0);
		CHECK_EQ_INT(codec.pll_refs, 0);
		CHECK_EQ_INT(codec.jack_pll, 0);
		CHECK_EQ_INT(codec.hp_on, 0);
		CHECK_EQ_INT(codec.hs_bias, 0);
		CHECK_EQ_INT(fake_log_count("cs42l43: reset with clock references 2 jack 1\n"), 1);
		world_free();
	}

	/* A codec that was not identified, a missing codec and a missing bus are refused. */
	world(&patched);
	codec.state = CS42L43_NONE;
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), EINVAL);
	CHECK_EQ_INT(cs42l43_boot(NULL, NULL, NULL), EINVAL);
	world_free();
}

/*
 * The processor in its third stage is handed over to the host and the codec
 * is reset; it comes back at the last stage.
 */
static void
test_boot_reset(void)
{
	static const struct preset patched3 = { 0x00000512U, 0, 3, 0x0F };
	static const struct preset bios_only = { 0x01000102U, 0, 3, 0x0F };
	static struct evlist want;
	unsigned first;
	uint64_t started;
	uint64_t elapsed;

	/* The hand-over, the reset write, the wait for the codec, then the patch. */
	world(&patched3);
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000);
	codec.pll_refs = 1;
	first = sdwmodel_command_count(&model);
	started = fake_clock_us();
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), 0);
	elapsed = fake_clock_us() - started;
	want.count = 0;
	ev(&want, 'R', 0x300C, 0);
	ev_observe(&want);
	ev_disable_and_reset(&want);
	ev_observe(&want);
	ev_register_patch(&want);
	ev_jack_config(&want);
	check_events("boot reset", first, &want);
	CHECK_EQ_INT(codec.state, CS42L43_READY);
	CHECK_EQ_INT(codec.dev_num, 1);
	CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 2);
	CHECK_EQ_INT(scenario.resets, 1);
	CHECK_EQ_INT(scenario.bad_state, 0);
	CHECK_EQ_INT(codec.pll_refs, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: reset with clock references 1 jack 0\n"), 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: soft reset gen 1 -> 2 in "), 1);
	CHECK_EQ_INT(trouble_calls, 0);
	CHECK_EQ_INT(fake_locks_held(), 0);
	CHECK(elapsed >= 100000 && elapsed < 200000);
	CHECK(scenario.first_look_us != 0);
	CHECK(scenario.first_look_us - scenario.latch_us >= 20000);
	CHECK(scenario.first_look_us - scenario.latch_us < 26000);
	world_free();

	/* The reset write that gets no answer at all does not stop the boot. */
	world(&patched3);
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 0, 100000);
	scenario.silent_reset = 1;
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), 0);
	CHECK_EQ_INT(scenario.resets, 1);
	CHECK_EQ_INT(scenario.silent_reset, 3);
	CHECK_EQ_INT(codec.state, CS42L43_READY);
	CHECK_EQ_INT(trouble_calls, 0);
	CHECK_EQ_INT(scenario.max_timeouts, 0);
	world_free();

	/* A BIOS at the limit is enough for the hand-over, whatever the firmware. */
	world(&bios_only);
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000);
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), 0);
	world_free();

	/* A codec that never returns after the reset: ETIMEDOUT after 5000 ms, FAILED. */
	world(&patched3);
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000000);
	started = fake_clock_us();
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), ETIMEDOUT);
	elapsed = fake_clock_us() - started;
	CHECK_EQ_INT(codec.state, CS42L43_FAILED);
	CHECK(elapsed >= 5000000 && elapsed < 5300000);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* A codec that does not leave the bus: ETIMEDOUT after the 100 ms wait. */
	world(&patched3);
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	started = fake_clock_us();
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), ETIMEDOUT);
	elapsed = fake_clock_us() - started;
	CHECK_EQ_INT(codec.state, CS42L43_FAILED);
	CHECK(elapsed >= 100000 && elapsed < 200000);
	world_free();

	/* A hand-over that the processor never reports applied: ETIMEDOUT after 20 ms. */
	world(&patched3);
	scenario.control_silent = 1;
	started = fake_clock_us();
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), ETIMEDOUT);
	elapsed = fake_clock_us() - started;
	CHECK_EQ_INT(codec.state, CS42L43_FAILED);
	CHECK(elapsed >= 20000 && elapsed < 26000);
	CHECK_EQ_INT(scenario.resets, 0);
	world_free();
}

/*
 * The ROM processor with a patch file: the patch is loaded, the processor
 * is released, handed over, reset and patched.
 */
static void
test_boot_patch(void)
{
	static const struct preset rom2 = { 0x00000102U, 0, 2, 0x0F };
	static const struct preset rom3 = { 0x00000102U, 0, 3, 0x0F };
	static const struct preset shadow2 = { 0x00000022U, 0, 2, 0x0F };
	static const struct preset locked = { 0x00000102U, 2, 2, 0x0F };
	static const struct preset old3 = { 0x00000012U, 0, 3, 0x0F };
	static const struct preset odd = { 0x00000102U, 0, 7, 0x0F };
	static uint8_t file[48];
	static uint8_t big[44];
	struct ace_fw_image image;
	static struct evlist want;
	unsigned first;
	unsigned round;

	make_patch(file, sizeof(file), 3, 0x00030000U);
	image.data = file;
	image.size = sizeof(file);
	image.reserved = 0;

	/* Patch needed: the load, the release, the hand-over and the reset, four rounds. */
	world(&rom2);
	scenario.patch_mcu = 0x00000512U;
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), 0);
	want.count = 0;
	ev(&want, 'R', 0x300C, 0);
	ev_observe(&want);
	ev_patch_load(&want, file, sizeof(file), 0x00030000U);
	ev_observe(&want);
	ev(&want, 'W', 0x11400C, 0);
	ev(&want, 'R', 0x11401C, 0);
	ev_observe(&want);
	ev_disable_and_reset(&want);
	ev_observe(&want);
	ev_register_patch(&want);
	ev_jack_config(&want);
	check_events("boot patch", first, &want);
	CHECK_EQ_INT(codec.state, CS42L43_READY);
	CHECK_EQ_INT(trouble_calls, 0);
	world_free();

	/* No patch available: ENOENT, nothing written, the codec can be tried again. */
	world(&rom2);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), ENOENT);
	want.count = 0;
	ev(&want, 'R', 0x300C, 0);
	ev_observe(&want);
	check_events("boot without a patch", first, &want);
	CHECK_EQ_INT(codec.state, CS42L43_IDENTIFIED);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* The shadow image is released through the shadow register. */
	world(&shadow2);
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), 0);
	want.count = 0;
	ev(&want, 'R', 0x300C, 0);
	ev_observe(&want);
	ev(&want, 'W', 0x11F8F8, 0);
	ev(&want, 'R', 0x11401C, 0);
	ev_observe(&want);
	ev_disable_and_reset(&want);
	ev_observe(&want);
	ev_register_patch(&want);
	ev_jack_config(&want);
	check_events("boot shadow", first, &want);
	world_free();

	/* A processor that goes back to its second stage for a patch: five rounds. */
	world(&rom3);
	scenario.patch_mcu = 0x00000512U;
	scenario.status_after[0] = 2;
	scenario.status_after[1] = 4;
	scenario.status_count = 2;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), 0);
	want.count = 0;
	ev(&want, 'R', 0x300C, 0);
	ev_observe(&want);
	ev(&want, 'W', 0x11FE00, 0x80000000U);
	ev(&want, 'W', 0x11FE04, 0);
	ev(&want, 'W', 0x3020, 0x5A000000U);
	ev(&want, 'W', 0x7068, 1);
	ev_observe(&want);
	ev_patch_load(&want, file, sizeof(file), 0x00030000U);
	ev_observe(&want);
	ev(&want, 'W', 0x11400C, 0);
	ev(&want, 'R', 0x11401C, 0);
	ev_observe(&want);
	ev_disable_and_reset(&want);
	ev_observe(&want);
	ev_register_patch(&want);
	ev_jack_config(&want);
	check_events("boot unpatched stage 3", first, &want);
	CHECK_EQ_INT(codec.state, CS42L43_READY);
	CHECK_EQ_INT(scenario.resets, 2);
	world_free();

	/* Five rounds that never reach the last stage end in ETIMEDOUT, FAILED. */
	world(&rom3);
	scenario.patch_mcu = 0x00000512U;
	{
		unsigned i;

		for (i = 0; i < 8; i++)
			scenario.status_after[i] = 3;
	}
	scenario.status_count = 8;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), ETIMEDOUT);
	CHECK_EQ_INT(codec.state, CS42L43_FAILED);
	CHECK_EQ_INT(scenario.resets, 5);
	CHECK_EQ_INT(trouble_calls, 0);
	world_free();

	/* The hardware lock on an unpatched processor: EPERM, nothing written. */
	world(&locked);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), EPERM);
	CHECK_EQ_INT(count_writes(first), 0);
	CHECK_EQ_INT(codec.state, CS42L43_IDENTIFIED);
	world_free();

	/* A firmware too old to hand over: ENOTSUP, nothing written. */
	world(&old3);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), ENOTSUP);
	CHECK_EQ_INT(count_writes(first), 0);
	CHECK_EQ_INT(codec.state, CS42L43_IDENTIFIED);
	world_free();

	/* A boot stage the processor does not have: EIO, FAILED. */
	world(&odd);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), EIO);
	CHECK_EQ_INT(count_writes(first), 0);
	CHECK_EQ_INT(codec.state, CS42L43_FAILED);
	world_free();

	/* A patch that the processor never reports applied: ETIMEDOUT after 500 ms. */
	world(&rom2);
	scenario.patch_silent = 1;
	{
		uint64_t started = fake_clock_us();
		uint64_t elapsed;

		CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), ETIMEDOUT);
		elapsed = fake_clock_us() - started;
		CHECK(elapsed >= 500000 && elapsed < 530000);
	}
	CHECK_EQ_INT(codec.state, CS42L43_FAILED);
	world_free();

	/* A release that does not move the processor on: ETIMEDOUT after 20 ms. */
	world(&shadow2);
	scenario.release_silent = 1;
	{
		uint64_t started = fake_clock_us();
		uint64_t elapsed;

		CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), ETIMEDOUT);
		elapsed = fake_clock_us() - started;
		CHECK(elapsed >= 20000 && elapsed < 26000);
	}
	CHECK_EQ_INT(codec.state, CS42L43_FAILED);
	world_free();

	/* A file that is only a part of a word longer than a whole number of words loads the whole words. */
	make_patch(big, sizeof(big), 3, 0x00000100U);
	image.data = big;
	image.size = 43;
	world(&rom2);
	scenario.patch_mcu = 0x00000512U;
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), 0);
	{
		static struct evlist got;
		unsigned stores;
		unsigned i;

		decode(first, &got);
		stores = 0;
		for (i = 0; i < got.count; i++) {
			if (got.event[i].kind == 'W' && got.event[i].address >= 0x100100 && got.event[i].address < 0x100200)
				stores++;
		}
		CHECK_EQ_INT(stores, 10);
	}
	world_free();

	/* A bad header writes nothing at all: every rule of the check in turn. */
	for (round = 0; round < 8; round++) {
		image.data = file;
		image.size = sizeof(file);
		make_patch(file, sizeof(file), 3, 0x00030000U);
		if (round == 0)
			make_patch(file, sizeof(file), 2, 0x00030000U);
		if (round == 1)
			make_patch(file, sizeof(file), 0x0103, 0x00030000U);
		if (round == 2)
			image.size = 31;
		if (round == 3)
			make_patch(file, sizeof(file), 3, 0x47FFFFD0U);
		if (round == 4)
			make_patch(file, sizeof(file), 3, 0x00030002U);
		if (round == 5)
			image.data = NULL;
		if (round == 6)
			image.size = 0;
		if (round == 7)
			make_patch(file, sizeof(file), 3, 0x47EFFFD4U);
		world(&rom2);
		first = sdwmodel_command_count(&model);
		CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), EINVAL);
		CHECK_EQ_INT(count_writes(first), 0);
		CHECK_EQ_INT(codec.state, CS42L43_IDENTIFIED);
		world_free();
	}

	/* The largest load address that still fits is accepted by the check. */
	make_patch(file, sizeof(file), 3, 0x47EFFFD0U);
	image.data = file;
	image.size = sizeof(file);
	world(&rom2);
	scenario.patch_silent = 1;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, NULL), ETIMEDOUT);
	CHECK(count_writes(first) > 10);
	world_free();
}

/* The stop port: a request during each kind of wait ends the boot within 100 ms. */
static void
test_boot_cancel(void)
{
	static const struct preset rom2 = { 0x00000102U, 0, 2, 0x0F };
	static const struct preset patched3 = { 0x00000512U, 0, 3, 0x0F };
	static uint8_t file[48];
	struct ace_fw_image image;
	uint64_t started;
	uint64_t returned;
	unsigned first;

	make_patch(file, sizeof(file), 3, 0x00030000U);
	image.data = file;
	image.size = sizeof(file);
	image.reserved = 0;

	/* During the wait for the patch to be applied. */
	world(&rom2);
	scenario.patch_silent = 1;
	started = fake_clock_us();
	cancel_at_us = started + 100000;
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, &cancel_port), ECANCELED);
	returned = fake_clock_us();
	CHECK(returned >= cancel_at_us && returned - cancel_at_us <= 100000);
	CHECK_EQ_INT(codec.state, CS42L43_NONE);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* During the wait for the codec to come back after its reset. */
	world(&patched3);
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000000);
	started = fake_clock_us();
	cancel_at_us = started + 1000000;
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, &cancel_port), ECANCELED);
	returned = fake_clock_us();
	CHECK(returned >= cancel_at_us && returned - cancel_at_us <= 100000);
	CHECK_EQ_INT(codec.state, CS42L43_NONE);
	world_free();

	/* During the wait for the codec to leave the bus. */
	world(&patched3);
	scenario.status_after[0] = 4;
	scenario.status_count = 1;
	started = fake_clock_us();
	cancel_at_us = started + 50000;
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, &cancel_port), ECANCELED);
	returned = fake_clock_us();
	CHECK(returned >= cancel_at_us && returned - cancel_at_us <= 100000);
	CHECK_EQ_INT(codec.state, CS42L43_NONE);
	world_free();

	/* A request made while the patch is being written stops it before the first word. */
	world(&rom2);
	scenario.cancel_on_patch_start = 1;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, &cancel_port), ECANCELED);
	CHECK_EQ_INT(count_writes(first), 1);
	CHECK_EQ_U32(peripheral_word(0x114004), 0x00030000U);
	CHECK_EQ_INT(codec.state, CS42L43_NONE);
	world_free();

	/* A request already made at the start writes nothing. */
	world(&rom2);
	cancel_at_us = fake_clock_us();
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_boot(&codec, &image, &cancel_port), ECANCELED);
	CHECK_EQ_INT(count_writes(first), 0);
	CHECK_EQ_INT(codec.state, CS42L43_NONE);
	world_free();
}

/* The clock: the start, the references, the uninterrupted switch and the stop. */
static void
test_pll(void)
{
	static struct evlist want;
	unsigned first;
	unsigned total;
	unsigned index;
	unsigned at;
	uint64_t started;
	uint64_t elapsed;

	/* The first get starts the PLL from the SoundWire clock of 9.6 MHz, divided by 4. */
	world_ready();
	set_word(0x7034, 0xF0);
	set_word(0x14000, 0x80);
	set_word(0x14008, 0x300);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	want.count = 0;
	ev(&want, 'R', 0x7034, 0);
	ev(&want, 'W', 0x7034, 0xF5);
	ev(&want, 'W', 0x14004, 0x50000000U);
	ev(&want, 'R', 0x14000, 0);
	ev(&want, 'W', 0x14000, 0x82);
	ev(&want, 'R', 0x14008, 0);
	ev(&want, 'W', 0x14008, 0x3A4);
	ev(&want, 'R', 0x7034, 0);
	ev(&want, 'W', 0x7034, 0xFD);
	ev(&want, 'R', 0x1B00C, 0);
	ev(&want, 'R', 0x14000, 0);
	ev(&want, 'W', 0x14000, 0x83);
	ev(&want, 'R', 0x1B30C, 0);
	ev(&want, 'W', 0x7068, 0);
	ev(&want, 'W', 0x7004, 1);
	check_events("pll get", first, &want);
	CHECK_EQ_INT(codec.pll_refs, 1);
	CHECK_EQ_INT(scenario.spins_5us, 1);
	CHECK_EQ_INT(scenario.spins_5us_locked, 1);

	/* The oscillator divider and the clock source go out as eight consecutive commands. */
	total = sdwmodel_command_count(&model);
	at = total;
	for (index = first; index + 7 < total; index++) {
		if (sdwmodel_command_word(&model, index) == 0x31706800U)
			at = index;
	}
	CHECK(at != total);
	CHECK_EQ_U32(sdwmodel_command_word(&model, at + 1), 0x31706900U);
	CHECK_EQ_U32(sdwmodel_command_word(&model, at + 2), 0x31706A00U);
	CHECK_EQ_U32(sdwmodel_command_word(&model, at + 3), 0x31706B00U);
	CHECK_EQ_U32(sdwmodel_command_word(&model, at + 4), 0x31700401U);
	CHECK_EQ_U32(sdwmodel_command_word(&model, at + 5), 0x31700500U);
	CHECK_EQ_U32(sdwmodel_command_word(&model, at + 6), 0x31700600U);
	CHECK_EQ_U32(sdwmodel_command_word(&model, at + 7), 0x31700700U);
	CHECK_EQ_INT(at + 8, total);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* A second get only counts. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	CHECK_EQ_INT(codec.pll_refs, 2);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);

	/* A put that is not the last only counts. */
	cs42l43_pll_put(&codec);
	CHECK_EQ_INT(codec.pll_refs, 1);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);

	/* The last put stops the clock: the source back, then the PLL and its reference off. */
	cs42l43_pll_put(&codec);
	CHECK_EQ_INT(codec.pll_refs, 0);
	want.count = 0;
	ev(&want, 'W', 0x7004, 0);
	ev(&want, 'W', 0x7068, 1);
	ev(&want, 'R', 0x14000, 0);
	ev(&want, 'W', 0x14000, 0x82);
	ev(&want, 'R', 0x7034, 0);
	ev(&want, 'W', 0x7034, 0xF5);
	check_events("pll put", first, &want);
	CHECK_EQ_INT(scenario.spins_5us, 2);
	CHECK_EQ_INT(scenario.spins_5us_locked, 2);
	total = sdwmodel_command_count(&model);
	at = total;
	for (index = first; index + 7 < total; index++) {
		if (sdwmodel_command_word(&model, index) == 0x31700400U)
			at = index;
	}
	CHECK(at != total);
	CHECK_EQ_U32(sdwmodel_command_word(&model, at + 4), 0x31706801U);

	/* A put at 0 is logged and the count stays 0. */
	first = sdwmodel_command_count(&model);
	cs42l43_pll_put(&codec);
	CHECK_EQ_INT(codec.pll_refs, 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: clock put without a reference\n"), 1);
	world_free();

	/* A PLL that never locks: ETIMEDOUT after 200 ms, the count unchanged, the PLL switched off again. */
	world_ready();
	scenario.pll_silent = 1;
	first = sdwmodel_command_count(&model);
	started = fake_clock_us();
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), ETIMEDOUT);
	elapsed = fake_clock_us() - started;
	CHECK(elapsed >= 200000 && elapsed < 230000);
	CHECK_EQ_INT(codec.pll_refs, 0);
	CHECK_EQ_INT(peripheral_word(0x14000) & 1, 0);
	CHECK_EQ_INT(peripheral_word(0x7034) & 8, 0);
	CHECK_EQ_INT(peripheral_word(0x7004), 0);
	CHECK_EQ_INT(codec.state, CS42L43_READY);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* A stop request during the wait for the lock: ECANCELED within 100 ms. */
	world_ready();
	scenario.pll_silent = 1;
	started = fake_clock_us();
	cancel_at_us = started + 30000;
	CHECK_EQ_INT(cs42l43_pll_get(&codec, &cancel_port), ECANCELED);
	CHECK(fake_clock_us() >= cancel_at_us && fake_clock_us() - cancel_at_us <= 100000);
	CHECK_EQ_INT(codec.pll_refs, 0);
	CHECK_EQ_INT(peripheral_word(0x14000) & 1, 0);
	world_free();

	/* A put whose writes fail still lowers the count. */
	world_ready();
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	sdwmodel_free(&model);
	world_ready();
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	model.peripheral[0].nak_count = 1000;
	cs42l43_pll_put(&codec);
	CHECK_EQ_INT(codec.pll_refs, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: clock stop failed:"), 1);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* A get whose writes fail leaves the count and reports EIO. */
	world_ready();
	model.peripheral[0].nak_count = 1000;
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), EIO);
	CHECK_EQ_INT(codec.pll_refs, 0);
	world_free();

	/* A clock that no row fits: EIO and nothing written. */
	world_ready();
	bus.shape.clock_hz = 14000000U;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), EIO);
	CHECK_EQ_INT(count_writes(first), 0);
	CHECK_EQ_INT(codec.pll_refs, 0);
	world_free();

	/* A clock that a divider of more than 3 would be needed for: EIO, though the divided clock fits a row. */
	world_ready();
	bus.shape.clock_hz = 153600000U;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), EIO);
	CHECK_EQ_INT(count_writes(first), 0);
	world_free();

	/* A clock below the lowest row's: EIO. */
	world_ready();
	bus.shape.clock_hz = 2000000U;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), EIO);
	CHECK_EQ_INT(count_writes(first), 0);
	world_free();

	/* Another SoundWire clock with a row: 6 MHz needs divider 1 and the 3 MHz row. */
	world_ready();
	bus.shape.clock_hz = 12000000U;
	set_word(0x7034, 0);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0x7034), 0x0000000BU);
	CHECK_EQ_U32(peripheral_word(0x14004), 0x40000000U);
	CHECK_EQ_U32(peripheral_word(0x14008) & 0xFF, 0x83);
	world_free();

	/* A clock that is not ready for use refuses the get. */
	world_ready();
	codec.state = CS42L43_LOST;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	world_free();
}

/* The headphone route and its start-up and shut-down waits. */
static void
test_route(void)
{
	static struct evlist want;
	unsigned first;
	uint64_t started;
	uint64_t elapsed;

	/* Headphone: the mixers, the volume at the lowest step, then the amplifier and its start report. */
	world_ready();
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800028U);
	ev(&want, 'W', 0xC650, 0x00800029U);
	ev(&want, 'W', 0xC280, 0);
	ev(&want, 'W', 0xC290, 0);
	ev(&want, 'W', 0x10108, 0);
	ev(&want, 'W', 0x1700C, 0x011B011BU);
	ev(&want, 'R', 0x1B018, 0);
	ev(&want, 'W', 0x1011C, 1);
	ev(&want, 'R', 0x1B318, 0);
	check_events("route headphone", first, &want);
	CHECK_EQ_INT(codec.hp_on, 1);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* The same route again rewrites the mixers and the volume but does not restart the amplifier. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800028U);
	ev(&want, 'W', 0xC650, 0x00800029U);
	ev(&want, 'W', 0xC280, 0);
	ev(&want, 'W', 0xC290, 0);
	ev(&want, 'W', 0x10108, 0);
	ev(&want, 'W', 0x1700C, 0x011B011BU);
	check_events("route again", first, &want);

	/* No output: the amplifier stops and reports it, then the mixers are silenced. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev(&want, 'R', 0x1B018, 0);
	ev(&want, 'W', 0x1011C, 0);
	ev(&want, 'R', 0x1B318, 0);
	ev(&want, 'W', 0xC640, 0x00800000U);
	ev(&want, 'W', 0xC650, 0x00800000U);
	ev(&want, 'W', 0x10114, 0);
	ev(&want, 'W', 0xC280, 0);
	ev(&want, 'W', 0xC290, 0);
	ev(&want, 'W', 0x10108, 0);
	check_events("route none", first, &want);
	CHECK_EQ_INT(codec.hp_on, 0);

	/* Bad values write nothing. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, (enum cs42l43_out)7, CS42L43_IN_NONE, NULL), EINVAL);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, (enum cs42l43_in)7, NULL), EINVAL);
	CHECK_EQ_INT(cs42l43_route_set(NULL, CS42L43_OUT_NONE, CS42L43_IN_NONE, NULL), EINVAL);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	world_free();

	/* An amplifier that never reports its start: ETIMEDOUT after 2000 ms, switched off again. */
	world_ready();
	scenario.hp_silent = 1;
	first = sdwmodel_command_count(&model);
	started = fake_clock_us();
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), ETIMEDOUT);
	elapsed = fake_clock_us() - started;
	CHECK(elapsed >= 2000000 && elapsed < 2100000);
	CHECK_EQ_INT(codec.hp_on, 0);
	CHECK_EQ_INT(peripheral_word(0x1011C), 0);
	CHECK_EQ_INT(codec.state, CS42L43_READY);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* An amplifier that takes 35 ms to report is looked at every 10 ms. */
	world_ready();
	scenario.hp_delay_us = 35000;
	started = fake_clock_us();
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), 0);
	elapsed = fake_clock_us() - started;
	CHECK(elapsed >= 35000 && elapsed < 50000);
	CHECK_EQ_INT(codec.hp_on, 1);
	started = fake_clock_us();
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, CS42L43_IN_NONE, NULL), 0);
	elapsed = fake_clock_us() - started;
	CHECK(elapsed >= 35000 && elapsed < 50000);
	CHECK_EQ_INT(codec.hp_on, 0);
	world_free();

	/* A stop request during the start: ECANCELED within 100 ms, switched off again. */
	world_ready();
	scenario.hp_silent = 1;
	started = fake_clock_us();
	cancel_at_us = started + 300000;
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, &cancel_port), ECANCELED);
	CHECK(fake_clock_us() >= cancel_at_us && fake_clock_us() - cancel_at_us <= 100000);
	CHECK_EQ_INT(codec.hp_on, 0);
	CHECK_EQ_INT(peripheral_word(0x1011C), 0);
	world_free();

	/* A codec that is not ready cannot be routed. */
	world_ready();
	codec.state = CS42L43_LOST;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	world_free();
}

/* The volume and the mute. */
static void
test_volume(void)
{
	struct audio_volume volume;
	unsigned first;

	world_ready();

	/* 50 % left and 100 % right: the left channel in the low half. */
	volume.left = 50;
	volume.right = 100;
	volume.muted = 0;
	volume.reserved = 0;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	/* The boot's last write was in the page above, so the two page registers are written before the four bytes. */
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 6);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x000001E2U);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* 25 % and 75 %: both halves. */
	volume.left = 25;
	volume.right = 75;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x01F401C4U);

	/* 0 % is the lowest step on both channels, 100 % is 0 dB. */
	volume.left = 0;
	volume.right = 0;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x011B011BU);
	volume.left = 100;
	volume.right = 100;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x00000000U);

	/* 101 % is refused and nothing is written. */
	first = sdwmodel_command_count(&model);
	volume.left = 101;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), EINVAL);
	volume.left = 100;
	volume.right = 101;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), EINVAL);
	volume.right = 100;
	volume.muted = 2;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), EINVAL);
	volume.muted = 0;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, NULL), EINVAL);
	CHECK_EQ_INT(cs42l43_volume_set(NULL, &volume), EINVAL);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x00000000U);

	/* Mute puts both channels at the lowest step, unmute brings the volume back. */
	volume.left = 50;
	volume.right = 100;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x011B011BU);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x000001E2U);

	/* A volume set while muted is remembered and not heard. */
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	volume.left = 25;
	volume.right = 75;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x011B011BU);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x01F401C4U);

	/* The mute the mixer's volume carries is a second mute: both must be off. */
	volume.muted = 1;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x011B011BU);
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x011B011BU);
	volume.muted = 0;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x01F401C4U);

	/* The route writes the remembered volume, or the lowest step while muted. */
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	set_word(0x1700C, 0);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x011B011BU);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x01F401C4U);

	/* A write that fails is reported and the remembered volume stays. */
	model.peripheral[0].nak_count = 1000;
	volume.left = 10;
	volume.right = 10;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), EIO);
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), EIO);
	CHECK_EQ_INT(codec.muted, 0);
	CHECK_EQ_U32(codec.volume_left, 0x1C4);
	CHECK_EQ_U32(codec.volume_right, 0x1F4);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* A codec that is not ready has no volume and no mute. */
	world_ready();
	codec.state = CS42L43_FAILED;
	first = sdwmodel_command_count(&model);
	volume.left = 50;
	volume.right = 50;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), EIO);
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	world_free();
}

/* Appends the set-up and start of the serial port toward the speaker amplifiers. */
static void
ev_asp_start(
	struct evlist *list)
{
	ev(list, 'W', 0xA000, 0x00);
	ev(list, 'W', 0xA018, 0x32);
	ev(list, 'W', 0x705C, 0x02);
	ev(list, 'W', 0xA00C, 0x03);
	ev(list, 'W', 0x7058, 0x00010008U);
	ev(list, 'W', 0xA004, 0x40);
	ev(list, 'W', 0xA010, 0x80);
	ev(list, 'W', 0xA068, 0x000F0000U);
	ev(list, 'W', 0xA06C, 0x000F0001U);
	ev(list, 'W', 0xA028, 0x000F0000U);
	ev(list, 'W', 0xA02C, 0x000F0001U);
	ev(list, 'W', 0xA000, 0x01);
	ev(list, 'W', 0xA000, 0x03);
	ev(list, 'W', 0xA024, 0x03);
	ev(list, 'W', 0xA020, 0x03);
}

/* Appends the stop of the serial port: the channels, the bit clock, the frame clock. */
static void
ev_asp_stop(
	struct evlist *list)
{
	ev(list, 'W', 0xA020, 0x00);
	ev(list, 'W', 0xA024, 0x00);
	ev(list, 'W', 0xA000, 0x01);
	ev(list, 'W', 0xA000, 0x00);
}

/* Appends the start of the tweeter amplifiers and the look at their report. */
static void
ev_spk_start(
	struct evlist *list)
{
	ev(list, 'W', 0xC620, 0x00800020U);
	ev(list, 'W', 0xC630, 0x00800021U);
	ev(list, 'W', 0x900C, 0x080);
	ev(list, 'W', 0x9008, 0x080);
	ev(list, 'W', 0x9008, 0x280);
	ev(list, 'W', 0x9008, 0x080);
	ev(list, 'W', 0x10124, 0x03);
	ev(list, 'R', 0x1B330, 0);
}

/* Appends the stop of the tweeter amplifiers and the look at their report. */
static void
ev_spk_stop(
	struct evlist *list)
{
	ev(list, 'W', 0x900C, 0x180);
	ev(list, 'W', 0x9008, 0x180);
	ev(list, 'W', 0x9008, 0x380);
	ev(list, 'W', 0x9008, 0x180);
	ev(list, 'W', 0x10124, 0x00);
	ev(list, 'R', 0x1B330, 0);
	ev(list, 'W', 0xC620, 0x00800000U);
	ev(list, 'W', 0xC630, 0x00800000U);
}

/* Appends the stop of the headphone amplifier and its report. */
static void
ev_hp_stop(
	struct evlist *list)
{
	ev(list, 'R', 0x1B018, 0);
	ev(list, 'W', 0x1011C, 0);
	ev(list, 'R', 0x1B318, 0);
}

/* The speaker route: the serial port, the transmit inputs, the level and the mute. */
static void
test_speaker(void)
{
	static struct evlist want;
	struct audio_volume volume;
	unsigned first;
	unsigned total;
	unsigned skip;
	unsigned port_failed;
	unsigned spk_failed;

	volume.left = 100;
	volume.right = 100;
	volume.muted = 0;
	volume.reserved = 0;

	/*
	 * From a fresh codec: the mixers and transmit inputs, the transmit
	 * inputs again at nothing because no level was set yet, then the serial
	 * port.  The headphone is not touched.
	 */
	world_ready();
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800000U);
	ev(&want, 'W', 0xC650, 0x00800000U);
	ev(&want, 'W', 0xC200, 0x28);
	ev(&want, 'W', 0xC210, 0x29);
	ev_capture_off(&want);
	ev(&want, 'W', 0xC200, 0);
	ev(&want, 'W', 0xC210, 0);
	ev_asp_start(&want);
	ev_spk_start(&want);
	check_events("route speaker", first, &want);
	total = sdwmodel_command_count(&model) - first;
	CHECK_EQ_INT(codec.asp_on, 1);
	CHECK_EQ_INT(codec.spk_on, 1);
	CHECK_EQ_U32(peripheral_word(0xC620), 0x00800020U);
	CHECK_EQ_U32(peripheral_word(0xC630), 0x00800021U);
	CHECK_EQ_U32(peripheral_word(0x10124), 3);
	CHECK_EQ_INT(codec.hp_on, 0);
	CHECK_EQ_INT(codec.out, CS42L43_OUT_SPEAKER);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* The same route again rewrites the inputs but does not set the port up again. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800000U);
	ev(&want, 'W', 0xC650, 0x00800000U);
	ev(&want, 'W', 0xC200, 0x28);
	ev(&want, 'W', 0xC210, 0x29);
	ev_capture_off(&want);
	ev(&want, 'W', 0xC200, 0);
	ev(&want, 'W', 0xC210, 0);
	check_events("route speaker again", first, &want);

	/*
	 * The level: 50 % on the left and 100 % on the right takes both channels;
	 * the headphone's register is not written; the level is remembered as a
	 * code.
	 */
	set_word(0x1700C, 0xDEADBEEFU);
	volume.left = 50;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	want.count = 0;
	ev(&want, 'W', 0xC200, 0x28);
	ev(&want, 'W', 0xC210, 0x29);
	check_events("speaker volume", first, &want);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0xDEADBEEFU);
	CHECK_EQ_U32(codec.speaker_left, 0x1E2);
	CHECK_EQ_U32(codec.speaker_right, 0x000);

	/* 0 % takes nothing into the channel, and only that channel. */
	volume.left = 0;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0);
	CHECK_EQ_U32(peripheral_word(0xC210), 0x29);
	volume.left = 100;
	volume.right = 0;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0x28);
	CHECK_EQ_U32(peripheral_word(0xC210), 0);
	volume.right = 100;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0x28);
	CHECK_EQ_U32(peripheral_word(0xC210), 0x29);

	/* Mute takes nothing into both channels, unmute brings them back; the headphone's register stays. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	want.count = 0;
	ev(&want, 'W', 0xC200, 0);
	ev(&want, 'W', 0xC210, 0);
	check_events("speaker mute", first, &want);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0x28);
	CHECK_EQ_U32(peripheral_word(0xC210), 0x29);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0xDEADBEEFU);

	/* A level set while muted is remembered and not heard; the volume's own mute is a second mute. */
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	volume.left = 25;
	volume.right = 100;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0);
	CHECK_EQ_U32(peripheral_word(0xC210), 0);
	CHECK_EQ_U32(codec.speaker_left, 0x1C4);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0x28);
	volume.muted = 1;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0);
	CHECK_EQ_U32(peripheral_word(0xC210), 0);
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0);
	volume.muted = 0;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0x28);
	CHECK_EQ_U32(peripheral_word(0xC210), 0x29);

	/* A muted codec that is routed to the speaker starts with the inputs at nothing. */
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	set_word(0xC200, 0x77);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0);
	CHECK_EQ_U32(peripheral_word(0xC210), 0);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);

	/* To the headphone: the tweeter amplifiers and the serial port stop first, then the mixers, the volume and the amplifier. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev_spk_stop(&want);
	ev_asp_stop(&want);
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800028U);
	ev(&want, 'W', 0xC650, 0x00800029U);
	ev_capture_off(&want);
	ev(&want, 'W', 0x1700C, 0x000001C4U);
	ev(&want, 'R', 0x1B018, 0);
	ev(&want, 'W', 0x1011C, 1);
	ev(&want, 'R', 0x1B318, 0);
	check_events("speaker to headphone", first, &want);
	CHECK_EQ_INT(codec.asp_on, 0);
	CHECK_EQ_INT(codec.spk_on, 0);
	CHECK_EQ_INT(codec.hp_on, 1);
	CHECK_EQ_INT(codec.out, CS42L43_OUT_HEADPHONE);
	CHECK_EQ_U32(peripheral_word(0x10124), 0);
	CHECK_EQ_U32(peripheral_word(0xC620), 0x00800000U);
	CHECK_EQ_U32(peripheral_word(0xC630), 0x00800000U);

	/* A volume now goes to the headphone's register, not to the speaker's inputs. */
	set_word(0xC200, 0x55);
	volume.left = 50;
	volume.right = 100;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_U32(peripheral_word(0x1700C), 0x000001E2U);
	CHECK_EQ_U32(peripheral_word(0xC200), 0x55);

	/* To both: the mixers take both, the inputs follow the level, the port starts, the amplifier keeps running. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_BOTH, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800028U);
	ev(&want, 'W', 0xC650, 0x00800029U);
	ev(&want, 'W', 0xC200, 0x28);
	ev(&want, 'W', 0xC210, 0x29);
	ev_capture_off(&want);
	ev(&want, 'W', 0xC200, 0x28);
	ev(&want, 'W', 0xC210, 0x29);
	ev_asp_start(&want);
	ev_spk_start(&want);
	ev(&want, 'W', 0x1700C, 0x000001E2U);
	check_events("headphone to both", first, &want);
	CHECK_EQ_INT(codec.asp_on, 1);
	CHECK_EQ_INT(codec.spk_on, 1);
	CHECK_EQ_INT(codec.hp_on, 1);

	/* A volume with both routed goes to both. */
	volume.left = 25;
	volume.right = 75;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	want.count = 0;
	ev(&want, 'W', 0x1700C, 0x01F401C4U);
	ev(&want, 'W', 0xC200, 0x28);
	ev(&want, 'W', 0xC210, 0x29);
	check_events("volume with both", first, &want);
	CHECK_EQ_U32(codec.speaker_left, 0x1C4);
	CHECK_EQ_U32(codec.speaker_right, 0x1F4);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	want.count = 0;
	ev(&want, 'W', 0x1700C, 0x011B011BU);
	ev(&want, 'W', 0xC200, 0);
	ev(&want, 'W', 0xC210, 0);
	check_events("mute with both", first, &want);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);

	/* From both to the speaker: the amplifier stops, the port keeps running. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev_hp_stop(&want);
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800000U);
	ev(&want, 'W', 0xC650, 0x00800000U);
	ev(&want, 'W', 0xC200, 0x28);
	ev(&want, 'W', 0xC210, 0x29);
	ev_capture_off(&want);
	ev(&want, 'W', 0xC200, 0x28);
	ev(&want, 'W', 0xC210, 0x29);
	check_events("both to speaker", first, &want);
	CHECK_EQ_INT(codec.asp_on, 1);
	CHECK_EQ_INT(codec.spk_on, 1);
	CHECK_EQ_INT(codec.hp_on, 0);

	/* No output: the tweeter amplifiers and the port stop, then the mixers are silenced. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev_spk_stop(&want);
	ev_asp_stop(&want);
	ev(&want, 'W', 0xC640, 0x00800000U);
	ev(&want, 'W', 0xC650, 0x00800000U);
	ev(&want, 'W', 0x10114, 0);
	ev_capture_off(&want);
	check_events("speaker to none", first, &want);
	CHECK_EQ_INT(codec.asp_on, 0);
	CHECK_EQ_INT(codec.spk_on, 0);
	CHECK_EQ_INT(codec.out, CS42L43_OUT_NONE);

	/* A route to the speaker after that sets the port up again. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_INT(count_writes(first), 5 + 3 + 2 + 15 + 7);
	CHECK_EQ_INT(codec.asp_on, 1);
	CHECK_EQ_INT(codec.spk_on, 1);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* The power-off stops the port before the clock. */
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	first = sdwmodel_command_count(&model);
	cs42l43_power_off(&codec);
	want.count = 0;
	ev_spk_stop(&want);
	ev_asp_stop(&want);
	ev(&want, 'W', 0x7004, 0);
	ev(&want, 'W', 0x7068, 1);
	ev(&want, 'R', 0x14000, 0);
	ev(&want, 'W', 0x14000, 0x2);
	ev(&want, 'R', 0x7034, 0);
	ev(&want, 'W', 0x7034, 0x5);
	check_events("power off with the port", first, &want);
	CHECK_EQ_INT(codec.asp_on, 0);
	CHECK_EQ_INT(codec.spk_on, 0);
	CHECK_EQ_INT(codec.out, CS42L43_OUT_NONE);
	world_free();

	/*
	 * A write or a read that fails while the port or the tweeter amplifiers
	 * start: the error is reported.  A failure while the port starts turns
	 * the port off; one after it leaves the port running and the
	 * amplifiers off.
	 */
	port_failed = 0;
	spk_failed = 0;
	for (skip = total - 36 - 31; skip < total; skip++) {
		world_ready();
		model.peripheral[0].fail_skip = skip;
		model.peripheral[0].nak_count = 1;
		CHECK(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL) != 0);
		CHECK_EQ_INT(codec.spk_on, 0);
		CHECK_EQ_U32(peripheral_word(0x10124), 0);
		if (codec.asp_on == 0) {
			port_failed++;
			CHECK_EQ_U32(peripheral_word(0xA024), 0);
			CHECK_EQ_U32(peripheral_word(0xA000), 0);
			CHECK_EQ_U32(peripheral_word(0xA020), 0);
		} else {
			spk_failed++;
		}
		CHECK_EQ_INT(fake_locks_held(), 0);
		world_free();
	}
	CHECK(port_failed >= 8);
	CHECK(spk_failed >= 20);

	/* A codec that is not ready cannot be routed to the speaker. */
	world_ready();
	codec.state = CS42L43_LOST;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	world_free();

	/* A reset of the chip forgets the port and the route. */
	world_ready();
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_INT(codec.asp_on, 1);
	codec.state = CS42L43_IDENTIFIED;
	set_word(0x300C, 0);
	set_word(0x11401C, 4);
	CHECK_EQ_INT(cs42l43_boot(&codec, NULL, NULL), 0);
	CHECK_EQ_INT(codec.asp_on, 0);
	CHECK_EQ_INT(codec.spk_on, 0);
	CHECK_EQ_INT(codec.out, CS42L43_OUT_NONE);
	world_free();

	/* An amplifier that never reports its start: the route times out, they are turned off again, the port runs. */
	world_ready();
	scenario.spk_silent = 1;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), ETIMEDOUT);
	CHECK_EQ_INT(codec.asp_on, 1);
	CHECK_EQ_INT(codec.spk_on, 0);
	CHECK_EQ_U32(peripheral_word(0x10124), 0);
	CHECK(fake_clock_us() >= 100000U);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* Another try after they report works, without setting the port up again. */
	scenario.spk_silent = 0;
	set_word(0xA024, 0x55);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0xA024), 0x55);
	CHECK_EQ_INT(codec.spk_on, 1);

	/* An amplifier that never reports its stop: the stop times out, they count as off, the mixers still listen to nothing. */
	scenario.spk_silent = 1;
	set_word(0x1B330, 0);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, CS42L43_IN_NONE, NULL), ETIMEDOUT);
	CHECK_EQ_INT(codec.spk_on, 0);
	CHECK_EQ_U32(peripheral_word(0x10124), 0);
	CHECK_EQ_U32(peripheral_word(0xC620), 0x00800000U);
	CHECK_EQ_U32(peripheral_word(0xC630), 0x00800000U);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();
}

/* The state the speaker route keeps: what survives a bind, a power-off and a change of route. */
static void
test_speaker_state(void)
{
	struct audio_volume volume;
	unsigned port_failed;
	unsigned spk_failed;
	unsigned skip;
	int error;

	volume.left = 100;
	volume.right = 100;
	volume.muted = 0;
	volume.reserved = 0;

	/* A bind sets the route, the port and the speaker levels whatever the structure held. */
	world_ready();
	memset(&codec, 0xFF, sizeof(codec));
	cs42l43_bind(&codec, &bus, 1);
	CHECK_EQ_INT(codec.out, CS42L43_OUT_NONE);
	CHECK_EQ_INT(codec.asp_on, 0);
	CHECK_EQ_INT(codec.spk_on, 0);
	CHECK_EQ_U32(codec.speaker_left, 0x11B);
	CHECK_EQ_U32(codec.speaker_right, 0x11B);
	world_free();

	/* A power-off of a codec that does not answer still forgets the port and the route. */
	world_ready();
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_INT(codec.asp_on, 1);
	codec.state = CS42L43_LOST;
	cs42l43_power_off(&codec);
	CHECK_EQ_INT(codec.asp_on, 0);
	CHECK_EQ_INT(codec.spk_on, 0);
	CHECK_EQ_INT(codec.out, CS42L43_OUT_NONE);
	world_free();

	/* From the speaker to both: the port keeps running and is not set up again. */
	world_ready();
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	set_word(0xA024, 0x55);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_BOTH, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0xA024), 0x55);
	CHECK_EQ_INT(codec.asp_on, 1);
	CHECK_EQ_INT(codec.hp_on, 1);
	CHECK_EQ_INT(codec.out, CS42L43_OUT_BOTH);
	world_free();

	/* The volume's own mute, set before the route, keeps the speaker silent. */
	world_ready();
	volume.muted = 1;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0);
	CHECK_EQ_U32(peripheral_word(0xC210), 0);
	world_free();

	/* A level of one channel only, set before the route, silences that channel and not the other. */
	world_ready();
	volume.muted = 0;
	volume.left = 0;
	volume.right = 100;
	CHECK_EQ_INT(cs42l43_volume_set(&codec, &volume), 0);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0);
	CHECK_EQ_U32(peripheral_word(0xC210), 0x29);

	/* A mute and an unmute give the channels back as they were. */
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0);
	CHECK_EQ_U32(peripheral_word(0xC210), 0x29);
	world_free();

	/* A mute with no speaker routed does not touch the transmit inputs. */
	world_ready();
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), 0);
	set_word(0xC200, 0x66);
	set_word(0xC210, 0x67);
	CHECK_EQ_INT(cs42l43_mute(&codec, 1), 0);
	CHECK_EQ_INT(cs42l43_mute(&codec, 0), 0);
	CHECK_EQ_U32(peripheral_word(0xC200), 0x66);
	CHECK_EQ_U32(peripheral_word(0xC210), 0x67);
	world_free();

	/*
	 * A command that fails while the tweeter amplifiers or the port stop:
	 * the error is reported, both count as off, and the next route to
	 * nothing goes through.  Failures before the port's stop leave the port
	 * running until then.
	 */
	port_failed = 0;
	spk_failed = 0;
	for (skip = 0; skip < 70; skip++) {
		world_ready();
		CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_NONE, NULL), 0);
		model.peripheral[0].fail_skip = skip;
		model.peripheral[0].nak_count = 1;
		error = cs42l43_route_set(&codec, CS42L43_OUT_NONE, CS42L43_IN_NONE, NULL);
		model.peripheral[0].nak_count = 0;
		if (error != 0) {
			CHECK_EQ_INT(codec.spk_on, 0);
			if (codec.asp_on == 0)
				port_failed++;
			else
				spk_failed++;
			CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, CS42L43_IN_NONE, NULL), 0);
		}
		CHECK_EQ_INT(codec.asp_on, 0);
		CHECK_EQ_INT(codec.spk_on, 0);
		CHECK_EQ_INT(fake_locks_held(), 0);
		world_free();
	}
	CHECK(spk_failed >= 20);
	CHECK(port_failed >= 3);
}

/* The reset indicator and the power-off. */
static void
test_relid_and_power_off(void)
{
	uint32_t relid;
	unsigned first;
	static struct evlist want;

	world_ready();
	set_word(0x300C, 0x0F);
	first = sdwmodel_command_count(&model);
	relid = 99;
	CHECK_EQ_INT(cs42l43_relid(&codec, &relid), 0);
	CHECK_EQ_U32(relid, 0x0F);
	want.count = 0;
	ev(&want, 'R', 0x300C, 0);
	check_events("relid", first, &want);
	set_word(0x300C, 0);
	CHECK_EQ_INT(cs42l43_relid(&codec, &relid), 0);
	CHECK_EQ_U32(relid, 0);
	CHECK_EQ_INT(cs42l43_relid(&codec, NULL), EINVAL);
	CHECK_EQ_INT(cs42l43_relid(NULL, &relid), EINVAL);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* The power-off stops the amplifier and the clock and forgets the references. */
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	codec.jack_pll = 1;
	first = sdwmodel_command_count(&model);
	cs42l43_power_off(&codec);
	want.count = 0;
	ev(&want, 'W', 0x1011C, 0);
	ev(&want, 'W', 0x7004, 0);
	ev(&want, 'W', 0x7068, 1);
	ev(&want, 'R', 0x14000, 0);
	ev(&want, 'W', 0x14000, 0x2);
	ev(&want, 'R', 0x7034, 0);
	ev(&want, 'W', 0x7034, 0x5);
	check_events("power off", first, &want);
	CHECK_EQ_INT(codec.pll_refs, 0);
	CHECK_EQ_INT(codec.jack_pll, 0);
	CHECK_EQ_INT(codec.hp_on, 0);
	CHECK_EQ_INT(codec.state, CS42L43_NONE);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* A second power-off touches nothing. */
	first = sdwmodel_command_count(&model);
	cs42l43_power_off(&codec);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	cs42l43_power_off(NULL);
	world_free();
}

/*
 * The tables of the capture routes and of the jack detection set-up, worked
 * out by hand: the second PDM input's decimators are 3 and 4 (mixer sources
 * 0x12 and 0x13), the analog converter's is decimator 1 (0x10) on both
 * channels; the decimator volume of the pair is written muted (0xA002A002)
 * around the input's enable and put back to its reset value (0x20122012).
 */
static void
test_capture_tables(void)
{
	static const uint32_t dmic_want[6][2] = {
		{ 0x704C, 0x00 }, { 0x8054, 0xA002A002U }, { 0x10108, 0x30 },
		{ 0x8054, 0x20122012U }, { 0xC280, 0x12 }, { 0xC290, 0x13 }
	};
	static const uint32_t headset_want[6][2] = {
		{ 0x8000, 0x00 }, { 0x8050, 0xA002A002U }, { 0x10108, 0x01 },
		{ 0x8050, 0x20122012U }, { 0xC280, 0x10 }, { 0xC290, 0x10 }
	};
	struct sdw_seq_step steps[16];
	unsigned count;
	unsigned index;

	/* No output, the built-in microphone: the mixer core stays on for the capture port's inputs. */
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_NONE, CS42L43_IN_INTERNAL_MIC, steps, 16, &count), 0);
	CHECK_EQ_INT(count, 9);
	CHECK_EQ_U32(steps[0].address, 0x10114);
	CHECK_EQ_U32(steps[0].value, 1);
	CHECK_EQ_U32(steps[1].address, 0xC640);
	CHECK_EQ_U32(steps[1].value, 0x00800000U);
	CHECK_EQ_U32(steps[2].address, 0xC650);
	CHECK_EQ_U32(steps[2].value, 0x00800000U);
	for (index = 0; index < 6; index++) {
		CHECK_EQ_U32(steps[3 + index].address, dmic_want[index][0]);
		CHECK_EQ_U32(steps[3 + index].value, dmic_want[index][1]);
	}
	for (index = 0; index < 9; index++)
		CHECK_EQ_INT(steps[index].delay_us, 0);

	/* The headphone and the headset microphone: the output's writes first. */
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_HEADPHONE, CS42L43_IN_HEADSET_MIC, steps, 16, &count), 0);
	CHECK_EQ_INT(count, 9);
	CHECK_EQ_U32(steps[0].address, 0x10114);
	CHECK_EQ_U32(steps[1].value, 0x00800028U);
	CHECK_EQ_U32(steps[2].value, 0x00800029U);
	for (index = 0; index < 6; index++) {
		CHECK_EQ_U32(steps[3 + index].address, headset_want[index][0]);
		CHECK_EQ_U32(steps[3 + index].value, headset_want[index][1]);
	}

	/* The speaker and the built-in microphone, both outputs and the headset microphone. */
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_SPEAKER, CS42L43_IN_INTERNAL_MIC, steps, 16, &count), 0);
	CHECK_EQ_INT(count, 11);
	CHECK_EQ_U32(steps[3].address, 0xC200);
	CHECK_EQ_U32(steps[4].address, 0xC210);
	CHECK_EQ_U32(steps[5].address, 0x704C);
	CHECK_EQ_U32(steps[10].address, 0xC290);
	CHECK_EQ_U32(steps[10].value, 0x13);
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_BOTH, CS42L43_IN_HEADSET_MIC, steps, 16, &count), 0);
	CHECK_EQ_INT(count, 11);
	CHECK_EQ_U32(steps[3].address, 0xC200);
	CHECK_EQ_U32(steps[5].address, 0x8000);
	CHECK_EQ_U32(steps[10].address, 0xC290);
	CHECK_EQ_U32(steps[10].value, 0x10);

	/* The array that is too small. */
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_NONE, CS42L43_IN_INTERNAL_MIC, steps, 8, &count), ENOMEM);
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_SPEAKER, CS42L43_IN_HEADSET_MIC, steps, 10, &count), ENOMEM);
	CHECK_EQ_INT(count, 99);
	CHECK_EQ_INT(cs42l43_seq_route(CS42L43_OUT_NONE, CS42L43_IN_INTERNAL_MIC, steps, 9, &count), 0);

	/* The jack detection's plain writes: the tip debounce, then the unmasked headset events. */
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_jack_init(steps, 16, &count), 0);
	CHECK_EQ_INT(count, 2);
	CHECK_EQ_U32(steps[0].address, 0x10020);
	CHECK_EQ_U32(steps[0].value, 0x9B);
	CHECK_EQ_U32(steps[1].address, 0x1B0B8);
	CHECK_EQ_U32(steps[1].value, 0xDF3);
	CHECK_EQ_INT(steps[0].delay_us, 0);
	CHECK_EQ_INT(steps[1].delay_us, 0);
	count = 99;
	CHECK_EQ_INT(cs42l43_seq_jack_init(steps, 1, &count), ENOMEM);
	CHECK_EQ_INT(count, 99);
	CHECK_EQ_INT(cs42l43_seq_jack_init(steps, 2, &count), 0);
	CHECK_EQ_INT(cs42l43_seq_jack_init(NULL, 16, &count), EINVAL);
	CHECK_EQ_INT(cs42l43_seq_jack_init(steps, 16, NULL), EINVAL);
}

/* The capture routes on the codec: the writes in order, and the input switched off again. */
static void
test_capture_route(void)
{
	static struct evlist want;
	unsigned first;

	/* The built-in microphone with no output. */
	world_ready();
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, CS42L43_IN_INTERNAL_MIC, NULL), 0);
	want.count = 0;
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800000U);
	ev(&want, 'W', 0xC650, 0x00800000U);
	ev(&want, 'W', 0x704C, 0);
	ev(&want, 'W', 0x8054, 0xA002A002U);
	ev(&want, 'W', 0x10108, 0x30);
	ev(&want, 'W', 0x8054, 0x20122012U);
	ev(&want, 'W', 0xC280, 0x12);
	ev(&want, 'W', 0xC290, 0x13);
	check_events("route internal mic", first, &want);
	CHECK_EQ_INT(fake_log_count("cs42l43: internal mic on pdm 2\n"), 1);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* The headphone and the headset microphone: the amplifier starts after the table. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_HEADSET_MIC, NULL), 0);
	want.count = 0;
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800028U);
	ev(&want, 'W', 0xC650, 0x00800029U);
	ev(&want, 'W', 0x8000, 0);
	ev(&want, 'W', 0x8050, 0xA002A002U);
	ev(&want, 'W', 0x10108, 0x01);
	ev(&want, 'W', 0x8050, 0x20122012U);
	ev(&want, 'W', 0xC280, 0x10);
	ev(&want, 'W', 0xC290, 0x10);
	ev(&want, 'W', 0x1700C, 0x011B011BU);
	ev(&want, 'R', 0x1B018, 0);
	ev(&want, 'W', 0x1011C, 1);
	ev(&want, 'R', 0x1B318, 0);
	check_events("route headset mic", first, &want);
	CHECK_EQ_INT(codec.hp_on, 1);
	CHECK_EQ_INT(fake_log_count("cs42l43: internal mic on pdm 2\n"), 1);

	/* With no input the capture port takes nothing and the inputs are off, the output kept. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_HEADPHONE, CS42L43_IN_NONE, NULL), 0);
	want.count = 0;
	ev(&want, 'W', 0x10114, 1);
	ev(&want, 'W', 0xC640, 0x00800028U);
	ev(&want, 'W', 0xC650, 0x00800029U);
	ev_capture_off(&want);
	ev(&want, 'W', 0x1700C, 0x011B011BU);
	check_events("route no input", first, &want);
	CHECK_EQ_U32(peripheral_word(0x10108), 0);
	CHECK_EQ_U32(peripheral_word(0xC280), 0);
	CHECK_EQ_U32(peripheral_word(0xC290), 0);

	/* The speaker and the built-in microphone: the serial port is set up after the table. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_SPEAKER, CS42L43_IN_INTERNAL_MIC, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0x10108), 0x30);
	CHECK_EQ_U32(peripheral_word(0xC280), 0x12);
	CHECK_EQ_U32(peripheral_word(0xC200), 0);
	CHECK_EQ_INT(codec.asp_on, 1);
	CHECK_EQ_INT(codec.hp_on, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: internal mic on pdm 2\n"), 2);

	/* No output keeps the input and the mixer core. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, CS42L43_IN_HEADSET_MIC, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0x10114), 1);
	CHECK_EQ_U32(peripheral_word(0x10108), 0x01);
	CHECK_EQ_U32(peripheral_word(0xC290), 0x10);
	CHECK_EQ_INT(codec.asp_on, 0);

	/* No output and no input silences everything and turns the mixer core off. */
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, CS42L43_IN_NONE, NULL), 0);
	CHECK_EQ_U32(peripheral_word(0x10114), 0);
	CHECK_EQ_U32(peripheral_word(0x10108), 0);
	CHECK_EQ_U32(peripheral_word(0xC280), 0);
	CHECK_EQ_U32(peripheral_word(0xC290), 0);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* A bad input writes nothing. */
	world_ready();
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_route_set(&codec, CS42L43_OUT_NONE, (enum cs42l43_in)3, NULL), EINVAL);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	world_free();
}

/* The service of the codec's interrupt: the 16 status registers, the general status byte and the events. */
static void
test_alert(void)
{
	static struct evlist want;
	struct cs42l43_events events;
	unsigned first;
	unsigned index;

	/* A plug, the end of a detect and another bit: the three headset events are decoded. */
	world_ready();
	set_word(0x1B018, 0x00000204U);
	set_word(0x1B010, 0x00000001U);
	first = sdwmodel_command_count(&model);
	memset(&events, 0xFF, sizeof(events));
	CHECK_EQ_INT(cs42l43_alert_service(&codec, &events), 0);
	want.count = 0;
	for (index = 0; index < 16; index++)
		ev(&want, 'R', 0x1B000U + 4U * index, 0);
	ev(&want, 'r', 0xC0, 0);
	ev(&want, 'w', 0xC0, 1);
	check_events("alert service", first, &want);
	CHECK_EQ_INT(events.tip_plug, 1);
	CHECK_EQ_INT(events.tip_unplug, 0);
	CHECK_EQ_INT(events.detect_done, 1);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* An unplug alone. */
	set_word(0x1B018, 0x00000008U);
	CHECK_EQ_INT(cs42l43_alert_service(&codec, &events), 0);
	CHECK_EQ_INT(events.tip_plug, 0);
	CHECK_EQ_INT(events.tip_unplug, 1);
	CHECK_EQ_INT(events.detect_done, 0);

	/* The bits of the other registers, and the other bits of the headset register, are no event. */
	set_word(0x1B018, 0x00000FF3U & ~0x00000200U);
	set_word(0x1B01C, 0x0000000CU);
	set_word(0x1B03C, 0x0000000CU);
	CHECK_EQ_INT(cs42l43_alert_service(&codec, &events), 0);
	CHECK_EQ_INT(events.tip_plug, 0);
	CHECK_EQ_INT(events.tip_unplug, 0);
	CHECK_EQ_INT(events.detect_done, 0);

	/* A codec that is not ready, and bad arguments. */
	codec.state = CS42L43_LOST;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_alert_service(&codec, &events), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	codec.state = CS42L43_READY;
	CHECK_EQ_INT(cs42l43_alert_service(&codec, NULL), EINVAL);
	CHECK_EQ_INT(cs42l43_alert_service(NULL, &events), EINVAL);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();
}

/* The tip contact's status the jack detection reads: both bits of the pair at bits 3:2 set means plugged. */
#define TIP_IN		0x0000000CU

/* The jack detection: no plug, the types, the clock, the failures. */
static void
test_jack(void)
{
	static struct evlist want;
	enum cs42l43_jack jack;
	unsigned first;
	uint64_t started;
	uint64_t elapsed;

	/* Nothing plugged in: the pins are put back to rest, whatever a plug left on them. */
	world_ready();
	set_word(0x10028, 0x00000000U);
	set_word(0x11074, 0x00000006U);
	set_word(0x10040, 0x1D0124F3U);
	set_word(0x11090, 0xC28000C0U);
	set_word(0x8000, 0x0000008FU);
	set_word(0x8004, 0x00000080U);
	set_word(0x100A4, 0x00000003U);
	set_word(0x100C4, 0x00000000U);
	codec.hs_bias = 1;
	first = sdwmodel_command_count(&model);
	jack = CS42L43_PLUG_UNKNOWN;
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), 0);
	CHECK_EQ_INT(jack, CS42L43_PLUG_NONE);
	want.count = 0;
	ev(&want, 'R', 0x10028, 0);
	ev(&want, 'R', 0x11074, 0);
	ev(&want, 'W', 0x11074, 0x00000002U);
	ev(&want, 'R', 0x10040, 0);
	ev(&want, 'W', 0x10040, 0x0D0124F3U);
	ev(&want, 'R', 0x11090, 0);
	ev(&want, 'W', 0x11090, 0xC2800000U);
	ev(&want, 'R', 0x8000, 0);
	ev(&want, 'W', 0x8000, 0x0000000FU);
	ev(&want, 'R', 0x8004, 0);
	ev(&want, 'W', 0x8004, 0x00000000U);
	ev(&want, 'R', 0x100A4, 0);
	ev(&want, 'W', 0x100A4, 0x00000000U);
	ev(&want, 'R', 0x100C4, 0);
	ev(&want, 'W', 0x100C4, 0x00000001U);
	ev(&want, 'R', 0x10040, 0);
	ev(&want, 'W', 0x10040, 0x0D0104F3U);
	check_events("jack none", first, &want);
	CHECK_EQ_INT(codec.hs_bias, 0);
	CHECK_EQ_INT(codec.pll_refs, 0);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/*
	 * A headset (the CTIA wiring) with the clock already held by a stream:
	 * the stale detect report is cleared, the clamp forced, the bias started
	 * for the detect and ramped for 170 ms, the detect mode 3 entered, the
	 * end awaited, the mode, the bias and the clamp put back, the type read,
	 * the plug checked again and the bias started for the microphone, which
	 * stays on with the automatic sense and clamp.
	 */
	world_ready();
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	set_word(0x10028, TIP_IN);
	set_word(0x10048, 0x00000000U);
	first = sdwmodel_command_count(&model);
	started = fake_clock_us();
	jack = CS42L43_PLUG_UNKNOWN;
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), 0);
	elapsed = fake_clock_us() - started;
	CHECK_EQ_INT(jack, CS42L43_PLUG_HEADSET);
	want.count = 0;
	ev(&want, 'R', 0x10028, 0);
	ev(&want, 'R', 0x1B018, 0);
	ev(&want, 'R', 0x100C4, 0);
	ev(&want, 'W', 0x100C4, 0x00000003U);
	ev(&want, 'R', 0x10040, 0);
	ev(&want, 'W', 0x10040, 0x1D0104F3U);
	ev(&want, 'R', 0x11074, 0);
	ev(&want, 'W', 0x11074, 0x00000006U);
	ev(&want, 'R', 0x10040, 0);
	ev(&want, 'W', 0x10040, 0x1D0184F3U);
	ev(&want, 'R', 0x1B318, 0);
	ev(&want, 'R', 0x10040, 0);
	ev(&want, 'W', 0x10040, 0x1D0104F3U);
	ev(&want, 'R', 0x11074, 0);
	ev(&want, 'W', 0x11074, 0x00000002U);
	ev(&want, 'R', 0x10040, 0);
	ev(&want, 'W', 0x10040, 0x0D0104F3U);
	ev(&want, 'R', 0x11090, 0);
	ev(&want, 'W', 0x11090, 0xC2800000U);
	ev(&want, 'R', 0x100C4, 0);
	ev(&want, 'W', 0x100C4, 0x00000001U);
	ev(&want, 'R', 0x10048, 0);
	ev(&want, 'R', 0x10028, 0);
	ev(&want, 'R', 0x10040, 0);
	ev(&want, 'W', 0x10040, 0x1D0104F3U);
	ev(&want, 'R', 0x11090, 0);
	ev(&want, 'W', 0x11090, 0xC28000C0U);
	ev(&want, 'R', 0x11074, 0);
	ev(&want, 'W', 0x11074, 0x00000006U);
	check_events("jack headset", first, &want);
	CHECK(elapsed >= 340000 && elapsed < 400000);
	CHECK_EQ_INT(codec.hs_bias, 1);
	CHECK_EQ_INT(codec.pll_refs, 1);
	CHECK_EQ_INT(codec.jack_pll, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: jack headset type 0\n"), 1);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* The power-off stops the headset's bias before the clock. */
	cs42l43_pll_put(&codec);
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	first = sdwmodel_command_count(&model);
	cs42l43_power_off(&codec);
	CHECK_EQ_INT(codec.hs_bias, 0);
	CHECK_EQ_U32(peripheral_word(0x11074) & 6, 2);
	CHECK_EQ_U32(peripheral_word(0x10040) & 0x10000000U, 0);
	CHECK_EQ_U32(peripheral_word(0x11090) & 0xC0, 0);
	world_free();

	/* The other types: 1 (OMTP) and 4 are headsets, 2 is a headphone with the bias off, 3 and the rest are none. */
	world_ready();
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	set_word(0x10028, TIP_IN);
	set_word(0x10048, 0x00000001U);
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), 0);
	CHECK_EQ_INT(jack, CS42L43_PLUG_HEADSET);
	set_word(0x10048, 0x00000004U);
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), 0);
	CHECK_EQ_INT(jack, CS42L43_PLUG_HEADSET);
	CHECK_EQ_INT(fake_log_count("cs42l43: jack headset type 4\n"), 1);
	set_word(0x10048, 0x0000000AU);
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), 0);
	CHECK_EQ_INT(jack, CS42L43_PLUG_HEADPHONE);
	CHECK_EQ_INT(codec.hs_bias, 0);
	CHECK_EQ_U32(peripheral_word(0x11074) & 6, 2);
	CHECK_EQ_U32(peripheral_word(0x10040) & 0x10000000U, 0);
	CHECK_EQ_INT(fake_log_count("cs42l43: jack headphone type 2\n"), 1);
	set_word(0x10048, 0x00000003U);
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), 0);
	CHECK_EQ_INT(jack, CS42L43_PLUG_NONE);
	CHECK_EQ_INT(fake_log_count("cs42l43: jack none type 3\n"), 1);
	set_word(0x10048, 0x00000005U);
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), 0);
	CHECK_EQ_INT(jack, CS42L43_PLUG_NONE);
	CHECK_EQ_INT(fake_log_count("cs42l43: jack none type 5\n"), 1);
	CHECK_EQ_INT(codec.pll_refs, 1);
	world_free();

	/* With no stream the detect starts the clock and stops it again. */
	world_ready();
	set_word(0x10028, TIP_IN);
	set_word(0x10048, 0x00000002U);
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), 0);
	CHECK_EQ_INT(jack, CS42L43_PLUG_HEADPHONE);
	CHECK_EQ_INT(codec.pll_refs, 0);
	CHECK_EQ_INT(codec.jack_pll, 0);
	CHECK_EQ_U32(peripheral_word(0x14000) & 1, 0);
	CHECK_EQ_U32(peripheral_word(0x7004), 0);
	world_free();

	/* A clock that does not start: the detect is not run and the count stays 0. */
	world_ready();
	scenario.pll_silent = 1;
	set_word(0x10028, TIP_IN);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), ETIMEDOUT);
	CHECK_EQ_INT(codec.pll_refs, 0);
	CHECK_EQ_INT(codec.jack_pll, 0);
	CHECK_EQ_U32(peripheral_word(0x10040) & 0x18000, 0x10000);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* A detect that never ends: ETIMEDOUT after 300 ms, with the mode, the bias and the clamp put back. */
	world_ready();
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	scenario.hsdet_silent = 1;
	set_word(0x10028, TIP_IN);
	started = fake_clock_us();
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), ETIMEDOUT);
	elapsed = fake_clock_us() - started;
	CHECK(elapsed >= 170000 + 300000 && elapsed < 520000);
	CHECK_EQ_U32(peripheral_word(0x10040) & 0x18000, 0x10000);
	CHECK_EQ_U32(peripheral_word(0x10040) & 0x10000000U, 0);
	CHECK_EQ_U32(peripheral_word(0x11074) & 6, 2);
	CHECK_EQ_U32(peripheral_word(0x100C4) & 2, 0);
	CHECK_EQ_INT(codec.hs_bias, 0);
	CHECK_EQ_INT(codec.pll_refs, 1);
	CHECK_EQ_INT(codec.jack_pll, 0);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();

	/* A plug pulled during the detect is no plug: the pins are put back to rest. */
	world_ready();
	CHECK_EQ_INT(cs42l43_pll_get(&codec, NULL), 0);
	scenario.unplug_on_detect = 1;
	set_word(0x10028, TIP_IN);
	set_word(0x10048, 0x00000000U);
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), 0);
	CHECK_EQ_INT(jack, CS42L43_PLUG_NONE);
	CHECK_EQ_INT(codec.hs_bias, 0);
	CHECK_EQ_U32(peripheral_word(0x100C4) & 1, 1);
	CHECK_EQ_U32(peripheral_word(0x10040) & 0x18000, 0x10000);
	world_free();

	/* A codec that is not ready, and bad arguments. */
	world_ready();
	codec.state = CS42L43_LOST;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(cs42l43_jack_state(&codec, &jack), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model) - first, 0);
	codec.state = CS42L43_READY;
	CHECK_EQ_INT(cs42l43_jack_state(&codec, NULL), EINVAL);
	CHECK_EQ_INT(cs42l43_jack_state(NULL, &jack), EINVAL);
	CHECK_EQ_INT(fake_locks_held(), 0);
	world_free();
}

int
main(void)
{
	fake_kern_reset();
	test_tables();
	test_boot_done();
	test_boot_reset();
	test_boot_patch();
	test_boot_cancel();
	test_pll();
	test_route();
	test_volume();
	test_speaker();
	test_speaker_state();
	test_relid_and_power_off();
	test_capture_tables();
	test_capture_route();
	test_alert();
	test_jack();
	return fake_kern_finish() != 0;
}

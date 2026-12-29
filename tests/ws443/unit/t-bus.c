/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the SoundWire bus layer, run against the manager and
 * peripheral model.
 *
 * Every expected value is worked out by hand.  A command word is the
 * operation in bits 30:28 (2 reads, 3 writes), the device number in bits
 * 27:24, the address on the wire in bits 23:8 and the data in bits 7:0.  The
 * identity bytes of the codec are 0x30 0x01 0xFA 0x42 0x43 0x01: version 3,
 * unique number 0, manufacturer 0x01FA, part 0x4243, class 1.  The peripheral
 * registers the bus writes are the clock base at 0x4D, the clock scales of
 * the two banks at 0x62 and 0x72, the interrupt status at 0x40, the
 * interrupt mask at 0x41, the device number at 0x46 and the page registers
 * at 0x48 and 0x49.  A logical address from 0x8000 on is split into the
 * page registers (bits 30:23 and 22:15) and a wire address of 0x8000 plus
 * the low 15 bits: 0x1741C is page 0:2 and wire 0xF41C.  The clock scale of
 * the codec is 2: the source clock of 19.2 MHz over a bus clock of 9.6 MHz
 * (half the 19.2 Mbit/s frame rate), written as the exponent plus one.
 *
 * The functions of the lock-held interface are declared again here because
 * the skeleton check lets only the data port layer include their header.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "ace-internal.h"
#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

void sdw_bus_lock(struct sdw_bus *bus);
void sdw_bus_unlock(struct sdw_bus *bus);
int sdw_bus_read8_locked(struct sdw_bus *bus, unsigned dev_num, uint32_t address, uint8_t *value);
int sdw_bus_write8_locked(struct sdw_bus *bus, unsigned dev_num, uint32_t address, uint8_t value);
int sdw_bus_broadcast_locked(struct sdw_bus *bus, uint32_t address, uint8_t value, int ssp);
enum sdw_dev_state sdw_bus_dev_state_locked(struct sdw_bus *bus, unsigned dev_num);
unsigned sdw_bus_epoch_locked(struct sdw_bus *bus);
struct sdw_cdns *sdw_bus_cdns_locked(struct sdw_bus *bus);

/* The manager's window in the offsets of the io table. */
#define WINDOW		0x30100U

#define BASE		SDWMODEL_SPACE_BASE

/* The identity the firmware describes for the codec. */
static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

/* The world one test runs in. */
static struct sdwmodel model;
static struct sdw_cdns cdns;
static struct sdw_bus bus;
static struct sdw_bus_shape shape;
static struct sdw_adr expected;
static struct drv_ace_io wrap;

/* The virtual time at which the current world began. */
static uint64_t clock_base;

/* What the trouble hook was told. */
static unsigned hook_calls;
static unsigned hook_dev;
static int hook_lock_held;

/* What the wrapped waits saw: the marker delay of a sequence and the long sleeps. */
static unsigned marker_spins;
static unsigned marker_spins_with_lock;
static unsigned long_sleeps;
static unsigned long_sleeps_with_lock;

/* The time at which the stop request of a test starts to show. */
static uint64_t cancel_from_us;

/* The delay of a sequence step that the wrapped spin recognises. */
#define MARKER_DELAY_US		37U

/* A sleep at least this long is one of the bus layer's own poll steps. */
#define LONG_SLEEP_US		5000U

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
	return real->read32(real->context, offset);
}

static void
wrap_write32(void *context, uint32_t offset, uint32_t value)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	real->write32(real->context, offset, value);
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
	if (microseconds == MARKER_DELAY_US) {
		marker_spins++;
		if (fake_lock_held_by_me(&bus.lock))
			marker_spins_with_lock++;
	}
	real->spin_us(real->context, microseconds);
}

static void
wrap_sleep_us(void *context, unsigned microseconds)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	if (microseconds >= LONG_SLEEP_US) {
		long_sleeps++;
		if (fake_lock_held_by_me(&bus.lock))
			long_sleeps_with_lock++;
	}
	real->sleep_us(real->context, microseconds);
}

static uint64_t
wrap_now_us(void *context)
{
	const struct drv_ace_io *real = sdwmodel_io(&model);

	(void)context;
	return real->now_us(real->context);
}

static void
hook_trouble(void *context, unsigned dev_num)
{
	(void)context;
	hook_calls++;
	hook_dev = dev_num;
	hook_lock_held = fake_lock_held_by_me(&bus.lock);
}

static int
cancel_requested(void *context)
{
	(void)context;
	return fake_clock_us() >= cancel_from_us;
}

static uint64_t
elapsed_us(void)
{
	return fake_clock_us() - clock_base;
}

static void
world_init(void)
{
	struct sdw_bus_hooks hooks;

	clock_base = fake_clock_us();
	fake_log_clear();
	hook_calls = 0;
	hook_dev = 0;
	hook_lock_held = 0;
	marker_spins = 0;
	marker_spins_with_lock = 0;
	long_sleeps = 0;
	long_sleeps_with_lock = 0;
	cancel_from_us = ~(uint64_t)0;

	memset(&cdns, 0, sizeof(cdns));
	memset(&bus, 0, sizeof(bus));
	sdwmodel_init(&model);
	sdwmodel_cadence_init(&model, WINDOW);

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

	hooks.trouble = hook_trouble;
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
}

static void
world_free(void)
{
	sdwmodel_free(&model);
}

static void
bus_up(void)
{
	CHECK_EQ_INT(sdw_bus_start(&bus, &shape), 0);
}

/*
 * Brings the bus up with the codec numbered and initialised, its interrupt
 * mask register at the value the test gives.
 */
static void
enumerated(uint8_t intmask)
{
	unsigned dev_num;

	world_init();
	bus_up();
	sdwmodel_peripheral_set_byte(&model, 0, 0x41, intmask);
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	CHECK_EQ_INT(dev_num, 1);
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

static void
test_init_arguments(void)
{
	struct sdw_bus_hooks hooks;

	world_init();
	hooks.trouble = hook_trouble;
	hooks.context = NULL;
	CHECK_EQ_INT(sdw_bus_init(NULL, &cdns, &wrap, WINDOW, &hooks), EINVAL);
	CHECK_EQ_INT(sdw_bus_init(&bus, NULL, &wrap, WINDOW, &hooks), EINVAL);
	CHECK_EQ_INT(sdw_bus_init(&bus, &cdns, NULL, WINDOW, &hooks), EINVAL);
	CHECK_EQ_INT(sdw_bus_init(&bus, &cdns, &wrap, WINDOW, NULL), EINVAL);

	/* The manager is bound to the bus lock and the window. */
	CHECK(bus.cdns == &cdns);
	CHECK(cdns.bus_lock == &bus.lock);
	CHECK_EQ_U32(cdns.base, WINDOW);
	CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 0);
	CHECK_EQ_INT(sdw_bus_generation(NULL, 1), 0);
	world_free();
}

static void
test_start_stop(void)
{
	uint8_t value;
	struct sdw_bus_changes changes;
	struct sdw_bus_shape bad;
	uint32_t word;
	unsigned dev_num;

	world_init();

	/* Nothing talks to a manager that was not started. */
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_write8(&bus, 1, 0x4A, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x100, &word), EINVAL);
	CHECK_EQ_INT(sdw_bus_write32(&bus, 1, 0x100, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), EINVAL);
	CHECK_EQ_INT(sdw_bus_wait_status(&bus, 1, SDW_DEV_ABSENT, 10, NULL), EINVAL);
	CHECK_EQ_INT(sdw_bus_pdi_config(&bus, 2, 2, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 10, NULL, &dev_num), EINVAL);
	CHECK_EQ_INT(sdwmodel_command_count(&model), 0);
	CHECK_EQ_INT(sdwmodel_trace_count(&model), 0);

	/* A frame the manager refuses leaves the bus stopped. */
	bad = shape;
	bad.rows = 49;
	CHECK_EQ_INT(sdw_bus_start(&bus, &bad), EINVAL);
	CHECK_EQ_INT(bus.started, 0);
	CHECK_EQ_INT(sdw_bus_start(NULL, &shape), EINVAL);
	CHECK_EQ_INT(sdw_bus_start(&bus, NULL), EINVAL);
	world_free();

	/* A good start leaves the manager running and counts one epoch. */
	world_init();
	bus_up();
	CHECK_EQ_INT(bus.started, 1);
	CHECK_EQ_INT(bus.epoch, 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 0 up"), 1);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, NULL), EINVAL);

	/* A start again counts another epoch and forgets what was known. */
	bus.dev[1].state = SDW_DEV_INITIALIZED;
	bus.dev[1].page_known = 1;
	bus.dev[1].generation = 5;
	bus_up();
	CHECK_EQ_INT(bus.epoch, 2);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_ABSENT);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	CHECK_EQ_INT(bus.dev[1].generation, 5);

	/* A stop masks the interrupts and ends the talking. */
	sdw_bus_stop(&bus);
	CHECK_EQ_INT(bus.started, 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x48U), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x5CU), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x60U), 0);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &value), EINVAL);
	sdw_bus_stop(NULL);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

/*
 * The enumeration of the codec: its identity is read at the default number,
 * the number 1 is written, the clock registers come first, then the bus
 * clash is cleared, then the interrupt mask is read and written back with
 * the three sources added, keeping the bit the codec had set itself.
 */
static void
test_enumerate_order(void)
{
	static const uint32_t want[] = {
		0x20005000U, 0x20005100U, 0x20005200U, 0x20005300U,
		0x20005400U, 0x20005500U,
		0x30004601U,
		0x31004D01U, 0x31006202U, 0x31007202U,
		0x21004000U, 0x31004002U,
		0x21004100U, 0x3100418FU
	};
	uint32_t list[14];
	unsigned index;
	unsigned dev_num;

	world_init();
	bus_up();
	sdwmodel_peripheral_set_byte(&model, 0, 0x41, 0x88);
	sdwmodel_peripheral_set_byte(&model, 0, 0x40, 0x02);

	/* The bus clash of the codec is latched before the bus looks. */
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	CHECK_EQ_INT(dev_num, 1);
	for (index = 0; index < 14; index++)
		list[index] = want[index];
	check_words(0, list, 14);

	/* The codec holds the clock base, the scales, the mask and a clear status. */
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x4D), 1);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x62), 2);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x72), 2);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x41), 0x8F);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x40), 0);
	CHECK_EQ_INT(model.peripheral[0].device_number, 1);

	/* The bus counts the enumeration and the number's new state. */
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_INITIALIZED);
	CHECK_EQ_INT(bus.dev[0].state, SDW_DEV_ABSENT);
	CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 1);
	CHECK_EQ_INT(bus.epoch, 2);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	CHECK_EQ_INT(fake_log_count("sdw: dev1 attached id 01fa:4243 version 3 unique 0 class 1 gen 1"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 0 up"), 1);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

/*
 * Without a latched bus clash nothing is written to the status register, and
 * a codec without a class gets no clock registers.
 */
static void
test_enumerate_without_clash(void)
{
	static const uint32_t want[] = {
		0x20005000U, 0x20005100U, 0x20005200U, 0x20005300U,
		0x20005400U, 0x20005500U,
		0x30004601U,
		0x31004D01U, 0x31006202U, 0x31007202U,
		0x21004000U,
		0x21004100U, 0x31004107U
	};
	static const uint32_t want_no_class[] = {
		0x20005000U, 0x20005100U, 0x20005200U, 0x20005300U,
		0x20005400U, 0x20005500U,
		0x30004601U,
		0x21004000U,
		0x21004100U, 0x31004107U
	};
	static const uint8_t classless[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x00 };
	unsigned dev_num;

	world_init();
	bus_up();
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	check_words(0, want, 13);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x41), 0x07);
	world_free();

	/* A peripheral of class 0 is not given the clock registers. */
	world_init();
	bus_up();
	sdwmodel_attach(&model, 0, classless);
	sdwmodel_peripheral_reset(&model, 0);
	expected.class_code = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	check_words(0, want_no_class, 10);
	world_free();
}

/*
 * A peripheral that is not the one described is not given a number when its
 * manufacturer, its part or its class differs.
 */
static void
test_enumerate_mismatch(void)
{
	struct sdw_adr bad;
	unsigned attempt;
	unsigned index;
	unsigned op;
	unsigned dev_num;

	world_init();
	bus_up();
	for (attempt = 0; attempt < 3; attempt++) {
		bad = expected;
		switch (attempt) {
		case 0:
			bad.manufacturer++;
			break;
		case 1:
			bad.part++;
			break;
		default:
			bad.class_code++;
			break;
		}
		dev_num = 99;
		CHECK_EQ_INT(sdw_bus_enumerate(&bus, &bad, 2000, NULL, &dev_num), ENODEV);
		CHECK_EQ_INT(dev_num, 99);
		CHECK_EQ_INT(sdwmodel_command_count(&model), 6 * (attempt + 1));
	}

	/* No write went out, the peripheral is still at the default number. */
	for (index = 0; index < sdwmodel_command_count(&model); index++) {
		op = (sdwmodel_command_word(&model, index) >> 28) & 7U;
		CHECK_EQ_INT(op, 2);
	}
	CHECK_EQ_INT(model.peripheral[0].device_number, 0);
	CHECK_EQ_INT(bus.dev[0].state, SDW_DEV_ATTACHED);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_ABSENT);
	CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 0);
	CHECK(fake_log_count("does not match") == 3);

	/* The same peripheral is still enumerated by the right description. */
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	world_free();
}

/*
 * A peripheral whose version or unique number differs from the description
 * is the same peripheral: the version is never compared, and the unique number
 * only when the firmware lists two of the same part.  It is given the number 1
 * and initialised.
 */
static void
test_enumerate_version_unique(void)
{
	struct sdw_adr other;
	unsigned attempt;
	unsigned dev_num;

	for (attempt = 0; attempt < 2; attempt++) {
		world_init();
		bus_up();
		other = expected;
		if (attempt == 0)
			other.version++;
		else
			other.unique++;

		dev_num = 99;
		CHECK_EQ_INT(sdw_bus_enumerate(&bus, &other, 2000, NULL, &dev_num), 0);
		CHECK_EQ_INT(dev_num, 1);

		/* The identity read, the number write and the initialisation went out. */
		CHECK_EQ_INT(sdwmodel_command_count(&model), 13);
		CHECK_EQ_U32(sdwmodel_command_word(&model, 6), 0x30004601U);
		CHECK_EQ_INT(model.peripheral[0].device_number, 1);
		CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_INITIALIZED);
		CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 1);
		CHECK_EQ_INT(fake_log_count("does not match"), 0);
		CHECK_EQ_U32(fake_failures(), 0);
		world_free();
	}
}

/*
 * The waits of the enumeration are bounded by their deadline, and a stop
 * request ends them inside 100 ms.
 */
static void
test_enumerate_waits(void)
{
	struct ace_cancel cancel;
	unsigned dev_num;
	uint64_t before;

	/* Nothing attaches: two seconds, one log line, nothing written. */
	world_init();
	bus_up();
	model.peripheral[0].present = 0;
	before = elapsed_us();
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), ETIMEDOUT);
	CHECK(elapsed_us() - before >= 2000000U);
	CHECK(elapsed_us() - before < 2001000U);
	CHECK_EQ_INT(long_sleeps, 200);
	CHECK_EQ_INT(long_sleeps_with_lock, 0);
	CHECK_EQ_INT(fake_log_count("sdw: no peripheral on link 0"), 1);
	CHECK_EQ_INT(sdwmodel_command_count(&model), 0);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 0, NULL, &dev_num), ETIMEDOUT);
	world_free();

	/* A stop request ends the wait within a poll step of the request. */
	world_init();
	bus_up();
	model.peripheral[0].present = 0;
	cancel.requested = cancel_requested;
	cancel.context = NULL;
	cancel_from_us = fake_clock_us() + 30000U;
	before = fake_clock_us();
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, &cancel, &dev_num), ECANCELED);
	CHECK(fake_clock_us() - before >= 30000U);
	CHECK(fake_clock_us() - before < 100000U);
	CHECK_EQ_INT(fake_log_count("sdw: no peripheral on link 0"), 0);
	world_free();

	/* A peripheral that accepts its number and does not move to it. */
	world_init();
	bus_up();
	model.peripheral[0].ignore_number = 1;
	before = elapsed_us();
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), ETIMEDOUT);
	CHECK(elapsed_us() - before >= 100000U);
	CHECK(elapsed_us() - before < 101000U);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_NUMBERED);
	CHECK_EQ_INT(long_sleeps_with_lock, 0);
	world_free();
}

/*
 * A command that fails at any step of the enumeration ends it there: the
 * identity read, the number write, and each of the six initialising commands.
 * The codec ends numbered and not initialised, and the interrupt mask is
 * never written after a failure before it.
 */
static void
test_enumerate_failures(void)
{
	unsigned step;
	unsigned dev_num;

	/* The identity read is refused. */
	world_init();
	bus_up();
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model), 6);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_ABSENT);
	world_free();

	/* The number write is refused. */
	world_init();
	bus_up();
	model.peripheral[0].fail_skip = 6;
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model), 7);
	CHECK_EQ_INT(model.peripheral[0].device_number, 0);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_ABSENT);
	CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 0);
	world_free();

	/* Each of the six initialising commands, one at a time. */
	for (step = 0; step < 6; step++) {
		world_init();
		bus_up();
		sdwmodel_peripheral_set_byte(&model, 0, 0x41, 0x88);
		model.peripheral[0].fail_skip = 7 + step;
		model.peripheral[0].nak_count = 1;
		dev_num = 99;
		CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), EIO);
		CHECK_EQ_INT(dev_num, 99);
		CHECK_EQ_INT(sdwmodel_command_count(&model), 8 + step);
		CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_NUMBERED);
		CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x41), 0x88);
		CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 1);
		world_free();
	}

	/* A bus that was stopped in the middle ends the wait with an error. */
	world_init();
	bus_up();
	sdw_bus_stop(&bus);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate(NULL, &expected, 2000, NULL, &dev_num), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, NULL, 2000, NULL, &dev_num), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, NULL), EINVAL);
	world_free();
}

/*
 * A 32-bit register is read and written as four bytes, least significant
 * first, as one batch; a paged address first sets the page registers, and the
 * page registers are not written again while they are known to be right.
 */
static void
test_paging(void)
{
	static const uint32_t first_write[] = {
		0x31004800U, 0x31004902U,
		0x31F41C00U | 0x44U, 0x31F41D00U | 0x33U,
		0x31F41E00U | 0x22U, 0x31F41F00U | 0x11U
	};
	static const uint32_t same_page_read[] = {
		0x21F42000U, 0x21F42100U, 0x21F42200U, 0x21F42300U
	};
	static const uint32_t unpaged_read[] = { 0x21004A00U };
	static const uint32_t page_one_read[] = {
		0x31004800U, 0x31004901U,
		0x21800000U, 0x21800100U, 0x21800200U, 0x21800300U
	};
	static const uint32_t top_write[] = {
		0x3100488FU, 0x310049FFU,
		0x31FFFC00U | 0xEFU, 0x31FFFD00U | 0xBEU,
		0x31FFFE00U | 0xADU, 0x31FFFF00U | 0xDEU
	};
	static const uint32_t page1_only[] = {
		0x31004800U, 0x310049FFU,
		0x21FFE000U, 0x21FFE100U, 0x21FFE200U, 0x21FFE300U
	};
	static const uint32_t page2_only[] = {
		0x31004800U, 0x31004901U,
		0x21800400U, 0x21800500U, 0x21800600U, 0x21800700U
	};
	static const uint32_t last_unpaged[] = {
		0x217FFC00U, 0x217FFD00U, 0x217FFE00U, 0x217FFF00U
	};
	uint32_t value;
	uint8_t byte;
	unsigned first;

	enumerated(0);

	/* A cold cache: the page registers first, then the four bytes. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_bus_write32(&bus, 1, 0x1741C, 0x11223344U), 0);
	check_words(first, first_write, 6);
	CHECK_EQ_U32(sdwmodel_peripheral_get_word(&model, 0, 0x1741C), 0x11223344U);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), 2);

	/* The same page: the four bytes only, and the bytes come in order. */
	sdwmodel_peripheral_set_word(&model, 0, 0x17420, 0xA1B2C3D4U);
	first = sdwmodel_command_count(&model);
	value = 0;
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x17420, &value), 0);
	CHECK_EQ_U32(value, 0xA1B2C3D4U);
	check_words(first, same_page_read, 4);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), 2);

	/* An address below 0x8000 needs no page and leaves the cache alone. */
	first = sdwmodel_command_count(&model);
	byte = 0;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), 0);
	check_words(first, unpaged_read, 1);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), 0);
	CHECK_EQ_U32(value, 0x11223344U);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), 2);

	/* A paged byte read goes through the same cache. */
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x17420, &byte), 0);
	CHECK_EQ_U32(byte, 0xD4);
	CHECK_EQ_INT(sdw_bus_write8(&bus, 1, 0x17424, 0x5C), 0);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x17424), 0x5C);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), 2);

	/* The first paged window: page registers 0 and 1. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x8000, &value), 0);
	check_words(first, page_one_read, 6);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), 4);

	/* The last four bytes of the address space: pages 0x8F and 0xFF. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_bus_write32(&bus, 1, 0x47FFFFFC, 0xDEADBEEFU), 0);
	check_words(first, top_write, 6);
	CHECK_EQ_U32(sdwmodel_peripheral_get_word(&model, 0, 0x47FFFFFC), 0xDEADBEEFU);

	/* A change of the first page register alone writes both again. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x007FFFE0, &value), 0);
	check_words(first, page1_only, 6);

	/* A change of the second page register alone writes both again. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x8004, &value), 0);
	check_words(first, page2_only, 6);

	/* The last four bytes below 0x8000 need no page. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x7FFC, &value), 0);
	check_words(first, last_unpaged, 4);

	/* Addresses that are refused are refused before anything is sent. */
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x48000000U, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x47FFFFFE, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x7FFE, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0xFFFFFFFCU, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0xFFFE, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_write32(&bus, 1, 0x48000000U, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x48000000U, &byte), EINVAL);
	CHECK_EQ_INT(sdw_bus_write8(&bus, 1, 0x48000000U, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0xFFFFFFFFU, &byte), EINVAL);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 0, 0x8000, &byte), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 0, 0x100, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 12, 0x100, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 15, 0x100, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 15, 0x100, &byte), EINVAL);
	CHECK_EQ_INT(sdw_bus_write8(&bus, 12, 0x100, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x100, NULL), EINVAL);
	CHECK_EQ_INT(sdw_bus_read32(NULL, 1, 0x100, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_write32(NULL, 1, 0x100, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_write8(NULL, 1, 0x100, 0), EINVAL);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

/*
 * Reads a paged register so that the cache holds a known page, and reports
 * how many page register writes the codec has seen so far.
 */
static unsigned
warm_cache(void)
{
	uint32_t value;

	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), 0);
	CHECK_EQ_INT(bus.dev[1].page_known, 1);
	return sdwmodel_peripheral_page_writes(&model, 0);
}

/*
 * After each of the events that leave the codec's page registers in doubt,
 * the next paged access writes them again; without such an event it does
 * not.
 */
static void
test_page_cache_invalidation(void)
{
	uint32_t value;
	uint8_t byte;
	unsigned writes;
	unsigned dev_num;
	struct sdw_bus_changes changes;

	/* No event: the cache holds. */
	enumerated(0);
	writes = warm_cache();
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), 0);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), writes);
	world_free();

	/* The caller forgets the page. */
	enumerated(0);
	writes = warm_cache();
	sdw_bus_forget_page(&bus, 1);
	sdw_bus_forget_page(&bus, 12);
	sdw_bus_forget_page(NULL, 1);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), 0);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), writes + 2);
	world_free();

	/* A negative acknowledge of the bytes. */
	enumerated(0);
	writes = warm_cache();
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), EIO);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), writes);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), 0);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), writes + 2);
	world_free();

	/* No answer at all. */
	enumerated(0);
	writes = warm_cache();
	model.peripheral[0].silent_count = 1;
	CHECK_EQ_INT(sdw_bus_write32(&bus, 1, 0x1741C, 0), ENODATA);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), 0);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), writes + 2);
	world_free();

	/* The manager times out. */
	enumerated(0);
	writes = warm_cache();
	model.drop_responses = 1;
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), ETIMEDOUT);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	model.drop_responses = 0;
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), 0);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), writes + 2);
	world_free();

	/* The codec leaves the bus. */
	enumerated(0);
	writes = warm_cache();
	model.peripheral[0].present = 0;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	world_free();

	/* The codec comes back without having been numbered by the bus. */
	enumerated(0);
	model.peripheral[0].present = 0;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	bus.dev[1].page_known = 1;
	model.peripheral[0].present = 1;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	world_free();

	/* The bus is reset and the codec numbered again. */
	enumerated(0);
	writes = warm_cache();
	sdw_bus_stop(&bus);
	bus_up();
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 2);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), 0);
	CHECK_EQ_INT(sdwmodel_peripheral_page_writes(&model, 0), writes + 2);
	world_free();

	/* The number is given again with the cache believed good. */
	enumerated(0);
	warm_cache();
	bus.dev[1].page_known = 1;
	model.peripheral[0].device_number = 0;
	model.peripheral[0].page1 = 0;
	model.peripheral[0].page2 = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	world_free();

	/* A write to a page register itself. */
	enumerated(0);
	warm_cache();
	CHECK_EQ_INT(sdw_bus_write8(&bus, 1, 0x48, 3), 0);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	warm_cache();
	CHECK_EQ_INT(sdw_bus_write8(&bus, 1, 0x4A, 3), 0);
	CHECK_EQ_INT(bus.dev[1].page_known, 1);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x49, &byte), 0);
	CHECK_EQ_INT(bus.dev[1].page_known, 1);
	world_free();
}

/*
 * A page register write that is refused is not followed by the bytes.
 */
static void
test_page_refused(void)
{
	uint32_t value;
	unsigned first;

	enumerated(0);
	first = sdwmodel_command_count(&model);
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 2);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);

	/* The page registers were not left half set in the cache. */
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 2 + 2 + 4);

	/* No answer to the page registers: ENODATA, no bytes. */
	sdw_bus_forget_page(&bus, 1);
	first = sdwmodel_command_count(&model);
	model.peripheral[0].silent_count = 2;
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), ENODATA);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 2);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	world_free();
}

/*
 * Three timeouts in a row on one peripheral call the hook once, with the bus
 * lock held; a success starts the count again, an answer that is not a
 * timeout neither counts nor clears it, and the default number is not
 * counted.
 */
static void
test_trouble_hook(void)
{
	uint8_t byte;
	uint32_t value;
	unsigned index;
	unsigned dev_num;

	/* Three in a row. */
	enumerated(0);
	model.drop_responses = 1;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(hook_calls, 0);
	CHECK_EQ_INT(bus.dev[1].timeouts, 2);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(hook_calls, 1);
	CHECK_EQ_INT(hook_dev, 1);
	CHECK_EQ_INT(hook_lock_held, 1);
	CHECK_EQ_INT(bus.dev[1].timeouts, 0);

	/* The next run of three calls it again, and not before. */
	CHECK_EQ_INT(sdw_bus_write8(&bus, 1, 0x4A, 0), ETIMEDOUT);
	CHECK_EQ_INT(sdw_bus_write8(&bus, 1, 0x4A, 0), ETIMEDOUT);
	CHECK_EQ_INT(hook_calls, 1);
	CHECK_EQ_INT(sdw_bus_write8(&bus, 1, 0x4A, 0), ETIMEDOUT);
	CHECK_EQ_INT(hook_calls, 2);
	model.drop_responses = 0;
	world_free();

	/* A success in between starts the count again. */
	enumerated(0);
	model.drop_responses = 1;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	model.drop_responses = 0;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), 0);
	CHECK_EQ_INT(bus.dev[1].timeouts, 0);
	model.drop_responses = 1;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(hook_calls, 0);
	model.drop_responses = 0;
	world_free();

	/* A negative acknowledge in between neither counts nor clears. */
	enumerated(0);
	model.drop_responses = 1;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	model.drop_responses = 0;
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), EIO);
	CHECK_EQ_INT(bus.dev[1].timeouts, 2);
	model.peripheral[0].silent_count = 1;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ENODATA);
	CHECK_EQ_INT(bus.dev[1].timeouts, 2);
	model.drop_responses = 1;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(hook_calls, 1);
	model.drop_responses = 0;
	world_free();

	/* A timeout of the page registers counts like one of the bytes. */
	enumerated(0);
	model.drop_responses = 1;
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), ETIMEDOUT);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), ETIMEDOUT);
	CHECK_EQ_INT(sdw_bus_read32(&bus, 1, 0x1741C, &value), ETIMEDOUT);
	CHECK_EQ_INT(hook_calls, 1);
	model.drop_responses = 0;
	world_free();

	/* Timeouts of the enumeration, at the default number, are not counted. */
	world_init();
	bus_up();
	model.drop_responses = 1;
	for (index = 0; index < 4; index++)
		CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), ETIMEDOUT);
	CHECK_EQ_INT(hook_calls, 0);
	model.drop_responses = 0;
	world_free();
}

/*
 * The write whose answer is not looked at.
 */
static void
test_unchecked(void)
{
	static const uint32_t soft_reset[] = {
		0x31302000U, 0x31302100U, 0x31302200U, 0x3130235AU
	};
	static const uint32_t cold_paged[] = {
		0x31004800U, 0x31004902U,
		0x31F41C00U | 0x44U, 0x31F41D00U | 0x33U,
		0x31F41E00U | 0x22U, 0x31F41F00U | 0x11U
	};
	uint8_t byte;
	unsigned first;
	unsigned writes;

	/* A normal answer: the bytes go out and the page cache is dropped. */
	enumerated(0);
	writes = warm_cache();
	first = sdwmodel_command_count(&model);
	sdw_bus_write32_unchecked(&bus, 1, 0x3020, 0x5A000000U);
	check_words(first, soft_reset, 4);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	(void)writes;
	world_free();

	/* A cold paged address: the page registers go first. */
	enumerated(0);
	first = sdwmodel_command_count(&model);
	sdw_bus_write32_unchecked(&bus, 1, 0x1741C, 0x11223344U);
	check_words(first, cold_paged, 6);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	world_free();

	/* No answer and no manager answer are neither counted nor cleared. */
	enumerated(0);
	model.drop_responses = 1;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	sdw_bus_write32_unchecked(&bus, 1, 0x3020, 0x5A000000U);
	sdw_bus_write32_unchecked(&bus, 1, 0x3020, 0x5A000000U);
	sdw_bus_write32_unchecked(&bus, 1, 0x3020, 0x5A000000U);
	CHECK_EQ_INT(hook_calls, 0);
	CHECK_EQ_INT(bus.dev[1].timeouts, 2);
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	CHECK_EQ_INT(hook_calls, 1);
	model.drop_responses = 0;
	CHECK_EQ_INT(bus.dev[1].page_known, 0);

	/* An answer of success does not clear the count either. */
	model.drop_responses = 1;
	CHECK_EQ_INT(sdw_bus_read8(&bus, 1, 0x4A, &byte), ETIMEDOUT);
	model.drop_responses = 0;
	sdw_bus_write32_unchecked(&bus, 1, 0x3020, 0x5A000000U);
	CHECK_EQ_INT(bus.dev[1].timeouts, 1);

	/* No answer, a refusal and a bad argument are all ignored. */
	model.peripheral[0].silent_count = 4;
	sdw_bus_write32_unchecked(&bus, 1, 0x3020, 0);
	model.peripheral[0].nak_count = 4;
	sdw_bus_write32_unchecked(&bus, 1, 0x3020, 0);
	sdw_bus_write32_unchecked(&bus, 1, 0x48000000U, 0);
	sdw_bus_write32_unchecked(&bus, 0, 0x100, 0);
	sdw_bus_write32_unchecked(&bus, 15, 0x100, 0);
	sdw_bus_write32_unchecked(NULL, 1, 0x100, 0);
	CHECK_EQ_INT(bus.dev[1].timeouts, 1);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

/*
 * A sequence of writes with the bus lock held through the delays.
 */
static void
test_write_seq(void)
{
	static const struct sdw_seq_step steps[3] = {
		{ 0x3000U, 0x00000001U, MARKER_DELAY_US },
		{ 0x3004U, 0x00000002U, 0 },
		{ 0x3008U, 0x03000000U, MARKER_DELAY_US }
	};
	static const uint32_t want[] = {
		0x31300001U, 0x31300100U, 0x31300200U, 0x31300300U,
		0x31300400U | 0x02U, 0x31300500U, 0x31300600U, 0x31300700U,
		0x31300800U, 0x31300900U, 0x31300A00U, 0x31300B00U | 0x03U
	};
	struct sdw_seq_step bad[3];
	unsigned first;

	enumerated(0);
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, steps, 3), 0);
	check_words(first, want, 12);
	CHECK_EQ_INT(marker_spins, 2);
	CHECK_EQ_INT(marker_spins_with_lock, 2);
	CHECK_EQ_U32(sdwmodel_peripheral_get_word(&model, 0, 0x3000), 1);
	CHECK_EQ_U32(sdwmodel_peripheral_get_word(&model, 0, 0x3008), 0x03000000U);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* A step that fails stops the sequence there. */
	first = sdwmodel_command_count(&model);
	model.peripheral[0].fail_skip = 4;
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, steps, 3), EIO);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 8);
	CHECK_EQ_INT(marker_spins, 3);
	CHECK_EQ_INT(fake_locks_held(), 0);

	/* A bad step is found before the first step is written. */
	first = sdwmodel_command_count(&model);
	memcpy(bad, steps, sizeof(bad));
	bad[2].delay_us = 51;
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, bad, 3), EINVAL);
	memcpy(bad, steps, sizeof(bad));
	bad[1].address = 0x48000000U;
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, bad, 3), EINVAL);
	memcpy(bad, steps, sizeof(bad));
	bad[2].address = 0x7FFE;
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, bad, 3), EINVAL);
	memcpy(bad, steps, sizeof(bad));
	bad[2].address = 0x47FFFFFE;
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, bad, 3), EINVAL);
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 0, steps, 3), EINVAL);
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 12, steps, 3), EINVAL);
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, steps, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, NULL, 3), EINVAL);
	CHECK_EQ_INT(sdw_bus_write_seq(NULL, 1, steps, 3), EINVAL);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first);

	/* The last word of the address space is accepted. */
	bad[0].address = 0x47FFFFFCU;
	bad[0].value = 0x01020304U;
	bad[0].delay_us = 0;
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, bad, 1), 0);
	CHECK_EQ_U32(sdwmodel_peripheral_get_word(&model, 0, 0x47FFFFFCU), 0x01020304U);

	/* The longest delay is accepted. */
	bad[0].address = 0x3000U;
	bad[0].value = 0;
	bad[0].delay_us = 50;
	CHECK_EQ_INT(sdw_bus_write_seq(&bus, 1, bad, 1), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

/*
 * The table of peripheral states follows the status register, and the
 * changes are reported once.
 */
static void
test_service_changes(void)
{
	struct sdw_bus_changes changes;
	unsigned dev_num;
	unsigned epoch;

	/* An attach that raised no interrupt is seen. */
	world_init();
	bus_up();
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.attached, 1);
	CHECK_EQ_U32(changes.detached, 0);
	CHECK_EQ_U32(changes.alert, 0);
	CHECK_EQ_INT(bus.dev[0].state, SDW_DEV_ATTACHED);
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.attached, 0);
	CHECK_EQ_INT(sdw_bus_service(&bus, NULL), EINVAL);
	CHECK_EQ_INT(sdw_bus_service(NULL, &changes), EINVAL);

	/* A pass is not told of the attach the enumeration answered. */
	dev_num = 0;
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 2000, NULL, &dev_num), 0);
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.attached, 0);
	CHECK_EQ_U32(changes.detached, 0);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_INITIALIZED);

	/* The codec leaves: one report, one epoch, the page cache forgotten. */
	bus.dev[1].page_known = 1;
	epoch = bus.epoch;
	model.peripheral[0].present = 0;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.detached, 2);
	CHECK_EQ_U32(changes.attached, 0);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_ABSENT);
	CHECK_EQ_INT(bus.dev[1].page_known, 0);
	CHECK_EQ_INT(bus.epoch, epoch + 1);
	CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 1);
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.detached, 0);
	CHECK_EQ_INT(bus.epoch, epoch + 1);

	/* It comes back at its number without having been numbered here. */
	model.peripheral[0].present = 1;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.attached, 2);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_NUMBERED);
	CHECK_EQ_INT(bus.epoch, epoch + 2);

	/* A change noticed by a wait is still reported by the next pass. */
	model.peripheral[0].present = 0;
	CHECK_EQ_INT(sdw_bus_wait_status(&bus, 1, SDW_DEV_ABSENT, 100, NULL), 0);
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.detached, 2);
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.detached, 0);

	/*
	 * The reserved value of the status field says nothing: the numbered
	 * peripheral stays as it was, and an unseen one is not taken as there.
	 */
	model.peripheral[0].present = 1;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_NUMBERED);
	bus.dev[1].state = SDW_DEV_INITIALIZED;
	model.status_or = 2U << 2;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_INITIALIZED);
	CHECK_EQ_U32(changes.alert, 0);
	CHECK_EQ_U32(changes.attached, 0);
	model.status_or = 3U << 6;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_INT(bus.dev[3].state, SDW_DEV_ABSENT);
	CHECK_EQ_U32(changes.attached, 0);
	model.status_or = 0;

	/* The causes the manager raised are cleared by the pass. */
	sdwmodel_raise(&model, 0x00001000U);
	sdwmodel_raise_slave(&model, 0, 0x00000001U);
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x44U), 0);
	CHECK_EQ_U32(sdwmodel_peek(&model, BASE, 0x54U), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

/*
 * The alert path: only an initialised peripheral that asks for service is
 * read, and the bits are acknowledged and checked again.
 */
static void
test_alert(void)
{
	struct sdw_bus_changes changes;
	uint8_t int1;
	unsigned first;
	int still;

	enumerated(0);

	/* Not asking yet. */
	CHECK_EQ_INT(sdw_bus_alert_read(&bus, 1, &int1), ENOENT);

	/* The codec asks for service. */
	model.peripheral[0].alert = 1;
	sdwmodel_peripheral_set_byte(&model, 0, 0x40, 0x04);
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.alert, 2);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_ALERT);
	int1 = 0;
	CHECK_EQ_INT(sdw_bus_alert_read(&bus, 1, &int1), 0);
	CHECK_EQ_U32(int1, 0x04);

	/* A pass that sees it again does not report it twice. */
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.alert, 0);

	/* The acknowledged bit is gone; a bit that returns is reported. */
	still = 99;
	first = sdwmodel_command_count(&model);
	CHECK_EQ_INT(sdw_bus_alert_ack(&bus, 1, 0x04, &still), 0);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first + 2);
	CHECK_EQ_U32(sdwmodel_command_word(&model, first), 0x31004004U);
	CHECK_EQ_U32(sdwmodel_command_word(&model, first + 1), 0x21004000U);
	CHECK_EQ_INT(still, 0);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x40), 0);

	/*
	 * The codec asks again before any pass saw it quiet: it is a new
	 * request.  One whose register turns out empty is over as well.
	 */
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.alert, 2);
	CHECK_EQ_INT(sdw_bus_alert_read(&bus, 1, &int1), 0);
	CHECK_EQ_U32(int1, 0);
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_U32(changes.alert, 2);
	sdwmodel_peripheral_set_byte(&model, 0, 0x40, 0x04);
	model.peripheral[0].int1_sticky = 0x04;
	CHECK_EQ_INT(sdw_bus_alert_ack(&bus, 1, 0x04, &still), 0);
	CHECK_EQ_INT(still, 1);
	model.peripheral[0].int1_sticky = 0;

	/* The codec stops asking: back to initialised. */
	model.peripheral[0].alert = 0;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_INITIALIZED);
	CHECK_EQ_INT(sdw_bus_alert_read(&bus, 1, &int1), ENOENT);

	/* Bad arguments. */
	CHECK_EQ_INT(sdw_bus_alert_read(&bus, 0, &int1), EINVAL);
	CHECK_EQ_INT(sdw_bus_alert_read(&bus, 12, &int1), EINVAL);
	CHECK_EQ_INT(sdw_bus_alert_read(&bus, 1, NULL), EINVAL);
	CHECK_EQ_INT(sdw_bus_alert_read(NULL, 1, &int1), EINVAL);
	CHECK_EQ_INT(sdw_bus_alert_ack(&bus, 0, 1, &still), EINVAL);
	CHECK_EQ_INT(sdw_bus_alert_ack(&bus, 1, 1, NULL), EINVAL);
	CHECK_EQ_INT(sdw_bus_alert_ack(NULL, 1, 1, &still), EINVAL);

	/* A refusal is reported as it is. */
	model.peripheral[0].nak_count = 1;
	CHECK_EQ_INT(sdw_bus_alert_ack(&bus, 1, 1, &still), EIO);
	world_free();

	/* A peripheral that is numbered and not initialised is not read. */
	world_init();
	bus_up();
	model.peripheral[0].device_number = 1;
	model.peripheral[0].alert = 1;
	CHECK_EQ_INT(sdw_bus_service(&bus, &changes), 0);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_NUMBERED);
	CHECK_EQ_U32(changes.attached, 2);
	CHECK_EQ_U32(changes.alert, 0);
	CHECK_EQ_INT(sdw_bus_alert_read(&bus, 1, &int1), ENOENT);
	CHECK_EQ_INT(sdwmodel_command_count(&model), 0);
	world_free();

	/* A peripheral that is not there is not read either. */
	world_init();
	bus_up();
	CHECK_EQ_INT(sdw_bus_alert_read(&bus, 1, &int1), ENOENT);
	CHECK_EQ_INT(sdwmodel_command_count(&model), 0);
	world_free();
}

/*
 * The status waits: a state that is already there, the deadline, a state that
 * comes on the deadline, a stop request, and the lock between the reads.
 */
static void
test_wait_status(void)
{
	struct ace_cancel cancel;
	uint64_t before;

	/* A state that is already there returns at once. */
	world_init();
	bus_up();
	before = elapsed_us();
	CHECK_EQ_INT(sdw_bus_wait_status(&bus, 0, SDW_DEV_ATTACHED, 100, NULL), 0);
	CHECK(elapsed_us() - before < 1000U);
	CHECK_EQ_INT(long_sleeps, 0);

	/* A state that never comes: the deadline, in steps of 10 ms. */
	before = elapsed_us();
	CHECK_EQ_INT(sdw_bus_wait_status(&bus, 1, SDW_DEV_INITIALIZED, 55, NULL), ETIMEDOUT);
	CHECK(elapsed_us() - before >= 55000U);
	CHECK(elapsed_us() - before < 56000U);
	CHECK_EQ_INT(long_sleeps, 6);
	CHECK_EQ_INT(long_sleeps_with_lock, 0);

	/* Bad arguments. */
	CHECK_EQ_INT(sdw_bus_wait_status(&bus, 12, SDW_DEV_ABSENT, 10, NULL), EINVAL);
	CHECK_EQ_INT(sdw_bus_wait_status(&bus, 1, (enum sdw_dev_state)9, 10, NULL), EINVAL);
	CHECK_EQ_INT(sdw_bus_wait_status(NULL, 1, SDW_DEV_ABSENT, 10, NULL), EINVAL);
	world_free();

	/* The state comes exactly on the deadline: the last read sees it. */
	world_init();
	bus_up();
	model.peripheral[0].reset_pending = 1;
	model.peripheral[0].reset_gone_at_us = fake_clock_us();
	model.peripheral[0].reset_back_at_us = fake_clock_us() + 55000U;
	before = elapsed_us();
	CHECK_EQ_INT(sdw_bus_wait_status(&bus, 0, SDW_DEV_ATTACHED, 55, NULL), 0);
	CHECK(elapsed_us() - before >= 55000U);
	world_free();

	/* A stop request ends the wait within the poll step. */
	world_init();
	bus_up();
	cancel.requested = cancel_requested;
	cancel.context = NULL;
	cancel_from_us = fake_clock_us() + 25000U;
	before = fake_clock_us();
	CHECK_EQ_INT(sdw_bus_wait_status(&bus, 1, SDW_DEV_INITIALIZED, 2000, &cancel), ECANCELED);
	CHECK(fake_clock_us() - before >= 25000U);
	CHECK(fake_clock_us() - before < 100000U);
	CHECK_EQ_INT(long_sleeps_with_lock, 0);
	world_free();
}

/*
 * The codec's soft reset: the write that resets it is sent without looking at
 * the answer, the codec leaves and comes back at the default number, and the
 * bus numbers it again with a new generation.
 */
static void
test_soft_reset_flow(void)
{
	unsigned dev_num;

	enumerated(0);
	sdwmodel_peripheral_arm_reset(&model, 0, 0x3020, 5000, 100000);
	sdw_bus_write32_unchecked(&bus, 1, 0x3020, 0x5A000000U);
	CHECK_EQ_INT(sdw_bus_wait_status(&bus, 1, SDW_DEV_ABSENT, 100, NULL), 0);
	CHECK_EQ_INT(sdw_bus_enumerate(&bus, &expected, 5000, NULL, &dev_num), 0);
	CHECK_EQ_INT(dev_num, 1);
	CHECK_EQ_INT(sdw_bus_generation(&bus, 1), 2);
	CHECK_EQ_INT(hook_calls, 0);
	CHECK_EQ_INT(bus.epoch, 4);
	CHECK_EQ_INT(bus.dev[1].state, SDW_DEV_INITIALIZED);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x41), 0x07);
	CHECK_EQ_INT(fake_log_count("sdw: dev1 attached id 01fa:4243 version 3 unique 0 class 1 gen 2"), 1);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

/*
 * The public functions take the bus lock themselves, so calling one with
 * the lock held is the double take the fake kernel reports; the functions for
 * a holder of the lock refuse a caller that does not hold it.
 */
static void
test_locking(void)
{
	uint8_t value;
	unsigned count;
	unsigned first;

	enumerated(0);

	/* A public call with the lock already held. */
	sdw_bus_lock(&bus);
	fake_expect_begin();
	(void)sdw_bus_read8(&bus, 1, 0x4A, &value);
	sdw_bus_unlock(&bus);
	count = fake_expect_end();
	CHECK(count >= 1);

	/* Each lock-held function without the lock. */
	first = sdwmodel_command_count(&model);
	fake_expect_begin();
	CHECK_EQ_INT(sdw_bus_read8_locked(&bus, 1, 0x4A, &value), EINVAL);
	count = fake_expect_end();
	CHECK(count >= 1);
	fake_expect_begin();
	CHECK_EQ_INT(sdw_bus_write8_locked(&bus, 1, 0x4A, 0), EINVAL);
	count = fake_expect_end();
	CHECK(count >= 1);
	fake_expect_begin();
	CHECK_EQ_INT(sdw_bus_broadcast_locked(&bus, 0x4A, 0, 0), EINVAL);
	count = fake_expect_end();
	CHECK(count >= 1);
	fake_expect_begin();
	CHECK_EQ_INT(sdw_bus_dev_state_locked(&bus, 1), SDW_DEV_ABSENT);
	count = fake_expect_end();
	CHECK(count >= 1);
	fake_expect_begin();
	CHECK_EQ_INT(sdw_bus_epoch_locked(&bus), 0);
	count = fake_expect_end();
	CHECK(count >= 1);
	fake_expect_begin();
	CHECK(sdw_bus_cdns_locked(&bus) == NULL);
	count = fake_expect_end();
	CHECK(count >= 1);
	CHECK_EQ_INT(sdwmodel_command_count(&model), first);

	/* With the lock held they work. */
	sdw_bus_lock(&bus);
	CHECK_EQ_INT(sdw_bus_write8_locked(&bus, 1, 0x4A, 0x55), 0);
	value = 0;
	CHECK_EQ_INT(sdw_bus_read8_locked(&bus, 1, 0x4A, &value), 0);
	CHECK_EQ_U32(value, 0x55);
	CHECK_EQ_INT(sdw_bus_read8_locked(&bus, 1, 0x8000, &value), EINVAL);
	CHECK_EQ_INT(sdw_bus_write8_locked(&bus, 1, 0x8000, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_read8_locked(&bus, 1, 0x4A, NULL), EINVAL);
	CHECK_EQ_INT(sdw_bus_dev_state_locked(&bus, 1), SDW_DEV_INITIALIZED);
	CHECK_EQ_INT(sdw_bus_dev_state_locked(&bus, 0), SDW_DEV_ABSENT);
	CHECK_EQ_INT(sdw_bus_dev_state_locked(&bus, 12), SDW_DEV_ABSENT);
	CHECK_EQ_INT(sdw_bus_epoch_locked(&bus), bus.epoch);
	CHECK(sdw_bus_cdns_locked(&bus) == &cdns);
	sdw_bus_unlock(&bus);
	CHECK_EQ_INT(fake_locks_held(), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

/*
 * The broadcast write and the bank switch of the model: a write of the idle
 * bank's frame control register to everyone switches the manager and every
 * numbered peripheral, and the manager reports the bank in its status.
 */
static void
test_broadcast_and_bank(void)
{
	unsigned first;

	enumerated(0);
	first = sdwmodel_command_count(&model);

	/* A broadcast is not acknowledged; the tag shows in the word. */
	sdw_bus_lock(&bus);
	CHECK_EQ_INT(sdw_bus_broadcast_locked(&bus, 0x4A, 0x5A, 1), ENODATA);
	CHECK_EQ_INT(sdw_bus_broadcast_locked(&bus, 0x4A, 0x5A, 0), ENODATA);
	CHECK_EQ_U32(sdwmodel_command_word(&model, first), 0xBF004A5AU);
	CHECK_EQ_U32(sdwmodel_command_word(&model, first + 1), 0x3F004A5AU);
	CHECK_EQ_INT(sdw_bus_broadcast_locked(&bus, 0x8000, 0, 0), EINVAL);
	model.broadcast_ack = 1;
	CHECK_EQ_INT(sdw_bus_broadcast_locked(&bus, 0x4A, 0x5A, 1), 0);
	model.broadcast_ack = 0;
	sdw_bus_unlock(&bus);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model, 0, 0x4A), 0x5A);

	/* The idle bank is 1: its frame control switches both sides. */
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_U32(sdwmodel_read32(&model, BASE, 0x40U) & 0x00100000U, 0);
	sdw_bus_lock(&bus);
	CHECK_EQ_INT(sdw_bus_broadcast_locked(&bus, 0x70, 0x0B, 1), ENODATA);
	sdw_bus_unlock(&bus);
	CHECK_EQ_INT(model.mgr_bank, 1);
	CHECK_EQ_INT(model.peripheral[0].bank, 1);
	CHECK_EQ_U32(sdwmodel_read32(&model, BASE, 0x40U) & 0x00100000U, 0x00100000U);

	/* The frame control of the active bank does not switch. */
	sdw_bus_lock(&bus);
	CHECK_EQ_INT(sdw_bus_broadcast_locked(&bus, 0x70, 0x0B, 1), ENODATA);
	sdw_bus_unlock(&bus);
	CHECK_EQ_INT(model.mgr_bank, 1);
	CHECK_EQ_INT(model.peripheral[0].bank, 1);

	/* Back to bank 0, and a peripheral reset leaves the manager behind. */
	sdw_bus_lock(&bus);
	CHECK_EQ_INT(sdw_bus_broadcast_locked(&bus, 0x60, 0x0B, 1), ENODATA);
	sdw_bus_unlock(&bus);
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(model.bank_switches, 2);
	sdw_bus_lock(&bus);
	CHECK_EQ_INT(sdw_bus_broadcast_locked(&bus, 0x70, 0x0B, 1), ENODATA);
	sdw_bus_unlock(&bus);
	sdwmodel_peripheral_reset(&model, 0);
	CHECK_EQ_INT(model.mgr_bank, 1);
	CHECK_EQ_INT(model.peripheral[0].bank, 0);

	/* A bus reset puts both back to bank 0. */
	sdw_bus_stop(&bus);
	bus_up();
	CHECK_EQ_INT(model.mgr_bank, 0);
	CHECK_EQ_INT(model.peripheral[0].bank, 0);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

/*
 * The data interface call goes to the manager with the lock held.
 */
static void
test_pdi_config(void)
{
	world_init();
	bus_up();
	(void)sdw_bus_pdi_config(&bus, 200, 2, 0);
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	CHECK_EQ_INT(sdw_bus_pdi_config(NULL, 2, 2, 0), EINVAL);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free();
}

typedef void (*test_function_t)(void);

struct test_case {
	const char *name;
	test_function_t run;
};

static const struct test_case cases[] = {
	{ "init-arguments", test_init_arguments },
	{ "start-stop", test_start_stop },
	{ "enumerate-order", test_enumerate_order },
	{ "enumerate-without-clash", test_enumerate_without_clash },
	{ "enumerate-mismatch", test_enumerate_mismatch },
	{ "enumerate-version-unique", test_enumerate_version_unique },
	{ "enumerate-waits", test_enumerate_waits },
	{ "enumerate-failures", test_enumerate_failures },
	{ "paging", test_paging },
	{ "page-cache-invalidation", test_page_cache_invalidation },
	{ "page-refused", test_page_refused },
	{ "trouble-hook", test_trouble_hook },
	{ "unchecked", test_unchecked },
	{ "write-seq", test_write_seq },
	{ "service-changes", test_service_changes },
	{ "alert", test_alert },
	{ "wait-status", test_wait_status },
	{ "soft-reset-flow", test_soft_reset_flow },
	{ "locking", test_locking },
	{ "broadcast-and-bank", test_broadcast_and_bank },
	{ "pdi-config", test_pdi_config }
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
			fprintf(stderr, "t-bus: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}

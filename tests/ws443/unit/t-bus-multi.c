/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the enumeration of a set of peripherals, and of two links each
 * with its own bus and manager.
 *
 * The identity bytes of a peripheral are the version in the high nibble and
 * the unique number in the low nibble of the first byte, then the
 * manufacturer (two bytes), the part (two bytes) and the class.  The model
 * answers an identity read at the default number with the peripheral of the
 * highest slot that still has it, so the peripheral of the higher slot is
 * numbered first.  A peripheral listed at index i gets the number i + 1; one
 * that is not listed gets the highest number above the listed ones that is
 * free, 11 first.  The expected command counts are worked out by hand: an
 * identity read is 6 commands, the number write 1, the initialisation of a
 * peripheral with a class 6 (three clock registers, the status read, the
 * mask read and write) with no latched clash, 3 for a peripheral without one
 * of the clock registers.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "ace-internal.h"
#include "ace-regs.h"
#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

/* The manager's window in the offsets of the io table. */
#define WINDOW		0x30100U

/* The identity of the codec: version 3, unique 0, manufacturer 01fa, part 4243, class 1. */
static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

/* The same part with the unique number 1. */
static const uint8_t codec_id_unique1[6] = { 0x31, 0x01, 0xFA, 0x42, 0x43, 0x01 };

/* A peripheral of another manufacturer. */
static const uint8_t stranger_id[6] = { 0x10, 0x02, 0x5D, 0x07, 0x13, 0x01 };

/* Two links: each has its own model, manager and bus. */
static struct sdwmodel model[2];
static struct sdw_cdns cdns[2];
static struct sdw_bus bus[2];
static struct sdw_bus_shape shape;

static void
hook_trouble(void *context, unsigned dev_num)
{
	(void)context;
	(void)dev_num;
}

/*
 * The model hands a number to every peripheral that is at the default number
 * when the number is written, where a real bus lets one of them win the
 * arbitration.  A test therefore lets the peripherals of a link attach one at
 * a time: the next one attaches, when the driver next sleeps, once the one
 * before it has been numbered.
 */
static unsigned waiting[2][SDWMODEL_PERIPHERALS];
static unsigned link_of[2] = { 0, 1 };

static void
chain_sleep(void *context)
{
	const unsigned *link;
	unsigned slot;

	link = context;

	for (slot = 1; slot < SDWMODEL_PERIPHERALS; slot++) {
		if (waiting[*link][slot] == 0U)
			continue;

		/* The one before it has not been numbered yet: it does not attach. */
		if (model[*link].peripheral[slot - 1U].device_number == 0U)
			break;

		model[*link].peripheral[slot].present = 1;
		waiting[*link][slot] = 0;
	}
}

/* Attaches the peripherals of a link, the first at once and each of the others after the one before. */
static void
chain_attach(unsigned link, unsigned count, const uint8_t *const *ids)
{
	unsigned slot;

	for (slot = 0; slot < count; slot++) {
		sdwmodel_attach(&model[link], slot, ids[slot]);
		if (slot == 0U)
			continue;

		model[link].peripheral[slot].present = 0;
		waiting[link][slot] = 1;
	}

	sdwmodel_set_sleep_hook(&model[link], chain_sleep, &link_of[link]);
}

/* Builds the world of the first count links, started and with nothing attached. */
static void
world_init(unsigned count)
{
	struct sdw_bus_hooks hooks;
	unsigned link;

	fake_log_clear();
	memset(cdns, 0, sizeof(cdns));
	memset(waiting, 0, sizeof(waiting));
	memset(bus, 0, sizeof(bus));

	memset(&shape, 0, sizeof(shape));
	shape.rows = 50;
	shape.columns = 8;
	shape.frame_rate_hz = 48000;
	shape.mclk_hz = 19200000;
	shape.clock_hz = 19200000;

	hooks.trouble = hook_trouble;
	hooks.context = NULL;

	for (link = 0; link < count; link++) {
		sdwmodel_init(&model[link]);
		sdwmodel_cadence_init(&model[link], WINDOW);
		CHECK_EQ_INT(sdw_bus_init(&bus[link], &cdns[link], sdwmodel_io(&model[link]), WINDOW, &hooks), 0);
		bus[link].link = link;
		cdns[link].link = link;
		CHECK_EQ_INT(sdw_bus_start(&bus[link], &shape), 0);
	}
}

static void
world_free(unsigned count)
{
	unsigned link;

	for (link = 0; link < count; link++)
		sdwmodel_free(&model[link]);
}

/* Describes a peripheral the way the firmware does. */
static void
adr_set(struct sdw_adr *adr, unsigned link, unsigned version, unsigned unique,
	unsigned manufacturer, unsigned part, unsigned class_code)
{
	memset(adr, 0, sizeof(*adr));
	adr->link = link;
	adr->version = version;
	adr->unique = unique;
	adr->manufacturer = manufacturer;
	adr->part = part;
	adr->class_code = class_code;
}

/* The codec 01fa:4243 as the firmware lists it, with a unique number. */
static void
codec_adr(struct sdw_adr *adr, unsigned link, unsigned unique)
{
	adr_set(adr, link, 3, unique, 0x01FA, 0x4243, 1);
}

/*
 * The comparison of an identity with a listed one: the version is never
 * compared, the unique number only when asked, and the manufacturer, the part
 * and the class always.
 */
static void
test_devid_match(void)
{
	struct sdw_adr adr;
	struct sdw_devid id;
	unsigned unique_matters;

	codec_adr(&adr, 0, 0);
	memset(&id, 0, sizeof(id));
	id.version = 3;
	id.unique = 0;
	id.manufacturer = 0x01FA;
	id.part = 0x4243;
	id.class_code = 1;

	for (unique_matters = 0; unique_matters < 2; unique_matters++) {
		CHECK_EQ_INT(sdw_devid_match(&adr, &id, unique_matters), 0);

		/* A newer revision of the part is the same part. */
		id.version = 4;
		CHECK_EQ_INT(sdw_devid_match(&adr, &id, unique_matters), 0);
		id.version = 3;

		/* The manufacturer, the part and the class tell the part. */
		id.manufacturer = 0x01FB;
		CHECK_EQ_INT(sdw_devid_match(&adr, &id, unique_matters), ENODEV);
		id.manufacturer = 0x01FA;
		id.part = 0x4244;
		CHECK_EQ_INT(sdw_devid_match(&adr, &id, unique_matters), ENODEV);
		id.part = 0x4243;
		id.class_code = 2;
		CHECK_EQ_INT(sdw_devid_match(&adr, &id, unique_matters), ENODEV);
		id.class_code = 1;
	}

	/* The unique number counts only when two of the part are listed. */
	id.unique = 1;
	CHECK_EQ_INT(sdw_devid_match(&adr, &id, 0), 0);
	CHECK_EQ_INT(sdw_devid_match(&adr, &id, 1), ENODEV);
	CHECK_EQ_INT(sdw_devid_match(NULL, &id, 0), EINVAL);
	CHECK_EQ_INT(sdw_devid_match(&adr, NULL, 0), EINVAL);
	CHECK_EQ_U32(fake_failures(), 0);
}

/* Two links, each with its codec: each bus numbers its own codec 1, and the log names the link. */
static void
test_two_links(void)
{
	struct sdw_adr adr;
	unsigned dev_num;
	unsigned found;
	unsigned link;

	world_init(2);
	for (link = 0; link < 2; link++)
		sdwmodel_attach(&model[link], 0, codec_id);

	for (link = 0; link < 2; link++) {
		codec_adr(&adr, link, 0);
		dev_num = 0;
		found = 0;
		CHECK_EQ_INT(sdw_bus_dev_props(&bus[link], 1, SDW_PR_INT1_IMPL_DEF), 0);
		CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[link], &adr, 1, SDW_ENUM_NUMBER_UNKNOWN, 0x2U,
						   2000, NULL, &dev_num, &found), 0);
		CHECK_EQ_INT(dev_num, 1);
		CHECK_EQ_U32(found, 0x2U);

		/* Only this link's manager saw the commands. */
		CHECK_EQ_INT(sdwmodel_command_count(&model[link]), 13);
		CHECK_EQ_INT(model[link].peripheral[0].device_number, 1);
		CHECK_EQ_INT(bus[link].dev[1].state, SDW_DEV_INITIALIZED);
	}

	/* The two buses are separate things. */
	CHECK(&bus[0].lock != &bus[1].lock);
	CHECK_EQ_INT(fake_log_count("sdw: link 0 up"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: link 1 up"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: dev1 attached id 01fa:4243 version 3 unique 0 class 1 gen 1"), 2);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(2);
}

/* A peripheral the firmware does not list is numbered from the top and left alone. */
static void
test_stranger(void)
{
	const uint8_t *ids[2];
	struct sdw_adr adr;
	unsigned dev_num;
	unsigned found;

	world_init(1);

	/* The stranger attaches first, then the codec. */
	ids[0] = stranger_id;
	ids[1] = codec_id;
	chain_attach(0, 2, ids);
	codec_adr(&adr, 0, 0);
	dev_num = 0;
	found = 0;
	CHECK_EQ_INT(sdw_bus_dev_props(&bus[0], 1, SDW_PR_INT1_IMPL_DEF), 0);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], &adr, 1, SDW_ENUM_NUMBER_UNKNOWN, 0x2U,
					   2000, NULL, &dev_num, &found), 0);

	/* The codec has number 1 and is initialised; the stranger has 11 and nothing else was written. */
	CHECK_EQ_INT(dev_num, 1);
	CHECK_EQ_U32(found, 0x2U);
	CHECK_EQ_INT(model[0].peripheral[1].device_number, 1);
	CHECK_EQ_INT(model[0].peripheral[0].device_number, 11);
	CHECK_EQ_INT(model[0].peripheral[0].writes, 1);
	CHECK_EQ_INT(bus[0].dev[11].state, SDW_DEV_NUMBERED);
	CHECK_EQ_INT(bus[0].dev[1].state, SDW_DEV_INITIALIZED);
	CHECK_EQ_INT(fake_log_count("sdw: link 0: peripheral 025d:0713 not in the firmware tables, numbered 11\n"), 1);
	CHECK_EQ_INT(fake_log_count("sdw: dev1 attached id 01fa:4243 version 3 unique 0 class 1 gen 1"), 1);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(1);

	/* Without the flag the stranger ends the enumeration and gets nothing. */
	world_init(1);
	chain_attach(0, 2, ids);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], &adr, 1, 0, 0x2U, 2000, NULL, &dev_num, &found), ENODEV);
	CHECK_EQ_INT(model[0].peripheral[0].device_number, 0);
	CHECK_EQ_INT(model[0].peripheral[0].writes, 0);
	CHECK_EQ_INT(fake_log_count("does not match"), 1);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(1);
}

/* Two of the same part are told apart by the unique number, whichever attaches first. */
static void
test_unique(void)
{
	const uint8_t *ids[2];
	struct sdw_adr adr[2];
	unsigned dev_num[2];
	unsigned found;

	world_init(1);

	/* The one with unique 1 attaches first, and is listed second. */
	ids[0] = codec_id_unique1;
	ids[1] = codec_id;
	chain_attach(0, 2, ids);
	codec_adr(&adr[0], 0, 0);
	codec_adr(&adr[1], 0, 1);
	dev_num[0] = 0;
	dev_num[1] = 0;
	found = 0;
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 2, SDW_ENUM_NUMBER_UNKNOWN, 0x6U,
					   2000, NULL, dev_num, &found), 0);
	CHECK_EQ_INT(dev_num[0], 1);
	CHECK_EQ_INT(dev_num[1], 2);
	CHECK_EQ_U32(found, 0x6U);
	CHECK_EQ_INT(model[0].peripheral[0].device_number, 2);
	CHECK_EQ_INT(model[0].peripheral[1].device_number, 1);
	CHECK_EQ_INT(bus[0].dev[1].state, SDW_DEV_INITIALIZED);
	CHECK_EQ_INT(bus[0].dev[2].state, SDW_DEV_INITIALIZED);
	CHECK_EQ_INT(fake_log_count("not in the firmware tables"), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(1);
}

/* A listed peripheral nobody waits for is numbered and not initialised. */
static void
test_not_waited(void)
{
	const uint8_t *ids[2];
	struct sdw_adr adr[2];
	unsigned dev_num[2];
	unsigned found;

	world_init(1);

	/* The listed peripheral nobody waits for attaches first, then the codec. */
	ids[0] = stranger_id;
	ids[1] = codec_id;
	chain_attach(0, 2, ids);
	codec_adr(&adr[0], 0, 0);
	adr_set(&adr[1], 0, 1, 0, 0x025D, 0x0713, 1);
	dev_num[0] = 0;
	dev_num[1] = 0;
	found = 0;

	/* Only the first is waited for: the second, listed at index 1, is number 2. */
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 2, 0, 0x2U, 2000, NULL, dev_num, &found), 0);
	CHECK_EQ_INT(dev_num[0], 1);
	CHECK_EQ_INT(dev_num[1], 2);
	CHECK_EQ_U32(found, 0x6U);
	CHECK_EQ_INT(model[0].peripheral[0].device_number, 2);
	CHECK_EQ_INT(model[0].peripheral[0].writes, 1);
	CHECK_EQ_INT(bus[0].dev[2].state, SDW_DEV_NUMBERED);
	CHECK_EQ_INT(bus[0].dev[1].state, SDW_DEV_INITIALIZED);
	CHECK_EQ_INT(fake_log_count("sdw: link 0: peripheral 025d:0713 has no driver, numbered 2\n"), 1);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(1);
}

/* The numbers above the listed ones run out: the enumeration ends with what it has. */
static void
test_numbers_run_out(void)
{
	const uint8_t *ids[4];
	struct sdw_adr adr[8];
	unsigned dev_num[8];
	unsigned found;
	unsigned index;

	world_init(1);

	/* Eight listed peripherals, none attached: numbers 9, 10 and 11 are free for strangers. */
	for (index = 0; index < 8; index++) {
		adr_set(&adr[index], 0, 3, 0, 0x0100U + index, 0x0001U, 1);
		dev_num[index] = 0;
	}
	for (index = 0; index < 4; index++)
		ids[index] = stranger_id;
	chain_attach(0, 4, ids);

	found = 0xFFU;
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 8, SDW_ENUM_NUMBER_UNKNOWN, 0x2U,
					   500, NULL, dev_num, &found), 0);

	/* Three strangers are numbered 11, 10 and 9 in the order they attach; the fourth keeps 0. */
	CHECK_EQ_U32(found, 0);
	CHECK_EQ_INT(model[0].peripheral[0].device_number, 11);
	CHECK_EQ_INT(model[0].peripheral[1].device_number, 10);
	CHECK_EQ_INT(model[0].peripheral[2].device_number, 9);
	CHECK_EQ_INT(model[0].peripheral[3].device_number, 0);
	CHECK_EQ_INT(fake_log_count("not in the firmware tables"), 3);
	CHECK_EQ_INT(fake_log_count("sdw: link 0: no device number left for peripheral 025d:0713\n"), 1);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(1);
}

/* One of two codecs does not come: the other is numbered and the miss is told by found_mask. */
static void
test_partial(void)
{
	struct sdw_adr adr[2];
	unsigned dev_num[2];
	unsigned found;

	world_init(1);
	sdwmodel_attach(&model[0], 0, codec_id);
	codec_adr(&adr[0], 0, 0);
	codec_adr(&adr[1], 0, 1);
	dev_num[0] = 0;
	dev_num[1] = 0;
	found = 0;
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 2, 0, 0x6U, 300, NULL, dev_num, &found), 0);
	CHECK_EQ_U32(found, 0x2U);
	CHECK_EQ_INT(dev_num[0], 1);
	CHECK_EQ_INT(dev_num[1], 0);
	CHECK_EQ_INT(fake_log_count("sdw: no peripheral on link"), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(1);

	/* None comes: the wait ends in the error, and the log names the link. */
	world_init(2);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[1], adr, 2, 0, 0x6U, 300, NULL, dev_num, &found), ETIMEDOUT);
	CHECK_EQ_INT(fake_log_count("sdw: no peripheral on link 1\n"), 1);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(2);
}

/* A bad set or a bad mask is refused before anything is read. */
static void
test_arguments(void)
{
	struct sdw_adr adr[9];
	unsigned dev_num[9];
	unsigned found;

	world_init(1);
	sdwmodel_attach(&model[0], 0, codec_id);
	memset(adr, 0, sizeof(adr));
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 0, 0, 0x2U, 10, NULL, dev_num, &found), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 9, 0, 0x2U, 10, NULL, dev_num, &found), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 2, 0, 0, 10, NULL, dev_num, &found), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 2, 0, 0x1U, 10, NULL, dev_num, &found), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 2, 0, 0x8U, 10, NULL, dev_num, &found), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], NULL, 2, 0, 0x2U, 10, NULL, dev_num, &found), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 2, 0, 0x2U, 10, NULL, NULL, &found), EINVAL);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], adr, 2, 0, 0x2U, 10, NULL, dev_num, NULL), EINVAL);
	CHECK_EQ_INT(sdw_bus_dev_props(&bus[0], 0, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_dev_props(&bus[0], 12, 0), EINVAL);
	CHECK_EQ_INT(sdw_bus_dev_props(NULL, 1, 0), EINVAL);
	CHECK_EQ_INT(sdwmodel_command_count(&model[0]), 0);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(1);
}

/* The interrupt sources a driver asks for are the ones enabled, and the bus keeps them across a start. */
static void
test_props(void)
{
	struct sdw_adr adr;
	unsigned dev_num;
	unsigned found;

	world_init(1);
	sdwmodel_attach(&model[0], 0, codec_id);
	codec_adr(&adr, 0, 0);

	/* No extra source: the parity error (1) and the bus clash (2) only. */
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], &adr, 1, 0, 0x2U, 2000, NULL, &dev_num, &found), 0);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model[0], 0, 0x41), 0x03);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(1);

	/* An extra source is added to them, and a start does not forget it. */
	world_init(1);
	sdwmodel_attach(&model[0], 0, codec_id);
	CHECK_EQ_INT(sdw_bus_dev_props(&bus[0], 1, 0x80), 0);
	CHECK_EQ_INT(sdw_bus_start(&bus[0], &shape), 0);
	CHECK_EQ_INT(sdw_bus_enumerate_set(&bus[0], &adr, 1, 0, 0x2U, 2000, NULL, &dev_num, &found), 0);
	CHECK_EQ_U32(sdwmodel_peripheral_get_byte(&model[0], 0, 0x41), 0x83);
	CHECK_EQ_U32(fake_failures(), 0);
	world_free(1);
}

static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "devid-match", test_devid_match },
	{ "two-links", test_two_links },
	{ "stranger", test_stranger },
	{ "unique", test_unique },
	{ "not-waited", test_not_waited },
	{ "numbers-run-out", test_numbers_run_out },
	{ "partial", test_partial },
	{ "arguments", test_arguments },
	{ "props", test_props }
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
			fprintf(stderr, "t-bus-multi: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	return failed;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the adapters that serve the Cirrus codec and amplifier through
 * the seam of ace-fn.h, of the control bus the codec lends its amplifiers, of
 * the amplifier's bind through that bus and of the bag of vendor properties
 * read from the firmware's tables.
 *
 * The expected values are worked out by hand:
 *   - the real tables name the codec 01fa:4243 and, under a codec of
 *     manufacturer 01fa, the amplifier type 3556; the codec has two ports,
 *     port 5 for playback of two 16-bit channels carrying the headphone and
 *     the speaker and port 1 for capture carrying the headset and the
 *     machine's microphone;
 *   - the X9 fixture lists, under the peripheral on link 0, the function 1
 *     with 14 properties and the function 3 with 15, and the function 4 with
 *     none, so the bag holds 29 records; the amplifier list has two entries
 *     of type 0x3556 with chip select masks 0x100 and 0x80000000 and
 *     calibration indexes 0 and 1;
 *   - a property name of 64 or more characters, or a record past the bag's
 *     96, is counted as dropped, and a property that is not an integer is
 *     left out without being counted;
 *   - the speaker's level is twice the half-decibel step of the codec's
 *     table, which holds -229 at 0 percent, -200 at 1 percent, -100 at 10
 *     percent and never goes above 0;
 *   - an amplifier driven through the adapter makes exactly the register
 *     accesses of one driven by the direct calls the adapter stands for.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "acpimodel.h"
#include "ampmodel.h"
#include "check.h"
#include "fake-kern.h"
#include "sdwmodel.h"

#include "ace-regs.h"
#include "ace-internal.h"
#include "cs35l56-fn.h"
#include "cs42l43-fn.h"

#define WINDOW		0x30100U
#define PCI_ADR		0x001F0003U
#define AF03_PATH	"\\_SB_.PC00.HDAS.IDA_.SNDW.SWD6.AF03"

/* What the tests of the vendor properties look at: link 0's pool and its counters. */
struct bag_view {
	const struct ace_fn_prop *prop;
	unsigned count;
	unsigned dropped;
};

static struct {
	struct ace_acpi_config config;
	struct bag_view bag;
} storage;

/* Reads the firmware's tables and shows the pool of link 0. */
static int
bag_read(
	uint32_t pci_adr,
	struct bag_view *bag)
{
	int error;

	if (bag == NULL)
		return ace_acpi_read(pci_adr, NULL);

	error = ace_acpi_read(pci_adr, &storage.config);
	if (error != 0)
		return error;

	bag->prop = storage.config.links[0].prop;
	bag->count = storage.config.links[0].prop_count;
	bag->dropped = storage.config.links[0].prop_dropped;

	return 0;
}

/* The real tables serve the codec and the amplifier through the adapters. */
static void
test_tables(void)
{
	const struct ace_fn_codec_entry *codec_row;
	const struct ace_fn_amp_entry *amp_row;
	const struct ace_codec_ops *codec_ops;

	CHECK_EQ_INT(ace_fn_table_check(ace_fn_codecs, ace_fn_codec_count), 0);

	codec_row = ace_fn_codec_find(ace_fn_codecs, ace_fn_codec_count, 0x01FAU, 0x4243U);
	CHECK(codec_row != NULL);
	if (codec_row != NULL)
		CHECK(codec_row->ops == &cs42l43_fn_ops);

	amp_row = ace_fn_amp_find(ace_fn_amps, ace_fn_amp_count, 0x01FAU, 0x3556U);
	CHECK(amp_row != NULL);
	if (amp_row != NULL)
		CHECK(amp_row->ops == &cs35l56_fn_ops);

	/* The codec declares the two ports by hand: playback 5 and capture 1. */
	codec_ops = &cs42l43_fn_ops;
	CHECK(strcmp(codec_ops->name, "cs42l43") == 0);
	CHECK_EQ_INT(codec_ops->port_count, 2);
	if (codec_ops->port_count == 2U) {
		CHECK_EQ_INT(codec_ops->ports[0].number, 5);
		CHECK_EQ_INT(codec_ops->ports[0].capture, 0);
		CHECK_EQ_INT(codec_ops->ports[0].channels, 2);
		CHECK_EQ_INT(codec_ops->ports[0].bits, 16);
		CHECK_EQ_U32(codec_ops->ports[0].endpoints,
			     ACE_FN_ENDPOINT_HEADPHONE | ACE_FN_ENDPOINT_SPEAKER);
		CHECK_EQ_INT(codec_ops->ports[1].number, 1);
		CHECK_EQ_INT(codec_ops->ports[1].capture, 1);
		CHECK_EQ_U32(codec_ops->ports[1].endpoints,
			     ACE_FN_ENDPOINT_HEADSET_MIC | ACE_FN_ENDPOINT_INTERNAL_MIC);
	}
	CHECK_EQ_INT(codec_ops->has_jack, 1);
	CHECK_EQ_INT(codec_ops->internal_route, 1);
	CHECK_EQ_U32(codec_ops->int1_extra, SDW_PR_INT1_IMPL_DEF);
	CHECK(codec_ops->patch_path != NULL);
	if (codec_ops->patch_path != NULL)
		CHECK(strcmp(codec_ops->patch_path, "/lib/firmware/cs42l43.bin") == 0);
	CHECK_EQ_U32(codec_ops->patch_max, 0x100000U);
	CHECK(codec_ops->size >= sizeof(struct cs42l43));

	CHECK(strcmp(cs35l56_fn_ops.name, "cs35l56") == 0);
	CHECK(cs35l56_fn_ops.size >= sizeof(struct cs35l56));
}

/* Counts the records of one function in a bag. */
static unsigned
bag_function_count(
	const struct bag_view *bag,
	unsigned function_adr)
{
	unsigned index;
	unsigned total;

	total = 0;
	for (index = 0;
	     index < bag->count;
	     index++)
		if (bag->prop[index].function_adr == function_adr)
			total++;
	return total;
}

/* The bag of the X9 fixture holds the 29 records of its two functions. */
static void
test_bag_x9(void)
{
	struct bag_view *bag;
	struct ace_acpi_config config;
	uint64_t value;
	unsigned found;
	unsigned index;
	unsigned longest;
	unsigned length;

	bag = &storage.bag;
	acpimodel_load_x9();
	CHECK_EQ_INT(bag_read(PCI_ADR, bag), 0);
	CHECK_EQ_INT(bag->count, 29);
	CHECK_EQ_INT(bag->dropped, 0);
	CHECK_EQ_INT(bag_function_count(bag, 1U), 14);
	CHECK_EQ_INT(bag_function_count(bag, 3U), 15);
	CHECK_EQ_INT(bag_function_count(bag, 4U), 0);

	/* The first record is the speaker identifier of the first function. */
	CHECK(strcmp(bag->prop[0].key, "01fa-spk-id-val") == 0);
	CHECK_EQ_INT(bag->prop[0].function_adr, 1);
	CHECK_EQ_U64(bag->prop[0].value, 0);

	/* Every key is NUL terminated inside its field. */
	longest = 0;
	for (index = 0;
	     index < bag->count;
	     index++) {
		length = (unsigned)strlen(bag->prop[index].key);
		if (length > longest)
			longest = length;
	}
	CHECK(longest < ACE_FN_PROP_KEY_MAX);
	CHECK_EQ_INT(longest, strlen("01fa-sidecar-0-parallelize-sidecar-fw-download"));

	/* The values of the two amplifiers' records. */
	CHECK_EQ_INT(ace_fn_prop_find(bag->prop, bag->count, 1U, "01fa-sidecar-instances", 16U, &value, &found), 0);
	CHECK_EQ_INT(found, 1);
	CHECK_EQ_U64(value, 2);
	CHECK_EQ_INT(ace_fn_prop_find(bag->prop, bag->count, 1U, "01fa-sidecar-1-spi-ss-gpio-mask", 0xFFFFFFFFU,
				      &value, &found), 0);
	CHECK_EQ_INT(found, 1);
	CHECK_EQ_U64(value, 0x80000000U);
	CHECK_EQ_INT(ace_fn_prop_find(bag->prop, bag->count, 3U, "01fa-supported-jack-types-mask", 0xFFFFU,
				      &value, &found), 0);
	CHECK_EQ_INT(found, 1);
	CHECK_EQ_U64(value, 0xFA);
	CHECK_EQ_INT(ace_fn_prop_find(bag->prop, bag->count, 1U, "01fa-supported-jack-types-mask", 0xFFFFU,
				      &value, &found), 0);
	CHECK_EQ_INT(found, 0);

	/* The sidecar fields of the existing reader do not change. */
	memset(&config, 0, sizeof(config));
	CHECK_EQ_INT(ace_acpi_read(PCI_ADR, &config), 0);
}

/* Builds the text of one function's expansion package from a list of properties. */
static void
make_expansion(
	char *text,
	size_t size,
	const char *const *name,
	const char *const *value,
	unsigned count)
{
	size_t used;
	unsigned index;

	used = (size_t)snprintf(text, size, "Package [2] { Buffer [16] 14 D8 FF DA BA 6E 8C 4D 8A 91 BC 9B BF 4A A3 01, "
				"Package [%u] { ", count);
	for (index = 0;
	     index < count;
	     index++)
		used += (size_t)snprintf(text + used, size - used, "%sPackage [2] { String \"%s\", %s }",
					 index == 0U ? "" : ", ", name[index], value[index]);
	(void)snprintf(text + used, size - used, " } }");
}

/* Replaces the expansion package of the function 3 with the text. */
static void
replace_af03(
	const char *text)
{
	struct drv_acpi_node *node;
	struct drv_acpi_object *object;

	node = acpimodel_add_path(AF03_PATH, DRV_ACPI_TYPE_DEVICE);
	object = acpimodel_parse_object(text);
	CHECK(node != NULL);
	CHECK(object != NULL);
	if (node != NULL && object != NULL)
		CHECK_EQ_INT(acpimodel_replace_value(node, "EXT0", object), 0);
}

/* A name of 64 characters or more is dropped, a string is skipped, a name of 63 stays. */
static void
test_bag_limits(void)
{
	struct bag_view *bag;
	char name63[64];
	char name64[65];
	char text[1024];
	const char *names[4];
	const char *values[4];

	bag = &storage.bag;
	memset(name63, 'k', 63);
	name63[63] = '\0';
	memset(name64, 'k', 64);
	name64[64] = '\0';

	acpimodel_load_x9();
	names[0] = name63;
	values[0] = "Integer 0x5";
	names[1] = name64;
	values[1] = "Integer 0x6";
	names[2] = "text-prop";
	values[2] = "String \"abc\"";
	names[3] = "number-prop";
	values[3] = "Integer 0x7";
	make_expansion(text, sizeof(text), names, values, 4U);
	replace_af03(text);

	CHECK_EQ_INT(bag_read(PCI_ADR, bag), 0);

	/* The 14 records of the first function, the 63-character name and the number; one name is dropped. */
	CHECK_EQ_INT(bag->count, 16);
	CHECK_EQ_INT(bag->dropped, 1);
	CHECK_EQ_INT(strlen(bag->prop[14].key), 63);
	CHECK_EQ_U64(bag->prop[14].value, 5);
	CHECK(strcmp(bag->prop[15].key, "number-prop") == 0);
	CHECK_EQ_U64(bag->prop[15].value, 7);
	CHECK_EQ_INT(fake_log_count("properties overflow"), 1);
}

/* A bag keeps 96 records and says how many it dropped, once. */
static void
test_bag_overflow(void)
{
	struct bag_view *bag;
	static char text[16384];
	static char names_text[100][24];
	const char *names[100];
	const char *values[100];
	unsigned index;

	bag = &storage.bag;
	acpimodel_load_x9();
	for (index = 0;
	     index < 100U;
	     index++) {
		(void)snprintf(names_text[index], sizeof(names_text[index]), "prop-%u", index);
		names[index] = names_text[index];
		values[index] = "Integer 0x1";
	}
	make_expansion(text, sizeof(text), names, values, 100U);
	replace_af03(text);

	fake_log_clear();
	CHECK_EQ_INT(bag_read(PCI_ADR, bag), 0);

	/* 14 + 100 properties offered, 96 kept, 18 dropped. */
	CHECK_EQ_INT(bag->count, 96);
	CHECK_EQ_INT(bag->dropped, 18);
	CHECK_EQ_INT(fake_log_count("ace: ACPI vendor properties overflow, 18 dropped"), 1);

	/* A missing manager is an error; a missing controller too. */
	CHECK_EQ_INT(bag_read(0x001F0004U, bag), ENODEV);
	CHECK_EQ_INT(bag_read(PCI_ADR, NULL), EINVAL);
}

/* Builds the environment of a codec from a bag. */
static void
env_of(
	struct ace_fn_env *env,
	const struct bag_view *bag)
{
	memset(env, 0, sizeof(*env));
	env->link = 0;
	env->adr = 0x000030001FA42430ULL;
	env->props = bag != NULL ? bag->prop : NULL;
	env->prop_count = bag != NULL ? bag->count : 0U;
	env->ssid_vendor = 0x17AAU;
	env->ssid_device = 0x2310U;
}

/* The codec's driver reads the amplifier list from the bag. */
static void
test_codec_children(void)
{
	struct bag_view *bag;
	struct ace_fn_env env;
	struct ace_fn_child child[ACE_FN_CHILDREN_MAX];
	const struct ace_ctrl_bus *bus;
	void *priv;
	unsigned count;
	struct ace_fn_prop props[4];

	bag = &storage.bag;
	acpimodel_load_x9();
	CHECK_EQ_INT(bag_read(PCI_ADR, bag), 0);
	env_of(&env, bag);

	priv = calloc(1, cs42l43_fn_ops.size);
	CHECK(priv != NULL);
	if (priv == NULL)
		return;

	CHECK_EQ_INT(cs42l43_fn_ops.create(priv, &env), 0);
	memset(child, 0, sizeof(child));
	CHECK_EQ_INT(cs42l43_fn_ops.children(priv, child, ACE_FN_CHILDREN_MAX, &count), 0);
	CHECK_EQ_INT(count, 2);
	if (count == 2U) {
		CHECK_EQ_INT(child[0].number, 0);
		CHECK_EQ_U32(child[0].type, 0x3556U);
		CHECK_EQ_INT(child[0].select, 0);
		CHECK_EQ_U32(child[0].select_mask, 0x100U);
		CHECK_EQ_INT(child[0].cal_valid, 1);
		CHECK_EQ_INT(child[0].cal_index, 0);
		CHECK_EQ_INT(child[1].number, 1);
		CHECK_EQ_U32(child[1].type, 0x3556U);
		CHECK_EQ_INT(child[1].select, 1);
		CHECK_EQ_U32(child[1].select_mask, 0x80000000U);
		CHECK_EQ_INT(child[1].cal_valid, 1);
		CHECK_EQ_INT(child[1].cal_index, 1);
	}

	/* The room the caller has limits the list. */
	CHECK_EQ_INT(cs42l43_fn_ops.children(priv, child, 1U, &count), 0);
	CHECK_EQ_INT(count, 1);

	/* The bus the amplifiers get has all its hooks. */
	bus = cs42l43_fn_ops.child_bus(priv);
	CHECK(bus != NULL);
	if (bus != NULL) {
		CHECK(bus->lock != NULL);
		CHECK(bus->trylock != NULL);
		CHECK(bus->unlock != NULL);
		CHECK(bus->transfer != NULL);
		CHECK(bus->io != NULL);
		CHECK(bus->context != NULL);
	}

	/* No property at all lists no amplifier. */
	env_of(&env, NULL);
	CHECK_EQ_INT(cs42l43_fn_ops.create(priv, &env), 0);
	CHECK_EQ_INT(cs42l43_fn_ops.children(priv, child, ACE_FN_CHILDREN_MAX, &count), 0);
	CHECK_EQ_INT(count, 0);

	/* Five amplifiers are more than a codec can have. */
	memset(props, 0, sizeof(props));
	props[0].function_adr = 1;
	(void)snprintf(props[0].key, sizeof(props[0].key), "01fa-sidecar-instances");
	props[0].value = 5;
	env.props = props;
	env.prop_count = 1;
	CHECK_EQ_INT(cs42l43_fn_ops.create(priv, &env), EINVAL);

	/* A speaker identifier past 32 bits is refused. */
	props[0].value = 0;
	props[0].function_adr = 1;
	(void)snprintf(props[0].key, sizeof(props[0].key), "01fa-spk-id-val");
	props[0].value = 0x100000000ULL;
	CHECK_EQ_INT(cs42l43_fn_ops.create(priv, &env), EINVAL);

	free(priv);
}

/* Initialising the master with no amplifier says so and fails. */
static void
test_codec_children_init_none(void)
{
	void *priv;

	priv = calloc(1, cs42l43_fn_ops.size);
	CHECK(priv != NULL);
	if (priv == NULL)
		return;
	fake_log_clear();
	CHECK_EQ_INT(cs42l43_fn_ops.children_init(priv, 0U), ENOENT);
	CHECK_EQ_INT(fake_log_count("cs35l56: no amplifier is listed"), 1);
	free(priv);
}

/* The speaker's level is twice the half-decibel step of the codec's table. */
static void
test_speaker_level(void)
{
	unsigned percent;
	int level;
	int previous;

	CHECK_EQ_INT(cs42l43_fn_ops.speaker_level(0U, &level), 0);
	CHECK_EQ_INT(level, -458);
	CHECK_EQ_INT(cs42l43_fn_ops.speaker_level(1U, &level), 0);
	CHECK_EQ_INT(level, -400);
	CHECK_EQ_INT(cs42l43_fn_ops.speaker_level(10U, &level), 0);
	CHECK_EQ_INT(level, -200);
	CHECK_EQ_INT(cs42l43_fn_ops.speaker_level(100U, &level), 0);
	CHECK_EQ_INT(level, 0);
	CHECK_EQ_INT(cs42l43_fn_ops.speaker_level(101U, &level), EINVAL);

	previous = -1000;
	for (percent = 0;
	     percent <= 100U;
	     percent++) {
		CHECK_EQ_INT(cs42l43_fn_ops.speaker_level(percent, &level), 0);
		CHECK(level >= previous);
		CHECK(level <= 0);
		CHECK_EQ_INT(level % 2, 0);
		previous = level;
	}
}

/* ---- The amplifier through the adapter against the direct calls. ---- */

static const uint8_t codec_id[6] = { 0x30, 0x01, 0xFA, 0x42, 0x43, 0x01 };

static struct sdwmodel model;
static struct sdw_cdns cdns;
static struct sdw_bus bus;
static struct cs42l43 codec;
static struct ampspi spi;
static struct cs35l56 amp;
static struct mutex amp_mutex;
static struct ace_ctrl_bus ctrl_bus;
static struct ace_fn_env fn_env;

static struct ampspi_access saved[AMPSPI_ACCESSES_MAX];
static unsigned saved_count;

static void
hook_trouble(
	void *context,
	unsigned dev_num)
{
	(void)context;
	(void)dev_num;
}

/* An amplifier that is awake and has booted, whose firmware is missing before its reset. */
static struct ampspi_amp_config
amp_config(void)
{
	struct ampspi_amp_config config;

	memset(&config, 0, sizeof(config));
	config.devid = 0x00035A56U;
	config.revid = 0x000000B2U;
	config.otpid = 0x00000005U;
	config.protection_before = 0x00000001U;
	config.fw_ver_after = 0x00030404U;
	config.halo_before = 5;
	config.halo_after = 3;
	config.mbox_delay_us = 20000;
	config.boot_delay_us = 60000;
	return config;
}

/* Builds the bus, the codec and the model of one amplifier; the chip select is 1. */
static void
world(void)
{
	struct sdw_bus_hooks hooks;
	struct sdw_bus_shape shape;
	struct sdw_adr expected;
	struct ampspi_amp_config config;
	unsigned dev_num;

	fake_log_clear();
	memset(&cdns, 0, sizeof(cdns));
	memset(&bus, 0, sizeof(bus));
	memset(&codec, 0, sizeof(codec));
	memset(&amp, 0, sizeof(amp));
	memset(&amp_mutex, 0, sizeof(amp_mutex));
	sdwmodel_init(&model);
	sdwmodel_cadence_init(&model, WINDOW);
	sdwmodel_attach(&model, 0, codec_id);

	hooks.trouble = hook_trouble;
	hooks.context = NULL;
	CHECK_EQ_INT(sdw_bus_init(&bus, &cdns, sdwmodel_io(&model), WINDOW, &hooks), 0);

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
	cs42l43_bind(&codec, &bus, dev_num);
	(void)mutex_init(&amp_mutex, LOCK_RANK_DEVICE, "amp_mutex");

	config = amp_config();
	ampspi_init(&spi, &model, 0);
	spi.lock = &codec.spi_mutex;
	ampspi_amp_setup(&spi, 1, &config);
	CHECK_EQ_INT(cs42l43_spi_init(&codec), 0);

	ctrl_bus = cs42l43_spi_ctrl_bus;
	ctrl_bus.context = &codec;
	memset(&fn_env, 0, sizeof(fn_env));
	fn_env.ssid_vendor = 0x17AAU;
	fn_env.ssid_device = 0x2310U;
}

static void
world_free(void)
{
	sdwmodel_set_sleep_hook(&model, NULL, NULL);
	sdwmodel_free(&model);
}

/*
 * Runs the whole life of the amplifier on chip select 1, from the bind to the
 * suspend, through the adapter or through the direct calls, with the lock the
 * controller holds around each step, and records every register access.
 *
 * The direct calls are the ones the adapter stands for: the bind, the
 * identification and the reset, the start and the application of no files, the
 * check of the identity, the level and play, the check, a pause, a second play
 * and the quick pause, and the suspend.
 */
static void
life(
	int through_adapter,
	unsigned *ready_out,
	int *events_out)
{
	struct cs35l56_fw_state fw_state;
	struct cs35l56_identity identity;
	struct ace_fn_child child;
	enum cs35l56_state before;
	void *priv;
	uint32_t events;
	unsigned ready;
	int error;

	world();
	ready = 0;
	events = 0;
	priv = NULL;

	if (through_adapter != 0) {
		priv = calloc(1, cs35l56_fn_ops.size);
		CHECK(priv != NULL);
		if (priv == NULL) {
			world_free();
			return;
		}
		memset(&child, 0, sizeof(child));
		child.number = 1;
		child.type = 0x3556U;
		child.select = 1;
		child.select_mask = 0x80000000U;
		cs35l56_fn_ops.bind(priv, &ctrl_bus, &child, &amp_mutex);
	} else {
		cs35l56_bind(&amp, &codec, 1, 1, &amp_mutex);
	}

	/* The probe reads the identity and resets the amplifier. */
	mutex_lock(&amp_mutex);
	if (through_adapter != 0) {
		CHECK_EQ_INT(cs35l56_fn_ops.probe(priv), 0);
	} else {
		CHECK_EQ_INT(cs35l56_identify(&amp, &identity), 0);
		CHECK_EQ_INT(cs35l56_probe_reset(&amp, &identity), 0);
	}

	/* The start runs the amplifier's firmware, here with no file. */
	if (through_adapter != 0) {
		CHECK_EQ_INT(cs35l56_fn_ops.start(priv, &fn_env, NULL, 0U, NULL, &ready), 0);
	} else {
		error = cs35l56_start(&amp, &fw_state, NULL);
		CHECK_EQ_INT(error, 0);
		error = cs35l56_fw_apply(&amp, NULL, NULL, NULL, NULL);
		CHECK_EQ_INT(error, 0);
		ready = amp.state == CS35L56_READY ? 1U : 0U;
	}
	mutex_unlock(&amp_mutex);

	/* Verification, play at the level -8, the check, the level and pauses. */
	mutex_lock(&amp_mutex);
	if (through_adapter != 0) {
		CHECK_EQ_INT(cs35l56_fn_ops.verify(priv), 0);
		CHECK_EQ_INT(cs35l56_fn_ops.play(priv, -8), 0);
		CHECK_EQ_INT(cs35l56_fn_ops.check(priv, &events), 0);
		CHECK_EQ_INT(cs35l56_fn_ops.volume_set(priv, -12), 0);
		CHECK_EQ_INT(cs35l56_fn_ops.pause(priv, 0), 0);
		CHECK_EQ_INT(cs35l56_fn_ops.play(priv, -4), 0);
		CHECK_EQ_INT(cs35l56_fn_ops.pause(priv, 1), 0);
		CHECK_EQ_INT(cs35l56_fn_ops.suspend(priv), 0);
	} else {
		before = amp.state;
		CHECK_EQ_INT(cs35l56_identify(&amp, &identity), 0);
		amp.state = before;
		CHECK_EQ_INT(cs35l56_volume_set(&amp, -8), 0);
		CHECK_EQ_INT(cs35l56_play(&amp), 0);
		CHECK_EQ_INT(cs35l56_check(&amp, &events), 0);
		CHECK_EQ_INT(cs35l56_volume_set(&amp, -12), 0);
		CHECK_EQ_INT(cs35l56_pause(&amp), 0);
		CHECK_EQ_INT(cs35l56_volume_set(&amp, -4), 0);
		CHECK_EQ_INT(cs35l56_play(&amp), 0);
		CHECK_EQ_INT(cs35l56_shutdown(&amp), 0);
		CHECK_EQ_INT(cs35l56_suspend(&amp), 0);
	}
	mutex_unlock(&amp_mutex);

	*ready_out = ready;
	*events_out = (int)events;
	free(priv);
}

/* Copies the accesses of the model that just ran. */
static void
save_accesses(void)
{
	saved_count = spi.access_count;
	if (saved_count > AMPSPI_ACCESSES_MAX)
		saved_count = AMPSPI_ACCESSES_MAX;
	memcpy(saved, spi.accesses, saved_count * sizeof(saved[0]));
}

/* Through the adapter an amplifier makes the register accesses of the direct calls. */
static void
test_amp_parity(void)
{
	unsigned ready_direct;
	unsigned ready_adapter;
	int events_direct;
	int events_adapter;
	unsigned index;

	life(0, &ready_direct, &events_direct);
	save_accesses();
	CHECK(saved_count > 0U);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 acpi type"), 0);
	world_free();

	life(1, &ready_adapter, &events_adapter);
	CHECK_EQ_INT(ready_direct, 1);
	CHECK_EQ_INT(ready_adapter, ready_direct);
	CHECK_EQ_INT(events_adapter, events_direct);
	CHECK_EQ_INT(spi.access_count, saved_count);
	for (index = 0;
	     index < saved_count && index < spi.access_count;
	     index++) {
		if (saved[index].amp != spi.accesses[index].amp ||
		    saved[index].write != spi.accesses[index].write ||
		    saved[index].address != spi.accesses[index].address ||
		    saved[index].value != spi.accesses[index].value) {
			fake_fail(__FILE__, __LINE__, "access %u differs: %u %u %#x %#x against %u %u %#x %#x",
				  index, saved[index].amp, saved[index].write, (unsigned)saved[index].address,
				  (unsigned)saved[index].value, spi.accesses[index].amp, spi.accesses[index].write,
				  (unsigned)spi.accesses[index].address, (unsigned)spi.accesses[index].value);
			break;
		}
	}

	/* The adapter's logs, worked out from its rules: one line each. */
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 acpi type 0x3556 spi mask 0x80000000"), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 uid "), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 firmware reinit file none"), 1);
	CHECK_EQ_INT(fake_log_count("probe failed"), 0);
	CHECK_EQ_INT(fake_log_count("lost its firmware"), 0);
	world_free();
}

/* The amplifier's bind through a bus keeps the bus, not a codec. */
static void
test_bind_ctrl(void)
{
	struct cs35l56 odd;
	struct mutex lock;

	world();
	memset(&odd, 0, sizeof(odd));
	(void)mutex_init(&lock, LOCK_RANK_DEVICE, "lock");
	cs35l56_bind_ctrl(&odd, &ctrl_bus, 1, 1, &lock);
	CHECK(odd.codec == NULL);
	CHECK(odd.ctrl == &ctrl_bus);
	CHECK(odd.ctrl_ctx == &codec);
	CHECK(odd.amp_mutex == &lock);

	cs35l56_bind(&odd, &codec, 0, 0, &lock);
	CHECK(odd.codec == &codec);
	CHECK(odd.ctrl != NULL);
	CHECK(odd.ctrl_ctx == &codec);
	world_free();
}

/* The amplifier's operations that need the amplifier ready refuse before it is. */
static void
test_amp_not_ready(void)
{
	struct ace_fn_child child;
	void *priv;
	uint32_t events;

	world();
	priv = calloc(1, cs35l56_fn_ops.size);
	CHECK(priv != NULL);
	if (priv == NULL) {
		world_free();
		return;
	}
	memset(&child, 0, sizeof(child));
	child.number = 1;
	child.type = 0x3556U;
	child.select = 1;
	cs35l56_fn_ops.bind(priv, &ctrl_bus, &child, &amp_mutex);

	/* Not started: play is refused, and a check reports no event. */
	mutex_lock(&amp_mutex);
	CHECK_EQ_INT(cs35l56_fn_ops.play(priv, 0), EAGAIN);
	events = 7;
	CHECK_EQ_INT(cs35l56_fn_ops.check(priv, &events), 0);
	CHECK_EQ_U32(events, 0);
	CHECK_EQ_INT(cs35l56_fn_ops.pause(priv, 0), 0);
	cs35l56_fn_ops.give_up(priv);
	CHECK_EQ_INT(cs35l56_fn_ops.play(priv, 0), EAGAIN);
	mutex_unlock(&amp_mutex);

	free(priv);
	world_free();
}

/*
 * Starts the amplifier on chip select 1 through the adapter with the given
 * subsystem and the files already registered, and leaves the log for the
 * caller; the model holds the amplifier as the parity test does.
 */
static void
start_with_files(
	unsigned *ready)
{
	struct ace_fn_child child;
	void *priv;

	world();
	priv = calloc(1, cs35l56_fn_ops.size);
	CHECK(priv != NULL);
	if (priv == NULL)
		return;
	memset(&child, 0, sizeof(child));
	child.number = 1;
	child.type = 0x3556U;
	child.select = 1;
	child.select_mask = 0x80000000U;
	cs35l56_fn_ops.bind(priv, &ctrl_bus, &child, &amp_mutex);
	mutex_lock(&amp_mutex);
	CHECK_EQ_INT(cs35l56_fn_ops.probe(priv), 0);
	CHECK_EQ_INT(cs35l56_fn_ops.start(priv, &fn_env, NULL, 0U, NULL, ready), 0);
	mutex_unlock(&amp_mutex);
	free(priv);
}

/*
 * The amplifier's files are named from the machine's subsystem, the
 * revision, the version of the running firmware and the amplifier's side, and
 * a program image found with the side needs the tuning with it.
 *
 * The key is the one a hand reading of the amplifier's rules gives: subsystem
 * 0x17AA2310, revision 0xB2, not secured, reinit because the firmware runs
 * after the reset, version 0x30404, no speaker identifier (none was given),
 * side 1.
 */
static void
test_amp_files(void)
{
	struct cs35l56_fw_key key;
	char names[4][ACE_FW_NAME_MAX];
	char line[ACE_FW_NAME_MAX + 64];
	unsigned count;
	unsigned ready;
	static const unsigned char data[4] = { 1, 2, 3, 4 };

	memset(&key, 0, sizeof(key));
	key.ssid = 0x17AA2310U;
	key.rev = 0xB2U;
	key.secured = 0;
	key.reinit = 1;
	key.fw_version = 0x30404U;
	key.speaker_id = -1;
	key.side = 1;
	CHECK_EQ_INT(ace_fw_cs35l56_names(&key, names, 4U, &count), 0);
	CHECK_EQ_INT(count, 4);

	/* A program image with the side and no tuning with it: neither is used. */
	fake_firmware_clear();
	fake_firmware_add(names[0], data, sizeof(data));
	fake_firmware_add(names[3], data, sizeof(data));
	start_with_files(&ready);
	(void)snprintf(line, sizeof(line), "cs35l56: amp 1 tuning for %s is missing", names[0]);
	CHECK_EQ_INT(fake_log_count(line), 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 1 firmware reinit file none"), 1);
	world_free();

	/* A program image without the side takes the tuning without the side too. */
	fake_log_clear();
	fake_firmware_clear();
	fake_firmware_add(names[1], data, sizeof(data));
	fake_firmware_add(names[3], data, sizeof(data));
	start_with_files(&ready);
	(void)snprintf(line, sizeof(line), "cs35l56: amp 1 firmware reinit file %s", names[1]);
	CHECK_EQ_INT(fake_log_count(line), 1);
	(void)snprintf(line, sizeof(line), "cs35l56: amp 1 firmware reinit file %s", names[3]);
	CHECK_EQ_INT(fake_log_count(line), 1);
	CHECK_EQ_INT(fake_log_count("tuning for"), 0);
	world_free();
	fake_firmware_clear();
}

static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "tables", test_tables },
	{ "bag-x9", test_bag_x9 },
	{ "bag-limits", test_bag_limits },
	{ "bag-overflow", test_bag_overflow },
	{ "codec-children", test_codec_children },
	{ "codec-children-init-none", test_codec_children_init_none },
	{ "speaker-level", test_speaker_level },
	{ "bind-ctrl", test_bind_ctrl },
	{ "amp-parity", test_amp_parity },
	{ "amp-files", test_amp_files },
	{ "amp-not-ready", test_amp_not_ready }
};

int
main(void)
{
	unsigned index;
	int failed;

	failed = 0;
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
		fake_kern_reset();
		acpimodel_reset();
		cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-fn-cirrus: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	if (failed == 0)
		printf("t-fn-cirrus: all passed\n");
	return failed;
}

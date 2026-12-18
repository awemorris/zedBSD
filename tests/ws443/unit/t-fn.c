/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test of the codec and amplifier tables' lookups, of the vendor
 * property lookup and of the check of a codec table.
 *
 * The expected values are worked out by hand from the rules in ace-fn.h: a
 * lookup answers the first row that names both values; a property lookup
 * answers the first record of the function with exactly the key and refuses a
 * value above the maximum; the table check refuses two rows for one codec and,
 * for a row with operations, any port number outside 1 to 14, a repeated port
 * number, a channel count outside 1 to 32, a width outside 1 to 32, an empty
 * endpoint set, an endpoint of the other direction or an unknown bit (the
 * playback endpoints are 0x01 and 0x02, the capture endpoints 0x04 and 0x08)
 * and an endpoint offered by two ports.  The real tables hold the codec
 * 01fa:4243 and, under a codec of manufacturer 01fa, the amplifier type 3556.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/errno.h>

#include "ace-fn.h"

#include "check.h"
#include "fake-kern.h"

/* The ops of a codec with the two ports a typical codec has. */
static const struct ace_fn_port good_ports[] = {
	{ 5U, 0U, 2U, 16U, ACE_FN_ENDPOINT_HEADPHONE | ACE_FN_ENDPOINT_SPEAKER },
	{ 1U, 1U, 2U, 16U, ACE_FN_ENDPOINT_HEADSET_MIC | ACE_FN_ENDPOINT_INTERNAL_MIC }
};

/* Makes the operations of a codec with the given ports and no hooks. */
static void
make_ops(
	struct ace_codec_ops *ops,
	const struct ace_fn_port *ports,
	unsigned port_count)
{
	memset(ops, 0, sizeof(*ops));
	ops->name = "test";
	ops->ports = ports;
	ops->port_count = port_count;
}

/* Checks a one-row table whose operations carry the given ports. */
static int
check_ports(
	const struct ace_fn_port *ports,
	unsigned port_count)
{
	struct ace_codec_ops ops;
	struct ace_fn_codec_entry row;

	make_ops(&ops, ports, port_count);
	row.mfg = 0x0001U;
	row.part = 0x0002U;
	row.ops = &ops;
	return ace_fn_table_check(&row, 1U);
}

/* The real codec table names 01fa:4243 and nothing near it. */
static void
test_codec_find_real(void)
{
	const struct ace_fn_codec_entry *row;

	row = ace_fn_codec_find(ace_fn_codecs, ace_fn_codec_count, 0x01FAU, 0x4243U);
	CHECK(row != NULL);
	if (row != NULL) {
		CHECK_EQ_U32(row->mfg, 0x01FAU);
		CHECK_EQ_U32(row->part, 0x4243U);
	}
	CHECK(ace_fn_codec_find(ace_fn_codecs, ace_fn_codec_count, 0x01FAU, 0x4244U) == NULL);
	CHECK(ace_fn_codec_find(ace_fn_codecs, ace_fn_codec_count, 0x01FBU, 0x4243U) == NULL);
	CHECK(ace_fn_codec_find(ace_fn_codecs, ace_fn_codec_count, 0x0000U, 0x0000U) == NULL);
	CHECK(ace_fn_codec_find(ace_fn_codecs, ace_fn_codec_count, 0x4243U, 0x01FAU) == NULL);
}

/* A synthetic table: the first matching row wins, an empty table matches nothing. */
static void
test_codec_find_synthetic(void)
{
	static const struct ace_fn_codec_entry table[] = {
		{ 0x0010U, 0x0001U, NULL },
		{ 0x0010U, 0x0002U, NULL },
		{ 0x0020U, 0x0001U, NULL },
		{ 0x0010U, 0x0001U, NULL }
	};
	const struct ace_fn_codec_entry *row;

	row = ace_fn_codec_find(table, 4U, 0x0010U, 0x0001U);
	CHECK(row == &table[0]);
	row = ace_fn_codec_find(table, 4U, 0x0010U, 0x0002U);
	CHECK(row == &table[1]);
	row = ace_fn_codec_find(table, 4U, 0x0020U, 0x0001U);
	CHECK(row == &table[2]);
	CHECK(ace_fn_codec_find(table, 4U, 0x0020U, 0x0002U) == NULL);

	/* Only the first count rows are looked at. */
	CHECK(ace_fn_codec_find(table, 2U, 0x0020U, 0x0001U) == NULL);
	CHECK(ace_fn_codec_find(table, 0U, 0x0010U, 0x0001U) == NULL);
	CHECK(ace_fn_codec_find(NULL, 0U, 0x0010U, 0x0001U) == NULL);
	CHECK(ace_fn_codec_find(NULL, 3U, 0x0010U, 0x0001U) == NULL);
}

/* The real amplifier table names type 3556 under manufacturer 01fa. */
static void
test_amp_find(void)
{
	static const struct ace_fn_amp_entry table[] = {
		{ 0x0010U, 0x00000001U, NULL },
		{ 0x0020U, 0x00000001U, NULL },
		{ 0x0010U, 0x00000001U, NULL }
	};
	const struct ace_fn_amp_entry *row;

	row = ace_fn_amp_find(ace_fn_amps, ace_fn_amp_count, 0x01FAU, 0x3556U);
	CHECK(row != NULL);
	if (row != NULL) {
		CHECK_EQ_U32(row->parent_mfg, 0x01FAU);
		CHECK_EQ_U32(row->type, 0x3556U);
	}
	CHECK(ace_fn_amp_find(ace_fn_amps, ace_fn_amp_count, 0x01FAU, 0x3557U) == NULL);
	CHECK(ace_fn_amp_find(ace_fn_amps, ace_fn_amp_count, 0x01FBU, 0x3556U) == NULL);
	CHECK(ace_fn_amp_find(ace_fn_amps, ace_fn_amp_count, 0x01FAU, 0x00013556U) == NULL);

	/* The first matching row wins; the parent matters. */
	CHECK(ace_fn_amp_find(table, 3U, 0x0010U, 1U) == &table[0]);
	CHECK(ace_fn_amp_find(table, 3U, 0x0020U, 1U) == &table[1]);
	CHECK(ace_fn_amp_find(table, 3U, 0x0030U, 1U) == NULL);
	CHECK(ace_fn_amp_find(table, 0U, 0x0010U, 1U) == NULL);
	CHECK(ace_fn_amp_find(NULL, 0U, 0x0010U, 1U) == NULL);
}

/* A property is found by function and exact key; its value is range checked. */
static void
test_prop_find(void)
{
	struct ace_fn_prop props[5];
	uint64_t value;
	unsigned found;
	char long_key[ACE_FN_PROP_KEY_MAX + 8U];

	memset(props, 0, sizeof(props));
	props[0].function_adr = 1U;
	strcpy(props[0].key, "alpha");
	props[0].value = 7U;
	props[1].function_adr = 3U;
	strcpy(props[1].key, "alpha");
	props[1].value = 9U;
	props[2].function_adr = 3U;
	strcpy(props[2].key, "alphabet");
	props[2].value = 100U;
	props[3].function_adr = 3U;
	strcpy(props[3].key, "alpha");
	props[3].value = 11U;
	props[4].function_adr = 3U;
	strcpy(props[4].key, "big");
	props[4].value = 0x100000000ULL;

	/* The function selects the record. */
	value = 55U;
	found = 9U;
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 1U, "alpha", 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 1U);
	CHECK_EQ_U32(value, 7U);

	/* The first record of function 3 wins over the later duplicate. */
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, "alpha", 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 1U);
	CHECK_EQ_U32(value, 9U);

	/* The key must match exactly, not as a prefix either way. */
	value = 55U;
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, "alph", 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 0U);
	CHECK_EQ_U32(value, 55U);
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, "alphabets", 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 0U);
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, "alphabet", 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 1U);
	CHECK_EQ_U32(value, 100U);
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, "", 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 0U);

	/* A function with no record, and an empty array, are not errors. */
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 2U, "alpha", 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 0U);
	CHECK_EQ_INT(ace_fn_prop_find(props, 0U, 1U, "alpha", 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 0U);
	CHECK_EQ_INT(ace_fn_prop_find(NULL, 0U, 1U, "alpha", 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 0U);

	/* The maximum: equal is accepted, one above is refused and nothing is written. */
	value = 55U;
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, "big", 0x100000000ULL, &value, &found), 0);
	CHECK_EQ_U32(found, 1U);
	CHECK_EQ_U64(value, 0x100000000ULL);
	value = 55U;
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, "big", 0xFFFFFFFFU, &value, &found), EINVAL);
	CHECK_EQ_U32(found, 0U);
	CHECK_EQ_U32(value, 55U);

	/* A key longer than a record can hold matches nothing. */
	memset(long_key, 'a', sizeof(long_key));
	long_key[sizeof(long_key) - 1U] = '\0';
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, long_key, 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 0U);

	/* A record whose key has no terminator is never matched. */
	memset(props[0].key, 'a', ACE_FN_PROP_KEY_MAX);
	memset(long_key, 'a', ACE_FN_PROP_KEY_MAX);
	long_key[ACE_FN_PROP_KEY_MAX] = '\0';
	CHECK_EQ_INT(ace_fn_prop_find(props, 1U, 1U, long_key, 0xFFFFFFFFU, &value, &found), 0);
	CHECK_EQ_U32(found, 0U);

	/* Bad arguments are refused. */
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, NULL, 0xFFFFFFFFU, &value, &found), EINVAL);
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, "big", 0xFFFFFFFFU, NULL, &found), EINVAL);
	CHECK_EQ_INT(ace_fn_prop_find(props, 5U, 3U, "big", 0xFFFFFFFFU, &value, NULL), EINVAL);
	CHECK_EQ_INT(ace_fn_prop_find(NULL, 2U, 3U, "big", 0xFFFFFFFFU, &value, &found), EINVAL);
}

/* The real tables are consistent. */
static void
test_table_real(void)
{
	CHECK_EQ_INT(ace_fn_table_check(ace_fn_codecs, ace_fn_codec_count), 0);
	CHECK(ace_fn_codec_count >= 1U);
	CHECK(ace_fn_amp_count >= 1U);
}

/* Two rows for one codec are refused; a row that is only a name is accepted. */
static void
test_table_duplicates(void)
{
	static const struct ace_fn_codec_entry good[] = {
		{ 0x0001U, 0x0001U, NULL },
		{ 0x0001U, 0x0002U, NULL },
		{ 0x0002U, 0x0001U, NULL }
	};
	static const struct ace_fn_codec_entry twice[] = {
		{ 0x0001U, 0x0001U, NULL },
		{ 0x0001U, 0x0002U, NULL },
		{ 0x0001U, 0x0001U, NULL }
	};

	CHECK_EQ_INT(ace_fn_table_check(good, 3U), 0);
	CHECK_EQ_INT(ace_fn_table_check(twice, 3U), EINVAL);
	CHECK_EQ_INT(ace_fn_table_check(twice, 2U), 0);
	CHECK_EQ_INT(ace_fn_table_check(NULL, 0U), 0);
	CHECK_EQ_INT(ace_fn_table_check(NULL, 1U), EINVAL);
}

/* The two ports of a typical codec are accepted. */
static void
test_ports_good(void)
{
	struct ace_fn_port ports[14];
	unsigned index;

	CHECK_EQ_INT(check_ports(good_ports, 2U), 0);
	CHECK_EQ_INT(check_ports(NULL, 0U), 0);

	/* The extremes of every range are accepted. */
	memset(ports, 0, sizeof(ports));
	for (index = 0; index < 14U; index++) {
		ports[index].number = index + 1U;
		ports[index].capture = 0U;
		ports[index].channels = 32U;
		ports[index].bits = 32U;
		ports[index].endpoints = 0U;
	}
	ports[0].endpoints = ACE_FN_ENDPOINT_HEADPHONE | ACE_FN_ENDPOINT_SPEAKER;
	ports[1].capture = 1U;
	ports[1].endpoints = ACE_FN_ENDPOINT_HEADSET_MIC;
	ports[2].capture = 1U;
	ports[2].endpoints = ACE_FN_ENDPOINT_INTERNAL_MIC;
	ports[2].channels = 1U;
	ports[2].bits = 1U;
	CHECK_EQ_INT(check_ports(ports, 3U), 0);
	ports[0].number = 14U;
	ports[1].number = 1U;
	CHECK_EQ_INT(check_ports(ports, 3U), 0);
}

/* A port record outside a range is refused. */
static void
test_ports_bad(void)
{
	struct ace_fn_port ports[3];
	struct ace_fn_port many[15];
	unsigned index;

	memcpy(ports, good_ports, sizeof(good_ports));

	ports[0].number = 0U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[0].number = 15U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[0].number = 1U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[0].number = 5U;
	CHECK_EQ_INT(check_ports(ports, 2U), 0);

	ports[0].channels = 0U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[0].channels = 33U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[0].channels = 2U;

	ports[1].bits = 0U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[1].bits = 33U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[1].bits = 16U;

	ports[0].endpoints = 0U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);

	/* A capture endpoint on a playback port and the reverse. */
	ports[0].endpoints = ACE_FN_ENDPOINT_HEADSET_MIC;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[0].endpoints = ACE_FN_ENDPOINT_HEADPHONE | ACE_FN_ENDPOINT_SPEAKER;
	ports[1].endpoints = ACE_FN_ENDPOINT_SPEAKER;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);

	/* An unknown endpoint bit. */
	ports[1].endpoints = ACE_FN_ENDPOINT_HEADSET_MIC | 0x10U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[1].endpoints = ACE_FN_ENDPOINT_HEADSET_MIC | ACE_FN_ENDPOINT_INTERNAL_MIC;
	CHECK_EQ_INT(check_ports(ports, 2U), 0);

	/* A repeated port number, and an endpoint offered twice. */
	ports[1].number = 5U;
	CHECK_EQ_INT(check_ports(ports, 2U), EINVAL);
	ports[1].number = 1U;
	memcpy(&ports[2], &good_ports[0], sizeof(ports[2]));
	ports[2].number = 6U;
	CHECK_EQ_INT(check_ports(ports, 3U), EINVAL);
	ports[2].endpoints = ACE_FN_ENDPOINT_HEADPHONE;
	CHECK_EQ_INT(check_ports(ports, 3U), EINVAL);
	ports[0].endpoints = ACE_FN_ENDPOINT_SPEAKER;
	CHECK_EQ_INT(check_ports(ports, 3U), 0);

	/* A port count above 14, and ports that have no storage. */
	memset(many, 0, sizeof(many));
	for (index = 0; index < 15U; index++) {
		many[index].number = (index % 14U) + 1U;
		many[index].channels = 2U;
		many[index].bits = 16U;
		many[index].endpoints = ACE_FN_ENDPOINT_HEADPHONE;
	}
	CHECK_EQ_INT(check_ports(many, 15U), EINVAL);
	CHECK_EQ_INT(check_ports(NULL, 1U), EINVAL);
}

static const struct {
	const char *name;
	void (*run)(void);
} cases[] = {
	{ "codec-find-real", test_codec_find_real },
	{ "codec-find-synthetic", test_codec_find_synthetic },
	{ "amp-find", test_amp_find },
	{ "prop-find", test_prop_find },
	{ "table-real", test_table_real },
	{ "table-duplicates", test_table_duplicates },
	{ "ports-good", test_ports_good },
	{ "ports-bad", test_ports_bad }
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
			fprintf(stderr, "t-fn: %s failed\n", cases[index].name);
			failed = 1;
		}
	}
	if (failed == 0)
		printf("t-fn: all passed\n");
	return failed;
}

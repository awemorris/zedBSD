/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the tables of USB serial adapter numbers and their lookup on the
 * host.
 *
 * Every expected value is read by hand from the tables of the Linux 7.2
 * PL2303 driver and from FTDI's own product numbers: nothing here is
 * copied from the implementation's output.
 *
 * Build and run from the top of the tree:
 *   sh plan/ws435/tests/run-unit.sh usb-serial-ids
 */

#include <stdio.h>
#include <string.h>

#include <drivers/usb/usb-pl2303.h>
#include <drivers/usb/usb-serial-ids.h>

/* One vendor and product pair and the quirk the table gives it. */
struct test_pair {
	unsigned vendor;
	unsigned product;
	unsigned quirk;
};

/*
 * The number of checks that failed.
 *
 * Every check adds to it on failure; main reports it at the end and exits
 * with failure when it is not zero.
 */
static unsigned test_failures;

/* The number of checks that ran, reported with a pass. */
static unsigned test_checks;

/*
 * The entries of the PL2303 table that carry a quirk.
 *
 * The first six ask for the split interrupt, the last three for the status
 * first.
 */
static const struct test_pair test_quirks[] = {
	{ 0x067bU, 0x2303U, DRV_PL2303_QUIRK_SPLIT_INTERRUPT },
	{ 0x0557U, 0x2008U, DRV_PL2303_QUIRK_SPLIT_INTERRUPT },
	{ 0x0557U, 0x2021U, DRV_PL2303_QUIRK_SPLIT_INTERRUPT },
	{ 0x0557U, 0x2022U, DRV_PL2303_QUIRK_SPLIT_INTERRUPT },
	{ 0x11f5U, 0x0005U, DRV_PL2303_QUIRK_SPLIT_INTERRUPT },
	{ 0x058fU, 0x9720U, DRV_PL2303_QUIRK_SPLIT_INTERRUPT },
	{ 0x11f5U, 0x0001U, DRV_PL2303_QUIRK_STATUS_FIRST },
	{ 0x11f5U, 0x0003U, DRV_PL2303_QUIRK_STATUS_FIRST },
	{ 0x11f5U, 0x0004U, DRV_PL2303_QUIRK_STATUS_FIRST }
};

/* Ten entries picked by hand from the Linux table, one per maker. */
static const struct test_pair test_samples[] = {
	{ 0x04bbU, 0x0a03U, 0U },
	{ 0x0ebaU, 0x1080U, 0U },
	{ 0x0df7U, 0x0620U, 0U },
	{ 0x0584U, 0xb000U, 0U },
	{ 0x2478U, 0x2008U, 0U },
	{ 0x1453U, 0x4026U, 0U },
	{ 0x0731U, 0x0528U, 0U },
	{ 0x6189U, 0x2068U, 0U },
	{ 0x11f7U, 0x02dfU, 0U },
	{ 0x04b8U, 0x0521U, 0U }
};

/* The product numbers of FTDI's own vendor number in the FTDI table. */
static const unsigned test_ftdi_products[] = {
	0x6001U, 0x6006U, 0xfbfaU, 0x6010U, 0x6011U, 0x6014U, 0x6015U, 0x6040U,
	0x6041U, 0x6042U, 0x6043U, 0x6044U, 0x6045U, 0x6048U, 0x0000U
};

static void test_expect(int condition, const char *what);
static void test_count(void);
static void test_shape(void);
static void test_quirk(void);
static void test_find(void);
static void test_sample(void);
static void test_table(const char *name, const struct drv_usb_id *ids, size_t count);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_count();
	test_shape();
	test_quirk();
	test_find();
	test_sample();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("usb-serial-ids: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("usb-serial-ids: PASS (%u checks)\n", test_checks);
	return 0;
}

/* Counts a check and names one that did not hold. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* Every check counts, held or not. */
	test_checks++;

	/* A check that holds needs no report. */
	if (condition)
		return;

	/* Names the failed check. */
	printf("FAIL: %s\n", what);
	test_failures++;
}

/*
 * The tables hold as many entries as the source tables: 77 for the PL2303
 * and the 15 numbers FTDI gives its own chips.
 */
static void
test_count(void)
{
	test_expect(drv_pl2303_id_count == 77U, "pl2303 count is 77");
	test_expect(drv_ftdi_id_count == 15U, "ftdi count is 15");
}

/*
 * Every entry matches on vendor and product only; no pair repeats inside a
 * table or between the two tables; every FTDI entry is FTDI's own vendor
 * number with the numbers listed above, in order, and no quirk.
 */
static void
test_shape(void)
{
	size_t i;
	size_t j;

	/* Checks each table by itself. */
	test_table("pl2303", drv_pl2303_ids, drv_pl2303_id_count);
	test_table("ftdi", drv_ftdi_ids, drv_ftdi_id_count);

	/* No pair of the PL2303 table appears in the FTDI table. */
	for (i = 0; i < drv_pl2303_id_count; i++) {
		for (j = 0; j < drv_ftdi_id_count; j++) {
			test_expect(
				drv_pl2303_ids[i].vendor != drv_ftdi_ids[j].vendor
				|| drv_pl2303_ids[i].product != drv_ftdi_ids[j].product,
				"no pair is in both tables");
		}
	}

	/* The FTDI entries are the listed numbers under vendor 0x0403. */
	for (i = 0; i < drv_ftdi_id_count && i < sizeof(test_ftdi_products) / sizeof(test_ftdi_products[0]); i++) {
		test_expect(drv_ftdi_ids[i].vendor == 0x0403U, "ftdi vendor is 0x0403");
		test_expect(drv_ftdi_ids[i].product == test_ftdi_products[i], "ftdi product in order");
		test_expect(drv_ftdi_ids[i].driver_data == 0U, "ftdi entry has no quirk");
	}
}

/* Checks the flags and the pairs of one table. */
static void
test_table(
	const char *name,
	const struct drv_usb_id *ids,
	size_t count)
{
	size_t i;
	size_t j;

	/* Each entry asks for the vendor and the product and nothing else. */
	for (i = 0; i < count; i++) {
		if (ids[i].match_flags != (DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT)) {
			printf("entry %u of %s has other match flags\n", (unsigned)i, name);
			test_expect(0, "match flags are vendor and product only");
		} else {
			test_expect(1, "match flags are vendor and product only");
		}
	}

	/* No pair repeats. */
	for (i = 0; i < count; i++) {
		for (j = i + 1; j < count; j++) {
			if (ids[i].vendor == ids[j].vendor && ids[i].product == ids[j].product) {
				printf("entries %u and %u of %s repeat\n", (unsigned)i, (unsigned)j, name);
				test_expect(0, "no pair repeats inside a table");
			}
		}
	}
	test_expect(1, "no pair repeats inside a table");
}

/*
 * The nine entries with a quirk have it, and every other entry has none.
 */
static void
test_quirk(void)
{
	size_t i;
	size_t j;
	unsigned with_quirk;
	unsigned expected;

	/* Each listed entry is in the table and carries exactly its quirk. */
	for (j = 0; j < sizeof(test_quirks) / sizeof(test_quirks[0]); j++) {
		const struct drv_usb_id *found;

		found = drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, (uint16_t)test_quirks[j].vendor, (uint16_t)test_quirks[j].product);
		test_expect(found != NULL, "quirk entry is in the table");
		if (found != NULL) {
			test_expect(found->driver_data == test_quirks[j].quirk, "quirk entry has its quirk");
		}
	}

	/* Every entry not on the list has no quirk, and the entries with one number nine. */
	with_quirk = 0;
	for (i = 0; i < drv_pl2303_id_count; i++) {
		expected = 0;
		for (j = 0; j < sizeof(test_quirks) / sizeof(test_quirks[0]); j++) {
			if (drv_pl2303_ids[i].vendor == test_quirks[j].vendor && drv_pl2303_ids[i].product == test_quirks[j].product) {
				expected = test_quirks[j].quirk;
			}
		}
		if (drv_pl2303_ids[i].driver_data != 0U) {
			with_quirk++;
		}
		test_expect(drv_pl2303_ids[i].driver_data == (uintptr_t)expected, "unlisted entry has no quirk");
	}
	test_expect(with_quirk == 9U, "nine entries have a quirk");
}

/*
 * The lookup finds the first entry, the entries at the end, nothing for a
 * number the tables lack, and nothing for a missing or empty table.
 */
static void
test_find(void)
{
	/* The first entry of the PL2303 table. */
	test_expect(drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, 0x067bU, 0x2303U) == &drv_pl2303_ids[0], "first entry is found");

	/* Entries near the end. */
	test_expect(drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, 0x067bU, 0x23f3U) != NULL, "0x067b:0x23f3 is found");
	test_expect(drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, 0x345fU, 0x3020U) == &drv_pl2303_ids[drv_pl2303_id_count - 1U], "last entry is found");

	/* A product the table lacks, and a vendor alone. */
	test_expect(drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, 0x067bU, 0x2305U) == NULL, "unknown product gives NULL");
	test_expect(drv_usb_serial_id_find(drv_ftdi_ids, drv_ftdi_id_count, 0x0403U, 0x6012U) == NULL, "vendor alone gives NULL");
	test_expect(drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, 0x2303U, 0x067bU) == NULL, "swapped numbers give NULL");

	/* FTDI's entry whose product is 0. */
	test_expect(drv_usb_serial_id_find(drv_ftdi_ids, drv_ftdi_id_count, 0x0403U, 0x0000U) == &drv_ftdi_ids[drv_ftdi_id_count - 1U], "ftdi product 0 is found");

	/* The PL2303 table does not hold FTDI's numbers. */
	test_expect(drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, 0x0403U, 0x6001U) == NULL, "ftdi pair is not in the pl2303 table");

	/* A count of one reads only the first entry. */
	test_expect(drv_usb_serial_id_find(drv_pl2303_ids, 1U, 0x067bU, 0x2304U) == NULL, "count limits the search");

	/* An entry that does not ask for both numbers is never returned. */
	{
		struct drv_usb_id local[3];

		memset(local, 0, sizeof(local));
		local[0].match_flags = DRV_USB_ID_VENDOR;
		local[0].vendor = 0x1234U;
		local[0].product = 0x5678U;
		local[1].match_flags = DRV_USB_ID_PRODUCT;
		local[1].vendor = 0x1234U;
		local[1].product = 0x5678U;
		local[2].match_flags = 0U;
		local[2].vendor = 0x1234U;
		local[2].product = 0x5678U;
		test_expect(drv_usb_serial_id_find(local, 3U, 0x1234U, 0x5678U) == NULL, "entry without both flags is skipped");
		local[2].match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT | DRV_USB_ID_IF_CLASS;
		test_expect(drv_usb_serial_id_find(local, 3U, 0x1234U, 0x5678U) == &local[2], "extra flags still match on both numbers");
	}

	/* A missing table and an empty table. */
	test_expect(drv_usb_serial_id_find(NULL, 5U, 0x067bU, 0x2303U) == NULL, "NULL table gives NULL");
	test_expect(drv_usb_serial_id_find(drv_pl2303_ids, 0U, 0x067bU, 0x2303U) == NULL, "count 0 gives NULL");
}

/* Ten entries chosen by hand from the Linux table are present. */
static void
test_sample(void)
{
	size_t i;

	/* Each sample is in the PL2303 table. */
	for (i = 0; i < sizeof(test_samples) / sizeof(test_samples[0]); i++) {
		const struct drv_usb_id *found;

		found = drv_usb_serial_id_find(drv_pl2303_ids, drv_pl2303_id_count, (uint16_t)test_samples[i].vendor, (uint16_t)test_samples[i].product);
		test_expect(found != NULL, "sample is in the table");
		if (found != NULL) {
			test_expect(found->driver_data == 0U, "sample has no quirk");
		}
	}
}

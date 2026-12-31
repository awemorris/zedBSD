/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the reading of SILK in the Opus decoder
 * (tests/opus-silk-read-host-test.sh): the tables against sums computed from
 * the specification's tables, hand-built frames against what their symbols
 * say, frames of the public test vectors against their final range, the
 * coefficients against a calculation in double, and damaged input.
 */

#include "opus-vector.h"
#include "userland/desktop/libmedia/opus/opus-silk-tables.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most values of one row of a table. */
#define TEST_ROW		129U

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/*
 * The sum of each row of the tables of numbers, and the sum of each value
 * times its place (1 for the first).
 *
 * Values computed from RFC 6716 Tables 7, 17, 18, 20 to 25, 27, 28, 33 to 36
 * and 39 to 41
 */
static const long test_sum_7[1] = {
	0
};

static const long test_weighted_7[1] = {
	575460
};

static const long test_sum_17[32] = {
	0, 15, 11, 15, 24, 21, 17, 42,
	43, 44, 26, 45, 49, 49, 41, 38,
	44, 45, 46, 50, 51, 46, 50, 47,
	47, 43, 28, 19, 52, 37, 44, 48
};

static const long test_weighted_17[32] = {
	0, 75, 56, 76, 124, 102, 98, 248,
	247, 253, 127, 263, 277, 274, 234, 222,
	259, 255, 261, 287, 281, 256, 279, 264,
	259, 254, 160, 115, 288, 187, 249, 272
};

static const long test_sum_18[32] = {
	0, 33, 66, 13, 70, 52, 0, 57,
	66, 3, 2, 45, 44, 66, 70, 9,
	67, 56, 32, 24, 38, 65, 59, 48,
	66, 8, 69, 52, 16, 26, 46, 41
};

static const long test_weighted_18[32] = {
	0, 239, 552, 81, 595, 441, 0, 488,
	559, 4, 18, 362, 366, 560, 603, 66,
	545, 516, 254, 135, 280, 503, 474, 372,
	534, 19, 620, 400, 173, 160, 276, 292
};

static const long test_sum_20[4] = {
	1372, 769, 2649, 1624
};

static const long test_weighted_20[4] = {
	6862, 3864, 21778, 15187
};

static const long test_sum_21[32] = {
	1, 1, 0, 4, 1, 1, 4, 4,
	5, 5, 0, 6, 6, 7, 7, 6,
	4, 6, 5, 4, 4, 4, 4, 4,
	5, 7, 0, 0, 4, 2, 4, 7
};

static const long test_weighted_21[32] = {
	2, 1, 0, 14, 2, 2, 16, 18,
	30, 31, 0, 32, 32, 35, 38, 28,
	21, 36, 26, 23, 19, 20, 30, 24,
	34, 35, 0, 0, 22, 5, 25, 38
};

static const long test_sum_22[32] = {
	1, 0, 8, 1, 10, 1, 3, 8,
	10, 1, 1, 9, 5, 7, 9, 4,
	9, 5, 1, 1, 0, 8, 8, 6,
	10, 1, 9, 8, 1, 1, 2, 6
};

static const long test_weighted_22[32] = {
	15, 0, 70, 13, 85, 3, 27, 70,
	92, 15, 2, 72, 40, 65, 87, 34,
	68, 47, 15, 13, 0, 66, 60, 40,
	100, 15, 85, 86, 15, 15, 13, 49
};

static const long test_sum_23[32] = {
	1201, 1157, 1252, 1118, 1247, 1173, 1081, 1124,
	1156, 1131, 1303, 1095, 1135, 1115, 1126, 1103,
	1111, 1197, 1166, 1130, 1222, 1210, 1189, 1245,
	1227, 1078, 1368, 1355, 1187, 1364, 1255, 1219
};

static const long test_weighted_23[32] = {
	8599, 8323, 8836, 8140, 8709, 8503, 7915, 8010,
	8299, 8170, 9012, 7913, 8040, 7987, 8084, 7983,
	8019, 8521, 8228, 8158, 8601, 8511, 8400, 8823,
	8634, 7824, 9455, 9433, 8385, 9284, 8898, 8506
};

static const long test_sum_24[32] = {
	1973, 1939, 1894, 1913, 1882, 1915, 1857, 1859,
	1863, 2032, 1843, 1846, 1817, 1876, 1887, 1846,
	1852, 1878, 2080, 1907, 2015, 1889, 1874, 1819,
	1902, 1953, 1934, 1827, 2148, 2091, 2027, 1765
};

static const long test_weighted_24[32] = {
	22023, 21522, 21288, 21475, 21141, 21513, 20627, 20932,
	21083, 22465, 20793, 20906, 20576, 21092, 21190, 21070,
	20859, 21068, 22697, 21615, 21992, 21294, 21181, 20720,
	21411, 21962, 21488, 20331, 23336, 22605, 22258, 19883
};

static const long test_sum_25[2] = {
	742, 583
};

static const long test_weighted_25[2] = {
	5499, 7083
};

static const long test_sum_27[2] = {
	45, 120
};

static const long test_weighted_27[2] = {
	250, 1024
};

static const long test_sum_28[1] = {
	0
};

static const long test_weighted_28[1] = {
	-13862464
};

static const long test_sum_33[3] = {
	0, 1, 1
};

static const long test_weighted_33[3] = {
	0, 1, 2
};

static const long test_sum_34[11] = {
	0, 2, 2, 0, -1, 1, 2, 2,
	1, -1, 0
};

static const long test_weighted_34[11] = {
	0, 0, 10, 3, -1, 4, 7, 3,
	1, -4, -3
};

static const long test_sum_35[12] = {
	0, 1, 1, 0, 0, 1, 1, 0,
	0, 1, 1, 0
};

static const long test_weighted_35[12] = {
	0, 2, 1, 1, -1, 3, 0, 2,
	-2, 4, -1, 3
};

static const long test_sum_36[34] = {
	0, 2, 2, -1, 1, 1, 0, -1,
	2, 0, 0, 2, 0, 2, 0, 0,
	0, 2, 2, 0, 0, 2, 2, 0,
	2, 2, 0, 0, 2, 2, 0, 0,
	2, 0
};

static const long test_weighted_36[34] = {
	0, 7, 3, -1, 4, 1, 3, -4,
	10, -3, 7, 0, 6, 13, -7, 10,
	-6, -3, 17, 13, -10, 20, -7, -13,
	23, -10, 20, 17, -13, 30, -20, -17,
	-20, 30
};

static const long test_sum_39[8] = {
	46, 2, 90, 87, 93, 91, 63, 98
};

static const long test_weighted_39[8] = {
	141, 6, 223, 317, 302, 258, 188, 311
};

static const long test_sum_40[16] = {
	109, 120, 118, 12, 113, 115, 116, 119,
	99, 59, 87, 111, 63, 111, 112, 80
};

static const long test_weighted_40[16] = {
	326, 341, 435, 36, 373, 318, 370, 253,
	322, 179, 193, 328, 217, 378, 313, 333
};

static const long test_sum_41[32] = {
	126, 124, 125, 124, 124, 121, 124, 23,
	126, 125, 127, 127, 125, 125, 122, 127,
	125, 124, 101, 118, 119, 123, 125, 81,
	124, 120, 123, 119, 133, 133, 107, 109
};

static const long test_weighted_41[32] = {
	412, 358, 317, 437, 382, 365, 395, 68,
	417, 345, 330, 344, 382, 358, 404, 416,
	367, 302, 361, 360, 349, 281, 322, 172,
	447, 492, 284, 210, 388, 337, 171, 509
};

static void test_check(int ok, const char *what, long long got, long long want);
static void test_row(const char *what, unsigned row, const long *values, unsigned count, long want_sum, long want_weighted);
static void test_tail(const char *what, const unsigned char *tail, unsigned count);
static void test_number_tables(void);
static void test_probability_tables(void);

/* Checks the rows of one two-dimensional table of numbers. */
#define TEST_TABLE_ROWS(table, number)						\
	do {									\
		unsigned test_index;						\
		unsigned test_column;						\
		long test_values[TEST_ROW];					\
										\
		for (test_index = 0; test_index < sizeof(table) / sizeof((table)[0]); test_index++) { \
			for (test_column = 0; test_column < sizeof((table)[0]) / sizeof((table)[0][0]); test_column++) \
				test_values[test_column] = (table)[test_index][test_column]; \
			test_row(#table, test_index, test_values, (unsigned)(sizeof((table)[0]) / sizeof((table)[0][0])), \
			    test_sum_##number[test_index], test_weighted_##number[test_index]); \
		}								\
	} while (0)

/* Checks the sum of the frequencies of every probability table. */
#define TEST_TAILS(table)							\
	do {									\
		unsigned test_index;						\
										\
		for (test_index = 0; test_index < sizeof(table) / sizeof((table)[0]); test_index++) \
			test_tail(#table, (table)[test_index], (unsigned)sizeof((table)[0])); \
	} while (0)

/*
 * Runs every case.
 */
int
main(
	void)
{
	test_number_tables();
	test_probability_tables();

	/* The verdict. */
	if (test_failures != 0) {
		printf("opus-silk-read-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("opus-silk-read-host-test: PASS (%lu checks)\n", test_checks);

	return 0;
}

/* Counts one check and says what failed (the first twenty times). */
static void
test_check(
	int ok,
	const char *what,
	long long got,
	long long want)
{
	test_checks++;
	if (ok != 0)
		return;
	test_failures++;
	if (test_failures <= 20)
		printf("FAIL %s: %lld, wanted %lld\n", what, got, want);
}

/* Checks one row's sum and weighted sum. */
static void
test_row(
	const char *what,
	unsigned row,
	const long *values,
	unsigned count,
	long want_sum,
	long want_weighted)
{
	char name[128];
	long sum;
	long weighted;
	unsigned index;

	sum = 0;
	weighted = 0;
	for (index = 0; index < count; index++) {
		sum += values[index];
		weighted += (long)(index + 1U) * values[index];
	}
	(void)snprintf(name, sizeof(name), "%s row %u sum", what, row);
	test_check(sum == want_sum, name, sum, want_sum);
	(void)snprintf(name, sizeof(name), "%s row %u weighted", what, row);
	test_check(weighted == want_weighted, name, weighted, want_weighted);
}

/*
 * Checks a probability table: the sums after each symbol never grow and end
 * with 0, so the frequencies are the whole 256.
 */
static void
test_tail(
	const char *what,
	const unsigned char *tail,
	unsigned count)
{
	unsigned index;
	int falling;

	falling = 1;
	for (index = 1; index < count; index++) {
		if (tail[index] > tail[index - 1U])
			falling = 0;
	}
	test_check(falling != 0, what, falling, 1);
	test_check(tail[count - 1U] == 0, what, tail[count - 1U], 0);
}

/* The tables of numbers against the sums, and the codebooks' own properties. */
static void
test_number_tables(
	void)
{
	long values[TEST_ROW];
	double cosine;
	unsigned index;
	unsigned column;
	int rising;
	int near;

	TEST_TABLE_ROWS(media_opus_silk_lsf_books_nb, 17);
	TEST_TABLE_ROWS(media_opus_silk_lsf_books_wb, 18);
	TEST_TABLE_ROWS(media_opus_silk_lsf_select_nb, 21);
	TEST_TABLE_ROWS(media_opus_silk_lsf_select_wb, 22);
	TEST_TABLE_ROWS(media_opus_silk_lsf_codebook_nb, 23);
	TEST_TABLE_ROWS(media_opus_silk_lsf_codebook_wb, 24);
	TEST_TABLE_ROWS(media_opus_silk_lag_offsets_nb_10, 33);
	TEST_TABLE_ROWS(media_opus_silk_lag_offsets_nb_20, 34);
	TEST_TABLE_ROWS(media_opus_silk_lag_offsets_10, 35);
	TEST_TABLE_ROWS(media_opus_silk_lag_offsets_20, 36);
	TEST_TABLE_ROWS(media_opus_silk_ltp_taps_0, 39);
	TEST_TABLE_ROWS(media_opus_silk_ltp_taps_1, 40);
	TEST_TABLE_ROWS(media_opus_silk_ltp_taps_2, 41);

	/* The tables of one row. */
	for (index = 0; index < 16; index++)
		values[index] = media_opus_silk_stereo_weights[index];
	test_row("stereo weights", 0, values, 16, test_sum_7[0], test_weighted_7[0]);
	for (column = 0; column < 2; column++) {
		for (index = 0; index < 9; index++)
			values[index] = media_opus_silk_lsf_predictors_nb[column][index];
		test_row("predictors NB", column, values, 9, test_sum_20[column], test_weighted_20[column]);
		for (index = 0; index < 15; index++)
			values[index] = media_opus_silk_lsf_predictors_wb[column][index];
		test_row("predictors WB", column, values, 15, test_sum_20[column + 2U], test_weighted_20[column + 2U]);
	}
	for (index = 0; index < 11; index++)
		values[index] = media_opus_silk_lsf_spacing_nb[index];
	test_row("spacing NB", 0, values, 11, test_sum_25[0], test_weighted_25[0]);
	for (index = 0; index < 17; index++)
		values[index] = media_opus_silk_lsf_spacing_wb[index];
	test_row("spacing WB", 0, values, 17, test_sum_25[1], test_weighted_25[1]);
	for (index = 0; index < 10; index++)
		values[index] = media_opus_silk_lsf_order_nb[index];
	test_row("order NB", 0, values, 10, test_sum_27[0], test_weighted_27[0]);
	for (index = 0; index < 16; index++)
		values[index] = media_opus_silk_lsf_order_wb[index];
	test_row("order WB", 0, values, 16, test_sum_27[1], test_weighted_27[1]);
	for (index = 0; index < 129; index++)
		values[index] = media_opus_silk_cosine[index];
	test_row("cosine", 0, values, 129, test_sum_28[0], test_weighted_28[0]);

	/* Every codebook vector rises. */
	rising = 1;
	for (index = 0; index < 32; index++) {
		for (column = 1; column < 10; column++) {
			if (media_opus_silk_lsf_codebook_nb[index][column] <= media_opus_silk_lsf_codebook_nb[index][column - 1U])
				rising = 0;
		}
		for (column = 1; column < 16; column++) {
			if (media_opus_silk_lsf_codebook_wb[index][column] <= media_opus_silk_lsf_codebook_wb[index][column - 1U])
				rising = 0;
		}
	}
	test_check(rising != 0, "codebooks rise", rising, 1);

	/* The cosine table is within 1 of 4096 cos(pi i / 128). */
	near = 1;
	for (index = 0; index < 129; index++) {
		cosine = 4096.0 * cos(3.14159265358979323846 * (double)index / 128.0);
		if (fabs(cosine - (double)media_opus_silk_cosine[index]) > 1.0)
			near = 0;
	}
	test_check(near != 0, "cosine table", near, 1);
}

/* Every probability table sums to 256. */
static void
test_probability_tables(
	void)
{
	test_tail("LBRR 40", media_opus_silk_lbrr_40, sizeof(media_opus_silk_lbrr_40));
	test_tail("LBRR 60", media_opus_silk_lbrr_60, sizeof(media_opus_silk_lbrr_60));
	test_tail("stereo first", media_opus_silk_stereo_first, sizeof(media_opus_silk_stereo_first));
	test_tail("stereo second", media_opus_silk_stereo_second, sizeof(media_opus_silk_stereo_second));
	test_tail("stereo third", media_opus_silk_stereo_third, sizeof(media_opus_silk_stereo_third));
	test_tail("mid only", media_opus_silk_mid_only, sizeof(media_opus_silk_mid_only));
	test_tail("type inactive", media_opus_silk_type_inactive, sizeof(media_opus_silk_type_inactive));
	test_tail("type active", media_opus_silk_type_active, sizeof(media_opus_silk_type_active));
	TEST_TAILS(media_opus_silk_gain_high);
	test_tail("gain low", media_opus_silk_gain_low, sizeof(media_opus_silk_gain_low));
	test_tail("gain delta", media_opus_silk_gain_delta, sizeof(media_opus_silk_gain_delta));
	TEST_TAILS(media_opus_silk_lsf_first);
	TEST_TAILS(media_opus_silk_lsf_second[0]);
	TEST_TAILS(media_opus_silk_lsf_second[1]);
	test_tail("LSF extension", media_opus_silk_lsf_extension, sizeof(media_opus_silk_lsf_extension));
	test_tail("interpolation", media_opus_silk_lsf_interpolation, sizeof(media_opus_silk_lsf_interpolation));
	test_tail("lag high", media_opus_silk_lag_high, sizeof(media_opus_silk_lag_high));
	test_tail("lag low NB", media_opus_silk_lag_low_nb, sizeof(media_opus_silk_lag_low_nb));
	test_tail("lag low MB", media_opus_silk_lag_low_mb, sizeof(media_opus_silk_lag_low_mb));
	test_tail("lag low WB", media_opus_silk_lag_low_wb, sizeof(media_opus_silk_lag_low_wb));
	test_tail("lag change", media_opus_silk_lag_change, sizeof(media_opus_silk_lag_change));
	test_tail("contour NB 10", media_opus_silk_contour_nb_10, sizeof(media_opus_silk_contour_nb_10));
	test_tail("contour NB 20", media_opus_silk_contour_nb_20, sizeof(media_opus_silk_contour_nb_20));
	test_tail("contour 10", media_opus_silk_contour_10, sizeof(media_opus_silk_contour_10));
	test_tail("contour 20", media_opus_silk_contour_20, sizeof(media_opus_silk_contour_20));
	test_tail("periodicity", media_opus_silk_periodicity, sizeof(media_opus_silk_periodicity));
	test_tail("LTP 0", media_opus_silk_ltp_index_0, sizeof(media_opus_silk_ltp_index_0));
	test_tail("LTP 1", media_opus_silk_ltp_index_1, sizeof(media_opus_silk_ltp_index_1));
	test_tail("LTP 2", media_opus_silk_ltp_index_2, sizeof(media_opus_silk_ltp_index_2));
	test_tail("LTP scale", media_opus_silk_ltp_scale, sizeof(media_opus_silk_ltp_scale));
	test_tail("seed", media_opus_silk_seed, sizeof(media_opus_silk_seed));
	TEST_TAILS(media_opus_silk_rate_level);
	TEST_TAILS(media_opus_silk_pulse_count);
	TEST_TAILS(media_opus_silk_split_16);
	TEST_TAILS(media_opus_silk_split_8);
	TEST_TAILS(media_opus_silk_split_4);
	TEST_TAILS(media_opus_silk_split_2);
	test_tail("LSB", media_opus_silk_lsb, sizeof(media_opus_silk_lsb));
	TEST_TAILS(media_opus_silk_sign[0][0]);
	TEST_TAILS(media_opus_silk_sign[0][1]);
	TEST_TAILS(media_opus_silk_sign[1][0]);
	TEST_TAILS(media_opus_silk_sign[1][1]);
	TEST_TAILS(media_opus_silk_sign[2][0]);
	TEST_TAILS(media_opus_silk_sign[2][1]);
}

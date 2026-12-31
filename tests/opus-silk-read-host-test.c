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
#include "userland/desktop/libmedia/opus/opus-packet.h"
#include "userland/desktop/libmedia/opus/opus-silk-private.h"
#include "userland/desktop/libmedia/opus/opus-silk-tables.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most values of one row of a table. */
#define TEST_ROW		129U

/* The bytes of a frame built here, and the damaged copies tried. */
#define TEST_FRAME		2048U
#define TEST_DAMAGED		2000U

/* The frames kept to damage, and the bytes of each. */
#define TEST_KEPT		64U

/* The blocks of the excitation of a frame built here. */
#define TEST_BLOCKS		20U

/* The fewest packets of the vectors that are compared. */
#define TEST_PACKETS_LEAST	4000UL

/* How one frame built here is coded: every symbol it has, as the test chooses it. */
struct test_frame {
	int active;
	unsigned type;
	int independent;
	unsigned gain_high;
	unsigned gain_low;
	unsigned gain_delta[4];
	unsigned lsf_first;
	unsigned lsf_second[16];
	unsigned lsf_extension[16];
	unsigned interpolation;
	int relative;
	unsigned lag_delta;
	unsigned lag_high;
	unsigned lag_low;
	unsigned contour;
	unsigned periodicity;
	unsigned filter[4];
	int scaled;
	unsigned scale;
	unsigned seed;
	unsigned rate_level;
	unsigned lsbs[TEST_BLOCKS];
	int raw[TEST_BLOCKS * 16U];
};

/* The width and length of the frames of one Opus frame. */
struct test_shape {
	unsigned rate;
	unsigned subframes;
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

/* Good frames kept as the originals of the damaged copies. */
static unsigned char test_kept[TEST_KEPT][TEST_FRAME];
static size_t test_kept_size[TEST_KEPT];
static unsigned test_kept_count;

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
static uint32_t test_random(void);
static void test_keep(const unsigned char *data, size_t size);
static void test_make(struct test_frame *frame, const struct test_shape *shape, int voiced, int independent);
static void test_write_weights(struct opus_writer *writer, unsigned first, const unsigned *coarse, const unsigned *offset);
static void test_write_split(struct opus_writer *writer, const int *magnitude, unsigned size);
static void test_write_frame(struct opus_writer *writer, const struct test_shape *shape, const struct test_frame *frame);
static void test_check_excitation(const struct media_opus_silk_frame *read, const struct test_shape *shape, const struct test_frame *written);
static size_t test_finish(struct opus_writer *writer, unsigned char *bytes, uint32_t *range, int32_t *tell);
static void test_decode(const unsigned char *bytes, size_t size, unsigned rate, unsigned channels, unsigned milliseconds, struct media_opus_silk_history *history, struct media_opus_silk_layer *layer, uint32_t range, int32_t tell, const char *what);
static void test_check_layer(const struct media_opus_silk_layer *layer, unsigned rate, const char *what);
static void test_mid_only(void);
static void test_redundant(void);
static void test_short_frames(void);
static void test_block_edges(void);
static void test_numbers(void);
static void test_filter(unsigned order, const double *cosines, double *filter);
static int test_modest(unsigned order, const double *filter);
static void test_coefficients(void);
static void test_damage(void);
static void test_vectors(const char *directory);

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
	const char *directory;

	/* The tables first, then the reader and the filters. */
	test_number_tables();
	test_probability_tables();
	test_numbers();
	test_coefficients();
	test_mid_only();
	test_redundant();
	test_short_frames();
	test_block_edges();

	/* The vectors, when they are given. */
	directory = getenv("OPUS_VECTORS");
	if (directory == NULL) {
		printf("vectors: skipped\n");
	} else {
		test_vectors(directory);
	}

	/* Damaged copies of the frames kept on the way. */
	test_damage();

	/* The verdict. */
	if (test_failures != 0) {
		printf("opus-silk-read-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Every check held. */
	printf("opus-silk-read-host-test: PASS (%lu checks)\n", test_checks);

	/* Succeeded: the test passed. */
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

	/* Counts it and shows the first ones. */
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

	/* The row's sum, and its sum weighted by place. */
	sum = 0;
	weighted = 0;
	for (index = 0; index < count; index++) {
		sum += values[index];
		weighted += (long)(index + 1U) * values[index];
	}

	/* Both have to be the reference's. */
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

	/* Each frequency is below the one before. */
	falling = 1;
	for (index = 1; index < count; index++) {
		if (tail[index] > tail[index - 1U])
			falling = 0;
	}

	/* And they fall to 0 at the end. */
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
	double difference;

	/* The tables of many rows. */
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

	/* The stereo weights. */
	test_row("stereo weights", 0, values, 16, test_sum_7[0], test_weighted_7[0]);
	for (column = 0; column < 2; column++) {
		for (index = 0; index < 9; index++)
			values[index] = media_opus_silk_lsf_predictors_nb[column][index];

		/* The narrowband predictors. */
		test_row("predictors NB", column, values, 9, test_sum_20[column], test_weighted_20[column]);
		for (index = 0; index < 15; index++)
			values[index] = media_opus_silk_lsf_predictors_wb[column][index];

		/* The wideband predictors. */
		test_row("predictors WB", column, values, 15, test_sum_20[column + 2U], test_weighted_20[column + 2U]);
	}

	/* The tables of one row each. */
	for (index = 0; index < 11; index++)
		values[index] = media_opus_silk_lsf_spacing_nb[index];

	/* The narrowband spacing. */
	test_row("spacing NB", 0, values, 11, test_sum_25[0], test_weighted_25[0]);
	for (index = 0; index < 17; index++)
		values[index] = media_opus_silk_lsf_spacing_wb[index];

	/* The wideband spacing. */
	test_row("spacing WB", 0, values, 17, test_sum_25[1], test_weighted_25[1]);
	for (index = 0; index < 10; index++)
		values[index] = media_opus_silk_lsf_order_nb[index];

	/* The narrowband order. */
	test_row("order NB", 0, values, 10, test_sum_27[0], test_weighted_27[0]);
	for (index = 0; index < 16; index++)
		values[index] = media_opus_silk_lsf_order_wb[index];

	/* The wideband order. */
	test_row("order WB", 0, values, 16, test_sum_27[1], test_weighted_27[1]);
	for (index = 0; index < 129; index++)
		values[index] = media_opus_silk_cosine[index];

	/* The cosines. */
	test_row("cosine", 0, values, 129, test_sum_28[0], test_weighted_28[0]);

	/* Every codebook vector rises. */
	rising = 1;
	for (index = 0; index < 32; index++) {
		for (column = 1; column < 10; column++) {
			if (media_opus_silk_lsf_codebook_nb[index][column] <= media_opus_silk_lsf_codebook_nb[index][column - 1U])
				rising = 0;
		}

		/* And every wideband one. */
		for (column = 1; column < 16; column++) {
			if (media_opus_silk_lsf_codebook_wb[index][column] <= media_opus_silk_lsf_codebook_wb[index][column - 1U])
				rising = 0;
		}
	}

	/* None of them falls. */
	test_check(rising != 0, "codebooks rise", rising, 1);

	/* The cosine table is within 1 of 4096 cos(pi i / 128). */
	near = 1;
	for (index = 0; index < 129; index++) {
		cosine = 4096.0 * cos(3.14159265358979323846 * (double)index / 128.0);
		difference = fabs(cosine - (double)media_opus_silk_cosine[index]);
		if (difference > 1.0)
			near = 0;
	}

	/* No entry is further off. */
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

/* A xorshift generator, so that every run reads the same streams. */
static uint32_t
test_random(
	void)
{
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 17;
	test_seed ^= test_seed << 5;

	/* The next of the sequence. */
	return test_seed;
}

/* Keeps a frame as an original for the damaged copies. */
static void
test_keep(
	const unsigned char *data,
	size_t size)
{
	if (test_kept_count >= TEST_KEPT ||
	    size == 0 ||
	    size > TEST_FRAME)
		return;

	/* Copies it. */
	memcpy(test_kept[test_kept_count], data, size);
	test_kept_size[test_kept_count] = size;
	test_kept_count++;
}

/*
 * Makes a frame with symbols chosen at random within what its kind has.  The
 * excitation has a few pulses in each block, and no LSBs.
 */
static void
test_make(
	struct test_frame *frame,
	const struct test_shape *shape,
	int voiced,
	int independent)
{
	unsigned samples;
	unsigned blocks;
	unsigned block;
	unsigned pulse;
	unsigned k;
	unsigned at;
	uint32_t draw;

	/* A frame of random symbols within their alphabets. */
	memset(frame, 0, sizeof(*frame));
	frame->active = 1;
	if (voiced != 0) {
		frame->type = 4U + test_random() % 2U;
	} else {
		frame->type = 2U + test_random() % 2U;
	}

	/* The symbols every frame carries. */
	frame->independent = independent;
	frame->gain_high = 2U + test_random() % 4U;
	frame->gain_low = test_random() % 8U;
	for (k = 0; k < 4U; k++)
		frame->gain_delta[k] = 2U + test_random() % 8U;

	/* The line spectrum's symbols. */
	frame->lsf_first = test_random() % 32U;
	for (k = 0; k < 16U; k++) {
		frame->lsf_second[k] = 2U + test_random() % 5U;
		draw = test_random() % 16U;
		if (draw == 0U)
			frame->lsf_second[k] = 8U * (test_random() % 2U);

		/* Its extension. */
		frame->lsf_extension[k] = test_random() % 7U;
	}

	/* The other symbols. */
	frame->interpolation = test_random() % 5U;
	frame->lag_delta = 1U + test_random() % 20U;
	frame->lag_high = test_random() % 32U;
	frame->lag_low = test_random() % (shape->rate / 2000U);
	frame->contour = test_random() % 3U;
	frame->periodicity = test_random() % 3U;
	for (k = 0; k < 4U; k++)
		frame->filter[k] = test_random() % 8U;

	/* The scale and the seed. */
	frame->scale = test_random() % 3U;
	frame->seed = test_random() % 4U;
	frame->rate_level = test_random() % 9U;

	/* A few pulses in each block, signed. */
	samples = (shape->rate / 1000U) * 5U * shape->subframes;
	blocks = (samples + 15U) / 16U;
	for (block = 0; block < blocks; block++) {
		pulse = 0;
		for (;;) {
			/* The count is drawn again before each pulse. */
			draw = test_random() % 5U;
			if (pulse >= draw)
				break;

			/* A place in the block. */
			at = block * 16U + test_random() % 16U;

			/* Away from 0, or either way from it. */
			draw = test_random() % 2U;
			if (draw == 0U) {
				frame->raw[at]++;
			} else if (frame->raw[at] > 0) {
				frame->raw[at]++;
			} else {
				frame->raw[at]--;
			}

			/* The next pulse. */
			pulse++;
		}
	}
}

/* Writes the stereo weights of an interval. */
static void
test_write_weights(
	struct opus_writer *writer,
	unsigned first,
	const unsigned *coarse,
	const unsigned *offset)
{
	unsigned which;

	/* The joint first symbol. */
	opus_writer_symbol(writer, media_opus_silk_stereo_first, 8, first);
	for (which = 0; which < 2U; which++) {
		opus_writer_symbol(writer, media_opus_silk_stereo_second, 8, coarse[which]);
		opus_writer_symbol(writer, media_opus_silk_stereo_third, 8, offset[which]);
	}
}

/* Writes the split of a partition's pulses between its halves. */
static void
test_write_split(
	struct opus_writer *writer,
	const int *magnitude,
	unsigned size)
{
	const unsigned char *table;
	unsigned pulses;
	unsigned left;
	unsigned index;

	/* A single place has nothing to split. */
	if (size == 1U)
		return;

	/* The pulses of the block and of its left half. */
	pulses = 0;
	left = 0;
	for (index = 0; index < size; index++) {
		pulses += (unsigned)magnitude[index];
		if (index < size / 2U)
			left += (unsigned)magnitude[index];
	}

	/* How many go left, when there is any. */
	if (pulses > 0U) {
		if (size == 16U) {
			table = media_opus_silk_split_16[pulses - 1U];
		} else if (size == 8U) {
			table = media_opus_silk_split_8[pulses - 1U];
		} else if (size == 4U) {
			table = media_opus_silk_split_4[pulses - 1U];
		} else {
			table = media_opus_silk_split_2[pulses - 1U];
		}

		/* Writes the share. */
		opus_writer_symbol(writer, table, 8, left);
	}

	/* Then each half. */
	test_write_split(writer, magnitude, size / 2U);
	test_write_split(writer, magnitude + size / 2U, size / 2U);
}

/* Writes a frame's symbols in the order of RFC 6716 Table 5. */
static void
test_write_frame(
	struct opus_writer *writer,
	const struct test_shape *shape,
	const struct test_frame *frame)
{
	int shifted[16];
	unsigned signal;
	unsigned wide;
	unsigned order;
	unsigned book;
	unsigned blocks;
	unsigned block;
	unsigned samples;
	unsigned kind;
	unsigned pulses;
	unsigned level;
	unsigned escape;
	unsigned index;
	unsigned magnitude;
	unsigned column;
	int bit;
	unsigned k;

	/* The type: the signal and the offset. */
	signal = frame->type / 2U;
	if (frame->active != 0) {
		opus_writer_symbol(writer, media_opus_silk_type_active, 8, frame->type - 2U);
	} else {
		opus_writer_symbol(writer, media_opus_silk_type_inactive, 8, frame->type);
	}

	/* The gains. */
	for (k = 0; k < shape->subframes; k++) {
		if (k == 0U && frame->independent != 0) {
			opus_writer_symbol(writer, media_opus_silk_gain_high[signal], 8, frame->gain_high);
			opus_writer_symbol(writer, media_opus_silk_gain_low, 8, frame->gain_low);
		} else {
			opus_writer_symbol(writer, media_opus_silk_gain_delta, 8, frame->gain_delta[k]);
		}
	}

	/* The LSFs. */
	wide = 0;
	order = 10;
	if (shape->rate == 16000U) {
		wide = 1;
		order = 16;
	}

	/* The first stage, by bandwidth and voicing. */
	kind = 2U * wide;
	if (signal == 2U)
		kind++;

	/* The first stage's vector. */
	opus_writer_symbol(writer, media_opus_silk_lsf_first[kind], 8, frame->lsf_first);
	for (k = 0; k < order; k++) {
		if (wide != 0U) {
			book = media_opus_silk_lsf_books_wb[frame->lsf_first][k];
		} else {
			book = media_opus_silk_lsf_books_nb[frame->lsf_first][k];
		}

		/* Each second-stage symbol, with its extension at either end. */
		opus_writer_symbol(writer, media_opus_silk_lsf_second[wide][book], 8, frame->lsf_second[k]);
		if (frame->lsf_second[k] == 0U || frame->lsf_second[k] == 8U)
			opus_writer_symbol(writer, media_opus_silk_lsf_extension, 8, frame->lsf_extension[k]);
	}

	/* Whether the first half is interpolated. */
	if (shape->subframes == 4U)
		opus_writer_symbol(writer, media_opus_silk_lsf_interpolation, 8, frame->interpolation);

	/* The pitch of a voiced frame. */
	if (signal == 2U) {
		if (frame->relative != 0)
			opus_writer_symbol(writer, media_opus_silk_lag_change, 8, frame->lag_delta);

		/* The lag in full when it is not relative, or after the escape. */
		if (frame->relative == 0 || frame->lag_delta == 0U) {
			opus_writer_symbol(writer, media_opus_silk_lag_high, 8, frame->lag_high);
			if (shape->rate == 8000U) {
				opus_writer_symbol(writer, media_opus_silk_lag_low_nb, 8, frame->lag_low);
			} else if (shape->rate == 12000U) {
				opus_writer_symbol(writer, media_opus_silk_lag_low_mb, 8, frame->lag_low);
			} else {
				opus_writer_symbol(writer, media_opus_silk_lag_low_wb, 8, frame->lag_low);
			}
		}

		/* The contour, by the frame's rate and length. */
		if (shape->rate == 8000U && shape->subframes == 4U) {
			opus_writer_symbol(writer, media_opus_silk_contour_nb_20, 8, frame->contour);
		} else if (shape->rate == 8000U) {
			opus_writer_symbol(writer, media_opus_silk_contour_nb_10, 8, frame->contour);
		} else if (shape->subframes == 4U) {
			opus_writer_symbol(writer, media_opus_silk_contour_20, 8, frame->contour);
		} else {
			opus_writer_symbol(writer, media_opus_silk_contour_10, 8, frame->contour);
		}

		/* The long-term filters. */
		opus_writer_symbol(writer, media_opus_silk_periodicity, 8, frame->periodicity);
		for (k = 0; k < shape->subframes; k++) {
			if (frame->periodicity == 0U) {
				opus_writer_symbol(writer, media_opus_silk_ltp_index_0, 8, frame->filter[k]);
			} else if (frame->periodicity == 1U) {
				opus_writer_symbol(writer, media_opus_silk_ltp_index_1, 8, frame->filter[k]);
			} else {
				opus_writer_symbol(writer, media_opus_silk_ltp_index_2, 8, frame->filter[k]);
			}
		}

		/* The filter's scale, when the frame has it. */
		if (frame->scaled != 0)
			opus_writer_symbol(writer, media_opus_silk_ltp_scale, 8, frame->scale);
	}

	/* The noise seed. */
	opus_writer_symbol(writer, media_opus_silk_seed, 8, frame->seed);

	/* The excitation: the rate level, the counts, the places, the LSBs, the signs. */
	kind = 0;
	if (signal == 2U)
		kind = 1;

	/* The rate level of the pulses. */
	opus_writer_symbol(writer, media_opus_silk_rate_level[kind], 8, frame->rate_level);
	samples = (shape->rate / 1000U) * 5U * shape->subframes;
	blocks = (samples + 15U) / 16U;
	for (block = 0; block < blocks; block++) {
		pulses = 0;
		for (k = 0; k < 16U; k++) {
			magnitude = (unsigned)abs(frame->raw[block * 16U + k]);
			pulses += magnitude >> frame->lsbs[block];
		}

		/* The count, escaped once for each least bit. */
		level = frame->rate_level;
		for (escape = 0; escape < frame->lsbs[block]; escape++) {
			opus_writer_symbol(writer, media_opus_silk_pulse_count[level], 8, 17);
			level = 9;
			if (escape + 1U >= 10U)
				level = 10;
		}

		/* The count that ends the escapes. */
		opus_writer_symbol(writer, media_opus_silk_pulse_count[level], 8, pulses);
	}

	/* Each block's split of its high parts. */
	for (block = 0; block < blocks; block++) {
		for (k = 0; k < 16U; k++)
			shifted[k] = abs(frame->raw[block * 16U + k]) >> frame->lsbs[block];

		/* Writes the split. */
		test_write_split(writer, shifted, 16);
	}

	/* The least bits. */
	for (block = 0; block < blocks; block++) {
		for (index = block * 16U; index < (block + 1U) * 16U; index++) {
			for (bit = (int)frame->lsbs[block] - 1; bit >= 0; bit--)
				opus_writer_symbol(writer, media_opus_silk_lsb, 8, (unsigned)(abs(frame->raw[index]) >> bit) & 1U);
		}
	}

	/* The signs. */
	for (block = 0; block < blocks; block++) {
		column = 0;
		for (k = 0; k < 16U; k++)
			column += (unsigned)(abs(frame->raw[block * 16U + k]) >> frame->lsbs[block]);

		/* The tables stop at 6. */
		if (column > 6U)
			column = 6;

		/* Each pulse's sign. */
		for (index = block * 16U; index < (block + 1U) * 16U; index++) {
			if (frame->raw[index] > 0)
				opus_writer_symbol(writer, media_opus_silk_sign[signal][frame->type % 2U][column], 8, 1);

			/* A negative one. */
			if (frame->raw[index] < 0)
				opus_writer_symbol(writer, media_opus_silk_sign[signal][frame->type % 2U][column], 8, 0);
		}
	}
}

/* Checks the excitation against RFC 6716 4.2.7.8.6 applied to the raw values written. */
static void
test_check_excitation(
	const struct media_opus_silk_frame *read,
	const struct test_shape *shape,
	const struct test_frame *written)
{
	uint32_t seed;
	long long value;
	long long offset;
	unsigned samples;
	unsigned index;
	int equal;

	/* The offset the frame's type gives. */
	offset = media_opus_silk_quantization_offset[written->type / 2U][written->type % 2U];
	samples = (shape->rate / 1000U) * 5U * shape->subframes;
	seed = written->seed;
	equal = 1;
	for (index = 0; index < samples; index++) {
		value = (long long)written->raw[index] * 256 + offset;
		if (written->raw[index] > 0)
			value -= 20;

		/* And the negative ones. */
		if (written->raw[index] < 0)
			value += 20;

		/* The generator turns some signs. */
		seed = seed * 196314165U + 907633515U;
		if ((seed & 0x80000000U) != 0U)
			value = -value;

		/* The pulse seeds the next. */
		seed += (uint32_t)written->raw[index];
		if (read->excitation[index] != value)
			equal = 0;
	}

	/* Nothing is past the frame. */
	for (index = samples; index < MEDIA_OPUS_SILK_SAMPLES; index++) {
		if (read->excitation[index] != 0)
			equal = 0;
	}

	/* Every value is as written. */
	test_check(equal != 0, "excitation", equal, 1);
}

/* Ends a frame, keeping the encoder's state after its last symbol. */
static size_t
test_finish(
	struct opus_writer *writer,
	unsigned char *bytes,
	uint32_t *range,
	int32_t *tell)
{
	size_t size;

	/* The state after the last symbol. */
	*range = writer->range;
	*tell = opus_writer_tell(writer);
	size = opus_writer_finish(writer, bytes, TEST_FRAME);
	test_check(size != 0, "finish", (long long)size, 1);

	/* The frame's length. */
	return size;
}

/* Reads a frame built here and checks that the decoder ends where the encoder did. */
static void
test_decode(
	const unsigned char *bytes,
	size_t size,
	unsigned rate,
	unsigned channels,
	unsigned milliseconds,
	struct media_opus_silk_history *history,
	struct media_opus_silk_layer *layer,
	uint32_t range,
	int32_t tell,
	const char *what)
{
	struct media_opus_range coder;
	int32_t used;

	/* Reads the layer. */
	media_opus_range_start(&coder, bytes, size);
	media_opus_silk_read(&coder, rate, channels, milliseconds, history, layer);
	used = media_opus_range_tell(&coder);
	test_check(coder.range == range, what, coder.range, range);
	test_check(used == tell, what, used, tell);
	test_check_layer(layer, rate, what);
}

/* Checks that every value of a layer is within its range. */
static void
test_check_layer(
	const struct media_opus_silk_layer *layer,
	unsigned rate,
	const char *what)
{
	const struct media_opus_silk_frame *frame;
	unsigned interval;
	unsigned channel;
	unsigned subframe;
	unsigned index;
	int inside;

	/* One to three intervals. */
	test_check(layer->intervals >= 1 && layer->intervals <= 3, what, layer->intervals, 1);
	inside = 1;
	for (interval = 0; interval < 3U; interval++) {
		for (channel = 0; channel < 2U; channel++) {
			frame = &layer->frame[interval][channel];
			if (frame->coded == 0)
				continue;

			/* Each subframe's gain and lag are in range. */
			for (subframe = 0; subframe < frame->subframes; subframe++) {
				if (frame->gain[subframe] <= 0)
					inside = 0;

				/* A voiced frame's lag is within the rate's range. */
				if (frame->voiced != 0 &&
				    (frame->lag[subframe] < (int)(rate / 500U) ||
				     frame->lag[subframe] > (int)(rate * 18U / 1000U)))
					inside = 0;
				if (frame->voiced == 0 && frame->lag[subframe] != 0)
					inside = 0;
			}

			/* One of the three scales. */
			if (frame->ltp_scale != 15565 &&
			    frame->ltp_scale != 12288 &&
			    frame->ltp_scale != 8192)
				inside = 0;

			/* Every excitation is within its bound. */
			for (index = 0; index < MEDIA_OPUS_SILK_SAMPLES; index++) {
				if (frame->excitation[index] > (1 << 23) || frame->excitation[index] < -(1 << 23))
					inside = 0;
			}
		}
	}

	/* The result. */
	test_check(inside != 0, what, inside, 1);
}

/*
 * A 40 ms stereo frame whose first interval is mid-only: the side frame of
 * the second is coded on its own, with no LTP scaling.  Then a mid-only 20 ms
 * frame puts the side channel's history at its start.
 */
static void
test_mid_only(
	void)
{
	static struct opus_writer writer;
	static unsigned char bytes[TEST_FRAME];
	static struct media_opus_silk_layer layer;
	struct media_opus_silk_history history[2];
	struct media_opus_silk_history start;
	struct test_frame frames[4];
	struct test_shape shape;
	uint32_t range;
	int32_t tell;
	unsigned coarse[2];
	unsigned offset[2];
	size_t size;
	int same;
	unsigned k;
	int difference;

	/* A wideband frame of 20 ms. */
	shape.rate = 16000;
	shape.subframes = 4;
	coarse[0] = 1;
	coarse[1] = 0;
	offset[0] = 2;
	offset[1] = 4;

	/* mid VAD 1 1, mid LBRR 0, side VAD 0 1, side LBRR 0. */
	opus_writer_start(&writer);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);
	opus_writer_bit(&writer, 0, 1);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);

	/* Interval 0: the weights, the mid-only flag set, the mid frame. */
	test_write_weights(&writer, 12, coarse, offset);
	opus_writer_symbol(&writer, media_opus_silk_mid_only, 8, 1);
	test_make(&frames[0], &shape, 1, 1);
	frames[0].scaled = 1;
	test_write_frame(&writer, &shape, &frames[0]);

	/* Interval 1: the weights, the mid frame against the one before, and the side frame on its own. */
	test_write_weights(&writer, 3, coarse, offset);
	test_make(&frames[1], &shape, 1, 0);
	frames[1].relative = 1;
	frames[1].lag_delta = 12;
	test_write_frame(&writer, &shape, &frames[1]);
	test_make(&frames[2], &shape, 1, 1);
	frames[2].type = 4;
	frames[2].gain_high = 2;
	frames[2].gain_low = 4;
	frames[2].lag_high = 10;
	frames[2].lag_low = 3;
	frames[2].contour = 0;
	test_write_frame(&writer, &shape, &frames[2]);
	size = test_finish(&writer, bytes, &range, &tell);
	test_keep(bytes, size);

	/* Reads it back. */
	media_opus_silk_history_reset(&history[0]);
	media_opus_silk_history_reset(&history[1]);
	test_decode(bytes, size, 16000, 2, 40, history, &layer, range, tell, "mid-only 40 ms");
	test_check(layer.intervals == 2, "intervals", layer.intervals, 2);
	test_check(layer.frame[0][1].coded == 0, "side left out", layer.frame[0][1].coded, 0);
	test_check(layer.frame[1][1].coded == 1, "side coded", layer.frame[1][1].coded, 1);
	test_check(layer.frame[1][1].ltp_scale == 15565, "no scaling symbol", layer.frame[1][1].ltp_scale, 15565);

	/* Gain index 20 (high 2, low 4), lag 10 * 8 + 3 + 32 with contour 0. */
	test_check(layer.frame[1][1].gain[0] == 1925120, "side gain", layer.frame[1][1].gain[0], 1925120);
	for (k = 0; k < 4U; k++)
		test_check(layer.frame[1][1].lag[k] == 115, "side lag", layer.frame[1][1].lag[k], 115);

	/* The weights by RFC 6716 4.2.7.1 with n = 12, i0 = 1, i1 = 2, i2 = 0, i3 = 4. */
	test_check(layer.weight[0][0] == 1033, "w0", layer.weight[0][0], 1033);
	test_check(layer.weight[0][1] == -1033, "w1", layer.weight[0][1], -1033);
	test_check_excitation(&layer.frame[1][1], &shape, &frames[2]);
	test_check_excitation(&layer.frame[0][0], &shape, &frames[0]);

	/* A 20 ms frame with a voiced side frame, then a mid-only one. */
	opus_writer_start(&writer);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);
	test_write_weights(&writer, 7, coarse, offset);
	test_make(&frames[0], &shape, 1, 1);
	frames[0].scaled = 1;
	test_write_frame(&writer, &shape, &frames[0]);
	test_make(&frames[1], &shape, 1, 1);
	frames[1].scaled = 1;
	test_write_frame(&writer, &shape, &frames[1]);
	size = test_finish(&writer, bytes, &range, &tell);
	test_decode(bytes, size, 16000, 2, 20, history, &layer, range, tell, "side voiced");
	test_check(history[1].first == 0 && history[1].voiced == 1, "side history read", history[1].voiced, 1);

	/* A mid frame without a side one, the side's history reset. */
	opus_writer_start(&writer);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);
	opus_writer_bit(&writer, 0, 1);
	opus_writer_bit(&writer, 0, 1);
	test_write_weights(&writer, 7, coarse, offset);
	opus_writer_symbol(&writer, media_opus_silk_mid_only, 8, 1);
	test_make(&frames[0], &shape, 0, 1);
	test_write_frame(&writer, &shape, &frames[0]);
	size = test_finish(&writer, bytes, &range, &tell);
	test_decode(bytes, size, 16000, 2, 20, history, &layer, range, tell, "mid-only 20 ms");
	media_opus_silk_history_reset(&start);
	difference = memcmp(&history[1], &start, sizeof(start));
	same = 0;
	if (difference == 0)
		same = 1;

	/* The history was reset. */
	test_check(same != 0, "side history reset", same, 1);
}

/*
 * A 40 ms stereo frame with LBRR frames, mid 0 and side 1 in the first
 * interval, mid 1 and side 0 (with its mid-only flag) in the second: the
 * regular frames read the same as without them, and the history too.
 */
static void
test_redundant(
	void)
{
	static struct opus_writer writer;
	static unsigned char bytes[TEST_FRAME];
	static unsigned char plain_bytes[TEST_FRAME];
	static struct media_opus_silk_layer layer;
	static struct media_opus_silk_layer plain;
	struct media_opus_silk_history history[2];
	struct media_opus_silk_history plain_history[2];
	struct media_opus_silk_history saved[2];
	struct test_frame regular[4];
	struct test_frame lbrr[2];
	struct test_shape shape;
	uint32_t range;
	uint32_t plain_range;
	int32_t tell;
	int32_t plain_tell;
	unsigned coarse[2];
	unsigned offset[2];
	size_t size;
	size_t plain_size;
	int same;
	unsigned interval;
	unsigned redundant;
	int independent;
	int relative;
	int difference;

	/* A wideband frame of 20 ms. */
	shape.rate = 16000;
	shape.subframes = 4;
	coarse[0] = 2;
	coarse[1] = 1;
	offset[0] = 1;
	offset[1] = 3;

	/* A first frame so that the history is not at its start. */
	opus_writer_start(&writer);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);
	test_write_weights(&writer, 8, coarse, offset);
	test_make(&regular[0], &shape, 1, 1);
	regular[0].scaled = 1;
	test_write_frame(&writer, &shape, &regular[0]);
	test_make(&regular[1], &shape, 1, 1);
	regular[1].scaled = 1;
	test_write_frame(&writer, &shape, &regular[1]);
	size = test_finish(&writer, bytes, &range, &tell);
	media_opus_silk_history_reset(&saved[0]);
	media_opus_silk_history_reset(&saved[1]);
	test_decode(bytes, size, 16000, 2, 40 / 2, saved, &layer, range, tell, "first frame");

	/* The regular frames of the second Opus frame. */
	for (interval = 0; interval < 2U; interval++) {
		/* The first interval's frames are coded on their own and scaled. */
		independent = 0;
		if (interval == 0U)
			independent = 1;

		/* The second's lags are relative to the first's. */
		relative = 0;
		if (interval == 1U)
			relative = 1;

		/* The interval's two frames. */
		test_make(&regular[2U * interval], &shape, 1, independent);
		test_make(&regular[2U * interval + 1U], &shape, 1, independent);
		regular[2U * interval].scaled = independent;
		regular[2U * interval + 1U].scaled = independent;
		regular[2U * interval].relative = relative;
		regular[2U * interval + 1U].relative = relative;
		regular[2U * interval].interpolation = 2;
		regular[2U * interval + 1U].interpolation = 1;
	}

	/* The LBRR frames. */
	test_make(&lbrr[0], &shape, 1, 1);
	lbrr[0].scaled = 1;
	test_make(&lbrr[1], &shape, 1, 1);
	lbrr[1].scaled = 1;

	/* Without and with LBRR frames. */
	for (redundant = 0; redundant < 2U; redundant++) {
		opus_writer_start(&writer);
		opus_writer_bit(&writer, 1, 1);
		opus_writer_bit(&writer, 1, 1);
		opus_writer_bit(&writer, (int)redundant, 1);
		opus_writer_bit(&writer, 1, 1);
		opus_writer_bit(&writer, 1, 1);
		opus_writer_bit(&writer, (int)redundant, 1);
		if (redundant != 0U) {
			/* Mid's flags are 2 (interval 1), side's 1 (interval 0); a symbol is one less. */
			opus_writer_symbol(&writer, media_opus_silk_lbrr_40, 8, 1);
			opus_writer_symbol(&writer, media_opus_silk_lbrr_40, 8, 0);

			/* Interval 0: the side LBRR frame only. */
			test_write_frame(&writer, &shape, &lbrr[0]);

			/* Interval 1: the mid one, with its weights and the mid-only flag. */
			test_write_weights(&writer, 4, coarse, offset);
			opus_writer_symbol(&writer, media_opus_silk_mid_only, 8, 1);
			test_write_frame(&writer, &shape, &lbrr[1]);
		}

		/* The regular frames, with their weights. */
		for (interval = 0; interval < 2U; interval++) {
			test_write_weights(&writer, 12U + interval, coarse, offset);
			test_write_frame(&writer, &shape, &regular[2U * interval]);
			test_write_frame(&writer, &shape, &regular[2U * interval + 1U]);
		}

		/* The one without LBRR frames is the plain packet. */
		if (redundant == 0U) {
			plain_size = test_finish(&writer, plain_bytes, &plain_range, &plain_tell);
		} else {
			size = test_finish(&writer, bytes, &range, &tell);
		}
	}

	/* Keeps the packet that has them. */
	test_keep(bytes, size);
	memcpy(history, saved, sizeof(history));
	memcpy(plain_history, saved, sizeof(plain_history));
	test_decode(plain_bytes, plain_size, 16000, 2, 40, plain_history, &plain, plain_range, plain_tell, "without LBRR");
	test_decode(bytes, size, 16000, 2, 40, history, &layer, range, tell, "with LBRR");
	difference = memcmp(layer.frame, plain.frame, sizeof(layer.frame));
	if (difference == 0)
		difference = memcmp(layer.weight, plain.weight, sizeof(layer.weight));

	/* Whether both are the same. */
	same = 0;
	if (difference == 0)
		same = 1;

	/* The frames are as without them. */
	test_check(same != 0, "LBRR leaves the frames alone", same, 1);

	/* And the history the same. */
	difference = memcmp(history, plain_history, sizeof(history));
	same = 0;
	if (difference == 0)
		same = 1;

	/* And so is the history. */
	test_check(same != 0, "LBRR leaves the history alone", same, 1);
	test_check(layer.frame[0][0].interpolated == 1, "interpolated after history", layer.frame[0][0].interpolated, 1);
	test_check_excitation(&layer.frame[1][1], &shape, &regular[3]);
}

/*
 * Two 10 ms mono frames read with the same history: the second frame's first
 * gain is coded on its own, and limited by the last one of the first.
 */
static void
test_short_frames(
	void)
{
	static struct opus_writer writer;
	static unsigned char bytes[TEST_FRAME];
	static struct media_opus_silk_layer layer;
	struct media_opus_silk_history history[2];
	struct test_frame frame;
	struct test_shape shape;
	uint32_t range;
	int32_t tell;
	size_t size;

	/* A narrowband frame of 10 ms. */
	shape.rate = 8000;
	shape.subframes = 2;
	media_opus_silk_history_reset(&history[0]);
	media_opus_silk_history_reset(&history[1]);

	/* One unvoiced frame with chosen gains. */
	opus_writer_start(&writer);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);
	test_make(&frame, &shape, 0, 1);
	frame.gain_high = 4;
	frame.gain_low = 3;
	frame.gain_delta[1] = 4;
	test_write_frame(&writer, &shape, &frame);
	size = test_finish(&writer, bytes, &range, &tell);
	test_keep(bytes, size);
	test_decode(bytes, size, 8000, 1, 10, history, &layer, range, tell, "first 10 ms");
	test_check(layer.frame[0][0].subframes == 2, "subframes", layer.frame[0][0].subframes, 2);
	test_check(layer.frame[0][0].interpolated == 0, "10 ms is not interpolated", layer.frame[0][0].interpolated, 0);

	/* Index 35 (high 4, low 3), then a change of 0. */
	test_check(layer.frame[0][0].gain[0] == 20316160, "gain 35", layer.frame[0][0].gain[0], 20316160);
	test_check(layer.frame[0][0].gain[1] == 20316160, "gain 35 again", layer.frame[0][0].gain[1], 20316160);

	/* Index 10 (high 1, low 2) raised to 35 - 16 = 19. */
	opus_writer_start(&writer);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);
	test_make(&frame, &shape, 0, 1);
	frame.gain_high = 1;
	frame.gain_low = 2;
	frame.gain_delta[1] = 4;
	test_write_frame(&writer, &shape, &frame);
	size = test_finish(&writer, bytes, &range, &tell);
	test_decode(bytes, size, 8000, 1, 10, history, &layer, range, tell, "second 10 ms");
	test_check(layer.frame[0][0].gain[0] == 1646592, "gain 19", layer.frame[0][0].gain[0], 1646592);
	test_check_excitation(&layer.frame[0][0], &shape, &frame);
}

/*
 * A 10 ms MB frame codes 128 samples and keeps 120; a block with 3 LSB bits
 * and one with 10, which reads the last rate level.
 */
static void
test_block_edges(
	void)
{
	static struct opus_writer writer;
	static unsigned char bytes[TEST_FRAME];
	static struct media_opus_silk_layer layer;
	struct media_opus_silk_history history[2];
	struct test_frame frame;
	struct test_shape shape;
	uint32_t range;
	int32_t tell;
	size_t size;
	unsigned index;

	/* A medium band frame of 10 ms. */
	shape.rate = 12000;
	shape.subframes = 2;
	media_opus_silk_history_reset(&history[0]);

	/* A voiced frame with pulses set by hand. */
	opus_writer_start(&writer);
	opus_writer_bit(&writer, 1, 1);
	opus_writer_bit(&writer, 0, 1);
	test_make(&frame, &shape, 1, 1);
	frame.scaled = 1;
	memset(frame.raw, 0, sizeof(frame.raw));
	for (index = 0; index < 16U; index++)
		frame.raw[index] = (int)(index % 2U) * 2 - 1;

	/* The first block has 3 least bits. */
	frame.lsbs[0] = 3;
	for (index = 0; index < 16U; index++)
		frame.raw[index] *= 8 + (int)(index % 8U);

	/* The second block is zeros but a few large pulses. */
	for (index = 16; index < 32U; index++)
		frame.raw[index] = 0;

	/* With 10 least bits. */
	frame.lsbs[1] = 10;
	frame.raw[16] = 3 * 1024 + 517;
	frame.raw[17] = -(2 * 1024 + 1);
	frame.raw[31] = 5;
	for (index = 112; index < 128U; index++)
		frame.raw[index] = -1;

	/* Writes it and reads it back. */
	test_write_frame(&writer, &shape, &frame);
	size = test_finish(&writer, bytes, &range, &tell);
	test_keep(bytes, size);
	test_decode(bytes, size, 12000, 1, 10, history, &layer, range, tell, "MB 10 ms");
	test_check_excitation(&layer.frame[0][0], &shape, &frame);
}

/* Values that follow from the specification's text by hand. */
static void
test_numbers(
	void)
{
	static const int32_t expected[10] = {
		1536, 4480, 7680, 10624, 13824, 16896, 20096, 23040, 26368, 29184
	};
	int16_t lsf[16];
	int32_t values[16];
	int second[16];
	const int16_t *spacing;
	int32_t below;
	int32_t above;
	unsigned order;
	unsigned round;
	unsigned k;
	int kept;

	/* The first and last gain (RFC 6716 4.2.7.4). */
	test_check(media_opus_silk_gain(0) == 81920, "gain 0", media_opus_silk_gain(0), 81920);
	test_check(media_opus_silk_gain(63) == 1686110208, "gain 63", media_opus_silk_gain(63), 1686110208);

	/* NB, first-stage vector 0 with no residual: the codebook times 128. */
	memset(second, 0, sizeof(second));
	media_opus_silk_lsf(10, 0, second, lsf);
	for (k = 0; k < 10U; k++)
		test_check(lsf[k] == expected[k], "LSF of the codebook", lsf[k], expected[k]);

	/* An index of 4 at the end: it is past 32767 and moved back to 32768 - 461. */
	second[9] = 4;
	media_opus_silk_lsf(10, 0, second, lsf);
	test_check(lsf[9] == 32307, "LSF 9 up", lsf[9], 32307);
	test_check(lsf[8] == 29585, "LSF 8 up", lsf[8], 29585);
	test_check(lsf[7] == 24956, "LSF 7 up", lsf[7], 24956);
	test_check(lsf[0] == 1547, "LSF 0 up", lsf[0], 1547);

	/* The same downward: the residual rounds down and the quotient toward 0. */
	second[9] = -4;
	media_opus_silk_lsf(10, 0, second, lsf);
	test_check(lsf[9] == 24034, "LSF 9 down", lsf[9], 24034);
	test_check(lsf[8] == 23144, "LSF 8 down", lsf[8], 23144);

	/* Spaced LSFs keep their least distances whatever came in. */
	for (round = 0; round < 4000U; round++) {
		order = 10;
		spacing = media_opus_silk_lsf_spacing_nb;
		if (round % 2U != 0U) {
			order = 16;
			spacing = media_opus_silk_lsf_spacing_wb;
		}

		/* Random values, some of them crowded low. */
		for (k = 0; k < order; k++) {
			values[k] = (int32_t)(test_random() % 32768U);
			if (round % 4U >= 2U)
				values[k] = (int32_t)(test_random() % 200U);
		}

		/* Stabilizes them. */
		media_opus_silk_stabilize(order, values);
		kept = 1;
		below = 0;
		for (k = 0; k <= order; k++) {
			above = 32768;
			if (k < order)
				above = values[k];

			/* The distance from the one below. */
			if (above - below < spacing[k])
				kept = 0;

			/* The next one is measured from this one. */
			below = above;
		}

		/* Every distance was kept. */
		test_check(kept != 0, "spacing kept", kept, 1);
	}
}

/* The LPC filter, in double, of the polynomials of the cosines of the angles. */
static void
test_filter(
	unsigned order,
	const double *cosines,
	double *filter)
{
	double p[20];
	double q[20];
	unsigned half;
	unsigned degree;
	unsigned k;
	unsigned j;

	/* P with the even cosines and (1 + 1/z), Q with the odd ones and (1 - 1/z). */
	half = order / 2U;
	memset(p, 0, sizeof(p));
	memset(q, 0, sizeof(q));
	p[0] = 1.0;
	p[1] = 1.0;
	q[0] = 1.0;
	q[1] = -1.0;
	degree = 1;
	for (k = 0; k < half; k++) {
		for (j = degree + 2U; j >= 1U; j--) {
			p[j] += -2.0 * cosines[2U * k] * p[j - 1U];
			q[j] += -2.0 * cosines[2U * k + 1U] * q[j - 1U];
			if (j >= 2U) {
				p[j] += p[j - 2U];
				q[j] += q[j - 2U];
			}
		}

		/* Two more degrees. */
		degree += 2U;
	}

	/* The filter from both polynomials. */
	for (k = 0; k < order; k++)
		filter[k] = -(p[k + 1U] + q[k + 1U]) / 2.0;
}

/* Says whether a filter would be left alone by the expansions: small, and of a modest gain. */
static int
test_modest(
	unsigned order,
	const double *filter)
{
	double row[16];
	double next[16];
	double reflection;
	double inverse_gain;
	double response;
	double largest;
	unsigned m;
	unsigned n;
	unsigned k;
	double magnitude;

	/* The sum and the largest magnitude of the coefficients. */
	largest = 0.0;
	response = 0.0;
	for (k = 0; k < order; k++) {
		response += filter[k];

		/* The largest magnitude so far. */
		magnitude = fabs(filter[k]);
		if (magnitude > largest)
			largest = magnitude;
	}

	/* Too large for the fixed point, or too near 1 at 0 Hz. */
	if (largest * 4096.0 > 32000.0 || response > 0.99)
		return 0;

	/* The step-down recursion gives the reflections. */
	memcpy(row, filter, order * sizeof(row[0]));
	inverse_gain = 1.0;
	for (m = order; m > 0U; m--) {
		reflection = -row[m - 1U];

		/* A reflection near 1 is nearly unstable. */
		magnitude = fabs(reflection);
		if (magnitude > 0.999)
			return 0;

		/* The inverse prediction gain. */
		inverse_gain *= 1.0 - reflection * reflection;
		for (n = 0; n + 1U < m; n++)
			next[n] = (row[n] - row[m - n - 2U] * reflection) / (1.0 - reflection * reflection);

		/* The filter of one order less. */
		memcpy(row, next, sizeof(row));
	}

	/* Too large a gain. */
	if (inverse_gain < 0.001)
		return 0;

	/* Modest. */
	return 1;
}

/*
 * The LPC filter of LSFs against the polynomials in double, where no
 * bandwidth expansion applies: with the cosine of RFC 6716 Table 28 and
 * linear interpolation, to within rounding, and with the true cosine, to
 * within what the table's interpolation allows.
 */
static void
test_coefficients(
	void)
{
	double cosines[16];
	double table[16];
	double filter[16];
	double near[16];
	double distance;
	double worst;
	double worst_table;
	int16_t lsf[16];
	int16_t lpc[16];
	unsigned order;
	unsigned round;
	unsigned compared;
	unsigned at;
	unsigned k;
	int step;
	int modest;

	/* Nothing is compared yet. */
	compared = 0;
	worst = 0.0;
	worst_table = 0.0;
	for (round = 0; round < 2000U; round++) {
		order = 10;
		if (round % 2U != 0U)
			order = 16;

		/* Evenly spread LSFs with some jitter. */
		step = 32768 / (int)(order + 1U);
		for (k = 0; k < order; k++)
			lsf[k] = (int16_t)(step * (int)(k + 1U) + (int)(test_random() % (unsigned)(step * 6 / 10)) - step * 3 / 10);

		/* The cosines, exact and from the table. */
		for (k = 0; k < order; k++) {
			cosines[k] = cos(3.14159265358979323846 * (double)lsf[k] / 32768.0);
			at = (unsigned)lsf[k] >> 8;
			table[k] = ((double)media_opus_silk_cosine[at] * (double)(256 - (lsf[k] & 255)) +
			    (double)media_opus_silk_cosine[at + 1U] * (double)(lsf[k] & 255)) / (256.0 * 4096.0);
		}

		/* Both filters in double. */
		test_filter(order, cosines, filter);
		test_filter(order, table, near);
		modest = test_modest(order, filter);
		if (modest == 0)
			continue;

		/* The fixed point filter, and how far it is from them. */
		media_opus_silk_lpc(order, lsf, lpc);
		for (k = 0; k < order; k++) {
			distance = fabs((double)lpc[k] / 4096.0 - filter[k]) * 4096.0;
			if (distance > worst)
				worst = distance;

			/* And from the one with the table's cosines. */
			distance = fabs((double)lpc[k] / 4096.0 - near[k]) * 4096.0;
			if (distance > worst_table)
				worst_table = distance;
		}

		/* One more filter compared. */
		compared++;
	}

	/* Reports the worst. */
	printf("LPC against double: %u filters, worst %.2f of 1/4096, %.2f with the table's cosine\n", compared, worst, worst_table);
	test_check(compared >= 200U, "filters compared", compared, 200);
	test_check(worst <= 8.0, "LPC against the true cosine", (long long)(worst * 100.0), 800);
	test_check(worst_table <= 2.0, "LPC against the table's cosine", (long long)(worst_table * 100.0), 200);
}

/* Frames with a byte changed or cut short read within every range. */
static void
test_damage(
	void)
{
	static unsigned char bytes[TEST_FRAME];
	static struct media_opus_silk_layer layer;
	static const unsigned rates[3] = { 8000, 12000, 16000 };
	static const unsigned lengths[4] = { 10, 20, 40, 60 };
	struct media_opus_silk_history history[2];
	struct media_opus_range coder;
	unsigned which;
	unsigned rate;
	unsigned channels;
	unsigned milliseconds;
	unsigned round;
	size_t size;
	size_t at;

	/* Needs frames to damage. */
	test_check(test_kept_count > 0, "frames to damage", test_kept_count, 1);
	media_opus_silk_history_reset(&history[0]);
	media_opus_silk_history_reset(&history[1]);
	for (round = 0; round < TEST_DAMAGED; round++) {
		which = test_random() % test_kept_count;
		size = test_kept_size[which];
		memcpy(bytes, test_kept[which], size);
		if (round % 2U == 0U) {
			at = test_random() % size;
			bytes[at] ^= (unsigned char)(1U + test_random() % 255U);
		} else {
			size = test_random() % (size + 1U);
		}

		/* A rate, a channel count and a length at random. */
		rate = rates[test_random() % 3U];
		channels = 1U + test_random() % 2U;
		milliseconds = lengths[test_random() % 4U];
		media_opus_range_start(&coder, bytes, size);
		media_opus_silk_read(&coder, rate, channels, milliseconds, history, &layer);
		test_check_layer(&layer, rate, "damaged");
	}
}

/*
 * The SILK-only packets of the vectors: the range after the last frame's SILK
 * layer is the packet's final range, except where a redundant frame follows.
 */
static void
test_vectors(
	const char *directory)
{
	static struct media_opus_silk_layer layer;
	struct media_opus_silk_history history[2];
	struct media_opus_packet packet;
	struct media_opus_range coder;
	struct opus_vector vector;
	const unsigned char *data;
	unsigned long packets;
	unsigned long compared;
	unsigned long excluded;
	unsigned long mismatched;
	uint32_t range;
	uint32_t final;
	unsigned number;
	unsigned frame;
	unsigned rate;
	size_t size;
	size_t length;
	int32_t tell;
	int redundant;
	int opened;
	int more;
	int parsed;

	/* Nothing is counted yet. */
	packets = 0;
	compared = 0;
	excluded = 0;
	mismatched = 0;
	for (number = 1; number <= 12U; number++) {
		/* The vector's files. */
		opened = opus_vector_open(&vector, directory, number);
		if (opened != 0) {
			test_check(0, "open vector", number, 0);
			continue;
		}

		/* Each vector's stream starts from a reset. */
		media_opus_silk_history_reset(&history[0]);
		media_opus_silk_history_reset(&history[1]);
		for (;;) {
			/* The next packet. */
			more = opus_vector_next(&vector, &data, &size, &range);
			if (more == 0)
				break;

			/* Only packets of SILK alone. */
			parsed = media_opus_packet_read(data, size, &packet);
			if (parsed != 0 || packet.mode != MEDIA_OPUS_SILK)
				continue;

			/* Counts it and takes its band's rate. */
			packets++;
			rate = 8000;
			if (packet.bandwidth == MEDIA_OPUS_MEDIUM)
				rate = 12000;

			/* The wide band's. */
			if (packet.bandwidth == MEDIA_OPUS_WIDE)
				rate = 16000;

			/* Each frame in turn; the last one's range is the packet's. */
			final = 0;
			redundant = 0;
			for (frame = 0; frame < packet.count; frame++) {
				length = packet.length[frame];
				final = 0;
				redundant = 0;
				if (length <= 1U)
					continue;

				/* Keeps it to damage, and reads its SILK layer. */
				test_keep(data + packet.offset[frame], length);
				media_opus_range_start(&coder, data + packet.offset[frame], length);
				media_opus_silk_read(&coder, rate, packet.channels, packet.samples / 48U, history, &layer);
				test_check_layer(&layer, rate, "vector");
				tell = media_opus_range_tell(&coder);
				final = coder.range;
				if (tell + 17 <= (int32_t)(8U * length))
					redundant = 1;
			}

			/* A redundant frame changes the packet's range. */
			if (redundant != 0) {
				excluded++;
				continue;
			}

			/* Otherwise the two ranges have to be equal. */
			compared++;
			if (final != range)
				mismatched++;
		}

		/* Done with the vector. */
		opus_vector_close(&vector);
	}

	/* Reports the vectors. */
	printf("vectors: %lu SILK-only packets, %lu compared, %lu with a redundant frame, %lu differ\n", packets, compared, excluded, mismatched);
	test_check(mismatched == 0, "final range", (long long)mismatched, 0);
	test_check(compared >= TEST_PACKETS_LEAST, "packets compared", (long long)compared, (long long)TEST_PACKETS_LEAST);
}

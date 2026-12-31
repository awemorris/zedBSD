/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables of the SILK layer of Opus (opus-silk-tables.c): the probability
 * tables of its symbols and the numbers the symbols stand for.
 */

#ifndef LIBMEDIA_OPUS_SILK_TABLES_H
#define LIBMEDIA_OPUS_SILK_TABLES_H

#include <stdint.h>

extern const unsigned char media_opus_silk_lbrr_40[3];
extern const unsigned char media_opus_silk_lbrr_60[7];
extern const unsigned char media_opus_silk_stereo_first[25];
extern const unsigned char media_opus_silk_stereo_second[3];
extern const unsigned char media_opus_silk_stereo_third[5];
extern const int16_t media_opus_silk_stereo_weights[16];
extern const unsigned char media_opus_silk_mid_only[2];
extern const unsigned char media_opus_silk_type_inactive[2];
extern const unsigned char media_opus_silk_type_active[4];
extern const unsigned char media_opus_silk_gain_high[3][8];
extern const unsigned char media_opus_silk_gain_low[8];
extern const unsigned char media_opus_silk_gain_delta[41];
extern const unsigned char media_opus_silk_lsf_first[4][32];
extern const unsigned char media_opus_silk_lsf_second[2][8][9];
extern const unsigned char media_opus_silk_lsf_books_nb[32][10];
extern const unsigned char media_opus_silk_lsf_books_wb[32][16];
extern const unsigned char media_opus_silk_lsf_extension[7];
extern const unsigned char media_opus_silk_lsf_predictors_nb[2][9];
extern const unsigned char media_opus_silk_lsf_predictors_wb[2][15];
extern const unsigned char media_opus_silk_lsf_select_nb[32][9];
extern const unsigned char media_opus_silk_lsf_select_wb[32][15];
extern const unsigned char media_opus_silk_lsf_codebook_nb[32][10];
extern const unsigned char media_opus_silk_lsf_codebook_wb[32][16];
extern const int16_t media_opus_silk_lsf_spacing_nb[11];
extern const int16_t media_opus_silk_lsf_spacing_wb[17];
extern const unsigned char media_opus_silk_lsf_interpolation[5];
extern const unsigned char media_opus_silk_lsf_order_nb[10];
extern const unsigned char media_opus_silk_lsf_order_wb[16];
extern const int16_t media_opus_silk_cosine[129];
extern const unsigned char media_opus_silk_lag_high[32];
extern const unsigned char media_opus_silk_lag_low_nb[4];
extern const unsigned char media_opus_silk_lag_low_mb[6];
extern const unsigned char media_opus_silk_lag_low_wb[8];
extern const unsigned char media_opus_silk_lag_change[21];
extern const unsigned char media_opus_silk_contour_nb_10[3];
extern const unsigned char media_opus_silk_contour_nb_20[11];
extern const unsigned char media_opus_silk_contour_10[12];
extern const unsigned char media_opus_silk_contour_20[34];
extern const signed char media_opus_silk_lag_offsets_nb_10[3][2];
extern const signed char media_opus_silk_lag_offsets_nb_20[11][4];
extern const signed char media_opus_silk_lag_offsets_10[12][2];
extern const signed char media_opus_silk_lag_offsets_20[34][4];
extern const unsigned char media_opus_silk_periodicity[3];
extern const unsigned char media_opus_silk_ltp_index_0[8];
extern const unsigned char media_opus_silk_ltp_index_1[16];
extern const unsigned char media_opus_silk_ltp_index_2[32];
extern const signed char media_opus_silk_ltp_taps_0[8][5];
extern const signed char media_opus_silk_ltp_taps_1[16][5];
extern const signed char media_opus_silk_ltp_taps_2[32][5];
extern const unsigned char media_opus_silk_ltp_scale[3];
extern const unsigned char media_opus_silk_seed[4];
extern const unsigned char media_opus_silk_rate_level[2][9];
extern const unsigned char media_opus_silk_pulse_count[11][18];
extern const unsigned char media_opus_silk_split_16[16][17];
extern const unsigned char media_opus_silk_split_8[16][17];
extern const unsigned char media_opus_silk_split_4[16][17];
extern const unsigned char media_opus_silk_split_2[16][17];
extern const unsigned char media_opus_silk_lsb[2];
extern const unsigned char media_opus_silk_sign[3][2][7][2];
extern const int16_t media_opus_silk_quantization_offset[3][2];

#endif

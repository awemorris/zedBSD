/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The numeric tables of the CELT layer's reading of the energy, the
 * time-frequency changes and the bit allocation.  Values only.
 */

#include "opus-celt-tables.h"

/*
 * The edges of the bands at 2.5 ms; a frame of 120 << shift samples has
 * each edge shifted left by shift.
 *
 * Values referenced: RFC 6716 Table 55.
 */
const unsigned char media_opus_celt_edges[MEDIA_OPUS_BANDS + 1U] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12,
	14, 16, 20, 24, 28, 34, 40, 48, 60, 78, 100,
};

/*
 * The mean energy of each band.
 *
 * Values referenced: RFC 6716 Appendix A celt/quant_bands.c (eMeans).
 */
const signed char media_opus_celt_means[MEDIA_OPUS_BANDS] = {
	103, 100, 92, 85, 81, 77, 72, 70, 78, 75, 73,
	71, 78, 74, 69, 72, 70, 74, 76, 71, 60,
};

/*
 * The time prediction of the coarse energy for each frame length.
 *
 * Values referenced: RFC 6716 Appendix A celt/quant_bands.c (pred_coef).
 */
const unsigned short media_opus_celt_alpha[MEDIA_OPUS_CELT_SHIFTS] = {
	29440, 26112, 21248, 16384,
};

/*
 * The frequency prediction of the coarse energy for each frame length.
 *
 * Values referenced: RFC 6716 Appendix A celt/quant_bands.c (beta_coef).
 */
const unsigned short media_opus_celt_beta[MEDIA_OPUS_CELT_SHIFTS] = {
	30147, 22282, 12124, 6554,
};

/*
 * The Laplace model of the coarse energy: for each band the chance of
 * zero and the decay of the others.
 *
 * Values referenced: RFC 6716 Appendix A celt/quant_bands.c (e_prob_model).
 */
const unsigned char media_opus_celt_laplace[MEDIA_OPUS_CELT_SHIFTS][2][MEDIA_OPUS_CELT_LAPLACE] = {
	{
		{
			72, 127, 65, 129, 66, 128, 65, 128, 64, 128, 62, 128, 64, 128,
			64, 128, 92, 78, 92, 79, 92, 78, 90, 79, 116, 41, 115, 40,
			114, 40, 132, 26, 132, 26, 145, 17, 161, 12, 176, 10, 177, 11,
		},
		{
			24, 179, 48, 138, 54, 135, 54, 132, 53, 134, 56, 133, 55, 132,
			55, 132, 61, 114, 70, 96, 74, 88, 75, 88, 87, 74, 89, 66,
			91, 67, 100, 59, 108, 50, 120, 40, 122, 37, 97, 43, 78, 50,
		},
	},
	{
		{
			83, 78, 84, 81, 88, 75, 86, 74, 87, 71, 90, 73, 93, 74,
			93, 74, 109, 40, 114, 36, 117, 34, 117, 34, 143, 17, 145, 18,
			146, 19, 162, 12, 165, 10, 178, 7, 189, 6, 190, 8, 177, 9,
		},
		{
			23, 178, 54, 115, 63, 102, 66, 98, 69, 99, 74, 89, 71, 91,
			73, 91, 78, 89, 86, 80, 92, 66, 93, 64, 102, 59, 103, 60,
			104, 60, 117, 52, 123, 44, 138, 35, 133, 31, 97, 38, 77, 45,
		},
	},
	{
		{
			61, 90, 93, 60, 105, 42, 107, 41, 110, 45, 116, 38, 113, 38,
			112, 38, 124, 26, 132, 27, 136, 19, 140, 20, 155, 14, 159, 16,
			158, 18, 170, 13, 177, 10, 187, 8, 192, 6, 175, 9, 159, 10,
		},
		{
			21, 178, 59, 110, 71, 86, 75, 85, 84, 83, 91, 66, 88, 73,
			87, 72, 92, 75, 98, 72, 105, 58, 107, 54, 115, 52, 114, 55,
			112, 56, 129, 51, 132, 40, 150, 33, 140, 29, 98, 35, 77, 42,
		},
	},
	{
		{
			42, 121, 96, 66, 108, 43, 111, 40, 117, 44, 123, 32, 120, 36,
			119, 33, 127, 33, 134, 34, 139, 21, 147, 23, 152, 20, 158, 25,
			154, 26, 166, 21, 173, 16, 184, 13, 184, 10, 150, 13, 139, 15,
		},
		{
			22, 178, 63, 114, 74, 82, 84, 83, 92, 82, 103, 62, 96, 72,
			96, 67, 101, 73, 107, 72, 113, 55, 118, 52, 125, 52, 118, 52,
			117, 55, 135, 49, 137, 39, 157, 32, 145, 29, 97, 33, 77, 40,
		},
	},
};

/*
 * The most bits of each band: rows are 2 * shift + channels - 1.
 *
 * Values referenced: RFC 6716 Appendix A celt/static_modes_float.h
 * (cache_caps50).
 */
const unsigned char media_opus_celt_caps[2U * MEDIA_OPUS_CELT_SHIFTS][MEDIA_OPUS_BANDS] = {
	{
		224, 224, 224, 224, 224, 224, 224, 224, 160, 160, 160,
		160, 185, 185, 185, 178, 178, 168, 134, 61, 37,
	},
	{
		224, 224, 224, 224, 224, 224, 224, 224, 240, 240, 240,
		240, 207, 207, 207, 198, 198, 183, 144, 66, 40,
	},
	{
		160, 160, 160, 160, 160, 160, 160, 160, 185, 185, 185,
		185, 193, 193, 193, 183, 183, 172, 138, 64, 38,
	},
	{
		240, 240, 240, 240, 240, 240, 240, 240, 207, 207, 207,
		207, 204, 204, 204, 193, 193, 180, 143, 66, 40,
	},
	{
		185, 185, 185, 185, 185, 185, 185, 185, 193, 193, 193,
		193, 193, 193, 193, 183, 183, 172, 138, 65, 39,
	},
	{
		207, 207, 207, 207, 207, 207, 207, 207, 204, 204, 204,
		204, 201, 201, 201, 188, 188, 176, 141, 66, 40,
	},
	{
		193, 193, 193, 193, 193, 193, 193, 193, 193, 193, 193,
		193, 194, 194, 194, 184, 184, 173, 139, 65, 39,
	},
	{
		204, 204, 204, 204, 204, 204, 204, 204, 201, 201, 201,
		201, 198, 198, 198, 187, 187, 175, 140, 66, 40,
	},
};

/*
 * The static allocation: a row for each band, a column for each quality.
 *
 * Values referenced: RFC 6716 Table 57.
 */
const unsigned char media_opus_celt_allocation[MEDIA_OPUS_BANDS][MEDIA_OPUS_CELT_QUALITIES] = {
	{ 0, 90, 110, 118, 126, 134, 144, 152, 162, 172, 200 },
	{ 0, 80, 100, 110, 119, 127, 137, 145, 155, 165, 200 },
	{ 0, 75, 90, 103, 112, 120, 130, 138, 148, 158, 200 },
	{ 0, 69, 84, 93, 104, 114, 124, 132, 142, 152, 200 },
	{ 0, 63, 78, 86, 95, 103, 113, 123, 133, 143, 200 },
	{ 0, 56, 71, 80, 89, 97, 107, 117, 127, 137, 200 },
	{ 0, 49, 65, 75, 83, 91, 101, 111, 121, 131, 200 },
	{ 0, 40, 58, 70, 78, 85, 95, 105, 115, 125, 200 },
	{ 0, 34, 51, 65, 72, 78, 88, 98, 108, 118, 198 },
	{ 0, 29, 45, 59, 66, 72, 82, 92, 102, 112, 193 },
	{ 0, 20, 39, 53, 60, 66, 76, 86, 96, 106, 188 },
	{ 0, 18, 32, 47, 54, 60, 70, 80, 90, 100, 183 },
	{ 0, 10, 26, 40, 47, 54, 64, 74, 84, 94, 178 },
	{ 0, 0, 20, 31, 39, 47, 57, 67, 77, 87, 173 },
	{ 0, 0, 12, 23, 32, 41, 51, 61, 71, 81, 168 },
	{ 0, 0, 0, 15, 25, 35, 45, 55, 65, 75, 163 },
	{ 0, 0, 0, 4, 17, 29, 39, 49, 59, 69, 158 },
	{ 0, 0, 0, 0, 12, 23, 33, 43, 53, 63, 153 },
	{ 0, 0, 0, 0, 1, 16, 26, 36, 46, 56, 148 },
	{ 0, 0, 0, 0, 0, 10, 15, 20, 30, 45, 129 },
	{ 0, 0, 0, 0, 0, 1, 1, 1, 1, 20, 104 },
};

/*
 * The time-frequency changes: not transient then transient, then for each
 * frame length the two choices with tf_select 0 and 1.
 *
 * Values referenced: RFC 6716 Table 60, Table 61, Table 62 and Table 63.
 */
const signed char media_opus_celt_changes[2][MEDIA_OPUS_CELT_SHIFTS][2][2] = {
	{
		{ { 0, -1 }, { 0, -1 } },
		{ { 0, -1 }, { 0, -2 } },
		{ { 0, -2 }, { 0, -3 } },
		{ { 0, -2 }, { 0, -3 } },
	},
	{
		{ { 0, -1 }, { 0, -1 } },
		{ { 1, 0 }, { 1, -1 } },
		{ { 2, 0 }, { 1, -1 } },
		{ { 3, 0 }, { 1, -1 } },
	},
};

/*
 * Eight times the base-2 logarithm of the width of each band of RFC 6716
 * Table 55, rounded up.
 */
const unsigned char media_opus_celt_log_widths[MEDIA_OPUS_BANDS] = {
	0, 0, 0, 0, 0, 0, 0, 0, 8, 8, 8,
	8, 16, 16, 16, 21, 21, 24, 29, 34, 36,
};

/*
 * Eight times the base-2 logarithm of one more than a number of bands,
 * rounded up: the eighths of a bit the intensity stereo band takes.
 */
const unsigned char media_opus_celt_intensity_bits[MEDIA_OPUS_BANDS + 1U] = {
	0, 8, 13, 16, 19, 21, 23, 24, 26, 27, 28,
	29, 30, 31, 32, 32, 33, 34, 34, 35, 36, 36,
};

/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit and integration test for Ogg Vorbis decoding (vorbis.c) and
 * StratoHAL wave playback (wave.c under HAL_USE_OWN_VORBIS).
 */

#include <strato/strato.h>
#include "vorbis/vorbis.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Mock HAL read-file structure backing wave.c tests in memory or on disk. */
struct hal_rfile {
	const unsigned char *data;
	size_t size;
	size_t pos;
	int owned;
	unsigned rewind_count;
	int fail_after_rewind;
	int corrupt_after_rewind;
	size_t corrupt_mid_loop_at;
};

/* Memory stream context for direct strato_vorbis_open tests. */
struct mem_stream {
	const unsigned char *data;
	size_t size;
	size_t pos;
};

/* Expected reference comparison fixture entry. */
struct pcm_fixture {
	const char *name;
	const char *ogg_path;
	const char *pcm_path;
	int expected_channels;
	long expected_rate;
	size_t expected_frames_override;
};

/* Global test failure counter and mock hooks for wave.c tests. */
static int test_failures;
static int mock_warn_count;
static int mock_error_count;
static int mock_open_calls;
static const unsigned char *mock_mem_data;
static size_t mock_mem_size;
static int mock_fail_after_rewind;
static int mock_corrupt_after_rewind;
static size_t mock_corrupt_mid_loop_at;

static void check_cond(int cond, const char *name);
static unsigned char *read_entire_file(const char *path, size_t *out_size);
static size_t mem_read_cb(void *context, void *buffer, size_t size);
static uint64_t fnv1a_s16_le(const short *samples, size_t total_samples);
static uint32_t ogg_crc32_ref(const unsigned char *page, size_t len);
static void ogg_set_crc(unsigned char *page, size_t len);
static size_t build_ogg_page(unsigned char *dst, uint8_t flags, int64_t granule, uint32_t serial, uint32_t seq, const unsigned char *pkt, size_t pkt_len);
static int decode_all_mem(const unsigned char *ogg_data, size_t ogg_size, short **out_pcm, size_t *out_frames, int *out_ch, long *out_rate);
static void compare_with_pcm_ref(const struct pcm_fixture *fx);
static void test_synthetic_loop_and_granule(const char *fixture_ogg);
static void test_wave_integration(const char *work_dir, const char *mono_ogg, const char *stereo_ogg);
static void test_corrupt_sweep(const char *sample_ogg);

/*
 * Mock HAL logging and file hooks required to link wave.c standalone.
 */
bool
hal_log_info(
	const char *s,
	...)
{
	UNUSED_PARAMETER(s);
	return true;
}

bool
hal_log_warn(
	const char *s,
	...)
{
	UNUSED_PARAMETER(s);
	mock_warn_count++;
	return true;
}

bool
hal_log_error(
	const char *s,
	...)
{
	UNUSED_PARAMETER(s);
	mock_error_count++;
	return true;
}

bool
hal_log_out_of_memory(void)
{
	mock_error_count++;
	return true;
}

bool
hal_open_rfile(
	const char *file,
	struct hal_rfile **f)
{
	struct hal_rfile *rf;
	unsigned char *buf;
	size_t sz;

	mock_open_calls++;
	if (f == NULL || file == NULL)
		return false;

	*f = NULL;

	rf = calloc(1U, sizeof(*rf));
	if (rf == NULL)
		return false;

	if (mock_mem_data != NULL) {
		rf->data = mock_mem_data;
		rf->size = mock_mem_size;
		rf->owned = 0;
		rf->fail_after_rewind = mock_fail_after_rewind;
		rf->corrupt_after_rewind = mock_corrupt_after_rewind;
		rf->corrupt_mid_loop_at = mock_corrupt_mid_loop_at;
		*f = rf;
		return true;
	}

	buf = read_entire_file(file, &sz);
	if (buf == NULL) {
		free(rf);
		return false;
	}

	rf->data = buf;
	rf->size = sz;
	rf->owned = 1;
	*f = rf;
	return true;
}

bool
hal_read_rfile(
	struct hal_rfile *rf,
	void *buf,
	size_t size,
	size_t *ret)
{
	size_t avail;
	size_t take;
	unsigned char *out;

	if (rf == NULL || buf == NULL || ret == NULL)
		return false;

	if (rf->rewind_count > 0U && rf->fail_after_rewind != 0) {
		*ret = 0U;
		return false;
	}

	if (rf->pos >= rf->size) {
		*ret = 0U;
		return true;
	}

	avail = rf->size - rf->pos;
	take = size < avail ? size : avail;
	memcpy(buf, rf->data + rf->pos, take);

	/* Injects deterministic corruption on the second pass when requested. */
	if (rf->rewind_count > 0U && rf->corrupt_after_rewind != 0) {
		out = (unsigned char *)buf;
		if (take > 4U && rf->pos == 0U)
			out[0] ^= 0xffU;
	}

	if (rf->rewind_count > 0U &&
	    rf->corrupt_mid_loop_at > 0U &&
	    rf->pos + take > rf->corrupt_mid_loop_at) {
		out = (unsigned char *)buf;
		if (rf->corrupt_mid_loop_at >= rf->pos)
			memset(out + (rf->corrupt_mid_loop_at - rf->pos),
			       0xa5,
			       take - (rf->corrupt_mid_loop_at - rf->pos));
		else
			memset(out, 0xa5, take);
	}

	rf->pos += take;
	*ret = take;
	return true;
}

void
hal_rewind_rfile(
	struct hal_rfile *rf)
{
	if (rf == NULL)
		return;

	rf->pos = 0U;
	rf->rewind_count++;
}

void
hal_close_rfile(
	struct hal_rfile *rf)
{
	if (rf == NULL)
		return;

	if (rf->owned != 0)
		free((void *)rf->data);

	free(rf);
}

int
main(
	int argc,
	char **argv)
{
	const char *work_dir;
	const char *game_dir;
	struct pcm_fixture fixtures[17];
	char ogg_paths[17][1024];
	char pcm_paths[17][1024];
	size_t idx;

	if (argc < 3) {
		fprintf(stderr, "usage: %s WORK_DIR GAME_DIR\n", argv[0]);
		return 2;
	}

	work_dir = argv[1];
	game_dir = argv[2];

	/* Configures the 9 game .ogg files and 8 ffmpeg-generated test fixtures. */
	{
		static const char *const game_rel[9] = {
			"sound/bgm/afternoon2.ogg",
			"sound/bgm/start.ogg",
			"sound/se/click.ogg",
			"sound/voice/001.ogg",
			"sound/voice/002.ogg",
			"sound/voice/003.ogg",
			"sound/voice/004.ogg",
			"sound/voice/005.ogg",
			"system/choose/button.ogg"
		};
		static const char *const game_names[9] = {
			"game_afternoon2",
			"game_start",
			"game_click",
			"game_voice_001",
			"game_voice_002",
			"game_voice_003",
			"game_voice_004",
			"game_voice_005",
			"game_button"
		};
		static const int game_ch[9] = { 1, 1, 2, 1, 1, 1, 1, 1, 2 };
		static const long game_rate[9] = {
			48000L, 44100L, 48000L, 44100L, 44100L, 44100L, 44100L, 44100L, 44100L
		};
		static const char *const gen_names[8] = {
			"gen_q0_sine",
			"gen_q0_noise",
			"gen_q10_sine",
			"gen_q10_noise",
			"gen_mono_sine",
			"gen_mono_noise",
			"gen_48k_sine",
			"gen_48k_noise"
		};
		static const int gen_ch[8] = { 2, 2, 2, 2, 1, 1, 2, 2 };
		static const long gen_rate[8] = {
			44100L, 44100L, 44100L, 44100L, 44100L, 44100L, 48000L, 48000L
		};

		for (idx = 0U; idx < 9U; idx++) {
			sprintf(ogg_paths[idx], "%s/%s", game_dir, game_rel[idx]);
			sprintf(pcm_paths[idx], "%s/%s.s16", work_dir, game_names[idx]);
			fixtures[idx].name = game_names[idx];
			fixtures[idx].ogg_path = ogg_paths[idx];
			fixtures[idx].pcm_path = pcm_paths[idx];
			fixtures[idx].expected_channels = game_ch[idx];
			fixtures[idx].expected_rate = game_rate[idx];
			/* button.ogg has a single audio page with EOS granule 22647. */
			fixtures[idx].expected_frames_override = (idx == 8U) ? 22647U : 0U;
		}

		for (idx = 0U; idx < 8U; idx++) {
			sprintf(ogg_paths[9U + idx], "%s/%s.ogg", work_dir, gen_names[idx]);
			sprintf(pcm_paths[9U + idx], "%s/%s.s16", work_dir, gen_names[idx]);
			fixtures[9U + idx].name = gen_names[idx];
			fixtures[9U + idx].ogg_path = ogg_paths[9U + idx];
			fixtures[9U + idx].pcm_path = pcm_paths[9U + idx];
			fixtures[9U + idx].expected_channels = gen_ch[idx];
			fixtures[9U + idx].expected_rate = gen_rate[idx];
			fixtures[9U + idx].expected_frames_override = 0U;
		}
	}

	/* Compares decoded PCM against ffmpeg -f s16le across all 17 fixtures. */
	for (idx = 0U; idx < 17U; idx++)
		compare_with_pcm_ref(&fixtures[idx]);

	/* Exercises granule edge cases, wave.c loops/errors, and corruption resilience. */
	test_synthetic_loop_and_granule(ogg_paths[2]);
	test_wave_integration(work_dir, ogg_paths[13], ogg_paths[9]);
	test_corrupt_sweep(ogg_paths[2]);

	if (test_failures != 0) {
		fprintf(stderr, "vorbis-decode-test: %d failure(s)\n", test_failures);
		return 1;
	}

	printf("vorbis-decode-test: PASS\n");
	return 0;
}

/* Records a failure without aborting remaining tests. */
static void
check_cond(
	int cond,
	const char *name)
{
	if (cond == 0) {
		fprintf(stderr, "FAIL: %s\n", name);
		test_failures++;
	}
}

/* Reads an entire file into a heap buffer. */
static unsigned char *
read_entire_file(
	const char *path,
	size_t *out_size)
{
	FILE *fp;
	long len;
	unsigned char *buf;
	size_t got;

	fp = fopen(path, "rb");
	if (fp == NULL)
		return NULL;

	if (fseek(fp, 0L, SEEK_END) != 0) {
		fclose(fp);
		return NULL;
	}

	len = ftell(fp);
	if (len < 0L || fseek(fp, 0L, SEEK_SET) != 0) {
		fclose(fp);
		return NULL;
	}

	buf = malloc(len > 0L ? (size_t)len : 1U);
	if (buf == NULL) {
		fclose(fp);
		return NULL;
	}

	got = len > 0L ? fread(buf, 1U, (size_t)len, fp) : 0U;
	fclose(fp);
	if (got != (size_t)len) {
		free(buf);
		return NULL;
	}

	*out_size = got;
	return buf;
}

/* Memory-backed read callback for strato_vorbis_open. */
static size_t
mem_read_cb(
	void *context,
	void *buffer,
	size_t size)
{
	struct mem_stream *ms;
	size_t avail;
	size_t take;

	ms = (struct mem_stream *)context;
	if (ms->pos >= ms->size)
		return 0U;

	avail = ms->size - ms->pos;
	take = size < avail ? size : avail;
	memcpy(buffer, ms->data + ms->pos, take);
	ms->pos += take;
	return take;
}

/* Computes an endian-neutral 64-bit FNV-1a hash over little-endian s16 samples. */
static uint64_t
fnv1a_s16_le(
	const short *samples,
	size_t total_samples)
{
	uint64_t h;
	size_t i;
	uint16_t u;

	h = 14695981039346656037ULL;
	for (i = 0U; i < total_samples; i++) {
		u = (uint16_t)samples[i];
		h ^= (uint64_t)(u & 0xffU);
		h *= 1099511628211ULL;
		h ^= (uint64_t)((u >> 8U) & 0xffU);
		h *= 1099511628211ULL;
	}

	return h;
}

/* Computes unreflected Ogg CRC-32 for building synthetic Ogg test pages. */
static uint32_t
ogg_crc32_ref(
	const unsigned char *page,
	size_t len)
{
	uint32_t crc;
	size_t i;
	unsigned bit;
	unsigned char b;

	crc = 0U;
	for (i = 0U; i < len; i++) {
		b = page[i];
		if (i >= 22U && i < 26U)
			b = 0U;
		crc ^= (uint32_t)b << 24U;
		for (bit = 0U; bit < 8U; bit++) {
			if ((crc & 0x80000000U) != 0U)
				crc = (crc << 1U) ^ 0x04c11db7U;
			else
				crc <<= 1U;
		}
	}

	return crc;
}

/* Writes the little-endian CRC field into an assembled Ogg page buffer. */
static void
ogg_set_crc(
	unsigned char *page,
	size_t len)
{
	uint32_t crc;

	crc = ogg_crc32_ref(page, len);
	page[22] = (unsigned char)(crc & 0xffU);
	page[23] = (unsigned char)((crc >> 8U) & 0xffU);
	page[24] = (unsigned char)((crc >> 16U) & 0xffU);
	page[25] = (unsigned char)((crc >> 24U) & 0xffU);
}

/* Builds a single-packet Ogg page into dst and returns its byte length. */
static size_t
build_ogg_page(
	unsigned char *dst,
	uint8_t flags,
	int64_t granule,
	uint32_t serial,
	uint32_t seq,
	const unsigned char *pkt,
	size_t pkt_len)
{
	uint64_t ug;
	size_t nsegs;
	size_t rem;
	size_t idx;
	size_t total;

	nsegs = (pkt_len / 255U) + 1U;
	dst[0] = 'O';
	dst[1] = 'g';
	dst[2] = 'g';
	dst[3] = 'S';
	dst[4] = 0U;
	dst[5] = flags;

	ug = (uint64_t)granule;
	for (idx = 0U; idx < 8U; idx++)
		dst[6U + idx] = (unsigned char)((ug >> (idx * 8U)) & 0xffU);

	dst[14] = (unsigned char)(serial & 0xffU);
	dst[15] = (unsigned char)((serial >> 8U) & 0xffU);
	dst[16] = (unsigned char)((serial >> 16U) & 0xffU);
	dst[17] = (unsigned char)((serial >> 24U) & 0xffU);

	dst[18] = (unsigned char)(seq & 0xffU);
	dst[19] = (unsigned char)((seq >> 8U) & 0xffU);
	dst[20] = (unsigned char)((seq >> 16U) & 0xffU);
	dst[21] = (unsigned char)((seq >> 24U) & 0xffU);

	dst[22] = 0U;
	dst[23] = 0U;
	dst[24] = 0U;
	dst[25] = 0U;
	dst[26] = (unsigned char)nsegs;

	rem = pkt_len;
	for (idx = 0U; idx < nsegs; idx++) {
		if (rem >= 255U) {
			dst[27U + idx] = 255U;
			rem -= 255U;
		} else {
			dst[27U + idx] = (unsigned char)rem;
			rem = 0U;
		}
	}

	if (pkt_len > 0U)
		memcpy(dst + 27U + nsegs, pkt, pkt_len);

	total = 27U + nsegs + pkt_len;
	ogg_set_crc(dst, total);
	return total;
}

/* Decodes an entire in-memory Ogg Vorbis stream into a newly allocated buffer. */
static int
decode_all_mem(
	const unsigned char *ogg_data,
	size_t ogg_size,
	short **out_pcm,
	size_t *out_frames,
	int *out_ch,
	long *out_rate)
{
	struct mem_stream ms;
	struct strato_vorbis *v;
	short *pcm;
	size_t cap;
	size_t len;
	short chunk[4096 * 2];
	long n;
	int ch;
	int rc;
	short *grown;

	*out_pcm = NULL;
	*out_frames = 0U;

	ms.data = ogg_data;
	ms.size = ogg_size;
	ms.pos = 0U;
	rc = strato_vorbis_open(mem_read_cb, &ms, &v);
	if (rc != 0)
		return rc;

	ch = strato_vorbis_channels(v);
	if (out_ch != NULL)
		*out_ch = ch;
	if (out_rate != NULL)
		*out_rate = strato_vorbis_rate(v);

	cap = 8192U;
	len = 0U;
	pcm = malloc(cap * (size_t)ch * sizeof(*pcm));
	if (pcm == NULL) {
		strato_vorbis_close(v);
		return -1;
	}

	for (;;) {
		n = strato_vorbis_read_s16(v, chunk, 4096L);
		if (n < 0L) {
			/* Verifies sticky error remains negative on a follow-up call. */
			if (strato_vorbis_read_s16(v, chunk, 16L) >= 0L) {
				free(pcm);
				strato_vorbis_close(v);
				return -99;
			}
			free(pcm);
			strato_vorbis_close(v);
			return -1;
		}
		if (n == 0L)
			break;

		if (len + (size_t)n > cap) {
			while (len + (size_t)n > cap)
				cap *= 2U;
			grown = realloc(pcm, cap * (size_t)ch * sizeof(*pcm));
			if (grown == NULL) {
				free(pcm);
				strato_vorbis_close(v);
				return -1;
			}
			pcm = grown;
		}

		memcpy(pcm + len * (size_t)ch,
		       chunk,
		       (size_t)n * (size_t)ch * sizeof(*pcm));
		len += (size_t)n;
	}

	strato_vorbis_close(v);
	*out_pcm = pcm;
	*out_frames = len;
	return 0;
}

/* Decodes one .ogg file and compares frame count and sample accuracy against ffmpeg s16le. */
static void
compare_with_pcm_ref(
	const struct pcm_fixture *fx)
{
	unsigned char *ogg_data;
	size_t ogg_size;
	unsigned char *ref_raw;
	size_t ref_bytes;
	size_t ref_frames;
	size_t cmp_frames;
	short *got_pcm;
	size_t got_frames;
	int got_ch;
	long got_rate;
	int rc;
	size_t i;
	size_t total_samples;
	int max_diff;
	int diff;
	int ref_s;
	int got_s;
	uint64_t hash;
	char label[128];

	ogg_data = read_entire_file(fx->ogg_path, &ogg_size);
	sprintf(label, "load_ogg_%s", fx->name);
	check_cond(ogg_data != NULL, label);

	ref_raw = read_entire_file(fx->pcm_path, &ref_bytes);
	sprintf(label, "load_ref_%s", fx->name);
	check_cond(ref_raw != NULL, label);

	if (ogg_data == NULL || ref_raw == NULL) {
		free(ogg_data);
		free(ref_raw);
		return;
	}

	rc = decode_all_mem(ogg_data, ogg_size, &got_pcm, &got_frames, &got_ch, &got_rate);
	sprintf(label, "decode_ok_%s", fx->name);
	check_cond(rc == 0, label);
	sprintf(label, "channels_%s", fx->name);
	check_cond(got_ch == fx->expected_channels, label);
	sprintf(label, "rate_%s", fx->name);
	check_cond(got_rate == fx->expected_rate, label);

	ref_frames = ref_bytes / (2U * (size_t)fx->expected_channels);
	if (fx->expected_frames_override > 0U) {
		sprintf(label, "frame_count_granule_%s", fx->name);
		check_cond(got_frames == fx->expected_frames_override, label);
		cmp_frames = got_frames < ref_frames ? got_frames : ref_frames;
	} else {
		sprintf(label, "frame_count_match_%s", fx->name);
		check_cond(got_frames == ref_frames, label);
		cmp_frames = got_frames < ref_frames ? got_frames : ref_frames;
	}

	max_diff = 0;
	total_samples = cmp_frames * (size_t)fx->expected_channels;
	for (i = 0U; i < total_samples; i++) {
		ref_s = (int)(int16_t)((uint16_t)ref_raw[i * 2U] |
				       ((uint16_t)ref_raw[i * 2U + 1U] << 8U));
		got_s = (int)got_pcm[i];
		diff = ref_s - got_s;
		if (diff < 0)
			diff = -diff;
		if (diff > max_diff)
			max_diff = diff;
	}

	sprintf(label, "max_diff_le_2_%s", fx->name);
	check_cond(max_diff <= 2, label);

	hash = fnv1a_s16_le(got_pcm, got_frames * (size_t)got_ch);
	printf("fixture %-16s frames=%zu ref=%zu max_diff=%d hash=%016llx\n",
	       fx->name,
	       got_frames,
	       ref_frames,
	       max_diff,
	       (unsigned long long)hash);

	free(got_pcm);
	free(ref_raw);
	free(ogg_data);
}

/* Tests empty audio stream and negative/regressive granule resilience. */
static void
test_synthetic_loop_and_granule(
	const char *fixture_ogg)
{
	unsigned char *ogg_data;
	size_t ogg_size;
	unsigned char *empty_ogg;
	size_t pos;
	size_t p_end;
	size_t hdr_end;
	unsigned nsegs;
	unsigned s;
	size_t body;
	short *pcm;
	size_t frames;
	int ch;
	long rate;
	int rc;
	unsigned char *mut;
	uint64_t ug;
	size_t i;

	ogg_data = read_entire_file(fixture_ogg, &ogg_size);
	check_cond(ogg_data != NULL, "synth_load_fixture");
	if (ogg_data == NULL)
		return;

	/* Finds the end of the two header pages (id + comment/setup) to build an empty audio stream. */
	pos = 0U;
	hdr_end = 0U;
	for (s = 0U; s < 2U; s++) {
		if (pos + 27U > ogg_size)
			break;
		nsegs = ogg_data[pos + 26U];
		body = 0U;
		for (i = 0U; i < nsegs; i++)
			body += ogg_data[pos + 27U + i];
		pos += 27U + nsegs + body;
		hdr_end = pos;
	}

	empty_ogg = malloc(hdr_end + 64U);
	check_cond(empty_ogg != NULL && hdr_end > 0U, "synth_empty_alloc");
	if (empty_ogg != NULL && hdr_end > 0U) {
		memcpy(empty_ogg, ogg_data, hdr_end);
		p_end = hdr_end + build_ogg_page(empty_ogg + hdr_end, 0x04U, 0, 0x11223344U, 2U, NULL, 0U);
		/* Replaces serial in header pages? Keep existing serial from page 0. */
		memcpy(empty_ogg + hdr_end + 14U, empty_ogg + 14U, 4U);
		ogg_set_crc(empty_ogg + hdr_end, p_end - hdr_end);

		rc = decode_all_mem(empty_ogg, p_end, &pcm, &frames, &ch, &rate);
		check_cond(rc == 0 && frames == 0U, "empty_audio_stream_zero_frames");
		free(pcm);
	}
	free(empty_ogg);

	/* Rewrites page 2 granule to negative (-5) and checks stream still decodes without failing. */
	mut = malloc(ogg_size);
	check_cond(mut != NULL, "synth_mut_alloc");
	if (mut != NULL) {
		memcpy(mut, ogg_data, ogg_size);
		if (hdr_end + 27U <= ogg_size) {
			ug = (uint64_t)(int64_t)(-5);
			for (i = 0U; i < 8U; i++)
				mut[hdr_end + 6U + i] = (unsigned char)((ug >> (i * 8U)) & 0xffU);
			nsegs = mut[hdr_end + 26U];
			body = 0U;
			for (i = 0U; i < nsegs; i++)
				body += mut[hdr_end + 27U + i];
			ogg_set_crc(mut + hdr_end, 27U + nsegs + body);
		}
		rc = decode_all_mem(mut, ogg_size, &pcm, &frames, &ch, &rate);
		check_cond(rc == 0 && frames == 96000U, "negative_granule_does_not_fail");
		free(pcm);
		free(mut);
	}

	free(ogg_data);
}

/* Exercises wave.c with mono->stereo loop, LOOPSTART/LOOPLENGTH, reopen fail, corrupt mid-loop, and empty loop. */
static void
test_wave_integration(
	const char *work_dir,
	const char *mono_ogg,
	const char *stereo_ogg)
{
	struct hal_wave *w;
	uint32_t buf[2048];
	int got;
	int i;
	uint16_t l;
	uint16_t r;
	int mono_equal;
	char loop_tag_ogg[1024];
	unsigned char *data;
	size_t size;
	unsigned char *empty_ogg;
	size_t hdr_end;
	size_t pos;
	unsigned s;
	unsigned nsegs;
	size_t body;
	size_t p_end;
	size_t total;
	int saw_eos;

	/* 1. Mono 44100 Hz stream with loop=true via file open + repeat times. */
	mock_mem_data = NULL;
	mock_warn_count = 0;
	check_cond(hal_create_wave_from_file(mono_ogg, true, &w), "wave_create_mono");
	if (w != NULL) {
		hal_set_wave_repeat_times(w, 1);
		got = hal_get_wave_samples(w, buf, 512);
		check_cond(got == 512, "wave_mono_read_512");
		mono_equal = 1;
		for (i = 0; i < got; i++) {
			l = (uint16_t)(buf[i] & 0xffffU);
			r = (uint16_t)((buf[i] >> 16U) & 0xffffU);
			if (l != r) {
				mono_equal = 0;
				break;
			}
		}
		check_cond(mono_equal != 0, "wave_mono_expanded_to_stereo");
		check_cond(mock_warn_count == 0, "wave_44100_no_warn");

		/* Reads across the single loop until natural EOS. */
		total = (size_t)got;
		saw_eos = 0;
		for (i = 0; i < 400; i++) {
			got = hal_get_wave_samples(w, buf, 1024);
			total += (size_t)got;
			if (hal_is_wave_eos(w)) {
				saw_eos = 1;
				break;
			}
		}
		check_cond(saw_eos != 0 && total > 88200U, "wave_mono_loop_and_eos");
		hal_destroy_wave(w);
	}

	/* 2. Stereo 48 kHz warning + LOOPSTART/LOOPLENGTH seam verification. */
	sprintf(loop_tag_ogg, "%s/loop_tagged.ogg", work_dir);
	{
		short *ref_pcm;
		size_t ref_frames;
		uint32_t seam_buf[3500];
		int seam_match;
		uint16_t rl;
		uint16_t rr;

		data = read_entire_file(loop_tag_ogg, &size);
		check_cond(data != NULL, "wave_load_loop_tagged");
		ref_pcm = NULL;
		ref_frames = 0U;
		if (data != NULL) {
			check_cond(decode_all_mem(data, size, &ref_pcm, &ref_frames, NULL, NULL) == 0,
				   "wave_decode_loop_tagged_ref");
			free(data);
		}

		mock_warn_count = 0;
		check_cond(hal_create_wave_from_file(loop_tag_ogg, false, &w), "wave_create_loop_tagged");
		if (w != NULL) {
			/* loop_tagged.ogg is 48 kHz with LOOPSTART=1000 LOOPLENGTH=2000. */
			check_cond(mock_warn_count == 1, "wave_non_44100_logs_warning");
			got = hal_get_wave_samples(w, seam_buf, 3500);
			check_cond(got == 3500, "wave_loopstart_looplength_3500");
			check_cond(!hal_is_wave_eos(w), "wave_loop_tags_keep_playing");

			seam_match = 1;
			if (ref_pcm != NULL && ref_frames >= 3000U) {
				for (i = 0; i < 500; i++) {
					rl = (uint16_t)ref_pcm[(1000 + i) * 2];
					rr = (uint16_t)ref_pcm[(1000 + i) * 2 + 1];
					if (seam_buf[3000 + i] != ((uint32_t)rl | ((uint32_t)rr << 16))) {
						seam_match = 0;
						break;
					}
				}
			}
			check_cond(seam_match != 0, "wave_loop_seam_exact_at_3000");

			for (i = 0; i < 4; i++) {
				got = hal_get_wave_samples(w, buf, 2048);
				check_cond(got == 2048, "wave_loopstart_looplength_continuous");
			}
			hal_destroy_wave(w);
		}
		free(ref_pcm);
	}

	/* 3. Mid-loop corruption (2nd pass corrupts at byte 2000). */
	data = read_entire_file(stereo_ogg, &size);
	check_cond(data != NULL, "wave_load_stereo_mem");
	if (data != NULL) {
		mock_mem_data = data;
		mock_mem_size = size;
		mock_fail_after_rewind = 0;
		mock_corrupt_after_rewind = 0;
		mock_corrupt_mid_loop_at = 2000U;

		check_cond(hal_create_wave_from_file("mem://mid_corrupt", true, &w), "wave_mid_corrupt_open");
		if (w != NULL) {
			saw_eos = 0;
			for (i = 0; i < 300; i++) {
				got = hal_get_wave_samples(w, buf, 1024);
				if (hal_is_wave_eos(w)) {
					saw_eos = 1;
					break;
				}
			}
			check_cond(saw_eos != 0, "wave_mid_corrupt_sets_eos");
			hal_destroy_wave(w);
		}

		/* 4. 2nd reopen failure (read fails after hal_rewind_rfile -> must not free w). */
		mock_fail_after_rewind = 1;
		mock_corrupt_mid_loop_at = 0U;
		check_cond(hal_create_wave_from_file("mem://reopen_fail", true, &w), "wave_reopen_fail_open");
		if (w != NULL) {
			saw_eos = 0;
			for (i = 0; i < 300; i++) {
				got = hal_get_wave_samples(w, buf, 1024);
				if (hal_is_wave_eos(w)) {
					saw_eos = 1;
					break;
				}
			}
			check_cond(saw_eos != 0, "wave_reopen_fail_sets_eos_and_safe");
			hal_destroy_wave(w);
		}

		/* 5. Empty loop (0 audio frames with loop=true -> sets eos without looping forever). */
		pos = 0U;
		hdr_end = 0U;
		for (s = 0U; s < 2U; s++) {
			nsegs = data[pos + 26U];
			body = 0U;
			for (i = 0; i < (int)nsegs; i++)
				body += data[pos + 27U + (size_t)i];
			pos += 27U + nsegs + body;
			hdr_end = pos;
		}
		empty_ogg = malloc(hdr_end + 64U);
		if (empty_ogg != NULL) {
			memcpy(empty_ogg, data, hdr_end);
			p_end = hdr_end + build_ogg_page(empty_ogg + hdr_end, 0x04U, 0, 0U, 2U, NULL, 0U);
			memcpy(empty_ogg + hdr_end + 14U, empty_ogg + 14U, 4U);
			ogg_set_crc(empty_ogg + hdr_end, p_end - hdr_end);

			mock_mem_data = empty_ogg;
			mock_mem_size = p_end;
			mock_fail_after_rewind = 0;
			mock_corrupt_after_rewind = 0;
			mock_corrupt_mid_loop_at = 0U;
			check_cond(hal_create_wave_from_file("mem://empty_loop", true, &w), "wave_empty_loop_open");
			if (w != NULL) {
				got = hal_get_wave_samples(w, buf, 512);
				check_cond(got == 0 && hal_is_wave_eos(w), "wave_empty_loop_returns_0_eos");
				hal_destroy_wave(w);
			}
			free(empty_ogg);
		}

		mock_mem_data = NULL;
		free(data);
	}
}

/* Exercises 1-byte mutations and truncations without crashing or hanging. */
static void
test_corrupt_sweep(
	const char *sample_ogg)
{
	unsigned char *orig;
	unsigned char *work;
	size_t orig_size;
	size_t idx;
	size_t pos;
	short *pcm;
	size_t frames;

	orig = read_entire_file(sample_ogg, &orig_size);
	check_cond(orig != NULL, "corrupt_load_sample");
	if (orig == NULL)
		return;

	work = malloc(orig_size);
	check_cond(work != NULL, "corrupt_work_alloc");
	if (work == NULL) {
		free(orig);
		return;
	}

	/* 100 single-byte bit-flip variants spread across headers and audio pages. */
	for (idx = 0U; idx < 100U; idx++) {
		memcpy(work, orig, orig_size);
		pos = (idx * (orig_size / 100U + 1U)) % orig_size;
		work[pos] ^= (unsigned char)(1U << (idx & 7U));
		(void)decode_all_mem(work, orig_size, &pcm, &frames, NULL, NULL);
		free(pcm);
	}

	/* 100 truncated variants across sizes from 0 to orig_size - 1. */
	for (idx = 0U; idx < 100U; idx++) {
		pos = (idx * orig_size) / 100U;
		(void)decode_all_mem(orig, pos, &pcm, &frames, NULL, NULL);
		free(pcm);
	}

	free(work);
	free(orig);
	check_cond(1, "corrupt_sweep_200_completed");
}

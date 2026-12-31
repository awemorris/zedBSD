/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bands of the software H.264 encoder (h264enc-band.h).
 *
 * The rows are shared among the bands as evenly as they go, the first bands
 * taking the rows left over.  A band reads the picture and writes the planes,
 * the counts and the quantizers of its own rows, and its own buffers; the
 * rest of the encoder it only reads.
 *
 * Under a rate control a band's quantizer starts at the picture's and goes up
 * by two after a row of macroblocks whenever the band's changed macroblocks
 * have taken more than their part of its share so far.  The band counts only
 * its own bits, so that its bytes do not depend on the threads.  A picture
 * with bits to spare also writes again some macroblocks that stopped changing
 * while they were coarse, each band taking them in turn from where it stopped.
 *
 * Each job over a picture, its load or its coding, is a turn of the threads:
 * the caller publishes the job, wakes the workers and, like them, takes one
 * band at a time until none is left, then waits until every band taken is
 * done.  The workers only wait between two turns, so what the caller writes
 * between two turns (the quantizer, the numbers of the slice headers) is seen
 * by the next one and changed under none.  A job that the workers could take
 * little of from the caller is done by the caller alone: the workers stay
 * asleep and no turn starts.
 */

#include "h264enc-band.h"
#include "userland/desktop/libmedia/media-os.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of a band's buffers for each of its macroblocks, and the bytes beside them. */
#define H264ENC_BAND_MB_BYTES		768U
#define H264ENC_BAND_SPARE_BYTES	4096U

/* The fewest macroblock rows of a band. */
#define H264ENC_BAND_ROWS_MIN		4U

/* The most threads a recording takes when the caller leaves the number to the encoder. */
#define H264ENC_BAND_RECORDING_THREADS	4U

/*
 * The workers are woken when the macroblocks expected to be coded outside the
 * busiest band, all they could take off the caller's time, are more than this;
 * below it, waking them costs more than they save.
 */
#define H264ENC_BAND_QUIET_MBS		384U

/* How much the quantizer goes up after a row of macroblocks that spent too much. */
#define H264ENC_BAND_QP_STEP		2U

/* What a turn of the threads does with each band. */
#define H264ENC_BAND_LOAD		0
#define H264ENC_BAND_CODE		1
#define H264ENC_BAND_CODE_LOADED	2

/* The name the caller's threads give a worker when theirs has none. */
#define H264ENC_BAND_THREAD_NAME	"media-encode"

/* A thread that codes bands beside the caller: the system's, or the handle the caller's start gave. */
struct h264enc_worker {
	struct media_os_thread thread;
	void *handle;
};

/*
 * The threads of one encoder's bands, from its open to its close, and the
 * turn they are in.  lock guards job, picture, is_idr, turn, next, left and
 * quit.  turn counts the jobs; next is the first band no thread took and left
 * the bands not done yet, so a band and its rows are one thread's at a time.  The
 * other members are set at the open and only read after it.
 */
struct h264enc_pool {
	struct h264sw_enc *enc;
	struct media_os_mutex lock;
	struct media_os_cond work;	/* the workers wait here for a turn or quit */
	struct media_os_cond done;	/* the caller waits here until none is left */
	int job;			/* an H264ENC_BAND_* */
	const struct media_encoder_picture *picture;
	int is_idr;
	uint64_t turn;
	uint32_t next;
	uint32_t left;
	int quit;
	struct media_threads calls;
	int given;			/* calls is the caller's way of making threads */
	uint32_t count;			/* the workers started */
	struct h264enc_worker workers[H264ENC_BANDS_MAX - 1U];
};

static uint32_t band_count_choose(const struct h264sw_enc *enc, const struct media_encoder_config *config);
static int band_alloc(const struct h264sw_enc *enc, struct h264enc_band *band);
static void band_run(struct h264sw_enc *enc, int job, const struct media_encoder_picture *picture, int is_idr);
static uint32_t band_shared_work(const struct h264sw_enc *enc, int job, int is_idr);
static void band_do(struct h264sw_enc *enc, struct h264enc_band *band, int job, const struct media_encoder_picture *picture, int is_idr);
static void band_load(struct h264sw_enc *enc, struct h264enc_band *band, const struct media_encoder_picture *picture);
static void band_pick_again(struct h264sw_enc *enc, struct h264enc_band *band);
static void band_encode(struct h264sw_enc *enc, struct h264enc_band *band, const struct media_encoder_picture *picture, int is_idr, int loaded);
static uint64_t band_bits(const struct h264enc_band *band);
static void band_write_header(const struct h264sw_enc *enc, struct h264enc_band *band, int is_idr);
static struct h264enc_pool *band_pool_start(struct h264sw_enc *enc, const struct media_threads *threads);
static void band_pool_run(struct h264enc_pool *pool, int job, const struct media_encoder_picture *picture, int is_idr);
static void band_pool_take(struct h264enc_pool *pool);
static void band_pool_stop(struct h264enc_pool *pool);
static void band_worker_main(void *argument);

/*
 * Divides the picture into bands, allocates the buffers of each and of the
 * access unit they make, and starts the threads that code them.
 */
int
h264enc_bands_open(
	struct h264sw_enc *enc,
	const struct media_encoder_config *config)
{
	struct h264enc_band *band;
	size_t room;
	uint32_t rows;
	uint32_t extra;
	uint32_t row;
	uint32_t index;
	int error;

	/* The rows of each band: an equal share, and one more for the first of them while rows are left over. */
	enc->band_count = band_count_choose(enc, config);
	rows = enc->mb_h / enc->band_count;
	extra = enc->mb_h % enc->band_count;
	row = 0U;
	for (index = 0U; index < enc->band_count; index++) {
		band = &enc->bands[index];
		band->first_row = row;
		band->rows = rows;
		if (index < extra)
			band->rows = rows + 1U;

		/* The next band's rows follow. */
		row += band->rows;
	}

	/* The buffers of each band, and the access unit's, which holds all of them. */
	room = 0U;
	for (index = 0U; index < enc->band_count; index++) {
		error = band_alloc(enc, &enc->bands[index]);
		if (error != 0)
			return error;

		/* Room for every band's slice. */
		room += enc->bands[index].room;
	}

	/* The access unit holds them all. */
	enc->au_buf = (uint8_t *)malloc(room);
	if (enc->au_buf == NULL)
		return ENOMEM;

	/* The threads beside the caller, none for one band. */
	if (enc->band_count > 1U)
		enc->pool = band_pool_start(enc, config->threads);

	/* Succeeded: the encoder has its bands. */
	return 0;
}

/*
 * Takes a picture into the planes kept of it, a band at a time.
 */
void
h264enc_bands_load(
	struct h264sw_enc *enc,
	const struct media_encoder_picture *picture)
{
	/* Each band's macroblocks. */
	band_run(enc, H264ENC_BAND_LOAD, picture, 0);
}

/*
 * Codes every band of a picture as its slice and joins the slices, in the
 * order of their rows, into the access unit.
 */
int
h264enc_bands_encode(
	struct h264sw_enc *enc,
	const struct media_encoder_picture *picture,
	int is_idr,
	int loaded)
{
	const struct h264enc_band *band;
	size_t size;
	uint32_t index;
	int job;

	/* Each band's slice. */
	job = H264ENC_BAND_CODE;
	if (loaded != 0)
		job = H264ENC_BAND_CODE_LOADED;

	/* Coded on the threads. */
	band_run(enc, job, picture, is_idr);

	/* The slices one after the other; one that did not fit fails the picture. */
	size = 0U;
	for (index = 0U; index < enc->band_count; index++) {
		band = &enc->bands[index];
		if (band->error != 0)
			return band->error;

		/* The slices one after another. */
		memcpy(enc->au_buf + size, band->nal, band->nal_size);
		size += band->nal_size;
	}

	/* The access unit's length. */
	enc->au_len = size;

	/* Succeeded: the access unit is whole. */
	return 0;
}

/*
 * Ends the threads, and frees the buffers of the bands and of the access
 * unit, those a failed open did not allocate being NULL.
 */
void
h264enc_bands_close(
	struct h264sw_enc *enc)
{
	uint32_t index;

	/* The threads end before what they code with goes. */
	if (enc->pool != NULL)
		band_pool_stop(enc->pool);

	/* No pool from here on. */
	enc->pool = NULL;

	/* Each band's buffers. */
	for (index = 0U; index < H264ENC_BANDS_MAX; index++) {
		free(enc->bands[index].rbsp);
		free(enc->bands[index].nal);
	}

	/* The access unit's. */
	free(enc->au_buf);
}

/*
 * Chooses the number of bands: the threads asked for, or for 0 one for a
 * low-latency stream and by the processors for a recording, never more than
 * the most or than the picture has rows for.
 */
static uint32_t
band_count_choose(
	const struct h264sw_enc *enc,
	const struct media_encoder_config *config)
{
	uint32_t count;
	uint32_t most;
	unsigned processors;

	/* The threads asked for, or the encoder's own choice by what the stream is for. */
	count = config->thread_count;
	if (count == 0U) {
		count = 1U;
		if (config->purpose == MEDIA_ENCODER_RECORDING) {
			processors = media_os_cpu_count();
			count = H264ENC_BAND_RECORDING_THREADS;
			if (processors < count)
				count = processors;
		}
	}

	/* No more than the most bands, nor than bands of the fewest rows fit into the picture. */
	if (count > H264ENC_BANDS_MAX)
		count = H264ENC_BANDS_MAX;

	/* The most bands the rows allow. */
	most = enc->mb_h / H264ENC_BAND_ROWS_MIN;
	if (most == 0U)
		most = 1U;

	/* No more than that. */
	if (count > most)
		count = most;

	/* Succeeded: the number of bands. */
	return count;
}

/* Allocates a band's RBSP and NAL unit buffers, by the number of its macroblocks. */
static int
band_alloc(
	const struct h264sw_enc *enc,
	struct h264enc_band *band)
{
	/* The room of both. */
	band->room = (size_t)band->rows * enc->mb_w * H264ENC_BAND_MB_BYTES + H264ENC_BAND_SPARE_BYTES;

	/* The slice's RBSP. */
	band->rbsp = (uint8_t *)malloc(band->room);
	if (band->rbsp == NULL)
		return ENOMEM;

	/* Its NAL unit. */
	band->nal = (uint8_t *)malloc(band->room);
	if (band->nal == NULL)
		return ENOMEM;

	/* Succeeded: the band can be coded. */
	return 0;
}

/*
 * Does a job with every band: by the threads and the caller together, or by
 * the caller alone, one band after the other, when the threads could take
 * little from it or there are none.
 */
static void
band_run(
	struct h264sw_enc *enc,
	int job,
	const struct media_encoder_picture *picture,
	int is_idr)
{
	uint32_t shared;
	uint32_t index;

	/* The threads take part when it is worth waking them. */
	shared = band_shared_work(enc, job, is_idr);
	if (enc->pool != NULL && shared > H264ENC_BAND_QUIET_MBS) {
		band_pool_run(enc->pool, job, picture, is_idr);
		return;
	}

	/* The caller does every band. */
	for (index = 0U; index < enc->band_count; index++)
		band_do(enc, &enc->bands[index], job, picture, is_idr);
}

/*
 * The macroblocks a job is expected to code outside its busiest band: every
 * one of a key picture, those a load found changed, or those the picture
 * before wrote in each band.
 */
static uint32_t
band_shared_work(
	const struct h264sw_enc *enc,
	int job,
	int is_idr)
{
	const struct h264enc_band *band;
	uint32_t work;
	uint32_t total;
	uint32_t most;
	uint32_t index;

	/* Each band's expected macroblocks. */
	total = 0U;
	most = 0U;
	for (index = 0U; index < enc->band_count; index++) {
		band = &enc->bands[index];
		work = band->written;
		if (job == H264ENC_BAND_CODE_LOADED)
			work = band->changed + band->quota;

		/* An IDR codes every one. */
		if (is_idr != 0)
			work = band->rows * enc->mb_w;

		/* The work of all of them. */
		total += work;
		if (work > most)
			most = work;
	}

	/* Succeeded: all but the busiest band's. */
	return total - most;
}

/* Does one job with one band. */
static void
band_do(
	struct h264sw_enc *enc,
	struct h264enc_band *band,
	int job,
	const struct media_encoder_picture *picture,
	int is_idr)
{
	/* The load of its macroblocks, or their coding, from the picture or from what the load took of it. */
	if (job == H264ENC_BAND_LOAD)
		band_load(enc, band, picture);
	else if (job == H264ENC_BAND_CODE_LOADED)
		band_encode(enc, band, picture, is_idr, 1);
	else
		band_encode(enc, band, picture, is_idr, 0);
}

/* Takes a band's macroblocks of a picture and notes which changed. */
static void
band_load(
	struct h264sw_enc *enc,
	struct h264enc_band *band,
	const struct media_encoder_picture *picture)
{
	uint32_t index;
	uint32_t mbx;
	uint32_t mby;
	int changed;

	/* Each macroblock of the band. */
	band->changed = 0U;
	band->coarse = 0U;
	for (mby = band->first_row; mby < band->first_row + band->rows; mby++) {
		for (mbx = 0U; mbx < enc->mb_w; mbx++) {
			changed = h264enc_mb_load(enc, picture, mbx, mby);
			index = mby * enc->mb_w + mbx;
			enc->mb_state[index] = H264ENC_MB_SAME;
			if (changed != 0) {
				enc->mb_state[index] = H264ENC_MB_CHANGED;
				band->changed++;
			} else if (enc->coded_qp[index] > H264ENC_RATE_QP_STILL) {
				band->coarse++;
			}
		}
	}
}

/*
 * Marks the band's quota of coarse macroblocks that did not change to be
 * written again, going round the band from where the last picture stopped.
 */
static void
band_pick_again(
	struct h264sw_enc *enc,
	struct h264enc_band *band)
{
	size_t first;
	size_t index;
	uint32_t count;
	uint32_t taken;
	uint32_t at;
	uint32_t step;

	/* Each macroblock of the band once, from the place kept, until the quota is taken. */
	first = (size_t)band->first_row * enc->mb_w;
	count = band->rows * enc->mb_w;
	taken = 0U;
	at = band->again;
	for (step = 0U; step < count && taken < band->quota; step++) {
		if (at >= count)
			at = 0U;

		/* Its index in the picture. */
		index = first + at;
		if (enc->mb_state[index] == H264ENC_MB_SAME && enc->coded_qp[index] > H264ENC_RATE_QP_STILL) {
			enc->mb_state[index] = H264ENC_MB_AGAIN;
			taken++;
		}

		/* The next one. */
		at++;
	}

	/* The next picture goes on after the last one taken. */
	band->again = at;
}

/*
 * Codes one band of a picture as one I slice (is_idr) or P slice, into the
 * band's NAL unit, and leaves in band->error whether it fitted.  loaded says
 * the picture was taken into the planes and enc->mb_state already.
 */
static void
band_encode(
	struct h264sw_enc *enc,
	struct h264enc_band *band,
	const struct media_encoder_picture *picture,
	int is_idr,
	int loaded)
{
	struct h264enc_mb mb;
	size_t first;
	size_t macroblocks;
	size_t index;
	uint64_t spent;
	uint64_t before;
	uint32_t mbx;
	uint32_t mby;
	uint32_t skip_run;
	uint32_t row_qp;
	uint32_t again_qp;
	uint32_t expected;
	uint32_t done;
	uint8_t nal_header;
	int changed;
	int again;
	int skipped;

	/* The slice header; a key picture starts with no coded values. */
	h264enc_bits_init(&band->bits, band->rbsp, band->room);
	band_write_header(enc, band, is_idr);
	if (is_idr != 0) {
		first = (size_t)band->first_row * enc->mb_w;
		macroblocks = (size_t)band->rows * enc->mb_w;
		memset(enc->nz_y + first * 16U, 0, macroblocks * 16U);
		memset(enc->nz_u + first * 4U, 0, macroblocks * 4U);
		memset(enc->nz_v + first * 4U, 0, macroblocks * 4U);
	}

	/* The unchanged macroblocks this picture writes again, and the quantizer they are written at. */
	if (loaded != 0 &&
	    is_idr == 0 &&
	    band->quota > 0U)
		band_pick_again(enc, band);
	again_qp = enc->again_qp;

	/* The macroblocks the band's share of the bits is for. */
	expected = band->changed;
	if (is_idr != 0)
		expected = band->rows * enc->mb_w;

	/* Each macroblock of the band in raster order: skipped, or predicted, written and reconstructed. */
	band->written = 0U;
	band->qp_sum = 0U;
	band->last_qp = enc->qp;
	row_qp = enc->qp;
	spent = 0U;
	done = 0U;
	skip_run = 0U;
	for (mby = band->first_row; mby < band->first_row + band->rows; mby++) {
		for (mbx = 0U; mbx < enc->mb_w; mbx++) {
			/* The macroblock of the picture, and whether it changed since the one before. */
			index = (size_t)mby * enc->mb_w + mbx;
			again = 0;
			if (loaded != 0) {
				changed = 0;
				if (enc->mb_state[index] == H264ENC_MB_CHANGED)
					changed = 1;

				/* Coded again at a finer quantizer. */
				if (is_idr == 0 && enc->mb_state[index] == H264ENC_MB_AGAIN)
					again = 1;
			} else {
				changed = h264enc_mb_load(enc, picture, mbx, mby);
			}

			/* The changed ones done so far, to pace the budget by. */
			if (changed != 0 || is_idr != 0)
				done++;

			/*
			 * A P picture skips a macroblock that has nothing new to say:
			 * under a rate control one whose source did not change, unless it
			 * is written again, and then only when it is not already close.
			 */
			skipped = 0;
			if (is_idr == 0 &&
			    enc->rate_on != 0 &&
			    changed == 0 &&
			    again == 0)
				skipped = 1;
			else if (again != 0)
				skipped = h264enc_mb_can_skip(enc, mbx, mby, 1);
			else if (is_idr == 0)
				skipped = h264enc_mb_can_skip(enc, mbx, mby, changed);

			/* Skipped, without its levels. */
			if (skipped != 0) {
				if (again != 0)
					enc->coded_qp[index] = (uint8_t)again_qp;

				/* The skip is counted. */
				h264enc_mb_skip(enc, mbx, mby);
				skip_run++;
				continue;
			}

			/* The levels; a P picture also skips a macroblock that the transform leaves nothing of. */
			mb.qp = row_qp;
			if (again != 0)
				mb.qp = again_qp;

			/* Its levels. */
			h264enc_mb_transform(enc, band, mbx, mby, is_idr, &mb);
			if (is_idr == 0 && mb.cbp == 0U) {
				/*
				 * One written again that keeps nothing is as close as this
				 * quantizer makes it.  One whose source changed less than it
				 * keeps is no finer than it, whatever it was before.
				 */
				if (again != 0)
					enc->coded_qp[index] = (uint8_t)mb.qp;
				else if (enc->rate_on != 0 && enc->coded_qp[index] < mb.qp)
					enc->coded_qp[index] = (uint8_t)mb.qp;

				/* The skip is counted. */
				h264enc_mb_skip(enc, mbx, mby);
				skip_run++;
				continue;
			}

			/* Their syntax and what a decoder makes of them. */
			before = band_bits(band);
			h264enc_mb_write(enc, band, mbx, mby, is_idr, &mb, skip_run);
			h264enc_mb_rebuild(enc, mbx, mby, is_idr, &mb);
			if (again == 0)
				spent += band_bits(band) - before;

			/* The skips are told with it. */
			skip_run = 0U;
			band->written++;
			band->qp_sum += mb.qp;
		}

		/* A row that took more than its part of the share makes the rows after it coarser. */
		if (enc->rate_on != 0 &&
		    spent * expected > band->share * done &&
		    row_qp < H264ENC_RATE_QP_MAX) {
			row_qp += H264ENC_BAND_QP_STEP;
			if (row_qp > H264ENC_RATE_QP_MAX)
				row_qp = H264ENC_RATE_QP_MAX;
		}
	}

	/* The skips at the end of a P slice, and the end of the slice. */
	if (is_idr == 0 && skip_run > 0U)
		h264enc_bits_ue(&band->bits, skip_run);

	/* The slice's end. */
	h264enc_bits_end(&band->bits);

	/* A slice that did not fit its RBSP fails the picture. */
	band->nal_size = 0U;
	band->error = ENOBUFS;
	if (band->bits.overflow != 0)
		return;

	/* The slice as a NAL unit: an IDR picture's, or one of a P picture. */
	nal_header = 0x41U;
	if (is_idr != 0)
		nal_header = 0x65U;

	/* Its NAL unit. */
	band->nal_size = h264enc_nal(band->rbsp, band->bits.size, nal_header, band->nal, band->room);
	if (band->nal_size == 0U)
		return;

	/* Succeeded: the band's NAL unit is in band->nal. */
	band->error = 0;
}

/* The number of bits written into the band's slice so far. */
static uint64_t
band_bits(
	const struct h264enc_band *band)
{
	/* Succeeded: the whole bytes, and the bits that wait for theirs. */
	return (uint64_t)band->bits.size * 8U + band->bits.held_bits;
}

/* Writes the slice header (7.3.3) of the slice that holds a band. */
static void
band_write_header(
	const struct h264sw_enc *enc,
	struct h264enc_band *band,
	int is_idr)
{
	struct h264enc_bits *bits;

	/* first_mb_in_slice, slice_type (7: all I, 5: all P), pic_parameter_set_id and frame_num. */
	bits = &band->bits;
	h264enc_bits_ue(bits, band->first_row * enc->mb_w);
	if (is_idr != 0)
		h264enc_bits_ue(bits, 7U);
	else
		h264enc_bits_ue(bits, 5U);

	/* The slice's first field and picture set. */
	h264enc_bits_ue(bits, 0U);
	h264enc_bits_put(bits, enc->frame_num, 4U);

	/* idr_pic_id and the marking of an IDR picture, or a P picture's reference lists and marking unchanged. */
	if (is_idr != 0) {
		h264enc_bits_ue(bits, enc->idr_id);
		h264enc_bits_put(bits, 0U, 1U);
		h264enc_bits_put(bits, 0U, 1U);
	} else {
		h264enc_bits_put(bits, 0U, 1U);
		h264enc_bits_put(bits, 0U, 1U);
		h264enc_bits_put(bits, 0U, 1U);
	}

	/* slice_qp_delta, and disable_deblocking_filter_idc 1: no filter. */
	h264enc_bits_se(bits, (int32_t)enc->qp - 26);
	h264enc_bits_ue(bits, 1U);
}

/*
 * Starts a worker for each band beside the caller's.  Returns the pool, or
 * NULL when none could be made: the caller then codes every band itself.
 */
static struct h264enc_pool *
band_pool_start(
	struct h264sw_enc *enc,
	const struct media_threads *threads)
{
	struct h264enc_pool *pool;
	struct h264enc_worker *worker;
	const char *name;
	uint32_t index;
	int error;

	/* The pool, with every count cleared. */
	pool = (struct h264enc_pool *)calloc(1U, sizeof(*pool));
	if (pool == NULL)
		return NULL;

	/* Its lock. */
	error = media_os_mutex_init(&pool->lock);
	if (error != 0) {
		free(pool);
		return NULL;
	}

	/* The condition the workers wait for a picture on. */
	error = media_os_cond_init(&pool->work);
	if (error != 0) {
		media_os_mutex_destroy(&pool->lock);
		free(pool);
		return NULL;
	}

	/* The condition the caller waits for the bands on. */
	error = media_os_cond_init(&pool->done);
	if (error != 0) {
		media_os_cond_destroy(&pool->work);
		media_os_mutex_destroy(&pool->lock);
		free(pool);
		return NULL;
	}

	/* The caller's way of making threads, when it gave one, and the name it gives them. */
	pool->enc = enc;
	name = H264ENC_BAND_THREAD_NAME;
	if (threads != NULL) {
		pool->calls = *threads;
		pool->given = 1;
		if (threads->name != NULL)
			name = threads->name;
	}

	/* The workers; one that cannot start leaves the bands to those before it and to the caller. */
	for (index = 0U; index + 1U < enc->band_count; index++) {
		worker = &pool->workers[index];
		if (pool->given != 0)
			error = pool->calls.start(pool->calls.context, name, band_worker_main, pool, &worker->handle);
		else
			error = media_os_thread_start(&worker->thread, band_worker_main, pool);

		/* A thread that could not start leaves fewer. */
		if (error != 0)
			break;

		/* One more thread. */
		pool->count++;
	}

	/* Without a worker the pool is of no use. */
	if (pool->count == 0U) {
		band_pool_stop(pool);
		return NULL;
	}

	/* Succeeded: the workers wait for the first picture. */
	return pool;
}

/* Does a job with every band with the workers, and returns when all are done. */
static void
band_pool_run(
	struct h264enc_pool *pool,
	int job,
	const struct media_encoder_picture *picture,
	int is_idr)
{
	/* A new turn of the workers over the picture's bands. */
	media_os_mutex_lock(&pool->lock);

	pool->job = job;
	pool->picture = picture;
	pool->is_idr = is_idr;
	pool->next = 0U;
	pool->left = pool->enc->band_count;
	pool->turn++;
	media_os_cond_broadcast(&pool->work);

	/* The caller codes bands too, then waits for those the workers took. */
	band_pool_take(pool);
	while (pool->left > 0U)
		media_os_cond_wait(&pool->done, &pool->lock);

	media_os_mutex_unlock(&pool->lock);
}

/*
 * Takes and does the bands of the turn until none is left.  The lock is held
 * on entry and on return, and not while a band is done.
 */
static void
band_pool_take(
	struct h264enc_pool *pool)
{
	const struct media_encoder_picture *picture;
	struct h264enc_band *band;
	int is_idr;
	int job;

	/* Each band no thread took yet. */
	while (pool->next < pool->enc->band_count) {
		/* The band is this thread's, with the job and the picture of the turn it belongs to. */
		band = &pool->enc->bands[pool->next];
		pool->next++;
		job = pool->job;
		picture = pool->picture;
		is_idr = pool->is_idr;

		/* Its part of the job, beside the other threads. */
		media_os_mutex_unlock(&pool->lock);

		/* The band's work, without the lock. */
		band_do(pool->enc, band, job, picture, is_idr);

		/* Then the lock again, to say it is done. */
		media_os_mutex_lock(&pool->lock);

		/* The last band done lets the caller go. */
		pool->left--;
		if (pool->left == 0U)
			media_os_cond_signal(&pool->done);
	}
}

/* Tells the workers to end, waits for them, and frees the pool. */
static void
band_pool_stop(
	struct h264enc_pool *pool)
{
	struct h264enc_worker *worker;
	uint32_t index;

	/* Every worker is waiting for a turn, or coming to wait for one. */
	media_os_mutex_lock(&pool->lock);

	pool->quit = 1;
	media_os_cond_broadcast(&pool->work);

	media_os_mutex_unlock(&pool->lock);

	/* Each worker ends, joined the way it was started. */
	for (index = 0U; index < pool->count; index++) {
		worker = &pool->workers[index];
		if (pool->given != 0)
			pool->calls.join(pool->calls.context, worker->handle);
		else
			media_os_thread_join(&worker->thread);
	}

	/* The conditions, the lock and the pool. */
	media_os_cond_destroy(&pool->done);
	media_os_cond_destroy(&pool->work);
	media_os_mutex_destroy(&pool->lock);
	free(pool);
}

/*
 * What a worker runs from its start to the close: it takes bands of each turn
 * it sees.  A worker that slept through turns takes those of the latest one.
 */
static void
band_worker_main(
	void *argument)
{
	struct h264enc_pool *pool;
	uint64_t seen;

	/* The turns start at 1, so 0 is one not seen. */
	pool = (struct h264enc_pool *)argument;
	seen = 0U;
	media_os_mutex_lock(&pool->lock);

	/* Each turn until the close. */
	for (;;) {
		/* Waits for a picture this worker has not looked at, or for the close. */
		while (pool->turn == seen && pool->quit == 0)
			media_os_cond_wait(&pool->work, &pool->lock);

		/* The close ends the thread. */
		if (pool->quit != 0)
			break;

		/* Codes what is left of its bands. */
		seen = pool->turn;
		band_pool_take(pool);
	}

	media_os_mutex_unlock(&pool->lock);
}

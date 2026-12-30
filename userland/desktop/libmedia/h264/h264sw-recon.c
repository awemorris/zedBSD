/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stages a picture's macroblocks go through in the software H.264
 * decoder (preparation, samples, deblocking by rows) and the threads that
 * do them.  The preparation of a macroblock's work is in
 * h264sw-recon-prepare.c and the reconstruction of its samples from that
 * work in h264sw-recon-samples.c.
 */

#include "h264sw-recon.h"
#include "h264sw-context.h"
#include "h264sw-deblock.h"
#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/libmedia/media-os.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The macroblocks a thread takes at once: few enough that the other threads find work beside it, enough to keep the mutex quiet. */
#define RECON_TAKE_MAX 8U

/*
 * The macroblocks not taken that are worth waking a worker for: a row's
 * while the parsing goes on, and this many once the parsing thread takes
 * work itself.  A wake for every few macroblocks would cost the parsing
 * thread more than they do; the workers awake take them without one.
 */
#define RECON_WAKE_LAST 32U

/* The rows past the oldest entry not taken that a thread looks through for work its neighbours allow. */
#define RECON_LOOK_ROWS 2U

/* A size of at least one cache line, kept between the parsing thread's own counts and the shared ones. */
#define RECON_CACHE_LINE 64U

/* The state of a place of the ring under threads: free or waiting to be taken, taken by a thread, its samples in place. */
#define RECON_JOB_WAITING 0U
#define RECON_JOB_TAKEN 1U
#define RECON_JOB_DONE 2U

/* What a thread took: nothing, the samples of a group of macroblocks, or a row to deblock. */
#define RECON_TASK_NONE 0U
#define RECON_TASK_SAMPLES 1U
#define RECON_TASK_DEBLOCK 2U

/* The neighbours of struct h264sw_mb_job's neighbours, in the order recon_job_ready looks at them. */
#define RECON_NEIGHBOURS 4U

/* Deblocked rows are cleaned from the cache to memory, where the system is known to let a program do that. */
#if defined(__aarch64__) && defined(__ZEDBSD__)
#define RECON_CLEAN_ROWS 1
#endif

/*
 * One worker thread of a decoder's stages.
 *
 * owner: the threads it serves.  thread or handle: the thread as the
 * system's threads or the caller's start made it; the record stays in
 * place until the thread is joined.  work: the condition it alone waits
 * for work on.  idle: 1 while it waits there and was not woken yet (under
 * the owner's mutex).
 */
struct recon_worker {
	struct h264sw_recon_threads *owner;
	struct media_os_thread thread;
	void *handle;
	struct media_os_cond work;
	int idle;
};

/*
 * A piece of work a thread took under the mutex and does outside it.
 *
 * kind: RECON_TASK_*.  picture: the picture it belongs to.  For samples,
 * the entries first .. first + count - 1 of the ring (entry n of the
 * picture is in jobs[n % job_capacity]); for a deblock, the row.
 */
struct recon_task {
	unsigned kind;
	struct h264sw_picture_ctx *picture;
	unsigned first;
	unsigned count;
	unsigned row;
};

/*
 * The threads of a decoder's stages, and the state they share.
 *
 * The parsing thread's own counts, which no other thread reads: written,
 * the entries prepared in the picture so far (in decoding order);
 * free_seen, the value of retired it saw last (retired only grows, so the
 * ring has at least the room it shows).  pad keeps them off the cache line
 * of the shared state.
 *
 * Under lock (the mutex), with the picture's rows_done and deblock_row:
 * picture, the picture whose work the threads take, NULL once it is let
 * go; published, the entries handed over; next_take, the oldest entry
 * not taken; retired, the entries before it all have their samples in
 * place and their places in the ring free (retired <= next_take <=
 * published); state, the RECON_JOB_* of each place of the ring
 * (state_capacity places); mb_done, 1 for each macroblock whose samples
 * are in place (mb_done_capacity macroblocks); slice_count, the
 * picture's slices when the work was last handed over; deblocking, 1
 * while a thread deblocks a row; running, the threads doing taken work
 * outside the mutex (the picture is not let go before it is 0); waiting, 1
 * while the parsing thread waits on progress; quit, 1 when the workers are
 * to end.
 *
 * deblock_view: a copy of the picture made when its work is first handed
 * over (view_ready), which the thread deblocking a row uses alone, with
 * the slice_count of the work handed over (the parsing thread changes the
 * picture's own while the row is deblocked).
 *
 * count: the threads, the caller's included.  given: 1 when the caller's
 * calls make the threads.  workers: count - 1 of them.
 */
struct h264sw_recon_threads {
	unsigned written;
	unsigned free_seen;
	unsigned char pad[RECON_CACHE_LINE];
	struct media_os_mutex lock;
	struct media_os_cond progress;
	struct h264sw_picture_ctx *picture;
	unsigned published;
	unsigned next_take;
	unsigned retired;
	uint8_t *state;
	unsigned state_capacity;
	uint8_t *mb_done;
	unsigned mb_done_capacity;
	unsigned slice_count;
	int deblocking;
	unsigned running;
	int waiting;
	int quit;
	struct h264sw_picture_ctx deblock_view;
	int view_ready;
	unsigned count;
	int given;
	struct media_threads calls;
	struct recon_worker workers[H264SW_RECON_THREADS_MAX - 1U];
};

/*
 * The names of the worker threads, by worker (the caller's thread keeps
 * its own).  Constant for the life of the program.
 */
static const char *const recon_thread_names[H264SW_RECON_THREADS_MAX - 1U] = {
	"h264-decode-1",
	"h264-decode-2",
	"h264-decode-3"
};

/* Forward declarations of the static functions. */
static void recon_deblock_ready(struct h264sw_picture_ctx *picture);
static void recon_deblock_rows(struct h264sw_picture_ctx *picture, unsigned first_row, unsigned end_row);
static void recon_reset_counts(struct h264sw_picture_ctx *picture);
static int recon_queue_threads(struct h264sw_slice_ctx *ctx, struct h264sw_recon_threads *threads);
static void recon_hand_over(struct h264sw_recon_threads *threads, struct h264sw_picture_ctx *picture);
static void recon_help(struct h264sw_recon_threads *threads, struct h264sw_picture_ctx *picture, int to_end);
static int recon_take(struct h264sw_recon_threads *threads, struct recon_task *task);
static int recon_deblock_due(const struct h264sw_recon_threads *threads);
static int recon_job_ready(const struct h264sw_recon_threads *threads, const struct h264sw_mb_job *job, unsigned first, unsigned count);
static void recon_run(struct h264sw_recon_threads *threads, const struct recon_task *task);
static void recon_finish(struct h264sw_recon_threads *threads, const struct recon_task *task);
static struct recon_worker *recon_wake_choose(struct h264sw_recon_threads *threads, unsigned least);
static void recon_worker_main(void *argument);

/*
 * Reconstructs the current macroblock (ctx->mb_addr, ctx->n, ctx->syntax).
 *
 * The specification is the comment of the declaration in
 * h264sw-recon.h.  The macroblock is prepared, then its samples are
 * reconstructed from the work prepared.
 */
int
h264sw_recon_mb(
	struct h264sw_slice_ctx *ctx)
{
	int error;

	/* Refuses a missing context, and a macroblock whose syntax was not parsed into the context's own record. */
	if (ctx == NULL)
		return EINVAL;
	if (ctx->job != &ctx->own_job)
		return EINVAL;

	/* The record holds the levels; it is no longer the slice's place. */
	ctx->job = NULL;

	/* Derives the motion and the modes, checks the references and records the work. */
	error = h264sw_recon_prepare(ctx, &ctx->own_job);
	if (error != 0)
		return error;

	/* Writes the samples from the work. */
	h264sw_recon_samples(ctx->picture, &ctx->own_job);

	/* Succeeded: the macroblock's samples, motion and modes are in place. */
	return 0;
}

/*
 * Empties a picture's stages for a new picture (or a dropped one).
 *
 * The specification is the comment of the declaration in
 * h264sw-recon.h.
 */
void
h264sw_recon_reset(
	struct h264sw_picture_ctx *picture)
{
	struct h264sw_recon_threads *threads;

	/* Without threads the counts are the caller's alone. */
	threads = picture->threads;
	if (threads == NULL) {
		/* Empties the counts at once. */
		recon_reset_counts(picture);
		return;
	}

	/* Gives up the work not taken, waits for the work taken, and empties the counts before the threads see the picture again. */
	media_os_mutex_lock(&threads->lock);

	/* Takes the picture from the threads: nothing more is taken, and the work taken is waited for. */
	threads->picture = NULL;
	while (threads->running > 0U) {
		/* Waits for a thread to finish what it took. */
		threads->waiting = 1;
		media_os_cond_wait(&threads->progress, &threads->lock);
		threads->waiting = 0;
	}

	/* Nothing is prepared, handed over or taken, and no row is being deblocked or has a copy of the picture. */
	threads->written = 0;
	threads->free_seen = 0;
	threads->published = 0;
	threads->next_take = 0;
	threads->retired = 0;
	threads->slice_count = 0;
	threads->deblocking = 0;
	threads->view_ready = 0;

	/* Frees every place of the ring. */
	if (threads->state != NULL)
		memset(threads->state, RECON_JOB_WAITING, threads->state_capacity);

	/* Marks no macroblock in place. */
	if (threads->mb_done != NULL)
		memset(threads->mb_done, 0, threads->mb_done_capacity);

	/* Empties the picture's own counts. */
	recon_reset_counts(picture);

	/* The threads take the picture's work once it is handed over. */
	threads->picture = picture;

	media_os_mutex_unlock(&threads->lock);
}

/*
 * Chooses where the current macroblock's work is built.
 *
 * The specification is the comment of the declaration in
 * h264sw-recon.h.
 */
int
h264sw_recon_place(
	struct h264sw_slice_ctx *ctx)
{
	struct h264sw_picture_ctx *picture;
	struct h264sw_recon_threads *threads;
	unsigned index;

	/* Nothing can be placed without a context and its picture. */
	if (ctx == NULL)
		return EINVAL;
	picture = ctx->picture;
	if (picture == NULL)
		return EINVAL;

	/* Without a ring the work is built in the context's own record. */
	if (picture->jobs == NULL) {
		ctx->job = &ctx->own_job;

		/* Succeeded: the place is the context's record. */
		return 0;
	}

	/* A ring needs its size and the row counts. */
	if (picture->job_capacity == 0U)
		return EINVAL;
	if (picture->rows_done == NULL)
		return EINVAL;

	/* With threads an entry is reused only once it has its samples; the caller works beside the threads until then. */
	threads = picture->threads;
	if (threads != NULL) {
		if (threads->written - threads->free_seen >= picture->job_capacity)
			recon_help(threads, picture, 0);
		ctx->job = &picture->jobs[threads->written % picture->job_capacity];

		/* Succeeded: the place is the next one of the ring. */
		return 0;
	}

	/* Without threads a full ring first has its waiting work reconstructed. */
	if (picture->job_count >= picture->job_capacity)
		h264sw_recon_drain(picture);
	index = (picture->job_head + picture->job_count) % picture->job_capacity;
	ctx->job = &picture->jobs[index];

	/* Succeeded: the place is the one after the last entry waiting. */
	return 0;
}

/*
 * Puts the current macroblock through the stages of its picture.
 *
 * The specification is the comment of the declaration in
 * h264sw-recon.h.
 */
int
h264sw_recon_queue(
	struct h264sw_slice_ctx *ctx)
{
	struct h264sw_picture_ctx *picture;
	struct h264sw_mb_job *job;
	int error;

	/* Refuses a context whose picture has no ring of work. */
	if (ctx == NULL)
		return EINVAL;
	picture = ctx->picture;
	if (picture == NULL)
		return EINVAL;
	if (picture->jobs == NULL)
		return EINVAL;
	if (picture->job_capacity == 0U)
		return EINVAL;
	if (picture->rows_done == NULL)
		return EINVAL;

	/* The macroblock must have been parsed into a place of the ring (h264sw_recon_place): its levels are there. */
	if (ctx->job == NULL || ctx->job == &ctx->own_job)
		return EINVAL;

	/* With threads the parsing only prepares the work and hands it over. */
	if (picture->threads != NULL) {
		error = recon_queue_threads(ctx, picture->threads);
		if (error != 0)
			return error;

		/* Succeeded: the macroblock is in the stages. */
		return 0;
	}

	/* Prepares the macroblock into its place; an error leaves the ring as it was. */
	job = ctx->job;
	ctx->job = NULL;
	error = h264sw_recon_prepare(ctx, job);
	if (error != 0)
		return error;
	picture->job_count++;

	/* Reconstructs the samples of the work waiting, in decoding order. */
	h264sw_recon_drain(picture);

	/* Deblocks the rows that are ready. */
	recon_deblock_ready(picture);

	/* Succeeded: the macroblock is in the stages. */
	return 0;
}

/*
 * Reconstructs the samples of every macroblock still waiting in the ring of a picture.
 *
 * Each macroblock reconstructed counts in its row's rows_done.
 */
void
h264sw_recon_drain(
	struct h264sw_picture_ctx *picture)
{
	const struct h264sw_mb_job *job;

	/* A picture without a ring has nothing waiting. */
	if (picture->jobs == NULL)
		return;
	if (picture->job_capacity == 0U)
		return;

	/* With threads the caller works beside them until every macroblock is in place and no row is being deblocked. */
	if (picture->threads != NULL) {
		recon_help(picture->threads, picture, 1);
		return;
	}

	/* Takes the oldest work first, until none waits. */
	while (picture->job_count > 0U) {
		/* Writes the macroblock's samples. */
		job = &picture->jobs[picture->job_head];
		h264sw_recon_samples(picture, job);

		/* Counts the macroblock in its row. */
		if (picture->rows_done != NULL)
			picture->rows_done[job->y]++;

		/* Moves to the next entry of the ring. */
		picture->job_head = (picture->job_head + 1U) % picture->job_capacity;
		picture->job_count--;
	}
}

/*
 * Deblocks the rows of a picture not yet deblocked, in order.
 *
 * The specification is the comment of the declaration in
 * h264sw-recon.h.
 */
void
h264sw_recon_deblock_rest(
	struct h264sw_picture_ctx *picture)
{
	/* Filters the rows left when the picture is filtered. */
	if (picture->filter != 0)
		recon_deblock_rows(picture, picture->deblock_row, picture->height_mbs);

	/* Every row is deblocked now. */
	picture->deblock_row = picture->height_mbs;
}

/*
 * Starts the threads of a decoder's stages.
 *
 * The specification is the comment of the declaration in
 * h264sw-recon.h.  A mutex or condition that cannot be made counts as no
 * thread started.
 */
int
h264sw_recon_threads_start(
	unsigned count,
	const struct media_threads *calls,
	struct h264sw_recon_threads **made)
{
	struct h264sw_recon_threads *threads;
	struct recon_worker *worker;
	unsigned index;
	int error;

	/* Nothing can be returned without the place to return it. */
	if (made == NULL)
		return EINVAL;
	*made = NULL;

	/* One thread is the caller's alone, and no more than the most are started. */
	if (count <= 1U)
		return 0;
	if (count > H264SW_RECON_THREADS_MAX)
		count = H264SW_RECON_THREADS_MAX;

	/* Allocates the threads' state with every count cleared. */
	threads = calloc(1, sizeof(*threads));
	if (threads == NULL)
		return ENOMEM;

	/* Makes the mutex; without it the caller works alone. */
	error = media_os_mutex_init(&threads->lock);
	if (error != 0) {
		free(threads);
		return 0;
	}

	/* Makes the condition the parsing thread waits for progress on. */
	error = media_os_cond_init(&threads->progress);
	if (error != 0) {
		media_os_mutex_destroy(&threads->lock);
		free(threads);
		return 0;
	}

	/* Keeps the caller's way of making threads. */
	threads->count = 1U;
	if (calls != NULL) {
		threads->calls = *calls;
		threads->given = 1;
	}

	/* Starts the workers; one that cannot start leaves the work to those started before it. */
	for (index = 0U;
	     index + 1U < count;
	     index++) {
		/* Makes the condition the worker waits for work on. */
		worker = &threads->workers[index];
		worker->owner = threads;
		error = media_os_cond_init(&worker->work);
		if (error != 0)
			break;

		/* Starts the worker with the caller's calls when given, else as a system thread. */
		if (threads->given) {
			error = threads->calls.start(threads->calls.context, recon_thread_names[index], recon_worker_main, worker, &worker->handle);
		} else {
			error = media_os_thread_start(&worker->thread, recon_worker_main, worker);
		}

		/* A worker that did not start ends the starting. */
		if (error != 0) {
			media_os_cond_destroy(&worker->work);
			break;
		}

		/* The worker is running and is joined when the threads stop. */
		threads->count++;
	}

	/* No worker started: the caller works alone. */
	if (threads->count == 1U) {
		media_os_cond_destroy(&threads->progress);
		media_os_mutex_destroy(&threads->lock);
		free(threads);
		return 0;
	}

	/* Succeeded: the workers wait for the first picture's work. */
	*made = threads;
	return 0;
}

/*
 * Stops the threads of a decoder's stages and frees them.
 *
 * The workers are told to end and woken, then joined in order.
 */
void
h264sw_recon_threads_stop(
	struct h264sw_recon_threads *threads)
{
	struct recon_worker *worker;
	unsigned index;

	/* Nothing to stop. */
	if (threads == NULL)
		return;

	/* Tells every worker to end, waking those that wait for work. */
	media_os_mutex_lock(&threads->lock);

	threads->quit = 1;

	/* Wakes every worker, each on its own condition. */
	for (index = 0U;
	     index + 1U < threads->count;
	     index++)
		media_os_cond_signal(&threads->workers[index].work);

	media_os_mutex_unlock(&threads->lock);

	/* Waits for each worker to end, the way it was started. */
	for (index = 0U;
	     index + 1U < threads->count;
	     index++) {
		/* Joins the worker with the caller's calls when given, else as a system thread. */
		worker = &threads->workers[index];
		if (threads->given) {
			threads->calls.join(threads->calls.context, worker->handle);
		} else {
			media_os_thread_join(&worker->thread);
		}

		/* Frees the condition, which nothing waits on or signals any more. */
		media_os_cond_destroy(&worker->work);
	}

	/* Frees the condition, the mutex, the state and the records. */
	media_os_cond_destroy(&threads->progress);
	media_os_mutex_destroy(&threads->lock);
	free(threads->state);
	free(threads->mb_done);
	free(threads);
}

/*
 * Tells how many threads do a picture's work, the caller's included.
 */
unsigned
h264sw_recon_threads_count(
	const struct h264sw_recon_threads *threads)
{
	/* Without threads the caller does it all. */
	if (threads == NULL)
		return 1U;

	/* The workers and the caller. */
	return threads->count;
}

/*
 * Sizes the threads' records for a ring and a picture.
 *
 * The records only grow; no picture is in the threads' hands, so no
 * worker reads them meanwhile.
 */
int
h264sw_recon_threads_size(
	struct h264sw_recon_threads *threads,
	unsigned job_capacity,
	unsigned size_mbs)
{
	uint8_t *state;
	uint8_t *mb_done;

	/* Without threads there is nothing to size. */
	if (threads == NULL)
		return 0;

	/* Grows the state of the places of the ring, all free. */
	if (threads->state_capacity < job_capacity) {
		state = calloc(job_capacity, 1);
		if (state == NULL)
			return ENOMEM;
		free(threads->state);
		threads->state = state;
		threads->state_capacity = job_capacity;
	}

	/* Grows the marks of the macroblocks in place, none set. */
	if (threads->mb_done_capacity < size_mbs) {
		mb_done = calloc(size_mbs, 1);
		if (mb_done == NULL)
			return ENOMEM;
		free(threads->mb_done);
		threads->mb_done = mb_done;
		threads->mb_done_capacity = size_mbs;
	}

	/* Succeeded: the records fit the sequence. */
	return 0;
}

/*
 * Deblocks the rows of a picture that are ready, in order.
 *
 * Row r is ready when it is the first row not deblocked, and its
 * macroblocks and those of row r + 1 are all in place: the intra
 * prediction of row r + 1 reads row r before the filter changes it.  The
 * last row waits for the end of the picture.
 */
static void
recon_deblock_ready(
	struct h264sw_picture_ctx *picture)
{
	unsigned row;

	/* Moves down the rows while each is ready. */
	while (picture->deblock_row + 1U < picture->height_mbs) {
		/* Stops at a row, or a row below it, that still lacks a macroblock. */
		row = picture->deblock_row;
		if (picture->rows_done[row] < picture->width_mbs)
			break;
		if (picture->rows_done[row + 1U] < picture->width_mbs)
			break;

		/* Filters the row when the picture is filtered. */
		if (picture->filter != 0)
			recon_deblock_rows(picture, row, row + 1U);
		picture->deblock_row = row + 1U;
	}
}

/*
 * Deblocks the macroblock rows first_row .. end_row - 1 and, with
 * RECON_CLEAN_ROWS, cleans the samples that are final then to memory.
 *
 * The cleaning changes no sample and nothing depends on it: on a Raspberry
 * Pi 5 decoding was measured to be faster with it, its wait included.
 */
static void
recon_deblock_rows(
	struct h264sw_picture_ctx *picture,
	unsigned first_row,
	unsigned end_row)
{
#ifdef RECON_CLEAN_ROWS
	uint64_t type;
	uintptr_t address;
	uintptr_t end;
	size_t line;
	size_t row_bytes;
	unsigned plane;
#endif

	/* Filters the rows. */
	h264sw_deblock_rows(picture, first_row, end_row);

#ifdef RECON_CLEAN_ROWS
	/* Reads the bytes of the smallest data cache line (DminLine of CTR_EL0). */
	__asm__ __volatile__("mrs %0, ctr_el0" : "=r"(type));
	line = (size_t)4U << ((type >> 16) & 15U);

	/* Cleans the rows in each plane. */
	for (plane = 0U; plane < 3U; plane++) {
		/* The rows' samples; the last quarter of a row (4 luma, 2 chroma lines) is left to the next row, whose filter changes it. */
		row_bytes = picture->frame->stride[plane] * (plane == 0U ? 16U : 8U);
		address = (uintptr_t)picture->frame->plane[plane];
		end = address + end_row * row_bytes;
		address += first_row * row_bytes;
		if (first_row != 0U)
			address -= row_bytes / 4U;
		if (end_row < picture->height_mbs)
			end -= row_bytes / 4U;

		/* Cleans each cache line from the one that holds the first byte. */
		for (address &= ~(uintptr_t)(line - 1U); address < end; address += line)
			__asm__ __volatile__("dc cvac, %0" : : "r"(address) : "memory");
	}

	/* Waits until the lines are cleaned. */
	__asm__ __volatile__("dsb sy" : : : "memory");
#endif
}

/* Empties the counts of a picture's stages: no work waits, no row has a macroblock in place or is deblocked. */
static void
recon_reset_counts(
	struct h264sw_picture_ctx *picture)
{
	unsigned row;

	/* No work waits. */
	picture->job_head = 0;
	picture->job_count = 0;

	/* No row is deblocked. */
	picture->deblock_row = 0;

	/* A picture without the row counts has nothing more to empty. */
	if (picture->rows_done == NULL)
		return;

	/* No row has a macroblock in place. */
	for (row = 0; row < picture->height_mbs; row++)
		picture->rows_done[row] = 0;
}

/*
 * Prepares the current macroblock into the ring and hands the work over a row at a time.
 *
 * The place (h264sw_recon_place) is reused only once the entry that had
 * it has its samples in place.
 */
static int
recon_queue_threads(
	struct h264sw_slice_ctx *ctx,
	struct h264sw_recon_threads *threads)
{
	struct h264sw_picture_ctx *picture;
	struct h264sw_mb_job *job;
	struct recon_worker *worker;
	int error;

	/* Prepares the macroblock into its place; an error leaves the ring as it was. */
	picture = ctx->picture;
	job = ctx->job;
	ctx->job = NULL;
	error = h264sw_recon_prepare(ctx, job);
	if (error != 0)
		return error;
	threads->written++;

	/* Hands over the work prepared once a row ends; a worker is woken without the mutex, which it takes first. */
	if (job->x + 1U == picture->width_mbs) {
		media_os_mutex_lock(&threads->lock);

		recon_hand_over(threads, picture);
		worker = recon_wake_choose(threads, picture->width_mbs);

		media_os_mutex_unlock(&threads->lock);

		/* Wakes the worker chosen, if one waited. */
		if (worker != NULL)
			media_os_cond_signal(&worker->work);
	}

	/* Succeeded: the macroblock is in the ring. */
	return 0;
}

/*
 * Hands the entries prepared over to the threads (the mutex held).
 *
 * The first hand-over of a picture also makes the copy of the picture
 * the deblocking uses; no row of it is being deblocked before then.
 */
static void
recon_hand_over(
	struct h264sw_recon_threads *threads,
	struct h264sw_picture_ctx *picture)
{
	/* Copies the picture for the deblocking once. */
	if (threads->view_ready == 0) {
		threads->deblock_view = *picture;
		threads->view_ready = 1;
	}

	/*
	 * Publishes the entries prepared and the slices they belong to (each
	 * entry's slice is recorded before its macroblocks are parsed), and
	 * takes the room the threads have freed.
	 */
	threads->published = threads->written;
	threads->slice_count = picture->slice_count;
	threads->free_seen = threads->retired;
}

/*
 * Works beside the threads from the parsing thread.
 *
 * Everything prepared is handed over first.  With to_end 0 it returns
 * as soon as the ring has room for one more entry; with to_end 1, once
 * every entry has its samples in place and no row is being deblocked,
 * and then the threads let the picture go.
 */
static void
recon_help(
	struct h264sw_recon_threads *threads,
	struct h264sw_picture_ctx *picture,
	int to_end)
{
	struct recon_task task;
	struct recon_worker *worker;
	int took;

	/* Works beside the threads under the mutex, which the work itself is done outside of. */
	media_os_mutex_lock(&threads->lock);

	/* Hands over everything prepared first. */
	recon_hand_over(threads, picture);

	/* Takes work until the ring has room or the picture's work is over. */
	for (;;) {
		/* Stops once the oldest entries have freed a place, when only room is wanted. */
		if (to_end == 0 &&
		    threads->written - threads->retired < picture->job_capacity)
			break;

		/* Does a piece of work outside the mutex, first waking a worker when much more waits. */
		took = recon_take(threads, &task);
		if (took != 0) {
			worker = recon_wake_choose(threads, RECON_WAKE_LAST);
			media_os_mutex_unlock(&threads->lock);

			/* Wakes the worker chosen, if one waited. */
			if (worker != NULL)
				media_os_cond_signal(&worker->work);

			/* Does the work and records it. */
			recon_run(threads, &task);
			media_os_mutex_lock(&threads->lock);
			recon_finish(threads, &task);
			continue;
		}

		/* Stops once nothing is taken, nothing waits and no row is due: the picture's work is over. */
		if (to_end != 0 &&
		    threads->running == 0U &&
		    threads->retired == threads->published)
			break;

		/* Waits for a thread to finish what it took. */
		threads->waiting = 1;
		media_os_cond_wait(&threads->progress, &threads->lock);
		threads->waiting = 0;
	}

	/* Keeps the room seen. */
	threads->free_seen = threads->retired;

	/* Lets an ended picture go, so that its concealment and its last rows are the caller's alone. */
	if (to_end != 0)
		threads->picture = NULL;

	media_os_mutex_unlock(&threads->lock);
}

/*
 * Takes a piece of the picture's work (the mutex held).
 *
 * A row due for its deblocking comes first, while its samples are still
 * in the caches; a picture left unfiltered only counts its rows.  Then
 * the oldest entry handed over and not taken whose intra neighbours have
 * their samples in place, with the entries after it whose neighbours are
 * in place or in the group, up to RECON_TAKE_MAX; the search goes no
 * further than RECON_LOOK_ROWS rows past the oldest entry not taken.
 * Returns 1 with the task, or 0 when nothing can be taken now.
 */
static int
recon_take(
	struct h264sw_recon_threads *threads,
	struct recon_task *task)
{
	struct h264sw_picture_ctx *picture;
	const struct h264sw_mb_job *job;
	unsigned capacity;
	unsigned look_end;
	unsigned entry;
	unsigned first;
	unsigned count;
	int due;
	int ready;

	/* Nothing to take between pictures or before the first hand-over. */
	task->kind = RECON_TASK_NONE;
	picture = threads->picture;
	if (picture == NULL)
		return 0;
	if (threads->published == 0U)
		return 0;

	/* Takes the next row due for its deblocking; an unfiltered picture's rows are only counted. */
	for (;;) {
		/* Stops at a row not due yet. */
		due = recon_deblock_due(threads);
		if (due == 0)
			break;

		/* Counts a row of a picture left unfiltered as deblocked. */
		if (picture->filter == 0) {
			picture->deblock_row++;
			continue;
		}

		/*
		 * The row is this thread's: deblocking keeps every other row
		 * waiting (the rows are deblocked one at a time, in order), and
		 * running keeps the picture from being let go under it.
		 */
		threads->deblocking = 1;
		threads->running++;
		threads->deblock_view.slice_count = threads->slice_count;
		task->kind = RECON_TASK_DEBLOCK;
		task->picture = picture;
		task->row = picture->deblock_row;

		/* Succeeded: a row to deblock. */
		return 1;
	}

	/* Finds the oldest entry not taken that its neighbours allow, within the rows looked through. */
	capacity = picture->job_capacity;
	look_end = threads->next_take + RECON_LOOK_ROWS * picture->width_mbs + RECON_TAKE_MAX;
	if (look_end > threads->published)
		look_end = threads->published;
	first = look_end;
	for (entry = threads->next_take;
	     entry < look_end;
	     entry++) {
		/* Skips an entry another thread took. */
		if (threads->state[entry % capacity] != RECON_JOB_WAITING)
			continue;

		/* Stops at the first entry whose neighbours have their samples. */
		job = &picture->jobs[entry % capacity];
		ready = recon_job_ready(threads, job, entry, 0U);
		if (ready != 0) {
			first = entry;
			break;
		}
	}

	/* Nothing can be taken now. */
	if (first == look_end)
		return 0;

	/* Takes the entries that follow it too, while each waits and its neighbours are in place or in the group. */
	count = 1U;
	while (count < RECON_TAKE_MAX && first + count < threads->published) {
		/* Stops at an entry another thread took. */
		entry = first + count;
		if (threads->state[entry % capacity] != RECON_JOB_WAITING)
			break;

		/* Stops at an entry whose neighbours are not in place yet. */
		job = &picture->jobs[entry % capacity];
		ready = recon_job_ready(threads, job, first, count);
		if (ready == 0)
			break;
		count++;
	}

	/* Marks the group taken. */
	for (entry = first;
	     entry < first + count;
	     entry++)
		threads->state[entry % capacity] = RECON_JOB_TAKEN;

	/* Moves the oldest entry not taken past the entries taken. */
	while (threads->next_take < threads->published &&
	       threads->state[threads->next_take % capacity] != RECON_JOB_WAITING)
		threads->next_take++;

	/* The group is this thread's; running keeps the picture from being let go under it. */
	threads->running++;
	task->kind = RECON_TASK_SAMPLES;
	task->picture = picture;
	task->first = first;
	task->count = count;

	/* Succeeded: a group of macroblocks to reconstruct. */
	return 1;
}

/*
 * Tells whether the next row is due for its deblocking (the mutex held).
 *
 * It is when no row is being deblocked, it is not the last row (which
 * waits for the end of the picture), and it and the row below it have all
 * their macroblocks in place.
 */
static int
recon_deblock_due(
	const struct h264sw_recon_threads *threads)
{
	const struct h264sw_picture_ctx *picture;
	unsigned row;

	/* No row is due without a picture, before its work is handed over, or while a row is being deblocked. */
	picture = threads->picture;
	if (picture == NULL)
		return 0;
	if (threads->published == 0U)
		return 0;
	if (threads->deblocking != 0)
		return 0;

	/* The last row waits for the end of the picture. */
	row = picture->deblock_row;
	if (row + 1U >= picture->height_mbs)
		return 0;

	/* The row and the row below it must have all their macroblocks in place. */
	if (picture->rows_done[row] < picture->width_mbs)
		return 0;
	if (picture->rows_done[row + 1U] < picture->width_mbs)
		return 0;

	/* Succeeded: the row is due. */
	return 1;
}

/*
 * Tells whether an entry's samples can be reconstructed now (the mutex held).
 *
 * Each neighbour its intra prediction reads (the H264SW_JOB_* bits)
 * must have its samples in place, or be one of the count entries from
 * first, which the same thread reconstructs before it.  An inter or
 * I_PCM macroblock reads no neighbour.
 */
static int
recon_job_ready(
	const struct h264sw_recon_threads *threads,
	const struct h264sw_mb_job *job,
	unsigned first,
	unsigned count)
{
	const struct h264sw_picture_ctx *picture;
	unsigned addr[RECON_NEIGHBOURS];
	unsigned bit[RECON_NEIGHBOURS];
	unsigned width;
	unsigned index;
	unsigned entry;
	int found;

	/* A macroblock that reads no neighbour is ready. */
	if (job->neighbours == 0U)
		return 1;

	/* The neighbours' addresses: A left, B above, C above right, D above left (only those available are marked). */
	picture = threads->picture;
	width = picture->width_mbs;
	bit[0] = H264SW_JOB_A;
	addr[0] = job->addr - 1U;
	bit[1] = H264SW_JOB_B;
	addr[1] = job->addr - width;
	bit[2] = H264SW_JOB_C;
	addr[2] = job->addr - width + 1U;
	bit[3] = H264SW_JOB_D;
	addr[3] = job->addr - width - 1U;

	/* Looks at each neighbour marked. */
	for (index = 0U;
	     index < RECON_NEIGHBOURS;
	     index++) {
		/* Skips a neighbour the prediction does not read, one outside the picture, and one in place. */
		if ((job->neighbours & bit[index]) == 0U)
			continue;
		if (addr[index] >= threads->mb_done_capacity)
			continue;
		if (threads->mb_done[addr[index]] != 0U)
			continue;

		/* Looks for the neighbour in the group. */
		found = 0;
		for (entry = first;
		     entry < first + count;
		     entry++) {
			/* Stops at the neighbour's entry. */
			if (picture->jobs[entry % picture->job_capacity].addr == addr[index]) {
				found = 1;
				break;
			}
		}

		/* A neighbour neither in place nor in the group keeps the entry waiting. */
		if (found == 0)
			return 0;
	}

	/* Succeeded: every neighbour read is in place or comes first. */
	return 1;
}

/*
 * Does a piece of work outside the mutex.
 *
 * The samples of each macroblock of a group in order, or the
 * deblocking of a row with the copy of the picture.
 */
static void
recon_run(
	struct h264sw_recon_threads *threads,
	const struct recon_task *task)
{
	const struct h264sw_picture_ctx *picture;
	unsigned entry;

	/* Deblocks the row with the copy of the picture. */
	if (task->kind == RECON_TASK_DEBLOCK) {
		recon_deblock_rows(&threads->deblock_view, task->row, task->row + 1U);
		return;
	}

	/* Reconstructs the samples of each macroblock of the group, in decoding order. */
	picture = task->picture;
	for (entry = task->first;
	     entry < task->first + task->count;
	     entry++)
		h264sw_recon_samples(picture, &picture->jobs[entry % picture->job_capacity]);
}

/*
 * Records a piece of work done (the mutex held) and wakes who waits for it.
 *
 * A row deblocked lets the next one be due.  Each macroblock of a group
 * is marked in place and counted in its row; the oldest entries with
 * their samples in place free their places of the ring.
 */
static void
recon_finish(
	struct h264sw_recon_threads *threads,
	const struct recon_task *task)
{
	struct h264sw_picture_ctx *picture;
	const struct h264sw_mb_job *job;
	unsigned capacity;
	unsigned entry;

	/* Records the work done by its kind. */
	picture = task->picture;
	capacity = picture->job_capacity;
	if (task->kind == RECON_TASK_DEBLOCK) {
		/* The row is deblocked, and another thread may deblock the next one. */
		picture->deblock_row = task->row + 1U;
		threads->deblocking = 0;
	} else {
		/* Marks each macroblock of the group in place, in its row too. */
		for (entry = task->first;
		     entry < task->first + task->count;
		     entry++) {
			/* The entry, its macroblock and its row. */
			job = &picture->jobs[entry % capacity];
			threads->state[entry % capacity] = RECON_JOB_DONE;
			threads->mb_done[job->addr] = 1U;
			picture->rows_done[job->y]++;
		}

		/* Frees the places of the oldest entries that have their samples in place. */
		while (threads->retired < threads->published &&
		       threads->state[threads->retired % capacity] == RECON_JOB_DONE) {
			threads->state[threads->retired % capacity] = RECON_JOB_WAITING;
			threads->retired++;
		}
	}

	/* The thread holds no work of the picture any more. */
	threads->running--;

	/* Tells the parsing thread something moved, when it waits for that. */
	if (threads->waiting != 0)
		media_os_cond_signal(&threads->progress);
}

/*
 * Chooses the first waiting worker when least entries are not taken, else NULL (the mutex held).
 *
 * The parsing thread, the only one that wakes workers, signals the
 * worker's work once it let the mutex go.  A worker that finishes work
 * looks for more itself.  The parsing thread does not once the ring has
 * room: what its last piece allowed may then wait, if no worker is awake,
 * until it hands over the next row or works beside the threads again.
 */
static struct recon_worker *
recon_wake_choose(
	struct h264sw_recon_threads *threads,
	unsigned least)
{
	unsigned index;

	/* Too little work waits. */
	if (threads->published - threads->next_take < least)
		return NULL;

	/* Finds the first worker that waits, which is woken once. */
	for (index = 0U;
	     index + 1U < threads->count;
	     index++) {
		if (threads->workers[index].idle != 0) {
			threads->workers[index].idle = 0;
			return &threads->workers[index];
		}
	}

	/* Every worker is awake. */
	return NULL;
}

/*
 * Runs one worker: takes work while there is any, waits for work otherwise, until it is told to end.
 */
static void
recon_worker_main(
	void *argument)
{
	struct recon_worker *worker;
	struct h264sw_recon_threads *threads;
	struct recon_task task;
	int took;

	/* The threads the worker serves. */
	worker = argument;
	threads = worker->owner;

	/* Takes and does work until told to end. */
	media_os_mutex_lock(&threads->lock);

	while (threads->quit == 0) {
		/* Does a piece of work outside the mutex. */
		took = recon_take(threads, &task);
		if (took != 0) {
			media_os_mutex_unlock(&threads->lock);
			recon_run(threads, &task);
			media_os_mutex_lock(&threads->lock);
			recon_finish(threads, &task);
			continue;
		}

		/* Waits for work, marked idle so that it is woken for it. */
		worker->idle = 1;
		media_os_cond_wait(&worker->work, &threads->lock);
		worker->idle = 0;
	}

	media_os_mutex_unlock(&threads->lock);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Scripts prepared on a parse thread (js/prepare.h).
 *
 * The job owns all it touches: a copy of the bytes, the text decoded from
 * them, and the program with its arena.  The page's thread reads the result
 * only after it waited for the job.
 */

#include "js/prepare.h"
#include "js/internal.h"
#include "base/base.h"
#include "base/encoding.h"
#include "base/job.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of source the scripts prepared and not let go hold together, for a parsed script holds about 25 bytes for each of them; less where the address space is small. */
#define PREPARE_BYTES_MAX_64	((size_t)16U * 1024U * 1024U)
#define PREPARE_BYTES_MAX_32	((size_t)6U * 1024U * 1024U)

/* A parse thread's stack holds the most a parse or a scope pass may use of it, and as much again for what is not measured. */
_Static_assert(JS_STACK_MOST_64 <= WB_JOB_STACK_64 / 2U, "a parse thread's stack holds the deepest script");
_Static_assert(JS_STACK_MOST_32 <= WB_JOB_STACK_32 / 2U, "a parse thread's stack holds the deepest script where the address space is 32-bit");

/* What the environment variable BROWSER_JS_PREPARE asks for: 0 (no script is prepared), log (each one is told on standard error), or neither. */
enum prepare_mode {
	PREPARE_OFF,
	PREPARE_ON,
	PREPARE_LOG
};

/*
 * One script prepared, from its bytes to its program.
 *
 * The job comes first, for the job's functions are given a pointer to it.
 * encoding and marked are written before the job is queued and never after;
 * the thread that runs the job writes the rest until the job is done, and the
 * holder after it waited.
 */
struct js_prepared {
	struct wb_job job;
	/* The job's copy of the script, freed once it is decoded, and its length, which the total counts until the script is compiled or let go (0 from then on). */
	unsigned char *bytes;
	size_t length;
	/* What the text is decoded as, and whether a byte order mark chose it over what was asked for. */
	int encoding;
	int marked;
	/* The text, which the program borrows, and whether it is all there. */
	struct wb_units units;
	int decoded;
	struct js_program program;
	/* How it ended: 0, EINVAL with the error, or ENOMEM. */
	struct js_syntax_error syntax;
	int status;
	/* Whether it was compiled (or its error reported), which a script let go unused was not. */
	int used;
	/* What the holder is told when the memory ran out for it (NULL for nothing). */
	void (*reclaim)(void *context);
	void *reclaim_context;
	/* When it was queued, begun and ended, for the log. */
	int64_t queued_us;
	int64_t began_us;
	int64_t ended_us;
};

/* What BROWSER_JS_PREPARE asked for (an enum prepare_mode), -1 until it is first read; any thread may read it first, to the same value. */
static int prepare_mode_read = -1;

/* The bytes of source the scripts prepared now hold together: added by the thread that starts one, taken off by the thread that frees it. */
static size_t prepare_bytes;

static int prepare_mode(void);
static void prepare_work(struct wb_job *job);
static void prepare_free(struct wb_job *job);
static int prepare_stop(void *context);
static int prepare_run(struct js_prepared *prepared);
static void prepare_log(const struct js_prepared *prepared, int64_t asked, int64_t given);

/*
 * Begins to prepare a classic script from a copy of its bytes, decoded in
 * encoding unless a byte order mark says another.  calls (NULL for none) is
 * what the caller is told of it; it is copied.
 *
 * Returns 0 with *prepared, which the caller lets go, or an errno value when
 * nothing began: the script is then parsed where it is used.
 */
int
js_prepare_start(
	const unsigned char *bytes,
	size_t length,
	int encoding,
	const struct js_prepare_calls *calls,
	struct js_prepared **prepared)
{
	struct js_prepared *made;
	size_t most;
	size_t skip;
	size_t held;
	int marked;
	int mode;
	int error;

	/* No script is prepared when the environment says so. */
	*prepared = NULL;
	mode = prepare_mode();
	if (mode == PREPARE_OFF)
		return ENOTSUP;

	/* The scripts prepared at once hold only so much. */
	most = PREPARE_BYTES_MAX_64;
	if (sizeof(void *) < 8U)
		most = PREPARE_BYTES_MAX_32;
	if (length > most)
		return EFBIG;
	held = portable_atomic_add_fetch(&prepare_bytes, length, PORTABLE_RELAXED);
	if (held > most) {
		(void)portable_atomic_fetch_sub(&prepare_bytes, length, PORTABLE_RELAXED);
		return EFBIG;
	}

	/* The record, whose release takes the length off the total from here on. */
	made = calloc(1, sizeof(*made));
	if (made == NULL) {
		(void)portable_atomic_fetch_sub(&prepare_bytes, length, PORTABLE_RELAXED);
		return ENOMEM;
	}
	made->length = length;
	made->job.work = prepare_work;
	made->job.free = prepare_free;
	wb_units_init(&made->units);

	/* What the holder is told, by the job when it ends and by the compile when the memory ran out. */
	if (calls != NULL) {
		made->job.ended = calls->ended;
		made->job.ended_context = calls->context;
		made->reclaim = calls->reclaim;
		made->reclaim_context = calls->context;
	}

	/* The job's own copy of the bytes. */
	made->bytes = malloc(length + 1U);
	if (made->bytes == NULL) {
		prepare_free(&made->job);
		return ENOMEM;
	}
	memcpy(made->bytes, bytes, length);

	/* The encoding, which a byte order mark decides over any other. */
	made->encoding = encoding;
	marked = wb_encoding_bom(bytes, length, &skip);
	if (marked != WB_ENCODING_NONE) {
		made->encoding = marked;
		made->marked = 1;
	}

	/* Queued, unless there is no thread for it. */
	made->queued_us = wb_stats_now_us();
	error = wb_job_queue(&made->job);
	if (error != 0) {
		prepare_free(&made->job);
		return error;
	}
	wb_stats_add(WB_STAT_JS_PREPARE_COUNT, 1);

	/* Succeeded: the caller holds the script being prepared. */
	*prepared = made;
	return 0;
}

/*
 * Tells whether a script's text is the one its bytes give in an encoding
 * found later, without waiting for it.
 */
int
js_prepare_matches(
	const struct js_prepared *prepared,
	int encoding)
{
	/* A byte order mark chose the encoding whatever is asked for. */
	if (prepared->marked)
		return 1;

	/* One decoded as something else is not this script. */
	if (prepared->encoding != encoding)
		return 0;

	/* It was decoded as asked. */
	return 1;
}

/*
 * Tells whether a thread would take a script begun now, for none is free when
 * they all prepare long ones.
 */
int
js_prepare_thread_free(void)
{
	int is_free;

	/* The threads of the jobs. */
	is_free = wb_job_thread_free();
	return is_free;
}

/*
 * Has a script prepared before those that are only prepared ahead, for one
 * that runs as soon as it is prepared.
 */
void
js_prepare_hurry(
	struct js_prepared *prepared)
{
	/* The job's own place. */
	wb_job_hurry(&prepared->job);
}

/*
 * Tells whether no thread took a script yet, so that its compile would
 * prepare it itself.
 */
int
js_prepare_queued(
	struct js_prepared *prepared)
{
	int queued;

	/* The job's own state. */
	queued = wb_job_queued(&prepared->job);
	return queued;
}

/*
 * Tells whether a script is prepared, so that its compile would not wait.
 */
int
js_prepare_done(
	struct js_prepared *prepared)
{
	int done;

	/* The job's own state. */
	done = wb_job_done(&prepared->job);
	return done;
}

/*
 * Makes the function of a prepared script in a realm, as js_parse and
 * js_compile do; its tree goes.  The script is waited for, or prepared here
 * when no thread took it yet.
 *
 * A script whose preparation ran out of memory is prepared once more here,
 * after its holder let go what it can do without; the memory another thread's
 * work held then may be free now too.
 * Returns 0, EINVAL with *error describing the syntax error, or ENOMEM.
 */
int
js_prepare_compile(
	struct vm_realm *realm,
	struct js_prepared *prepared,
	struct vm_function **function,
	struct js_syntax_error *error)
{
	int64_t asked;
	int64_t given;
	int status;

	/* The end of the job. */
	*function = NULL;
	asked = wb_stats_now_us();
	wb_job_wait(&prepared->job);
	prepared->used = 1;

	/* Once more, when memory ran out: what the first try holds goes before. */
	if (prepared->status == ENOMEM) {
		js_program_release(&prepared->program);
		if (prepared->reclaim != NULL)
			prepared->reclaim(prepared->reclaim_context);
		prepared->status = prepare_run(prepared);
	}

	/* How long this thread waited, or did the work itself. */
	given = wb_stats_now_us();
	wb_stats_add(WB_STAT_JS_PREPARE_WAIT_US, given - asked);
	prepare_log(prepared, asked, given);

	/* A source that is not a script, or no memory for its tree. */
	*error = prepared->syntax;
	if (prepared->status != 0)
		return prepared->status;

	/* The code, after which the tree is no longer needed. */
	status = js_compile(realm, &prepared->program, function, error);
	js_program_release(&prepared->program);

	/* Without its tree it holds little, so its length no longer counts against others while it runs. */
	(void)portable_atomic_fetch_sub(&prepare_bytes, prepared->length, PORTABLE_RELAXED);
	prepared->length = 0;
	if (status != 0)
		return status;

	/* Succeeded: the script's function. */
	return 0;
}

/*
 * Lets a prepared script go, whether it was compiled or not (NULL is none).
 * One being prepared now is freed by its thread when that ends.
 */
void
js_prepare_drop(
	struct js_prepared *prepared)
{
	/* None was prepared. */
	if (prepared == NULL)
		return;

	/* One nothing used is counted. */
	if (!prepared->used) {
		wb_stats_add(WB_STAT_JS_PREPARE_DROP_COUNT, 1);
		prepare_log(prepared, 0, 0);
	}

	/* The job, with all it owns. */
	wb_job_drop(&prepared->job);
}

/* Reads what BROWSER_JS_PREPARE asks for, once. */
static int
prepare_mode(void)
{
	const char *value;
	int differs;
	int mode;

	/* It was read before. */
	mode = portable_atomic_load(&prepare_mode_read, PORTABLE_RELAXED);
	if (mode >= 0)
		return mode;

	/* 0 is off and log tells of each script; anything else, or nothing, is on. */
	mode = PREPARE_ON;
	value = getenv("BROWSER_JS_PREPARE");
	if (value != NULL) {
		differs = strcmp(value, "0");
		if (differs == 0)
			mode = PREPARE_OFF;
		differs = strcmp(value, "log");
		if (differs == 0)
			mode = PREPARE_LOG;
	}
	portable_atomic_store(&prepare_mode_read, mode, PORTABLE_RELAXED);

	/* Reports the mode. */
	return mode;
}

/* The work of a script's job, on a parse thread or on the thread that waits for it. */
static void
prepare_work(
	struct wb_job *job)
{
	struct js_prepared *prepared;

	/* The script's tree, and when it was made. */
	prepared = (struct js_prepared *)job;
	prepared->began_us = wb_stats_now_us();
	prepared->status = prepare_run(prepared);
	prepared->ended_us = wb_stats_now_us();
}

/* Frees a script's job with its bytes, text and tree. */
static void
prepare_free(
	struct wb_job *job)
{
	struct js_prepared *prepared;

	/* All it owns (a tree whose parse failed holds nothing). */
	prepared = (struct js_prepared *)job;
	js_program_release(&prepared->program);
	wb_units_release(&prepared->units);
	free(prepared->bytes);

	/* Its length no longer counts against the scripts prepared later. */
	(void)portable_atomic_fetch_sub(&prepare_bytes, prepared->length, PORTABLE_RELAXED);
	free(prepared);
}

/* Tells whether the script being parsed was let go meanwhile, so that the parse may stop. */
static int
prepare_stop(
	void *context)
{
	struct js_prepared *prepared;
	int dropped;

	/* The job's own mark. */
	prepared = context;
	dropped = wb_job_dropped(&prepared->job);
	return dropped;
}

/*
 * Decodes a script unless it was before, parses it and finds its scopes;
 * returns 0, EINVAL with the script's syntax error, or ENOMEM.  Between the
 * steps, and now and then in the parse, it gives up a script let go meanwhile
 * (ECANCELED, which nothing reads), so that its thread and its share of the
 * total are soon free for the scripts of the next page.
 */
static int
prepare_run(
	struct js_prepared *prepared)
{
	int64_t began;
	int dropped;
	int used;
	int status;

	/* The text; the bytes go once it is made, and stay for another try when it is not. */
	if (!prepared->decoded) {
		began = wb_stats_now_us();
		status = wb_encoding_decode(prepared->encoding, prepared->bytes, prepared->length, &prepared->units, &used);
		wb_stats_add(WB_STAT_JS_PREPARE_DECODE_US, wb_stats_now_us() - began);
		if (status != 0) {
			wb_units_release(&prepared->units);
			return status;
		}
		prepared->decoded = 1;
		free(prepared->bytes);
		prepared->bytes = NULL;
	}

	/* A script nothing wants any more is not parsed. */
	dropped = wb_job_dropped(&prepared->job);
	if (dropped)
		return ECANCELED;

	/* The tree. */
	began = wb_stats_now_us();
	status = js_parse_until(prepared->units.data, prepared->units.length, JS_PARSE_OUTLINE, prepare_stop, prepared, &prepared->program, &prepared->syntax);

	/* The scopes, unless the script went meanwhile. */
	dropped = wb_job_dropped(&prepared->job);
	if (status == 0 && !dropped)
		status = js_program_prepare(&prepared->program, &prepared->syntax);
	wb_stats_add(WB_STAT_JS_PREPARE_US, wb_stats_now_us() - began);
	if (status != 0)
		return status;

	/* Succeeded: the program waits for its realm. */
	return 0;
}

/*
 * Tells of a script on standard error, when the environment asks for it:
 * its size, when it was queued, and the times from there to its begin, its
 * end, when it was asked for and when it was given (0 for both: it was let
 * go unused, and when it began and ended is not read).
 */
static void
prepare_log(
	const struct js_prepared *prepared,
	int64_t asked,
	int64_t given)
{
	int64_t queued;
	int mode;

	/* The log is not asked for. */
	mode = prepare_mode();
	if (mode != PREPARE_LOG)
		return;

	/* One let go unused. */
	queued = prepared->queued_us;
	if (asked == 0) {
		fprintf(stderr, "js-prepare: bytes=%zu queued=%lld dropped=%lld\n", prepared->length, (long long)queued, (long long)(wb_stats_now_us() - queued));
		return;
	}

	/* One that was used. */
	fprintf(stderr, "js-prepare: bytes=%zu queued=%lld began=%lld ended=%lld asked=%lld given=%lld status=%d\n", prepared->length, (long long)queued, (long long)(prepared->began_us - queued), (long long)(prepared->ended_us - queued), (long long)(asked - queued), (long long)(given - queued), prepared->status);
}

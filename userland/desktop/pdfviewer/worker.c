/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread of one document (worker.h).  The thread opens the file with a
 * reader, answers one question at a time and, once the window has closed the
 * worker, lets go of everything itself; the reader's helper is so started and
 * ended by one thread.
 *
 * Each worker has one lock.  It is never held while the reader is called:
 * under it the state changes, a question or an answer is copied and wake is
 * called.  A second lock counts the workers whose threads are left.
 */

#include "worker.h"

#include "reader.h"

#include "userland/desktop/pdfhelper/protocol.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The stack of a worker's thread, in bytes. */
#define WORKER_STACK_BYTES		((size_t)512 * 1024)

/* The nanoseconds in a second and in a millisecond. */
#define WORKER_SECOND_NS		1000000000L
#define WORKER_MILLISECOND_NS		1000000L

/* The longest side of a drawing that may be asked for, in pixels. */
#define WORKER_SIDE_MAX			8192

/* A dragged image is drawn at twice its size in points, its longer side at most this many pixels. */
#define WORKER_IMAGE_SCALE		2.0
#define WORKER_IMAGE_SIDE		2048.0

/* Where the one question of a worker is. */
enum worker_state {
	WORKER_OPENING,		/* the document is being opened */
	WORKER_IDLE,		/* a question may be put */
	WORKER_ASKED,		/* a question waits for the thread */
	WORKER_WORKING,		/* the thread is answering it */
	WORKER_ANSWERED		/* the answer waits for the window */
};

/*
 * One document's thread (worker.h).  The window holds it until
 * pv_worker_close and the thread frees it after that.  lock protects state,
 * closed, failed, wake, context, ask and answer; path, password and reader
 * are the thread's alone once it runs.
 */
struct pv_worker {
	pthread_mutex_t lock;
	pthread_cond_t asked;		/* signalled when a question is put or the worker is closed */
	enum worker_state state;
	int closed;			/* 1: the window has let go of the worker */
	int failed;			/* 1: the document did not open */
	int cancel;			/* set to 1 with closed, and read by the reader without the lock */
	void (*wake)(void *context);
	void *context;
	struct pv_ask ask;		/* the question, in WORKER_ASKED */
	struct pv_answer answer;	/* the answer, in WORKER_ANSWERED */
	char *path;			/* the file; NULL once it was opened or refused */
	char password[PDFP_PASSWORD_MAX + 2U];	/* one byte past the longest, so that a longer one stays too long */
	struct pv_reader *reader;	/* the open document; NULL: none */
};

/*
 * Makes the condition of the count below once, on the monotonic clock.  It
 * lives as long as the program.
 */
static pthread_once_t worker_live_once = PTHREAD_ONCE_INIT;

/* Why the condition could not be made; 0 when it was.  Written only under worker_live_once. */
static int worker_live_error;

/* Protects worker_live; lives as long as the program. */
static pthread_mutex_t worker_live_lock = PTHREAD_MUTEX_INITIALIZER;

/* Signalled when worker_live falls to 0. */
static pthread_cond_t worker_live_ended;

/*
 * The workers whose memory has not been given back: counted before a thread
 * starts, and taken off as the last thing it does.  0: none is left.
 */
static unsigned worker_live;

static int worker_make(const char *path, const char *password, struct pv_worker **worker);
static int worker_launch(struct pv_worker *worker);
static void worker_free(struct pv_worker *worker);
static void *worker_thread(void *argument);
static void worker_open(struct pv_worker *worker, struct pv_answer *answer);
static int worker_describe(struct pv_reader *reader, struct pv_answer *answer);
static void worker_answer(struct pv_reader *reader, const struct pv_ask *ask, struct pv_answer *answer);
static int worker_draw(struct pv_reader *reader, const struct pv_ask *ask, struct pv_answer *answer);
static int worker_image(struct pv_reader *reader, const struct pv_ask *ask, struct pv_answer *answer);
static void worker_image_box(const double quad[8], double *left, double *top, double *right, double *bottom);
static int worker_pixels(struct pv_reader *reader, size_t page, double scale, int left, int top, int width, int height, struct pv_answer *answer);
static void worker_post(struct pv_worker *worker, struct pv_answer *answer);
static int worker_wait(struct pv_worker *worker, struct pv_ask *ask);
static void worker_end(struct pv_worker *worker);
static int worker_live_ready(void);
static void worker_live_prepare(void);
static void worker_live_add(void);
static void worker_live_remove(void);

/*
 * Starts a worker that opens a PDF file.
 */
int
pv_worker_start(
	const char *path,
	const char *password,
	void (*wake)(void *context),
	void *context,
	struct pv_worker **worker)
{
	struct pv_worker *made;
	int error;

	/* No worker until its thread runs. */
	*worker = NULL;

	/* The count of the workers has to be ready before one is counted. */
	error = worker_live_ready();
	if (error != 0)
		return error;

	/* Makes the worker, with its copies of the path and the password. */
	made = NULL;
	error = worker_make(path, password, &made);
	if (error != 0)
		return error;
	made->wake = wake;
	made->context = context;

	/* Counts it before its thread can end, and starts the thread. */
	worker_live_add();
	error = worker_launch(made);
	if (error != 0) {
		worker_free(made);
		worker_live_remove();
		return error;
	}

	/* Succeeded: the thread opens the document. */
	*worker = made;
	return 0;
}

/*
 * Puts one question to a worker that has none.
 */
int
pv_worker_ask(
	struct pv_worker *worker,
	const struct pv_ask *ask)
{
	int error;

	/* Only the questions about an open document are put by the window. */
	if (ask->kind != PV_ASK_DRAW &&
	    ask->kind != PV_ASK_TEXT &&
	    ask->kind != PV_ASK_IMAGE)
		return EINVAL;

	/* Hands the question to the thread, when there is a document and no other question. */
	pthread_mutex_lock(&worker->lock);

	error = 0;
	if (worker->failed != 0) {
		error = EIO;
	} else if (worker->state != WORKER_IDLE) {
		error = EBUSY;
	} else {
		worker->ask = *ask;
		worker->state = WORKER_ASKED;
		pthread_cond_signal(&worker->asked);
	}

	pthread_mutex_unlock(&worker->lock);

	/* Reports why the question was not taken. */
	if (error != 0)
		return error;

	/* Succeeded: the answer will wake the window. */
	return 0;
}

/*
 * Reports whether a worker has a question on the way.
 */
int
pv_worker_busy(
	struct pv_worker *worker)
{
	int busy;

	/* Looks at where the question is. */
	pthread_mutex_lock(&worker->lock);

	busy = 0;
	if (worker->state != WORKER_IDLE)
		busy = 1;

	pthread_mutex_unlock(&worker->lock);

	/* Reports whether another question would be refused for it. */
	return busy;
}

/*
 * Takes the answer of a worker, when there is one.
 */
int
pv_worker_take(
	struct pv_worker *worker,
	struct pv_answer *answer)
{
	int taken;

	/* Moves the answer to the caller, who then holds what it holds. */
	pthread_mutex_lock(&worker->lock);

	taken = 0;
	if (worker->state == WORKER_ANSWERED) {
		*answer = worker->answer;
		memset(&worker->answer, 0, sizeof(worker->answer));
		worker->state = WORKER_IDLE;
		taken = 1;
	}

	pthread_mutex_unlock(&worker->lock);

	/* Reports whether there was one. */
	return taken;
}

/*
 * Gives a worker up without waiting for its thread.
 */
void
pv_worker_close(
	struct pv_worker *worker)
{
	/* No worker holds nothing. */
	if (worker == NULL)
		return;

	/* Tells the thread, and the reader inside it; nobody is woken from here on. */
	pthread_mutex_lock(&worker->lock);

	worker->wake = NULL;
	worker->context = NULL;
	worker->closed = 1;
	portable_atomic_store(&worker->cancel, 1, PORTABLE_RELEASE);
	pthread_cond_signal(&worker->asked);

	/* The thread may free the worker as soon as the lock is free. */
	pthread_mutex_unlock(&worker->lock);
}

/*
 * Waits a bounded time for the threads of every closed worker.
 */
void
pv_workers_wait(
	unsigned milliseconds)
{
	struct timespec until;
	int error;

	/* Without the condition no worker was ever started. */
	error = worker_live_ready();
	if (error != 0)
		return;

	/* The time to give up, on the clock the condition waits by. */
	(void)clock_gettime(CLOCK_MONOTONIC, &until);
	until.tv_sec += (time_t)(milliseconds / 1000U);
	until.tv_nsec += (long)(milliseconds % 1000U) * WORKER_MILLISECOND_NS;
	if (until.tv_nsec >= WORKER_SECOND_NS) {
		until.tv_sec++;
		until.tv_nsec -= WORKER_SECOND_NS;
	}

	/* Waits for the last thread, or for the time: the program's end closes what is left. */
	pthread_mutex_lock(&worker_live_lock);

	while (worker_live != 0U) {
		error = pthread_cond_timedwait(&worker_live_ended, &worker_live_lock, &until);
		if (error != 0)
			break;
	}

	pthread_mutex_unlock(&worker_live_lock);
}

/*
 * Frees what an answer holds.
 */
void
pv_answer_release(
	struct pv_answer *answer)
{
	/* The sizes, the table of contents, the pixels and the text, each NULL when there is none. */
	free(answer->sides);
	pv_outline_free(answer->outline);
	free(answer->pixels);
	pv_text_free(answer->text);

	/* Nothing is held any more. */
	memset(answer, 0, sizeof(*answer));
}

/*
 * Makes a worker that has no thread yet; returns 0, ENOMEM or EAGAIN, with
 * *worker untouched on a failure.
 */
static int
worker_make(
	const char *path,
	const char *password,
	struct pv_worker **worker)
{
	struct pv_worker *made;
	size_t length;
	int error;

	/* The worker, empty. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->state = WORKER_OPENING;

	/* Its own copy of the path, which the caller may change. */
	made->path = strdup(path);
	if (made->path == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Its lock. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made->path);
		free(made);
		return error;
	}

	/* The condition of a question. */
	error = pthread_cond_init(&made->asked, NULL);
	if (error != 0) {
		pthread_mutex_destroy(&made->lock);
		free(made->path);
		free(made);
		return error;
	}

	/* The password, cut one byte past the longest: the reader still refuses it. */
	if (password != NULL) {
		length = strlen(password);
		if (length > PDFP_PASSWORD_MAX + 1U)
			length = PDFP_PASSWORD_MAX + 1U;
		memcpy(made->password, password, length);
	}

	/* Succeeded: the worker can be given a thread. */
	*worker = made;
	return 0;
}

/* Starts a worker's detached thread; returns 0 or an errno value. */
static int
worker_launch(
	struct pv_worker *worker)
{
	pthread_attr_t attributes;
	pthread_t thread;
	int error;

	/* The attributes of the thread. */
	error = pthread_attr_init(&attributes);
	if (error != 0)
		return error;

	/* Nobody joins it, and it needs little stack. */
	error = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	if (error == 0)
		error = pthread_attr_setstacksize(&attributes, WORKER_STACK_BYTES);

	/* Starts it. */
	if (error == 0)
		error = pthread_create(&thread, &attributes, worker_thread, worker);
	(void)pthread_attr_destroy(&attributes);
	if (error != 0)
		return error;

	/* Succeeded: the thread runs. */
	return 0;
}

/* Gives back a worker that no thread and no window holds, its reader already closed. */
static void
worker_free(
	struct pv_worker *worker)
{
	/* Leaves no password in the memory given back. */
	explicit_bzero(worker->password, sizeof(worker->password));

	/* The path, if it was never opened, the lock and the worker. */
	free(worker->path);
	pthread_cond_destroy(&worker->asked);
	pthread_mutex_destroy(&worker->lock);
	free(worker);
}

/* Opens the document, answers the questions and, once closed, ends the worker. */
static void *
worker_thread(
	void *argument)
{
	struct pv_worker *worker;
	struct pv_answer answer;
	struct pv_ask ask;
	int asked;

	worker = argument;

	/* Opens the document and hands over what it is, or why it did not open. */
	worker_open(worker, &answer);
	worker_post(worker, &answer);

	/* One question after another, until the window closes the worker. */
	for (;;) {
		asked = worker_wait(worker, &ask);
		if (asked == 0)
			break;
		worker_answer(worker->reader, &ask, &answer);
		worker_post(worker, &answer);
	}

	/* Lets go of the document and of the worker. */
	worker_end(worker);

	/* Nothing is given to anyone who would join. */
	return NULL;
}

/* Opens the worker's file and makes the answer of PV_ASK_OPEN. */
static void
worker_open(
	struct pv_worker *worker,
	struct pv_answer *answer)
{
	int locked;
	int error;

	/* The answer is to the opening, and holds nothing yet. */
	memset(answer, 0, sizeof(*answer));
	answer->ask.kind = PV_ASK_OPEN;

	/* Opens the file in a helper, which the cancel word can stop. */
	locked = 0;
	error = pv_reader_open(worker->path, worker->password, &worker->cancel, &worker->reader, &locked);

	/* The reader has its own copy of the password, and the path is not needed again. */
	explicit_bzero(worker->password, sizeof(worker->password));
	free(worker->path);
	worker->path = NULL;

	/* A document that did not open says why. */
	if (error != 0) {
		answer->error = error;
		answer->locked = locked;
		return;
	}

	/* Reads what the window shows first. */
	error = worker_describe(worker->reader, answer);
	if (error == 0)
		return;

	/* A document that cannot be described is not open: nothing of it is handed over. */
	pv_answer_release(answer);
	answer->ask.kind = PV_ASK_OPEN;
	answer->error = error;
	pv_reader_close(worker->reader);
	worker->reader = NULL;
}

/*
 * Reads the pages' sizes and the table of contents into an answer; returns 0,
 * ENOMEM or ECANCELED.  What else cannot be read is left empty.
 */
static int
worker_describe(
	struct pv_reader *reader,
	struct pv_answer *answer)
{
	size_t count;
	int error;

	/* Room for the sizes, a width and a height a page. */
	count = pv_reader_page_count(reader);
	answer->sides = calloc(count, 2U * sizeof(answer->sides[0]));
	if (answer->sides == NULL)
		return ENOMEM;
	answer->count = count;

	/* The sizes of all pages; when they cannot be read, every one is 0 by 0. */
	error = pv_reader_sizes(reader, 0U, count, answer->sides);
	if (error == ECANCELED)
		return ECANCELED;
	if (error != 0)
		memset(answer->sides, 0, count * 2U * sizeof(answer->sides[0]));

	/* The table of contents; when it cannot be read the reader leaves none. */
	error = pv_reader_outline(reader, &answer->outline, &answer->mode);
	if (error == ECANCELED)
		return ECANCELED;

	/* Succeeded: the answer describes the document. */
	return 0;
}

/* Makes the answer to a question about the open document. */
static void
worker_answer(
	struct pv_reader *reader,
	const struct pv_ask *ask,
	struct pv_answer *answer)
{
	/* The question goes back with its answer. */
	memset(answer, 0, sizeof(*answer));
	answer->ask = *ask;

	/* Answers it by its kind; pv_worker_ask lets no other kind through. */
	switch (ask->kind) {
	case PV_ASK_DRAW:
		answer->error = worker_draw(reader, ask, answer);
		break;
	case PV_ASK_TEXT:
		answer->error = pv_reader_text(reader, ask->page, &answer->text);
		break;
	case PV_ASK_IMAGE:
		answer->error = worker_image(reader, ask, answer);
		break;
	default:
		answer->error = EINVAL;
		break;
	}
}

/* Draws a whole page at the size asked for into an answer; returns 0 or why not, with no pixels. */
static int
worker_draw(
	struct pv_reader *reader,
	const struct pv_ask *ask,
	struct pv_answer *answer)
{
	int error;

	/* Refuses a width past what the window shows, before the two sides are multiplied. */
	if (ask->width < 1 || ask->width > WORKER_SIDE_MAX)
		return EINVAL;

	/* Refuses such a height too. */
	if (ask->height < 1 || ask->height > WORKER_SIDE_MAX)
		return EINVAL;

	/* Draws the page from its top left. */
	error = worker_pixels(reader, ask->page, ask->scale, 0, 0, ask->width, ask->height, answer);
	if (error != 0)
		return error;

	/* Succeeded: the answer holds the page's pixels. */
	return 0;
}

/*
 * Finds the image at the asked point and draws the page within its corners'
 * box into an answer, with found 1.  Where no image is, or it is too small to
 * draw, found is 0 and the result 0; where it cannot be drawn, found is 0 and
 * the result says why.
 */
static int
worker_image(
	struct pv_reader *reader,
	const struct pv_ask *ask,
	struct pv_answer *answer)
{
	double left;
	double top;
	double right;
	double bottom;
	double across;
	double down;
	double scale;
	double x;
	double y;
	int width;
	int height;
	int found;
	int error;

	/* Asks what is at the point; nothing there is an answer of its own. */
	found = 0;
	error = pv_reader_image(reader, ask->page, ask->x, ask->y, answer->quad, &found);
	if (error != 0)
		return error;

	/* No image leaves found 0, which is no failure. */
	if (found == 0)
		return 0;

	/* Measures the box of the corners, in points of the page. */
	worker_image_box(answer->quad, &left, &top, &right, &bottom);
	across = right - left;
	down = bottom - top;

	/* An image too small to draw is none. */
	if (across < 1.0 || down < 1.0)
		return 0;

	/* Draws it at twice its points, less when its width would pass the limit. */
	scale = WORKER_IMAGE_SCALE;
	if (across * scale > WORKER_IMAGE_SIDE)
		scale = WORKER_IMAGE_SIDE / across;

	/* Less again when its height would. */
	if (down * scale > WORKER_IMAGE_SIDE)
		scale = WORKER_IMAGE_SIDE / down;

	/* Gives the picture a whole number of pixels across, at least one. */
	width = (int)(across * scale + 0.5);
	if (width < 1)
		width = 1;

	/* And down. */
	height = (int)(down * scale + 0.5);
	if (height < 1)
		height = 1;

	/* The box's top left among the page's pixels, which may be past the page's edges. */
	x = floor(left * scale);
	y = floor(top * scale);

	/* Cuts the box out of the page. */
	error = worker_pixels(reader, ask->page, scale, (int)x, (int)y, width, height, answer);
	if (error != 0)
		return error;

	/* Succeeded: the answer holds the image's corners and pixels. */
	answer->found = 1;
	return 0;
}

/* The box around the four corners of an image, x and y of each in turn. */
static void
worker_image_box(
	const double quad[8],
	double *left,
	double *top,
	double *right,
	double *bottom)
{
	size_t corner;
	double x;
	double y;

	/* Starts with the first corner alone. */
	*left = quad[0];
	*right = quad[0];
	*top = quad[1];
	*bottom = quad[1];

	/* Widens the box to each of the other corners. */
	for (corner = 1U; corner < 4U; corner++) {
		x = quad[corner * 2U];
		y = quad[corner * 2U + 1U];

		/* Further left or further right than the box so far. */
		if (x < *left)
			*left = x;
		else if (x > *right)
			*right = x;

		/* Higher or lower than it. */
		if (y < *top)
			*top = y;
		else if (y > *bottom)
			*bottom = y;
	}
}

/*
 * Draws a part of a page (pv_reader_draw) into new pixels that the answer then
 * holds, with their size and the page's flags; returns 0 or why not, with the
 * answer's pointers left NULL.  The sides are 1 to WORKER_SIDE_MAX.
 */
static int
worker_pixels(
	struct pv_reader *reader,
	size_t page,
	double scale,
	int left,
	int top,
	int width,
	int height,
	struct pv_answer *answer)
{
	uint32_t *pixels;
	unsigned flags;
	int error;

	/* Room for the pixels, whose bytes fit a size for sides this small. */
	pixels = malloc((size_t)width * (size_t)height * sizeof(*pixels));
	if (pixels == NULL)
		return ENOMEM;

	/* Has the helper draw them. */
	flags = 0U;
	error = pv_reader_draw(reader, page, scale, left, top, width, height, pixels, &flags);
	if (error != 0) {
		free(pixels);
		return error;
	}

	/* Succeeded: the answer holds the pixels from here on. */
	answer->pixels = pixels;
	answer->width = width;
	answer->height = height;
	answer->flags = flags;
	return 0;
}

/* Hands an answer to the window and wakes it; a closed worker's answer is freed. */
static void
worker_post(
	struct pv_worker *worker,
	struct pv_answer *answer)
{
	int closed;

	/* Puts the answer where pv_worker_take finds it, unless nobody will. */
	pthread_mutex_lock(&worker->lock);

	closed = worker->closed;
	if (closed == 0) {
		/* A document that did not open takes no question, from this answer on. */
		if (answer->ask.kind == PV_ASK_OPEN && answer->error != 0)
			worker->failed = 1;
		worker->answer = *answer;
		worker->state = WORKER_ANSWERED;

		/* Under the lock, so that no call is left once pv_worker_close has returned. */
		if (worker->wake != NULL)
			worker->wake(worker->context);
	}

	pthread_mutex_unlock(&worker->lock);

	/* What nobody will take is given back here. */
	if (closed != 0)
		pv_answer_release(answer);
}

/* Waits for a question; 1 with it, 0 when the window has closed the worker. */
static int
worker_wait(
	struct pv_worker *worker,
	struct pv_ask *ask)
{
	int asked;

	/* Sleeps until there is something to do, and takes the question. */
	pthread_mutex_lock(&worker->lock);

	while (worker->closed == 0 && worker->state != WORKER_ASKED)
		pthread_cond_wait(&worker->asked, &worker->lock);
	asked = 0;
	if (worker->closed == 0) {
		*ask = worker->ask;
		worker->state = WORKER_WORKING;
		asked = 1;
	}

	pthread_mutex_unlock(&worker->lock);

	/* Reports whether there is a question to answer. */
	return asked;
}

/* Gives back everything of a closed worker; only its thread is left to call this. */
static void
worker_end(
	struct pv_worker *worker)
{
	/* An answer the window did not take. */
	if (worker->state == WORKER_ANSWERED)
		pv_answer_release(&worker->answer);

	/* The helper and the file, then the worker itself. */
	pv_reader_close(worker->reader);
	worker_free(worker);

	/* The last thing: nothing of this worker is left. */
	worker_live_remove();
}

/* Makes the count of the workers usable; returns 0 or why it is not. */
static int
worker_live_ready(void)
{
	int error;

	/* The first caller makes the condition. */
	error = pthread_once(&worker_live_once, worker_live_prepare);
	if (error != 0)
		return error;
	if (worker_live_error != 0)
		return worker_live_error;

	/* Succeeded: workers can be counted and waited for. */
	return 0;
}

/* Makes the condition of the last worker's end, once. */
static void
worker_live_prepare(void)
{
	pthread_condattr_t attributes;
	int error;

	/* A condition waits by the clock of the date unless told otherwise. */
	error = pthread_condattr_init(&attributes);
	if (error != 0) {
		worker_live_error = error;
		return;
	}

	/* The monotonic clock, which the setting of the date does not move. */
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(&worker_live_ended, &attributes);
	(void)pthread_condattr_destroy(&attributes);

	/* Keeps why it failed for every later caller. */
	worker_live_error = error;
}

/* Counts one more worker. */
static void
worker_live_add(void)
{
	/* pv_workers_wait waits for it from here on. */
	pthread_mutex_lock(&worker_live_lock);

	worker_live++;

	pthread_mutex_unlock(&worker_live_lock);
}

/* Takes one worker off the count, and wakes who waits for the last one. */
static void
worker_live_remove(void)
{
	/* 0 means that no worker holds anything. */
	pthread_mutex_lock(&worker_live_lock);

	worker_live--;
	if (worker_live == 0U)
		pthread_cond_broadcast(&worker_live_ended);

	pthread_mutex_unlock(&worker_live_lock);
}

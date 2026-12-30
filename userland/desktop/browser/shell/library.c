/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The browser's history and bookmarks, on a thread of its own (see library.h).  The work
 * waits in a list and the thread does it in order; visits that come while the
 * last waiting work is visits are written with one append.  The thread is
 * started by the first work, so that a browser that visits nothing makes no
 * thread and no folder.  Nothing of the window or of a page is touched from
 * the thread.
 */

#include "shell/library.h"

#include "shell/history-store.h"
#include "shell/library-file.h"

#include <keiland/keiland_thread.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The folder of the library within the browser's data directory. */
#define LIBRARY_FOLDER		"library"

/* The most different errors of writing that are said, each once. */
#define LIBRARY_SAID_MOST	8U

/* The work the thread does. */
enum library_job_kind {
	LIBRARY_LINES,		/* append lines to the history */
	LIBRARY_LOAD,		/* read the history */
	LIBRARY_ERASE,		/* take visits out of it */
	LIBRARY_BOOKMARKS,	/* read the bookmarks */
	LIBRARY_CHANGE		/* change them */
};

/*
 * One piece of work waiting: the lines to append (and how many), what to
 * erase, or a change of the bookmarks, whose strings it holds.  It is in the list until the thread takes it
 * and frees it.
 */
struct library_job {
	struct library_job *next;
	enum library_job_kind kind;
	char *lines;
	size_t length;
	size_t count;
	int64_t from_ms;
	int64_t to_ms;
	char *url;
	char *host;
	struct bookmark_change change;	/* its words point to url and title */
	uint32_t ticket;		/* the asker's number for the change's answer */
	char *title;
};

/* One answer waiting to be taken. */
struct library_answer {
	struct library_answer *next;
	struct shell_library_answer answer;
};

/*
 * The library.  The mutex guards the lists, waiting_lines, the flags and the
 * thread; the rest does not change after shell_library_open, but said and
 * said_count, which only the thread touches, and tickets, which only the
 * window's thread does.
 */
struct shell_library {
	char *folder;
	void (*wake)(void *context);
	void *context;
	struct kl_mutex mutex;
	struct kl_cond cond;
	struct kl_thread *thread;
	struct library_job *first;
	struct library_job *last;
	struct library_answer *answers;
	struct library_answer *answers_last;
	size_t waiting_lines;
	int stopping;
	int queue_said;
	int said[LIBRARY_SAID_MOST];
	size_t said_count;
	uint32_t tickets;
};

static void library_record(struct shell_library *library, char kind, int64_t when_ms, const char *url, const char *title);
static int library_start(struct shell_library *library);
static void library_enqueue(struct shell_library *library, struct library_job *job);
static void library_run(void *argument);
static void library_do(struct shell_library *library, struct library_job *job, int stopping);
static void library_do_bookmarks(struct shell_library *library, struct library_job *job, int stopping);
static int library_ask(struct shell_library *library, struct library_job *job);
static void library_answer_release(struct shell_library_answer *answer);
static void library_write(struct shell_library *library, const struct library_job *job);
static void library_answer(struct shell_library *library, const struct shell_library_answer *answer);
static void library_job_release(struct library_job *job);

/*
 * Opens the library under the browser's data directory.
 */
int
shell_library_open(
	struct shell_library **library,
	const char *directory,
	void (*wake)(void *context),
	void *context)
{
	struct shell_library *opened;
	size_t length;
	int error;

	/* Nothing until it is all made. */
	*library = NULL;
	if (directory == NULL || directory[0] == '\0')
		return EINVAL;

	/* The library and the path of its folder. */
	opened = calloc(1, sizeof(*opened));
	if (opened == NULL)
		return ENOMEM;
	length = strlen(directory) + sizeof("/" LIBRARY_FOLDER);
	opened->folder = malloc(length);
	if (opened->folder == NULL) {
		free(opened);
		return ENOMEM;
	}
	snprintf(opened->folder, length, "%s/%s", directory, LIBRARY_FOLDER);
	opened->wake = wake;
	opened->context = context;

	/* Its lock and condition; the thread waits for the first work. */
	error = kl_mutex_init(&opened->mutex);
	if (error != 0) {
		free(opened->folder);
		free(opened);
		return error;
	}
	error = kl_cond_init(&opened->cond);
	if (error != 0) {
		kl_mutex_destroy(&opened->mutex);
		free(opened->folder);
		free(opened);
		return error;
	}

	/* Succeeded: the library is the caller's. */
	*library = opened;
	return 0;
}

/*
 * Records a visit.
 */
void
shell_library_visit(
	struct shell_library *library,
	int64_t when_ms,
	const char *url,
	const char *title)
{
	library_record(library, 'V', when_ms, url, title);
}

/*
 * Records the later title of a visit.
 */
void
shell_library_title(
	struct shell_library *library,
	int64_t when_ms,
	const char *url,
	const char *title)
{
	library_record(library, 'T', when_ms, url, title);
}

/*
 * Asks for the history.
 */
int
shell_library_load(
	struct shell_library *library)
{
	struct library_job *job;
	int error;

	/* No library answers nothing. */
	if (library == NULL)
		return ENOTSUP;

	/* The work of reading. */
	job = calloc(1, sizeof(*job));
	if (job == NULL)
		return ENOMEM;
	job->kind = LIBRARY_LOAD;

	/* Gives it to the thread. */
	error = library_ask(library, job);

	return error;
}

/*
 * Asks to erase visits.
 */
int
shell_library_erase(
	struct shell_library *library,
	const struct history_erase *erase)
{
	struct library_job *job;
	int error;

	/* No library answers nothing. */
	if (library == NULL)
		return ENOTSUP;

	/* The work of erasing, with copies of its strings. */
	job = calloc(1, sizeof(*job));
	if (job == NULL)
		return ENOMEM;
	job->kind = LIBRARY_ERASE;
	job->from_ms = erase->from_ms;
	job->to_ms = erase->to_ms;
	if (erase->url != NULL) {
		job->url = strdup(erase->url);
		if (job->url == NULL) {
			library_job_release(job);
			return ENOMEM;
		}
	}
	if (erase->host != NULL) {
		job->host = strdup(erase->host);
		if (job->host == NULL) {
			library_job_release(job);
			return ENOMEM;
		}
	}

	/* Gives it to the thread. */
	error = library_ask(library, job);

	return error;
}

/*
 * Asks for the bookmarks.
 */
int
shell_library_bookmarks(
	struct shell_library *library)
{
	struct library_job *job;
	int error;

	/* No library answers nothing. */
	if (library == NULL)
		return ENOTSUP;

	/* The work of reading. */
	job = calloc(1, sizeof(*job));
	if (job == NULL)
		return ENOMEM;
	job->kind = LIBRARY_BOOKMARKS;

	/* Gives it to the thread. */
	error = library_ask(library, job);

	return error;
}

/*
 * Asks to change the bookmarks.
 */
int
shell_library_change(
	struct shell_library *library,
	const struct bookmark_change *change,
	uint32_t ticket)
{
	struct library_job *job;
	int error;

	/* No library answers nothing. */
	if (library == NULL)
		return ENOTSUP;

	/* The work of changing, with copies of its words. */
	job = calloc(1, sizeof(*job));
	if (job == NULL)
		return ENOMEM;
	job->kind = LIBRARY_CHANGE;
	job->change = *change;
	job->ticket = ticket;
	job->change.url = NULL;
	job->change.title = NULL;
	if (change->url != NULL) {
		job->url = strdup(change->url);
		if (job->url == NULL) {
			library_job_release(job);
			return ENOMEM;
		}
		job->change.url = job->url;
	}
	if (change->title != NULL) {
		job->title = strdup(change->title);
		if (job->title == NULL) {
			library_job_release(job);
			return ENOMEM;
		}
		job->change.title = job->title;
	}

	/* Gives it to the thread. */
	error = library_ask(library, job);

	return error;
}

/*
 * Gives a number of a library's window.
 */
uint32_t
shell_library_ticket(
	struct shell_library *library)
{
	/* No library answers nothing. */
	if (library == NULL)
		return 0U;

	/* The next one, with the bit of the library's windows. */
	library->tickets++;

	return SHELL_LIBRARY_TICKET | library->tickets;
}

/*
 * Tells whether an answer is of a change asked with a number.
 */
int
shell_library_answers(
	const struct shell_library_answer *answer,
	uint32_t ticket)
{
	/* Only a change's, with that number. */
	if (answer->kind != SHELL_LIBRARY_BOOKMARKS || !answer->changed || ticket == 0U)
		return 0;
	if (answer->ticket != ticket)
		return 0;

	return 1;
}

/*
 * Takes the oldest answer.
 */
int
shell_library_take(
	struct shell_library *library,
	struct shell_library_answer *answer)
{
	struct library_answer *taken;

	/* No library has no answers. */
	if (library == NULL)
		return 0;

	/* The oldest, if any, out of the list. */
	kl_mutex_lock(&library->mutex);
	taken = library->answers;
	if (taken != NULL) {
		library->answers = taken->next;
		if (library->answers == NULL)
			library->answers_last = NULL;
	}
	kl_mutex_unlock(&library->mutex);
	if (taken == NULL)
		return 0;

	/* Succeeded: the answer, with its list, is the caller's. */
	*answer = taken->answer;
	free(taken);
	return 1;
}

/*
 * Writes what waits, ends the thread and frees the library.
 */
void
shell_library_close(
	struct shell_library *library)
{
	struct library_answer *answer;
	struct library_answer *next;
	struct kl_thread *thread;

	/* No library, nothing to close. */
	if (library == NULL)
		return;

	/* Tells the thread to end once its list is empty, and waits for it. */
	kl_mutex_lock(&library->mutex);
	library->stopping = 1;
	thread = library->thread;
	kl_cond_signal(&library->cond);
	kl_mutex_unlock(&library->mutex);
	if (thread != NULL)
		(void)kl_thread_join(thread);

	/* Frees the answers nobody took. */
	answer = library->answers;
	while (answer != NULL) {
		next = answer->next;
		library_answer_release(&answer->answer);
		free(answer);
		answer = next;
	}
	kl_cond_destroy(&library->cond);
	kl_mutex_destroy(&library->mutex);
	free(library->folder);
	free(library);
}

/*
 * Reports the time now.
 */
int64_t
shell_library_now(
	void)
{
	int64_t now;

	now = library_clock_ms();
	return now;
}

/* Builds the line of a visit or a title and puts it in the list. */
static void
library_record(
	struct shell_library *library,
	char kind,
	int64_t when_ms,
	const char *url,
	const char *title)
{
	struct library_job *job;
	char *line;
	char *grown;
	size_t length;
	int said;
	int error;

	/* No library records nothing. */
	if (library == NULL)
		return;

	/* The line; a URL that is not kept has none. */
	error = history_line(kind, when_ms, url, title, &line, &length);
	if (error != 0)
		return;

	/* A full list drops the newest, which is said once. */
	kl_mutex_lock(&library->mutex);
	if (library->waiting_lines >= SHELL_LIBRARY_QUEUE_MOST) {
		said = library->queue_said;
		library->queue_said = 1;
		kl_mutex_unlock(&library->mutex);
		free(line);
		if (!said) {
			printf("ZBROWSER ERROR history-queue\n");
			fflush(stdout);
		}
		return;
	}

	/* The thread, before anything is given to it. */
	error = library_start(library);
	if (error != 0) {
		kl_mutex_unlock(&library->mutex);
		free(line);
		return;
	}

	/* Lines that follow lines still waiting join them, so that they are one append. */
	job = library->last;
	if (job != NULL && job->kind == LIBRARY_LINES) {
		grown = realloc(job->lines, job->length + length);
		if (grown != NULL) {
			memcpy(grown + job->length, line, length);
			job->lines = grown;
			job->length += length;
			job->count++;
			library->waiting_lines++;
			kl_cond_signal(&library->cond);
		}
		kl_mutex_unlock(&library->mutex);
		free(line);
		return;
	}

	/* Otherwise the line is a piece of work of its own, which takes it. */
	job = calloc(1, sizeof(*job));
	if (job == NULL) {
		kl_mutex_unlock(&library->mutex);
		free(line);
		return;
	}
	job->kind = LIBRARY_LINES;
	job->lines = line;
	job->length = length;
	job->count = 1U;
	library->waiting_lines++;
	library_enqueue(library, job);
	kl_mutex_unlock(&library->mutex);
}

/* Starts the thread if there is none; the mutex is held. */
static int
library_start(
	struct shell_library *library)
{
	struct kl_thread_options options;
	int error;

	/* One thread serves all the work. */
	if (library->thread != NULL)
		return 0;

	/* Disk work the user does not wait for. */
	options.name = "library";
	options.run = library_run;
	options.argument = library;
	options.priority = KL_THREAD_PRIORITY_LOW;
	options.stack_size = 0U;
	error = kl_thread_start(&options, &library->thread);

	return error;
}

/* Gives a load, an erase or a change to the thread; the job is freed when it cannot be taken. */
static int
library_ask(
	struct shell_library *library,
	struct library_job *job)
{
	int error;

	/* The thread, before anything is given to it. */
	kl_mutex_lock(&library->mutex);
	error = library_start(library);
	if (error == 0)
		library_enqueue(library, job);
	kl_mutex_unlock(&library->mutex);
	if (error != 0)
		library_job_release(job);

	return error;
}

/* Puts work at the end of the list and wakes the thread; the mutex is held. */
static void
library_enqueue(
	struct shell_library *library,
	struct library_job *job)
{
	job->next = NULL;
	if (library->last != NULL)
		library->last->next = job;
	else
		library->first = job;
	library->last = job;
	kl_cond_signal(&library->cond);
}

/* The thread: does the work in order, and ends when told to and none is left. */
static void
library_run(
	void *argument)
{
	struct shell_library *library;
	struct library_job *job;
	int stopping;

	library = argument;
	kl_mutex_lock(&library->mutex);
	while (1) {
		/* Waits for work, or for the end. */
		while (library->first == NULL && !library->stopping)
			kl_cond_wait(&library->cond, &library->mutex);
		job = library->first;
		if (job == NULL)
			break;

		/* Takes the oldest; lines that come now make a new piece of work. */
		library->first = job->next;
		if (library->first == NULL)
			library->last = NULL;
		library->waiting_lines -= job->count;
		stopping = library->stopping;

		/* Does it without the lock, so that the window never waits for the disk. */
		kl_mutex_unlock(&library->mutex);
		library_do(library, job, stopping);
		library_job_release(job);
		kl_mutex_lock(&library->mutex);
	}
	kl_mutex_unlock(&library->mutex);
}

/* Does one piece of work; a load nobody will take is left out at the end. */
static void
library_do(
	struct shell_library *library,
	struct library_job *job,
	int stopping)
{
	struct shell_library_answer answer;
	struct history_erase erase;

	/* Lines are written without an answer. */
	if (job->kind == LIBRARY_LINES) {
		library_write(library, job);
		return;
	}

	/* The bookmarks' work has answers of its own. */
	if (job->kind == LIBRARY_BOOKMARKS || job->kind == LIBRARY_CHANGE) {
		library_do_bookmarks(library, job, stopping);
		return;
	}

	/* A load or an erase answers. */
	memset(&answer, 0, sizeof(answer));
	if (job->kind == LIBRARY_LOAD) {
		if (stopping)
			return;
		answer.kind = SHELL_LIBRARY_HISTORY;
		answer.error = history_store_load(library->folder, &answer.list);
	} else {
		answer.kind = SHELL_LIBRARY_ERASED;
		erase.from_ms = job->from_ms;
		erase.to_ms = job->to_ms;
		erase.url = job->url;
		erase.host = job->host;
		answer.error = history_store_erase(library->folder, &erase, &answer.removed);
	}
	library_answer(library, &answer);
}

/* Reads or changes the bookmarks; a change is made even at the end, a load nobody will take is not. */
static void
library_do_bookmarks(
	struct shell_library *library,
	struct library_job *job,
	int stopping)
{
	struct shell_library_answer answer;

	/* A load or a change answers with the whole new tree. */
	memset(&answer, 0, sizeof(answer));
	answer.kind = SHELL_LIBRARY_BOOKMARKS;
	if (job->kind == LIBRARY_BOOKMARKS) {
		if (stopping)
			return;
		answer.error = bookmark_store_load(library->folder, &answer.bookmarks);
	} else {
		answer.changed = 1;
		answer.ticket = job->ticket;
		answer.error = bookmark_store_change(library->folder, &job->change, 1U, &answer.bookmarks);
		if (answer.error == 0 && job->change.kind == BOOKMARK_ADD)
			answer.made = job->change.id;
	}
	library_answer(library, &answer);
}

/* Frees what an answer holds. */
static void
library_answer_release(
	struct shell_library_answer *answer)
{
	history_release(&answer->list);
	bookmark_release(&answer->bookmarks);
}

/* Appends the lines of one piece of work; each kind of failure is said once. */
static void
library_write(
	struct shell_library *library,
	const struct library_job *job)
{
	int64_t now;
	size_t i;
	int error;

	/* The append, which prunes when due. */
	now = library_clock_ms();
	error = history_store_append(library->folder, job->lines, job->length, now);
	if (error == 0)
		return;

	/* A failure that has been said already is not said again. */
	for (i = 0U; i < library->said_count; i++) {
		if (library->said[i] == error)
			return;
	}
	if (library->said_count == LIBRARY_SAID_MOST)
		return;
	library->said[library->said_count] = error;
	library->said_count++;
	printf("ZBROWSER ERROR history-write error=%d\n", error);
	fflush(stdout);
}

/* Puts an answer in the list and wakes the program. */
static void
library_answer(
	struct shell_library *library,
	const struct shell_library_answer *answer)
{
	struct library_answer *node;
	struct shell_library_answer lost;

	/* Without memory for it the answer is lost, and its lists with it. */
	node = malloc(sizeof(*node));
	if (node == NULL) {
		lost = *answer;
		library_answer_release(&lost);
		return;
	}
	node->next = NULL;
	node->answer = *answer;

	/* At the end of the list. */
	kl_mutex_lock(&library->mutex);
	if (library->answers_last != NULL)
		library->answers_last->next = node;
	else
		library->answers = node;
	library->answers_last = node;
	kl_mutex_unlock(&library->mutex);

	/* Wakes the program without the lock held. */
	if (library->wake != NULL)
		library->wake(library->context);
}

/* Frees one piece of work. */
static void
library_job_release(
	struct library_job *job)
{
	free(job->lines);
	free(job->url);
	free(job->host);
	free(job->title);
	free(job);
}

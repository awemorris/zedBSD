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
#include <sys/stat.h>
#include <sys/types.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The folder of the library within the browser's data directory. */
#define LIBRARY_FOLDER		"library"

/* The largest file of another browser's bookmarks that is read. */
#define LIBRARY_IMPORT_MOST	((size_t)64U * 1024U * 1024U)

/* The most different errors of writing that are said, each once. */
#define LIBRARY_SAID_MOST	8U

/* The work the thread does. */
enum library_job_kind {
	LIBRARY_LINES,		/* append lines to the history */
	LIBRARY_LOAD,		/* read the history */
	LIBRARY_ERASE,		/* take visits out of it */
	LIBRARY_BOOKMARKS,	/* read the bookmarks */
	LIBRARY_CHANGE,		/* change them */
	LIBRARY_IMPORT,		/* read another browser's file into them */
	LIBRARY_EXPORT		/* write them to such a file */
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
static void library_do_import(struct shell_library *library, struct library_job *job);
static void library_do_export(struct shell_library *library, struct library_job *job);
static int library_import_read(struct shell_library *library, const struct library_job *job, struct shell_library_answer *answer);
static int library_path_split(const char *path, char **folder, char **name);
static int library_export_write(const char *path, const char *text, size_t length);
static int library_transfer(struct shell_library *library, enum library_job_kind kind, const char *path, const char *folder, int64_t now_ms, uint32_t ticket);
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

	/* The folder of the library under the given one. */
	length = strlen(directory) + sizeof("/" LIBRARY_FOLDER);
	opened->folder = malloc(length);
	if (opened->folder == NULL) {
		free(opened);
		return ENOMEM;
	}

	/* Names the folder, and keeps whom to wake. */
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

	/* The thread waits on a condition. */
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

	/* Asks for the history to be read. */
	job->kind = LIBRARY_LOAD;

	/* Gives it to the thread. */
	error = library_ask(library, job);

	/* Reports why the load could not be asked. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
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

	/* Asks for the visits to be erased. */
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

	/* Copies the site whose visits go. */
	if (erase->host != NULL) {
		job->host = strdup(erase->host);
		if (job->host == NULL) {
			library_job_release(job);
			return ENOMEM;
		}
	}

	/* Gives it to the thread. */
	error = library_ask(library, job);

	/* Reports why the erasing could not be asked. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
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

	/* Asks for the bookmarks to be read. */
	job->kind = LIBRARY_BOOKMARKS;

	/* Gives it to the thread. */
	error = library_ask(library, job);

	/* Reports why the load could not be asked. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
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

	/* Asks for the change, with the asker's number. */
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

		/* The change reads the job's own copy of the URL. */
		job->change.url = job->url;
	}

	/* The title is copied as well. */
	if (change->title != NULL) {
		job->title = strdup(change->title);
		if (job->title == NULL) {
			library_job_release(job);
			return ENOMEM;
		}

		/* The change reads the job's own copy of the title. */
		job->change.title = job->title;
	}

	/* Gives it to the thread. */
	error = library_ask(library, job);

	/* Reports why the change could not be asked. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Asks to read another browser's file into the bookmarks.
 */
int
shell_library_import(
	struct shell_library *library,
	const char *path,
	const char *folder,
	int64_t now_ms,
	uint32_t ticket)
{
	int error;

	/* The work of reading it, with the folder's name. */
	error = library_transfer(library, LIBRARY_IMPORT, path, folder, now_ms, ticket);

	/* Reports why the import could not be asked. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Asks to write the bookmarks to a file.
 */
int
shell_library_export(
	struct shell_library *library,
	const char *path,
	uint32_t ticket)
{
	int error;

	/* The work of writing it. */
	error = library_transfer(library, LIBRARY_EXPORT, path, NULL, 0, ticket);

	/* Reports why the export could not be asked. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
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

	/* Succeeded: a number no other window has. */
	return SHELL_LIBRARY_TICKET | library->tickets;
}

/*
 * Tells whether an answer is of a change or an export asked with a number.
 */
int
shell_library_answers(
	const struct shell_library_answer *answer,
	uint32_t ticket)
{
	int change;

	/* Only a change's or an export's, with that number. */
	change = 0;
	if (answer->kind == SHELL_LIBRARY_BOOKMARKS && answer->changed)
		change = 1;

	/* Refuses an answer of another kind, and the number zero, which is no asker's. */
	if ((!change && answer->kind != SHELL_LIBRARY_EXPORTED) || ticket == 0U)
		return 0;

	/* Another asker's answer is not this one's. */
	if (answer->ticket != ticket)
		return 0;

	/* Succeeded: the answer is this asker's. */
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

	/* Gives what was taken after the lock is let go. */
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

	/* Frees the condition, the lock and the folder. */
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

	/* Succeeded: the clock's moment. */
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

		/* The line is dropped. */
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

		/* Lets the thread go on and drops the line not taken. */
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

	/* The job owns the lines. */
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

	/* Reports why the thread could not be started. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Gives the thread an import or an export, with copies of the path and the folder's name. */
static int
library_transfer(
	struct shell_library *library,
	enum library_job_kind kind,
	const char *path,
	const char *folder,
	int64_t now_ms,
	uint32_t ticket)
{
	struct library_job *job;
	int error;

	/* No library answers nothing. */
	if (library == NULL)
		return ENOTSUP;

	/* The work, holding its words. */
	job = calloc(1, sizeof(*job));
	if (job == NULL)
		return ENOMEM;

	/* The kind, the moment and the asker. */
	job->kind = kind;
	job->from_ms = now_ms;
	job->ticket = ticket;
	job->url = strdup(path);
	if (job->url == NULL) {
		library_job_release(job);
		return ENOMEM;
	}

	/* An import takes the folder it goes into. */
	if (folder != NULL) {
		job->title = strdup(folder);
		if (job->title == NULL) {
			library_job_release(job);
			return ENOMEM;
		}
	}

	/* Gives it to the thread. */
	error = library_ask(library, job);

	/* Reports why the file's work could not be asked. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Gives a load, an erase, a change, an import or an export to the thread; the job is freed when it cannot be taken. */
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

	/* A job not taken is released. */
	kl_mutex_unlock(&library->mutex);
	if (error != 0)
		library_job_release(job);

	/* Reports why the job could not be given to the thread. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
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

	/* It is the last now. */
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

	/* The library whose jobs are done. */
	library = argument;
	kl_mutex_lock(&library->mutex);
	while (1) {
		/* Waits for work, or for the end. */
		while (library->first == NULL && !library->stopping)
			kl_cond_wait(&library->cond, &library->mutex);

		/* No work left means the thread ends. */
		job = library->first;
		if (job == NULL)
			break;

		/* Takes the oldest; lines that come now make a new piece of work. */
		library->first = job->next;
		if (library->first == NULL)
			library->last = NULL;

		/* The lines it takes are no longer waiting. */
		library->waiting_lines -= job->count;
		stopping = library->stopping;

		/* Does it without the lock, so that the window never waits for the disk. */
		kl_mutex_unlock(&library->mutex);
		library_do(library, job, stopping);
		library_job_release(job);
		kl_mutex_lock(&library->mutex);
	}

	/* Lets the lock go at the end. */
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

	/* A file the person chose to read or write. */
	if (job->kind == LIBRARY_IMPORT) {
		library_do_import(library, job);
		return;
	}

	/* Writes the bookmarks to a file. */
	if (job->kind == LIBRARY_EXPORT) {
		library_do_export(library, job);
		return;
	}

	/* A load or an erase answers. */
	memset(&answer, 0, sizeof(answer));
	if (job->kind == LIBRARY_LOAD) {
		if (stopping)
			return;

		/* Reads the history. */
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

	/* Gives the answer to the window. */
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

		/* Reads the bookmarks. */
		answer.error = bookmark_store_load(library->folder, &answer.bookmarks);
	} else {
		answer.changed = 1;
		answer.ticket = job->ticket;
		answer.error = bookmark_store_change(library->folder, &job->change, 1U, &answer.bookmarks);
		if (answer.error == 0 && job->change.kind == BOOKMARK_ADD)
			answer.made = job->change.id;
	}

	/* Gives the answer to the window. */
	library_answer(library, &answer);
}

/* Reads another browser's file into the bookmarks, all of it or none; the answer says how it went. */
static void
library_do_import(
	struct shell_library *library,
	struct library_job *job)
{
	struct shell_library_answer answer;

	/* A change like any other, with how the reading went beside it. */
	memset(&answer, 0, sizeof(answer));
	answer.kind = SHELL_LIBRARY_BOOKMARKS;
	answer.changed = 1;
	answer.import = 1;
	answer.ticket = job->ticket;
	answer.error = library_import_read(library, job, &answer);
	if (answer.error != 0) {
		printf("ZBROWSER ERROR bookmarks-import error=%d\n", answer.error);
		fflush(stdout);
	}

	/* Gives the answer to the window. */
	library_answer(library, &answer);
}

/* Reads the file, makes the changes of it and applies them; the answer's outcome and count are set. */
static int
library_import_read(
	struct shell_library *library,
	const struct library_job *job,
	struct shell_library_answer *answer)
{
	struct bookmark_change *changes;
	char *folder;
	char *name;
	char *data;
	size_t length;
	size_t count;
	size_t i;
	int error;

	/* The file, no larger than is taken. */
	answer->outcome = BOOKMARK_IMPORT_UNREADABLE;
	error = library_path_split(job->url, &folder, &name);
	if (error != 0)
		return error;

	/* Reads the file. */
	data = NULL;
	length = 0U;
	error = library_file_read(folder, name, LIBRARY_IMPORT_MOST, &data, &length);
	free(folder);
	free(name);
	if (error != 0)
		return error;

	/* The changes it says. */
	answer->outcome = BOOKMARK_IMPORT_FAILED;
	changes = NULL;
	count = 0U;
	error = bookmark_html_read(data, length, job->title, job->from_ms, &changes, &count);
	free(data);
	if (error == ENOENT)
		answer->outcome = BOOKMARK_IMPORT_NONE;

	/* More than the most bookmarks could take is refused. */
	if (error == ENOSPC)
		answer->outcome = BOOKMARK_IMPORT_TOO_MANY;

	/* Another failure ends the import. */
	if (error != 0)
		return error;

	/* All of them, or none. */
	error = bookmark_store_change(library->folder, changes, count, &answer->bookmarks);
	for (i = 0U; i < count; i++) {
		if (changes[i].url != NULL)
			answer->imported++;
	}

	/* The changes are no longer needed. */
	bookmark_changes_free(changes, count);
	if (error == ENOSPC)
		answer->outcome = BOOKMARK_IMPORT_TOO_MANY;

	/* Another failure ends the import. */
	if (error != 0)
		return error;

	/* Succeeded: the pages are in. */
	answer->outcome = BOOKMARK_IMPORTED;
	return 0;
}

/* Writes the bookmarks, as their file has them, to the file the person chose. */
static void
library_do_export(
	struct shell_library *library,
	struct library_job *job)
{
	struct shell_library_answer answer;
	struct bookmark_list list;
	char *text;
	size_t length;
	int error;

	/* The bookmarks from the disk, then their HTML. */
	memset(&answer, 0, sizeof(answer));
	answer.kind = SHELL_LIBRARY_EXPORTED;
	answer.ticket = job->ticket;
	text = NULL;
	length = 0U;
	error = bookmark_store_load(library->folder, &list);
	if (error == 0)
		error = bookmark_html_write(&list, &text, &length);

	/* The list is no longer needed. */
	bookmark_release(&list);
	if (error == 0)
		error = library_export_write(job->url, text, length);

	/* The text is no longer needed. */
	free(text);
	if (error != 0) {
		printf("ZBROWSER ERROR bookmarks-export error=%d\n", error);
		fflush(stdout);
	}

	/* Gives the answer to the window. */
	answer.error = error;
	library_answer(library, &answer);
}

/* Cuts a path into its folder and name, both the caller's to free. */
static int
library_path_split(
	const char *path,
	char **folder,
	char **name)
{
	const char *slash;
	size_t length;

	/* A path with no '/' is in the folder now worked in. */
	slash = strrchr(path, '/');
	if (slash == NULL) {
		*folder = strdup(".");
		*name = strdup(path);
	} else {
		*folder = strdup(path);
		if (*folder != NULL) {
			length = (size_t)(slash - path);
			(*folder)[length] = '\0';
		}

		/* The name is what follows the last slash. */
		*name = strdup(slash + 1);
	}

	/* A copy that failed frees both and gives nothing. */
	if (*folder == NULL || *name == NULL) {
		free(*folder);
		free(*name);
		return ENOMEM;
	}

	/* Succeeded: the two parts. */
	return 0;
}

/*
 * Writes a file the person chose, the whole new one seen at once; the file
 * beside it that the writing goes through is not one that is already there.
 */
static int
library_export_write(
	const char *path,
	const char *text,
	size_t length)
{
	struct stat information;
	char *folder;
	char *name;
	char *beside;
	size_t room;
	int status;
	int error;

	/* A file of the name the writing goes through would be lost. */
	room = strlen(path) + sizeof(".new");
	beside = malloc(room);
	if (beside == NULL)
		return ENOMEM;

	/* Names the new file beside the old one. */
	(void)snprintf(beside, room, "%s.new", path);
	status = stat(beside, &information);
	free(beside);
	if (status == 0)
		return EEXIST;

	/* The same writing as the files of the library's own. */
	error = library_path_split(path, &folder, &name);
	if (error != 0)
		return error;

	/* Puts the new file in the old one's place. */
	error = library_file_replace(folder, name, text, length);
	free(folder);
	free(name);

	/* Reports why the file could not be written. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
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

	/* Keeps room for no more than the most errors said. */
	if (library->said_count == LIBRARY_SAID_MOST)
		return;

	/* Says the error once. */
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

	/* The node holds the answer at the queue's end. */
	node->next = NULL;
	node->answer = *answer;

	/* At the end of the list. */
	kl_mutex_lock(&library->mutex);
	if (library->answers_last != NULL)
		library->answers_last->next = node;
	else
		library->answers = node;

	/* It is the last now. */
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

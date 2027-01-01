/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Starting and ending the viewer's helper (helper.h) on a system that cannot
 * cut a process off: the helper's conversation (pdfhelper/serve.h) runs in a
 * thread of the viewer, joined to its reader by the same two pipes and shared
 * file a helper process has.  The reader and everything above it are the same
 * on every system.  Nothing is protected by this: a document that brings the
 * conversation down brings the viewer down.  A thread that says nothing cannot
 * be ended, so it is left behind and the window goes on.
 */

#include "helper.h"

#include "base/os-child.h"
#include "userland/desktop/pdfhelper/protocol.h"
#include "userland/desktop/pdfhelper/serve.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <unistd.h>

/* The thread's stack, about as deep as the main stack of a helper process. */
#define HELPER_STACK_BYTES	((size_t)8 * 1024 * 1024)

/* Where the shared file is made when TMPDIR names no place. */
#define HELPER_TMPDIR		"/tmp"

/*
 * The three descriptors one conversation's thread works with.  The thread
 * owns the record and the descriptors from its start to its end.
 */
struct helper_serving {
	int request_fd;		/* requests are read here */
	int reply_fd;		/* answers are written here */
	int slot_fd;		/* the shared file of the tiles' pixels */
};

/* Forward declarations. */
static void helper_clear(struct pv_helper *helper);
static int helper_launch(struct pv_helper *helper);
static int helper_shared_file(int *descriptor);
static int helper_thread_start(struct helper_serving *serving);
static void *helper_serve(void *argument);

/*
 * Starts the thread that reads one document.
 */
int
pv_helper_start(
	struct pv_helper *helper,
	int *cancel)
{
	int error;

	/* Nothing is held until the helper runs. */
	helper_clear(helper);

	/* A helper that ended gives this thread's writes an error, not a signal. */
	error = wb_os_child_block_sigpipe();

	/* Makes what joins the two, and starts the thread. */
	if (error == 0)
		error = helper_launch(helper);

	/* The caller tells only a lack of memory from the other failures. */
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return ECHILD;

	/* Succeeded: the helper runs, and is no longer wanted once cancel is 1. */
	helper->cancel = cancel;
	return 0;
}

/*
 * Closes the viewer's ends, at which the thread ends at its next read or
 * write; does not wait for it.
 */
void
pv_helper_stop(
	struct pv_helper *helper)
{
	/*
	 * No helper runs: nothing is held.  A record never started is all
	 * zeros, whose descriptors are not this file's to close; only a started
	 * one names the cancel word.
	 */
	if (helper->cancel == NULL)
		return;

	/* Ends the requests and closes the other ends. */
	wb_os_child_close(helper->request_fd);
	wb_os_child_close(helper->reply_fd);
	wb_os_child_close(helper->slot_fd);

	/* The descriptors are gone. */
	helper_clear(helper);
}

/* Marks a helper as holding nothing. */
static void
helper_clear(
	struct pv_helper *helper)
{
	/* Names no descriptor, no process and no cancel word. */
	helper->request_fd = -1;
	helper->reply_fd = -1;
	helper->slot_fd = -1;
	helper->child = NULL;
	helper->cancel = NULL;
}

/*
 * Makes the pipes and the shared file and starts the thread; returns 0 or an
 * errno value, and on failure leaves nothing open.
 */
static int
helper_launch(
	struct pv_helper *helper)
{
	struct helper_serving *serving;
	int error;

	/* The thread's record, with no descriptor yet. */
	serving = malloc(sizeof(*serving));
	if (serving == NULL)
		return ENOMEM;
	serving->request_fd = -1;
	serving->reply_fd = -1;
	serving->slot_fd = -1;

	/* The requests' pipe. */
	error = wb_os_child_pipe(1, &helper->request_fd, &serving->request_fd);

	/* The answers' pipe. */
	if (error == 0)
		error = wb_os_child_pipe(0, &helper->reply_fd, &serving->reply_fd);

	/* The file of the tiles' pixels. */
	if (error == 0)
		error = helper_shared_file(&helper->slot_fd);

	/* The thread's own descriptor of that file, which it closes itself. */
	if (error == 0) {
		serving->slot_fd = fcntl(helper->slot_fd, F_DUPFD_CLOEXEC, 0);
		if (serving->slot_fd < 0)
			error = errno;
	}

	/* The thread, which owns the record and its descriptors from here on. */
	if (error == 0)
		error = helper_thread_start(serving);

	/* A failed start gives back the descriptors of both sides. */
	if (error != 0) {
		wb_os_child_close(serving->request_fd);
		wb_os_child_close(serving->reply_fd);
		wb_os_child_close(serving->slot_fd);
		free(serving);
		wb_os_child_close(helper->request_fd);
		wb_os_child_close(helper->reply_fd);
		wb_os_child_close(helper->slot_fd);
		helper_clear(helper);
		return error;
	}

	/* Succeeded: the thread runs. */
	return 0;
}

/* Makes the shared file, which has no name once it is made; returns 0 or an errno value. */
static int
helper_shared_file(
	int *descriptor)
{
	char path[PATH_MAX];
	const char *directory;
	int written;
	int status;
	int made;
	int error;

	/* The directory of temporary files. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = HELPER_TMPDIR;

	/* The pattern of the name. */
	written = snprintf(path, sizeof(path), "%s/keiland-pdf-XXXXXX", directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;

	/* Makes the file under a name of its own. */
	made = mkstemp(path);
	if (made < 0)
		return errno;

	/* Takes the name away at once: only the descriptors name the file now. */
	status = unlink(path);

	/* No program started later inherits it. */
	if (status == 0)
		status = fcntl(made, F_SETFD, FD_CLOEXEC);

	/* The size of all the slots. */
	if (status == 0)
		status = ftruncate(made, (off_t)PDFP_SLOT_FILE_BYTES);

	/* A file that could not be prepared is let go. */
	if (status != 0) {
		error = errno;
		(void)close(made);
		return error;
	}

	/* Succeeded: the caller holds the file. */
	*descriptor = made;
	return 0;
}

/* Starts the detached thread of one conversation; returns 0 or an errno value. */
static int
helper_thread_start(
	struct helper_serving *serving)
{
	pthread_attr_t attributes;
	pthread_t thread;
	int error;

	/* The attributes of the thread. */
	error = pthread_attr_init(&attributes);
	if (error != 0)
		return error;

	/* Nobody joins it, and it reads the document as deep as a process would. */
	error = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
	if (error == 0)
		error = pthread_attr_setstacksize(&attributes, HELPER_STACK_BYTES);

	/* Starts it. */
	if (error == 0)
		error = pthread_create(&thread, &attributes, helper_serve, serving);
	(void)pthread_attr_destroy(&attributes);
	if (error != 0)
		return error;

	/* Succeeded: the thread runs. */
	return 0;
}

/* The thread of one conversation: answers until the requests end, and lets go of everything. */
static void *
helper_serve(
	void *argument)
{
	struct helper_serving *serving;
	int error;

	/* The descriptors this thread was given. */
	serving = argument;

	/* A viewer that closed its end gives the answers' writes an error, not a signal. */
	error = wb_os_child_block_sigpipe();

	/* Answers the requests until they end; how they ended is of no use to anyone. */
	if (error == 0)
		(void)pdfh_serve(serving->request_fd, serving->reply_fd, serving->slot_fd);

	/* Closes the thread's ends, at which a waiting reader sees the end. */
	wb_os_child_close(serving->request_fd);
	wb_os_child_close(serving->reply_fd);
	wb_os_child_close(serving->slot_fd);
	free(serving);

	/* Nobody takes a result from a detached thread. */
	return NULL;
}

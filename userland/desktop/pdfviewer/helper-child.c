/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Starting and ending the viewer's helper process (helper.h): keiland-pdf,
 * cut off from the system, with a pipe of requests, a pipe of answers and
 * the shared file of the tiles' pixels.  The process is started, killed and
 * collected through the browser's operating-system layer (base/os-child.h),
 * all from one thread.
 */

#include "helper.h"

#include "base/os-child.h"
#include "userland/desktop/paths.h"
#include "userland/desktop/pdfhelper/protocol.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The helper program; a test build names another. */
#ifndef PV_HELPER_PROGRAM
#define PV_HELPER_PROGRAM	KEILAND_LIBEXECDIR "/keiland-pdf"
#endif

/* The helper's limits: its address space in bytes and its processor time in seconds. */
#define HELPER_MEMORY_MAX	((uint64_t)1024 * 1024 * 1024)
#define HELPER_CPU_SECONDS	600U

/* The helper's scheduling priority, below the viewer's. */
#define HELPER_NICE		5

static void helper_clear(struct pv_helper *helper);
static int helper_launch(struct pv_helper *helper);
static int helper_spawn(struct pv_helper *helper, int request_child, int reply_child);

/*
 * Starts the helper that reads one document.
 */
int
pv_helper_start(
	struct pv_helper *helper,
	int *cancel)
{
	int available;
	int program;
	int error;

	/* Nothing is held until the helper runs. */
	helper_clear(helper);

	/* A system that cannot cut a process off starts no helper. */
	available = wb_os_child_available();
	if (available == 0)
		return ECHILD;

	/* The program has to be there to be run. */
	program = wb_os_child_program(PV_HELPER_PROGRAM);
	if (program == 0)
		return ECHILD;

	/* A helper that ended gives this thread's writes an error, not a signal. */
	error = wb_os_child_block_sigpipe();

	/* Makes what joins the two, and starts the process. */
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
 * Ends the helper and closes the viewer's ends.
 */
void
pv_helper_stop(
	struct pv_helper *helper)
{
	struct wb_os_child_end end;

	/* No helper runs: nothing is held. */
	if (helper->child == NULL)
		return;

	/* Ends the requests, and the process at once, without waiting for it to agree. */
	wb_os_child_close(helper->request_fd);
	(void)wb_os_child_kill(helper->child);

	/* Collects it, which frees the record; a killed process does not keep the caller waiting. */
	(void)wb_os_child_reap(helper->child, 1, &end);

	/* Closes the other ends. */
	wb_os_child_close(helper->reply_fd);
	wb_os_child_close(helper->slot_fd);

	/* The record and the descriptors are gone. */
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
 * Makes the pipes and the shared file and starts the process; returns 0 or an
 * errno value, and on failure leaves nothing open.
 */
static int
helper_launch(
	struct pv_helper *helper)
{
	int request_child;
	int reply_child;
	int error;

	/* The child's ends, none yet. */
	request_child = -1;
	reply_child = -1;

	/* The requests' pipe. */
	error = wb_os_child_pipe(1, &helper->request_fd, &request_child);

	/* The answers' pipe. */
	if (error == 0)
		error = wb_os_child_pipe(0, &helper->reply_fd, &reply_child);

	/* The file of the tiles' pixels. */
	if (error == 0)
		error = wb_os_child_shared_file(PDFP_SLOT_FILE_BYTES, &helper->slot_fd);

	/* The process, with its ends of all three. */
	if (error == 0)
		error = helper_spawn(helper, request_child, reply_child);

	/* The child's ends are its own now, or nobody's. */
	wb_os_child_close(request_child);
	wb_os_child_close(reply_child);

	/* A failed start gives back the viewer's ends too. */
	if (error != 0) {
		wb_os_child_close(helper->request_fd);
		wb_os_child_close(helper->reply_fd);
		wb_os_child_close(helper->slot_fd);
		helper_clear(helper);
		return error;
	}

	/* Succeeded: the process runs. */
	return 0;
}

/* Starts the program with the descriptors the protocol names; returns 0 or an errno value. */
static int
helper_spawn(
	struct pv_helper *helper,
	int request_child,
	int reply_child)
{
	struct wb_os_child_plan plan;
	struct wb_os_child_file files[3];
	char number[32];
	char *argv[3];
	int error;

	/* The helper's descriptors. */
	files[0].from = request_child;
	files[0].to = PDFP_FD_REQUEST;
	files[1].from = reply_child;
	files[1].to = PDFP_FD_REPLY;
	files[2].from = helper->slot_fd;
	files[2].to = PDFP_FD_SLOTS;

	/* The program is told who started it. */
	(void)snprintf(number, sizeof(number), "%ld", (long)getpid());
	argv[0] = (char *)PV_HELPER_PROGRAM;
	argv[1] = number;
	argv[2] = NULL;

	/* What it is started with, and its limits. */
	memset(&plan, 0, sizeof(plan));
	plan.path = PV_HELPER_PROGRAM;
	plan.argv = argv;
	plan.files = files;
	plan.file_count = 3U;
	plan.memory_max = HELPER_MEMORY_MAX;
	plan.cpu_seconds = HELPER_CPU_SECONDS;
	plan.write_max = PDFP_SLOT_FILE_BYTES;

	/* Starts it, cut off from the system. */
	error = wb_os_child_spawn(&plan, &helper->child);
	if (error != 0)
		return error;

	/* Makes it yield to the viewer; a system that refuses leaves it as it is. */
	(void)wb_os_child_nice(helper->child, HELPER_NICE);

	/* Succeeded: the caller holds the process. */
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One run of WebGPU for a page: the commands the page's side queues are run on
 * a thread of the run's own, which drives the GPU, and a second thread waits for
 * the GPU.  The page's thread never waits for the GPU, but when more than
 * 256 MiB of commands wait to be run.  This is the only header of the Vulkan
 * side that the JavaScript bindings include.
 *
 * Only the page's thread calls these functions.  wake is called from the run's
 * thread when replies wait to be taken.  It is called while the run holds a
 * lock, so it only sets a flag and wakes the page's loop: it calls nothing of
 * the run.  After webgpu_run_close it is not called again.
 */

#ifndef KEILAND_BROWSER_WEBGPU_RUN_H
#define KEILAND_BROWSER_WEBGPU_RUN_H

struct gpu_share;
struct webgpu_client;
struct webgpu_run;

/* How a run is opened. */
struct webgpu_run_options {
	struct gpu_share *share;	/* the pages' shared images: the run is on its GPU; NULL takes any GPU.  It lives as long as the run */
	const char *origin;		/* the site the run works for */
	int force;			/* open also on a GPU below both levels, offering its own smaller limits */
};

/*
 * A run of its own (run.c): 0, EPERM for a refused site, EBUSY when the
 * process has as many GPU sessions as it may, ENOTSUP without the program's
 * threads, or ENOMEM.  The GPU is opened at the first command; a GPU that
 * cannot be opened makes the adapter's promise fail.
 */
int webgpu_run_open(const struct webgpu_run_options *options, void (*wake)(void *context), void *context, struct webgpu_run **run);

/* The page's side of the run, which queues its commands (client.c). */
struct webgpu_client *webgpu_run_client(struct webgpu_run *run);

/* Gives the replies that wait to the client, which webgpu_client_take then gives one by one. */
void webgpu_run_replies(struct webgpu_run *run);

/* Ends a run without waiting: what is queued is still run, and its thread ends by itself. */
void webgpu_run_close(struct webgpu_run *run);

/* Frees the closed runs whose threads have ended, or, with wait, every closed run once its thread ends. */
void webgpu_run_collect(int wait);

#endif

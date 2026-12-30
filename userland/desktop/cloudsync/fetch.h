/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The transfers of one account: bytes from the service (or from a payload not
 * sent yet) into the files the mount has handed over.
 */

#ifndef CLOUDSYNC_FETCH_H
#define CLOUDSYNC_FETCH_H

#include <stdint.h>

#include "userland/desktop/cloudsync/remote.h"

struct cl_mount;
struct cl_open;

/*
 * The transfers of one account: three threads, one kept for what a program
 * waits for.
 */
struct cl_fetch;

/*
 * What cl_fetch_open is given.
 */
struct cl_fetch_options {
	struct cl_mount *mount;
	struct cl_line lines[3];		/* one thread's each */
};

int cl_fetch_open(const struct cl_fetch_options *options, struct cl_fetch **fetch);
void cl_fetch_close(struct cl_fetch *fetch);	/* cancels, ends every wait with ECANCELED, joins the threads */
int cl_fetch_want(struct cl_fetch *fetch, struct cl_open *open, uint64_t offset, uint64_t length, void (*done)(void *context, int error), void *context);	/* 0: done is called once, on a thread of fetch; else it is not */
int cl_fetch_whole(struct cl_fetch *fetch, const char *object, void (*done)(void *context, int error), void *context);	/* the user asked for it; the file need not be open; not with the account locked */

#endif

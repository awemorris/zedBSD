/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The viewer's helper process: starting keiland-pdf, which reads a PDF
 * document the viewer does not trust, and ending it.
 */

#ifndef KEILAND_PDFVIEWER_HELPER_H
#define KEILAND_PDFVIEWER_HELPER_H

struct wb_os_child;

/*
 * The process that reads one document for the viewer (keiland-pdf), and the
 * viewer's ends of what joins them (userland/desktop/pdfhelper/protocol.h).
 * One thread starts it, talks to it and stops it.  cancel is the word another
 * thread sets to 1 when the document is no longer wanted.
 */
struct pv_helper {
	int request_fd;			/* requests are written here; -1: no helper runs */
	int reply_fd;			/* answers are read here */
	int slot_fd;			/* the shared file of the tiles' pixels */
	struct wb_os_child *child;
	int *cancel;
};

/*
 * Starts a helper.  Returns 0, ENOMEM or ECHILD (every other failure); a
 * helper that failed to start holds nothing (each descriptor -1).  The
 * calling thread has SIGPIPE blocked from then on, and is the one that
 * stops the helper.
 */
int pv_helper_start(struct pv_helper *helper, int *cancel);

/* Kills and collects a helper and closes its descriptors; does nothing when none runs. */
void pv_helper_stop(struct pv_helper *helper);

#endif

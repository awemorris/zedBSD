/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One question to the viewer's helper process and its answer, with a limit
 * of time and a way to give up: the helper reads a document it does not
 * trust, so it may say nothing, stop half way or say anything at all.
 */

#ifndef KEILAND_PDFVIEWER_TALK_H
#define KEILAND_PDFVIEWER_TALK_H

#include "helper.h"
#include "userland/desktop/pdfhelper/protocol.h"

#include <stdint.h>

/*
 * How long the helper may take to answer: a document opened, and anything else,
 * in milliseconds.  A test build names a shorter time for the latter.
 */
#define PV_TALK_OPEN_MS		30000U
#ifndef PV_TALK_ASK_MS
#define PV_TALK_ASK_MS		10000U
#endif

/*
 * Sends one request and reads its answer, within limit_ms of running time.
 * page_count is the document's (0 for OPEN).  payload receives the answer's
 * payload, malloc'd (NULL: it has none), the caller's to free.
 *
 * Returns 0, or what ended it: EPIPE (the helper ended), ETIMEDOUT (it did
 * not answer in time), EPROTO (its answer is not one to this request),
 * ECANCELED (the document is no longer wanted), ENOMEM.  After any of these
 * the helper can only be stopped.
 */
int pv_talk_ask(struct pv_helper *helper, const struct pdfp_message *request, uint32_t page_count, unsigned limit_ms, struct pdfp_message *reply, unsigned char **payload);

/*
 * Opens the document in a helper just started: the request, the password
 * (at most PDFP_PASSWORD_MAX bytes) and length bytes of file from its start,
 * while the answer, which may come before they are all sent, is watched for.
 * Returns as pv_talk_ask does, or EIO for a file that gave fewer bytes.
 */
int pv_talk_open(struct pv_helper *helper, int file, uint64_t length, const char *password, struct pdfp_message *reply);

#endif

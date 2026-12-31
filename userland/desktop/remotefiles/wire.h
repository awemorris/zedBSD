/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The words between the parent of Remote Files and a child of it, over a
 * stream socket (docs/architecture/remote-files.md, "Between the parent and a
 * child").  Each message is a 16-byte header, little-endian (magic
 * 0x31574652, version 1, operation, JSON length up to 64 KiB, 0), and then the
 * JSON text.  Nothing that was sent or taken is left in a buffer of this file.
 */

#ifndef REMOTEFILES_WIRE_H
#define REMOTEFILES_WIRE_H

#include <stddef.h>

#include "userland/desktop/mediastorage/json.h"

/* From the child. */
#define RF_WIRE_STATE		1U	/* phase, error, detail, path, mounted, total, left, pending, blocked */
#define RF_WIRE_QUESTION	2U	/* number, kind, subject, detail, again, echo, remember; answered is 0 when nobody waits for the answer */
#define RF_WIRE_QUESTION_GONE	3U	/* number */
#define RF_WIRE_RESULT		4U	/* error, detail, busy, pending: to a START of a try, or to DISCONNECT "ask" */
/* From the parent. */
#define RF_WIRE_START		32U	/* server, use ("serve", "test", "forget"), boot, answers, forget_folder, forget_secret */
#define RF_WIRE_ANSWER		33U	/* number, action ("answer", "cancel"), yes, user, secret, remember */
#define RF_WIRE_DISCONNECT	34U	/* how ("ask", "now") */
#define RF_WIRE_RETRY		35U
#define RF_WIRE_NETWORK		36U
#define RF_WIRE_ANSWERS		37U	/* on: somebody answers questions now */

/* The longest JSON text of one message. */
#define RF_WIRE_PAYLOAD_MOST	65536U

struct rf_wire;

int rf_wire_open(int descriptor, struct rf_wire **wire);		/* a stream socket; it is made not to block */
void rf_wire_close(struct rf_wire *wire);				/* the descriptor too; the buffers are wiped */

/*
 * Queues a message; body NULL is "{}".  It is written by rf_wire_step.
 * secret: its copies are wiped.  0, EMSGSIZE, ENOBUFS, ENOMEM, or the error
 * that ended the wire.
 */
int rf_wire_send(struct rf_wire *wire, unsigned op, const struct mj_value *body, int secret);
int rf_wire_step(struct rf_wire *wire, short revents);			/* 0, EPIPE at the other end's close, EPROTO; what came before is still taken */
int rf_wire_take(struct rf_wire *wire, unsigned *op, char **json, size_t *length);	/* 1: one taken; the caller wipes and frees */
int rf_wire_descriptor(const struct rf_wire *wire);
short rf_wire_wants(const struct rf_wire *wire);			/* POLLIN, with POLLOUT while something waits */

#endif

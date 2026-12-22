/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record and the replay of the engine's HTTP exchanges, two
 * diagnostic interfaces of the environment.
 *
 * BROWSER_NET_DUMP names a directory that receives, for each exchange,
 * the bytes of the response as they came (NNNN.raw), the decoded body
 * (NNNN.bin) and a line of the index (index.tsv: the number, the method,
 * the hash of the request's body and the URL, separated by tabs).
 * BROWSER_NET_REPLAY names such a directory, and the requests are then
 * answered from it, without the network.  When both are set the engine
 * only replays.
 */

#ifndef KEILAND_BROWSER_NET_RECORD_H
#define KEILAND_BROWSER_NET_RECORD_H

#include "net/net.h"

/* Whether recording (BROWSER_NET_DUMP) or replaying (BROWSER_NET_REPLAY) is on; the environment is read once. */
int net_record_recording(void);
int net_record_replaying(void);

/* Writes one exchange's raw response and its index line; returns its number (or -1 when not recording or the write failed). */
long net_record_exchange(const char *method, const char *url, const unsigned char *body, size_t body_length, const struct wb_buffer *raw);

/* Writes the decoded body of an exchange recorded before (NNNN.bin) and the line on the standard error. */
void net_record_body(long number, const char *url, const struct net_response *response);

/*
 * Answers a request from the recording: appends the raw response to raw
 * (the recorded one, one of the same method and URL for a body not
 * recorded, or a made 404 for a request not recorded).
 * Returns 0, ENOENT when not replaying, or ENOMEM or EIO.
 */
int net_record_replay(const char *method, const char *url, const unsigned char *body, size_t body_length, struct wb_buffer *raw);

#endif

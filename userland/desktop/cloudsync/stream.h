/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stream socket of cloudsync: reading a file of a mount in memory, without
 * a copy on this computer (stream-wire.h, and
 * docs/architecture/cloud-storage.md).
 */

#ifndef CLOUDSYNC_STREAM_H
#define CLOUDSYNC_STREAM_H

int cl_stream_begin(void);	/* the socket and the thread that listens; 0 when they are there already */
void cl_stream_end(void);	/* ends every connection and removes the socket; nothing when not begun */

#endif

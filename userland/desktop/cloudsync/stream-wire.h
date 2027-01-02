/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The messages on cloudsync's stream socket (stream.sock, in the kind's
 * directory): a program asks for bytes of a file of a mount that are not on
 * this computer, and gets them in memory.  Both ends are on the same machine,
 * so the numbers are in the machine's byte order.
 *
 * One connection is one file.  The first request is OPEN.  When it is answered
 * REMOTE, READs follow, one answer each and in the order asked; a new READ or a
 * CANCEL ends the one before it with ECANCELED.  Any other answer to OPEN ends
 * the connection.
 */

#ifndef CLOUDSYNC_STREAM_WIRE_H
#define CLOUDSYNC_STREAM_WIRE_H

#include <stdint.h>

#define CL_STREAM_SOCKET	"stream.sock"		/* in the kind's directory */
#define CL_STREAM_MAGIC		0x436c5331U
#define CL_STREAM_READ_MAX	(4U * 1024U * 1024U)
#define CL_STREAM_PATH_MAX	4096U

/* What a request asks. */
enum {
	CL_STREAM_OPEN = 1,
	CL_STREAM_READ = 2,
	CL_STREAM_CANCEL = 3,
	CL_STREAM_LOOK = 4
};

/* How the file of an OPEN is read. */
enum {
	CL_STREAM_LOCAL = 1,	/* through the file system, as any file */
	CL_STREAM_REMOTE = 2	/* with READ on this connection */
};

#define CL_STREAM_AGAIN		1U	/* flags: the user asked again, so a wait for the network is over */

/* One request; OPEN is followed by the length bytes of an absolute path, without a NUL. */
struct cl_stream_request {
	uint32_t magic;
	uint32_t op;
	uint64_t offset;
	uint32_t length;
	uint32_t serial;	/* READ and LOOK: the caller's, not 0, given back; CANCEL: the one meant; OPEN: 0 */
	uint32_t flags;
	uint32_t zero;
};

/* One answer; that of a READ with error 0 is followed by length bytes.  CANCEL has none. */
struct cl_stream_answer {
	uint32_t magic;
	int32_t error;		/* an errno value */
	uint64_t size;		/* OPEN */
	int64_t modified;	/* OPEN: seconds */
	uint64_t version;	/* OPEN: a mark of the version, the same as long as the bytes are; not the service's text */
	uint32_t how;		/* OPEN: CL_STREAM_LOCAL or CL_STREAM_REMOTE */
	uint32_t length;
	uint32_t serial;	/* 0: the answer to OPEN */
	uint32_t zero;
};

_Static_assert(sizeof(struct cl_stream_request) == 32U, "a request is 32 bytes");
_Static_assert(sizeof(struct cl_stream_answer) == 48U, "an answer is 48 bytes");

#endif

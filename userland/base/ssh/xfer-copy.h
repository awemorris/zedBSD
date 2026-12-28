/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copies of scp and sftp: from a server, to a server, and from one
 * server to another through this machine, single files and whole trees.
 *
 * A destination file is written over in place without being emptied
 * first, and cut to the length copied once the copy is complete, so a
 * file copied onto itself keeps its contents.  A copy that fails cuts
 * only what it added past the destination's former length.  No symbolic
 * link is made on this machine.
 *
 * A remote source may hold wildcards; "~" and "~/" on a remote side are
 * the server's starting directory.  Every failure is printed as it
 * happens and the rest of the work goes on.
 */

#ifndef SSH_XFER_COPY_H
#define SSH_XFER_COPY_H

#include "xfer-remote.h"

/* The deepest tree copied; a loop of links ends here too. */
#define XFER_DEPTH_MAX		64U

/*
 * How the copies are made.  follow_links follows the symbolic links found
 * in a source tree (scp), else they are passed over (sftp).  pass_special
 * makes an entry of a tree that is neither a file nor a directory, and is
 * not followed, be named without failing the copy (sftp).  entering, when
 * not NULL, is printed with each directory of the source on stdout.  append
 * continues a destination that is shorter than its source.  limit_bytes
 * is bytes a second, 0 for no limit; requests and chunk are the requests
 * in flight and the size of each, 0 for the defaults.  program begins the
 * error lines.
 */
struct xfer_copy_options {
	int recurse;
	int preserve;
	int follow_links;
	int pass_special;
	const char *entering;
	int append;
	int quiet;
	uint64_t limit_bytes;
	unsigned requests;
	unsigned chunk;
	const char *program;
};

/*
 * Each copy returns 0, EIO (something failed and was printed), EINTR (a
 * signal stopped it) or EPIPE (a connection ended, which was printed).
 * from may name several files; then to must be a directory.
 */

/* Copies from a server to this machine. */
int xfer_get(struct xfer_link *link, const char *from, const char *to, const struct xfer_copy_options *options);

/* Copies from this machine to a server. */
int xfer_put(struct xfer_link *link, const char *from, const char *to, const struct xfer_copy_options *options);

/* Copies from one server to another, or within one, through this machine. */
int xfer_relay(struct xfer_link *source, const char *from, struct xfer_link *target, const char *to, const struct xfer_copy_options *options);

#endif

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Staging directory builder for exporting unsent local copies outside an
 * account directory before account removal or use disablement (libonline CORE).
 *
 * Files are written into a hidden "<parent>/.<name>.part-<uuid>/" staging tree
 * with mode 0600/0700 without following symlinks, flushed, reopened and
 * verified against recorded sizes and SHA-256 digests, flushed bottom-up
 * across directories, and published atomically via renameat2(RENAME_NOREPLACE)
 * with " (2)".." (99)" collision suffixes.  On any failure before finish
 * returns 0, the temporary staging directory is removed and the source data
 * remains untouched; call ol_keep_abort on any failure path to release keep.
 */

#ifndef LIBONLINE_KEEP_H
#define LIBONLINE_KEEP_H

#include <stddef.h>
#include <stdint.h>

struct ol_cancel;
struct ol_keep;

int ol_keep_open(const char *parent, const char *name, uint64_t bytes, struct ol_cancel *cancel, struct ol_keep **keep);	/* ENOSPC when the bytes and 64 MiB more are not free */
int ol_keep_directory(struct ol_keep *keep, const char *path);
int ol_keep_file(struct ol_keep *keep, const char *path, int source, uint64_t size, const char *hash, int64_t modified);	/* hash NULL: taken from the source as it is read */
int ol_keep_bytes(struct ol_keep *keep, const char *path, const void *bytes, size_t size);
int ol_keep_finish(struct ol_keep *keep, char *name, size_t room);	/* the name it got */
void ol_keep_abort(struct ol_keep *keep);
void ol_keep_set_progress(struct ol_keep *keep, void (*progress)(void *context, uint64_t done, uint64_t total), void *context);
void ol_keep_sweep(const char *parent);	/* removes stale .<name>.part-<uuid> staging dirs older than 24 hours */

#endif

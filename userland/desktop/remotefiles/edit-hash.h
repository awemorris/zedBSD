/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hashes of a change on the disk (docs/architecture/remote-files.md): the
 * file "<number>.hash" beside the record of the change says, for each unit of
 * 64 KiB, what the server held before the last write of it began and what that
 * write sent, so that a later run can tell its own half written bytes from
 * another's.  The header holds the size the server's file is and the size the
 * writes under way leave it.  An entry that cannot be believed reads as not
 * known.
 */

#ifndef REMOTEFILES_EDIT_HASH_H
#define REMOTEFILES_EDIT_HASH_H

#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/remotefiles/units.h"

#define RF_HASH_SIZE		16U			/* the bytes kept of a SHA-256 */
#define RF_UNIT_PIECES		(RF_UNIT / RF_PIECE)
#define RF_HASH_UNKNOWN		UINT32_MAX		/* a length: it is not known what was there */
#define RF_MARKS_BATCH		256U			/* the entries one write of the file takes */

/* The hashes of the first length bytes of a unit, one for each RF_PIECE begun; the rest are zero. */
struct rf_unit_hash {
	uint32_t length;
	uint8_t pieces[RF_UNIT_PIECES][RF_HASH_SIZE];
};

/* What the server may hold of one unit: what was there before the last write of it began, or what that write sent. */
struct rf_unit_marks {
	struct rf_unit_hash before;
	struct rf_unit_hash after;
};

struct rf_marks;	/* the file "<number>.hash" of one change; used by one thread at a time */

void rf_unit_hash_take(const uint8_t *bytes, size_t size, struct rf_unit_hash *hash);	/* size is at most RF_UNIT */
int rf_marks_make(const char *directory, uint64_t number, uint64_t size, struct rf_marks **marks);	/* empty, for a server's file of size bytes; replaces an older one */
int rf_marks_open(const char *directory, uint64_t number, struct rf_marks **marks);	/* ENOENT; EINVAL: it cannot be understood */
void rf_marks_close(struct rf_marks *marks);	/* NULL: nothing is done */
int rf_marks_copy(const char *directory, uint64_t from, uint64_t to);	/* those of change from, sizes and all, as those of change to, durably; on a failure to has none */
int rf_marks_discard(const char *directory, uint64_t number);	/* takes the file away, durably; 0 also when there is none */
int rf_marks_drop(struct rf_marks *marks);	/* closes it and takes its file away, as rf_marks_discard */
int rf_marks_base(struct rf_marks *marks, uint64_t size, uint64_t target);	/* the server's file is size bytes now, and the writes that follow leave it target bytes long; not durable */
uint64_t rf_marks_size(const struct rf_marks *marks);	/* of the last rf_marks_base, or of rf_marks_make */
uint64_t rf_marks_target(const struct rf_marks *marks);	/* the same as the size after rf_marks_make */
int rf_marks_read(struct rf_marks *marks, uint64_t first, unsigned count, struct rf_unit_marks *units);
int rf_marks_write(struct rf_marks *marks, uint64_t first, unsigned count, const struct rf_unit_marks *units);	/* not durable */
int rf_marks_sync(struct rf_marks *marks);	/* the bytes and the name */

#endif

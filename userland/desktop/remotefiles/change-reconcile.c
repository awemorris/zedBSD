/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The comparing of a change's server file after a round was cut off
 * (change-internal.h): whether every byte of it is what the change found
 * there or what it sent, so that the sending may go on.  The whole file is
 * read, and each piece of RF_PIECE of it is the change's own only when it is
 * one of: what the last write of it sent; the local bytes at the same place;
 * or what was there before that write, followed only by local bytes or only
 * by zeros.  The size must be one the round could have left.  What does not
 * fit is another's (ESTALE).  A read that fails, a version that moves and a
 * round that gives way are not another's: the comparing is tried again, from
 * where it was while the version stays.
 *
 * The rule that keeps another's file safe is that doubt is another's: marks
 * that are not there or cannot be read, a hash that is not known and a file
 * that may not be read all stop the change.
 */

#include "userland/desktop/remotefiles/change-internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The piece of a hash that is not known. */
#define CHANGE_PIECE_UNKNOWN	SIZE_MAX

/* The shortest grain of the server's times that is waited out before the file is read. */
#define CHANGE_GRAIN_NS		1000000UL

static int change_marks_opened(struct rf_changes *changes, struct rf_change *change);
static int change_compare(struct change_sender *sender, struct rf_change *change, struct rf_info *info, uint8_t *local, int *moved);
static int change_wait_grain(struct rf_changes *changes, struct rf_change *change);
static int change_stop_asked(struct rf_changes *changes, const struct rf_change *change);
static int change_compare_run(struct change_sender *sender, struct rf_change *change, uint64_t first, unsigned count, uint64_t length, const uint8_t *local, size_t local_length, const struct rf_unit_marks *marked);
static size_t change_piece_length(const struct rf_unit_hash *hash, unsigned piece);
static int change_look_open(struct rf_changes *changes, struct rf_change *change, struct rf_info *info);
static int change_take_up(struct rf_changes *changes, struct rf_change *change, const struct rf_info *info);

/*
 * Tells whether the server's file, open in another version than seen with a
 * part of the change sent, holds only what the change found or sent.  0: it
 * does; seen and the hashes are of what is there, and the record is saved.
 * ESTALE: it is another's.  Else CHANGE_YIELD or an errno, and it is tried
 * again.  info is what the open told; a comparing during which the version
 * moves is made once more, and then EIO.
 */
int
rf_change_reconcile(
	struct change_sender *sender,
	struct rf_change *change,
	struct rf_info *info)
{
	struct rf_changes *changes;
	uint8_t *local;
	unsigned again;
	int moved;
	int error;

	changes = sender->changes;

	/* Without the marks nothing can be told. */
	error = change_marks_opened(changes, change);
	if (error != 0)
		return error;

	/* The local bytes of one run, beside the server's in the sender's buffer. */
	local = malloc(CHANGE_BATCH * (size_t)RF_UNIT);
	if (local == NULL)
		return CHANGE_DISK_FULL;

	/* Compared once more when the version moved meanwhile. */
	moved = 1;
	error = 0;
	for (again = 0; again < 2U && error == 0 && moved != 0; again++)
		error = change_compare(sender, change, info, local, &moved);
	free(local);

	/* Another's: nothing compared is kept. */
	if (error == ESTALE)
		change->checked = 0;
	if (error != 0)
		return error;
	if (moved != 0)
		return EIO;

	/* Succeeded when the record says what was found. */
	error = change_take_up(changes, change, info);
	return error;
}

/*
 * Whether a piece of length bytes of the server's file is the change's own:
 * server is the piece, local the local bytes at the same place (local_length
 * of them), marked the hashes of its unit, piece the piece's number in it.
 */
int
rf_change_piece_own(
	const uint8_t *server,
	size_t length,
	const uint8_t *local,
	size_t local_length,
	const struct rf_unit_marks *marked,
	unsigned piece)
{
	static const uint8_t zeros[RF_PIECE];
	struct rf_unit_hash taken;
	size_t sent;
	size_t before;
	int compared;

	/* What the last write of the piece sent. */
	sent = change_piece_length(&marked->after, piece);
	if (sent == length) {
		rf_unit_hash_take(server, length, &taken);
		compared = memcmp(taken.pieces[0], marked->after.pieces[piece], RF_HASH_SIZE);
		if (compared == 0)
			return 1;
	}

	/* The local bytes. */
	compared = 1;
	if (length <= local_length)
		compared = memcmp(server, local, length);
	if (compared == 0)
		return 1;

	/* What was there before, up to where it reached. */
	before = change_piece_length(&marked->before, piece);
	if (before > length)
		return 0;
	if (before != 0) {
		rf_unit_hash_take(server, before, &taken);
		compared = memcmp(taken.pieces[0], marked->before.pieces[piece], RF_HASH_SIZE);
		if (compared != 0)
			return 0;
	}

	/* After it, only what the write had reached: local bytes, or zeros of a hole. */
	compared = 1;
	if (length <= local_length)
		compared = memcmp(server + before, local + before, length - before);
	if (compared == 0)
		return 1;
	compared = memcmp(server + before, zeros, length - before);
	return compared == 0;
}

/*
 * Whether a size of the server's file is one a round could have left that
 * found it base bytes long and leaves it target bytes long: cut once, or
 * grown up to it.
 */
int
rf_change_size_own(
	uint64_t size,
	uint64_t base,
	uint64_t target)
{
	if (target < base)
		return size == base || size == target;

	/* Succeeded: between the two when it grows. */
	return size >= base && size <= target;
}

/* Opens the marks of a change, when they are not open. */
static int
change_marks_opened(
	struct rf_changes *changes,
	struct rf_change *change)
{
	const char *directory;
	int error;

	if (change->marks != NULL)
		return 0;

	/* Ones that are not there or cannot be read tell nothing. */
	directory = rf_edits_directory(changes->options.edits);
	error = rf_marks_open(directory, change->edit->number, &change->marks);
	if (error == ENOENT || error == EINVAL || error == EACCES)
		return ESTALE;
	if (error != 0)
		return error;

	/* Succeeded: the marks are open. */
	return 0;
}

/*
 * Compares the file of info once, from the units checked before when the
 * version is the same; info becomes what the open file tells after it, and
 * *moved says that its version is not the one compared.
 */
static int
change_compare(
	struct change_sender *sender,
	struct rf_change *change,
	struct rf_info *info,
	uint8_t *local,
	int *moved)
{
	struct rf_changes *changes;
	struct rf_unit_marks marked[CHANGE_BATCH];
	struct rf_version version;
	struct rf_version looked_version;
	struct rf_info looked;
	uint64_t size;
	uint64_t base;
	uint64_t target;
	uint64_t count;
	uint64_t unit;
	uint64_t offset;
	uint64_t length;
	uint64_t reached;
	size_t got;
	unsigned number;
	int short_read;
	int stop;
	int same;
	int own;
	int error;

	changes = sender->changes;
	*moved = 0;
	if (info->kind != RF_KIND_FILE || change->readable == 0)
		return ESTALE;

	/* The size first: it says how far to read. */
	size = info->size;
	base = rf_marks_size(change->marks);
	target = rf_marks_target(change->marks);
	own = rf_change_size_own(size, base, target);
	if (own == 0)
		return ESTALE;

	/* A comparing that was under way goes on; any other starts over, with nothing known. */
	rf_version_of(info, &version);
	same = rf_version_same(&version, &change->checked_seen);
	if (change->checked == 0 || same == 0) {
		rf_change_forget(change);
		change->checked_seen = version;
	}
	rf_change_fit(change, size);

	/* A later write must move the version from the one compared. */
	error = change_wait_grain(changes, change);
	if (error != 0)
		return error;

	count = size / RF_UNIT + (size % RF_UNIT != 0);
	short_read = 0;
	for (unit = change->checked; unit < count; unit += number) {
		stop = change_stop_asked(changes, change);
		if (stop != 0)
			return CHANGE_YIELD;

		/* One run of units, the server's bytes, their marks and the local ones. */
		number = CHANGE_BATCH;
		if (count - unit < CHANGE_BATCH)
			number = (unsigned)(count - unit);
		offset = unit * RF_UNIT;
		length = (uint64_t)number * RF_UNIT;
		if (length > size - offset)
			length = size - offset;
		reached = 0;
		error = rf_change_read_server(sender, change, offset, length, &reached);
		if (error != 0)
			return error;
		if (reached < length) {
			short_read = 1;
			break;
		}
		error = rf_marks_read(change->marks, unit, number, marked);
		if (error != 0)
			return error;
		error = rf_change_pread(change->descriptor, local, (size_t)length, offset, &got);
		if (error != 0)
			return EIO;

		own = change_compare_run(sender, change, unit, number, length, local, got, marked);
		if (own == 0) {
			rf_change_forget(change);
			return ESTALE;
		}
		change->checked = unit + number;
	}

	/* The file must still be what was read. */
	error = change_look_open(changes, change, &looked);
	if (error != 0)
		return error;
	rf_version_of(&looked, &looked_version);
	same = rf_version_same(&looked_version, &version);
	if (same == 0 || short_read != 0)
		*moved = 1;
	*info = looked;

	/* Succeeded: the file compared is the change's own. */
	return 0;
}

/*
 * Waits out the grain of the server's times, so that a write after the reads
 * moves the version it had when it was opened.  A grain below a millisecond
 * is taken for none.
 */
static int
change_wait_grain(
	struct rf_changes *changes,
	struct rf_change *change)
{
	struct rf_abilities abilities;
	int64_t until_ms;
	int stop;
	int error;

	error = rf_server_abilities(changes->options.server, &abilities);
	if (error != 0)
		return error;
	if (abilities.time_grain_ns < CHANGE_GRAIN_NS)
		return 0;
	until_ms = rf_change_now_ms() + (int64_t)((abilities.time_grain_ns + CHANGE_GRAIN_NS - 1U) / CHANGE_GRAIN_NS);

	(void)pthread_mutex_lock(&changes->lock);

	stop = changes->halting != 0 || change->wanted != 0;
	while (stop == 0 && rf_change_now_ms() < until_ms) {
		rf_change_wait(changes, until_ms);
		stop = changes->halting != 0 || change->wanted != 0;
	}

	(void)pthread_mutex_unlock(&changes->lock);

	if (stop != 0)
		return CHANGE_YIELD;

	/* Succeeded: the grain has passed. */
	return 0;
}

/* Tells whether a halt, or who wants the change, ends the comparing. */
static int
change_stop_asked(
	struct rf_changes *changes,
	const struct rf_change *change)
{
	int stop;

	(void)pthread_mutex_lock(&changes->lock);

	stop = changes->halting != 0 || change->wanted != 0;

	(void)pthread_mutex_unlock(&changes->lock);

	/* Succeeded: 1 to stop. */
	return stop;
}

/*
 * Compares the count units from first, whose length bytes begin at the start
 * of the sender's buffer, and keeps the hashes of what the server has; 0 when
 * a piece of them is another's.
 */
static int
change_compare_run(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t first,
	unsigned count,
	uint64_t length,
	const uint8_t *local,
	size_t local_length,
	const struct rf_unit_marks *marked)
{
	const uint8_t *unit_bytes;
	uint64_t unit_length;
	uint64_t place;
	uint64_t start;
	size_t piece_length;
	size_t here;
	unsigned index;
	unsigned piece;
	int own;

	for (index = 0; index < count; index++) {
		place = (uint64_t)index * RF_UNIT;
		unit_length = length - place;
		if (unit_length > RF_UNIT)
			unit_length = RF_UNIT;
		unit_bytes = sender->buffer + place;

		/* One piece after another. */
		for (piece = 0; (uint64_t)piece * RF_PIECE < unit_length; piece++) {
			start = place + (uint64_t)piece * RF_PIECE;
			piece_length = (size_t)(unit_length - (uint64_t)piece * RF_PIECE);
			if (piece_length > RF_PIECE)
				piece_length = RF_PIECE;
			here = 0;
			if (local_length > start)
				here = local_length - (size_t)start;
			own = rf_change_piece_own(sender->buffer + start, piece_length, local + start, here, &marked[index], piece);
			if (own == 0)
				return 0;
		}

		/* What the server has of the unit; while a flush is owed nothing is passed over for it (change-units.c). */
		if (first + index < change->unit_count)
			rf_unit_hash_take(unit_bytes, (size_t)unit_length, &change->units[first + index]);
	}

	/* Succeeded: all of the run is the change's own. */
	return 1;
}

/* The length a piece has in the unit a hash is of; CHANGE_PIECE_UNKNOWN when that is not known. */
static size_t
change_piece_length(
	const struct rf_unit_hash *hash,
	unsigned piece)
{
	size_t start;

	if (hash->length == RF_HASH_UNKNOWN)
		return CHANGE_PIECE_UNKNOWN;
	start = (size_t)piece * RF_PIECE;
	if (hash->length <= start)
		return 0;
	if (hash->length - start > RF_PIECE)
		return RF_PIECE;

	/* Succeeded: the last piece of the unit. */
	return hash->length - start;
}

/* Asks the open file what it is now, taking nothing from it. */
static int
change_look_open(
	struct rf_changes *changes,
	struct rf_change *change,
	struct rf_info *info)
{
	const struct rf_backend *backend;
	struct rf_turn turn;
	int error;

	backend = rf_server_backend(changes->options.server);
	memset(info, 0, sizeof(*info));
	error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
	if (error != 0)
		return error;
	error = backend->look_file(turn.object, &turn.call, change->file, info);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0)
		return error;

	/* A server that tells nothing has not shown what the file is. */
	if (info->kind == RF_KIND_NONE)
		return EIO;

	/* Succeeded: info is what the open file is. */
	return 0;
}

/*
 * The compared version becomes the change's: the sending goes on from what the
 * server has, the record saying that a part is there.
 */
static int
change_take_up(
	struct rf_changes *changes,
	struct rf_change *change,
	const struct rf_info *info)
{
	int error;

	rf_version_of(info, &change->edit->seen);
	change->size_low = info->size;
	change->size_high = info->size;
	change->restore_size = CHANGE_UNKNOWN;
	change->cursor = 0;
	change->written = 0;
	change->checked = 0;

	/* The hashes read are to be kept in the marks before the next write. */
	change->fresh = 1;
	error = rf_change_save_record(changes, change);
	if (error != 0)
		return error;

	/* Succeeded: the change knows the server's file again. */
	return 0;
}

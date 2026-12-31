/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hashes of a change's units of 64 KiB (change-internal.h): what the
 * server is known to have of each, one hash for each piece of 32 KiB of it.
 * They are taken at MODIFY from the bytes of the version, or read from the
 * server before the first write, and are thrown away whenever it cannot be
 * told what the server holds, so that everything is read or sent again.  A
 * unit whose hashes differ from what the server is known to have is written.
 *
 * Beside the table in memory, the marks on the disk (edit-hash.h) say of each
 * unit what the server held before the last write of it began and what that
 * write sends.  They are written before the write, so that bytes of the
 * change that only half arrived can be told from another's.
 */

#include "userland/desktop/remotefiles/change-internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* What a read of the server's file gives the buffer: length bytes asked from offset, got of them so far. */
struct change_reading {
	uint8_t *buffer;
	uint64_t offset;
	uint64_t length;
	uint64_t got;
};

static uint64_t change_units_of(uint64_t size);
static int change_pread(int descriptor, uint8_t *bytes, size_t size, uint64_t offset, size_t *got);
static int change_take_bytes(void *context, uint64_t offset, const void *bytes, size_t size);
static int change_read_server(struct change_sender *sender, struct rf_change *change, uint64_t offset, uint64_t length, uint64_t *reached);
static int change_learn_run(struct change_sender *sender, struct rf_change *change, uint64_t first, unsigned count);
static int change_send_edge(struct change_sender *sender, struct rf_change *change, uint64_t *offset, uint64_t end, int growing);
static int change_write(struct change_sender *sender, struct rf_change *change, uint64_t first, unsigned count, const struct rf_unit_hash *batch, uint64_t target);
static int change_write_bytes(struct change_sender *sender, struct rf_change *change, uint64_t offset, const uint8_t *bytes, uint64_t length, uint64_t target, uint64_t first, unsigned count, const struct rf_unit_hash *batch);
static int change_stops(struct rf_changes *changes, const struct rf_change *change, int growing);

/* The units of a file of size bytes. */
static uint64_t
change_units_of(
	uint64_t size)
{
	return size / RF_UNIT + (size % RF_UNIT != 0);
}

/* Reads up to size bytes at offset; *got is less than size only at the end of the file. */
static int
change_pread(
	int descriptor,
	uint8_t *bytes,
	size_t size,
	uint64_t offset,
	size_t *got)
{
	size_t done;
	ssize_t read_here;

	*got = 0;
	for (done = 0; done < size; done += (size_t)read_here) {
		read_here = pread(descriptor, bytes + done, size - done, (off_t)(offset + done));
		if (read_here < 0 && errno == EINTR) {
			read_here = 0;
			continue;
		}
		if (read_here < 0)
			return errno;
		if (read_here == 0)
			break;
	}
	*got = done;

	/* Succeeded: *got says how much there was. */
	return 0;
}

/*
 * Takes the hashes of the bytes of a change that is only now about to be
 * written, which are those of the server's file.  A unit not reached in
 * hash_ms, or that cannot be read, is not known and is sent.
 */
void
rf_change_hash_base(
	struct rf_changes *changes,
	struct rf_change *change)
{
	uint8_t *buffer;
	uint64_t size;
	uint64_t count;
	uint64_t unit;
	size_t length;
	size_t got;
	int64_t until_ms;
	int error;

	size = change->edit->seen.size;
	count = change_units_of(size);
	if (count > CHANGE_UNITS_MOST)
		count = CHANGE_UNITS_MOST;
	if (count == 0)
		return;

	/* Without room for the table every unit is sent. */
	change->units = calloc((size_t)count, sizeof(*change->units));
	buffer = malloc(RF_UNIT);
	if (change->units == NULL || buffer == NULL) {
		free(change->units);
		free(buffer);
		change->units = NULL;
		return;
	}
	change->unit_count = count;

	/* One unit at a time, until the time is up. */
	until_ms = rf_change_now_ms() + changes->options.hash_ms;
	for (unit = 0; unit < count; unit++) {
		if (rf_change_now_ms() >= until_ms)
			break;
		length = RF_UNIT;
		if (size - unit * RF_UNIT < RF_UNIT)
			length = (size_t)(size - unit * RF_UNIT);
		error = change_pread(change->descriptor, buffer, length, unit * RF_UNIT, &got);
		if (error != 0 || got != length)
			break;
		rf_unit_hash_take(buffer, got, &change->units[unit]);
	}
	free(buffer);
}

/* Makes the table reach the units of a file of size bytes, when there is room. */
void
rf_change_fit(
	struct rf_change *change,
	uint64_t size)
{
	struct rf_unit_hash *grown;
	uint64_t count;

	count = change_units_of(size);
	if (count > CHANGE_UNITS_MOST)
		count = CHANGE_UNITS_MOST;
	if (count <= change->unit_count)
		return;

	/* The new units are not known. */
	grown = realloc(change->units, (size_t)count * sizeof(*grown));
	if (grown == NULL)
		return;
	memset(grown + change->unit_count, 0, (size_t)(count - change->unit_count) * sizeof(*grown));
	change->units = grown;
	change->unit_count = count;
}

/* Forgets what the server has, so that everything is sent again. */
void
rf_change_forget(
	struct rf_change *change)
{
	change->cursor = 0;
	change->gave_up = 0;
	change->fresh = 0;
	if (change->units != NULL)
		memset(change->units, 0, (size_t)change->unit_count * sizeof(*change->units));
}

/* Forgets the units that a file of size bytes no longer holds whole. */
void
rf_change_forget_beyond(
	struct rf_change *change,
	uint64_t size)
{
	uint64_t unit;

	for (unit = 0; unit < change->unit_count; unit++) {
		if (change->units[unit].length != 0 && unit * RF_UNIT + change->units[unit].length > size)
			change->units[unit].length = 0;
	}
}

/* Writes the units whose hash differs from what the server has, up to 1 MiB at a time. */
int
rf_change_send_units(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t size)
{
	struct rf_changes *changes;
	struct rf_unit_hash batch[CHANGE_BATCH];
	struct rf_unit_hash hash;
	uint8_t *place;
	uint64_t total;
	uint64_t unit;
	uint64_t first;
	size_t length;
	size_t got;
	unsigned count;
	int compared;
	int same;
	int stop;
	int error;

	changes = sender->changes;
	total = change_units_of(size);

	/* The bytes compared already count until a release or an fsync asks for what is there now. */
	(void)pthread_mutex_lock(&changes->lock);

	if (change->cursor_epoch != change->epoch || change->cursor_asks != change->asks) {
		change->cursor = 0;
		change->cursor_epoch = change->epoch;
		change->cursor_asks = change->asks;
	}

	(void)pthread_mutex_unlock(&changes->lock);

	first = 0;
	count = 0;
	for (unit = change->cursor; unit < total; unit++) {
		/* A long comparing stops for a halt and for who wants the change. */
		(void)pthread_mutex_lock(&changes->lock);

		stop = changes->halting != 0 || change->wanted != 0;

		(void)pthread_mutex_unlock(&changes->lock);

		if (stop != 0)
			return CHANGE_YIELD;

		length = RF_UNIT;
		if (size - unit * RF_UNIT < RF_UNIT)
			length = (size_t)(size - unit * RF_UNIT);
		place = sender->buffer + (size_t)count * RF_UNIT;
		error = change_pread(change->descriptor, place, length, unit * RF_UNIT, &got);
		if (error != 0)
			return EIO;
		if (got == 0)
			break;
		rf_unit_hash_take(place, got, &hash);

		/* What the server already has is passed over. */
		same = 0;
		if (unit < change->unit_count && change->units[unit].length == got) {
			compared = memcmp(change->units[unit].pieces, hash.pieces, sizeof(hash.pieces));
			same = compared == 0;
		}
		if (same == 0) {
			if (count == 0)
				first = unit;
			batch[count] = hash;
			count++;
		}

		/* The run goes when it ends, is full, or the file does. */
		if (count != 0 && (same != 0 || count == CHANGE_BATCH || got < RF_UNIT || unit + 1U == total)) {
			error = change_write(sender, change, first, count, batch, size);
			if (error != 0)
				return error;
			count = 0;
		}
		change->cursor = count != 0 ? first : unit + 1U;
		if (got < length)
			break;
	}
	if (count != 0) {
		error = change_write(sender, change, first, count, batch, size);
		if (error != 0)
			return error;
	}

	/* Succeeded: the server has every unit that differed. */
	return 0;
}

/*
 * Writes what a file has past the server's end, from from to end, up to 1 MiB
 * at a time: first the rest of the unit the server's end is in, whose head is
 * read from the server, then the units after it.  growing: the file is still
 * written; only whole units go, and it stops for an fsync and a release too.
 * Else the last part of a unit goes as well.
 */
int
rf_change_send_grown(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t from,
	uint64_t end,
	int growing)
{
	struct rf_unit_hash batch[CHANGE_BATCH];
	uint8_t *place;
	uint64_t offset;
	uint64_t left;
	uint64_t sent;
	size_t length;
	size_t got;
	unsigned count;
	int stop;
	int error;

	offset = from;
	if (offset % RF_UNIT != 0 && offset < end) {
		error = change_send_edge(sender, change, &offset, end, growing);
		if (error != 0)
			return error;

		/* A file cut meanwhile has nothing more past the end. */
		if (offset % RF_UNIT != 0)
			return 0;
	}
	while (offset < end) {
		stop = change_stops(sender->changes, change, growing);
		if (stop != 0)
			return CHANGE_YIELD;

		/* A run of units, the last one of them in part only for a file no longer written. */
		sent = 0;
		for (count = 0; count < CHANGE_BATCH && sent < end - offset; count++) {
			left = end - offset - sent;
			length = RF_UNIT;
			if (left < RF_UNIT)
				length = (size_t)left;
			place = sender->buffer + (size_t)count * RF_UNIT;
			error = change_pread(change->descriptor, place, length, offset + sent, &got);
			if (error != 0)
				return EIO;
			if (got == 0 || (growing != 0 && got != RF_UNIT))
				break;
			rf_unit_hash_take(place, got, &batch[count]);
			sent += got;
			if (got < RF_UNIT) {
				count++;
				break;
			}
		}

		/* A file cut meanwhile has nothing more past the end. */
		if (count == 0)
			break;

		error = change_write(sender, change, offset / RF_UNIT, count, batch, end);
		if (error != 0)
			return error;
		offset += sent;
		if (sent % RF_UNIT != 0)
			break;
	}

	/* Succeeded: the server has what the file grew by. */
	return 0;
}

/*
 * Reads from the server the units below size whose hashes are not known, up to
 * its end, so that what it has is kept before anything is written over it and
 * only what differs is sent.  It gives way as the sending does, and, while an
 * fsync waits, asks no more after hash_ms.  A server that does not give the
 * bytes leaves them not known.  Nothing is read after a flush or a close
 * failed, until a flush goes well: the server may show bytes it did not keep,
 * so everything is sent again.
 */
int
rf_change_learn(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t size,
	int growing)
{
	struct rf_changes *changes;
	uint64_t count;
	uint64_t unit;
	uint64_t first;
	int64_t started_ms;
	unsigned number;
	int stop;
	int urgent;
	int late;
	int error;

	changes = sender->changes;
	if (change->gave_up != 0 || change->resend != 0 || change->readable == 0 || change->file == NULL)
		return 0;
	if (size > change->size_low)
		size = change->size_low;
	count = change_units_of(size);
	if (count > change->unit_count)
		count = change->unit_count;

	started_ms = rf_change_now_ms();
	unit = 0;
	while (unit < count) {
		if (change->units[unit].length != 0) {
			unit++;
			continue;
		}

		/* The next run of units not known. */
		first = unit;
		for (number = 0; number < CHANGE_BATCH && unit < count; number++) {
			if (change->units[unit].length != 0)
				break;
			unit++;
		}

		stop = change_stops(changes, change, growing);
		(void)pthread_mutex_lock(&changes->lock);

		urgent = rf_change_more_urgent(changes, change);
		late = change->waiters != NULL && rf_change_now_ms() - started_ms >= changes->options.hash_ms;

		(void)pthread_mutex_unlock(&changes->lock);

		if (stop != 0 || urgent != 0)
			return CHANGE_YIELD;
		if (late != 0)
			change->gave_up = 1;
		if (change->gave_up != 0)
			break;

		error = change_learn_run(sender, change, first, number);
		if (error != 0)
			return error;
		if (change->gave_up != 0)
			break;
	}

	/* Succeeded: what could be known is. */
	return 0;
}

/*
 * Reads the server's bytes from the start of offset's unit to offset into the
 * start of the buffer; *known says that all of them came.
 */
int
rf_change_read_head(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t offset,
	int *known)
{
	uint64_t length;
	uint64_t reached;
	int connection;
	int error;

	*known = 0;
	if (change->readable == 0 || change->file == NULL)
		return 0;
	length = offset % RF_UNIT;
	reached = 0;
	error = change_read_server(sender, change, offset - length, length, &reached);
	connection = rf_change_of_connection(error);
	if (error != 0 && connection != 0)
		return error;
	if (error == 0 && reached == length)
		*known = 1;

	/* Succeeded: *known says whether the buffer holds the head. */
	return 0;
}

/*
 * Writes to the marks every unit that is known as what the server had, with
 * nothing sent yet, up to RF_MARKS_BATCH entries at a time.  A failure closes
 * the marks, for the caller to take away.
 */
void
rf_change_keep_known(
	struct rf_change *change)
{
	struct rf_unit_marks *batch;
	uint64_t unit;
	uint64_t first;
	unsigned count;
	int error;

	if (change->marks == NULL)
		return;

	/* The entries of one write. */
	batch = malloc(RF_MARKS_BATCH * sizeof(*batch));
	if (batch == NULL) {
		rf_marks_close(change->marks);
		change->marks = NULL;
		return;
	}

	/* One run of known units after another. */
	unit = 0;
	while (unit < change->unit_count && change->marks != NULL) {
		if (change->units[unit].length == 0) {
			unit++;
			continue;
		}
		first = unit;
		for (count = 0; count < RF_MARKS_BATCH && unit < change->unit_count; count++) {
			if (change->units[unit].length == 0)
				break;
			memset(&batch[count], 0, sizeof(batch[count]));
			batch[count].before = change->units[unit];
			batch[count].after.length = RF_HASH_UNKNOWN;
			unit++;
		}
		error = rf_marks_write(change->marks, first, count, batch);
		if (error != 0) {
			rf_marks_close(change->marks);
			change->marks = NULL;
		}
	}
	free(batch);
}

/*
 * Writes to the marks, before a write or a cut of the units from first, what
 * each held before and what it holds after.  Before is what the table knows,
 * else what the entry already says.  A failure takes the marks away, and the
 * sending goes on without them; when they cannot be taken away,
 * CHANGE_DISK_FULL, and the write is not made.
 */
int
rf_change_keep_after(
	struct rf_change *change,
	uint64_t first,
	unsigned count,
	const struct rf_unit_hash *after)
{
	struct rf_unit_marks marked;
	uint64_t unit;
	unsigned index;
	int error;

	for (index = 0; index < count && change->marks != NULL; index++) {
		unit = first + index;
		error = 0;
		if (unit < change->unit_count && change->units[unit].length != 0)
			marked.before = change->units[unit];
		else
			error = rf_marks_read(change->marks, unit, 1U, &marked);
		if (error == 0) {
			marked.after = after[index];
			error = rf_marks_write(change->marks, unit, 1U, &marked);
		}
		if (error != 0) {
			error = rf_marks_drop(change->marks);
			change->marks = NULL;
			if (error != 0)
				return CHANGE_DISK_FULL;
		}
	}

	/* Succeeded: the marks say what the write does, or there are none. */
	return 0;
}

/* Takes a piece of what a read of the server's file gives into its place in the buffer. */
static int
change_take_bytes(
	void *context,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct change_reading *reading;

	/* Only what was asked is taken. */
	reading = context;
	if (offset < reading->offset || offset - reading->offset + size > reading->length)
		return EIO;
	memcpy(reading->buffer + (offset - reading->offset), bytes, size);
	reading->got += size;

	/* Succeeded: the piece is in its place. */
	return 0;
}

/*
 * Reads length bytes of the server's file at offset into the start of the
 * buffer; *reached is how many came from the start without a gap.
 */
static int
change_read_server(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t offset,
	uint64_t length,
	uint64_t *reached)
{
	struct rf_changes *changes;
	const struct rf_backend *backend;
	struct change_reading reading;
	struct rf_turn turn;
	uint64_t file_end;
	uint64_t whole;
	int error;

	changes = sender->changes;
	backend = rf_server_backend(changes->options.server);
	reading.buffer = sender->buffer;
	reading.offset = offset;
	reading.length = length;
	reading.got = 0;
	file_end = UINT64_MAX;
	error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
	if (error != 0)
		return error;
	error = backend->read(turn.object, &turn.call, change->file, offset, length, change_take_bytes, &reading, &file_end);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0)
		return error;

	/* Each byte comes once, up to the file's end when that is met first. */
	whole = length;
	if (file_end < offset + length)
		whole = file_end > offset ? file_end - offset : 0;
	*reached = reading.got == whole ? whole : 0;

	/* Succeeded: the buffer holds what came. */
	return 0;
}

/* Reads a run of count units from first and keeps their hashes; a unit that did not come whole stays not known. */
static int
change_learn_run(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t first,
	unsigned count)
{
	uint64_t offset;
	uint64_t finish;
	uint64_t reached;
	uint64_t place;
	uint64_t length;
	unsigned index;
	int connection;
	int error;

	/* The last unit goes to the server's end. */
	offset = first * RF_UNIT;
	finish = offset + (uint64_t)count * RF_UNIT;
	if (finish > change->size_low)
		finish = change->size_low;
	reached = 0;
	error = change_read_server(sender, change, offset, finish - offset, &reached);
	connection = rf_change_of_connection(error);
	if (error != 0 && connection != 0)
		return error;

	/* A server that refuses the read is not asked again. */
	if (error != 0) {
		change->gave_up = 1;
		return 0;
	}

	for (index = 0; index < count; index++) {
		place = (uint64_t)index * RF_UNIT;
		length = finish - offset - place;
		if (length > RF_UNIT)
			length = RF_UNIT;
		if (place + length > reached) {
			change->gave_up = 1;
			break;
		}
		rf_unit_hash_take(sender->buffer + place, (size_t)length, &change->units[first + index]);
		change->fresh = 1;
	}

	/* Succeeded: the units that came are known. */
	return 0;
}

/*
 * Writes what a file has past the server's end in the unit that end is in,
 * each write ending at the next multiple of RF_PIECE.  The head of the unit is
 * read from the server, so that what the unit holds after each write is told;
 * *offset moves past what was sent.
 */
static int
change_send_edge(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t *offset,
	uint64_t end,
	int growing)
{
	struct rf_unit_hash batch;
	uint64_t unit;
	uint64_t start;
	uint64_t at;
	uint64_t length;
	size_t got;
	int known;
	int stop;
	int error;

	stop = change_stops(sender->changes, change, growing);
	if (stop != 0)
		return CHANGE_YIELD;
	unit = *offset / RF_UNIT;
	start = unit * RF_UNIT;

	/*
	 * The head, before anything of this round is written.  While all is sent
	 * again the head is not counted as the server's: the whole unit is sent
	 * by the units after.
	 */
	error = rf_change_read_head(sender, change, *offset, &known);
	if (error != 0)
		return error;
	if (unit < change->unit_count) {
		change->units[unit].length = 0;
		if (known != 0 && change->resend == 0)
			rf_unit_hash_take(sender->buffer, (size_t)(*offset - start), &change->units[unit]);
	}

	while (*offset < end && *offset < start + RF_UNIT) {
		stop = change_stops(sender->changes, change, growing);
		if (stop != 0)
			return CHANGE_YIELD;
		at = *offset - start;
		length = (at / RF_PIECE + 1U) * RF_PIECE - at;
		if (end - *offset < length)
			length = end - *offset;
		error = change_pread(change->descriptor, sender->buffer + at, (size_t)length, *offset, &got);
		if (error != 0)
			return EIO;
		if (got < length)
			return 0;
		memset(&batch, 0, sizeof(batch));
		batch.length = RF_HASH_UNKNOWN;
		if (known != 0)
			rf_unit_hash_take(sender->buffer, (size_t)(at + length), &batch);
		error = change_write_bytes(sender, change, *offset, sender->buffer + at, length, end, unit, 1U, &batch);
		if (unit < change->unit_count) {
			change->units[unit].length = 0;
			if (error == 0 && known != 0 && change->resend == 0)
				change->units[unit] = batch;
		}
		if (error != 0)
			return error;
		*offset += length;
	}

	/* Succeeded: the unit's part is on the server. */
	return 0;
}

/* Tells whether the sending of what a file grew by must stop here. */
static int
change_stops(
	struct rf_changes *changes,
	const struct rf_change *change,
	int growing)
{
	int stop;

	(void)pthread_mutex_lock(&changes->lock);

	stop = changes->halting != 0 || change->wanted != 0;
	if (growing != 0 && (change->waiters != NULL || change->modifiers == 0))
		stop = 1;

	(void)pthread_mutex_unlock(&changes->lock);

	/* Succeeded: 1 to stop. */
	return stop;
}

/* Sends one run of units, whose bytes begin at the start of the buffer, and keeps their hashes. */
static int
change_write(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t first,
	unsigned count,
	const struct rf_unit_hash *batch,
	uint64_t target)
{
	uint64_t length;
	unsigned index;
	int error;

	length = 0;
	for (index = 0; index < count; index++)
		length += batch[index].length;
	error = change_write_bytes(sender, change, first * RF_UNIT, sender->buffer, length, target, first, count, batch);
	if (error != 0) {
		/* How much arrived is not known. */
		for (index = 0; index < count; index++) {
			if (first + index < change->unit_count)
				change->units[first + index].length = 0;
		}
		return error;
	}

	/* The server has these hashes now, taken from what was sent. */
	for (index = 0; index < count; index++) {
		if (first + index < change->unit_count)
			change->units[first + index] = batch[index];
	}

	/* Succeeded: the run is on the server. */
	return 0;
}

/*
 * Writes length bytes to the server's file at offset.  After it the count units
 * from first hold what batch says, which is kept in the marks before; target is
 * how long the round leaves the file.
 */
static int
change_write_bytes(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t offset,
	const uint8_t *bytes,
	uint64_t length,
	uint64_t target,
	uint64_t first,
	unsigned count,
	const struct rf_unit_hash *batch)
{
	struct rf_changes *changes;
	const struct rf_backend *backend;
	struct rf_turn turn;
	int give_way;
	int connection;
	int error;

	changes = sender->changes;

	/* Gives way to a halt, to who wants the change, and to a waiting fsync. */
	(void)pthread_mutex_lock(&changes->lock);

	give_way = changes->halting != 0 || change->wanted != 0 || rf_change_more_urgent(changes, change) != 0;

	(void)pthread_mutex_unlock(&changes->lock);

	if (give_way != 0)
		return CHANGE_YIELD;

	/*
	 * Before anything was sent the server's file was all as it was; it stays
	 * so up to there only while nothing is written over it.
	 */
	if (change->edit->sending == 0 && change->size_low == change->size_high && offset >= change->size_low)
		change->restore_size = change->size_low;
	else if (offset < change->restore_size)
		change->restore_size = CHANGE_UNKNOWN;

	error = rf_change_begin_write(changes, change, target);
	if (error != 0)
		return error;
	error = rf_change_keep_after(change, first, count, batch);
	if (error != 0)
		return error;

	backend = rf_server_backend(changes->options.server);
	error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
	if (error != 0)
		return error;
	change->written = 1;
	error = backend->write(turn.object, &turn.call, change->file, offset, bytes, (size_t)length);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		if (change->size_high < offset + length)
			change->size_high = offset + length;

		/* The server's own answer may speak for an earlier write too: nothing is read back until a flush goes well. */
		connection = rf_change_of_connection(error);
		if (connection == 0)
			change->resend = 1;
		return error;
	}
	if (change->size_low < offset + length)
		change->size_low = offset + length;
	if (change->size_high < offset + length)
		change->size_high = offset + length;
	change->loose += length;

	/* Succeeded: the bytes are on the server. */
	return 0;
}

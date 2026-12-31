/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hashes of a change's units of 64 KiB (change-internal.h).  They are
 * taken at MODIFY from the bytes of the version, are kept in memory only, and
 * are thrown away whenever it cannot be told what the server holds, so that
 * everything is sent again.  A unit whose hash differs from what the server is
 * known to have is written.
 */

#include "userland/desktop/remotefiles/change-internal.h"
#include "userland/base/libcrypto/cryc-sha2.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint64_t change_units_of(uint64_t size);
static void change_hash(const uint8_t *bytes, size_t size, uint8_t *out);
static int change_pread(int descriptor, uint8_t *bytes, size_t size, uint64_t offset, size_t *got);
static int change_write(struct change_sender *sender, struct rf_change *change, uint64_t first, unsigned count, const struct change_unit *batch);
static int change_write_bytes(struct change_sender *sender, struct rf_change *change, uint64_t offset, uint64_t length);
static int change_stops(struct rf_changes *changes, const struct rf_change *change, int growing);

/* The units of a file of size bytes. */
static uint64_t
change_units_of(
	uint64_t size)
{
	return size / RF_UNIT + (size % RF_UNIT != 0);
}

/* The first CHANGE_HASH_SIZE bytes of the SHA-256 of a unit. */
static void
change_hash(
	const uint8_t *bytes,
	size_t size,
	uint8_t *out)
{
	struct cryc_sha256 hash;
	uint8_t digest[CRYC_SHA256_SIZE];

	cryc_sha256_init(&hash);
	cryc_sha256_update(&hash, bytes, size);
	cryc_sha256_final(&hash, digest);
	memcpy(out, digest, CHANGE_HASH_SIZE);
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
		change_hash(buffer, got, change->units[unit].hash);
		change->units[unit].length = (uint32_t)got;
	}
	free(buffer);
}

/* Makes the table reach the units of a file of size bytes, when there is room. */
void
rf_change_fit(
	struct rf_change *change,
	uint64_t size)
{
	struct change_unit *grown;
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
	struct change_unit batch[CHANGE_BATCH];
	uint8_t *place;
	uint64_t total;
	uint64_t unit;
	uint64_t first;
	uint8_t hash[CHANGE_HASH_SIZE];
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
		change_hash(place, got, hash);

		/* What the server already has is passed over. */
		same = 0;
		if (unit < change->unit_count && change->units[unit].length == got) {
			compared = memcmp(change->units[unit].hash, hash, CHANGE_HASH_SIZE);
			same = compared == 0;
		}
		if (same == 0) {
			if (count == 0)
				first = unit;
			batch[count].length = (uint32_t)got;
			memcpy(batch[count].hash, hash, CHANGE_HASH_SIZE);
			count++;
		}

		/* The run goes when it ends, is full, or the file does. */
		if (count != 0 && (same != 0 || count == CHANGE_BATCH || got < RF_UNIT || unit + 1U == total)) {
			error = change_write(sender, change, first, count, batch);
			if (error != 0)
				return error;
			count = 0;
		}
		change->cursor = count != 0 ? first : unit + 1U;
		if (got < length)
			break;
	}
	if (count != 0) {
		error = change_write(sender, change, first, count, batch);
		if (error != 0)
			return error;
	}

	/* Succeeded: the server has every unit that differed. */
	return 0;
}

/*
 * Writes what a file has past the server's end, from from to end, up to 1 MiB
 * at a time: first the rest of the unit the server's end is in, whose hash
 * stays that of the shorter one, so that the unit is compared again, then the
 * units after it.  growing: the file is still written; only whole units go,
 * and it stops for an fsync and a release too.  Else the last part of a unit
 * goes as well.
 */
int
rf_change_send_grown(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t from,
	uint64_t end,
	int growing)
{
	struct change_unit batch[CHANGE_BATCH];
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
		stop = change_stops(sender->changes, change, growing);
		if (stop != 0)
			return CHANGE_YIELD;
		length = (size_t)(RF_UNIT - offset % RF_UNIT);
		if (end - offset < length)
			length = (size_t)(end - offset);
		error = change_pread(change->descriptor, sender->buffer, length, offset, &got);
		if (error != 0)
			return EIO;

		/* A file cut meanwhile has nothing more past the end. */
		if (got < length)
			return 0;
		error = change_write_bytes(sender, change, offset, got);
		if (error != 0)
			return error;
		offset += got;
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
			batch[count].length = (uint32_t)got;
			change_hash(place, got, batch[count].hash);
			sent += got;
			if (got < RF_UNIT) {
				count++;
				break;
			}
		}

		/* A file cut meanwhile has nothing more past the end. */
		if (count == 0)
			break;

		error = change_write(sender, change, offset / RF_UNIT, count, batch);
		if (error != 0)
			return error;
		offset += sent;
		if (sent % RF_UNIT != 0)
			break;
	}

	/* Succeeded: the server has what the file grew by. */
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
	const struct change_unit *batch)
{
	uint64_t length;
	unsigned index;
	int error;

	length = 0;
	for (index = 0; index < count; index++)
		length += batch[index].length;
	error = change_write_bytes(sender, change, first * RF_UNIT, length);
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

/* Writes length bytes at the start of the buffer to the server's file at offset. */
static int
change_write_bytes(
	struct change_sender *sender,
	struct rf_change *change,
	uint64_t offset,
	uint64_t length)
{
	struct rf_changes *changes;
	const struct rf_backend *backend;
	struct rf_turn turn;
	int give_way;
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

	error = rf_change_mark_sending(changes, change);
	if (error != 0)
		return error;

	backend = rf_server_backend(changes->options.server);
	error = rf_change_enter(changes, change, &turn, changes->options.patience_ms, 0);
	if (error != 0)
		return error;
	change->written = 1;
	error = backend->write(turn.object, &turn.call, change->file, offset, sender->buffer, (size_t)length);
	rf_change_leave_call(changes, change, &turn, error);
	if (error != 0) {
		if (change->size_high < offset + length)
			change->size_high = offset + length;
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

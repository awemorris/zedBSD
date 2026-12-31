/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The user dictionary: the candidates the user chose, most recent first.
 *
 * It is an SKK file of readings and candidates, like the system
 * dictionary, and is looked in before it.  Each save rewrites the file
 * whole: a temporary file is written, synced and renamed over
 * the old one, so that a crash leaves either the old or the new file and
 * never an empty one.  The file is the user's alone (mode 0600), and a
 * damaged or oversized file is read as far as it is well formed.  The
 * directory it lives in is made by the input method before the engine
 * starts.
 *
 * The choices learned while typing are not written at each commit: the
 * engine saves once no key has come for a while, and when it closes.
 * That save goes by a thread of its own (ja_user_save_later): the file's
 * text is made at once, and the write, its sync and the rename happen
 * away from the keys, which on a slow disk took long enough that the
 * compositor passed the input method by.  Only the newest text waits to
 * be written; freeing the dictionary waits for the last write.
 */

#include "ja.h"

#include <keiland/keiland_thread.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The table's size: a power of two well above the most entries kept. */
#define USER_SLOTS		16384U

/* The FNV-1a hash's starting value and its multiplier. */
#define USER_HASH_BASIS		2166136261U
#define USER_HASH_PRIME		16777619U

/* The first line of a saved file. */
#define USER_HEADER		";; zedBSD input method: the user's conversions, most recent first.\n"

/*
 * The thread that writes the user dictionary's file away from the keys.
 *
 * user_writer_lock guards it: pending is the newest text not yet written
 * (NULL for none) for the file at path, started says the thread runs and
 * must be joined, and stopping asks it to end once nothing waits.  There
 * is one, for the one dictionary the input method keeps.
 */
struct user_writer {
	struct kl_thread *thread;
	int started;
	int stopping;
	char *pending;
	size_t pending_length;
	char path[1024];
};

static int user_read_file(const char *path, size_t size_max, char **data, size_t *size, bool *truncated);
static int user_load(struct ja_user *user);
static int user_parse_line(struct ja_user *user, const char *line, size_t length, uint64_t stamp);
static struct ja_user_entry *user_slot(struct ja_user *user, const char *reading, size_t length);
static int user_insert(struct ja_user *user, const char *reading, size_t length, uint64_t stamp, struct ja_user_entry **entry);
static int user_add_candidate(struct ja_user_entry *entry, const char *candidate, size_t length, bool to_front);
static void user_evict_oldest(struct ja_user *user);
static void user_free_entry(struct ja_user_entry *entry);
static bool user_is_storable(const char *text, size_t length, bool allow_tab);
static bool user_is_readable(const char *text, size_t length);
static uint32_t user_hash(const char *text, size_t length);
static int user_compare_stamps(const void *left, const void *right);
static int user_write_all(int descriptor, const char *bytes, size_t length);
static bool user_entry_line_length(const struct ja_user_entry *entry, size_t remaining, size_t *length);
static int user_serialize(const struct ja_user *user, char **text, size_t *length);
static int user_write_file(const char *path, const char *text, size_t length);
static void user_writer_run(void *argument);
static void user_writer_flush(void);
static void user_writer_init(void);
static int user_writer_ready(void);

/* The one writer thread (see struct user_writer); zero until the first save that waits. */
static struct user_writer user_writer;

/* Guards user_writer; user_writer_wake tells the thread a text waits or the end is asked. */
static struct kl_mutex user_writer_lock = KL_MUTEX_INIT;
static struct kl_cond user_writer_wake;

/* Whether user_writer_wake was made (0) or why it was not; set once by user_writer_init. */
static struct kl_once user_writer_once = KL_ONCE_INIT;
static int user_writer_wake_error;

/*
 * Held around each write of the file, so that a save made at once
 * (ja_user_save) and the thread's never write the temporary file together.
 */
static struct kl_mutex user_writer_file_lock = KL_MUTEX_INIT;

/*
 * Opens the user dictionary at a path, reading the file if there is one.
 *
 * Returns 0 (also when the file does not exist yet), or ENOMEM.
 */
int
ja_user_open(
	struct ja_user *user,
	const char *path)
{
	size_t path_length;
	int error;

	memset(user, 0, sizeof(*user));

	/* Refuses a missing path. */
	if (path == NULL)
		return EINVAL;

	/* Keeps where the file is written back to. */
	path_length = strlen(path);
	if (path_length >= sizeof(user->path))
		return ENAMETOOLONG;

	strcpy(user->path, path);

	/* Makes the empty table. */
	user->slot_count = USER_SLOTS;
	user->slots = calloc(user->slot_count, sizeof(user->slots[0]));
	if (user->slots == NULL)
		return ENOMEM;

	/* Reads what was learned before; an unreadable file disables saving rather than failing open. */
	error = user_load(user);
	if (error != 0) {
		user->load_error = error;
		user->save_refused = true;
	}

	/* Succeeded: the dictionary can be looked in and learned into. */
	return 0;
}

/*
 * Frees the user dictionary's memory.
 */
void
ja_user_free(
	struct ja_user *user)
{
	size_t i;

	/* A write still waiting or under way finishes first: the choices outlive the input method. */
	user_writer_flush();

	/* Frees every entry, then the table. */
	if (user->slots != NULL) {
		for (i = 0; i < user->slot_count; i++)
			user_free_entry(&user->slots[i]);
	}

	free(user->slots);
	memset(user, 0, sizeof(*user));
}

/*
 * Finds the entry of a reading; NULL when the user has not converted it, or
 * every choice of it was taken back.
 */
const struct ja_user_entry *
ja_user_find(
	const struct ja_user *user,
	const char *reading,
	size_t length)
{
	struct ja_user_entry *slot;

	/* A dictionary that could not be opened has no table. */
	if (user->slots == NULL)
		return NULL;

	/* Finds the reading's slot, which is empty when it has not been learned. */
	slot = user_slot((struct ja_user *)user, reading, length);
	if (slot->reading == NULL || slot->candidate_count == 0U)
		return NULL;

	/* The learned entry. */
	return slot;
}

/*
 * Learns that a candidate was chosen for a reading: it is put first.  What
 * changed is written to change, when it is given, for ja_user_unlearn.
 *
 * Returns 0, EINVAL for a reading that cannot be written in the file's form,
 * or a candidate the entry does not hold yet that cannot, or ENOMEM.
 */
int
ja_user_learn(
	struct ja_user *user,
	const char *reading,
	size_t length,
	const char *candidate,
	struct ja_user_change *change)
{
	struct ja_user_entry *entry;
	struct ja_user_change before;
	size_t candidate_length;
	size_t i;
	bool storable;
	bool same;
	int error;

	/* Nothing has changed yet. */
	if (change != NULL)
		memset(change, 0, sizeof(*change));

	/* A dictionary that could not be opened learns nothing. */
	if (user->slots == NULL)
		return ENOMEM;

	/* Refuses what the file's lines cannot hold. */
	candidate_length = strlen(candidate);
	storable = user_is_storable(reading, length, true);
	if (!storable)
		return EINVAL;

	/* Notes what the entry held, before it changes. */
	memset(&before, 0, sizeof(before));
	entry = user_slot(user, reading, length);
	if (entry->reading != NULL) {
		before.stamp = entry->stamp;

		/* The candidate's place in the entry, when it already has it. */
		for (i = 0; i < entry->candidate_count; i++) {
			same = ja_bytes_equal(entry->candidates[i], strlen(entry->candidates[i]), candidate, candidate_length);
			if (same) {
				before.known = true;
				before.position = i;
				break;
			}
		}
	}

	/* A candidate the entry holds is only moved; a new one must fit the file's lines. */
	if (!before.known) {
		storable = user_is_storable(candidate, candidate_length, false);
		if (!storable)
			return EINVAL;
	}

	/* Finds or makes the reading's entry, stamped as the newest. */
	user->stamp++;
	error = user_insert(user, reading, length, user->stamp, &entry);
	if (error != 0)
		return error;

	entry->stamp = user->stamp;

	/* Puts the candidate first. */
	error = user_add_candidate(entry, candidate, candidate_length, true);
	if (error != 0)
		return error;

	/* Succeeded: the choice is remembered. */
	before.learned = true;
	if (change != NULL)
		*change = before;

	/* The caller has what to take back. */
	return 0;
}

/*
 * Takes back what one ja_user_learn changed: the candidate goes back to its
 * place, or away when the entry did not have it, and the entry gets its old
 * stamp.  An entry learned again since (the candidate no longer first) is
 * left as it is.  An entry left without candidates stays in the table, and
 * is neither found nor written.
 */
void
ja_user_unlearn(
	struct ja_user *user,
	const char *reading,
	size_t length,
	const char *candidate,
	const struct ja_user_change *change)
{
	struct ja_user_entry *entry;
	char *first;
	size_t position;
	bool same;

	/* Nothing to take back without a table or a change. */
	if (user->slots == NULL || !change->learned)
		return;

	/* The reading's entry, which may have been forgotten since. */
	entry = user_slot(user, reading, length);
	if (entry->reading == NULL || entry->candidate_count == 0U)
		return;

	/* The candidate is first unless the entry was learned again. */
	same = ja_bytes_equal(entry->candidates[0], strlen(entry->candidates[0]), candidate, strlen(candidate));
	if (!same)
		return;

	/* Takes the candidate out. */
	first = entry->candidates[0];
	entry->candidate_count--;
	memmove(&entry->candidates[0], &entry->candidates[1], entry->candidate_count * sizeof(entry->candidates[0]));

	/* A candidate the entry had goes back to its place; a new one is freed. */
	if (change->known) {
		position = change->position;
		if (position > entry->candidate_count)
			position = entry->candidate_count;

		/* Opens its old place again. */
		memmove(&entry->candidates[position + 1U], &entry->candidates[position],
			(entry->candidate_count - position) * sizeof(entry->candidates[0]));
		entry->candidates[position] = first;
		entry->candidate_count++;
	} else {
		free(first);
	}

	/* The entry is as old as it was. */
	entry->stamp = change->stamp;
}

/*
 * Writes the user dictionary back to its file now.
 *
 * Returns 0 or the errno of the step that failed; the old file is then
 * left as it was.
 */
int
ja_user_save(
	const struct ja_user *user)
{
	char *text;
	size_t length;
	int error;

	/* Refuses to overwrite a file that could not be read when opened. */
	if (user->save_refused) {
		if (user->load_error != 0)
			return user->load_error;

		return EIO;
	}

	/* The file's text. */
	error = user_serialize(user, &text, &length);
	if (error != 0)
		return error;

	/* Written in place of the old file, never together with the writer thread. */
	kl_mutex_lock(&user_writer_file_lock);

	error = user_write_file(user->path, text, length);

	kl_mutex_unlock(&user_writer_file_lock);

	/* The text is no longer needed. */
	free(text);

	/* Reports a write that failed. */
	if (error != 0)
		return error;

	/* Succeeded: the file holds every choice. */
	return 0;
}

/*
 * Writes the user dictionary back to its file by the writer thread:
 * the text is made now, the slow write, sync and rename happen
 * away from the keys.  A newer save replaces a text that still waits.
 *
 * Returns 0, or ENOMEM or the errno of a thread that could not start; the
 * file is then written now instead.
 */
int
ja_user_save_later(
	const struct ja_user *user)
{
	char *text;
	size_t length;
	struct kl_thread_options options;
	int ready;
	int error;

	/* Refuses to overwrite a file that could not be read when opened. */
	if (user->save_refused) {
		if (user->load_error != 0)
			return user->load_error;

		return EIO;
	}

	/* The file's text. */
	error = user_serialize(user, &text, &length);
	if (error != 0)
		return error;

	/* The thread's condition, made the first time; without it no thread starts. */
	ready = user_writer_ready();

	/* The text waits for the thread, in place of an older one; the thread starts the first time. */
	kl_mutex_lock(&user_writer_lock);

	free(user_writer.pending);
	user_writer.pending = text;
	user_writer.pending_length = length;
	(void)snprintf(user_writer.path, sizeof(user_writer.path), "%s", user->path);
	error = 0;
	if (!user_writer.started) {
		user_writer.stopping = 0;
		if (ready != 0) {
			error = ready;
		} else {
			/* The thread: its name, what it runs and its priority. */
			memset(&options, 0, sizeof(options));
			options.name = "ime-dict-write";
			options.run = user_writer_run;
			options.argument = NULL;
			options.priority = KL_THREAD_PRIORITY_NORMAL;
			error = kl_thread_start(&options, &user_writer.thread);
			if (error == 0)
				user_writer.started = 1;
		}
	}

	/* The thread is told of the text, or the text is not left waiting. */
	if (error == 0)
		kl_cond_signal(&user_writer_wake);
	if (error != 0) {
		user_writer.pending = NULL;
		user_writer.pending_length = 0;
	}

	kl_mutex_unlock(&user_writer_lock);

	/* Without a thread the file is written now, as before. */
	if (error != 0) {
		kl_mutex_lock(&user_writer_file_lock);

		error = user_write_file(user->path, text, length);

		kl_mutex_unlock(&user_writer_file_lock);

		/* The text is no longer needed. */
		free(text);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is written, or will be. */
	return 0;
}

/*
 * Computes the serialized byte length of one entry ("reading /c0/.../\n")
 * when it fits within remaining bytes without integer overflow.
 */
static bool
user_entry_line_length(
	const struct ja_user_entry *entry,
	size_t remaining,
	size_t *length)
{
	size_t reading_length;
	size_t candidate_length;
	size_t total;
	size_t i;

	/* Checks the reading and the three fixed separator bytes (" /" and "\n"). */
	reading_length = strlen(entry->reading);
	if (reading_length > remaining)
		return false;

	if (remaining - reading_length < 3U)
		return false;

	total = reading_length + 3U;

	/* Adds each candidate and its trailing slash, refusing any overflow past remaining. */
	for (i = 0; i < entry->candidate_count; i++) {
		candidate_length = strlen(entry->candidates[i]);
		if (candidate_length >= remaining - total)
			return false;

		total += candidate_length + 1U;
	}

	/* Succeeded: reports the exact line length that fits in remaining. */
	*length = total;
	return true;
}

/*
 * Makes the file's text: the header, then one line per reading, most
 * recent first.  Returns 0 with a text the caller frees, or ENOMEM.
 */
static int
user_serialize(
	const struct ja_user *user,
	char **text,
	size_t *length)
{
	const struct ja_user_entry **order;
	char *grown;
	char *buffer;
	size_t line_length;
	size_t reading_length;
	size_t candidate_length;
	size_t capacity;
	size_t used;
	size_t count;
	size_t i;
	size_t j;
	bool fits;

	/* A dictionary that could not be opened has nothing to save. */
	if (user->slots == NULL)
		return ENOMEM;

	/* Lists the entries, most recent first. */
	order = malloc((user->entry_count + 1U) * sizeof(order[0]));
	if (order == NULL)
		return ENOMEM;

	count = 0;
	for (i = 0; i < user->slot_count; i++) {
		if (user->slots[i].reading != NULL && user->slots[i].candidate_count != 0U) {
			order[count] = &user->slots[i];
			count++;
		}
	}

	qsort(order, count, sizeof(order[0]), user_compare_stamps);

	/* The text starts with the header. */
	used = strlen(USER_HEADER);
	if (used > JA_USER_SIZE_MAX) {
		free(order);
		return EFBIG;
	}

	capacity = used + 4096U;
	if (capacity > JA_USER_SIZE_MAX)
		capacity = JA_USER_SIZE_MAX;

	buffer = malloc(capacity);
	if (buffer == NULL) {
		free(order);
		return ENOMEM;
	}

	memcpy(buffer, USER_HEADER, used);

	/* One line per reading, stopping before the file would exceed the size limit. */
	for (i = 0; i < count; i++) {
		/* Measures the full line first so no write ever overflows the limit or buffer. */
		fits = user_entry_line_length(order[i], JA_USER_SIZE_MAX - used, &line_length);
		if (!fits)
			break;

		/* A line that does not fit grows the buffer up to the file size limit. */
		if (line_length > capacity - used) {
			if (capacity > JA_USER_SIZE_MAX / 2U) {
				capacity = JA_USER_SIZE_MAX;
			} else {
				capacity = capacity * 2U;
			}
			if (capacity < used + line_length)
				capacity = used + line_length;
			if (capacity > JA_USER_SIZE_MAX)
				capacity = JA_USER_SIZE_MAX;

			grown = realloc(buffer, capacity);
			if (grown == NULL) {
				free(buffer);
				free(order);
				return ENOMEM;
			}
			buffer = grown;
		}

		/* Writes the reading, each candidate in slashes, and the trailing newline. */
		reading_length = strlen(order[i]->reading);
		memcpy(buffer + used, order[i]->reading, reading_length);
		used += reading_length;
		buffer[used] = ' ';
		used++;
		buffer[used] = '/';
		used++;

		/* Writes each candidate followed by its slash. */
		for (j = 0; j < order[i]->candidate_count; j++) {
			candidate_length = strlen(order[i]->candidates[j]);
			memcpy(buffer + used, order[i]->candidates[j], candidate_length);
			used += candidate_length;
			buffer[used] = '/';
			used++;
		}

		buffer[used] = '\n';
		used++;
	}

	free(order);

	/* Succeeded: the caller owns the text. */
	*text = buffer;
	*length = used;
	return 0;
}

/*
 * Writes a text to a temporary file beside path, syncs it and renames it
 * over path.  Returns 0 or the errno of the step that failed; the old
 * file is then left as it was.  The caller holds user_writer_file_lock.
 */
static int
user_write_file(
	const char *path,
	const char *text,
	size_t length)
{
	char temporary[sizeof(user_writer.path) + 8U];
	int descriptor;
	int error;
	int status;

	/* Opens the temporary file beside the real one, the user's alone. */
	snprintf(temporary, sizeof(temporary), "%s.tmp", path);
	descriptor = open(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (descriptor < 0)
		return errno;

	/* The text. */
	error = user_write_all(descriptor, text, length);

	/* Makes the new file durable before it replaces the old one. */
	if (error == 0) {
		status = fsync(descriptor);
		if (status != 0)
			error = errno;
	}

	/* Closes it; a failed close loses what was written. */
	status = close(descriptor);
	if (status != 0 && error == 0)
		error = errno;

	/* A file not wholly written is not put in place. */
	if (error != 0) {
		unlink(temporary);
		return error;
	}

	/* Replaces the old file in one step. */
	status = rename(temporary, path);
	if (status != 0) {
		error = errno;
		unlink(temporary);
		return error;
	}

	/* Succeeded: the file holds the text. */
	return 0;
}

/*
 * The writer thread: writes the newest waiting text, again while more
 * come, and ends when asked once nothing waits.
 */
static void
user_writer_run(
	void *argument)
{
	char path[sizeof(user_writer.path)];
	char *text;
	size_t length;

	/* The thread takes no argument. */
	(void)argument;

	/* Each text in turn. */
	for (;;) {
		/* Waits for a text, or for the end. */
		kl_mutex_lock(&user_writer_lock);

		while (user_writer.pending == NULL && !user_writer.stopping)
			kl_cond_wait(&user_writer_wake, &user_writer_lock);
		text = user_writer.pending;
		length = user_writer.pending_length;
		user_writer.pending = NULL;
		user_writer.pending_length = 0;
		memcpy(path, user_writer.path, sizeof(path));

		kl_mutex_unlock(&user_writer_lock);

		/* Nothing waits and the end was asked. */
		if (text == NULL)
			break;

		/* The file, written away from the keys; a failure leaves the old file. */
		kl_mutex_lock(&user_writer_file_lock);

		(void)user_write_file(path, text, length);

		kl_mutex_unlock(&user_writer_file_lock);

		/* The text is no longer needed. */
		free(text);
	}
}

/* Waits for the writer thread to write what waits and end (nothing when it never started). */
static void
user_writer_flush(
	void)
{
	int started;

	/* Asks the thread to end once nothing waits. */
	kl_mutex_lock(&user_writer_lock);

	started = user_writer.started;
	if (started) {
		user_writer.stopping = 1;
		kl_cond_signal(&user_writer_wake);
	}

	kl_mutex_unlock(&user_writer_lock);

	/* A thread that never started has nothing to write. */
	if (!started)
		return;

	/* The last write, then the thread is gone; a later save starts another. */
	(void)kl_thread_join(user_writer.thread);
	user_writer.thread = NULL;

	/* The writer may be started again by a later save. */
	kl_mutex_lock(&user_writer_lock);

	user_writer.started = 0;
	user_writer.stopping = 0;

	kl_mutex_unlock(&user_writer_lock);
}

/* Makes the writer's condition, once for the program. */
static void
user_writer_init(
	void)
{
	/* The condition (a static one cannot be made by its bytes). */
	user_writer_wake_error = kl_cond_init(&user_writer_wake);
}

/* Makes the writer's condition the first time: 0, or why it cannot be. */
static int
user_writer_ready(
	void)
{
	/* Once for the program; every later call sees the first one's outcome. */
	kl_once(&user_writer_once, user_writer_init);
	return user_writer_wake_error;
}

/*
 * Reads up to size_max bytes of a regular file into a buffer with a
 * terminating NUL, setting truncated when more bytes remain past size_max.
 */
static int
user_read_file(
	const char *path,
	size_t size_max,
	char **data,
	size_t *size,
	bool *truncated)
{
	struct stat status;
	char *buffer;
	char extra;
	size_t want;
	size_t done;
	ssize_t count;
	int descriptor;
	int error;
	bool is_directory;
	bool regular;

	*data = NULL;
	*size = 0;
	*truncated = false;

	/* Opens the file for reading. */
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return errno;

	/* Checks the file type and size before allocating a buffer. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		error = errno;
		close(descriptor);
		return error;
	}

	/* Refuses directories so a directory path never gets replaced. */
	is_directory = S_ISDIR(status.st_mode);
	if (is_directory) {
		close(descriptor);
		return EISDIR;
	}

	/* Refuses non-regular files and negative file sizes. */
	regular = S_ISREG(status.st_mode);
	if (!regular || status.st_size < 0) {
		close(descriptor);
		return EINVAL;
	}

	/* Caps the read at size_max bytes while keeping smaller allocations tight. */
	want = size_max;
	if ((unsigned long long)status.st_size <= (unsigned long long)size_max)
		want = (size_t)status.st_size;

	/* Refuses a limit that leaves no room for a terminating NUL. */
	if (want == SIZE_MAX) {
		close(descriptor);
		return ENOMEM;
	}

	/* Allocates room for the bytes read and a terminating NUL. */
	buffer = malloc(want + 1U);
	if (buffer == NULL) {
		close(descriptor);
		return ENOMEM;
	}

	/* Reads up to want bytes, retrying after signals. */
	done = 0;
	while (done < want) {
		count = read(descriptor, buffer + done, want - done);
		if (count < 0) {
			if (errno == EINTR)
				continue;

			error = errno;
			free(buffer);
			close(descriptor);
			return error;
		}

		/* A file that became shorter while it was read is not taken for the whole of it. */
		if (count == 0) {
			free(buffer);
			close(descriptor);
			return EIO;
		}

		done += (size_t)count;
	}

	/* Probes one byte past size_max to know whether the file was truncated. */
	if (done == size_max) {
		for (;;) {
			count = read(descriptor, &extra, 1U);
			if (count < 0) {
				if (errno == EINTR)
					continue;

				error = errno;
				free(buffer);
				close(descriptor);
				return error;
			}

			/* Marks the read as truncated when any byte follows size_max. */
			if (count > 0)
				*truncated = true;

			break;
		}
	}

	/* Closes the file descriptor. */
	close(descriptor);

	/* Succeeded: the caller owns the bytes read. */
	buffer[done] = '\0';
	*data = buffer;
	*size = done;
	return 0;
}

/*
 * Reads the file's lines into the table; the first line is the newest.
 */
static int
user_load(
	struct ja_user *user)
{
	char *data;
	size_t size;
	size_t position;
	size_t end;
	size_t line_length;
	size_t lines;
	uint64_t stamp;
	bool truncated;
	int error;

	/* Reads up to the size limit; a missing file starts empty and writable. */
	error = user_read_file(user->path, JA_USER_SIZE_MAX, &data, &size, &truncated);
	if (error == ENOENT)
		return 0;

	/* Reports any read failure other than a missing file so saving stays disabled. */
	if (error != 0)
		return error;

	/* Discards an incomplete trailing line when the file exceeded the limit. */
	if (truncated) {
		while (size > 0U && data[size - 1U] != '\n')
			size--;
	}

	/* Leaves the table empty when no complete bytes remain. */
	if (size == 0U) {
		free(data);
		return 0;
	}

	/* Counts the lines so that the first gets the newest stamp. */
	lines = 1;
	for (position = 0; position < size; position++) {
		if (data[position] == '\n')
			lines++;
	}

	/* Adds each line in turn. */
	stamp = lines;
	position = 0;
	while (position < size) {
		end = position;
		while (end < size && data[end] != '\n')
			end++;

		/* Strips a trailing carriage return before checking for empty or comment lines. */
		line_length = end - position;
		if (line_length != 0U && data[position + line_length - 1U] == '\r')
			line_length--;

		/* Comments and empty lines hold no entry. */
		if (line_length != 0U && data[position] != ';') {
			error = user_parse_line(user, data + position, line_length, stamp);
			if (error == ENOMEM) {
				user->stamp = lines;
				free(data);
				return error;
			}

			if (error != 0)
				user->malformed_count++;
		}

		stamp--;
		position = end + 1U;
	}

	user->stamp = lines;
	free(data);

	/* Succeeded: what the file held is in the table. */
	return 0;
}

/*
 * Adds one line of the file to the table.
 */
static int
user_parse_line(
	struct ja_user *user,
	const char *line,
	size_t length,
	uint64_t stamp)
{
	struct ja_user_entry *slot;
	struct ja_user_entry *entry;
	size_t space;
	size_t start;
	size_t end;
	size_t added;
	bool storable;
	bool readable;
	int error;

	/* A carriage return at the end is not part of the line. */
	if (length != 0U && line[length - 1U] == '\r')
		length--;

	/* The reading runs to the first space; the candidates follow in slashes. */
	space = 0;
	while (space < length && line[space] != ' ')
		space++;

	if (space == 0U || length < 3U || space >= length - 2U)
		return EINVAL;

	if (line[space + 1U] != '/' || line[length - 1U] != '/')
		return EINVAL;

	storable = user_is_storable(line, space, true);
	if (!storable)
		return EINVAL;

	/* Adds each readable candidate in the file's order, inserting the reading on the first one. */
	entry = NULL;
	added = 0;
	start = space + 2U;
	while (start < length) {
		end = start;
		while (end < length && line[end] != '/')
			end++;

		/* Skips empty candidates and candidates that cannot be kept; an annotation or a space stays part of one. */
		readable = user_is_readable(line + start, end - start);
		if (readable) {
			/* Finds or makes the reading's entry on the first valid candidate. */
			if (entry == NULL) {
				slot = user_slot(user, line, space);
				if (slot->reading == NULL && user->entry_count >= JA_USER_ENTRIES_MAX)
					return 0;

				error = user_insert(user, line, space, stamp, &entry);
				if (error != 0)
					return error;
			}

			error = user_add_candidate(entry, line + start, end - start, false);
			if (error == ENOMEM)
				return error;

			added++;
		}

		start = end + 1U;
	}

	/* Discards a line that left no candidate. */
	if (added == 0U)
		return EINVAL;

	/* Succeeded: the line is in the table. */
	return 0;
}

/*
 * Finds the slot a reading lives in, or the empty slot it would take.
 */
static struct ja_user_entry *
user_slot(
	struct ja_user *user,
	const char *reading,
	size_t length)
{
	struct ja_user_entry *slot;
	uint32_t hash;
	size_t index;
	bool same;

	/* Walks the slots from the reading's own until it or an empty one. */
	hash = user_hash(reading, length);
	index = hash & (user->slot_count - 1U);
	for (;;) {
		slot = &user->slots[index];
		if (slot->reading == NULL)
			return slot;

		/* The same reading. */
		same = ja_bytes_equal(slot->reading, strlen(slot->reading), reading, length);
		if (same)
			return slot;

		index = (index + 1U) & (user->slot_count - 1U);
	}
}

/*
 * Finds a reading's entry, making it if it is new; the oldest entry makes
 * room when the table is full.
 */
static int
user_insert(
	struct ja_user *user,
	const char *reading,
	size_t length,
	uint64_t stamp,
	struct ja_user_entry **entry)
{
	struct ja_user_entry *slot;

	/* An existing entry. */
	slot = user_slot(user, reading, length);
	if (slot->reading != NULL) {
		*entry = slot;
		return 0;
	}

	/* A full table forgets its oldest reading first. */
	if (user->entry_count >= JA_USER_ENTRIES_MAX) {
		user_evict_oldest(user);
		slot = user_slot(user, reading, length);
	}

	/* Copies the reading into the new entry. */
	slot->reading = malloc(length + 1U);
	if (slot->reading == NULL)
		return ENOMEM;

	memcpy(slot->reading, reading, length);
	slot->reading[length] = '\0';
	slot->candidate_count = 0;
	slot->stamp = stamp;
	user->entry_count++;

	/* Succeeded: the new entry. */
	*entry = slot;
	return 0;
}

/*
 * Adds a candidate to an entry, first or last; a candidate it already has
 * is moved rather than repeated, and the last one falls off a full entry.
 */
static int
user_add_candidate(
	struct ja_user_entry *entry,
	const char *candidate,
	size_t length,
	bool to_front)
{
	char *copy;
	size_t i;
	size_t found;
	bool same;

	/* Looks for the same candidate. */
	found = entry->candidate_count;
	for (i = 0; i < entry->candidate_count; i++) {
		same = ja_bytes_equal(entry->candidates[i], strlen(entry->candidates[i]), candidate, length);
		if (same) {
			found = i;
			break;
		}
	}

	/* A candidate read from the file again adds nothing. */
	if (found < entry->candidate_count && !to_front)
		return 0;

	/* A known candidate is taken out, to be put first. */
	if (found < entry->candidate_count) {
		copy = entry->candidates[found];
		memmove(&entry->candidates[found], &entry->candidates[found + 1U],
			(entry->candidate_count - found - 1U) * sizeof(entry->candidates[0]));
		entry->candidate_count--;
	} else {
		copy = malloc(length + 1U);
		if (copy == NULL)
			return ENOMEM;

		memcpy(copy, candidate, length);
		copy[length] = '\0';
	}

	/* A full entry drops its oldest candidate. */
	if (entry->candidate_count >= JA_USER_CANDIDATES_MAX) {
		if (!to_front) {
			free(copy);
			return 0;
		}

		free(entry->candidates[entry->candidate_count - 1U]);
		entry->candidate_count--;
	}

	/* Puts the candidate first or last. */
	if (to_front) {
		memmove(&entry->candidates[1], &entry->candidates[0], entry->candidate_count * sizeof(entry->candidates[0]));
		entry->candidates[0] = copy;
	} else {
		entry->candidates[entry->candidate_count] = copy;
	}

	/* Succeeded: the entry holds the candidate. */
	entry->candidate_count++;
	return 0;
}

/*
 * Forgets the reading used longest ago, and rebuilds the table so that
 * no other reading is cut off from its slot.
 */
static void
user_evict_oldest(
	struct ja_user *user)
{
	struct ja_user_entry *old_slots;
	struct ja_user_entry *slot;
	size_t oldest;
	size_t i;

	/* Finds the oldest entry. */
	oldest = user->slot_count;
	for (i = 0; i < user->slot_count; i++) {
		if (user->slots[i].reading == NULL)
			continue;

		/* An older stamp than the one found so far. */
		if (oldest == user->slot_count || user->slots[i].stamp < user->slots[oldest].stamp)
			oldest = i;
	}

	/* Nothing to forget. */
	if (oldest == user->slot_count)
		return;

	user_free_entry(&user->slots[oldest]);
	user->entry_count--;

	/* Moves the other entries into a fresh table of the same size. */
	old_slots = user->slots;
	user->slots = calloc(user->slot_count, sizeof(user->slots[0]));
	if (user->slots == NULL) {
		user->slots = old_slots;
		return;
	}

	for (i = 0; i < user->slot_count; i++) {
		if (old_slots[i].reading == NULL)
			continue;

		/* Each entry takes the slot its reading now hashes to. */
		slot = user_slot(user, old_slots[i].reading, strlen(old_slots[i].reading));
		*slot = old_slots[i];
	}

	free(old_slots);
}

/*
 * Frees an entry's strings and empties its slot.
 */
static void
user_free_entry(
	struct ja_user_entry *entry)
{
	size_t i;

	/* The candidates, then the reading. */
	for (i = 0; i < entry->candidate_count; i++)
		free(entry->candidates[i]);

	free(entry->reading);
	memset(entry, 0, sizeof(*entry));
}

/*
 * Tells whether a text can be a reading or a candidate in the file: not
 * empty, not too long, and without line separators or control characters
 * (a tab is allowed only in a reading, where it separates a left word).
 */
static bool
user_is_storable(
	const char *text,
	size_t length,
	bool allow_tab)
{
	unsigned char byte;
	size_t i;

	/* An empty text, or one longer than a candidate. */
	if (length == 0U || length >= IME_CANDIDATE_MAX)
		return false;

	/* Refuses line separators and ASCII control characters. */
	for (i = 0; i < length; i++) {
		byte = (unsigned char)text[i];
		if (byte == '/' || byte == ';' || byte == ' ' || byte == 0x7fU)
			return false;

		if (byte < 0x20U && (!allow_tab || byte != '\t'))
			return false;
	}

	/* The text can be written as it is. */
	return true;
}

/*
 * Tells whether a candidate read from the file can be kept: not empty, not
 * too long, and without control characters.  An annotation after a
 * semicolon and spaces, which a file written by hand or by another SKK
 * program may hold, are kept as they are, and are written back.
 */
static bool
user_is_readable(
	const char *text,
	size_t length)
{
	unsigned char byte;
	size_t i;

	/* An empty text, or one longer than a candidate. */
	if (length == 0U || length >= IME_CANDIDATE_MAX)
		return false;

	/* Refuses ASCII control characters. */
	for (i = 0; i < length; i++) {
		byte = (unsigned char)text[i];
		if (byte < 0x20U || byte == 0x7fU)
			return false;
	}

	/* The candidate can be written back as it is. */
	return true;
}

/*
 * Hashes a reading (FNV-1a).
 */
static uint32_t
user_hash(
	const char *text,
	size_t length)
{
	uint32_t hash;
	size_t i;

	/* Folds in each byte. */
	hash = USER_HASH_BASIS;
	for (i = 0; i < length; i++) {
		hash ^= (unsigned char)text[i];
		hash *= USER_HASH_PRIME;
	}

	/* The reading's hash. */
	return hash;
}

/*
 * Orders entries newest first, for qsort.
 */
static int
user_compare_stamps(
	const void *left,
	const void *right)
{
	const struct ja_user_entry *const *left_entry;
	const struct ja_user_entry *const *right_entry;

	left_entry = left;
	right_entry = right;

	/* The newer entry goes first. */
	if ((*left_entry)->stamp > (*right_entry)->stamp)
		return -1;

	if ((*left_entry)->stamp < (*right_entry)->stamp)
		return 1;

	/* Two entries of one stamp keep either order. */
	return 0;
}

/*
 * Writes all of some bytes, going on after a short write.
 */
static int
user_write_all(
	int descriptor,
	const char *bytes,
	size_t length)
{
	ssize_t count;
	size_t done;

	/* Writes until every byte is out. */
	done = 0;
	while (done < length) {
		count = write(descriptor, bytes + done, length - done);
		if (count < 0) {
			if (errno == EINTR)
				continue;

			return errno;
		}

		done += (size_t)count;
	}

	/* Succeeded: every byte written. */
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Finds, reads, writes and removes the files of the configuration's volume,
 * and runs the steps bootloader/common/boot-choice.c decides on.
 *
 * FAT as firmware writes it may show a name in capitals only, and the kernel
 * compares names byte for byte while refusing two names that differ in the
 * case alone.  So a file is always looked for without regard to case and used
 * under the name the directory holds; only a file that is not there is made,
 * under its lower case name.
 *
 * A write is made durable and is read back before it counts.  It goes into the
 * file itself, except the one of zedbsd.bak: that file is written under a
 * second name first and takes its own by a rename, so that a write that does
 * not finish leaves the backup of before.  zedbsd.cfg and zedtry.ok need no
 * such care, since the mark and the trial say when they are whole.
 */

#include "confirm.h"

#include "bootloader/common/boot-files.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <syslog.h>
#include <unistd.h>

/* Room for the name of one of the volume's files as the directory holds it. */
#define CONFIRM_NAME_SIZE 32U

/* The name the backup is written under before it takes its own; the loader reads no such file. */
#define CONFIRM_BACKUP_NEW "zedbak.tmp"

/* The serial the parsers want the form of; which one does not matter here. */
#define CONFIRM_VOLUME_UUID "0000-0000"

/* The largest unusable configuration that is kept. */
#define CONFIRM_BROKEN_MAX 65536U

/* The most bytes read of a file: one more than the largest that is read whole. */
#define CONFIRM_READ_SIZE (CONFIRM_BROKEN_MAX + 1U)

/*
 * The bytes of the file read last.  One thread uses it, and it holds nothing
 * between two calls.
 */
static unsigned char read_buffer[CONFIRM_READ_SIZE];

static int name_find(int directory, const char *wanted, char *name, size_t size);
static enum zbl_boot_file_state file_read(int directory, const char *wanted, size_t limit, size_t *size, int *directory_error);
static enum zbl_boot_file_state config_read(int directory, const char *wanted, struct zbl_config *config, int *directory_error);
static enum zbl_boot_file_state mark_read(int directory, uint64_t *hash, int *directory_error);
static int file_write(int directory, const char *wanted, const void *bytes, size_t size);
static int file_replace(int directory, const char *wanted, const char *second, const void *bytes, size_t size);
static int bytes_write(int descriptor, const void *bytes, size_t size);
static int file_remove(int directory, const char *wanted);
static int directory_sync(int directory);
static void broken_keep(struct confirm_volume *volume);
static const char *broken_copy(int directory);
static const char *broken_room(int directory, uint64_t size);
static uint64_t cluster_rounded(uint64_t bytes, uint64_t cluster);
static int lock_take(const struct confirm_volume *volume);
static void lock_give(const struct confirm_volume *volume);
static const char *step_name(enum zbl_boot_confirm_step step);
static void unreadable_log(const struct zbl_boot_files *files, int error);
static int reached_now(void *context);
static uint64_t little_endian(const unsigned char *bytes);

/*
 * Reads the four files and compares them.
 *
 * Every member of the state is set.  A directory that cannot be read leaves
 * all four files UNREADABLE and its error is returned; a single file that
 * cannot be read is only reported by its state.
 */
int
confirm_state_read(
	struct confirm_volume *volume,
	struct confirm_state *state)
{
	uint64_t mark_hash;
	int directory_error;
	int difference;

	/* Starts from nothing read. */
	memset(state, 0, sizeof(*state));
	mark_hash = 0;
	directory_error = 0;

	/* Reads the four files. */
	state->files.zedbsd = config_read(volume->directory, ZBL_BOOT_NAME_ZEDBSD, &state->zedbsd, &directory_error);
	state->files.backup = config_read(volume->directory, ZBL_BOOT_NAME_BACKUP, &state->backup, &directory_error);
	state->files.trial = config_read(volume->directory, ZBL_BOOT_NAME_TRIAL, &state->trial, &directory_error);
	state->files.mark = mark_read(volume->directory, &mark_hash, &directory_error);

	/* Without the directory nothing about any file is known. */
	if (directory_error != 0) {
		state->files.zedbsd = ZBL_BOOT_FILE_UNREADABLE;
		state->files.backup = ZBL_BOOT_FILE_UNREADABLE;
		state->files.trial = ZBL_BOOT_FILE_UNREADABLE;
		state->files.mark = ZBL_BOOT_FILE_UNREADABLE;
		return directory_error;
	}

	/* Names the trial's bytes by their hash. */
	if (state->files.trial == ZBL_BOOT_FILE_GOOD || state->files.trial == ZBL_BOOT_FILE_REJECTED)
		state->trial_hash = zbl_boot_hash(state->trial.text, state->trial.size);

	/* Whether the mark confirms the trial. */
	if (state->files.mark == ZBL_BOOT_FILE_GOOD && state->files.trial == ZBL_BOOT_FILE_GOOD && mark_hash == state->trial_hash)
		state->files.mark_names_trial = 1;

	/* Whether the usual file holds the trial's bytes. */
	if (state->files.zedbsd == ZBL_BOOT_FILE_GOOD && state->files.trial == ZBL_BOOT_FILE_GOOD && state->zedbsd.size == state->trial.size) {
		difference = memcmp(state->zedbsd.text, state->trial.text, state->trial.size);
		if (difference == 0)
			state->files.zedbsd_is_trial = 1;
	}

	/* Whether the backup holds the usual file's bytes. */
	if (state->files.backup == ZBL_BOOT_FILE_GOOD && state->files.zedbsd == ZBL_BOOT_FILE_GOOD && state->backup.size == state->zedbsd.size) {
		difference = memcmp(state->backup.text, state->zedbsd.text, state->zedbsd.size);
		if (difference == 0)
			state->files.backup_is_zedbsd = 1;
	}

	/* Succeeded: the state describes the volume. */
	return 0;
}

/*
 * Performs one of the steps boot-choice.c asks for.
 *
 * Returns 0, or the error of the call that failed.  What the step left when it
 * fails is a state the next decision can carry on from.
 */
int
confirm_step(
	struct confirm_volume *volume,
	const struct confirm_state *state,
	enum zbl_boot_confirm_step step)
{
	char mark[ZBL_BOOT_MARK_LENGTH];
	int error;

	/* Does the one change the step stands for. */
	switch (step) {
	case ZBL_BOOT_CONFIRM_COPY_BACKUP:
		error = file_replace(volume->directory, ZBL_BOOT_NAME_BACKUP, CONFIRM_BACKUP_NEW, state->zedbsd.text, state->zedbsd.size);
		break;
	case ZBL_BOOT_CONFIRM_WRITE_MARK:
		zbl_boot_mark_text(state->trial_hash, mark);
		error = file_write(volume->directory, ZBL_BOOT_NAME_MARK, mark, sizeof(mark));
		break;
	case ZBL_BOOT_CONFIRM_COPY_TRIAL:
		error = file_write(volume->directory, ZBL_BOOT_NAME_ZEDBSD, state->trial.text, state->trial.size);
		break;
	case ZBL_BOOT_CONFIRM_REMOVE_MARK:
		error = file_remove(volume->directory, ZBL_BOOT_NAME_MARK);
		break;
	case ZBL_BOOT_CONFIRM_REMOVE_TRIAL:
	case ZBL_BOOT_CONFIRM_DISCARD_TRIAL:
		error = file_remove(volume->directory, ZBL_BOOT_NAME_TRIAL);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Reports a step that did not finish. */
	if (error != 0)
		return error;

	/* Succeeded: the volume holds the change. */
	return 0;
}

/*
 * Carries the steps on until there is nothing left to do.
 *
 * The files are read again before every step, so a run that a power cut ended
 * is finished by the next.  The lock is held while steps are taken and not
 * while waiting for the login.  login_reached answers 1 once this start has
 * come to the login, 0 to be asked again after it has waited, and a negative
 * number when that cannot be told, which leaves what needs it undone.  end
 * says how it came out; an error returned means a step failed or the files
 * could not be read.
 */
int
confirm_run(
	struct confirm_volume *volume,
	int booted_trial,
	int (*login_reached)(void *context),
	void *context,
	enum confirm_end *end)
{
	static struct confirm_state state;
	enum zbl_boot_confirm_step step;
	enum zbl_boot_confirm_step last;
	int reached;
	int answer;
	int error;

	/* Nothing is done yet, and no step taken. */
	*end = CONFIRM_NOTHING;
	last = ZBL_BOOT_CONFIRM_DONE;
	reached = 0;

	/* Keeps another run from taking steps at the same time. */
	error = lock_take(volume);
	if (error != 0) {
		syslog(LOG_ERR, "cannot lock: %s", strerror(error));
		return error;
	}

	/* Reads the volume and takes the step it asks for, until none is left. */
	for (;;) {
		error = confirm_state_read(volume, &state);
		step = zbl_boot_confirm_next(&state.files, booted_trial, reached);
		if (step == ZBL_BOOT_CONFIRM_DONE)
			break;

		/* A file that matters cannot be read. */
		if (step == ZBL_BOOT_CONFIRM_STOP) {
			unreadable_log(&state.files, error);
			*end = CONFIRM_STOPPED;
			break;
		}

		/* The next step needs this start to have come to the login. */
		if (step == ZBL_BOOT_CONFIRM_WAIT) {
			lock_give(volume);
			do {
				answer = login_reached(context);
			} while (answer == 0);
			if (answer < 0) {
				*end = CONFIRM_WAITS;
				return 0;
			}

			/* Looks at the volume again, which may have changed meanwhile. */
			reached = 1;
			last = ZBL_BOOT_CONFIRM_DONE;
			error = lock_take(volume);
			if (error != 0) {
				syslog(LOG_ERR, "cannot lock: %s", strerror(error));
				return error;
			}

			continue;
		}

		/* A volume that takes a write without changing would go round for ever. */
		if (step == last) {
			syslog(LOG_ERR, "%s did not take effect", step_name(step));
			error = EIO;
			break;
		}

		/* The mark commits to replacing the usual file, so an unusable one is kept first. */
		if (step == ZBL_BOOT_CONFIRM_WRITE_MARK && state.files.zedbsd == ZBL_BOOT_FILE_REJECTED)
			broken_keep(volume);

		/* Takes the step, and stops at the first one that fails. */
		error = confirm_step(volume, &state, step);
		if (error != 0) {
			syslog(LOG_ERR, "%s failed: %s", step_name(step), strerror(error));
			break;
		}
		last = step;

		/* Notes what the step means for how the run ends. */
		if (step == ZBL_BOOT_CONFIRM_WRITE_MARK ||
		    step == ZBL_BOOT_CONFIRM_COPY_TRIAL ||
		    step == ZBL_BOOT_CONFIRM_REMOVE_TRIAL) {
			*end = CONFIRM_KEPT;
		} else if (step == ZBL_BOOT_CONFIRM_DISCARD_TRIAL) {
			*end = CONFIRM_DISCARDED;
		}
	}

	/* Lets another run in. */
	lock_give(volume);

	/* Reports a failed step or directory. */
	if (error != 0)
		return error;

	/* Succeeded: end says what came of it. */
	return 0;
}

/*
 * Makes the trial the usual configuration now, without waiting for the login.
 *
 * Nothing is changed unless there is a trial that is valid; trial says what was
 * found, and end how the steps came out.
 */
int
confirm_keep(
	struct confirm_volume *volume,
	enum confirm_end *end,
	enum zbl_boot_file_state *trial)
{
	static struct confirm_state state;
	int error;

	/* Nothing has been found or done yet. */
	*end = CONFIRM_NOTHING;
	*trial = ZBL_BOOT_FILE_ABSENT;

	/* Looks at what is there before changing anything. */
	error = lock_take(volume);
	if (error != 0)
		return error;

	error = confirm_state_read(volume, &state);

	lock_give(volume);

	*trial = state.files.trial;
	if (error != 0)
		return error;
	if (state.files.trial != ZBL_BOOT_FILE_GOOD)
		return 0;

	/* The person asking says the trial is good, so no login is waited for. */
	error = confirm_run(volume, 1, reached_now, NULL, end);
	if (error != 0)
		return error;

	/* Succeeded: end says what came of it. */
	return 0;
}

/*
 * Removes the trial and the mark, leaving the usual configuration.
 *
 * A mark that may confirm the trial means the usual file may be half written,
 * so it takes force, and then only a usual file that is valid is fallen back
 * to.  The mark is removed first, so that a cut leaves a trial that nothing
 * confirms.  state is left as read, for the caller to show the usual file.
 */
int
confirm_drop(
	struct confirm_volume *volume,
	int force,
	struct confirm_state *state,
	enum confirm_drop_end *end)
{
	struct zbl_boot_choice choice;
	int error;

	/* Nothing has been dropped yet. */
	*end = CONFIRM_DROP_NONE;

	/* Takes the lock and looks at the volume. */
	error = lock_take(volume);
	if (error != 0)
		return error;

	error = confirm_state_read(volume, state);
	if (error != 0) {
		lock_give(volume);
		return error;
	}

	/* The loader refuses a new save exactly when removing the mark could lose a confirmation. */
	zbl_boot_choose(&state->files, &choice);
	if (state->files.trial == ZBL_BOOT_FILE_ABSENT && state->files.mark == ZBL_BOOT_FILE_ABSENT) {
		/* There is nothing to drop. */
		*end = CONFIRM_DROP_NONE;
	} else if (choice.save_refused != 0 && force == 0) {
		*end = CONFIRM_DROP_REFUSED;
	} else if (choice.save_refused != 0 && state->files.zedbsd != ZBL_BOOT_FILE_GOOD) {
		*end = CONFIRM_DROP_BROKEN;
	} else {
		*end = CONFIRM_DROPPED;
		if (state->files.mark != ZBL_BOOT_FILE_ABSENT)
			error = confirm_step(volume, state, ZBL_BOOT_CONFIRM_REMOVE_MARK);
		if (error == 0 && state->files.trial != ZBL_BOOT_FILE_ABSENT)
			error = confirm_step(volume, state, ZBL_BOOT_CONFIRM_REMOVE_TRIAL);
	}

	/* Lets another run in. */
	lock_give(volume);

	/* Reports a removal that failed. */
	if (error != 0)
		return error;

	/* Succeeded: end says what came of it. */
	return 0;
}

/*
 * Tells from the trial variable whether this start used the trial.
 *
 * error is what reading the variable came to: 0 with size bytes in value,
 * ENOENT when there is none, ERANGE when it is longer than value.  Any other
 * error, or a trial that cannot be read, leaves it unknown.
 */
enum confirm_trial
confirm_trial_booted(
	const struct confirm_state *state,
	int error,
	const void *value,
	size_t size)
{
	uint64_t hash;

	/* A trial that cannot be read has no bytes to compare. */
	if (state->files.trial == ZBL_BOOT_FILE_UNREADABLE)
		return CONFIRM_TRIAL_UNKNOWN;

	/* A firmware that keeps no variable leaves the question open. */
	if (error != 0 && error != ENOENT && error != ERANGE)
		return CONFIRM_TRIAL_UNKNOWN;

	/* Without a trial or a whole variable, this start did not use one. */
	if (error != 0 || size != ZBL_BOOT_TRY_SIZE || state->files.trial == ZBL_BOOT_FILE_ABSENT)
		return CONFIRM_TRIAL_NO;

	/* The variable names the trial by its hash. */
	hash = little_endian(value);
	if (hash != state->trial_hash)
		return CONFIRM_TRIAL_NO;

	/* Succeeded: this start used the trial. */
	return CONFIRM_TRIAL_YES;
}

/*
 * Reports whether the trial variable names bytes this volume does not hold,
 * which suggests the loader read another volume than the one looked at here.
 */
int
confirm_trial_elsewhere(
	const struct confirm_state *state,
	int error,
	const void *value,
	size_t size)
{
	uint64_t hash;
	uint64_t usual_hash;

	/* No variable, or one that could not be read, says nothing. */
	if (error != 0 && error != ERANGE)
		return 0;

	/* A trial that cannot be read may well be the one named. */
	if (state->files.trial == ZBL_BOOT_FILE_UNREADABLE)
		return 0;

	/* A variable of another size names nothing here. */
	if (error != 0 || size != ZBL_BOOT_TRY_SIZE)
		return 1;

	/* With a trial on the volume, the variable must name it. */
	hash = little_endian(value);
	if (state->files.trial != ZBL_BOOT_FILE_ABSENT) {
		if (hash != state->trial_hash)
			return 1;

		return 0;
	}

	/* Without one, the trial may have become the usual file, which names it still. */
	if (state->files.zedbsd == ZBL_BOOT_FILE_UNREADABLE)
		return 0;
	if (state->files.zedbsd == ZBL_BOOT_FILE_ABSENT)
		return 1;
	usual_hash = zbl_boot_hash(state->zedbsd.text, state->zedbsd.size);
	if (hash != usual_hash)
		return 1;

	/* The variable names what the volume holds. */
	return 0;
}

/*
 * Takes the lock the steps are serialized by, waiting for another holder.
 */
int
confirm_lock(
	const struct confirm_volume *volume)
{
	int error;

	/* Waits for whoever takes steps now. */
	error = lock_take(volume);
	if (error != 0)
		return error;

	/* Succeeded: nothing else changes the files until the lock is given back. */
	return 0;
}

/*
 * Gives back the lock confirm_lock took.
 */
void
confirm_unlock(
	const struct confirm_volume *volume)
{
	/* Lets another run take steps. */
	lock_give(volume);
}

/*
 * Finds the name the directory holds for one of the files, without regard to
 * case.  Returns ENOENT with the lower case name when it is not there.
 */
static int
name_find(
	int directory,
	const char *wanted,
	char *name,
	size_t size)
{
	DIR *stream;
	struct dirent *entry;
	int descriptor;
	int found;
	int difference;
	int error;

	/* A descriptor of its own, since reading the entries moves it. */
	descriptor = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	stream = fdopendir(descriptor);
	if (stream == NULL) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* Looks through the entries for the name in any case. */
	found = 0;
	error = 0;
	for (;;) {
		errno = 0;
		entry = readdir(stream);
		if (entry == NULL) {
			error = errno;
			break;
		}
		difference = strcasecmp(entry->d_name, wanted);
		if (difference == 0) {
			(void)snprintf(name, size, "%s", entry->d_name);
			found = 1;
			break;
		}
	}
	(void)closedir(stream);

	/* A directory read that failed leaves the answer unknown. */
	if (error != 0)
		return error;

	/* A file that is not there is made under its lower case name. */
	if (found == 0) {
		(void)snprintf(name, size, "%s", wanted);
		return ENOENT;
	}

	/* Succeeded: name is the one the directory holds. */
	return 0;
}

/*
 * Reads one file into read_buffer.  GOOD means read whole, with the size in
 * size; REJECTED means longer than limit, which is at most
 * CONFIRM_BROKEN_MAX, or not a file.
 */
static enum zbl_boot_file_state
file_read(
	int directory,
	const char *wanted,
	size_t limit,
	size_t *size,
	int *directory_error)
{
	char name[CONFIRM_NAME_SIZE];
	struct stat information;
	ssize_t got;
	size_t used;
	int descriptor;
	int status;
	int is_directory;
	int error;

	/* Finds the file under the name the directory holds. */
	*size = 0;
	error = name_find(directory, wanted, name, sizeof(name));
	if (error == ENOENT)
		return ZBL_BOOT_FILE_ABSENT;
	if (error != 0) {
		*directory_error = error;
		return ZBL_BOOT_FILE_UNREADABLE;
	}

	/* Opens it for reading. */
	descriptor = openat(directory, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (descriptor < 0) {
		if (errno == ENOENT)
			return ZBL_BOOT_FILE_ABSENT;
		return ZBL_BOOT_FILE_UNREADABLE;
	}

	/* A directory of that name is not a configuration, as the loader sees it. */
	status = fstat(descriptor, &information);
	if (status != 0) {
		(void)close(descriptor);
		return ZBL_BOOT_FILE_UNREADABLE;
	}
	is_directory = S_ISDIR(information.st_mode);
	if (is_directory) {
		(void)close(descriptor);
		return ZBL_BOOT_FILE_REJECTED;
	}

	/* Reads until the end of the file or one byte past the limit. */
	used = 0;
	while (used < limit + 1U) {
		got = read(descriptor, read_buffer + used, limit + 1U - used);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0) {
			(void)close(descriptor);
			return ZBL_BOOT_FILE_UNREADABLE;
		}
		if (got == 0)
			break;
		used += (size_t)got;
	}
	(void)close(descriptor);

	/* A file that fills the room is longer than wanted. */
	if (used > limit)
		return ZBL_BOOT_FILE_REJECTED;

	/* Succeeded: read_buffer holds the whole file. */
	*size = used;
	return ZBL_BOOT_FILE_GOOD;
}

/* Reads one configuration and judges it as the loader does. */
static enum zbl_boot_file_state
config_read(
	int directory,
	const char *wanted,
	struct zbl_config *config,
	int *directory_error)
{
	static struct zbl_config_workspace workspace;
	struct zbl_config_report report;
	enum zbl_boot_file_state state;
	enum zbl_config_result loaded;
	size_t size;
	int usable;

	/* Reads the bytes. */
	state = file_read(directory, wanted, ZBL_KERN_CONFIG_FILE_MAX, &size, directory_error);
	if (state != ZBL_BOOT_FILE_GOOD)
		return state;

	/* Keeps them for the steps that copy them. */
	loaded = zbl_config_load(config, read_buffer, size);
	if (loaded != ZBL_CONFIG_OK)
		return ZBL_BOOT_FILE_REJECTED;

	/* Valid means the loader's parsers take the form it boots. */
	usable = zbl_config_check(config->text, config->size, ZBL_CONFIG_FOR_BOOT, CONFIRM_VOLUME_UUID, &workspace, &report);
	if (!usable)
		return ZBL_BOOT_FILE_REJECTED;

	/* Succeeded: config holds a valid configuration. */
	return ZBL_BOOT_FILE_GOOD;
}

/* Reads the mark and the hash it names. */
static enum zbl_boot_file_state
mark_read(
	int directory,
	uint64_t *hash,
	int *directory_error)
{
	enum zbl_boot_file_state state;
	size_t size;
	int parsed;

	/* Reads the bytes. */
	state = file_read(directory, ZBL_BOOT_NAME_MARK, ZBL_KERN_CONFIG_FILE_MAX, &size, directory_error);
	if (state != ZBL_BOOT_FILE_GOOD)
		return state;

	/* A torn mark is told apart by its form. */
	parsed = zbl_boot_mark_parse(read_buffer, size, hash);
	if (!parsed)
		return ZBL_BOOT_FILE_REJECTED;

	/* Succeeded: hash is what the mark names. */
	return ZBL_BOOT_FILE_GOOD;
}

/*
 * Writes a file in place, makes it durable and reads it back.  The bytes must
 * not be in read_buffer.
 */
static int
file_write(
	int directory,
	const char *wanted,
	const void *bytes,
	size_t size)
{
	char name[CONFIRM_NAME_SIZE];
	enum zbl_boot_file_state written_state;
	size_t written_size;
	int directory_error;
	int descriptor;
	int status;
	int difference;
	int error;

	/* Writes into the file the directory holds, or a new one. */
	error = name_find(directory, wanted, name, sizeof(name));
	if (error != 0 && error != ENOENT)
		return error;
	descriptor = openat(directory, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (descriptor < 0)
		return errno;

	/* Sends every byte to the medium before closing. */
	error = bytes_write(descriptor, bytes, size);
	if (error == 0) {
		status = fsync(descriptor);
		if (status != 0)
			error = errno;
	}
	status = close(descriptor);
	if (status != 0 && error == 0)
		error = errno;
	if (error != 0)
		return error;

	/* Reads it back, since a write that reported success may not have happened. */
	directory_error = 0;
	written_state = file_read(directory, wanted, size, &written_size, &directory_error);
	if (written_state != ZBL_BOOT_FILE_GOOD || written_size != size)
		return EIO;
	difference = memcmp(read_buffer, bytes, size);
	if (difference != 0)
		return EIO;

	/* Makes the entry durable too. */
	error = directory_sync(directory);
	if (error != 0)
		return error;

	/* Succeeded: the volume holds the bytes. */
	return 0;
}

/*
 * Replaces a file so that a failure or a power cut leaves the old one whole:
 * the bytes are written under a second name, which then takes the file's name
 * in one change of its directory entry.  The bytes must not be in read_buffer.
 */
static int
file_replace(
	int directory,
	const char *wanted,
	const char *second,
	const void *bytes,
	size_t size)
{
	char name[CONFIRM_NAME_SIZE];
	char second_name[CONFIRM_NAME_SIZE];
	int status;
	int error;

	/* Writes and reads back the second file, over one an earlier run may have left. */
	error = file_write(directory, second, bytes, size);
	if (error != 0) {
		(void)file_remove(directory, second);
		return error;
	}

	/* Takes both names as the directory holds them; the file may not be there yet. */
	error = name_find(directory, second, second_name, sizeof(second_name));
	if (error == 0) {
		error = name_find(directory, wanted, name, sizeof(name));
		if (error == ENOENT)
			error = 0;
	}
	if (error != 0) {
		(void)file_remove(directory, second);
		return error;
	}

	/* Gives the second file the name of the file. */
	status = renameat(directory, second_name, directory, name);
	if (status != 0) {
		error = errno;
		(void)file_remove(directory, second);
		return error;
	}

	/* Makes the new name durable. */
	error = directory_sync(directory);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the bytes. */
	return 0;
}

/* Writes all the bytes, in as many writes as it takes. */
static int
bytes_write(
	int descriptor,
	const void *bytes,
	size_t size)
{
	const unsigned char *from;
	size_t done;
	ssize_t written;

	/* Writes what is left until nothing is. */
	from = bytes;
	done = 0;
	while (done < size) {
		written = write(descriptor, from + done, size - done);
		if (written < 0 && errno == EINTR)
			continue;
		if (written < 0)
			return errno;
		if (written == 0)
			return EIO;
		done += (size_t)written;
	}

	/* Succeeded: every byte was taken. */
	return 0;
}

/* Removes a file, if it is there, and makes the removal durable. */
static int
file_remove(
	int directory,
	const char *wanted)
{
	char name[CONFIRM_NAME_SIZE];
	int status;
	int error;

	/* A file that is not there is removed already. */
	error = name_find(directory, wanted, name, sizeof(name));
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	status = unlinkat(directory, name, 0);
	if (status != 0 && errno != ENOENT)
		return errno;

	/* Makes the entry's removal durable. */
	error = directory_sync(directory);
	if (error != 0)
		return error;

	/* Succeeded: the file is gone. */
	return 0;
}

/* Syncs the directory; a volume that cannot sync one is let be. */
static int
directory_sync(
	int directory)
{
	int status;

	/* Asks for the entries to be made durable. */
	status = fsync(directory);
	if (status != 0 && errno != EINVAL && errno != EOPNOTSUPP)
		return errno;

	/* Succeeded: nothing more can be asked. */
	return 0;
}

/*
 * Keeps the usual file, which cannot be used, under another name.  A failure
 * is only logged, since it must not stop the confirmation.
 */
static void
broken_keep(
	struct confirm_volume *volume)
{
	const char *reason;

	/* Copies the file, and says why when it could not. */
	reason = broken_copy(volume->directory);
	if (reason != NULL) {
		syslog(LOG_WARNING, "the unusable %s could not be kept as %s: %s", ZBL_BOOT_NAME_ZEDBSD, ZBL_BOOT_NAME_BROKEN, reason);
		return;
	}

	/* Succeeded: a person can read what was replaced. */
	syslog(LOG_NOTICE, "the unusable %s was kept as %s", ZBL_BOOT_NAME_ZEDBSD, ZBL_BOOT_NAME_BROKEN);
}

/*
 * Copies the usual file to the name it is kept under, over an earlier copy.
 * Returns NULL, or why not; a copy that was begun is removed.
 */
static const char *
broken_copy(
	int directory)
{
	/* The bytes being written, apart from read_buffer, which the check of a write reads into. */
	static unsigned char kept[CONFIRM_BROKEN_MAX];
	char name[CONFIRM_NAME_SIZE];
	struct stat information;
	const char *reason;
	enum zbl_boot_file_state read_state;
	size_t size;
	int directory_error;
	int status;
	int error;

	/* Finds the usual file under the name the directory holds. */
	error = name_find(directory, ZBL_BOOT_NAME_ZEDBSD, name, sizeof(name));
	if (error != 0)
		return strerror(error);

	/* Only a file of a bounded size can be copied. */
	status = fstatat(directory, name, &information, AT_SYMLINK_NOFOLLOW);
	if (status != 0)
		return strerror(errno);
	if (!S_ISREG(information.st_mode))
		return "it is not a file";
	if ((uint64_t)information.st_size > CONFIRM_BROKEN_MAX)
		return "it is too large";

	/* Leaves room for what the confirmation writes next. */
	reason = broken_room(directory, (uint64_t)information.st_size);
	if (reason != NULL)
		return reason;

	/* Reads the bytes, and takes them out of the buffer the write reads back into. */
	directory_error = 0;
	read_state = file_read(directory, ZBL_BOOT_NAME_ZEDBSD, CONFIRM_BROKEN_MAX, &size, &directory_error);
	if (read_state != ZBL_BOOT_FILE_GOOD)
		return "it cannot be read";
	memcpy(kept, read_buffer, size);

	/* Writes the copy; a part of one is not left behind. */
	error = file_write(directory, ZBL_BOOT_NAME_BROKEN, kept, size);
	if (error != 0) {
		(void)file_remove(directory, ZBL_BOOT_NAME_BROKEN);
		return strerror(error);
	}

	/* Succeeded: the copy is durable. */
	return NULL;
}

/*
 * Reports whether a copy of size bytes leaves room for the mark and a new
 * usual file.  Returns NULL when it does, or why not.
 */
static const char *
broken_room(
	int directory,
	uint64_t size)
{
	char name[CONFIRM_NAME_SIZE];
	struct statvfs volume_room;
	struct stat information;
	uint64_t cluster;
	uint64_t free_bytes;
	uint64_t needed;
	uint64_t taken;
	int status;
	int error;

	/* Asks the volume for its cluster size and its free clusters. */
	status = fstatvfs(directory, &volume_room);
	if (status != 0)
		return strerror(errno);
	cluster = volume_room.f_frsize;
	if (cluster == 0U)
		return "the volume does not say its cluster size";
	free_bytes = (uint64_t)volume_room.f_bavail * cluster;

	/* An earlier copy gives its room back when it is written over. */
	error = name_find(directory, ZBL_BOOT_NAME_BROKEN, name, sizeof(name));
	if (error == 0) {
		status = fstatat(directory, name, &information, AT_SYMLINK_NOFOLLOW);
		if (status == 0 && S_ISREG(information.st_mode)) {
			taken = cluster_rounded((uint64_t)information.st_size, cluster);
			free_bytes += taken;
		}
	}

	/* The copy, the mark and the new usual file, each in whole clusters. */
	needed = cluster_rounded(size, cluster);
	taken = cluster_rounded(ZBL_KERN_CONFIG_FILE_MAX, cluster);
	needed += 2U * taken;
	if (free_bytes < needed)
		return "there is too little room";

	/* Succeeded: the copy can be made. */
	return NULL;
}

/* The bytes a file of this size takes in clusters of the given size. */
static uint64_t
cluster_rounded(
	uint64_t bytes,
	uint64_t cluster)
{
	uint64_t clusters;
	uint64_t rounded;

	/* A part of a cluster takes all of it. */
	clusters = (bytes + cluster - 1U) / cluster;
	rounded = clusters * cluster;

	/* The space the file occupies. */
	return rounded;
}

/* Waits for the lock the steps are serialized by. */
static int
lock_take(
	const struct confirm_volume *volume)
{
	struct flock lock;
	int status;

	/* Without a lock file there is nothing to take. */
	if (volume->lock < 0)
		return 0;

	/* Locks the whole file, waiting for another holder. */
	memset(&lock, 0, sizeof(lock));
	lock.l_type = F_WRLCK;
	lock.l_whence = SEEK_SET;
	do {
		status = fcntl(volume->lock, F_SETLKW, &lock);
	} while (status != 0 && errno == EINTR);
	if (status != 0)
		return errno;

	/* Succeeded: this run alone takes steps. */
	return 0;
}

/* Gives the lock back. */
static void
lock_give(
	const struct confirm_volume *volume)
{
	struct flock lock;

	/* Without a lock file there is nothing to give. */
	if (volume->lock < 0)
		return;

	memset(&lock, 0, sizeof(lock));
	lock.l_type = F_UNLCK;
	lock.l_whence = SEEK_SET;
	(void)fcntl(volume->lock, F_SETLK, &lock);
}

/* Names a step in a message. */
static const char *
step_name(
	enum zbl_boot_confirm_step step)
{
	/* Names each step by what it changes. */
	switch (step) {
	case ZBL_BOOT_CONFIRM_COPY_BACKUP:
		return "copy-backup";
	case ZBL_BOOT_CONFIRM_WRITE_MARK:
		return "write-mark";
	case ZBL_BOOT_CONFIRM_COPY_TRIAL:
		return "copy-trial";
	case ZBL_BOOT_CONFIRM_REMOVE_MARK:
		return "remove-mark";
	case ZBL_BOOT_CONFIRM_REMOVE_TRIAL:
		return "remove-trial";
	case ZBL_BOOT_CONFIRM_DISCARD_TRIAL:
		return "discard-trial";
	default:
		return "step";
	}
}

/* Writes which files cannot be read, so that a person can look at the volume. */
static void
unreadable_log(
	const struct zbl_boot_files *files,
	int error)
{
	/* A directory that cannot be read hides all of them. */
	if (error != 0)
		syslog(LOG_ERR, "cannot read the boot volume: %s", strerror(error));

	if (files->zedbsd == ZBL_BOOT_FILE_UNREADABLE)
		syslog(LOG_ERR, "cannot read %s", ZBL_BOOT_NAME_ZEDBSD);
	if (files->backup == ZBL_BOOT_FILE_UNREADABLE)
		syslog(LOG_ERR, "cannot read %s", ZBL_BOOT_NAME_BACKUP);
	if (files->trial == ZBL_BOOT_FILE_UNREADABLE)
		syslog(LOG_ERR, "cannot read %s", ZBL_BOOT_NAME_TRIAL);
	if (files->mark == ZBL_BOOT_FILE_UNREADABLE)
		syslog(LOG_ERR, "cannot read %s", ZBL_BOOT_NAME_MARK);
}

/* Answers at once that the login is reached, for a person who says so. */
static int
reached_now(
	void *context)
{
	(void)context;
	return 1;
}

/* The number in eight bytes, the lowest first. */
static uint64_t
little_endian(
	const unsigned char *bytes)
{
	uint64_t number;
	unsigned index;

	/* Gathers the bytes from the highest down. */
	number = 0;
	for (index = 0; index < ZBL_BOOT_TRY_SIZE; index++)
		number |= (uint64_t)bytes[index] << (index * 8U);

	/* The number the bytes spell. */
	return number;
}

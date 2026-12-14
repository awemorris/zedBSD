/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The core of the mail delivery helper.
 *
 * deliver_format makes the form a message takes in a mailbox (XCU mailx,
 * OUTPUT FILES: a From line, the message with the lines that start with
 * "From " quoted, and an empty line).  deliver_one appends such a form to a
 * mailbox file that a caller who is not the mailbox's owner may have
 * prepared.  The directory of mailboxes is writable by everybody, so the
 * helper, which runs as root, must not follow, open, change or extend
 * anything that another user could have put in the place of a mailbox.
 *
 * What a mailbox may be, and why:
 *
 *  - A regular file, never a link, a directory, a FIFO or a device: a link
 *    would make the helper write where the link points, and a FIFO or a
 *    device could stop it.  The kind is read before the file is opened,
 *    without following a link, so that nothing but a regular file is opened.
 *  - Owned by the recipient with mode exactly 0600: a file another user
 *    owns, or one the recipient could not keep to themself, is not a
 *    mailbox the recipient made.  The mode is never repaired, because
 *    repairing it would turn a file somebody else chose into a mailbox.
 *  - Linked once: a second name for the file lets its owner change or keep
 *    the file after the check.  Delivery is refused while there is one.
 *  - A file of root's that is empty with mode 0600 is the form the helper
 *    itself leaves when it created a mailbox and stopped before giving it to
 *    the recipient.  Nobody else can hold it open, and nothing in it can be
 *    read, so the helper completes the hand-over.
 *
 * The file is locked before it is written, and what was checked is checked
 * again under the lock, because the mail reader replaces a mailbox by
 * writing a new file over its name and removes an emptied one.
 */

#include "userland/base/mail-deliver/deliver.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* How long to wait between two tries for the lock of a mailbox, in nanoseconds. */
#define LOCK_PAUSE_NSEC 100000000L

/* The names of the days and the months of a From line, which a locale must not change. */
static const char *const day_names[7] = {
	"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};

static const char *const month_names[12] = {
	"Jan", "Feb", "Mar", "Apr", "May", "Jun",
	"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/*
 * Where the form of a message is put as it is made.
 *
 * With no buffer the sink only counts, which is how the size of the form is
 * found before a buffer of that size is made.
 */
struct format_sink {
	char *out;
	size_t used;
};

/*
 * What a mailbox that already exists looks like.
 *
 * It is the answer of mailbox_shape, which says whether the file may be
 * delivered to and, if so, whether the file is still to be handed over.
 */
enum mailbox_shape {
	SHAPE_UNSAFE,
	SHAPE_OWNED,
	SHAPE_TAKEOVER
};

/*
 * How far one try of a delivery got.
 *
 * Each step of a try answers with one of them: go on with the next step,
 * start the whole delivery again because the mailbox changed, or stop with
 * the outcome the step recorded.
 */
enum step_result {
	STEP_CONTINUE,
	STEP_RETRY,
	STEP_DONE
};

/*
 * One try to deliver one message to one mailbox.
 *
 * It lives in deliver_one's call.  The descriptor is the mailbox once it is
 * open, and before is what the name looked like when it was checked, which
 * the open file must still match.
 */
struct delivery {
	int directory;
	const char *name;
	uid_t uid;
	gid_t gid;
	const char *text;
	size_t length;
	int descriptor;
	int exists;
	struct stat before;
};

static void sink_add(struct format_sink *sink, const char *data, size_t length);
static int ascii_lower(int letter);
static int line_has_name(const char *line, size_t length, const char *name);
static void format_pass(const char *sender, time_t when, const char *message, size_t length, struct format_sink *sink);
static enum mailbox_shape mailbox_shape(const struct stat *info, uid_t uid);
static int write_all(int descriptor, const char *data, size_t length);
static enum step_result step_inspect(struct delivery *delivery, enum deliver_error *outcome);
static enum step_result step_create(struct delivery *delivery, enum deliver_error *outcome);
static enum step_result step_open(struct delivery *delivery, enum deliver_error *outcome);
static enum step_result step_blocking(struct delivery *delivery, enum deliver_error *outcome);
static enum step_result step_lock(struct delivery *delivery, enum deliver_error *outcome);
static enum step_result step_verify(struct delivery *delivery, struct stat *locked, enum deliver_error *outcome);
static enum step_result step_append(struct delivery *delivery, off_t size, enum deliver_error *outcome);
static enum step_result run_steps(struct delivery *delivery, enum deliver_error *outcome);

/*
 * Formats one message for appending to a mailbox.
 *
 * The From line carries the sender and the time in UTC, never the local time
 * of the caller's environment.  Every line of the message that starts with
 * "From " gets a ">" in front.  The Status and X-Status header fields, and
 * the lines that continue them, are left out so that a message cannot arrive
 * already marked as read.  The form ends with an empty line.  Returns the
 * number of bytes the form takes; the buffer is written only when it is
 * given and large enough, and then without a terminating NUL.
 */
size_t
deliver_format(
	const char *sender,
	time_t when,
	const char *message,
	size_t length,
	char *out,
	size_t capacity)
{
	struct format_sink counter;
	struct format_sink writer;

	/* Counts the bytes the form takes. */
	counter.out = NULL;
	counter.used = 0;
	format_pass(sender, when, message, length, &counter);

	/* Declines to write into a missing buffer. */
	if (out == NULL)
		return counter.used;

	/* Declines to write into a buffer too small for the form. */
	if (capacity < counter.used)
		return counter.used;

	/* Writes the form into the buffer. */
	writer.out = out;
	writer.used = 0;
	format_pass(sender, when, message, length, &writer);

	/* Reports how many bytes were written. */
	return writer.used;
}

/*
 * Appends one formatted message to the mailbox name in directory.
 *
 * The delivery starts over when the mailbox is found changed under it, up to
 * DELIVER_RETRY_MAX times.  The message is never half written: a failed
 * write is cut back to the size the mailbox had.  Nothing is allocated, so
 * that a delivery cannot fail for lack of memory half way.
 */
enum deliver_error
deliver_one(
	int directory,
	const char *name,
	uid_t uid,
	gid_t gid,
	const char *text,
	size_t length)
{
	struct delivery delivery;
	enum deliver_error outcome;
	enum step_result step;
	int restarts;
	int saved_errno;

	/* Describes the delivery for its steps. */
	delivery.directory = directory;
	delivery.name = name;
	delivery.uid = uid;
	delivery.gid = gid;
	delivery.text = text;
	delivery.length = length;

	/* Tries until the mailbox holds still or the tries run out. */
	restarts = 0;
	for (;;) {
		/* Starts a try with no mailbox open. */
		delivery.descriptor = -1;
		delivery.exists = 0;
		outcome = DELIVER_IO;

		/* Runs the steps of the try. */
		step = run_steps(&delivery, &outcome);

		/*
		 * Gives the mailbox back, without losing the errno that the
		 * step left for its caller.
		 */
		saved_errno = errno;
		if (delivery.descriptor >= 0)
			close(delivery.descriptor);

		/* Hands the errno of the step on. */
		errno = saved_errno;

		/* Reports the outcome a step reached. */
		if (step == STEP_DONE)
			return outcome;

		/* Gives up on a mailbox that keeps changing. */
		restarts++;
		if (restarts > DELIVER_RETRY_MAX) {
			errno = EAGAIN;
			return DELIVER_IO;
		}
	}
}

/*
 * Tells whether name is a login name this program will deliver to.
 *
 * A name is 1 to DELIVER_LOGIN_MAX letters, digits, dots, hyphens and
 * underscores, and does not start with a hyphen (an option) or a dot (a
 * hidden file, or the name of the directory itself).
 */
int
deliver_name_valid(
	const char *name)
{
	size_t length;
	size_t index;
	char letter;
	int allowed;

	/* Refuses an empty name. */
	length = strlen(name);
	if (length < 1)
		return 0;

	/* Refuses a name that is too long. */
	if (length > DELIVER_LOGIN_MAX)
		return 0;

	/* Refuses a name that would read as an option. */
	if (name[0] == '-')
		return 0;

	/* Refuses a name that would read as a hidden file. */
	if (name[0] == '.')
		return 0;

	/* Looks at each character of the name. */
	for (index = 0;
	     index < length;
	     index++) {
		letter = name[index];
		allowed = 0;
		if (letter >= 'a' && letter <= 'z')
			allowed = 1;
		else if (letter >= 'A' && letter <= 'Z')
			allowed = 1;
		else if (letter >= '0' && letter <= '9')
			allowed = 1;
		else if (letter == '.' || letter == '_' || letter == '-')
			allowed = 1;

		/* Refuses a name with a character outside the allowed set. */
		if (!allowed)
			return 0;
	}

	/* Succeeded: the name is one this program delivers to. */
	return 1;
}

/* Adds bytes to the form, or only counts them when the sink has no buffer. */
static void
sink_add(
	struct format_sink *sink,
	const char *data,
	size_t length)
{
	/* Copies the bytes when there is a buffer to copy them to. */
	if (sink->out != NULL && length > 0)
		memcpy(sink->out + sink->used, data, length);

	/* Counts the bytes either way. */
	sink->used += length;
}

/* Lowers an ASCII letter and leaves every other character alone, whatever the locale. */
static int
ascii_lower(
	int letter)
{
	/* Lowers a capital letter. */
	if (letter >= 'A' && letter <= 'Z')
		return letter - 'A' + 'a';

	/* Leaves any other character. */
	return letter;
}

/* Tells whether a line starts with a header field name (with its colon), without regard to case. */
static int
line_has_name(
	const char *line,
	size_t length,
	const char *name)
{
	size_t name_length;
	size_t index;
	int left;
	int right;

	/* A line shorter than the name cannot start with it. */
	name_length = strlen(name);
	if (length < name_length)
		return 0;

	/* Compares the name with the start of the line, letter by letter. */
	for (index = 0;
	     index < name_length;
	     index++) {
		left = ascii_lower((unsigned char)line[index]);
		right = ascii_lower((unsigned char)name[index]);
		if (left != right)
			return 0;
	}

	/* Succeeded: the line starts with the name. */
	return 1;
}

/*
 * Makes the form of a message into a sink.
 *
 * The header part of the message is everything before its first empty line;
 * the rest is the body.  The Status fields are dropped from the header part
 * only, so that a body line that happens to start with the same word stays.
 */
static void
format_pass(
	const char *sender,
	time_t when,
	const char *message,
	size_t length,
	struct format_sink *sink)
{
	struct tm broken;
	struct tm *fields;
	char date[128];
	const char *line;
	const char *newline;
	size_t position;
	size_t line_length;
	int terminated;
	int in_header;
	int dropping;
	int drop_line;
	int is_status;
	int is_x_status;
	int is_folded;
	int not_from;

	/* Breaks the time into UTC fields, or into the epoch when it cannot be. */
	memset(&broken, 0, sizeof(broken));
	fields = gmtime_r(&when, &broken);
	if (fields == NULL) {
		memset(&broken, 0, sizeof(broken));
		broken.tm_mday = 1;
		broken.tm_year = 70;
		broken.tm_wday = 4;
	}

	/* Clamps the day so that the name table is never overrun. */
	if (broken.tm_wday < 0 || broken.tm_wday > 6)
		broken.tm_wday = 0;

	/* Clamps the month so that the name table is never overrun. */
	if (broken.tm_mon < 0 || broken.tm_mon > 11)
		broken.tm_mon = 0;

	/* Writes the time the way the ctime function does, with names a locale cannot change. */
	snprintf(date, sizeof(date), "%3s %3s %2d %02d:%02d:%02d %d",
		 day_names[broken.tm_wday],
		 month_names[broken.tm_mon],
		 broken.tm_mday,
		 broken.tm_hour,
		 broken.tm_min,
		 broken.tm_sec,
		 broken.tm_year + 1900);

	/* Writes the From line that starts the message in the mailbox. */
	sink_add(sink, "From ", 5);
	sink_add(sink, sender, strlen(sender));
	sink_add(sink, " ", 1);
	sink_add(sink, date, strlen(date));
	sink_add(sink, "\n", 1);

	/* Copies the message line by line. */
	position = 0;
	in_header = 1;
	dropping = 0;
	while (position < length) {
		/* Takes the next line, which lacks its newline only at the end of the message. */
		line = message + position;
		newline = memchr(line, '\n', length - position);
		if (newline == NULL) {
			line_length = length - position;
			terminated = 0;
		} else {
			line_length = (size_t)(newline - line);
			terminated = 1;
		}

		/* Moves past the line and its newline. */
		position += line_length + (size_t)terminated;

		/* Tells what kind of header line this could be. */
		is_status = line_has_name(line, line_length, "status:");
		is_x_status = line_has_name(line, line_length, "x-status:");
		is_folded = 0;
		if (line_length > 0 && (line[0] == ' ' || line[0] == '\t'))
			is_folded = 1;

		/* Decides whether the header part drops this line. */
		drop_line = 0;
		if (!in_header) {
			/* The body is copied whole. */
			drop_line = 0;
		} else if (line_length == 0) {
			/* An empty line ends the header part. */
			in_header = 0;
			dropping = 0;
		} else if (is_status) {
			/* The Status field says whether the message was read, which only the reader may say. */
			drop_line = 1;
			dropping = 1;
		} else if (is_x_status) {
			/* The X-Status field marks a message the same way. */
			drop_line = 1;
			dropping = 1;
		} else if (dropping && is_folded) {
			/* A folded line belongs to the field that was dropped. */
			drop_line = 1;
		} else {
			dropping = 0;
		}

		/* Leaves out a dropped line. */
		if (drop_line)
			continue;

		/* Tells whether the line would start a new message in the mailbox. */
		not_from = 1;
		if (line_length >= 5)
			not_from = memcmp(line, "From ", 5);

		/* Quotes a line that would start a new message in the mailbox. */
		if (not_from == 0)
			sink_add(sink, ">", 1);

		/* Copies the line and gives it the newline it may lack. */
		sink_add(sink, line, line_length);
		sink_add(sink, "\n", 1);
	}

	/* Ends the message with the empty line that separates it from the next. */
	sink_add(sink, "\n", 1);
}

/*
 * Tells what an existing mailbox is, from what the file system says of it.
 *
 * SHAPE_OWNED is a regular file with one name that belongs to the recipient
 * with mode exactly 0600 (the owner's read and write and nothing else: no
 * access for the group or others, no execute, no set-ID, no sticky bit).
 * SHAPE_TAKEOVER is the empty root-owned file with mode 0600 that the helper
 * itself leaves when it stops between creating a mailbox and giving it to the
 * recipient; it is not taken over for the recipient root.  Anything else is
 * SHAPE_UNSAFE.  The mode is checked and never repaired.
 */
static enum mailbox_shape
mailbox_shape(
	const struct stat *info,
	uid_t uid)
{
	int regular;

	/* Refuses what is not a regular file. */
	regular = S_ISREG(info->st_mode);
	if (!regular)
		return SHAPE_UNSAFE;

	/* Refuses a file that has another name, which its owner could use after the check. */
	if (info->st_nlink != 1)
		return SHAPE_UNSAFE;

	/* Refuses any mode but exactly 0600. */
	if ((info->st_mode & 07777) != 0600)
		return SHAPE_UNSAFE;

	/* Accepts a mailbox of the recipient. */
	if (info->st_uid == uid)
		return SHAPE_OWNED;

	/* Accepts the empty file the helper left for a recipient other than root. */
	if (info->st_uid == 0 && uid != 0 && info->st_size == 0)
		return SHAPE_TAKEOVER;

	/* Refuses a file that somebody else owns. */
	return SHAPE_UNSAFE;
}

/* Writes all of the bytes, going on after a short write or an interrupt; returns 0, or -1 with errno. */
static int
write_all(
	int descriptor,
	const char *data,
	size_t length)
{
	ssize_t written;
	size_t done;

	/* Writes until nothing is left. */
	done = 0;
	while (done < length) {
		written = write(descriptor, data + done, length - done);
		if (written < 0) {
			/* Writes again after an interrupt. */
			if (errno == EINTR)
				continue;

			/* Reports the failure of the write. */
			return -1;
		}

		/* A write that makes no progress would never end. */
		if (written == 0) {
			errno = EIO;
			return -1;
		}

		/* Counts what was written. */
		done += (size_t)written;
	}

	/* Succeeded: all of the bytes were written. */
	return 0;
}

/*
 * Looks at the name before anything is opened.
 *
 * The kind of the file is read without following a link, so that a FIFO, a
 * device or a link is refused without ever being opened.  A missing name is
 * to be created; a name that is a mailbox is to be opened.
 */
static enum step_result
step_inspect(
	struct delivery *delivery,
	enum deliver_error *outcome)
{
	enum mailbox_shape shape;
	int status;

	/* Reads what the name is, without following a link. */
	status = fstatat(delivery->directory, delivery->name, &delivery->before, AT_SYMLINK_NOFOLLOW);
	if (status != 0) {
		/* A name that is not there is made below. */
		if (errno == ENOENT) {
			delivery->exists = 0;
			return STEP_CONTINUE;
		}

		/* Reports a failure to look at the name. */
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Refuses a file that is not a mailbox of the recipient. */
	shape = mailbox_shape(&delivery->before, delivery->uid);
	if (shape == SHAPE_UNSAFE) {
		*outcome = DELIVER_UNSAFE;
		return STEP_DONE;
	}

	/* Goes on to open the mailbox. */
	delivery->exists = 1;
	return STEP_CONTINUE;
}

/*
 * Makes the mailbox and gives it to the recipient.
 *
 * The file is made new and exclusive, and a link is not followed, so that
 * what is opened is surely the file this call made.  It is root's until it is
 * handed over; a failure to hand it over removes it, but only if the name
 * still is that file.
 */
static enum step_result
step_create(
	struct delivery *delivery,
	enum deliver_error *outcome)
{
	struct stat named;
	int saved_errno;
	int status;

	/* Makes the file, failing if the name appeared meanwhile. */
	delivery->descriptor = openat(delivery->directory, delivery->name,
				      O_RDWR | O_APPEND | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_NOCTTY,
				      0600);
	if (delivery->descriptor < 0) {
		/* Another delivery made it first; looks at it from the start. */
		if (errno == EEXIST)
			return STEP_RETRY;

		/* Reports a failure to make the file. */
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Remembers which file was made, to know it again when cleaning up. */
	status = fstat(delivery->descriptor, &delivery->before);
	if (status != 0) {
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Hands the file over to the recipient. */
	status = fchown(delivery->descriptor, delivery->uid, delivery->gid);
	if (status != 0) {
		saved_errno = errno;

		/* Removes the file, but only if the name is still the one made here. */
		status = fstatat(delivery->directory, delivery->name, &named, AT_SYMLINK_NOFOLLOW);
		if (status == 0 && named.st_dev == delivery->before.st_dev && named.st_ino == delivery->before.st_ino)
			unlinkat(delivery->directory, delivery->name, 0);

		/* Reports the failure to hand the file over, with its errno. */
		errno = saved_errno;
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Goes on with the new mailbox, which needs no comparison with an earlier look. */
	return STEP_CONTINUE;
}

/*
 * Opens a mailbox that was seen to be there.
 *
 * It is opened without following a link and without waiting for a reader,
 * and must be the very file that was checked.
 */
static enum step_result
step_open(
	struct delivery *delivery,
	enum deliver_error *outcome)
{
	struct stat opened;
	int status;

	/* Opens the mailbox for appending. */
	delivery->descriptor = openat(delivery->directory, delivery->name,
				      O_RDWR | O_APPEND | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
	if (delivery->descriptor < 0) {
		/* The name went away after it was checked; looks again. */
		if (errno == ENOENT)
			return STEP_RETRY;

		/* A link, a directory or a device with nobody to read it is no mailbox. */
		if (errno == ELOOP || errno == EISDIR || errno == ENXIO) {
			*outcome = DELIVER_UNSAFE;
			return STEP_DONE;
		}

		/* Reports a failure to open the mailbox. */
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Reads what was opened. */
	status = fstat(delivery->descriptor, &opened);
	if (status != 0) {
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Starts over when the name was replaced between the check and the open. */
	if (opened.st_dev != delivery->before.st_dev || opened.st_ino != delivery->before.st_ino)
		return STEP_RETRY;

	/* Goes on with the mailbox that was checked. */
	return STEP_CONTINUE;
}

/*
 * Makes the open mailbox block like an ordinary file again.
 *
 * It was opened without blocking only so that opening could not wait.  The
 * mode is read and write because the end of the file is read before the
 * message is appended; the descriptor never leaves this process.
 */
static enum step_result
step_blocking(
	struct delivery *delivery,
	enum deliver_error *outcome)
{
	int flags;
	int status;

	/* Reads the status flags of the open file. */
	flags = fcntl(delivery->descriptor, F_GETFL);
	if (flags < 0) {
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Clears the flag that stops the file from blocking. */
	status = fcntl(delivery->descriptor, F_SETFL, flags & ~O_NONBLOCK);
	if (status != 0) {
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Goes on with a blocking descriptor. */
	return STEP_CONTINUE;
}

/*
 * Takes the write lock of the whole mailbox, waiting for a limited time.
 *
 * A reader of the mailbox holds the lock while it rewrites the file.  The
 * try is repeated instead of blocked on, so that a reader that stops cannot
 * hold the helper, which runs as root, for ever.
 */
static enum step_result
step_lock(
	struct delivery *delivery,
	enum deliver_error *outcome)
{
	struct flock lock;
	struct timespec started;
	struct timespec now;
	struct timespec pause;
	long long waited;
	int status;

	/* Describes a write lock on the whole file. */
	memset(&lock, 0, sizeof(lock));
	lock.l_type = F_WRLCK;
	lock.l_whence = SEEK_SET;
	lock.l_start = 0;
	lock.l_len = 0;

	/* Notes when the wait began, on a clock that does not jump. */
	status = clock_gettime(CLOCK_MONOTONIC, &started);
	if (status != 0) {
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Sets how long to wait between two tries. */
	pause.tv_sec = 0;
	pause.tv_nsec = LOCK_PAUSE_NSEC;

	/* Tries for the lock until it is taken or the time is up. */
	for (;;) {
		status = fcntl(delivery->descriptor, F_SETLK, &lock);
		if (status == 0)
			break;

		/* An interrupt does not count as a try. */
		if (errno == EINTR)
			continue;

		/* Reports a failure that is not a held lock. */
		if (errno != EAGAIN && errno != EACCES) {
			*outcome = DELIVER_IO;
			return STEP_DONE;
		}

		/* Measures how long the lock has been waited for. */
		status = clock_gettime(CLOCK_MONOTONIC, &now);
		if (status != 0) {
			*outcome = DELIVER_IO;
			return STEP_DONE;
		}

		/* Counts the wait in milliseconds. */
		waited = ((long long)now.tv_sec - (long long)started.tv_sec) * 1000LL;
		waited += ((long long)now.tv_nsec - (long long)started.tv_nsec) / 1000000LL;

		/* Gives up when the lock stays held. */
		if (waited >= (long long)DELIVER_LOCK_SECONDS * 1000LL) {
			errno = EAGAIN;
			*outcome = DELIVER_IO;
			return STEP_DONE;
		}

		/* Waits a little before trying again. */
		nanosleep(&pause, NULL);
	}

	/* Goes on with the mailbox locked. */
	return STEP_CONTINUE;
}

/*
 * Checks again, under the lock, what the delivery relies on.
 *
 * While the lock was waited for, the reader may have emptied and removed the
 * mailbox, replaced it by a new file under the same name, or another user may
 * have added a link to it.  The open file must still be what the name says,
 * and still be a mailbox.  The size under the lock is the size to cut back to
 * if the write fails.
 */
static enum step_result
step_verify(
	struct delivery *delivery,
	struct stat *locked,
	enum deliver_error *outcome)
{
	struct stat named;
	enum mailbox_shape shape;
	int status;

	/* Reads the open file as it is under the lock. */
	status = fstat(delivery->descriptor, locked);
	if (status != 0) {
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Reads what the name is now, without following a link. */
	status = fstatat(delivery->directory, delivery->name, &named, AT_SYMLINK_NOFOLLOW);
	if (status != 0) {
		/* The reader removed the emptied mailbox; starts again and makes a new one. */
		if (errno == ENOENT)
			return STEP_RETRY;

		/* Reports a failure to look at the name. */
		*outcome = DELIVER_IO;
		return STEP_DONE;
	}

	/* Starts again when the name now is another file than the locked one. */
	if (named.st_dev != locked->st_dev || named.st_ino != locked->st_ino)
		return STEP_RETRY;

	/* Starts again when the locked file is no longer a mailbox (it may have gained a link). */
	shape = mailbox_shape(locked, delivery->uid);
	if (shape == SHAPE_UNSAFE)
		return STEP_RETRY;

	/* Completes the hand-over of a file that was made but not given away. */
	if (shape == SHAPE_TAKEOVER) {
		status = fchown(delivery->descriptor, delivery->uid, delivery->gid);
		if (status != 0) {
			*outcome = DELIVER_IO;
			return STEP_DONE;
		}
	}

	/* Goes on with a mailbox that is locked and checked. */
	return STEP_CONTINUE;
}

/*
 * Appends the message and makes it durable.
 *
 * A mailbox that does not end with an empty line gets one first, so that the
 * new From line is never glued to the end of an older message.  Whatever goes
 * wrong, the mailbox is cut back to the size it had under the lock, and the
 * error of the write is the one reported.
 */
static enum step_result
step_append(
	struct delivery *delivery,
	off_t size,
	enum deliver_error *outcome)
{
	struct flock unlock;
	char tail[2];
	const char *prefix;
	size_t prefix_length;
	size_t tail_length;
	ssize_t got;
	int saved_errno;
	int status;

	/* Finds out how the mailbox ends. */
	prefix = "";
	prefix_length = 0;
	if (size > 0) {
		tail_length = 2;
		if (size == 1)
			tail_length = 1;

		/* Reads the end of the mailbox. */
		got = pread(delivery->descriptor, tail, tail_length, size - (off_t)tail_length);
		if (got != (ssize_t)tail_length) {
			/* A short read has no errno of its own. */
			if (got >= 0)
				errno = EIO;

			/* Reports that the end of the mailbox could not be read. */
			*outcome = DELIVER_IO;
			return STEP_DONE;
		}

		/* Decides what must come before the new message. */
		if (tail[tail_length - 1] != '\n') {
			/* The last message is cut off in a line: ends the line and leaves an empty one. */
			prefix = "\n\n";
			prefix_length = 2;
		} else if (tail_length == 2 && tail[0] != '\n') {
			/* The last line is ended, but no empty line follows it. */
			prefix = "\n";
			prefix_length = 1;
		}
	}

	/* Writes the separation and the message. */
	status = write_all(delivery->descriptor, prefix, prefix_length);
	if (status == 0)
		status = write_all(delivery->descriptor, delivery->text, delivery->length);

	/* Has the data reach the disk before success is reported. */
	if (status == 0)
		status = fsync(delivery->descriptor);

	/* Cuts the mailbox back when anything failed. */
	if (status != 0) {
		saved_errno = errno;

		/* Cuts the mailbox back to the size it had under the lock. */
		status = ftruncate(delivery->descriptor, size);
		if (status == 0)
			*outcome = DELIVER_IO;
		else
			*outcome = DELIVER_PARTIAL;

		/* Reports the error of the write, not of the cutting back. */
		errno = saved_errno;
		return STEP_DONE;
	}

	/* Releases the lock; closing the file would do it as well. */
	memset(&unlock, 0, sizeof(unlock));
	unlock.l_type = F_UNLCK;
	unlock.l_whence = SEEK_SET;
	fcntl(delivery->descriptor, F_SETLK, &unlock);

	/* Succeeded: the message is in the mailbox. */
	*outcome = DELIVER_OK;
	return STEP_DONE;
}

/* Runs the steps of one try in order and stops at the first that does not continue. */
static enum step_result
run_steps(
	struct delivery *delivery,
	enum deliver_error *outcome)
{
	struct stat locked;
	enum step_result step;

	/* Looks at the name. */
	step = step_inspect(delivery, outcome);
	if (step != STEP_CONTINUE)
		return step;

	/* Makes the mailbox, or opens the one that is there. */
	if (delivery->exists)
		step = step_open(delivery, outcome);
	else
		step = step_create(delivery, outcome);

	/* Stops when the mailbox could not be had. */
	if (step != STEP_CONTINUE)
		return step;

	/* Lets the file block again. */
	step = step_blocking(delivery, outcome);
	if (step != STEP_CONTINUE)
		return step;

	/* Locks the file. */
	step = step_lock(delivery, outcome);
	if (step != STEP_CONTINUE)
		return step;

	/* Checks the file again under the lock. */
	step = step_verify(delivery, &locked, outcome);
	if (step != STEP_CONTINUE)
		return step;

	/* Appends the message. */
	step = step_append(delivery, locked.st_size, outcome);

	/* Reports how the append ended. */
	return step;
}

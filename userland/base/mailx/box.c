/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mailbox of the mailx utility.
 *
 * A mailbox is read into a private copy, in which the messages are found, so
 * that the file is locked only while it is copied.  When mailx quits, the
 * messages that stay are written back, those that move to the mbox are
 * appended to or put before its contents, and what arrived while mailx ran
 * is kept.  Nothing is written unless the file is the one that was read and
 * has not become shorter.
 */

#include "userland/base/mailx/mailx.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The size of the pieces a file is copied in. */
#define COPY_CHUNK 8192

/* The longest line of a message that is read to find the sender of its From line. */
#define FROM_LINE_MAX 1024

/* Where a message goes when the mailbox is closed. */
enum destination {
	DEST_KEEP,
	DEST_DROP,
	DEST_MBOX
};

/*
 * The open mailbox.
 *
 * It is empty (all zero) until mx_box_open succeeds and again after
 * mx_box_close.
 */
struct mx_box mx_box;

/* The device and file number of the mailbox as it was read, so that a mailbox that was replaced is not written over. */
static dev_t box_device;
static ino_t box_inode;

/* Whether the mailbox could only be opened for reading, so that it is never written back. */
static int box_read_only;

static int lock_file(int descriptor, short type);
static int write_all(int descriptor, const char *data, size_t length);
static int expected_owner(const char *login, uid_t *owner);
static const char *login_of_path(const char *path);
static int copy_descriptor_to_stream(int descriptor, FILE *out, off_t *total);
static int copy_stream_to_descriptor(FILE *in, int descriptor);
static int replace_by_rename(const char *path, FILE *source);
static int parse_messages(FILE *copy);
static struct mx_message *add_message(off_t offset);
static void note_status(struct mx_message *message, const char *line, size_t length);
static void choose_first_current(void);
static int read_range(off_t offset, size_t length, struct mx_buf *out);
static size_t from_line_length(size_t index);
static void release_box(void);
static enum destination choose_destination(size_t index);
static int status_is_current(size_t index, const char *wanted);
static const char *status_text(size_t index);
static int emit_message(FILE *out, size_t index, const char *status);
static char *mbox_path(void);
static int mbox_append_stream(const char *path, FILE *source);
static int mbox_prepend_stream(const char *path, FILE *source);
static int append_stream(FILE *out, FILE *in);
static int write_back(const enum destination *destinations, size_t *kept, size_t *moved);
static int check_unchanged(int descriptor, struct stat *info);
static int read_arrived(int descriptor, off_t size, char **tail, size_t *tail_length);
static int finish_stream(FILE *stream);
static void discard_temporary(FILE *stream, char *path);
static int move_to_mbox(FILE *moved);
static int store_mailbox(int descriptor, const struct stat *info, FILE *kept_out, int empty);
static int save_messages(const enum destination *destinations, FILE *kept_out, FILE *moved_out, size_t *kept, size_t *moved);
static int header_field_is_status(const char *line, size_t length);

/*
 * Opens a mailbox.
 *
 * The file is copied under a read lock, and the copy is divided into
 * messages.  A file that is not there, or is empty, is a mailbox of no
 * messages.  Gives 0, or -1 after a diagnostic.
 */
int
mx_box_open(
	const char *path,
	int system)
{
	struct stat info;
	struct stat after;
	FILE *copy;
	char *copy_path;
	const char *login;
	off_t total;
	uid_t owner;
	int descriptor;
	int status;
	int owner_known;
	int is_regular;

	/* Starts from an empty mailbox. */
	memset(&mx_box, 0, sizeof(mx_box));
	mx_box.path = mx_strdup(path);
	mx_box.system = system;
	box_read_only = 0;
	box_device = 0;
	box_inode = 0;

	/* Opens the file for reading and writing, without waiting on a pipe. */
	descriptor = open(path, O_RDWR | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
	if (descriptor < 0 && errno == ENOENT)
		return 0;

	/* Opens for reading alone a file that may not be written. */
	if (descriptor < 0 && (errno == EACCES || errno == EROFS || errno == EPERM)) {
		descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
		if (descriptor >= 0) {
			box_read_only = 1;
			printf("\"%s\": read-only\n", path);
		}
	}

	/* Reports a file that cannot be opened. */
	if (descriptor < 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		release_box();
		return -1;
	}

	/* Takes a read lock, so that the delivery helper does not write while the file is copied. */
	status = lock_file(descriptor, F_RDLCK);
	if (status != 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		close(descriptor);
		release_box();
		return -1;
	}

	/* Looks at what was opened. */
	status = fstat(descriptor, &info);
	if (status != 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		close(descriptor);
		release_box();
		return -1;
	}

	/* Refuses what is not an ordinary file. */
	is_regular = S_ISREG(info.st_mode);
	if (!is_regular) {
		fprintf(stderr, "mailx: %s: not a regular file\n", path);
		close(descriptor);
		release_box();
		return -1;
	}

	/* Refuses a system mailbox that its user does not own, which another user made first. */
	if (system) {
		login = login_of_path(path);
		owner_known = expected_owner(login, &owner);
		if (owner_known != 0 || info.st_uid != owner) {
			fprintf(stderr, "mailx: %s: not owned by %s\n", path, login);
			close(descriptor);
			release_box();
			return -1;
		}
	}

	/* Makes the private copy, which has no name. */
	copy = mx_tempfile(&copy_path);
	if (copy == NULL) {
		close(descriptor);
		release_box();
		return -1;
	}

	/* Removes the name of the copy, so that the copy goes away when it is closed. */
	unlink(copy_path);
	free(copy_path);

	/* Copies the file into it. */
	total = 0;
	status = copy_descriptor_to_stream(descriptor, copy, &total);
	if (status != 0) {
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		fclose(copy);
		close(descriptor);
		release_box();
		return -1;
	}

	/* Remembers how much of the file was read, and which file it was. */
	mx_box.original_size = total;
	box_device = info.st_dev;
	box_inode = info.st_ino;

	/*
	 * Cuts off the extra names of a system mailbox, which someone else may have made so that the
	 * delivery helper would not write to it.  The file is replaced by a copy that has one name.
	 */
	if (system && info.st_nlink > 1 && !box_read_only) {
		status = lock_file(descriptor, F_WRLCK);
		if (status == 0) {
			status = replace_by_rename(path, copy);
			if (status == 0) {
				fprintf(stderr, "mailx: %s: extra links removed\n", path);
				status = stat(path, &after);
				if (status == 0) {
					box_device = after.st_dev;
					box_inode = after.st_ino;
				}
			} else {
				fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
			}
		}
	}

	/* Gives up the lock. */
	close(descriptor);

	/* Divides the copy into messages. */
	mx_box.copy = copy;
	status = parse_messages(copy);
	if (status != 0) {
		fprintf(stderr, "mailx: %s: not a mailbox\n", path);
		release_box();
		return -1;
	}

	/* Chooses the message that is current to begin with. */
	choose_first_current();

	/* Succeeded: the mailbox is open. */
	return 0;
}

/*
 * Closes the open mailbox.
 *
 * With save set, which is quit, messages are deleted, moved to the mbox or
 * kept as their states say and the mailbox is written back; with save clear,
 * which is exit, nothing is changed.  Gives 0, or -1 if the mailbox or the
 * mbox could not be written.
 */
int
mx_box_close(
	int save)
{
	enum destination *destinations;
	size_t index;
	size_t kept;
	size_t moved;
	char *mbox;
	int changed;
	int status;
	int result;
	int matches;

	/* Closes a mailbox that was never opened, or that may not be written, without any work. */
	result = 0;
	if (!save || mx_box.path == NULL || box_read_only || mx_box.count == 0) {
		release_box();
		return 0;
	}

	/* Decides where each message goes. */
	destinations = mx_alloc(mx_box.count * sizeof(*destinations));
	mbox = mbox_path();
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		destinations[index] = choose_destination(index);
		if (destinations[index] == DEST_MBOX && mbox == NULL)
			destinations[index] = DEST_KEEP;
	}

	/* Finds out whether the file has to be written at all: something goes, or a message that stays changes its status. */
	changed = 0;
	for (index = 0;
	     index < mx_box.count && !changed;
	     index++) {
		if (destinations[index] != DEST_KEEP) {
			changed = 1;
		} else {
			matches = status_is_current(index, status_text(index));
			if (!matches)
				changed = 1;
		}
	}

	/* Counts the messages that stay, for the report. */
	kept = 0;
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		if (destinations[index] == DEST_KEEP)
			kept++;
	}

	/* Writes the changes. */
	moved = 0;
	if (changed) {
		status = write_back(destinations, &kept, &moved);
		if (status != 0)
			result = -1;
	}

	/* Reports what was moved to the mbox and what the system mailbox holds. */
	if (result == 0 && moved == 1) {
		printf("Saved 1 message in %s\n", mbox);
	} else if (result == 0 && moved > 1) {
		printf("Saved %zu messages in %s\n", moved, mbox);
	}

	/* Reports how many messages stay in the system mailbox. */
	if (result == 0 && mx_box.system && kept == 1) {
		printf("Held 1 message in %s\n", mx_box.path);
	} else if (result == 0 && mx_box.system && kept > 1) {
		printf("Held %zu messages in %s\n", kept, mx_box.path);
	}

	/* Gives back what was taken. */
	free(destinations);
	free(mbox);
	release_box();

	/* Reports whether everything was written. */
	if (result != 0)
		return -1;

	/* Succeeded: the mailbox is closed. */
	return 0;
}

/*
 * Gives the whole text of a message, From line included.
 *
 * Gives 0, or -1 if the message does not exist or cannot be read.
 */
int
mx_box_text(
	size_t index,
	struct mx_buf *out)
{
	int status;

	/* Refuses a message that is not there. */
	mx_buf_reset(out);
	if (index >= mx_box.count)
		return -1;

	/* Reads it from the copy. */
	status = read_range(mx_box.message[index].offset, mx_box.message[index].size, out);
	if (status != 0)
		return -1;

	/* Succeeded: the text is in the buffer. */
	return 0;
}

/*
 * Gives the value of one header field of a message.
 *
 * Gives 1 and the value if the message has the field, 0 if it does not, and
 * -1 if the message cannot be read.
 */
int
mx_box_header(
	size_t index,
	const char *field,
	struct mx_buf *value)
{
	struct mx_buf header;
	size_t from_length;
	int status;
	int found;

	/* Refuses a message that is not there. */
	mx_buf_reset(value);
	if (index >= mx_box.count)
		return -1;

	/* Reads the header fields, which follow the From line. */
	from_length = from_line_length(index);
	header.data = NULL;
	header.length = 0;
	header.capacity = 0;
	mx_buf_reset(&header);
	status = read_range(mx_box.message[index].offset + (off_t)from_length, mx_box.message[index].header_size, &header);
	if (status != 0) {
		mx_buf_free(&header);
		return -1;
	}

	/* Looks for the field in them. */
	found = mx_header_get(header.data, header.length, field, value);
	mx_buf_free(&header);

	/* Reports whether the field is there. */
	return found;
}

/*
 * Gives the address a header summary shows for a message.
 *
 * It is the address of the From field, or, without one, the sender named by the
 * From line.  The From field is written by whoever sent the message, so it is
 * not proof of who did.  The caller frees the result.
 */
char *
mx_box_author(
	size_t index)
{
	struct mx_buf value;
	struct mx_buf line;
	char *bare;
	char *result;
	size_t start;
	size_t end;
	size_t from_length;
	int found;
	int status;

	/* A message that is not there has no author. */
	if (index >= mx_box.count)
		return mx_strdup("");

	/* Takes the address of the From field when there is one. */
	value.data = NULL;
	value.length = 0;
	value.capacity = 0;
	mx_buf_reset(&value);
	found = mx_box_header(index, "From", &value);
	if (found == 1) {
		bare = mx_address_bare(value.data);
		mx_buf_free(&value);
		if (bare[0] != '\0')
			return bare;

		/* An empty address is no address. */
		free(bare);
	} else {
		mx_buf_free(&value);
	}

	/* Takes the word after "From " of the first line of the message. */
	line.data = NULL;
	line.length = 0;
	line.capacity = 0;
	mx_buf_reset(&line);
	from_length = from_line_length(index);
	if (from_length > FROM_LINE_MAX)
		from_length = FROM_LINE_MAX;

	/* Reads the From line of the message. */
	status = read_range(mx_box.message[index].offset, from_length, &line);
	if (status != 0) {
		mx_buf_free(&line);
		return mx_strdup("");
	}

	/* Finds the word. */
	start = 5;
	while (start < line.length && line.data[start] == ' ')
		start++;

	/* Finds the end of the word. */
	end = start;
	while (end < line.length && line.data[end] != ' ' && line.data[end] != '\n')
		end++;

	/* Copies it. */
	result = mx_alloc(end - start + 1);
	if (end > start)
		memcpy(result, line.data + start, end - start);

	/* Ends the address and gives back the line. */
	result[end - start] = '\0';
	mx_buf_free(&line);

	/* Succeeded: the caller owns the address. */
	return result;
}

/*
 * Makes a message the current one.
 *
 * It has not been written since it became current.
 */
void
mx_box_set_current(
	size_t index)
{
	/* Takes the message that the next commands default to. */
	mx_box.current = index;
	mx_box.current_shown = 0;
}

/*
 * Marks a new or unread message as read.
 *
 * A message in any other state keeps its state; one that was kept for later
 * stays kept.
 */
void
mx_box_mark_read(
	size_t index)
{
	/* Ignores a message that is not there. */
	if (index >= mx_box.count)
		return;

	/* Changes only the states that mean not yet read. */
	if (mx_box.message[index].state == MX_NEW || mx_box.message[index].state == MX_UNREAD) {
		mx_box.message[index].state = MX_READ;
		mx_box.modified = 1;
	}

	/* Remembers that the message has been read, so that the status written back says so. */
	mx_box.message[index].was_read = 1;
}

/*
 * Gives the path of the system mailbox of a user.
 *
 * A name that cannot be a login name (empty, with a slash, or a dot name)
 * gives NULL, so that a name typed by the user cannot name another file.  The
 * caller frees the path.
 */
char *
mx_system_mailbox(
	const char *user)
{
	char *path;
	const char *slash;
	size_t length;
	int different;

	/* Refuses an empty name. */
	if (user[0] == '\0')
		return NULL;

	/* Refuses a name with a slash, which would leave the directory of the mailboxes. */
	slash = strchr(user, '/');
	if (slash != NULL)
		return NULL;

	/* Refuses the names of a directory and its parent. */
	different = strcmp(user, ".");
	if (different == 0)
		return NULL;

	/* Refuses the name of the parent directory. */
	different = strcmp(user, "..");
	if (different == 0)
		return NULL;

	/* Joins the directory and the name. */
	length = strlen(MAILX_SPOOL_DIR) + strlen(user) + 2;
	path = mx_alloc(length);
	snprintf(path, length, "%s/%s", MAILX_SPOOL_DIR, user);

	/* Succeeded: the caller owns the path. */
	return path;
}

/* Takes a lock on the whole file, waiting for whoever holds a lock that conflicts. */
static int
lock_file(
	int descriptor,
	short type)
{
	struct flock lock;
	int status;

	/* Asks for the lock again after an interrupted wait. */
	memset(&lock, 0, sizeof(lock));
	lock.l_type = type;
	lock.l_whence = SEEK_SET;
	status = fcntl(descriptor, F_SETLKW, &lock);
	while (status != 0 && errno == EINTR)
		status = fcntl(descriptor, F_SETLKW, &lock);

	/* Reports a lock that could not be taken. */
	if (status != 0)
		return -1;

	/* Succeeded: the lock is held until the descriptor is closed. */
	return 0;
}

/* Writes all of some bytes to a descriptor; gives 0 or -1 with errno set. */
static int
write_all(
	int descriptor,
	const char *data,
	size_t length)
{
	ssize_t written;
	size_t done;

	/* Writes until nothing is left, going on after an interruption. */
	done = 0;
	while (done < length) {
		written = write(descriptor, data + done, length - done);
		if (written < 0 && errno == EINTR)
			continue;

		/* Reports a write that failed or wrote nothing. */
		if (written <= 0)
			return -1;

		/* Counts the bytes that were written. */
		done += (size_t)written;
	}

	/* Succeeded: every byte was written. */
	return 0;
}

/* Finds the user ID that must own the system mailbox of a login name; gives 0, or -1 for a name no user has. */
static int
expected_owner(
	const char *login,
	uid_t *owner)
{
	struct passwd *entry;
	int different;

	/* The user running mailx owns the mailbox with the login name of that user. */
	different = strcmp(login, mx_login());
	if (different == 0) {
		*owner = getuid();
		return 0;
	}

	/* Any other mailbox belongs to the user of that name. */
	entry = getpwnam(login);
	if (entry == NULL)
		return -1;

	/* Takes the user ID of the user. */
	*owner = entry->pw_uid;

	/* Succeeded: the owner is known. */
	return 0;
}

/* Gives the last component of a path, which is the login name for a system mailbox. */
static const char *
login_of_path(
	const char *path)
{
	const char *slash;

	/* Takes what follows the last slash. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return path;

	/* Succeeded: the name after the slash. */
	return slash + 1;
}

/* Copies a descriptor to the end of a stream, counting the bytes; gives 0 or -1 with errno set. */
static int
copy_descriptor_to_stream(
	int descriptor,
	FILE *out,
	off_t *total)
{
	char chunk[COPY_CHUNK];
	ssize_t got;
	size_t put;
	int status;

	/* Reads the descriptor piece by piece. */
	*total = 0;
	got = read(descriptor, chunk, sizeof(chunk));
	while (got != 0) {
		if (got < 0 && errno == EINTR) {
			got = read(descriptor, chunk, sizeof(chunk));
			continue;
		}

		/* Reports a read that failed. */
		if (got < 0)
			return -1;

		/* Keeps the piece. */
		put = fwrite(chunk, 1, (size_t)got, out);
		if (put != (size_t)got)
			return -1;

		/* Counts the bytes that were copied and reads the next piece. */
		*total += got;
		got = read(descriptor, chunk, sizeof(chunk));
	}

	/* Makes the copy readable from its start. */
	status = fflush(out);
	if (status != 0)
		return -1;

	/* Succeeded: everything was copied. */
	return 0;
}

/* Writes a stream, from its start, to a descriptor; gives 0 or -1 with errno set. */
static int
copy_stream_to_descriptor(
	FILE *in,
	int descriptor)
{
	char chunk[COPY_CHUNK];
	size_t got;
	int status;
	int failed;

	/* Starts at the beginning of the stream and writes it piece by piece. */
	rewind(in);
	got = fread(chunk, 1, sizeof(chunk), in);
	while (got > 0) {
		status = write_all(descriptor, chunk, got);
		if (status != 0)
			return -1;

		/* Reads the next piece. */
		got = fread(chunk, 1, sizeof(chunk), in);
	}

	/* Reports a stream that could not be read to its end. */
	failed = ferror(in);
	if (failed)
		return -1;

	/* Succeeded: the whole stream was written. */
	return 0;
}

/*
 * Replaces a file with the contents of a stream by writing a new file in the
 * same directory and renaming it, so that the other names of the old file
 * stop leading to it.  Gives 0, or -1 with errno set.
 */
static int
replace_by_rename(
	const char *path,
	FILE *source)
{
	char *name;
	const char *slash;
	const char *login;
	size_t directory_length;
	size_t length;
	int descriptor;
	int status;
	int saved;

	/* Makes the name of the new file: a name with a leading dot is never the mailbox of a user. */
	login = login_of_path(path);
	slash = strrchr(path, '/');
	directory_length = 0;
	if (slash != NULL)
		directory_length = (size_t)(slash - path);

	/* Makes room for the name of the new file. */
	length = directory_length + strlen(login) + 16;
	name = mx_alloc(length);
	if (slash != NULL)
		snprintf(name, length, "%.*s/.%s.XXXXXX", (int)directory_length, path, login);
	else
		snprintf(name, length, ".%s.XXXXXX", login);

	/* Makes the new file. */
	descriptor = mkstemp(name);
	if (descriptor < 0) {
		free(name);
		return -1;
	}

	/* Keeps the new file private and fills it. */
	status = fchmod(descriptor, 0600);
	if (status == 0)
		status = copy_stream_to_descriptor(source, descriptor);

	/* Makes the file safe on disk before it takes the place of the old one. */
	if (status == 0)
		status = fsync(descriptor);

	/* Closes the file, keeping the reason of a failure. */
	saved = errno;
	close(descriptor);
	if (status != 0) {
		unlink(name);
		free(name);
		errno = saved;
		return -1;
	}

	/* Puts it in the place of the old file. */
	status = rename(name, path);
	if (status != 0) {
		saved = errno;
		unlink(name);
		free(name);
		errno = saved;
		return -1;
	}

	/* Gives back the name. */
	free(name);

	/* Succeeded: the file has the new contents and one name. */
	return 0;
}

/* Divides the private copy into messages; gives 0, or -1 if the copy does not begin with a From line. */
static int
parse_messages(
	FILE *copy)
{
	struct mx_message *message;
	char *line;
	size_t capacity;
	size_t line_length;
	off_t position;
	off_t line_start;
	ssize_t got;
	int previous_blank;
	int is_blank;
	int is_from;
	int in_header;

	/* Reads the copy line by line from its start. */
	rewind(copy);
	line = NULL;
	capacity = 0;
	position = 0;
	previous_blank = 1;
	in_header = 0;
	message = NULL;
	got = getline(&line, &capacity, copy);
	while (got >= 0) {
		line_length = (size_t)got;
		line_start = position;
		position += got;
		is_blank = 0;
		if (line_length == 1 && line[0] == '\n')
			is_blank = 1;

		/* A From line that follows an empty line, or begins the file, begins a message. */
		is_from = 0;
		if (previous_blank)
			is_from = mx_line_is_from(line, line_length);

		/* Refuses a file that does not begin with a message. */
		if (message == NULL && !is_from) {
			free(line);
			return -1;
		}

		/* Ends the message before, whose last line is the empty line that separated it, and begins a new one. */
		if (is_from) {
			if (message != NULL) {
				message->size = (size_t)(line_start - 1 - message->offset);
				message->lines--;
			}

			/* Begins the new message. */
			message = add_message(line_start);
			in_header = 1;
			message->lines = 1;
		} else {
			message->lines++;

			/* Counts the header fields and reads the status in them; an empty line ends them. */
			if (in_header && is_blank)
				in_header = 0;
			else if (in_header) {
				message->header_size += line_length;
				note_status(message, line, line_length);
			}
		}

		/* Goes on to the next line. */
		previous_blank = is_blank;
		got = getline(&line, &capacity, copy);
	}

	/* Gives back the line buffer. */
	free(line);

	/* Ends the last message at the end of the file, without the empty line that ends it. */
	if (message != NULL) {
		message->size = (size_t)(position - message->offset);
		if (previous_blank) {
			message->size--;
			message->lines--;
		}
	}

	/* Succeeded: the messages are found. */
	return 0;
}

/* Adds a message to the end of the list and gives it; the new message is new, unread by no one. */
static struct mx_message *
add_message(
	off_t offset)
{
	struct mx_message *message;
	size_t count;

	/* Makes room for one more message: 16 to begin with, then twice as many whenever a power of two is reached. */
	count = mx_box.count;
	if (count == 0)
		mx_box.message = mx_realloc(mx_box.message, 16 * sizeof(*mx_box.message));
	else if (count >= 16 && (count & (count - 1)) == 0)
		mx_box.message = mx_realloc(mx_box.message, count * 2 * sizeof(*mx_box.message));

	/* Starts it new. */
	message = &mx_box.message[mx_box.count];
	memset(message, 0, sizeof(*message));
	message->offset = offset;
	message->state = MX_NEW;
	mx_box.count++;

	/* Succeeded: the message is the last one. */
	return message;
}

/* Reads the state a header line of a message names, if the line is its Status field. */
static void
note_status(
	struct mx_message *message,
	const char *line,
	size_t length)
{
	size_t index;
	int has_read;
	int has_old;
	int different;

	/* Looks only at the Status field. */
	if (length < 7)
		return;

	/* Compares the name of the field with Status. */
	different = mx_casencmp(line, "Status:", 7);
	if (different != 0)
		return;

	/* Finds the letters R and O in the value. */
	has_read = 0;
	has_old = 0;
	for (index = 7;
	     index < length;
	     index++) {
		if (line[index] == 'R')
			has_read = 1;

		/* Notes the letter O in the same way. */
		if (line[index] == 'O')
			has_old = 1;
	}

	/* R means read, and O alone means seen by an earlier run but not read. */
	if (has_read) {
		message->state = MX_READ;
		message->was_read = 1;
	} else if (has_old) {
		message->state = MX_UNREAD;
	}
}

/* Makes current the first new message, or else the first unread one, or else the first. */
static void
choose_first_current(void)
{
	size_t index;

	/* Takes the first new message. */
	mx_box.current = 0;
	mx_box.current_shown = 0;
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		if (mx_box.message[index].state == MX_NEW) {
			mx_box.current = index;
			return;
		}
	}

	/* Takes the first unread message. */
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		if (mx_box.message[index].state == MX_UNREAD) {
			mx_box.current = index;
			return;
		}
	}
}

/* Appends bytes of the private copy to a buffer; gives 0 or -1. */
static int
read_range(
	off_t offset,
	size_t length,
	struct mx_buf *out)
{
	char chunk[COPY_CHUNK];
	size_t want;
	size_t got;
	int status;

	/* Moves to the bytes. */
	status = fseeko(mx_box.copy, offset, SEEK_SET);
	if (status != 0)
		return -1;

	/* Reads them piece by piece. */
	while (length > 0) {
		want = sizeof(chunk);
		if (want > length)
			want = length;

		/* Reads a piece of the range. */
		got = fread(chunk, 1, want, mx_box.copy);
		if (got == 0)
			return -1;

		/* Keeps the piece and counts it. */
		mx_buf_add(out, chunk, got);
		length -= got;
	}

	/* Succeeded: the bytes are in the buffer. */
	return 0;
}

/* Gives the length of the From line of a message, its newline included. */
static size_t
from_line_length(
	size_t index)
{
	size_t length;
	size_t limit;
	int status;
	int letter;

	/* Moves to the start of the message. */
	status = fseeko(mx_box.copy, mx_box.message[index].offset, SEEK_SET);
	if (status != 0)
		return 0;

	/* Counts up to the first newline, or the end of the message. */
	length = 0;
	limit = mx_box.message[index].size;
	letter = getc(mx_box.copy);
	while (letter != EOF && length < limit) {
		length++;
		if (letter == '\n')
			break;

		/* Reads the next byte. */
		letter = getc(mx_box.copy);
	}

	/* Succeeded: the length of the line. */
	return length;
}

/* Frees what the open mailbox holds and makes it empty. */
static void
release_box(void)
{
	/* Gives back the copy, the messages and the path. */
	if (mx_box.copy != NULL)
		fclose(mx_box.copy);

	/* Gives back the messages and the path. */
	free(mx_box.message);
	free(mx_box.path);
	memset(&mx_box, 0, sizeof(mx_box));
}

/* Decides where a message goes when the mailbox is closed with quit. */
static enum destination
choose_destination(
	size_t index)
{
	const struct mx_message *message;
	const char *setting;

	/* A deleted message is dropped, in any mailbox. */
	message = &mx_box.message[index];
	if (message->state == MX_DELETED)
		return DEST_DROP;

	/* Another mailbox keeps whatever is not deleted. */
	if (!mx_box.system)
		return DEST_KEEP;

	/* A saved message is dropped, or goes to the mbox when keepsave is set. */
	if (message->state == MX_SAVED) {
		setting = mx_var_get("keepsave");
		if (setting != NULL)
			return DEST_MBOX;

		/* Without keepsave a saved message is dropped. */
		return DEST_DROP;
	}

	/* A preserved message stays. */
	if (message->state == MX_PRESERVED)
		return DEST_KEEP;

	/* A message marked for the mbox goes there, whatever hold says. */
	if (message->to_mbox)
		return DEST_MBOX;

	/* A read message goes to the mbox unless hold is set. */
	if (message->state == MX_READ) {
		setting = mx_var_get("hold");
		if (setting != NULL)
			return DEST_KEEP;

		/* Without hold a read message goes to the mbox. */
		return DEST_MBOX;
	}

	/* A new or unread message stays. */
	return DEST_KEEP;
}

/* Gives the Status field value a message is written with: RO if it was read, O if it was only seen. */
static const char *
status_text(
	size_t index)
{
	/* A message that was read in this run or before is RO. */
	if (mx_box.message[index].was_read || mx_box.message[index].state == MX_READ)
		return "RO";

	/* Any other message was seen, so it is old. */
	return "O";
}

/* Tells whether the Status field the message has already is the one it would be written with. */
static int
status_is_current(
	size_t index,
	const char *wanted)
{
	struct mx_buf value;
	int found;
	int different;

	/* Reads the field the message has. */
	value.data = NULL;
	value.length = 0;
	value.capacity = 0;
	mx_buf_reset(&value);
	found = mx_box_header(index, "Status", &value);
	if (found != 1) {
		mx_buf_free(&value);
		return 0;
	}

	/* Compares it with the wanted one. */
	different = strcmp(value.data, wanted);
	mx_buf_free(&value);
	if (different != 0)
		return 0;

	/* The message has the status it would be given. */
	return 1;
}

/* Tells whether a header line is the Status field, which is written again with the status of the message. */
static int
header_field_is_status(
	const char *line,
	size_t length)
{
	size_t name_length;
	int is_field;
	int different;

	/* Takes the name of the field. */
	is_field = mx_header_name(line, length, &name_length);
	if (!is_field)
		return 0;

	/* Compares it with Status. */
	if (name_length != 6)
		return 0;

	/* Compares the name of the field with Status. */
	different = mx_casencmp(line, "Status", 6);
	if (different != 0)
		return 0;

	/* The line begins the Status field. */
	return 1;
}

/*
 * Writes a message to a stream in the form of a mailbox, with the Status field
 * it is given in the place of any it had, and an empty line after it.
 * Gives 0 or -1.
 */
static int
emit_message(
	FILE *out,
	size_t index,
	const char *status)
{
	struct mx_buf text;
	size_t from_length;
	size_t position;
	size_t end;
	size_t header_end;
	size_t line_end;
	int skipping;
	int is_status;
	int result;
	int failed;

	/* Reads the message. */
	text.data = NULL;
	text.length = 0;
	text.capacity = 0;
	mx_buf_reset(&text);
	result = mx_box_text(index, &text);
	if (result != 0) {
		mx_buf_free(&text);
		return -1;
	}

	/* Finds the end of the From line. */
	from_length = 0;
	while (from_length < text.length && text.data[from_length] != '\n')
		from_length++;

	/* Counts the newline as part of the line. */
	if (from_length < text.length)
		from_length++;

	/* Writes the From line, making sure it ends with a newline. */
	fwrite(text.data, 1, from_length, out);
	if (from_length > 0 && text.data[from_length - 1] != '\n')
		fputc('\n', out);

	/* Writes the header fields except the Status field, whose lines after the first begin with a blank. */
	header_end = from_length + mx_box.message[index].header_size;
	if (header_end > text.length)
		header_end = text.length;

	/* Goes over the lines of the header. */
	position = from_length;
	skipping = 0;
	while (position < header_end) {
		end = position;
		while (end < header_end && text.data[end] != '\n')
			end++;

		/* Finds where the line ends. */
		line_end = end;
		if (end < header_end)
			end++;

		/* A line that begins with a blank continues the field before it. */
		if (text.data[position] != ' ' && text.data[position] != '\t') {
			is_status = header_field_is_status(text.data + position, line_end - position);
			skipping = is_status;
		}

		/* Writes the line unless it belongs to the Status field. */
		if (!skipping) {
			fwrite(text.data + position, 1, line_end - position, out);
			fputc('\n', out);
		}

		/* Goes on to the next line. */
		position = end;
	}

	/* Writes the Status field after the others. */
	fprintf(out, "Status: %s\n", status);

	/* Writes the rest, which is the empty line that ends the header and the body, ended by a newline. */
	if (header_end < text.length) {
		fwrite(text.data + header_end, 1, text.length - header_end, out);
		if (text.data[text.length - 1] != '\n')
			fputc('\n', out);
	}

	/* Ends the message with an empty line, which also ends a message that has no body. */
	fputc('\n', out);
	mx_buf_free(&text);

	/* Reports a stream that could not take the bytes. */
	failed = ferror(out);
	if (failed)
		return -1;

	/* Succeeded: the message is written. */
	return 0;
}

/* Gives the path of the mbox, or NULL when there is none to use; the caller frees it. */
static char *
mbox_path(void)
{
	const char *value;
	char *path;

	/* Takes the variable when it names a file. */
	value = mx_var_get("MBOX");
	if (value != NULL && value[0] != '\0') {
		if (value[0] == '/')
			return mx_strdup(value);

		/* A name that begins with ~ or + or is relative goes through the file name rules. */
		path = mx_expand_file(value);
		return path;
	}

	/* Without it the mbox is in the home directory. */
	path = mx_home_path("mbox");

	/* Succeeded: the path, or NULL without a home directory. */
	return path;
}

/*
 * Appends the messages of a stream to the mbox.
 *
 * The file is locked, and an empty line is put between its last message and
 * the first of these if it lacks one.  Gives 0, or -1 with errno set.
 */
static int
mbox_append_stream(
	const char *path,
	FILE *source)
{
	struct stat info;
	char tail[2];
	ssize_t got;
	int descriptor;
	int status;
	int saved;

	/* Opens the file for appending, making it private to the user if it is new. */
	descriptor = open(path, O_RDWR | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return -1;

	/* Takes the lock, so that nothing else appends at the same time. */
	status = lock_file(descriptor, F_WRLCK);
	if (status != 0) {
		saved = errno;
		close(descriptor);
		errno = saved;
		return -1;
	}

	/* Ends the last message of a file that does not end with an empty line. */
	status = fstat(descriptor, &info);
	if (status == 0 && info.st_size >= 2) {
		got = pread(descriptor, tail, 2, info.st_size - 2);
		if (got == 2 && tail[1] != '\n')
			status = write_all(descriptor, "\n\n", 2);
		else if (got == 2 && tail[0] != '\n')
			status = write_all(descriptor, "\n", 1);
	} else if (status == 0 && info.st_size == 1) {
		got = pread(descriptor, tail, 1, 0);
		if (got == 1 && tail[0] != '\n')
			status = write_all(descriptor, "\n\n", 2);
	}

	/* Writes the messages and makes them safe on disk before they leave the mailbox. */
	if (status == 0)
		status = copy_stream_to_descriptor(source, descriptor);

	/* Makes the messages safe on disk before they leave the mailbox. */
	if (status == 0)
		status = fsync(descriptor);

	/* Closes the file, keeping the reason of a failure. */
	saved = errno;
	close(descriptor);
	if (status != 0) {
		errno = saved;
		return -1;
	}

	/* Succeeded: the messages end the mbox. */
	return 0;
}

/*
 * Puts the messages of a stream before the contents of the mbox.
 *
 * The new contents are built in a temporary file first; if writing them into
 * the mbox fails, the temporary file is kept and named.  Gives 0, or -1 with
 * errno set.
 */
static int
mbox_prepend_stream(
	const char *path,
	FILE *source)
{
	FILE *whole;
	char *whole_path;
	off_t offset;
	off_t total;
	int descriptor;
	int status;
	int saved;

	/* Opens the file, making it private to the user if it is new, and takes the lock. */
	descriptor = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return -1;

	/* Takes the lock, so that nothing else writes the mbox meanwhile. */
	status = lock_file(descriptor, F_WRLCK);
	if (status != 0) {
		saved = errno;
		close(descriptor);
		errno = saved;
		return -1;
	}

	/* Builds the new contents: the messages, then what the file holds. */
	whole = mx_tempfile(&whole_path);
	if (whole == NULL) {
		close(descriptor);
		errno = ENOMEM;
		return -1;
	}

	/* Writes the new messages first. */
	status = append_stream(whole, source);
	if (status == 0) {
		offset = lseek(descriptor, 0, SEEK_SET);
		if (offset < 0)
			status = -1;
	}

	/* Then adds what the file holds. */
	if (status == 0)
		status = copy_descriptor_to_stream(descriptor, whole, &total);

	/* Gives up when the new contents could not be built. */
	if (status != 0) {
		saved = errno;
		fclose(whole);
		unlink(whole_path);
		free(whole_path);
		close(descriptor);
		errno = saved;
		return -1;
	}

	/* Replaces the contents of the file with them. */
	status = ftruncate(descriptor, 0);
	if (status == 0) {
		offset = lseek(descriptor, 0, SEEK_SET);
		if (offset < 0)
			status = -1;
	}

	/* Writes the new contents. */
	if (status == 0)
		status = copy_stream_to_descriptor(whole, descriptor);

	/* Makes them safe on disk. */
	if (status == 0)
		status = fsync(descriptor);

	/* Closes the file, keeping the reason of a failure. */
	saved = errno;
	close(descriptor);
	if (status != 0) {
		fprintf(stderr, "mailx: %s: the mail is kept in %s\n", path, whole_path);
		fclose(whole);
		free(whole_path);
		errno = saved;
		return -1;
	}

	/* Gives back the temporary file. */
	fclose(whole);
	unlink(whole_path);
	free(whole_path);

	/* Succeeded: the messages are at the head of the mbox. */
	return 0;
}

/* Writes a stream, from its start, to the end of another stream; gives 0 or -1. */
static int
append_stream(
	FILE *out,
	FILE *in)
{
	char chunk[COPY_CHUNK];
	size_t got;
	size_t put;
	int failed;

	/* Copies piece by piece. */
	rewind(in);
	got = fread(chunk, 1, sizeof(chunk), in);
	while (got > 0) {
		put = fwrite(chunk, 1, got, out);
		if (put != got)
			return -1;

		/* Reads the next piece. */
		got = fread(chunk, 1, sizeof(chunk), in);
	}

	/* Reports a stream that could not be read to its end. */
	failed = ferror(in);
	if (failed)
		return -1;

	/* Succeeded: everything was copied. */
	return 0;
}

/*
 * Writes the mailbox back as the destinations say.
 *
 * The messages that go to the mbox are written there first; the messages that
 * stay and whatever arrived since the mailbox was read are then written to
 * the mailbox, which is deleted when nothing is left and keep is not set.
 * kept and moved are set to the counts written.  Gives 0, or -1 after a
 * diagnostic, with the mailbox as it was.
 */
static int
write_back(
	const enum destination *destinations,
	size_t *kept,
	size_t *moved)
{
	struct stat info;
	FILE *kept_out;
	FILE *moved_out;
	char *kept_path;
	char *moved_path;
	char *tail;
	size_t tail_length;
	size_t tail_start;
	int descriptor;
	int status;
	int empty;

	/* Opens the mailbox for writing and takes the lock, which keeps the helper out. */
	descriptor = open(mx_box.path, O_RDWR | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
	if (descriptor < 0) {
		fprintf(stderr, "mailx: %s: %s\n", mx_box.path, strerror(errno));
		return -1;
	}

	/* Takes the lock, which keeps the delivery helper out. */
	status = lock_file(descriptor, F_WRLCK);
	if (status != 0) {
		fprintf(stderr, "mailx: %s: %s\n", mx_box.path, strerror(errno));
		close(descriptor);
		return -1;
	}

	/* Refuses to write over a file that is not the one that was read, or that has become shorter. */
	status = check_unchanged(descriptor, &info);
	if (status != 0) {
		close(descriptor);
		return -1;
	}

	/* Reads what arrived after the mailbox was read. */
	status = read_arrived(descriptor, info.st_size, &tail, &tail_length);
	if (status != 0) {
		close(descriptor);
		return -1;
	}

	/* Makes the temporary files that hold what stays and what moves. */
	kept_out = mx_tempfile(&kept_path);
	if (kept_out == NULL) {
		free(tail);
		close(descriptor);
		return -1;
	}

	/* Makes the file for the messages that move. */
	moved_out = mx_tempfile(&moved_path);
	if (moved_out == NULL) {
		discard_temporary(kept_out, kept_path);
		free(tail);
		close(descriptor);
		return -1;
	}

	/* Writes the messages that stay and those that move. */
	status = save_messages(destinations, kept_out, moved_out, kept, moved);

	/* Adds what arrived; its first empty line is left out, because an empty line already ends the last message. */
	tail_start = 0;
	if (tail_length > 0 && tail[0] == '\n')
		tail_start = 1;

	/* Writes what arrived after the messages that stay. */
	if (status == 0 && tail_length > tail_start)
		fwrite(tail + tail_start, 1, tail_length - tail_start, kept_out);

	/* Makes sure all of it was written. */
	if (status == 0)
		status = finish_stream(kept_out);

	/* Puts the moved messages in the mbox before the mailbox is changed, so that none is lost. */
	if (status == 0 && *moved > 0)
		status = move_to_mbox(moved_out);

	/* Gives back the file of the moved messages, and stops if they could not be moved. */
	discard_temporary(moved_out, moved_path);
	if (status != 0) {
		discard_temporary(kept_out, kept_path);
		free(tail);
		close(descriptor);
		return -1;
	}

	/* Writes the mailbox, which goes when nothing is left and keep is not set. */
	empty = (*kept == 0 && tail_length <= tail_start);
	status = store_mailbox(descriptor, &info, kept_out, empty);
	close(descriptor);
	free(tail);

	/* Keeps the temporary file when the mailbox could not be written, so that the mail is not lost. */
	if (status != 0) {
		fprintf(stderr, "mailx: %s: the remaining mail is kept in %s\n", mx_box.path, kept_path);
		fclose(kept_out);
		free(kept_path);
		return -1;
	}

	/* Gives back the temporary file. */
	discard_temporary(kept_out, kept_path);

	/* Succeeded: the mailbox is written. */
	return 0;
}

/* Checks that the file locked for writing is the mailbox that was read and has not become shorter; gives 0, or -1 after a diagnostic. */
static int
check_unchanged(
	int descriptor,
	struct stat *info)
{
	uid_t owner;
	int status;
	int owner_known;
	int is_regular;
	int changed;

	/* Looks at the file. */
	status = fstat(descriptor, info);
	if (status != 0) {
		fprintf(stderr, "mailx: %s: %s\n", mx_box.path, strerror(errno));
		return -1;
	}

	/* A file that is another file than the one that was read, or is not owned by the user, is not written over. */
	changed = 0;
	is_regular = S_ISREG(info->st_mode);
	if (!is_regular)
		changed = 1;

	/* A file with another device or number is another file. */
	if (info->st_dev != box_device || info->st_ino != box_inode)
		changed = 1;

	/* A system mailbox that another user owns is not written. */
	if (mx_box.system) {
		owner_known = expected_owner(login_of_path(mx_box.path), &owner);
		if (owner_known != 0 || info->st_uid != owner)
			changed = 1;
	}

	/* A file that has become shorter was rewritten by someone else. */
	if (info->st_size < mx_box.original_size)
		changed = 1;

	/* Reports a mailbox that is not safe to write. */
	if (changed) {
		fprintf(stderr, "mailx: %s: changed by another program, not saved\n", mx_box.path);
		return -1;
	}

	/* Succeeded: the mailbox is as it was read, or longer. */
	return 0;
}

/* Reads the bytes a file has beyond the length the mailbox had when it was read; the caller frees them. */
static int
read_arrived(
	int descriptor,
	off_t size,
	char **tail,
	size_t *tail_length)
{
	ssize_t got;
	size_t wanted;
	size_t have;

	/* Nothing arrived when the file is as long as it was. */
	*tail = NULL;
	*tail_length = 0;
	if (size <= mx_box.original_size)
		return 0;

	/* Reads the new part, going on after a short read. */
	wanted = (size_t)(size - mx_box.original_size);
	*tail = mx_alloc(wanted);
	have = 0;
	got = pread(descriptor, *tail, wanted, mx_box.original_size);
	while (got > 0) {
		have += (size_t)got;
		if (have >= wanted)
			break;

		/* Reads what is still missing. */
		got = pread(descriptor, *tail + have, wanted - have, mx_box.original_size + (off_t)have);
	}

	/* Reports a read that ended short. */
	if (have != wanted) {
		fprintf(stderr, "mailx: %s: %s\n", mx_box.path, strerror(errno));
		free(*tail);
		*tail = NULL;
		return -1;
	}

	/* Gives the length that was read. */
	*tail_length = have;

	/* Succeeded: the new part is read. */
	return 0;
}

/* Flushes a stream; gives 0, or -1 if anything written to it was lost. */
static int
finish_stream(
	FILE *stream)
{
	int status;
	int failed;

	/* Sends what is buffered. */
	status = fflush(stream);
	if (status != 0)
		return -1;

	/* Reports an earlier write that failed. */
	failed = ferror(stream);
	if (failed)
		return -1;

	/* Succeeded: everything written reached the stream. */
	return 0;
}

/* Closes a temporary stream and removes its file. */
static void
discard_temporary(
	FILE *stream,
	char *path)
{
	/* Gives the stream and the file back. */
	fclose(stream);
	unlink(path);
	free(path);
}

/* Puts the messages of a stream in the mbox, at the end or at the head as the append variable says; gives 0, or -1 after a diagnostic. */
static int
move_to_mbox(
	FILE *moved)
{
	const char *setting;
	char *mbox;
	int status;

	/* Finds the mbox. */
	mbox = mbox_path();
	if (mbox == NULL) {
		fprintf(stderr, "mailx: there is no mbox\n");
		return -1;
	}

	/* Appends or puts at the head. */
	setting = mx_var_get("append");
	if (setting != NULL)
		status = mbox_append_stream(mbox, moved);
	else
		status = mbox_prepend_stream(mbox, moved);

	/* Reports an mbox that could not be written. */
	if (status != 0) {
		fprintf(stderr, "mailx: %s: %s\n", mbox, strerror(errno));
		free(mbox);
		return -1;
	}

	/* Gives back the path of the mbox. */
	free(mbox);

	/* Succeeded: the messages are in the mbox. */
	return 0;
}

/* Writes what is left of the mailbox into the locked file, or removes the file when nothing is left; gives 0 or -1 with errno set. */
static int
store_mailbox(
	int descriptor,
	const struct stat *info,
	FILE *kept_out,
	int empty)
{
	const char *setting;
	off_t offset;
	int status;

	/* The file goes when nothing is left and keep is not set. */
	setting = mx_var_get("keep");
	if (empty && setting == NULL) {
		status = unlink(mx_box.path);
		if (status != 0)
			return -1;

		/* Succeeded: the file is removed. */
		return 0;
	}

	/* A system mailbox that has another name is replaced by a new file with one name. */
	if (mx_box.system && info->st_nlink > 1) {
		status = replace_by_rename(mx_box.path, kept_out);
		if (status != 0)
			return -1;

		/* Says that the extra names were cut off. */
		fprintf(stderr, "mailx: %s: extra links removed\n", mx_box.path);
		return 0;
	}

	/* Any other file is written over from its start. */
	status = ftruncate(descriptor, 0);
	if (status != 0)
		return -1;

	/* Starts writing at the head of the file. */
	offset = lseek(descriptor, 0, SEEK_SET);
	if (offset < 0)
		return -1;

	/* Writes what is left. */
	status = copy_stream_to_descriptor(kept_out, descriptor);
	if (status != 0)
		return -1;

	/* Makes it safe on disk. */
	status = fsync(descriptor);
	if (status != 0)
		return -1;

	/* Succeeded: the file holds what is left. */
	return 0;
}

/* Writes the messages that stay to one stream and those that move to the mbox to another; gives 0 or -1. */
static int
save_messages(
	const enum destination *destinations,
	FILE *kept_out,
	FILE *moved_out,
	size_t *kept,
	size_t *moved)
{
	size_t index;
	int status;

	/* Writes each message to the stream its destination names. */
	*kept = 0;
	*moved = 0;
	for (index = 0;
	     index < mx_box.count;
	     index++) {
		if (destinations[index] == DEST_KEEP) {
			status = emit_message(kept_out, index, status_text(index));
			if (status != 0)
				return -1;

			/* Counts the message. */
			(*kept)++;
		} else if (destinations[index] == DEST_MBOX) {
			status = emit_message(moved_out, index, status_text(index));
			if (status != 0)
				return -1;

			/* Counts the message. */
			(*moved)++;
		}
	}

	/* Succeeded: every message is written. */
	return 0;
}

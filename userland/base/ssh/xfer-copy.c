/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copies of scp and sftp (xfer-copy.h).
 *
 * Each side of a copy is a connection, or NULL for this machine, so one
 * walk of a tree and one loop of requests serve all three directions.
 * The loop keeps a window of READ or WRITE requests in flight, bounded in
 * number and in bytes, and reads every reply before it closes a handle.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include "xfer-copy.h"

/* The requests in flight and the size of each when the caller gives none. */
#define COPY_REQUESTS		SFTP_CLIENT_REQUESTS
#define COPY_CHUNK		SFTP_CLIENT_CHUNK

/* The most bytes in flight at once, so the requests fit the client's output buffer. */
#define COPY_FLIGHT_BYTES	(2U * 1024U * 1024U)

/* The records of requests: the reads of one side and the writes of the other. */
#define COPY_RECORDS		(SFTP_CLIENT_REQUESTS * 2U)

/* The longest the loop sleeps between looks at the signals, in milliseconds. */
#define COPY_POLL_MS		250

/* The signals during one copy after which the requests in flight are abandoned. */
#define COPY_GIVE_UP		2U

/* No offset: the end of a file or the first failure not seen yet. */
#define COPY_NONE		(~(uint64_t)0)

/* The largest offset this machine's files take. */
#define COPY_OFFSET_MAX		((uint64_t)0x7fffffffffffffffUL)

/* The kinds of a file as its attributes say. */
enum copy_kind {
	COPY_UNKNOWN,
	COPY_FILE,
	COPY_DIRECTORY,
	COPY_LINK,
	COPY_OTHER
};

/*
 * One call of xfer_get, xfer_put or xfer_relay: the two sides, the
 * signals counted before it started, whether anything failed, whether a
 * connection is gone, and the time the next request may start under the
 * rate limit.
 */
struct copy_context {
	const struct xfer_copy_options *options;
	struct xfer_link *source;
	struct xfer_link *target;
	unsigned stop_base;
	int failed;
	int broken;
	int64_t next_us;
};

/* One READ or WRITE in flight. */
struct copy_request {
	int active;
	int writing;
	uint32_t id;
	uint64_t offset;
	uint32_t length;
};

/*
 * One file being copied: the two open ends, how far the requests have
 * gone, where the source ended and where the first failure was, and the
 * requests in flight.  original is the destination's length before the
 * copy, which a failed copy never cuts below.
 */
struct copy_file {
	const char *from;
	const char *to;
	int source_fd;
	int target_fd;
	uint8_t source_handle[XFER_HANDLE_MAX];
	size_t source_handle_size;
	uint8_t target_handle[XFER_HANDLE_MAX];
	size_t target_handle_size;
	int target_regular;
	uint64_t original;
	int original_known;
	uint64_t size;
	int size_known;
	uint64_t next_offset;
	uint64_t eof_at;
	uint64_t failed_at;
	uint64_t written_end;
	uint64_t done;
	unsigned window;
	unsigned chunk;
	unsigned reading;
	unsigned writing;
	size_t flight_bytes;
	int failed;
	uint8_t *buffer;
	struct copy_request requests[COPY_RECORDS];
	struct xfer_progress progress;
};

static int copy_run(struct copy_context *context, const char *from, const char *to);
static void copy_source(struct copy_context *context, const char *from, const char *to, int to_is_directory, int to_exists, int home);
static void copy_entry(struct copy_context *context, const char *from, const char *to, const struct ssh_sftp_attrs *attrs, unsigned depth);
static void copy_directory(struct copy_context *context, const char *from, const char *to, const struct ssh_sftp_attrs *attrs, unsigned depth);
static void copy_child(struct copy_context *context, const char *from, const char *to, const struct xfer_entry *entry, char *child_from, char *child_to, unsigned depth);
static void copy_pass_over(struct copy_context *context, const char *path);
static void copy_directory_attrs(struct copy_context *context, const char *to, const struct ssh_sftp_attrs *attrs, int created, uint32_t mode);
static void copy_file(struct copy_context *context, const char *from, const char *to, const struct ssh_sftp_attrs *attrs);
static int copy_open_source(struct copy_context *context, struct copy_file *file, struct ssh_sftp_attrs *attrs);
static int copy_open_target(struct copy_context *context, struct copy_file *file, const struct ssh_sftp_attrs *attrs);
static int copy_pump(struct copy_context *context, struct copy_file *file);
static void copy_issue(struct copy_context *context, struct copy_file *file);
static void copy_issue_read(struct copy_context *context, struct copy_file *file, uint64_t offset, uint32_t length);
static void copy_issue_write(struct copy_context *context, struct copy_file *file, uint64_t offset, const uint8_t *data, size_t size);
static int copy_issue_local(struct copy_context *context, struct copy_file *file);
static int copy_target_ready(struct copy_context *context);
static int copy_replies(struct copy_context *context, struct copy_file *file, int *progressed);
static void copy_reply(struct copy_context *context, struct copy_file *file, int writing, const struct sftp_client_reply *reply);
static void copy_data(struct copy_context *context, struct copy_file *file, uint64_t offset, uint32_t length, const struct sftp_client_reply *reply);
static void copy_deliver(struct copy_context *context, struct copy_file *file, uint64_t offset, const uint8_t *data, size_t size);
static struct copy_request *copy_record(struct copy_file *file);
static int copy_wait_ms(struct copy_context *context);
static void copy_charge(struct copy_context *context, size_t bytes);
static uint64_t copy_contiguous(const struct copy_file *file);
static void copy_finish_local(struct copy_context *context, struct copy_file *file, const struct ssh_sftp_attrs *attrs, int complete);
static void copy_finish_remote(struct copy_context *context, struct copy_file *file, const struct ssh_sftp_attrs *attrs, int complete);
static void copy_close_source(struct copy_context *context, struct copy_file *file);
static void copy_fail_file(struct copy_context *context, struct copy_file *file, struct xfer_link *link, const char *path, int error, uint64_t offset);
static int copy_stopped(const struct copy_context *context);
static int copy_abandoned(const struct copy_context *context);
static void copy_report(struct copy_context *context, struct xfer_link *link, const char *path, int error);
static void copy_report_text(struct copy_context *context, const char *path, const char *reason, const uint8_t *detail, size_t detail_size);
static int copy_stat(struct xfer_link *link, const char *path, int follow, struct ssh_sftp_attrs *attrs);
static void copy_attrs_of(const struct stat *status, struct ssh_sftp_attrs *attrs);
static enum copy_kind copy_kind_of(const struct ssh_sftp_attrs *attrs);
static int copy_list(struct xfer_link *link, const char *path, struct xfer_list *list);
static int copy_list_local(const char *path, struct xfer_list *list);
static int copy_mkdir(struct xfer_link *link, const char *path, uint32_t mode);
static int copy_chmod(struct xfer_link *link, const char *path, uint32_t mode);
static int copy_set_times(struct xfer_link *link, const char *path, const struct ssh_sftp_attrs *attrs);

/*
 * Copies from a server to this machine.
 */
int
xfer_get(
	struct xfer_link *link,
	const char *from,
	const char *to,
	const struct xfer_copy_options *options)
{
	struct copy_context context;
	int error;

	/* The server is the source, this machine the target. */
	memset(&context, 0, sizeof(context));
	context.options = options;
	context.source = link;
	error = copy_run(&context, from, to);
	if (error != 0)
		return error;

	/* Succeeded: everything was copied. */
	return 0;
}

/*
 * Copies from this machine to a server.
 */
int
xfer_put(
	struct xfer_link *link,
	const char *from,
	const char *to,
	const struct xfer_copy_options *options)
{
	struct copy_context context;
	int error;

	/* This machine is the source, the server the target. */
	memset(&context, 0, sizeof(context));
	context.options = options;
	context.target = link;
	error = copy_run(&context, from, to);
	if (error != 0)
		return error;

	/* Succeeded: everything was copied. */
	return 0;
}

/*
 * Copies from one server to another through this machine.
 */
int
xfer_relay(
	struct xfer_link *source,
	const char *from,
	struct xfer_link *target,
	const char *to,
	const struct xfer_copy_options *options)
{
	struct copy_context context;
	int error;

	/* Both sides are servers. */
	memset(&context, 0, sizeof(context));
	context.options = options;
	context.source = source;
	context.target = target;
	error = copy_run(&context, from, to);
	if (error != 0)
		return error;

	/* Succeeded: everything was copied. */
	return 0;
}

/* Expands the source, looks at the destination and copies each match. */
static int
copy_run(
	struct copy_context *context,
	const char *from,
	const char *to)
{
	struct ssh_sftp_attrs attrs;
	struct xfer_list matches;
	const char *source_path;
	const char *target_path;
	size_t index;
	size_t length;
	int to_exists;
	int to_is_directory;
	int home;
	int same;
	int stopped;
	int error;
	enum copy_kind kind;

	/* Only signals from now on stop this copy. */
	context->stop_base = xfer_link_stop_requests();
	memset(&matches, 0, sizeof(matches));
	memset(&attrs, 0, sizeof(attrs));
	home = 0;

	/* The destination as its side takes it. */
	target_path = to;
	if (context->target != NULL) {
		error = xfer_path_from_home(to, &target_path);
		if (error != 0) {
			copy_report_text(context, to, "\"~user\" is not supported", NULL, 0);
			return EIO;
		}
	}

	/* The sources: the matches of a remote pattern, or the one local path. */
	if (context->source != NULL) {
		error = xfer_path_from_home(from, &source_path);
		if (error != 0) {
			copy_report_text(context, from, "\"~user\" is not supported", NULL, 0);
			return EIO;
		}

		/* "~" and "~/" keep the home directory's own name. */
		length = strlen(from);
		while (length > 1U && from[length - 1U] == '/')
			length--;

		/* "~" or "~/": the home directory itself. */
		same = strncmp(from, "~", length);
		if (length == 1U && same == 0)
			home = 1;

		/* Expands the wildcards. */
		error = xfer_remote_match(context->source, source_path, &matches);
		if (matches.refused)
			copy_report_text(context, from, "refused a name the server sent", NULL, 0);

		/* A pattern that matched nothing ends here. */
		if (error != 0) {
			copy_report(context, context->source, from, error);
			xfer_list_free(&matches);
			if (context->broken)
				return EPIPE;

			/* The pattern failed and said why. */
			return EIO;
		}
	} else {
		length = strlen(from);
		error = xfer_list_add(&matches, (const uint8_t *)from, length, NULL, 0, &attrs);
		if (error != 0) {
			copy_report(context, NULL, from, error);
			return EIO;
		}
	}

	/* What the destination is now. */
	to_exists = 0;
	to_is_directory = 0;
	error = copy_stat(context->target, target_path, 1, &attrs);
	if (error == EPIPE)
		copy_report(context, context->target, to, error);

	/* Notes whether there is one, and whether it is a directory. */
	if (error == 0) {
		to_exists = 1;
		kind = copy_kind_of(&attrs);
		if (kind == COPY_DIRECTORY)
			to_is_directory = 1;
	}

	/* Several sources need a directory to go into. */
	if (matches.count > 1U &&
	    !to_is_directory &&
	    !context->broken) {
		copy_report(context, NULL, to, ENOTDIR);
		xfer_list_free(&matches);
		return EIO;
	}

	/* Copies each source until a signal or a lost connection. */
	for (index = 0; index < matches.count; index++) {
		stopped = copy_stopped(context);
		if (context->broken || stopped)
			break;

		/* Copies this match. */
		copy_source(context, matches.entries[index].name, target_path, to_is_directory, to_exists, home);
	}

	/* Releases the matches. */
	xfer_list_free(&matches);

	/* Reports how the copy ended. */
	if (context->broken)
		return EPIPE;

	/* A lost connection is reported before a signal. */
	stopped = copy_stopped(context);
	if (stopped)
		return EINTR;

	/* Something failed on the way. */
	if (context->failed)
		return EIO;

	/* Succeeded: everything was copied. */
	return 0;
}

/* Copies one source argument or match: decides the name it takes at the destination. */
static void
copy_source(
	struct copy_context *context,
	const char *from,
	const char *to,
	int to_is_directory,
	int to_exists,
	int home)
{
	struct ssh_sftp_attrs attrs;
	char resolved[XFER_PATH_MAX + 1U];
	char joined[XFER_PATH_MAX + 1U];
	const char *name;
	size_t name_size;
	enum copy_kind kind;
	int usable;
	int error;

	/* The source as it is, a link followed. */
	error = copy_stat(context->source, from, 1, &attrs);
	if (error != 0) {
		copy_report(context, context->source, from, error);
		return;
	}

	/* Only files, and directories with -r, are copied. */
	kind = copy_kind_of(&attrs);
	if (kind != COPY_FILE &&
	    !(kind == COPY_DIRECTORY && context->options->recurse)) {
		copy_report_text(context, from, "not a regular file", NULL, 0);
		return;
	}

	/* The last name of the source; the home directory's is asked of the server. */
	xfer_last_name(from, &name, &name_size);
	if (home && context->source != NULL) {
		error = xfer_remote_realpath(context->source, from, resolved, sizeof(resolved));
		if (error != 0) {
			copy_report(context, context->source, from, error);
			return;
		}

		/* The server's name is checked like any other. */
		xfer_last_name(resolved, &name, &name_size);
		if (name_size > 0) {
			usable = xfer_entry_name_check((const uint8_t *)name, name_size);
			if (usable != 0) {
				copy_report_text(context, from, "refused a name the server sent", NULL, 0);
				return;
			}
		}
	}

	/* Into a directory the source keeps its name; "." and "/" give their contents. */
	if (to_is_directory && name_size > 0) {
		error = xfer_path_join(to, name, name_size, joined, sizeof(joined));
		if (error != 0) {
			copy_report(context, NULL, to, error);
			return;
		}

		/* The destination is the joined path. */
		to = joined;
	} else if (kind == COPY_DIRECTORY &&
		   to_exists &&
		   !to_is_directory) {
		copy_report(context, NULL, to, ENOTDIR);
		return;
	}

	/* Copies it. */
	copy_entry(context, from, to, &attrs, 0);
}

/* Copies one file or directory to the path to. */
static void
copy_entry(
	struct copy_context *context,
	const char *from,
	const char *to,
	const struct ssh_sftp_attrs *attrs,
	unsigned depth)
{
	enum copy_kind kind;

	/* A directory is walked, a file copied; anything else is named and left. */
	kind = copy_kind_of(attrs);
	if (kind == COPY_DIRECTORY) {
		copy_directory(context, from, to, attrs, depth);
	} else if (kind == COPY_FILE) {
		copy_file(context, from, to, attrs);
	} else if (depth > 0) {
		copy_pass_over(context, from);
	} else {
		copy_report_text(context, from, "not a regular file", NULL, 0);
	}
}

/* Makes the destination directory and copies every entry of the source into it. */
static void
copy_directory(
	struct copy_context *context,
	const char *from,
	const char *to,
	const struct ssh_sftp_attrs *attrs,
	unsigned depth)
{
	struct ssh_sftp_attrs existing;
	struct xfer_list list;
	int made;
	char *child_from;
	char *child_to;
	uint32_t mode;
	size_t index;
	enum copy_kind kind;
	size_t from_size;
	int abandoned;
	int created;
	int stopped;
	int error;

	/* A tree deeper than the limit is likely a loop of links. */
	if (depth >= XFER_DEPTH_MAX) {
		copy_report_text(context, from, "directory tree too deep", NULL, 0);
		return;
	}

	/* The permissions the new directory is to have. */
	mode = 0777U;
	if ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0)
		mode = attrs->permissions & 0777U;

	/* The directory is there, or is made open to the owner until it is filled. */
	created = 0;
	error = copy_stat(context->target, to, 1, &existing);
	if (error == ENOENT) {
		made = copy_mkdir(context->target, to, mode | 0700U);
		error = made;
		if (made == 0) {
			created = 1;
		} else if (made != EPIPE && made != EINTR) {
			/* Another may have made it meanwhile; if not, mkdir's reason is the one. */
			error = copy_stat(context->target, to, 1, &existing);
			if (error != 0)
				error = made;
		}
	}

	/* What is there must be a directory. */
	if (error != 0) {
		copy_report(context, context->target, to, error);
		return;
	}

	/* A file or other thing in its place stops this tree. */
	if (!created) {
		kind = copy_kind_of(&existing);
		if (kind != COPY_DIRECTORY) {
			copy_report(context, NULL, to, ENOTDIR);
			return;
		}
	}

	/* The room for the path of an entry in the source. */
	child_from = malloc(XFER_PATH_MAX + 1U);
	if (child_from == NULL) {
		copy_report(context, NULL, from, ENOMEM);
		return;
	}

	/* And for its path in the destination. */
	child_to = malloc(XFER_PATH_MAX + 1U);
	if (child_to == NULL) {
		free(child_from);
		copy_report(context, NULL, from, ENOMEM);
		return;
	}

	/* Says which directory is being copied. */
	if (context->options->entering != NULL) {
		printf("%s ", context->options->entering);
		from_size = strlen(from);
		xfer_print_name(stdout, (const uint8_t *)from, from_size);
		fputc('\n', stdout);
		(void)fflush(stdout);
	}

	/* Lists the source; a listing that failed is not copied. */
	memset(&list, 0, sizeof(list));
	error = copy_list(context->source, from, &list);
	if (error == E2BIG)
		copy_report_text(context, from, "too many entries", NULL, 0);
	else if (error != 0)
		copy_report(context, context->source, from, error);

	/* Copies every entry until a signal or a lost connection. */
	for (index = 0; error == 0 && index < list.count; index++) {
		stopped = copy_stopped(context);
		if (context->broken || stopped)
			break;

		/* Copies this entry. */
		copy_child(context, from, to, &list.entries[index], child_from, child_to, depth);
	}

	/* Releases the list and the paths. */
	xfer_list_free(&list);
	free(child_from);
	free(child_to);

	/* The mode and the times go on once the contents are in. */
	abandoned = copy_abandoned(context);
	if (!context->broken && !abandoned)
		copy_directory_attrs(context, to, attrs, created, mode);
}

/* Copies one entry of a directory, after checking its name. */
static void
copy_child(
	struct copy_context *context,
	const char *from,
	const char *to,
	const struct xfer_entry *entry,
	char *child_from,
	char *child_to,
	unsigned depth)
{
	struct ssh_sftp_attrs attrs;
	enum copy_kind kind;
	int usable;
	int error;

	/* Passes over "." and "..", refuses a name that would leave the directory. */
	usable = xfer_entry_name_check((const uint8_t *)entry->name, entry->name_size);
	if (usable == EAGAIN)
		return;

	/* A name that would leave the directory is refused. */
	if (usable != 0) {
		copy_report_text(context, from, "refused a name the server sent", (const uint8_t *)entry->name, entry->name_size);
		return;
	}

	/* The two paths of the entry. */
	error = xfer_path_join(from, entry->name, entry->name_size, child_from, XFER_PATH_MAX + 1U);
	if (error == 0)
		error = xfer_path_join(to, entry->name, entry->name_size, child_to, XFER_PATH_MAX + 1U);

	/* A path too long for the protocol ends this entry. */
	if (error != 0) {
		copy_report(context, NULL, from, error);
		return;
	}

	/* What kind it is, asked for when the listing did not say. */
	attrs = entry->attrs;
	kind = copy_kind_of(&attrs);
	if (kind == COPY_UNKNOWN) {
		error = copy_stat(context->source, child_from, 0, &attrs);
		if (error != 0) {
			copy_report(context, context->source, child_from, error);
			return;
		}

		/* The kind the file itself says. */
		kind = copy_kind_of(&attrs);
	}

	/* A link is followed (scp) or left (sftp); none is ever made here. */
	if (kind == COPY_LINK) {
		if (!context->options->follow_links) {
			copy_pass_over(context, child_from);
			return;
		}

		/* Takes what the link names. */
		error = copy_stat(context->source, child_from, 1, &attrs);
		if (error != 0) {
			copy_report(context, context->source, child_from, error);
			return;
		}
	}

	/* Copies it one level deeper. */
	copy_entry(context, child_from, child_to, &attrs, depth + 1U);
}

/* Gives a directory its mode and times after its contents. */
static void
copy_directory_attrs(
	struct copy_context *context,
	const char *to,
	const struct ssh_sftp_attrs *attrs,
	int created,
	uint32_t mode)
{
	struct ssh_sftp_attrs made;
	uint32_t wanted;
	int error;

	/* With -p the source's bits and times; setuid, setgid and sticky are left out. */
	if (context->options->preserve) {
		error = 0;
		if ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0)
			error = copy_chmod(context->target, to, mode);

		/* The times, once the mode is in. */
		if (error == 0 && (attrs->flags & SSH_FILEXFER_ATTR_ACMODTIME) != 0)
			error = copy_set_times(context->target, to, attrs);

		/* Reports what could not be set. */
		if (error != 0)
			copy_report(context, context->target, to, error);

		/* With -p nothing more is changed. */
		return;
	}

	/* Without -p only the owner bits added while it was filled are taken back. */
	if (!created || (mode & 0700U) == 0700U)
		return;

	/* Asks what the directory has now. */
	error = copy_stat(context->target, to, 1, &made);
	if (error == 0 && (made.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0) {
		wanted = made.permissions & 0777U & ~(0700U & ~mode);
		error = copy_chmod(context->target, to, wanted);
	}

	/* A directory left more open than its source is worth a line. */
	if (error != 0)
		copy_report(context, context->target, to, error);
}

/* Copies one regular file. */
static void
copy_file(
	struct copy_context *context,
	const char *from,
	const char *to,
	const struct ssh_sftp_attrs *attrs)
{
	struct ssh_sftp_attrs source_attrs;
	struct copy_file *file;
	const char *name;
	size_t name_size;
	uint64_t total;
	int complete;
	int result;
	int error;

	/* The state of one file is large for the stack of a deep walk. */
	file = malloc(sizeof(*file));
	if (file == NULL) {
		copy_report(context, NULL, from, ENOMEM);
		return;
	}

	/* Starts with nothing open and nothing seen. */
	memset(file, 0, sizeof(*file));
	file->from = from;
	file->to = to;
	file->source_fd = -1;
	file->target_fd = -1;
	file->eof_at = COPY_NONE;
	file->failed_at = COPY_NONE;
	file->window = context->options->requests;
	if (file->window == 0 || file->window > COPY_REQUESTS)
		file->window = COPY_REQUESTS;

	/* How much each request asks for. */
	file->chunk = context->options->chunk;
	if (file->chunk == 0)
		file->chunk = COPY_CHUNK;

	/* A larger request than the server's limit is cut down. */
	if (file->chunk > SSH_SFTP_READ_MAX)
		file->chunk = SSH_SFTP_READ_MAX;

	/* The source first, so a missing one creates nothing. */
	source_attrs = *attrs;
	error = copy_open_source(context, file, &source_attrs);
	if (error != 0) {
		free(file);
		return;
	}

	/* Then the destination. */
	error = copy_open_target(context, file, &source_attrs);
	if (error != 0) {
		copy_close_source(context, file);
		free(file->buffer);
		free(file);
		return;
	}

	/* Moves the data. */
	xfer_last_name(from, &name, &name_size);
	if (name_size == 0)
		name = from;

	/* The progress line of the file. */
	total = 0;
	if (file->size_known)
		total = file->size;

	/* Shows the line while the data moves. */
	xfer_progress_start(&file->progress, name, total, file->next_offset, context->options->quiet);
	result = copy_pump(context, file);
	xfer_progress_end(&file->progress);
	complete = 0;
	if (result == 0 &&
	    !file->failed &&
	    file->eof_at != COPY_NONE)
		complete = 1;

	/* Cuts, sets the attributes and closes. */
	if (context->target != NULL)
		copy_finish_remote(context, file, &source_attrs, complete);
	else
		copy_finish_local(context, file, &source_attrs, complete);

	/* Closes the source and releases the state. */
	copy_close_source(context, file);
	free(file->buffer);
	free(file);
}

/* Opens the source; for a local one, attrs become the open file's own. */
static int
copy_open_source(
	struct copy_context *context,
	struct copy_file *file,
	struct ssh_sftp_attrs *attrs)
{
	struct stat status;
	int failed;
	int error;

	/* A remote source is opened for reading. */
	if (context->source != NULL) {
		error = xfer_remote_open(context->source, file->from, SSH_FXF_READ, NULL, file->source_handle, &file->source_handle_size);
		if (error != 0) {
			copy_report(context, context->source, file->from, error);
			return error;
		}

		/* A size of 0 may only mean the server does not know it. */
		if ((attrs->flags & SSH_FILEXFER_ATTR_SIZE) != 0 && attrs->size > 0) {
			file->size = attrs->size;
			file->size_known = 1;
		}

		/* Succeeded: the handle is open. */
		return 0;
	}

	/* A local one without blocking on a FIFO. */
	file->source_fd = open(file->from, O_RDONLY | O_NONBLOCK | O_NOCTTY);
	if (file->source_fd < 0) {
		error = errno;
		copy_report(context, NULL, file->from, error);
		return error;
	}

	/* Only a regular file is read. */
	failed = fstat(file->source_fd, &status);
	if (failed != 0 || !S_ISREG(status.st_mode)) {
		copy_report_text(context, file->from, "not a regular file", NULL, 0);
		(void)close(file->source_fd);
		file->source_fd = -1;
		return EINVAL;
	}

	/* The attributes and the size of what was opened. */
	copy_attrs_of(&status, attrs);
	file->size = (uint64_t)status.st_size;
	if (file->size > 0)
		file->size_known = 1;

	/* The buffer the pieces are read into. */
	file->buffer = malloc(file->chunk);
	if (file->buffer == NULL) {
		copy_report(context, NULL, file->from, ENOMEM);
		(void)close(file->source_fd);
		file->source_fd = -1;
		return ENOMEM;
	}

	/* Succeeded: the file is open for reading. */
	return 0;
}

/*
 * Opens the destination without emptying it, notes its length and kind,
 * and starts after it when the copy continues one.
 */
static int
copy_open_target(
	struct copy_context *context,
	struct copy_file *file,
	const struct ssh_sftp_attrs *attrs)
{
	struct ssh_sftp_attrs wanted;
	struct ssh_sftp_attrs present;
	struct stat status;
	enum copy_kind kind;
	uint32_t mode;
	int failed;
	int error;

	/*
	 * The mode a new file gets: the source's permission bits under the umask,
	 * and on this machine the owner's write bit too, as scp(1) does.
	 */
	mode = 0666U;
	if ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0)
		mode = attrs->permissions & 0777U;

	/* Opens it on its side. */
	if (context->target != NULL) {
		/* The server applies its umask to these bits. */
		memset(&wanted, 0, sizeof(wanted));
		wanted.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
		wanted.permissions = mode;
		error = xfer_remote_open(context->target, file->to, SSH_FXF_WRITE | SSH_FXF_CREAT, &wanted, file->target_handle, &file->target_handle_size);
		if (error != 0) {
			copy_report(context, context->target, file->to, error);
			return error;
		}

		/* What was there; a server that will not tell leaves it unknown. */
		file->target_regular = -1;
		error = xfer_remote_fstat(context->target, file->target_handle, file->target_handle_size, &present);
		if (error == 0 && (present.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0) {
			file->target_regular = 0;
			kind = copy_kind_of(&present);
			if (kind == COPY_FILE)
				file->target_regular = 1;
		}

		/* The length before the copy. */
		if (error == 0 && (present.flags & SSH_FILEXFER_ATTR_SIZE) != 0) {
			file->original = present.size;
			file->original_known = 1;
		}
	} else {
		/* Without O_TRUNC, so a file copied onto itself is not emptied. */
		file->target_fd = open(file->to, O_WRONLY | O_CREAT | O_NOCTTY, (mode_t)(mode | S_IWUSR));
		if (file->target_fd < 0) {
			error = errno;
			copy_report(context, NULL, file->to, error);
			return error;
		}

		/* Only a regular file is written at offsets and cut. */
		failed = fstat(file->target_fd, &status);
		file->target_regular = 0;
		if (failed == 0 && S_ISREG(status.st_mode)) {
			file->target_regular = 1;
			file->original = (uint64_t)status.st_size;
			file->original_known = 1;
		} else {
			/* A pipe or a device takes the data in order, one request at a time. */
			file->window = 1U;
		}
	}

	/* A continued copy starts where the destination ends. */
	if (context->options->append &&
	    file->original_known &&
	    file->target_regular != 0) {
		if ((attrs->flags & SSH_FILEXFER_ATTR_SIZE) != 0 && file->original > attrs->size) {
			copy_report_text(context, file->to, "larger than the source", NULL, 0);
			if (context->target != NULL)
				(void)xfer_remote_close(context->target, file->target_handle, file->target_handle_size);
			else
				(void)close(file->target_fd);

			/* Refuses to continue a copy past the end of the source. */
			return EINVAL;
		}

		/* Both the requests and the count of bytes start there. */
		file->next_offset = file->original;
		file->done = file->original;
	}

	/* Succeeded: the destination is open. */
	return 0;
}

/*
 * Keeps requests in flight until the source ends or a failure or signal
 * stops it, and reads every reply.  Returns 0, EINTR (given up on a second
 * signal) or EPIPE.
 */
static int
copy_pump(
	struct copy_context *context,
	struct copy_file *file)
{
	struct xfer_link *links[2];
	unsigned count;
	int progressed;
	int abandoned;
	int stopped;
	int error;
	int wait_ms;

	/* The connections the loop waits on. */
	count = 0;
	if (context->source != NULL) {
		links[count] = context->source;
		count++;
	}

	/* The destination's, when it is a server. */
	if (context->target != NULL) {
		links[count] = context->target;
		count++;
	}

	/* Issues, takes replies and waits. */
	for (;;) {
		abandoned = copy_abandoned(context);
		if (abandoned)
			return EINTR;

		/* Sends what the window allows. */
		copy_issue(context, file);
		if (context->broken)
			return EPIPE;

		/* With nothing in flight the file is done, failed, stopped or waiting for the rate. */
		if (file->reading == 0 && file->writing == 0) {
			stopped = copy_stopped(context);
			if (file->failed || stopped)
				break;

			/* The source ended and everything before its end is asked for. */
			if (file->eof_at != COPY_NONE && file->next_offset >= file->eof_at)
				break;
		}

		/* Takes what has arrived. */
		error = copy_replies(context, file, &progressed);
		if (error != 0) {
			copy_report(context, NULL, file->from, EPIPE);
			return EPIPE;
		}

		/* Waits when nothing arrived. */
		if (!progressed) {
			wait_ms = copy_wait_ms(context);
			error = xfer_link_poll(links, count, wait_ms);
			if (error != 0) {
				copy_report(context, NULL, file->from, error);
				context->broken = 1;
				return EPIPE;
			}
		}
	}

	/* Succeeded: every request issued has been answered. */
	return 0;
}

/* Sends the requests the window, the rate and the source allow. */
static void
copy_issue(
	struct copy_context *context,
	struct copy_file *file)
{
	int64_t now;
	int stopped;
	int ready;
	int sent;

	/* Sends one request after another while there is room for more. */
	while (!file->failed && !context->broken) {
		stopped = copy_stopped(context);
		if (stopped)
			break;

		/* Nothing is asked past the end of the source. */
		if (file->eof_at != COPY_NONE && file->next_offset >= file->eof_at)
			break;

		/* An offset past what a file can have ends the file. */
		if (file->next_offset > COPY_OFFSET_MAX - file->chunk) {
			copy_fail_file(context, file, NULL, file->from, EFBIG, file->next_offset);
			break;
		}

		/* The requests in flight stay within the client's output buffer. */
		if (file->flight_bytes + file->chunk > COPY_FLIGHT_BYTES)
			break;

		/* The rate limit holds the next request back. */
		if (context->options->limit_bytes != 0) {
			now = xfer_clock_us();
			if (now < context->next_us)
				break;
		}

		/* A remote source reads; a local one reads here and writes remotely. */
		if (context->source != NULL) {
			if (file->reading >= file->window)
				break;

			/* Past the known size one request at a time looks for the end. */
			if (file->size_known &&
		    file->next_offset >= file->size &&
		    file->reading > 0)
				break;

			/* Asks for the next piece. */
			copy_issue_read(context, file, file->next_offset, file->chunk);
			file->next_offset += file->chunk;
			copy_charge(context, file->chunk);
		} else {
			ready = copy_target_ready(context);
			if (file->writing >= file->window || !ready)
				break;

			/* Reads a piece here and sends it. */
			sent = copy_issue_local(context, file);
			if (!sent)
				break;
		}
	}
}

/* Queues a READ of the source. */
static void
copy_issue_read(
	struct copy_context *context,
	struct copy_file *file,
	uint64_t offset,
	uint32_t length)
{
	struct sftp_client *client;
	struct copy_request *record;
	int error;

	/* A record is free while the window bounds the requests. */
	record = copy_record(file);
	if (record == NULL) {
		copy_fail_file(context, file, context->source, file->from, EPROTO, offset);
		return;
	}

	/* Sends the request. */
	client = xfer_link_client(context->source);
	error = sftp_client_read(client, file->source_handle, file->source_handle_size, offset, length, &record->id);
	if (error != 0) {
		copy_fail_file(context, file, context->source, file->from, error, offset);
		return;
	}

	/* Counts it in flight. */
	record->active = 1;
	record->writing = 0;
	record->offset = offset;
	record->length = length;
	file->reading++;
	file->flight_bytes += length;
}

/* Queues a WRITE to the destination server. */
static void
copy_issue_write(
	struct copy_context *context,
	struct copy_file *file,
	uint64_t offset,
	const uint8_t *data,
	size_t size)
{
	struct sftp_client *client;
	struct copy_request *record;
	int error;

	/* A record is free while the window bounds the requests. */
	record = copy_record(file);
	if (record == NULL) {
		copy_fail_file(context, file, context->target, file->to, EPROTO, offset);
		return;
	}

	/* Sends the request; the data is copied into the client's buffer. */
	client = xfer_link_client(context->target);
	error = sftp_client_write(client, file->target_handle, file->target_handle_size, offset, data, size, &record->id);
	if (error != 0) {
		copy_fail_file(context, file, context->target, file->to, error, offset);
		return;
	}

	/* Counts it in flight and notes how far the writes reach. */
	record->active = 1;
	record->writing = 1;
	record->offset = offset;
	record->length = (uint32_t)size;
	file->writing++;
	file->flight_bytes += size;
	if (offset + size > file->written_end)
		file->written_end = offset + size;
}

/* Reads the next piece of a local source and sends it.  Returns 0 at the end or on a failure. */
static int
copy_issue_local(
	struct copy_context *context,
	struct copy_file *file)
{
	ssize_t got;

	/* Reads at the offset; an interrupted read is tried again. */
	do {
		got = pread(file->source_fd, file->buffer, file->chunk, (off_t)file->next_offset);
	} while (got < 0 && errno == EINTR);

	/* A read that fails ends the file. */
	if (got < 0) {
		copy_fail_file(context, file, NULL, file->from, errno, file->next_offset);
		return 0;
	}

	/* The end of the source. */
	if (got == 0) {
		file->eof_at = file->next_offset;
		return 0;
	}

	/* Sends what was read. */
	copy_issue_write(context, file, file->next_offset, file->buffer, (size_t)got);
	file->next_offset += (uint64_t)got;
	copy_charge(context, (size_t)got);

	/* Succeeded: one more piece is on its way. */
	return 1;
}

/* Reports whether the destination server can take another WRITE. */
static int
copy_target_ready(
	struct copy_context *context)
{
	struct sftp_client *client;
	size_t queued;
	unsigned room;

	/* A local destination is always ready. */
	if (context->target == NULL)
		return 1;

	/* The client must have a free slot and its buffer must not be full. */
	client = xfer_link_client(context->target);
	room = sftp_client_room(client);
	(void)sftp_client_output(client, &queued);
	if (room == 0 || queued >= COPY_FLIGHT_BYTES)
		return 0;

	/* Succeeded: there is room. */
	return 1;
}

/* Takes every reply that has arrived from both sides.  Returns 0 or EPIPE. */
static int
copy_replies(
	struct copy_context *context,
	struct copy_file *file,
	int *progressed)
{
	struct sftp_client_reply reply;
	int ready;
	int error;

	/* Writes are answered by the destination; a relay reads only when it can write on. */
	*progressed = 0;
	while (context->target != NULL) {
		error = xfer_link_next(context->target, &reply);
		if (error == EAGAIN)
			break;

		/* A broken stream ends the copy. */
		if (error != 0)
			return EPIPE;

		/* Handles the answer to a WRITE. */
		copy_reply(context, file, 1, &reply);
		*progressed = 1;
	}

	/* Reads are answered by the source. */
	while (context->source != NULL) {
		ready = copy_target_ready(context);
		if (!ready && !file->failed)
			break;

		/* Takes the next answer of the source. */
		error = xfer_link_next(context->source, &reply);
		if (error == EAGAIN)
			break;

		/* A broken stream ends the copy. */
		if (error != 0)
			return EPIPE;

		/* Handles the answer to a READ. */
		copy_reply(context, file, 0, &reply);
		*progressed = 1;
	}

	/* Succeeded: no more replies are waiting. */
	return 0;
}

/* Matches a reply with its request and takes what it says. */
static void
copy_reply(
	struct copy_context *context,
	struct copy_file *file,
	int writing,
	const struct sftp_client_reply *reply)
{
	struct xfer_link *link;
	struct copy_request *record;
	struct copy_request request;
	const char *path;
	unsigned index;
	int error;

	/* Finds the request of this id on this side. */
	record = NULL;
	for (index = 0; index < COPY_RECORDS; index++) {
		if (file->requests[index].active &&
		    file->requests[index].writing == writing &&
		    file->requests[index].id == reply->id) {
			record = &file->requests[index];
			break;
		}
	}

	/* The client refuses unknown ids, so this is an answer of an earlier request. */
	if (record == NULL)
		return;

	/* The request is answered. */
	request = *record;
	record->active = 0;
	file->flight_bytes -= request.length;
	if (writing) {
		file->writing--;
		link = context->target;
		path = file->to;
	} else {
		file->reading--;
		link = context->source;
		path = file->from;
	}

	/* A reply that could not be read fails the request. */
	if (reply->error != 0) {
		copy_fail_file(context, file, link, path, reply->error, request.offset);
		return;
	}

	/* A WRITE is done, or failed. */
	if (writing) {
		error = xfer_remote_status(link, reply);
		if (error != 0) {
			copy_fail_file(context, file, link, path, error, request.offset);
			return;
		}

		/* The bytes are on the server. */
		file->done += request.length;
		xfer_progress_update(&file->progress, file->done);
		return;
	}

	/* A READ ends with data, the end of the file or a failure. */
	if (reply->type == SSH_FXP_STATUS) {
		error = xfer_remote_status(link, reply);
		if (error == ENODATA) {
			if (request.offset < file->eof_at)
				file->eof_at = request.offset;

			/* The end of the file is not an answer with data. */
			return;
		}

		/* Anything else, an OK among them, is a failure. */
		if (error == 0)
			error = EPROTO;

		/* Records the failure of this request. */
		copy_fail_file(context, file, link, path, error, request.offset);
		return;
	}

	/* Takes the data. */
	copy_data(context, file, request.offset, request.length, reply);
}

/* Passes the data of a READ on and asks again for what a short answer left. */
static void
copy_data(
	struct copy_context *context,
	struct copy_file *file,
	uint64_t offset,
	uint32_t length,
	const struct sftp_client_reply *reply)
{
	/* An empty answer would be asked for for ever. */
	if (reply->data_size == 0) {
		copy_fail_file(context, file, NULL, file->from, EPROTO, offset);
		return;
	}

	/* After a failure nothing more is written, so no gap is left behind it. */
	if (file->failed) {
		if (offset < file->failed_at)
			file->failed_at = offset;

		/* Nothing is written after a failure. */
		return;
	}

	/* Data past the end of the file is dropped. */
	if (file->eof_at != COPY_NONE && offset >= file->eof_at)
		return;

	/* Writes it. */
	copy_deliver(context, file, offset, reply->data, reply->data_size);

	/* A short answer asks for the rest. */
	if (reply->data_size < length) {
		if (file->failed) {
			if (offset + reply->data_size < file->failed_at)
				file->failed_at = offset + reply->data_size;

			/* The rest is not asked for after a failure. */
			return;
		}

		/* The rest is one more request. */
		copy_issue_read(context, file, offset + reply->data_size, length - (uint32_t)reply->data_size);
	}
}

/* Writes data at offset to the destination. */
static void
copy_deliver(
	struct copy_context *context,
	struct copy_file *file,
	uint64_t offset,
	const uint8_t *data,
	size_t size)
{
	ssize_t sent;
	size_t written;
	int error;

	/* A server takes a WRITE. */
	if (context->target != NULL) {
		copy_issue_write(context, file, offset, data, size);
		return;
	}

	/* A local file takes the bytes at their offset; a pipe takes them in order. */
	written = 0;
	while (written < size) {
		if (file->target_regular)
			sent = pwrite(file->target_fd, data + written, size - written, (off_t)(offset + written));
		else
			sent = write(file->target_fd, data + written, size - written);

		/* An interrupted write is tried again. */
		if (sent < 0 && errno == EINTR)
			continue;

		/* A write that stops here fails the file. */
		if (sent <= 0) {
			/* A write that takes nothing is taken for a device error. */
			error = EIO;
			if (sent < 0)
				error = errno;

			/* Records where the file stopped being whole. */
			copy_fail_file(context, file, NULL, file->to, error, offset + written);
			return;
		}

		/* Counts what went in. */
		written += (size_t)sent;
	}

	/* The bytes are on this machine. */
	if (offset + size > file->written_end)
		file->written_end = offset + size;

	/* Counts the bytes and shows them. */
	file->done += size;
	xfer_progress_update(&file->progress, file->done);
}

/* Returns a record not in use, or NULL. */
static struct copy_request *
copy_record(
	struct copy_file *file)
{
	unsigned index;

	/* Looks for a free record. */
	for (index = 0; index < COPY_RECORDS; index++) {
		if (!file->requests[index].active)
			return &file->requests[index];
	}

	/* All are in flight. */
	return NULL;
}

/* Returns how long the loop may wait: until the rate allows the next request. */
static int
copy_wait_ms(
	struct copy_context *context)
{
	int64_t left;

	/* Without a limit the wait is for the signals only. */
	if (context->options->limit_bytes == 0)
		return COPY_POLL_MS;

	/* Wakes when the next request may go. */
	left = context->next_us - xfer_clock_us();
	if (left <= 0 || left / 1000 >= COPY_POLL_MS)
		return COPY_POLL_MS;

	/* Rounds up, so the loop does not wake before the time. */
	return (int)(left / 1000) + 1;
}

/* Moves the time of the next request on by the time bytes take under the limit. */
static void
copy_charge(
	struct copy_context *context,
	size_t bytes)
{
	int64_t now;

	/* Without a limit nothing is counted. */
	if (context->options->limit_bytes == 0)
		return;

	/* Time left unused is not saved up past one second. */
	now = xfer_clock_us();
	if (context->next_us < now - 1000000)
		context->next_us = now - 1000000;

	/* Moves the time on by what these bytes take. */
	context->next_us += (int64_t)((uint64_t)bytes * 1000000U / context->options->limit_bytes);
}

/* Returns the end of the part written from the start without a gap. */
static uint64_t
copy_contiguous(
	const struct copy_file *file)
{
	uint64_t end;
	unsigned index;

	/* Nothing past what was asked for, the source's end or the first failure. */
	end = file->next_offset;
	if (file->eof_at < end)
		end = file->eof_at;

	/* Nor past the first failure. */
	if (file->failed_at < end)
		end = file->failed_at;

	/* Nor past a request still unanswered. */
	for (index = 0; index < COPY_RECORDS; index++) {
		if (file->requests[index].active && file->requests[index].offset < end)
			end = file->requests[index].offset;
	}

	/* Returns the end of the whole part. */
	return end;
}

/* Cuts, sets the attributes of and closes a local destination. */
static void
copy_finish_local(
	struct copy_context *context,
	struct copy_file *file,
	const struct ssh_sftp_attrs *attrs,
	int complete)
{
	struct timespec times[2];
	struct stat status;
	uint64_t length;
	int failed;
	int error;

	/* A regular file is cut to what was copied; a failed copy keeps what was there before. */
	if (file->target_regular) {
		length = file->eof_at;
		if (!complete) {
			length = copy_contiguous(file);
			if (length < file->original)
				length = file->original;
		}

		/* Cuts when the file is longer, or for a finished copy of any other length. */
		failed = fstat(file->target_fd, &status);
		if (failed == 0 &&
		    ((uint64_t)status.st_size > length ||
		     (complete && (uint64_t)status.st_size != length))) {
			failed = ftruncate(file->target_fd, (off_t)length);
			if (failed != 0)
				copy_report(context, NULL, file->to, errno);
		}
	}

	/* With -p the bits and times of the source, on a regular file only. */
	if (complete &&
	    context->options->preserve &&
	    file->target_regular) {
		error = 0;
		if ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0) {
			failed = fchmod(file->target_fd, (mode_t)(attrs->permissions & 0777U));
			if (failed != 0)
				error = errno;
		}

		/* Sets the times. */
		if (error == 0 && (attrs->flags & SSH_FILEXFER_ATTR_ACMODTIME) != 0) {
			memset(times, 0, sizeof(times));
			times[0].tv_sec = (time_t)attrs->atime;
			times[1].tv_sec = (time_t)attrs->mtime;
			failed = futimens(file->target_fd, times);
			if (failed != 0)
				error = errno;
		}

		/* Reports what could not be set. */
		if (error != 0)
			copy_report(context, NULL, file->to, error);
	}

	/* A write may only fail here. */
	failed = close(file->target_fd);
	if (failed != 0)
		copy_report(context, NULL, file->to, errno);

	/* The descriptor is closed now. */
	file->target_fd = -1;
}

/* Cuts, sets the attributes of and closes a remote destination. */
static void
copy_finish_remote(
	struct copy_context *context,
	struct copy_file *file,
	const struct ssh_sftp_attrs *attrs,
	int complete)
{
	struct ssh_sftp_attrs wanted;
	uint64_t present;
	int abandoned;
	int error;

	/* A connection that is gone, or given up, closes nothing. */
	abandoned = copy_abandoned(context);
	if (context->broken || abandoned)
		return;

	/* A finished copy is cut to its length when the file was longer. */
	present = file->written_end;
	if (file->original > present)
		present = file->original;

	/* Cuts a longer file, when the server can tell or may have had more. */
	if (complete &&
	    file->target_regular != 0 &&
	    (!file->original_known || present > file->eof_at)) {
		memset(&wanted, 0, sizeof(wanted));
		wanted.flags = SSH_FILEXFER_ATTR_SIZE;
		wanted.size = file->eof_at;
		error = xfer_remote_fsetstat(context->target, file->target_handle, file->target_handle_size, &wanted);
		if (error != 0 && file->target_regular == 1)
			copy_report(context, context->target, file->to, error);
	}

	/* With -p the bits and times of the source. */
	if (complete &&
	    context->options->preserve &&
	    file->target_regular != 0) {
		memset(&wanted, 0, sizeof(wanted));
		if ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0) {
			wanted.flags |= SSH_FILEXFER_ATTR_PERMISSIONS;
			wanted.permissions = attrs->permissions & 0777U;
		}

		/* The times, when they fit the protocol. */
		if ((attrs->flags & SSH_FILEXFER_ATTR_ACMODTIME) != 0) {
			wanted.flags |= SSH_FILEXFER_ATTR_ACMODTIME;
			wanted.atime = attrs->atime;
			wanted.mtime = attrs->mtime;
		} else if (context->source == NULL) {
			copy_report_text(context, file->from, "times do not fit the protocol and were not sent", NULL, 0);
		}

		/* Sends them. */
		error = xfer_remote_fsetstat(context->target, file->target_handle, file->target_handle_size, &wanted);
		if (error != 0)
			copy_report(context, context->target, file->to, error);
	}

	/* A write may only fail here. */
	error = xfer_remote_close(context->target, file->target_handle, file->target_handle_size);
	if (error != 0)
		copy_report(context, context->target, file->to, error);
}

/* Closes the source. */
static void
copy_close_source(
	struct copy_context *context,
	struct copy_file *file)
{
	int abandoned;
	int error;

	/* A local descriptor. */
	if (file->source_fd >= 0) {
		(void)close(file->source_fd);
		file->source_fd = -1;
		return;
	}

	/* A handle, unless the connection is gone or given up. */
	if (context->source == NULL || file->source_handle_size == 0)
		return;

	/* A connection that is gone or given up is not asked. */
	abandoned = copy_abandoned(context);
	if (context->broken || abandoned)
		return;

	/* Closes the handle. */
	error = xfer_remote_close(context->source, file->source_handle, file->source_handle_size);
	if (error != 0)
		copy_report(context, context->source, file->from, error);
}

/* Records a failure of the file and prints the first one. */
static void
copy_fail_file(
	struct copy_context *context,
	struct copy_file *file,
	struct xfer_link *link,
	const char *path,
	int error,
	uint64_t offset)
{
	/* The bytes from here on are not whole. */
	if (offset < file->failed_at)
		file->failed_at = offset;

	/* One line is enough for one file. */
	if (!file->failed)
		copy_report(context, link, path, error);

	/* The file has failed; no more requests are made for it. */
	file->failed = 1;
}

/* Reports whether a signal has asked this copy to stop. */
static int
copy_stopped(
	const struct copy_context *context)
{
	unsigned requests;

	/* Any signal since the copy started. */
	requests = xfer_link_stop_requests();
	if (requests != context->stop_base)
		return 1;

	/* None. */
	return 0;
}

/* Reports whether a second signal asked not to wait for the replies either. */
static int
copy_abandoned(
	const struct copy_context *context)
{
	unsigned requests;

	/* Counts the signals since the copy started. */
	requests = xfer_link_stop_requests() - context->stop_base;
	if (requests >= COPY_GIVE_UP)
		return 1;

	/* At most one: the replies are still read. */
	return 0;
}

/* Prints a failure with its errno value; a lost connection only once. */
static void
copy_report(
	struct copy_context *context,
	struct xfer_link *link,
	const char *path,
	int error)
{
	const uint8_t *detail;
	const char *reason;
	size_t detail_size;

	/* A lost connection ends the copy. */
	if (error == EPIPE) {
		if (!context->broken)
			xfer_print_error(context->options->program, path, "connection closed", NULL, 0);

		/* Nothing more is asked of the connection. */
		context->broken = 1;
		context->failed = 1;
		return;
	}

	/* A wait that a second signal gave up is not a failure to print. */
	if (error == EINTR) {
		context->failed = 1;
		return;
	}

	/* The server's own words go with its general failure. */
	detail = xfer_remote_detail(link, error, &detail_size);
	reason = strerror(error);
	if (link != NULL && error == EIO)
		reason = "Failure";

	/* Prints the line. */
	copy_report_text(context, path, reason, detail, detail_size);
}

/* Prints one failure line and remembers that something failed. */
static void
copy_report_text(
	struct copy_context *context,
	const char *path,
	const char *reason,
	const uint8_t *detail,
	size_t detail_size)
{
	/* The copy goes on with the rest and ends with a failure. */
	context->failed = 1;
	xfer_print_error(context->options->program, path, reason, detail, detail_size);
}

/* Names an entry of a tree that is not copied; it fails the copy unless pass_special. */
static void
copy_pass_over(
	struct copy_context *context,
	const char *path)
{
	/* The line is the same either way. */
	if (!context->options->pass_special)
		context->failed = 1;

	/* Names the entry. */
	xfer_print_error(context->options->program, path, "not a regular file", NULL, 0);
}

/* Reads the attributes of a path on either side; follow follows a symbolic link. */
static int
copy_stat(
	struct xfer_link *link,
	const char *path,
	int follow,
	struct ssh_sftp_attrs *attrs)
{
	struct stat status;
	int failed;
	int error;

	/* The server answers for its side. */
	if (link != NULL) {
		error = xfer_remote_stat(link, path, follow, attrs);
		if (error != 0)
			return error;

		/* Succeeded: the server's attributes are filled. */
		return 0;
	}

	/* This machine's file. */
	memset(attrs, 0, sizeof(*attrs));
	if (follow)
		failed = stat(path, &status);
	else
		failed = lstat(path, &status);

	/* A path that cannot be read gives its errno. */
	if (failed != 0)
		return errno;

	/* Takes the attributes of the file. */
	copy_attrs_of(&status, attrs);

	/* Succeeded: the attributes are filled. */
	return 0;
}

/* Turns a stat buffer into the protocol's attributes. */
static void
copy_attrs_of(
	const struct stat *status,
	struct ssh_sftp_attrs *attrs)
{
	/* The size, the owner and the mode. */
	memset(attrs, 0, sizeof(*attrs));
	attrs->flags = SSH_FILEXFER_ATTR_SIZE | SSH_FILEXFER_ATTR_UIDGID | SSH_FILEXFER_ATTR_PERMISSIONS;
	attrs->size = (uint64_t)status->st_size;
	attrs->uid = (uint32_t)status->st_uid;
	attrs->gid = (uint32_t)status->st_gid;
	attrs->permissions = (uint32_t)status->st_mode;

	/* The times only when 32 bits hold them. */
	if (status->st_atime < 0 || (uint64_t)status->st_atime > 0xffffffffU)
		return;

	/* The modification time too. */
	if (status->st_mtime < 0 || (uint64_t)status->st_mtime > 0xffffffffU)
		return;

	/* Both times fit. */
	attrs->flags |= SSH_FILEXFER_ATTR_ACMODTIME;
	attrs->atime = (uint32_t)status->st_atime;
	attrs->mtime = (uint32_t)status->st_mtime;
}

/* Says what kind of file the attributes describe. */
static enum copy_kind
copy_kind_of(
	const struct ssh_sftp_attrs *attrs)
{
	mode_t mode;

	/* Without the permissions, or their type bits, the kind is unknown. */
	if ((attrs->flags & SSH_FILEXFER_ATTR_PERMISSIONS) == 0)
		return COPY_UNKNOWN;

	/* The type bits tell the kind. */
	mode = (mode_t)attrs->permissions;
	if ((mode & S_IFMT) == 0)
		return COPY_UNKNOWN;

	/* The kinds a copy tells apart. */
	if (S_ISREG(mode))
		return COPY_FILE;
	else if (S_ISDIR(mode))
		return COPY_DIRECTORY;
	else if (S_ISLNK(mode))
		return COPY_LINK;

	/* A FIFO, a socket or a device. */
	return COPY_OTHER;
}

/* Lists a directory of either side into an empty list. */
static int
copy_list(
	struct xfer_link *link,
	const char *path,
	struct xfer_list *list)
{
	int error;

	/* Asks the server, or reads this machine's directory. */
	if (link != NULL)
		error = xfer_remote_list(link, path, list);
	else
		error = copy_list_local(path, list);

	/* Reports why the directory could not be listed. */
	if (error != 0)
		return error;

	/* Succeeded: the list holds every entry. */
	return 0;
}

/* Lists a local directory; the entries' attributes are read later. */
static int
copy_list_local(
	const char *path,
	struct xfer_list *list)
{
	struct ssh_sftp_attrs attrs;
	struct dirent *entry;
	DIR *directory;
	size_t length;
	int error;

	/* Opens it. */
	directory = opendir(path);
	if (directory == NULL)
		return errno;

	/* Takes each name; errno tells an end from a failure. */
	memset(&attrs, 0, sizeof(attrs));
	error = 0;
	for (;;) {
		errno = 0;
		entry = readdir(directory);
		if (entry == NULL) {
			error = errno;
			break;
		}

		/* Adds the name. */
		length = strlen(entry->d_name);
		error = xfer_list_add(list, (const uint8_t *)entry->d_name, length, NULL, 0, &attrs);
		if (error != 0)
			break;
	}

	/* Closes it. */
	(void)closedir(directory);
	if (error != 0)
		return error;

	/* Succeeded: every name is in the list. */
	return 0;
}

/* Makes a directory on either side. */
static int
copy_mkdir(
	struct xfer_link *link,
	const char *path,
	uint32_t mode)
{
	int failed;
	int error;

	/* The server makes it, or this machine does. */
	if (link != NULL) {
		error = xfer_remote_mkdir(link, path, mode);
		if (error != 0)
			return error;

		/* Succeeded: the server made it. */
		return 0;
	}

	/* The umask applies here too. */
	failed = mkdir(path, (mode_t)mode);
	if (failed != 0)
		return errno;

	/* Succeeded: the directory is there. */
	return 0;
}

/* Sets the permission bits of a path on either side. */
static int
copy_chmod(
	struct xfer_link *link,
	const char *path,
	uint32_t mode)
{
	struct ssh_sftp_attrs attrs;
	int failed;
	int error;

	/* The server sets them with SETSTAT. */
	if (link != NULL) {
		memset(&attrs, 0, sizeof(attrs));
		attrs.flags = SSH_FILEXFER_ATTR_PERMISSIONS;
		attrs.permissions = mode;
		error = xfer_remote_setstat(link, path, &attrs);
		if (error != 0)
			return error;

		/* Succeeded: the server set them. */
		return 0;
	}

	/* This machine's chmod. */
	failed = chmod(path, (mode_t)mode);
	if (failed != 0)
		return errno;

	/* Succeeded: the bits are set. */
	return 0;
}

/* Sets the access and modification times of a path on either side. */
static int
copy_set_times(
	struct xfer_link *link,
	const char *path,
	const struct ssh_sftp_attrs *attrs)
{
	struct ssh_sftp_attrs wanted;
	struct timeval times[2];
	int failed;
	int error;

	/* The server sets them with SETSTAT. */
	if (link != NULL) {
		memset(&wanted, 0, sizeof(wanted));
		wanted.flags = SSH_FILEXFER_ATTR_ACMODTIME;
		wanted.atime = attrs->atime;
		wanted.mtime = attrs->mtime;
		error = xfer_remote_setstat(link, path, &wanted);
		if (error != 0)
			return error;

		/* Succeeded: the server set them. */
		return 0;
	}

	/* This machine's utimes. */
	memset(times, 0, sizeof(times));
	times[0].tv_sec = (time_t)attrs->atime;
	times[1].tv_sec = (time_t)attrs->mtime;
	failed = utimes(path, times);
	if (failed != 0)
		return errno;

	/* Succeeded: the times are set. */
	return 0;
}

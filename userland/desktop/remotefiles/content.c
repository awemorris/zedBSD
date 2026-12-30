/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The open files of content.h.  One lock guards the list of the contents, each
 * one's waits, transfers and read-ahead, and the units of each copy.
 *
 * A FETCH of the kernel waits on its content until its units are there.  A
 * transfer is a job that reads one run of units from the server and gives it
 * to the kernel as each unit is whole; at most two run for a content and four
 * for the mount.  Waiting FETCHes are served first, then the bytes ahead of
 * the last one.  A content lives until the RELEASE and until the last transfer
 * of it has ended.
 */

#include "userland/desktop/remotefiles/content.h"

#include "userland/desktop/remotefiles/backend.h"

#include <sys/stat.h>

#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The transfers that run at once, of one file and of the mount. */
#define CONTENTS_PER_FILE	2U
#define CONTENTS_FETCH_MOST	4U

/* The bytes of one transfer: what the measured speed brings in two seconds, within these. */
#define CONTENTS_LENGTH_LEAST	(256U * 1024U)
#define CONTENTS_LENGTH_MOST	(8U * 1024U * 1024U)

/* The speed assumed before one transfer was timed, which makes the first ones 1 MiB. */
#define CONTENTS_SPEED_FIRST	(512U * 1024U)

/* What is brought of a file as soon as it is opened. */
#define CONTENTS_HEAD		(1024U * 1024U)

/* The read-ahead of a sequential reader: what it starts at and, at most, what it grows to. */
#define CONTENTS_AHEAD_FIRST	(1024U * 1024U)
#ifndef RF_CONTENTS_AHEAD_MOST
#define RF_CONTENTS_AHEAD_MOST	(32U * 1024U * 1024U)	/* a build that measures without read-ahead makes it 0 */
#endif

/* How near a FETCH starts to the end of what was read or brought to be taken as sequential. */
#define CONTENTS_NEAR		(1024U * 1024U)

/* The longest file a copy is made of, which is the kernel's limit too. */
#define CONTENTS_SIZE_MOST	(UINT64_C(1) << 40)

/* How long an OPEN waits for the earlier content of its node to be done with. */
#define CONTENTS_RELEASING_MS	5000

/* How long a FILL waits for the kernel to have the content its OPEN was answered with, and between tries. */
#define CONTENTS_ARRIVING_MS	5000
#define CONTENTS_ARRIVING_STEP_MS	10

/* How long a transfer that waits for another to open the file sleeps before it looks at its call. */
#define CONTENTS_PEEK_MS	200

/* How long closing the server's file may take. */
#define CONTENTS_CLOSE_MS	5000

/* One FETCH of the kernel that waits until its units are there; freed once answered. */
struct content_wait {
	struct userfs_call *call;
	uint64_t first;			/* units */
	uint64_t last;			/* not in it */
	struct content_wait *next;
};

/*
 * One run of units a worker brings from the server, from the choice until the
 * job ends.  It is on its content's list meanwhile.
 */
struct content_transfer {
	struct rf_job job;		/* first: the job is the transfer */
	struct rf_content *content;
	uint64_t first;			/* units */
	uint64_t last;			/* not in it */
	int cancelled;
	int in_call;			/* turn is under way, and giving it up reaches it */
	struct rf_turn turn;
	struct content_transfer *next;
};

/* The job that gives a released content back. */
struct content_finish {
	struct rf_job job;		/* first */
	struct rf_content *content;
};

/*
 * One content of the kernel: a file a program has open, from the answer to its
 * OPEN until the RELEASE is done with.  Everything from waits on is guarded by
 * the contents' lock.
 */
struct rf_content {
	struct rf_content *next;
	struct rf_contents *contents;
	uint64_t number;		/* the kernel's content */
	uint64_t node;			/* the folders' number of the file */
	char *path;			/* of the remote file */
	struct rf_version version;	/* of this open */
	struct rf_info info;		/* what the file looked like at the open */
	uint64_t size;
	struct rf_copy *copy;
	struct content_wait *waits;	/* the oldest first */
	struct content_transfer *transfers;
	unsigned running;		/* the transfers on the list */
	struct rf_file *file;		/* the server's open file, of file_generation */
	uint64_t file_generation;
	int opening;			/* a transfer is opening the file */
	int answering;			/* the OPEN is not answered yet */
	int known;			/* the kernel has the content */
	int gone;			/* the kernel let go of it; the RELEASE follows */
	int released;
	int finishing;			/* the finish job was made */
	int drop;			/* the copy is not kept */
	uint64_t read_end;		/* bytes: where the last FETCH ended */
	uint64_t ahead_end;		/* bytes: up to where units are brought ahead of use */
	uint64_t window;		/* bytes the reader is read ahead by; 0: not sequential */
	uint64_t end_unit;		/* the server's file ended before this unit: nothing past it is brought ahead */
	int64_t heard_ms;		/* when bytes last came, or the first wait began */
	uint64_t turn;			/* the order of the last transfer started, the smallest first */
	struct content_finish finish;
};

/* The contents of one mount; lock guards everything below it, and changed is signalled when a content changes. */
struct rf_contents {
	struct rf_contents_options options;
	pthread_mutex_t lock;
	pthread_cond_t changed;
	struct rf_content *list;
	unsigned running;		/* the transfers of every content */
	uint64_t turns;			/* the transfers started so far */
	uint64_t speed;			/* bytes per second, as the finished transfers were measured */
	int halted;
};

/* An OPEN on its way: the server is asked, then a worker opens the copy. */
struct content_request {
	struct rf_job job;		/* first: the job is the open */
	struct rf_contents *contents;
	struct userfs_call *call;
	uint64_t number;		/* the folders' number of the file */
	uint64_t content;		/* the kernel's content */
	int error;
	struct rf_shown shown;
};

/* The bytes of one transfer as they come, in pieces in any order. */
struct content_receive {
	struct rf_contents *contents;
	struct rf_content *content;
	struct content_transfer *transfer;
	uint64_t start;			/* the offset of the first byte */
	size_t length;
	uint8_t *buffer;
	uint32_t *got;			/* the bytes of each unit that have come */
	uint8_t *filled;		/* the units given to the kernel */
};

static int64_t content_now_ms(void);
static int content_make_wake(pthread_cond_t *wake);
static void content_wait_until(struct rf_contents *contents, int64_t until_ms);
static int content_errno(int error);
static struct rf_content *content_find(const struct rf_contents *contents, uint64_t number);
static void content_opened(void *context, int error, const struct rf_shown *shown);
static void content_open_run(struct rf_job *job);
static int content_open_begin(struct content_request *request, struct rf_content **content, int *descriptor);
static void content_open_answer(struct content_request *request, struct rf_content *content, int descriptor);
static void content_await_released(struct rf_contents *contents, uint64_t node);
static void content_discard(struct rf_contents *contents, struct rf_content *content);
static int content_tell_present(struct rf_contents *contents, uint64_t number, uint64_t first, uint64_t last);
static void content_follow(struct rf_contents *contents, struct rf_content *content, uint64_t offset, uint64_t end);
static int content_near(uint64_t offset, uint64_t point);
static void content_cancel(struct rf_contents *contents, struct content_transfer *transfer);
static void content_cancel_all(struct rf_contents *contents, struct rf_content *content);
static void content_cancel_unwanted(struct rf_contents *contents, struct rf_content *content);
static struct content_wait *content_take_satisfied(struct rf_content *content);
static struct content_wait *content_take_range(struct rf_content *content, uint64_t first, uint64_t last);
static struct content_wait *content_take_all(struct rf_content *content);
static void content_answer_done(struct content_wait *waits);
static void content_answer_error(struct content_wait *waits, int error);
static uint64_t content_length_units(const struct rf_contents *contents);
static int content_covered(const struct rf_content *content, uint64_t unit);
static int content_run(const struct rf_content *content, uint64_t from, uint64_t to, uint64_t most, uint64_t *first, uint64_t *last);
static int content_wait_run(const struct rf_content *content, uint64_t most, uint64_t *first, uint64_t *last);
static int content_ahead_run(const struct rf_content *content, uint64_t most, uint64_t *first, uint64_t *last);
static void content_choose(struct rf_contents *contents);
static int content_start_transfer(struct rf_contents *contents, struct rf_content *content, uint64_t first, uint64_t last);
static void content_transfer_run(struct rf_job *job);
static int content_bring(struct content_transfer *transfer, uint64_t start, size_t length, int64_t left_ms);
static int content_file(struct rf_contents *contents, struct rf_content *content, struct rf_turn *turn, struct rf_file **file);
static int content_sink(void *context, uint64_t offset, const void *bytes, size_t size);
static size_t content_unit_bytes(const struct content_receive *receive, size_t unit);
static int content_fill(struct content_receive *receive, size_t first, size_t last);
static int content_give(struct content_receive *receive, uint64_t offset, const uint8_t *bytes, size_t length);
static void content_measure(struct rf_contents *contents, size_t bytes, int64_t took_ms);
static void content_check_whole(struct rf_contents *contents, struct content_transfer *transfer);
static void content_transfer_done(struct content_transfer *transfer, int error);
static void content_maybe_finish(struct rf_contents *contents, struct rf_content *content);
static void content_finish_run(struct rf_job *job);
static void content_close_file(struct rf_contents *contents, struct rf_content *content);
static void content_time(const struct timespec *from, int64_t *seconds, uint32_t *nanoseconds);

/*
 * Fills the options with the usual times and nothing else.
 */
void
rf_contents_defaults(
	struct rf_contents_options *options)
{
	memset(options, 0, sizeof(*options));
	options->stall_ms = 45000;
	options->patience_ms = 20000;
}

/*
 * Makes the contents of one mount, none open yet.
 */
int
rf_contents_open(
	const struct rf_contents_options *options,
	struct rf_contents **contents)
{
	struct rf_contents *made;
	int error;

	/* Every part of the mount the contents work with must be there. */
	if (options->server == NULL || options->work == NULL || options->folders == NULL)
		return EINVAL;

	/* So must the copies and the channel to the kernel. */
	if (options->cache == NULL || options->session == NULL)
		return EINVAL;

	/* Makes the contents. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Keeps the options and assumes a speed until one is measured. */
	made->options = *options;
	made->speed = CONTENTS_SPEED_FIRST;

	/* Makes the lock. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Makes the condition that changes are told with. */
	error = content_make_wake(&made->changed);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	*contents = made;

	/* Succeeded: files may be opened. */
	return 0;
}

/*
 * Answers everybody who waits with ECANCELED and gives up every transfer, now
 * and from now on.
 */
void
rf_contents_halt(
	struct rf_contents *contents)
{
	struct rf_content *content;
	struct content_wait *waiting;
	struct content_wait *taken;
	struct content_wait *last;

	(void)pthread_mutex_lock(&contents->lock);

	/* Takes every wait and gives up every transfer. */
	contents->halted = 1;
	waiting = NULL;
	for (content = contents->list; content != NULL; content = content->next) {
		content_cancel_all(contents, content);
		taken = content_take_all(content);
		if (taken == NULL)
			continue;

		/* Joins them to those taken before. */
		for (last = taken; last->next != NULL; last = last->next)
			continue;

		/* The ones taken before follow them. */
		last->next = waiting;
		waiting = taken;
	}

	/* Wakes those who wait for a change. */
	(void)pthread_cond_broadcast(&contents->changed);

	(void)pthread_mutex_unlock(&contents->lock);

	/* Answers them without the lock. */
	content_answer_error(waiting, ECANCELED);
}

/*
 * Frees the contents after the workers are gone.  A content without its
 * RELEASE keeps its copy, which the kernel may still use.
 */
void
rf_contents_close(
	struct rf_contents *contents)
{
	struct rf_content *content;
	struct rf_content *next;
	struct content_wait *waiting;
	int keep;
	int left;

	/* Gives back the copy of every content that is still there. */
	for (content = contents->list; content != NULL; content = next) {
		next = content->next;
		waiting = content_take_all(content);
		content_answer_error(waiting, ECANCELED);

		/* A released one's finish job could not be made; the others are still in the kernel's hands. */
		keep = content->drop == 0;
		left = content->released == 0;
		rf_cache_give(contents->options.cache, content->copy, keep, left);
		free(content->path);
		free(content);
	}

	(void)pthread_cond_destroy(&contents->changed);
	(void)pthread_mutex_destroy(&contents->lock);
	free(contents);
}

/*
 * Opens a file: asks the server what it is now, then answers with a copy of it.
 */
int
rf_contents_start(
	struct rf_contents *contents,
	struct userfs_call *call,
	uint64_t number,
	uint64_t content,
	uint32_t flags)
{
	struct content_request *request;
	int halted;

	/* Nothing is written through this mount. */
	if ((flags & USERFS_OPEN_TRUNCATE) != 0U)
		return EROFS;

	/* A halted mount opens nothing. */
	(void)pthread_mutex_lock(&contents->lock);

	halted = contents->halted;

	(void)pthread_mutex_unlock(&contents->lock);

	if (halted != 0)
		return ECANCELED;

	/* Keeps the call until the server answered. */
	request = calloc(1, sizeof(*request));
	if (request == NULL)
		return EIO;

	/* Asks the server what the file is now. */
	request->contents = contents;
	request->call = call;
	request->number = number;
	request->content = content;
	rf_folders_fresh(contents->options.folders, number, content_opened, request);

	/* Succeeded: the answer comes later. */
	return 0;
}

/*
 * Takes a FETCH: tells the kernel the units the copy has, and keeps the call
 * until the others have come.
 */
int
rf_contents_fetch(
	struct rf_contents *contents,
	struct userfs_call *call,
	uint64_t number,
	uint64_t offset,
	uint64_t length)
{
	struct rf_content *content;
	struct content_wait *wait;
	struct content_wait **at;
	struct content_wait *satisfied;
	uint64_t size;
	uint64_t end;
	uint64_t first;
	uint64_t last;
	int error;

	(void)pthread_mutex_lock(&contents->lock);

	/* Finds the content the kernel means. */
	content = content_find(contents, number);
	if (content == NULL || content->released != 0) {
		(void)pthread_mutex_unlock(&contents->lock);
		return EIO;
	}

	/* The kernel has the content now, whatever it did before. */
	content->known = 1;
	size = content->size;

	(void)pthread_mutex_unlock(&contents->lock);

	/* A range past the file has nothing to bring. */
	if (offset >= size || length == 0U) {
		(void)userfs_answer_done(call);
		return 0;
	}

	/* The units of the range. */
	end = size;
	if (length < size - offset)
		end = offset + length;

	/* The last unit may be a short one. */
	first = offset / RF_UNIT;
	last = end / RF_UNIT;
	if (end % RF_UNIT != 0)
		last++;

	/* The units the copy already has are told to the kernel before anything is answered. */
	error = content_tell_present(contents, number, first, last);
	if (error != 0)
		return error;

	/* Makes the wait. */
	wait = calloc(1, sizeof(*wait));
	if (wait == NULL)
		return EIO;

	wait->call = call;
	wait->first = first;
	wait->last = last;

	(void)pthread_mutex_lock(&contents->lock);

	/* The content may have been released meanwhile. */
	content = content_find(contents, number);
	if (content == NULL || content->released != 0) {
		(void)pthread_mutex_unlock(&contents->lock);
		free(wait);
		return EIO;
	}

	/* The first to wait starts the count of how long nothing comes. */
	if (content->waits == NULL)
		content->heard_ms = content_now_ms();

	/* The wait joins the end of the list, the oldest staying first. */
	for (at = &content->waits; *at != NULL; at = &(*at)->next)
		continue;

	/* Puts it there. */
	*at = wait;

	/* Looks at how the reader goes, then brings what is missing. */
	content_follow(contents, content, offset, end);
	satisfied = content_take_satisfied(content);
	content_choose(contents);

	(void)pthread_mutex_unlock(&contents->lock);

	content_answer_done(satisfied);

	/* Succeeded: the call is answered now or when its units have come. */
	return 0;
}

/*
 * Lets go of a content the kernel is done with.  Its copy is given back once no
 * transfer runs for it.
 */
void
rf_contents_release(
	struct rf_contents *contents,
	uint64_t number,
	uint32_t flags)
{
	struct rf_content *content;
	struct content_wait *waiting;

	(void)flags;

	(void)pthread_mutex_lock(&contents->lock);

	/* A content that is not there, or released already, needs nothing. */
	content = content_find(contents, number);
	if (content == NULL || content->released != 0) {
		(void)pthread_mutex_unlock(&contents->lock);
		return;
	}

	/* Nobody reads it any more: nothing has to be brought for it. */
	content->released = 1;
	content_cancel_all(contents, content);
	waiting = content_take_all(content);
	content_maybe_finish(contents, content);
	(void)pthread_cond_broadcast(&contents->changed);

	(void)pthread_mutex_unlock(&contents->lock);

	content_answer_error(waiting, ECANCELED);
}

/*
 * Tells what an open node looks like, so that its attributes stay those the
 * programs read.
 */
int
rf_contents_shown(
	struct rf_contents *contents,
	uint64_t number,
	struct rf_shown *shown)
{
	const struct rf_content *content;
	int found;

	found = 0;

	(void)pthread_mutex_lock(&contents->lock);

	/* The newest open of the node comes first. */
	for (content = contents->list; content != NULL; content = content->next) {
		if (content->node == number && content->released == 0) {
			shown->number = number;
			shown->info = content->info;
			found = 1;
			break;
		}
	}

	(void)pthread_mutex_unlock(&contents->lock);

	/* Succeeded: whether the node is open. */
	return found;
}

/*
 * Counts the files programs have open: the contents the kernel has not
 * released.  An open that is still on its way is not counted.
 */
unsigned
rf_contents_busy(
	struct rf_contents *contents)
{
	const struct rf_content *content;
	unsigned count;

	count = 0;

	(void)pthread_mutex_lock(&contents->lock);

	/* A released one only waits for its last transfer. */
	for (content = contents->list; content != NULL; content = content->next) {
		if (content->released == 0)
			count++;
	}

	(void)pthread_mutex_unlock(&contents->lock);

	/* Succeeded: how many there are. */
	return count;
}

/*
 * Writes what the server told in the kernel's words.
 */
void
rf_contents_attributes(
	const struct rf_shown *shown,
	uint64_t node,
	struct userfs_attr *attr)
{
	const struct rf_info *info;
	const struct timespec *modified;
	const struct timespec *changed;
	const struct timespec *accessed;
	static const struct timespec never;
	unsigned mode;
	unsigned owner;
	uint64_t size;

	info = &shown->info;
	memset(attr, 0, sizeof(*attr));
	attr->node = node;

	/* A size past what an offset can hold is shown as the largest. */
	size = info->size;
	if (size > (uint64_t)INT64_MAX)
		size = (uint64_t)INT64_MAX;

	/* Counts the blocks the size takes. */
	attr->size = size;
	attr->blocks = size / 512 + (size % 512 != 0);

	/* The server's permissions for anybody are the user's own; without them the usual ones. */
	if ((info->known & RF_INFO_MODE) != 0) {
		owner = (info->mode | info->mode >> 3 | info->mode >> 6) & 07;
		mode = owner << 6 | (info->mode & 077);
	} else if (info->kind == RF_KIND_FOLDER) {
		mode = 0755;
	} else {
		mode = 0644;
	}

	/* Says what kind it is. */
	attr->nlink = 1;
	attr->mode = S_IFREG | mode;
	if (info->kind == RF_KIND_FOLDER) {
		attr->nlink = 2;
		attr->mode = S_IFDIR | mode;
	}

	/* A time the server did not tell is the time of the last change of the bytes. */
	modified = &never;
	if ((info->known & RF_INFO_MODIFIED) != 0)
		modified = &info->modified;

	/* The change time, else the modification's. */
	changed = modified;
	if ((info->known & RF_INFO_CHANGED) != 0)
		changed = &info->changed;

	/* The access time, else the modification's. */
	accessed = modified;
	if ((info->known & RF_INFO_ACCESSED) != 0)
		accessed = &info->accessed;

	/* Writes the three times. */
	content_time(modified, &attr->mtime, &attr->mtime_nsec);
	content_time(changed, &attr->ctime, &attr->ctime_nsec);
	content_time(accessed, &attr->atime, &attr->atime_nsec);
}

/* Reads the monotonic clock in milliseconds. */
static int64_t
content_now_ms(
	void)
{
	struct timespec now;
	int read_clock;
	int64_t now_ms;

	/* Reads the clock that never goes back. */
	read_clock = clock_gettime(CLOCK_MONOTONIC, &now);
	if (read_clock != 0)
		return 0;

	/* Counts in 64 bits, so that a narrow time_t cannot overflow. */
	now_ms = (int64_t)now.tv_sec * 1000;
	now_ms += (int64_t)(now.tv_nsec / 1000000);

	/* Succeeded: the time in milliseconds. */
	return now_ms;
}

/* Makes a condition that waits on the monotonic clock. */
static int
content_make_wake(
	pthread_cond_t *wake)
{
	pthread_condattr_t attributes;
	int error;

	/* Makes the attributes that choose the clock. */
	error = pthread_condattr_init(&attributes);
	if (error != 0)
		return error;

	/* Chooses the clock that never jumps, then makes the condition. */
	error = pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(wake, &attributes);

	/* The condition keeps nothing of the attributes. */
	(void)pthread_condattr_destroy(&attributes);
	if (error != 0)
		return error;

	/* Succeeded: the condition is ready. */
	return 0;
}

/* Sleeps until something changes or until_ms; the lock is held. */
static void
content_wait_until(
	struct rf_contents *contents,
	int64_t until_ms)
{
	struct timespec until;

	until.tv_sec = (time_t)(until_ms / 1000);
	until.tv_nsec = (long)(until_ms % 1000) * 1000000L;
	(void)pthread_cond_timedwait(&contents->changed, &contents->lock, &until);
}

/* The errno the kernel takes for what a transfer or an open met. */
static int
content_errno(
	int error)
{
	int shown;

	/* A lost connection is an unreachable server; the framework's own are kept. */
	switch (error) {
	case ENOTCONN:
	case ENETUNREACH:
		return ENETUNREACH;
	case ECANCELED:
	case ESTALE:
	case ETIMEDOUT:
	case ENOSPC:
		return error;
	default:
		break;
	}

	/* The rest as for any call of a backend. */
	shown = rf_error_shown(error);

	/* Succeeded: an errno the kernel takes. */
	return shown;
}

/* Finds a content by the kernel's number; NULL when there is none.  The lock is held. */
static struct rf_content *
content_find(
	const struct rf_contents *contents,
	uint64_t number)
{
	struct rf_content *content;

	/* The open files are few. */
	for (content = contents->list; content != NULL; content = content->next) {
		if (content->number == number)
			return content;
	}

	/* Succeeded: none of that number. */
	return NULL;
}

/* Takes what the server said of the file to open, and leaves the rest to a worker. */
static void
content_opened(
	void *context,
	int error,
	const struct rf_shown *shown)
{
	struct content_request *request;
	int added;

	/* Keeps the answer. */
	request = context;
	request->error = error;
	if (error == 0)
		request->shown = *shown;

	/* The copy is made on a worker, as it waits for the disk. */
	request->job.run = content_open_run;
	request->job.lane = RF_LANE_BULK;
	added = rf_work_add(request->contents->options.work, &request->job);
	if (added != 0) {
		(void)userfs_answer_error(request->call, content_errno(added));
		free(request);
	}
}

/* Answers one OPEN; on a worker. */
static void
content_open_run(
	struct rf_job *job)
{
	struct content_request *request;
	struct rf_content *content;
	int descriptor;
	int error;

	request = (struct content_request *)job;
	content = NULL;
	descriptor = -1;

	/* Makes the content, or says why there is none. */
	error = content_open_begin(request, &content, &descriptor);
	if (error != 0)
		(void)userfs_answer_error(request->call, error);
	else
		content_open_answer(request, content, descriptor);

	free(request);
}

/* Takes a copy of the file to open; returns the errno of the OPEN.  *descriptor is the caller's. */
static int
content_open_begin(
	struct content_request *request,
	struct rf_content **content,
	int *descriptor)
{
	struct rf_contents *contents;
	struct rf_content *made;
	struct rf_copy *copy;
	const struct rf_info *info;
	struct rf_version version;
	char *path;
	int halted;
	int error;

	contents = request->contents;

	(void)pthread_mutex_lock(&contents->lock);

	halted = contents->halted;

	(void)pthread_mutex_unlock(&contents->lock);

	if (halted != 0)
		return ECANCELED;

	/* The server's answer may be that there is no such file. */
	if (request->error != 0)
		return content_errno(request->error);

	/* Only a file is opened here, and only one small enough for a copy. */
	info = &request->shown.info;
	if (info->kind == RF_KIND_FOLDER)
		return EISDIR;

	/* The kernel takes no longer content. */
	if (info->size > CONTENTS_SIZE_MOST)
		return EFBIG;

	/* A link that leads nowhere useful is shown as a file of nothing with no permission. */
	if ((info->known & RF_INFO_MODE) != 0 && info->mode == 0U && info->size == 0U)
		return ENOENT;

	/* The copy of the content before this one is given back first. */
	content_await_released(contents, request->number);

	/* Keeps the node while the file is open, and learns its path. */
	rf_version_of(info, &version);
	error = rf_folders_hold(contents->options.folders, request->number, &version, &path);
	if (error != 0)
		return content_errno(error);

	/* Takes the copy, which may have units already. */
	error = rf_cache_take(contents->options.cache, path, &version, &copy, descriptor);
	if (error != 0) {
		rf_folders_let(contents->options.folders, request->number);
		free(path);
		if (error != ENOSPC && error != EFBIG)
			error = EIO;

		/* The disk's own trouble is not the server's. */
		return error;
	}

	/* Makes the content of the copy. */
	made = calloc(1, sizeof(*made));
	if (made == NULL) {
		(void)close(*descriptor);
		rf_cache_give(contents->options.cache, copy, 1, 0);
		rf_folders_let(contents->options.folders, request->number);
		free(path);
		return EIO;
	}

	made->contents = contents;
	made->number = request->content;
	made->node = request->number;
	made->path = path;
	made->version = version;
	made->info = *info;
	made->size = version.size;
	made->copy = copy;
	made->end_unit = copy->units.count;

	*content = made;

	/* Succeeded: the content is made and not yet known to anybody. */
	return 0;
}

/* Puts a content into the list, starts bringing its head and answers the OPEN. */
static void
content_open_answer(
	struct content_request *request,
	struct rf_content *content,
	int descriptor)
{
	struct rf_contents *contents;
	struct content_wait *waiting;
	struct userfs_attr attr;
	uint64_t node;
	uint32_t flags;
	int present;
	int status;

	contents = request->contents;

	(void)pthread_mutex_lock(&contents->lock);

	/* A halted mount opens nothing. */
	if (contents->halted != 0) {
		(void)pthread_mutex_unlock(&contents->lock);
		(void)close(descriptor);
		content_discard(contents, content);
		(void)userfs_answer_error(request->call, ECANCELED);
		return;
	}

	/* The content is in the list before the kernel can ask about it. */
	content->next = contents->list;
	contents->list = content;
	content->answering = 1;
	content->heard_ms = content_now_ms();

	/* A copy that lacks something gets its head at once. */
	present = rf_units_there(&content->copy->units, 0, content->copy->units.count);
	if (present == 0) {
		content->ahead_end = content->size;
		if (content->ahead_end > CONTENTS_HEAD)
			content->ahead_end = CONTENTS_HEAD;

		/* Starts the transfer. */
		content_choose(contents);
	}

	(void)pthread_mutex_unlock(&contents->lock);

	/* Answers with the copy; every byte there already is said so. */
	node = request->number;
	if (node == contents->options.top)
		node = USERFS_ROOT_NODE;

	rf_contents_attributes(&request->shown, node, &attr);
	flags = 0U;
	if (present != 0)
		flags = USERFS_REPLY_PRESENT;

	status = userfs_answer_open(request->call, descriptor, flags, &attr);
	(void)close(descriptor);

	(void)pthread_mutex_lock(&contents->lock);

	/* An answer the kernel refused is followed by no RELEASE. */
	waiting = NULL;
	content->answering = 0;
	if (status != 0 && content->released == 0) {
		content->released = 1;
		content_cancel_all(contents, content);
		waiting = content_take_all(content);
	}

	/* A RELEASE may have come while the answer was on its way. */
	content_maybe_finish(contents, content);

	(void)pthread_mutex_unlock(&contents->lock);

	content_answer_error(waiting, ECANCELED);
}

/* Waits, a few seconds at most, for an earlier content of a node that is released to be given back. */
static void
content_await_released(
	struct rf_contents *contents,
	uint64_t node)
{
	const struct rf_content *content;
	int64_t until_ms;
	int64_t now_ms;
	int found;

	now_ms = content_now_ms();
	until_ms = now_ms + CONTENTS_RELEASING_MS;

	(void)pthread_mutex_lock(&contents->lock);

	/* Sleeps while a released content of the node is in the list. */
	for (;;) {
		found = 0;
		for (content = contents->list; content != NULL; content = content->next) {
			if (content->node == node && content->released != 0)
				found = 1;
		}

		if (found == 0 || contents->halted != 0)
			break;

		/* Past the time the open goes on; the cache makes it another copy. */
		now_ms = content_now_ms();
		if (now_ms >= until_ms)
			break;

		content_wait_until(contents, until_ms);
	}

	(void)pthread_mutex_unlock(&contents->lock);
}

/* Gives back a content the kernel was never told of. */
static void
content_discard(
	struct rf_contents *contents,
	struct rf_content *content)
{
	rf_folders_let(contents->options.folders, content->node);
	rf_cache_give(contents->options.cache, content->copy, 1, 0);
	free(content->path);
	free(content);
}

/*
 * Tells the kernel of the units from first to last the copy has, which a copy
 * from an earlier open has without the kernel knowing.
 */
static int
content_tell_present(
	struct rf_contents *contents,
	uint64_t number,
	uint64_t first,
	uint64_t last)
{
	const struct rf_content *content;
	uint64_t unit;
	uint64_t stop;
	uint64_t offset;
	uint64_t bytes;
	int there;
	int error;

	unit = first;
	for (;;) {
		(void)pthread_mutex_lock(&contents->lock);

		/* The content may go at any time the lock is not held. */
		content = content_find(contents, number);
		if (content == NULL || content->released != 0) {
			(void)pthread_mutex_unlock(&contents->lock);
			return EIO;
		}

		/* Finds the next run of units that are there. */
		while (unit < last) {
			there = rf_units_there(&content->copy->units, unit, unit + 1U);
			if (there != 0)
				break;

			/* Passes over one that is missing. */
			unit++;
		}

		stop = unit;
		while (stop < last) {
			there = rf_units_there(&content->copy->units, stop, stop + 1U);
			if (there == 0)
				break;

			/* Takes one that is there into the run. */
			stop++;
		}

		offset = unit * RF_UNIT;
		bytes = stop * RF_UNIT;
		if (bytes > content->size)
			bytes = content->size;

		(void)pthread_mutex_unlock(&contents->lock);

		/* Nothing more of the range is there. */
		if (stop == unit)
			break;

		/* The bytes are in the local file already. */
		error = userfs_present(contents->options.session, number, offset, bytes - offset);
		if (error != 0)
			return EIO;

		unit = stop;
	}

	/* Succeeded: the kernel knows what is there. */
	return 0;
}

/* Widens the read-ahead for a sequential reader and drops it for one that jumped; the lock is held. */
static void
content_follow(
	struct rf_contents *contents,
	struct rf_content *content,
	uint64_t offset,
	uint64_t end)
{
	uint64_t window;
	uint64_t cap;
	int sequential;

	/* The reader goes on from where it was, or from where the read-ahead got to. */
	sequential = content_near(offset, content->read_end);
	if (sequential == 0)
		sequential = content_near(offset, content->ahead_end);

	/* Inside what is being brought is sequential too. */
	if (sequential == 0 && offset >= content->read_end && offset <= content->ahead_end)
		sequential = 1;

	window = 0;
	if (sequential != 0) {
		window = CONTENTS_AHEAD_FIRST;
		if (content->window != 0)
			window = content->window * 2U;

		/* Not more than four seconds of the line, nor than the most. */
		cap = contents->speed * 4U;
		if (cap > RF_CONTENTS_AHEAD_MOST)
			cap = RF_CONTENTS_AHEAD_MOST;

		/* The window stays under it. */
		if (window > cap)
			window = cap;
	}

	/* A jump leaves what was brought for the old place to whoever waits for it. */
	if (sequential == 0)
		content_cancel_unwanted(contents, content);

	/* What is brought ahead ends a window past this FETCH. */
	content->window = window;
	content->read_end = end;
	content->ahead_end = content->size;
	if (window < content->size - end)
		content->ahead_end = end + window;
}

/* Tells whether a FETCH starts near a point. */
static int
content_near(
	uint64_t offset,
	uint64_t point)
{
	/* Both ways, as a reader may step back a little. */
	if (offset + CONTENTS_NEAR < point)
		return 0;

	/* Too far behind. */
	if (point + CONTENTS_NEAR < offset)
		return 0;

	/* Succeeded: near. */
	return 1;
}

/* Gives up one transfer; the lock is held. */
static void
content_cancel(
	struct rf_contents *contents,
	struct content_transfer *transfer)
{
	transfer->cancelled = 1;

	/* A call under way ends soon; one not yet begun sees the flag. */
	if (transfer->in_call != 0)
		rf_server_give_up(contents->options.server, &transfer->turn);
}

/* Gives up every transfer of a content; the lock is held. */
static void
content_cancel_all(
	struct rf_contents *contents,
	struct rf_content *content)
{
	struct content_transfer *transfer;

	/* Each of them. */
	for (transfer = content->transfers; transfer != NULL; transfer = transfer->next)
		content_cancel(contents, transfer);
}

/* Gives up the transfers of a content that no wait wants a unit of; the lock is held. */
static void
content_cancel_unwanted(
	struct rf_contents *contents,
	struct rf_content *content)
{
	struct content_transfer *transfer;
	const struct content_wait *wait;
	int wanted;

	for (transfer = content->transfers; transfer != NULL; transfer = transfer->next) {
		wanted = 0;
		for (wait = content->waits; wait != NULL; wait = wait->next) {
			if (wait->first < transfer->last && transfer->first < wait->last)
				wanted = 1;
		}

		/* One nobody waits for is read-ahead of the old place. */
		if (wanted == 0)
			content_cancel(contents, transfer);
	}
}

/* Takes off a content the waits whose units are all there; the lock is held. */
static struct content_wait *
content_take_satisfied(
	struct rf_content *content)
{
	struct content_wait **at;
	struct content_wait *wait;
	struct content_wait *taken;
	int there;

	/* Walks the waits, taking those that are done. */
	taken = NULL;
	at = &content->waits;
	while (*at != NULL) {
		wait = *at;
		there = rf_units_there(&content->copy->units, wait->first, wait->last);
		if (there == 0) {
			at = &wait->next;
			continue;
		}

		*at = wait->next;
		wait->next = taken;
		taken = wait;
	}

	/* Succeeded: these can be answered. */
	return taken;
}

/* Takes off a content the waits that miss a unit from first to last; the lock is held. */
static struct content_wait *
content_take_range(
	struct rf_content *content,
	uint64_t first,
	uint64_t last)
{
	struct content_wait **at;
	struct content_wait *wait;
	struct content_wait *taken;
	uint64_t from;
	uint64_t to;
	int there;

	taken = NULL;
	at = &content->waits;
	while (*at != NULL) {
		wait = *at;
		from = wait->first;
		if (from < first)
			from = first;

		/* The end of what both have. */
		to = wait->last;
		if (to > last)
			to = last;

		/* A wait outside the range, or whose units in it are there, stays. */
		there = 1;
		if (from < to)
			there = rf_units_there(&content->copy->units, from, to);

		/* It stays on the list. */
		if (there != 0) {
			at = &wait->next;
			continue;
		}

		*at = wait->next;
		wait->next = taken;
		taken = wait;
	}

	/* Succeeded: these cannot have their bytes. */
	return taken;
}

/* Takes off a content every wait; the lock is held. */
static struct content_wait *
content_take_all(
	struct rf_content *content)
{
	struct content_wait *taken;

	taken = content->waits;
	content->waits = NULL;

	/* Succeeded: the list is the caller's. */
	return taken;
}

/* Answers a list of waits that have their bytes; no lock is held. */
static void
content_answer_done(
	struct content_wait *waits)
{
	struct content_wait *next;

	/* Answers each and lets go of it. */
	for (; waits != NULL; waits = next) {
		next = waits->next;
		(void)userfs_answer_done(waits->call);
		free(waits);
	}
}

/* Answers a list of waits with an errno; no lock is held. */
static void
content_answer_error(
	struct content_wait *waits,
	int error)
{
	struct content_wait *next;

	/* Answers each and lets go of it. */
	for (; waits != NULL; waits = next) {
		next = waits->next;
		(void)userfs_answer_error(waits->call, error);
		free(waits);
	}
}

/* The units of one transfer: two seconds of the measured speed, within the bounds; the lock is held. */
static uint64_t
content_length_units(
	const struct rf_contents *contents)
{
	uint64_t bytes;

	bytes = contents->speed * 2U;
	if (bytes < CONTENTS_LENGTH_LEAST)
		bytes = CONTENTS_LENGTH_LEAST;

	/* Not more than one FETCH of the kernel. */
	if (bytes > CONTENTS_LENGTH_MOST)
		bytes = CONTENTS_LENGTH_MOST;

	/* Succeeded: whole units. */
	return bytes / RF_UNIT;
}

/* Tells whether a transfer of a content has a unit; the lock is held. */
static int
content_covered(
	const struct rf_content *content,
	uint64_t unit)
{
	const struct content_transfer *transfer;

	/* A given up one counts too until it ends, so that no unit is brought twice. */
	for (transfer = content->transfers; transfer != NULL; transfer = transfer->next) {
		if (unit >= transfer->first && unit < transfer->last)
			return 1;
	}

	/* Succeeded: nobody is bringing it. */
	return 0;
}

/* Finds the first run of at most most units from from to to that is neither there nor coming; the lock is held. */
static int
content_run(
	const struct rf_content *content,
	uint64_t from,
	uint64_t to,
	uint64_t most,
	uint64_t *first,
	uint64_t *last)
{
	uint64_t unit;
	uint64_t stop;
	int there;
	int covered;

	/* Passes over what is there or coming. */
	for (unit = from; unit < to; unit++) {
		there = rf_units_there(&content->copy->units, unit, unit + 1U);
		covered = content_covered(content, unit);
		if (there == 0 && covered == 0)
			break;
	}

	if (unit >= to)
		return 0;

	/* Follows the run. */
	for (stop = unit + 1U; stop < to && stop - unit < most; stop++) {
		there = rf_units_there(&content->copy->units, stop, stop + 1U);
		covered = content_covered(content, stop);
		if (there != 0 || covered != 0)
			break;
	}

	*first = unit;
	*last = stop;

	/* Succeeded: a run to bring. */
	return 1;
}

/* The run the oldest wait of a content wants brought; the lock is held. */
static int
content_wait_run(
	const struct rf_content *content,
	uint64_t most,
	uint64_t *first,
	uint64_t *last)
{
	const struct content_wait *wait;
	int found;

	/* The waits in their order. */
	for (wait = content->waits; wait != NULL; wait = wait->next) {
		found = content_run(content, wait->first, wait->last, most, first, last);
		if (found != 0)
			return 1;
	}

	/* Succeeded: every wait's units are coming. */
	return 0;
}

/* The run of a content to bring ahead of its reader; the lock is held. */
static int
content_ahead_run(
	const struct rf_content *content,
	uint64_t most,
	uint64_t *first,
	uint64_t *last)
{
	uint64_t from;
	uint64_t to;

	/* Nothing is wanted ahead. */
	if (content->ahead_end <= content->read_end)
		return 0;

	/* From the unit of the last FETCH's end to that of the window's. */
	from = content->read_end / RF_UNIT;
	to = content->ahead_end / RF_UNIT;
	if (content->ahead_end % RF_UNIT != 0)
		to++;

	/* Past where the server's file ended there is nothing. */
	if (to > content->end_unit)
		to = content->end_unit;

	return content_run(content, from, to, most, first, last);
}

/*
 * Starts transfers while there is room: waiting FETCHes before read-ahead, and
 * of each the content that last started one the longest ago.  The lock is held.
 */
static void
content_choose(
	struct rf_contents *contents)
{
	struct rf_content *content;
	struct rf_content *best;
	uint64_t most;
	uint64_t first;
	uint64_t last;
	uint64_t best_first;
	uint64_t best_last;
	int ahead;
	int best_ahead;
	int found;
	int error;

	best_first = 0;
	best_last = 0;
	while (contents->halted == 0 && contents->running < CONTENTS_FETCH_MOST) {
		most = content_length_units(contents);
		best = NULL;
		best_ahead = 0;
		for (content = contents->list; content != NULL; content = content->next) {
			/* A content that is done with, or full, takes no more. */
			if (content->released != 0 || content->gone != 0 || content->running >= CONTENTS_PER_FILE)
				continue;

			/* What somebody waits for, else what is ahead. */
			ahead = 0;
			found = content_wait_run(content, most, &first, &last);
			if (found == 0) {
				ahead = 1;
				found = content_ahead_run(content, most, &first, &last);
			}

			if (found == 0)
				continue;

			/* A wait beats read-ahead; among equals the oldest turn. */
			if (best == NULL || ahead < best_ahead || (ahead == best_ahead && content->turn < best->turn)) {
				best = content;
				best_ahead = ahead;
				best_first = first;
				best_last = last;
			}
		}

		if (best == NULL)
			break;

		/* A transfer that cannot be started is tried at the next event. */
		error = content_start_transfer(contents, best, best_first, best_last);
		if (error != 0)
			break;
	}
}

/* Starts a transfer of the units from first to last; the lock is held. */
static int
content_start_transfer(
	struct rf_contents *contents,
	struct rf_content *content,
	uint64_t first,
	uint64_t last)
{
	struct content_transfer *transfer;
	int error;

	/* Makes the transfer. */
	transfer = calloc(1, sizeof(*transfer));
	if (transfer == NULL)
		return ENOMEM;

	transfer->job.run = content_transfer_run;
	transfer->job.lane = RF_LANE_BULK;
	transfer->content = content;
	transfer->first = first;
	transfer->last = last;

	/* The job takes the lock first, so it is on the list by the time it looks. */
	error = rf_work_add(contents->options.work, &transfer->job);
	if (error != 0) {
		free(transfer);
		return error;
	}

	transfer->next = content->transfers;
	content->transfers = transfer;
	content->running++;
	contents->running++;
	contents->turns++;
	content->turn = contents->turns;

	/* Succeeded: the units are coming. */
	return 0;
}

/* Brings one transfer's units and tells how it went; on a worker. */
static void
content_transfer_run(
	struct rf_job *job)
{
	struct content_transfer *transfer;
	struct rf_content *content;
	struct rf_contents *contents;
	uint64_t start;
	uint64_t stop_at;
	int64_t left_ms;
	int64_t now_ms;
	int stop;
	int error;

	transfer = (struct content_transfer *)job;
	content = transfer->content;
	contents = content->contents;

	(void)pthread_mutex_lock(&contents->lock);

	/* What was given up meanwhile is not asked for. */
	stop = contents->halted;
	if (content->released != 0 || content->gone != 0 || transfer->cancelled != 0)
		stop = 1;

	/* The bytes of the run, the last unit of the file being short. */
	start = transfer->first * RF_UNIT;
	stop_at = transfer->last * RF_UNIT;
	if (stop_at > content->size)
		stop_at = content->size;

	/* While nobody waits, the time without a byte counts from this transfer. */
	now_ms = content_now_ms();
	if (content->waits == NULL)
		content->heard_ms = now_ms;

	/* What is left of that time. */
	left_ms = content->heard_ms + contents->options.stall_ms - now_ms;

	(void)pthread_mutex_unlock(&contents->lock);

	if (stop != 0)
		error = ECANCELED;
	else if (left_ms <= 0)
		error = ETIMEDOUT;
	else
		error = content_bring(transfer, start, (size_t)(stop_at - start), left_ms);

	content_transfer_done(transfer, error);
}

/* Reads a run of the file from the server into the kernel; returns the errno. */
static int
content_bring(
	struct content_transfer *transfer,
	uint64_t start,
	size_t length,
	int64_t left_ms)
{
	struct rf_content *content;
	struct rf_contents *contents;
	const struct rf_backend *backend;
	struct content_receive receive;
	struct rf_file *file;
	uint64_t end;
	size_t units;
	size_t came;
	size_t unit;
	int64_t began_ms;
	int64_t took_ms;
	int64_t wait_ms;
	int error;

	content = transfer->content;
	contents = content->contents;
	backend = rf_server_backend(contents->options.server);

	/* The disk must have the room. */
	error = rf_cache_room(contents->options.cache, length);
	if (error != 0)
		return ENOSPC;

	/* The bytes are gathered into whole units. */
	units = (size_t)(transfer->last - transfer->first);
	memset(&receive, 0, sizeof(receive));
	receive.contents = contents;
	receive.content = content;
	receive.transfer = transfer;
	receive.start = start;
	receive.length = length;
	receive.buffer = malloc(length);
	receive.got = calloc(units, sizeof(*receive.got));
	receive.filled = calloc(units, sizeof(*receive.filled));
	error = 0;
	if (receive.buffer == NULL || receive.got == NULL || receive.filled == NULL)
		error = EIO;

	/* A call waits no longer than the time without a byte that is left. */
	wait_ms = contents->options.patience_ms;
	if (wait_ms > left_ms)
		wait_ms = left_ms;

	if (error == 0)
		error = rf_server_enter(contents->options.server, &transfer->turn, wait_ms, contents->options.patience_ms, 0);

	/* A call that cannot start ends the transfer. */
	if (error != 0) {
		free(receive.buffer);
		free(receive.got);
		free(receive.filled);
		return error;
	}

	(void)pthread_mutex_lock(&contents->lock);

	/* From here a give up reaches the call. */
	transfer->in_call = 1;
	if (transfer->cancelled != 0 || contents->halted != 0 || content->released != 0)
		rf_server_give_up(contents->options.server, &transfer->turn);

	(void)pthread_mutex_unlock(&contents->lock);

	/* Opens the file on this connection, then reads. */
	began_ms = content_now_ms();
	end = UINT64_MAX;
	error = content_file(contents, content, &transfer->turn, &file);
	if (error == 0) {
		began_ms = content_now_ms();
		error = backend->read(transfer->turn.object, &transfer->turn.call, file, start, length, content_sink, &receive, &end);
	}

	took_ms = content_now_ms() - began_ms;

	(void)pthread_mutex_lock(&contents->lock);

	transfer->in_call = 0;

	(void)pthread_mutex_unlock(&contents->lock);

	rf_server_leave(contents->options.server, &transfer->turn, error);

	/* A read that ran to its end tells the speed, and whether the file ended short. */
	if (error == 0) {
		came = 0;
		for (unit = 0; unit < units; unit++)
			came += receive.got[unit];

		content_measure(contents, came, took_ms);
		content_check_whole(contents, transfer);
	}

	free(receive.buffer);
	free(receive.got);
	free(receive.filled);

	/* The caller answers who waits with what went wrong. */
	if (error != 0)
		return error;

	/* Succeeded: the run came. */
	return 0;
}

/* Gives the server's open file of a content on a turn's connection, opening it when it is not; returns the errno. */
static int
content_file(
	struct rf_contents *contents,
	struct rf_content *content,
	struct rf_turn *turn,
	struct rf_file **file)
{
	const struct rf_backend *backend;
	struct rf_info info;
	struct rf_version version;
	struct rf_file *opened;
	int64_t now_ms;
	int ended;
	int same;
	int error;

	backend = rf_server_backend(contents->options.server);

	(void)pthread_mutex_lock(&contents->lock);

	/* Waits while another transfer opens the file; one open of this connection serves all. */
	for (;;) {
		if (content->file != NULL && content->file_generation == turn->generation) {
			*file = content->file;
			(void)pthread_mutex_unlock(&contents->lock);
			return 0;
		}

		if (content->opening == 0)
			break;

		now_ms = content_now_ms();
		content_wait_until(contents, now_ms + CONTENTS_PEEK_MS);
		ended = rf_call_ended(&turn->call);
		if (ended != 0) {
			(void)pthread_mutex_unlock(&contents->lock);
			return ended;
		}
	}

	content->opening = 1;

	(void)pthread_mutex_unlock(&contents->lock);

	/* A file of an older connection is let go by that connection's close, and is not closed here. */
	opened = NULL;
	memset(&info, 0, sizeof(info));
	error = backend->open_file(turn->object, &turn->call, content->path, RF_OPEN_READ, 0, &info, &opened);

	(void)pthread_mutex_lock(&contents->lock);

	content->opening = 0;
	if (error == 0) {
		content->file = opened;
		content->file_generation = turn->generation;

		/* A file that is not what the open saw is read but its copy not kept. */
		rf_version_of(&info, &version);
		same = rf_version_same(&content->version, &version);
		if (same == 0)
			content->drop = 1;
	}

	(void)pthread_cond_broadcast(&contents->changed);

	(void)pthread_mutex_unlock(&contents->lock);

	if (error != 0)
		return error;

	*file = opened;

	/* Succeeded: the file is open. */
	return 0;
}

/* Takes one piece of a read and gives the kernel each unit that is whole now. */
static int
content_sink(
	void *context,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct content_receive *receive;
	struct rf_contents *contents;
	struct rf_content *content;
	size_t at;
	size_t first;
	size_t last;
	size_t unit;
	size_t stop_unit;
	size_t low;
	size_t high;
	size_t whole;
	int stop;
	int error;

	receive = context;
	contents = receive->contents;
	content = receive->content;

	/* Only what was asked for is taken. */
	if (offset < receive->start || size > receive->length || offset - receive->start > receive->length - size)
		return EIO;

	/* An empty piece says nothing. */
	if (size == 0U)
		return 0;

	/* The bytes came, which keeps the time without a byte from running out. */
	(void)pthread_mutex_lock(&contents->lock);

	content->heard_ms = content_now_ms();
	stop = contents->halted;
	if (content->released != 0 || content->gone != 0 || receive->transfer->cancelled != 0)
		stop = 1;

	(void)pthread_mutex_unlock(&contents->lock);

	rf_server_heard(contents->options.server);
	if (stop != 0)
		return ECANCELED;

	/* Puts the piece in its place and counts it into its units. */
	at = (size_t)(offset - receive->start);
	memcpy(receive->buffer + at, bytes, size);
	first = at / RF_UNIT;
	last = (at + size - 1U) / RF_UNIT;
	for (unit = first; unit <= last; unit++) {
		low = unit * RF_UNIT;
		if (low < at)
			low = at;

		/* Its end within the piece. */
		high = (unit + 1U) * RF_UNIT;
		if (high > at + size)
			high = at + size;

		receive->got[unit] += (uint32_t)(high - low);
	}

	/* Gives the kernel each run of units that became whole. */
	unit = first;
	while (unit <= last) {
		whole = content_unit_bytes(receive, unit);
		if (receive->filled[unit] != 0 || receive->got[unit] != whole) {
			unit++;
			continue;
		}

		/* Joins the whole units that follow. */
		for (stop_unit = unit + 1U; stop_unit <= last; stop_unit++) {
			whole = content_unit_bytes(receive, stop_unit);
			if (receive->filled[stop_unit] != 0 || receive->got[stop_unit] != whole)
				break;
		}

		error = content_fill(receive, unit, stop_unit);
		if (error != 0)
			return error;

		memset(receive->filled + unit, 1, stop_unit - unit);
		unit = stop_unit;
	}

	/* Succeeded: the piece is taken. */
	return 0;
}

/* The bytes of a unit of a transfer, the last one of the file being short. */
static size_t
content_unit_bytes(
	const struct content_receive *receive,
	size_t unit)
{
	size_t left;

	left = receive->length - unit * RF_UNIT;
	if (left > RF_UNIT)
		return RF_UNIT;

	/* Succeeded: the short last one. */
	return left;
}

/* Gives the kernel the units from first to last of a transfer and answers who has all it waited for. */
static int
content_fill(
	struct content_receive *receive,
	size_t first,
	size_t last)
{
	struct rf_contents *contents;
	struct rf_content *content;
	struct content_wait *satisfied;
	size_t low;
	size_t high;
	uint64_t unit;
	int error;

	contents = receive->contents;
	content = receive->content;
	low = first * RF_UNIT;
	high = last * RF_UNIT;
	if (high > receive->length)
		high = receive->length;

	error = content_give(receive, receive->start + low, receive->buffer + low, high - low);
	if (error == ENOENT) {
		/* The kernel let go of the content; the RELEASE follows. */
		(void)pthread_mutex_lock(&contents->lock);

		content->gone = 1;

		(void)pthread_mutex_unlock(&contents->lock);
		return ECANCELED;
	}

	if (error == ECANCELED || error == ENOSPC)
		return error;

	/* Any other refusal is the daemon's own fault. */
	if (error != 0)
		return EIO;

	(void)pthread_mutex_lock(&contents->lock);

	unit = receive->transfer->first;
	rf_units_add(&content->copy->units, unit + first, unit + last);
	content->known = 1;
	satisfied = content_take_satisfied(content);

	(void)pthread_mutex_unlock(&contents->lock);

	content_answer_done(satisfied);

	/* Succeeded: the kernel has the units. */
	return 0;
}

/*
 * One userfs_fill.  Right after the OPEN was answered the kernel may not have
 * the content yet and says ENOENT; it is given a moment to take it.
 */
static int
content_give(
	struct content_receive *receive,
	uint64_t offset,
	const uint8_t *bytes,
	size_t length)
{
	struct rf_contents *contents;
	struct rf_content *content;
	int64_t until_ms;
	int64_t now_ms;
	int known;
	int stop;
	int error;

	contents = receive->contents;
	content = receive->content;
	now_ms = content_now_ms();
	until_ms = now_ms + CONTENTS_ARRIVING_MS;

	for (;;) {
		(void)pthread_mutex_lock(&contents->lock);

		/* Read before the fill: a FETCH may show the content while the fill is refused. */
		known = content->known;
		stop = contents->halted;
		if (content->released != 0 || receive->transfer->cancelled != 0)
			stop = 1;

		(void)pthread_mutex_unlock(&contents->lock);

		error = userfs_fill(contents->options.session, content->number, offset, bytes, length);
		if (error != ENOENT)
			break;

		if (stop != 0)
			return ECANCELED;

		/* A content the kernel once had, or never takes, is over. */
		now_ms = content_now_ms();
		if (known != 0 || now_ms >= until_ms)
			break;

		(void)pthread_mutex_lock(&contents->lock);

		content_wait_until(contents, now_ms + CONTENTS_ARRIVING_STEP_MS);

		(void)pthread_mutex_unlock(&contents->lock);
	}

	/* The caller takes the kernel's refusal. */
	if (error != 0)
		return error;

	/* Succeeded: the kernel has the bytes. */
	return 0;
}

/* Takes a finished transfer's speed into the mount's. */
static void
content_measure(
	struct rf_contents *contents,
	size_t bytes,
	int64_t took_ms)
{
	uint64_t measured;

	/* A read of nothing says nothing of the line. */
	if (bytes == 0U)
		return;

	/* A read within a millisecond counts as one. */
	if (took_ms < 1)
		took_ms = 1;

	measured = (uint64_t)bytes * 1000U / (uint64_t)took_ms;

	(void)pthread_mutex_lock(&contents->lock);

	contents->speed = contents->speed - contents->speed / 4U + measured / 4U;

	(void)pthread_mutex_unlock(&contents->lock);
}

/* A read that succeeded without all its units met the server's end early: those who wait for the rest get EIO. */
static void
content_check_whole(
	struct rf_contents *contents,
	struct content_transfer *transfer)
{
	struct rf_content *content;
	struct content_wait *failed;
	uint64_t first;
	uint64_t last;
	int absent;

	content = transfer->content;
	failed = NULL;

	(void)pthread_mutex_lock(&contents->lock);

	absent = rf_units_absent(&content->copy->units, transfer->first, transfer->last, &first, &last);
	if (absent != 0 && content->released == 0) {
		/* The file is shorter than it was: the copy is not kept, and nothing past here is brought ahead. */
		content->drop = 1;
		if (first < content->end_unit)
			content->end_unit = first;

		/* The reader is read ahead no further. */
		content->window = 0;
		content->ahead_end = content->read_end;
		failed = content_take_range(content, first, transfer->last);
	}

	(void)pthread_mutex_unlock(&contents->lock);

	content_answer_error(failed, EIO);
}

/* Takes a transfer off its content, answers who it cannot serve, and starts the next ones. */
static void
content_transfer_done(
	struct content_transfer *transfer,
	int error)
{
	struct rf_content *content;
	struct rf_contents *contents;
	struct content_transfer **at;
	struct content_wait *failed;
	int64_t now_ms;
	int expired;
	int retry;
	int shown;

	content = transfer->content;
	contents = content->contents;
	failed = NULL;
	shown = 0;

	(void)pthread_mutex_lock(&contents->lock);

	/* Takes it off the content. */
	for (at = &content->transfers; *at != NULL; at = &(*at)->next) {
		if (*at == transfer) {
			*at = transfer->next;
			break;
		}
	}

	content->running--;
	contents->running--;

	/* A given up one says nothing; a lost connection is tried again while the time lasts. */
	if (error != 0 && error != ECANCELED) {
		now_ms = content_now_ms();
		expired = now_ms >= content->heard_ms + contents->options.stall_ms;
		retry = error == ENOTCONN && expired == 0;
		if (retry == 0) {
			shown = content_errno(error);
			if (error == ENOTCONN && expired != 0)
				shown = ETIMEDOUT;

			/* Those who wait for its units cannot have them; nothing is brought ahead of a failure. */
			failed = content_take_range(content, transfer->first, transfer->last);
			content->window = 0;
			content->ahead_end = content->read_end;
		}
	}

	content_choose(contents);
	content_maybe_finish(contents, content);

	(void)pthread_mutex_unlock(&contents->lock);

	content_answer_error(failed, shown);
	free(transfer);
}

/* Gives a released content to a worker once nothing runs for it; the lock is held. */
static void
content_maybe_finish(
	struct rf_contents *contents,
	struct rf_content *content)
{
	int error;

	/* Not before the RELEASE, the answer to the OPEN and the last transfer. */
	if (content->released == 0 || content->running != 0U || content->answering != 0 || content->finishing != 0)
		return;

	content->finishing = 1;
	content->finish.job.run = content_finish_run;
	content->finish.job.lane = RF_LANE_BULK;
	content->finish.content = content;

	/* A closing mount gives it back itself. */
	error = rf_work_add(contents->options.work, &content->finish.job);
	if (error != 0)
		content->finishing = 0;
}

/* Gives back a released content's node, copy and file; on a worker. */
static void
content_finish_run(
	struct rf_job *job)
{
	struct content_finish *finish;
	struct rf_content *content;
	struct rf_contents *contents;
	struct rf_content **at;
	int keep;

	finish = (struct content_finish *)job;
	content = finish->content;
	contents = content->contents;

	(void)pthread_mutex_lock(&contents->lock);

	keep = content->drop == 0;

	(void)pthread_mutex_unlock(&contents->lock);

	rf_folders_let(contents->options.folders, content->node);
	rf_cache_give(contents->options.cache, content->copy, keep, 0);

	(void)pthread_mutex_lock(&contents->lock);

	/* An open that waited for the copy may go on. */
	for (at = &contents->list; *at != NULL; at = &(*at)->next) {
		if (*at == content) {
			*at = content->next;
			break;
		}
	}

	(void)pthread_cond_broadcast(&contents->changed);

	(void)pthread_mutex_unlock(&contents->lock);

	content_close_file(contents, content);
	free(content->path);
	free(content);
}

/* Closes a content's file on the server when its connection still stands. */
static void
content_close_file(
	struct rf_contents *contents,
	struct rf_content *content)
{
	const struct rf_backend *backend;
	struct rf_turn turn;
	struct rf_info info;
	int error;

	/* A content no transfer opened a file for has none. */
	if (content->file == NULL)
		return;

	/* An unreachable server is left to forget the file with its connection. */
	error = rf_server_enter(contents->options.server, &turn, CONTENTS_CLOSE_MS, 0, 0);
	if (error != 0)
		return;

	/* A file of another connection went with it. */
	if (turn.generation == content->file_generation) {
		backend = rf_server_backend(contents->options.server);
		memset(&info, 0, sizeof(info));
		error = backend->close_file(turn.object, &turn.call, content->file, &info);
	}

	rf_server_leave(contents->options.server, &turn, error);
}

/* Splits a time, keeping the nanoseconds in their range. */
static void
content_time(
	const struct timespec *from,
	int64_t *seconds,
	uint32_t *nanoseconds)
{
	long nsec;

	/* Keeps the nanoseconds in range. */
	nsec = from->tv_nsec;
	if (nsec < 0)
		nsec = 0;

	/* The kernel refuses a second or more. */
	if (nsec > 999999999L)
		nsec = 999999999L;

	/* Writes them. */
	*seconds = (int64_t)from->tv_sec;
	*nanoseconds = (uint32_t)nsec;
}

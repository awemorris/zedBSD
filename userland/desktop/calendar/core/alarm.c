/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's alarms (alarm.h).
 *
 * The rules: an alarm is told when its moment has come (within the last 24
 * hours), it has no mark, and it lies after the floor; if it was found later
 * than the moment already looked up to, it is told only while the event has
 * not started.  One told more than 15 minutes late whose event is over is
 * only marked.  The file is written after the notifications were given, so a
 * program that stops in between tells twice rather than never.
 *
 * The file "told" holds "2 <until> <floor>" and one "<when> <hash>" line a
 * mark.  A file that cannot be read is as if there were none; a file that
 * cannot be written is remembered in the program.
 */

#include "alarm.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* A day, in seconds. */
#define ALARM_DAY		86400

/* How far back an alarm is still told, how long a mark is kept, and how late an alarm of an event that is over is silent. */
#define ALARM_BACK		ALARM_DAY
#define ALARM_KEPT		(25 * 3600)
#define ALARM_LATE		900

/* How far a clock may run ahead of the file before the file is taken as now. */
#define ALARM_AHEAD		60

/* The turns looked at around a range, and the minutes an alert may be before or after its start. */
#define ALARM_REACH		(40 * (int64_t)ALARM_DAY)
#define ALARM_BEFORE_MAX	(28 * 1440)
#define ALARM_AFTER_MAX		1440

/* How far ahead the next alarm is looked for once none is near. */
#define ALARM_FAR		(3660 * (int64_t)ALARM_DAY)

/* The longest file read, and the longest path of it with its name. */
#define ALARM_FILE_MAX		32768U
#define ALARM_PATH_MAX		(CE_PATH_MAX + 32U)

/* The most alarms one look says anything about. */
#define ALARM_SAY_LOOK		256U

/* How long one wait for the lock is, in nanoseconds. */
#define ALARM_WAIT_NS		10000000L

/* What one walk over a group's turns holds. */
struct alarm_walk {
	int64_t after;
	int64_t until;
	const struct ce_zone *shown;
	const int *standard;
	size_t standard_count;
	int (*each)(void *context, const struct ce_ring *ring);
	void *context;
	int result;
};

/* The earliest alarm a walk found. */
struct alarm_first {
	int64_t when;
};

/* One notification chosen to be said: the alarm and whether it stays. */
struct alarm_chosen {
	const struct ce_ring *ring;
	const char *title;
};

/*
 * What this program could not write, kept so that it does not tell again
 * while it runs: valid while the last write failed, for one folder.
 */
static struct {
	int valid;
	char directory[CE_PATH_MAX];
	int64_t until;
	int64_t floor;
	struct ce_mark marks[CE_TOLD_MARKS];
	size_t mark_count;
} alarm_memory;

static int alarm_make_folders(const char *directory);
static int alarm_lock(const char *directory, unsigned wait_ms, int *descriptor);
static int alarm_read(const char *directory, struct ce_told *told);
static void alarm_remember(const struct ce_told *told);
static void alarm_merge(struct ce_told *told);
static uint64_t alarm_hash(uint64_t hash, const char *text, size_t length);
static uint64_t alarm_turn(const struct ce_ring *ring);
static int alarm_marked(const struct ce_told *told, int64_t when, uint64_t turn);
static void alarm_add_mark(struct ce_told *told, int64_t when, uint64_t turn);
static void alarm_unlock(struct ce_told *told);
static int alarm_walk_turn(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static int alarm_of_minutes(struct alarm_walk *walk, const struct ce_event *event, const struct ce_turn *turn, int64_t end, int minutes);
static int alarm_first_take(void *context, const struct ce_ring *ring);
static int alarm_order(const void *left, const void *right);
static void alarm_say_one(const struct alarm_chosen *chosen, int64_t now, const struct ce_zone *shown, const struct ce_words *words, struct ce_say *say);
static void alarm_say_many(size_t count, const struct alarm_chosen *first, const struct ce_zone *shown, const struct ce_words *words, struct ce_say *say);
static void alarm_day(int64_t instant, const struct ce_zone *shown, char *text, size_t room);
static void alarm_time(int64_t instant, const struct ce_zone *shown, char *text, size_t room);
static void alarm_fill(char *out, size_t room, const char *pattern, const char *first, const char *second, const char *third);
static void alarm_cut(char *to, size_t room, const char *from);

/*
 * Takes the lock of the folder and reads what was told.  Returns 0, or
 * ETIMEDOUT when another program holds the lock for longer than wait_ms.
 * A folder that cannot be made or locked still gives a record, without a
 * lock.  The first time ever, nothing before now is told.
 */
int
ce_told_begin(
	const char *directory,
	int64_t now,
	unsigned wait_ms,
	struct ce_told *told)
{
	int error;
	int read_error;

	if (directory == NULL || told == NULL)
		return EINVAL;
	memset(told, 0, sizeof(*told));
	told->descriptor = -1;
	(void)snprintf(told->directory, sizeof(told->directory), "%s", directory);

	/* The folder and its lock; only another holder makes the look wait. */
	(void)alarm_make_folders(directory);
	error = alarm_lock(directory, wait_ms, &told->descriptor);
	if (error == ETIMEDOUT)
		return ETIMEDOUT;

	/* What was told before. */
	read_error = alarm_read(directory, told);
	if (read_error != 0) {
		told->until = now;
		told->floor = now;
		told->mark_count = 0;
	}
	if (alarm_memory.valid && strcmp(alarm_memory.directory, directory) == 0) {
		if (read_error != 0) {
			told->until = alarm_memory.until;
			told->floor = alarm_memory.floor;
		}
		alarm_merge(told);
	}

	/* A clock put back does not silence what follows: the file's moments are now. */
	if (told->until > now + ALARM_AHEAD)
		told->until = now;
	if (told->floor > now + ALARM_AHEAD)
		told->floor = now;

	/* Succeeded: the record is read. */
	return 0;
}

/*
 * Tells whether an alarm is to be told now.
 */
int
ce_told_due(
	const struct ce_told *told,
	const struct ce_ring *ring,
	int64_t now)
{
	uint64_t turn;
	int marked;

	if (told == NULL || ring == NULL || ring->event == NULL)
		return 0;

	/* Only an alarm whose moment has come, not more than a day ago, and after the floor. */
	if (ring->when > now)
		return 0;
	if (ring->when <= now - ALARM_BACK)
		return 0;
	if (ring->when <= told->floor)
		return 0;

	/* One already told is not told again. */
	turn = alarm_turn(ring);
	marked = alarm_marked(told, ring->when, turn);
	if (marked)
		return 0;

	/* One found after its moment was looked past is told only before the event starts. */
	if (ring->when <= told->until && ring->start <= now)
		return 0;

	return 1;
}

/*
 * Records an alarm as told.
 */
void
ce_told_mark(
	struct ce_told *told,
	const struct ce_ring *ring)
{
	uint64_t turn;
	int marked;

	if (told == NULL || ring == NULL || ring->event == NULL)
		return;
	turn = alarm_turn(ring);
	marked = alarm_marked(told, ring->when, turn);
	if (marked)
		return;
	alarm_add_mark(told, ring->when, turn);
}

/*
 * Takes an alarm of a look: marks a due one and answers whether it is to be
 * said (one more than 15 minutes late whose event is over is not).
 */
int
ce_told_take(
	struct ce_told *told,
	const struct ce_ring *ring,
	int64_t now)
{
	int due;

	due = ce_told_due(told, ring, now);
	if (!due)
		return 0;
	ce_told_mark(told, ring);

	/* A late alarm of an event that is over is silent. */
	if (now - ring->when > ALARM_LATE && ring->end <= now)
		return 0;

	return 1;
}

/*
 * Writes what was told, looked up to until, and lets the lock go.  Returns
 * 0 or the error of the write; the record is then remembered in the program.
 */
int
ce_told_end(
	struct ce_told *told,
	int64_t until)
{
	char path[ALARM_PATH_MAX];
	char *text;
	size_t at;
	size_t room;
	size_t index;
	size_t kept;
	int error;

	if (told == NULL)
		return EINVAL;

	/* Marks too old to matter are not kept. */
	kept = 0;
	for (index = 0; index < told->mark_count; index++) {
		if (told->marks[index].when <= until - ALARM_KEPT)
			continue;
		told->marks[kept] = told->marks[index];
		kept++;
	}
	told->mark_count = kept;
	told->until = until;

	/* The text of the file. */
	room = 64U + told->mark_count * 48U;
	text = malloc(room);
	if (text == NULL) {
		alarm_remember(told);
		alarm_unlock(told);
		return ENOMEM;
	}
	at = (size_t)snprintf(text, room, "2 %lld %lld\n", (long long)told->until, (long long)told->floor);
	for (index = 0; index < told->mark_count; index++)
		at += (size_t)snprintf(text + at, room - at, "%lld %016llx\n", (long long)told->marks[index].when, (unsigned long long)told->marks[index].turn);

	/* Written beside, flushed and renamed over. */
	(void)snprintf(path, sizeof(path), "%s/told", told->directory);
	error = ce_file_save(path, text, at);
	free(text);

	/* What could not be written is remembered. */
	if (error != 0) {
		alarm_remember(told);
	} else {
		alarm_memory.valid = 0;
	}
	alarm_unlock(told);

	return error;
}

/*
 * Lets the lock go without writing.
 */
void
ce_told_drop(
	struct ce_told *told)
{
	if (told == NULL)
		return;
	alarm_unlock(told);
}

/*
 * Gives the alarms of a group whose moment lies after after and up to until,
 * until each answers anything but 0, which is then returned.  standard is
 * the calendar's alarms for an event that takes the calendar's (minutes
 * before the start).  A declined meeting rings nothing.
 */
int
ce_rings(
	const struct ce_group *group,
	int64_t after,
	int64_t until,
	const struct ce_zone *shown,
	const int *standard,
	size_t standard_count,
	int (*each)(void *context, const struct ce_ring *ring),
	void *context)
{
	struct alarm_walk walk;
	unsigned partly;
	int error;

	if (group == NULL || each == NULL)
		return EINVAL;
	if (shown == NULL)
		shown = ce_zone_system();
	if (until <= after)
		return 0;

	memset(&walk, 0, sizeof(walk));
	walk.after = after;
	walk.until = until;
	walk.shown = shown;
	walk.standard = standard;
	walk.standard_count = standard_count;
	walk.each = each;
	walk.context = context;

	/* The turns that start around the range. */
	error = ce_group_each(group, after - ALARM_REACH, until + ALARM_REACH, shown, alarm_walk_turn, &walk, &partly);
	if (walk.result != 0)
		return walk.result;

	return error;
}

/*
 * Reports the moment of the first alarm of a group after until, or
 * INT64_MAX when there is none within ten years.
 */
int64_t
ce_ring_next(
	const struct ce_group *group,
	int64_t until,
	const struct ce_zone *shown,
	const int *standard,
	size_t standard_count)
{
	struct alarm_first first;

	first.when = INT64_MAX;
	(void)ce_rings(group, until, until + ALARM_REACH, shown, standard, standard_count, alarm_first_take, &first);
	if (first.when != INT64_MAX)
		return first.when;

	/* Nothing near: one further on is still to come (the program that rings it stays). */
	(void)ce_rings(group, until + ALARM_REACH, until + ALARM_FAR, shown, standard, standard_count, alarm_first_take, &first);

	return first.when;
}

/*
 * Makes the notifications of the alarms to be said: one each for 5 at most,
 * or one that says how many there are.  Copies with the same title, start
 * and moment are one.  say holds room for CE_SAY_MAX.
 */
int
ce_rings_say(
	const struct ce_ring *rings,
	size_t count,
	int64_t now,
	const struct ce_zone *shown,
	const struct ce_words *words,
	struct ce_say *say,
	size_t *says)
{
	struct alarm_chosen chosen[ALARM_SAY_LOOK];
	const struct ce_ring *ring;
	const char *title;
	size_t index;
	size_t other;
	size_t total;
	int same;

	if (words == NULL || say == NULL || says == NULL || (rings == NULL && count != 0))
		return EINVAL;
	*says = 0;
	if (shown == NULL)
		shown = ce_zone_system();

	/* Each alarm once: copies with the same title, start and moment are one. */
	total = 0;
	for (index = 0; index < count && total < ALARM_SAY_LOOK; index++) {
		ring = &rings[index];
		title = ring->event->title != NULL ? ring->event->title : "";
		same = 0;
		for (other = 0; other < total && !same; other++) {
			if (chosen[other].ring->start != ring->start || chosen[other].ring->when != ring->when)
				continue;
			if (strcmp(chosen[other].title, title) == 0)
				same = 1;
		}
		if (same)
			continue;
		chosen[total].ring = ring;
		chosen[total].title = title;
		total++;
	}
	if (total == 0)
		return 0;
	qsort(chosen, total, sizeof(chosen[0]), alarm_order);

	/* Too many are summed into one. */
	if (total > CE_SAY_MAX) {
		alarm_say_many(total, &chosen[0], shown, words, &say[0]);
		*says = 1;
		return 0;
	}
	for (index = 0; index < total; index++)
		alarm_say_one(&chosen[index], now, shown, words, &say[index]);
	*says = total;

	return 0;
}

/* Makes the folder and the ones above it, for the user alone. */
static int
alarm_make_folders(
	const char *directory)
{
	char path[CE_PATH_MAX];
	size_t index;
	size_t length;
	int status;
	int error;

	(void)snprintf(path, sizeof(path), "%s", directory);
	length = strlen(path);
	for (index = 1; index <= length; index++) {
		if (path[index] != '/' && path[index] != '\0')
			continue;
		path[index] = '\0';
		status = mkdir(path, 0700);
		error = errno;
		if (status != 0 && error != EEXIST)
			return error;
		if (index < length)
			path[index] = '/';
	}

	return 0;
}

/* Takes the folder's lock, waiting up to wait_ms; descriptor stays -1 when the lock cannot be had at all. */
static int
alarm_lock(
	const char *directory,
	unsigned wait_ms,
	int *descriptor)
{
	char path[ALARM_PATH_MAX];
	struct timespec pause;
	unsigned waited;
	int status;
	int error;
	int fd;

	(void)snprintf(path, sizeof(path), "%s/told.lock", directory);
	fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;

	/* Tries until the other holder lets go or the time is up. */
	waited = 0;
	for (;;) {
		status = flock(fd, LOCK_EX | LOCK_NB);
		error = errno;
		if (status == 0)
			break;
		if (error != EWOULDBLOCK && error != EINTR) {
			(void)close(fd);
			return error;
		}
		if (waited >= wait_ms) {
			(void)close(fd);
			return ETIMEDOUT;
		}
		pause.tv_sec = 0;
		pause.tv_nsec = ALARM_WAIT_NS;
		(void)nanosleep(&pause, NULL);
		waited += (unsigned)(ALARM_WAIT_NS / 1000000L);
	}
	*descriptor = fd;

	return 0;
}

/* Reads the file into a record; anything but a whole good file is an error. */
static int
alarm_read(
	const char *directory,
	struct ce_told *told)
{
	char path[ALARM_PATH_MAX];
	char *text;
	char *line;
	char *end;
	char *rest;
	long long when;
	long long until;
	long long floor_at;
	unsigned long long turn;
	ssize_t got;
	size_t length;
	int fd;
	int good;

	(void)snprintf(path, sizeof(path), "%s/told", directory);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	text = malloc(ALARM_FILE_MAX + 1U);
	if (text == NULL) {
		(void)close(fd);
		return ENOMEM;
	}

	/* The whole file, no longer than the bound. */
	length = 0;
	for (;;) {
		got = read(fd, text + length, ALARM_FILE_MAX - length);
		if (got <= 0)
			break;
		length += (size_t)got;
		if (length == ALARM_FILE_MAX)
			break;
	}
	(void)close(fd);
	if (got < 0 || length == ALARM_FILE_MAX) {
		free(text);
		return EIO;
	}
	text[length] = '\0';

	/* The first line, then one line a mark. */
	good = 1;
	line = text;
	end = strchr(line, '\n');
	if (end == NULL || line[0] != '2' || line[1] != ' ')
		good = 0;
	if (good) {
		*end = '\0';
		until = strtoll(line + 2, &rest, 10);
		if (rest == line + 2 || *rest != ' ')
			good = 0;
	}
	if (good) {
		line = rest + 1;
		floor_at = strtoll(line, &rest, 10);
		if (rest == line || *rest != '\0')
			good = 0;
	}
	if (good) {
		told->until = until;
		told->floor = floor_at;
		told->mark_count = 0;
		line = end + 1;
	}
	while (good && *line != '\0') {
		end = strchr(line, '\n');
		if (end == NULL) {
			good = 0;
			break;
		}
		*end = '\0';
		when = strtoll(line, &rest, 10);
		if (rest == line || *rest != ' ') {
			good = 0;
			break;
		}
		line = rest + 1;
		turn = strtoull(line, &rest, 16);
		if (rest != line + 16 || *rest != '\0') {
			good = 0;
			break;
		}
		alarm_add_mark(told, when, turn);
		line = end + 1;
	}
	free(text);
	if (!good)
		return EILSEQ;

	/* Succeeded: the record is in. */
	return 0;
}

/* Keeps in the program what could not be written. */
static void
alarm_remember(
	const struct ce_told *told)
{
	alarm_memory.valid = 1;
	(void)snprintf(alarm_memory.directory, sizeof(alarm_memory.directory), "%s", told->directory);
	alarm_memory.until = told->until;
	alarm_memory.floor = told->floor;
	memcpy(alarm_memory.marks, told->marks, told->mark_count * sizeof(told->marks[0]));
	alarm_memory.mark_count = told->mark_count;
}

/* Adds what the program remembers to a record read. */
static void
alarm_merge(
	struct ce_told *told)
{
	size_t index;
	int marked;

	if (alarm_memory.until > told->until)
		told->until = alarm_memory.until;
	if (alarm_memory.floor > told->floor)
		told->floor = alarm_memory.floor;
	for (index = 0; index < alarm_memory.mark_count; index++) {
		marked = alarm_marked(told, alarm_memory.marks[index].when, alarm_memory.marks[index].turn);
		if (!marked)
			alarm_add_mark(told, alarm_memory.marks[index].when, alarm_memory.marks[index].turn);
	}
}

/* Folds bytes into an FNV-1a 64-bit hash. */
static uint64_t
alarm_hash(
	uint64_t hash,
	const char *text,
	size_t length)
{
	size_t index;

	for (index = 0; index < length; index++) {
		hash ^= (unsigned char)text[index];
		hash *= 0x100000001b3ULL;
	}

	return hash;
}

/* The mark of an alarm: its event (the one a copy was made from), turn and moment. */
static uint64_t
alarm_turn(
	const struct ce_ring *ring)
{
	const char *uid;
	char when[24];
	uint64_t hash;

	uid = ring->event->copied_from;
	if (uid == NULL || uid[0] == '\0')
		uid = ring->event->uid;
	if (uid == NULL)
		uid = "";
	(void)snprintf(when, sizeof(when), "%lld", (long long)ring->when);

	/* The parts, each ended by a zero byte. */
	hash = 0xcbf29ce484222325ULL;
	hash = alarm_hash(hash, uid, strlen(uid) + 1U);
	hash = alarm_hash(hash, ring->name, strlen(ring->name) + 1U);
	hash = alarm_hash(hash, when, strlen(when));

	return hash;
}

/* Tells whether an alarm has a mark. */
static int
alarm_marked(
	const struct ce_told *told,
	int64_t when,
	uint64_t turn)
{
	size_t index;

	for (index = 0; index < told->mark_count; index++) {
		if (told->marks[index].when == when && told->marks[index].turn == turn)
			return 1;
	}

	return 0;
}

/* Adds a mark; with the marks full the oldest goes and the floor rises to it. */
static void
alarm_add_mark(
	struct ce_told *told,
	int64_t when,
	uint64_t turn)
{
	size_t index;
	size_t oldest;

	if (told->mark_count < CE_TOLD_MARKS) {
		told->marks[told->mark_count].when = when;
		told->marks[told->mark_count].turn = turn;
		told->mark_count++;
		return;
	}

	/* The oldest mark, the new one among them, is given up. */
	oldest = 0;
	for (index = 1; index < told->mark_count; index++) {
		if (told->marks[index].when < told->marks[oldest].when)
			oldest = index;
	}
	if (when <= told->marks[oldest].when) {
		if (when > told->floor)
			told->floor = when;
		return;
	}
	if (told->marks[oldest].when > told->floor)
		told->floor = told->marks[oldest].when;
	told->marks[oldest].when = when;
	told->marks[oldest].turn = turn;
}

/* Lets the lock go. */
static void
alarm_unlock(
	struct ce_told *told)
{
	if (told->descriptor < 0)
		return;
	(void)flock(told->descriptor, LOCK_UN);
	(void)close(told->descriptor);
	told->descriptor = -1;
}

/* Gives the alarms of one turn of a group. */
static int
alarm_walk_turn(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	static const int at_start[1] = { 0 };
	struct alarm_walk *walk;
	const int *minutes;
	size_t count;
	size_t index;
	int stop;

	walk = context;
	if (event->answer == CE_ANSWER_NO)
		return 0;

	/* Which alarms the event takes. */
	minutes = NULL;
	count = 0;
	if ((event->marks & CE_ALARM_NONE) != 0U) {
		count = 0;
	} else if ((event->marks & CE_ALARM_DEFAULT) != 0U) {
		minutes = walk->standard;
		count = walk->standard_count;
	} else if (event->alarm_count != 0U) {
		minutes = event->alarms;
		count = event->alarm_count;
	} else if ((event->marks & CE_ALARM_UNWRITTEN) != 0U && !event->start.all_day) {
		/* One with times and no alarm written rings at its start. */
		minutes = at_start;
		count = 1;
	}

	for (index = 0; index < count; index++) {
		stop = alarm_of_minutes(walk, event, turn, end, minutes[index]);
		if (stop != 0) {
			walk->result = stop;
			return 1;
		}
	}

	return 0;
}

/* Gives one alarm of a turn when its moment lies in the walk's range. */
static int
alarm_of_minutes(
	struct alarm_walk *walk,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end,
	int minutes)
{
	struct ce_ring ring;
	struct ce_time clock;
	int64_t when;

	/* An alarm far from its start is left alone. */
	if (minutes > ALARM_BEFORE_MAX || minutes < -ALARM_AFTER_MAX)
		return 0;

	/* A date's alarm is read on the clock, so that 9 o'clock stays 9 o'clock on a day the clock changes. */
	when = turn->instant - (int64_t)minutes * 60;
	if (event->start.all_day) {
		clock = turn->clock;
		clock.hour = 0;
		clock.minute = 0;
		clock.second = 0;
		ce_clock_add(&clock, 0, -(int64_t)minutes * 60);
		when = ce_zone_instant(walk->shown, &clock, NULL);
	}
	if (when <= walk->after || when > walk->until)
		return 0;

	memset(&ring, 0, sizeof(ring));
	ring.event = event;
	(void)snprintf(ring.name, sizeof(ring.name), "%s", turn->name);
	ring.start = turn->instant;
	ring.end = end;
	ring.when = when;
	ring.all_day = event->start.all_day;

	return walk->each(walk->context, &ring);
}

/* Keeps the earliest moment seen. */
static int
alarm_first_take(
	void *context,
	const struct ce_ring *ring)
{
	struct alarm_first *first;

	first = context;
	if (ring->when < first->when)
		first->when = ring->when;

	return 0;
}

/* Orders the notifications by their start and then their title. */
static int
alarm_order(
	const void *left,
	const void *right)
{
	const struct alarm_chosen *one;
	const struct alarm_chosen *other;

	one = left;
	other = right;
	if (one->ring->start < other->ring->start)
		return -1;
	if (one->ring->start > other->ring->start)
		return 1;

	return strcmp(one->title, other->title);
}

/* Makes the notification of one alarm. */
static void
alarm_say_one(
	const struct alarm_chosen *chosen,
	int64_t now,
	const struct ce_zone *shown,
	const struct ce_words *words,
	struct ce_say *say)
{
	const struct ce_ring *ring;
	const char *title;
	const char *place;
	char start[8];
	char end[8];

	ring = chosen->ring;
	memset(say, 0, sizeof(*say));

	/* The title, the calendar's own words for an event without one. */
	title = chosen->title;
	if (title[0] == '\0')
		title = words->locked;
	alarm_cut(say->title, 128U, title);
	place = ring->event->place;
	if (place != NULL && place[0] == '\0')
		place = NULL;

	/* The words: all day, started some time ago, or the times. */
	alarm_time(ring->start, shown, start, sizeof(start));
	alarm_time(ring->end, shown, end, sizeof(end));
	if (ring->all_day) {
		if (place == NULL) {
			alarm_cut(say->body, sizeof(say->body), words->all_day);
		} else {
			alarm_fill(say->body, sizeof(say->body), words->all_day_place, words->all_day, place, NULL);
		}
	} else if (now - ring->when > ALARM_LATE && ring->start <= now) {
		alarm_fill(say->body, sizeof(say->body), words->started, start, NULL, NULL);
	} else if (place == NULL) {
		alarm_fill(say->body, sizeof(say->body), words->span, start, end, NULL);
	} else {
		alarm_fill(say->body, sizeof(say->body), words->span_place, start, end, place);
	}
	alarm_day(ring->start, shown, say->show, sizeof(say->show));
}

/* Makes the one notification that stands for many. */
static void
alarm_say_many(
	size_t count,
	const struct alarm_chosen *first,
	const struct ce_zone *shown,
	const struct ce_words *words,
	struct ce_say *say)
{
	char number[24];

	memset(say, 0, sizeof(*say));
	(void)snprintf(number, sizeof(number), "%lu", (unsigned long)count);
	alarm_fill(say->title, 128U, words->many, number, NULL, NULL);
	alarm_cut(say->body, sizeof(say->body), words->open);
	alarm_day(first->ring->start, shown, say->show, sizeof(say->show));
}

/* Writes the day of a moment as YYYY-MM-DD. */
static void
alarm_day(
	int64_t instant,
	const struct ce_zone *shown,
	char *text,
	size_t room)
{
	struct ce_time clock;
	int east;

	ce_zone_clock(shown, instant, &clock, &east);
	(void)snprintf(text, room, "%04d-%02d-%02d", clock.year, clock.month, clock.day);
}

/* Writes the time of a moment as HH:MM. */
static void
alarm_time(
	int64_t instant,
	const struct ce_zone *shown,
	char *text,
	size_t room)
{
	struct ce_time clock;
	int east;

	ce_zone_clock(shown, instant, &clock, &east);
	(void)snprintf(text, room, "%02d:%02d", clock.hour, clock.minute);
}

/* Writes a pattern with {1} to {3} filled, cut to the room at a character. */
static void
alarm_fill(
	char *out,
	size_t room,
	const char *pattern,
	const char *first,
	const char *second,
	const char *third)
{
	const char *filled[3];
	const char *from;
	char text[1024];
	size_t at;
	size_t length;
	int place;

	filled[0] = first;
	filled[1] = second;
	filled[2] = third;
	at = 0;
	from = pattern;
	while (*from != '\0' && at + 1U < sizeof(text)) {
		place = -1;
		if (from[0] == '{' && from[1] >= '1' && from[1] <= '3' && from[2] == '}')
			place = from[1] - '1';
		if (place < 0 || filled[place] == NULL) {
			text[at] = *from;
			at++;
			from++;
			continue;
		}
		length = strlen(filled[place]);
		if (length > sizeof(text) - 1U - at)
			length = sizeof(text) - 1U - at;
		memcpy(text + at, filled[place], length);
		at += length;
		from += 3;
	}
	text[at] = '\0';
	alarm_cut(out, room, text);
}

/* Copies a text into room bytes, cut before a half character. */
static void
alarm_cut(
	char *to,
	size_t room,
	const char *from)
{
	size_t length;

	length = strlen(from);
	if (length >= room) {
		length = room - 1U;
		while (length > 0 && ((unsigned char)from[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(to, from, length);
	to[length] = '\0';
}

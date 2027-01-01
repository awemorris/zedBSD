/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's model (model.h): the pictures of what the store keeps, and the
 * thread that reads the files for them.
 *
 * The thread reads the files (cal_store_read) and makes a picture of them;
 * the window thread takes both, puts the data into the store and shows the
 * picture.  A change made in the store since the thread started reading
 * makes its result stale: it is thrown away and read again.  A change of the
 * store, of the range or of the calendars hidden makes the window thread
 * make a picture of the store itself at the next take.
 *
 * The accounts' events are a picture of their own (a part), so that a change
 * of the store does not expand them again; a day's list merges the two.
 */

#include "model.h"

#include "calendar.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The months kept around what is shown, the margin kept from the edge, and the most a range grows to. */
#define MODEL_AROUND		12
#define MODEL_MARGIN		2
#define MODEL_MONTHS_MAX	120

/* The most lines of the days' index. */
#define MODEL_ENTRIES_MAX	2000000U

/* What the thread is asked. */
#define MODEL_JOB_NONE		0
#define MODEL_JOB_RESCAN	1
#define MODEL_JOB_LOAD		2

/* The longest root, with its NUL. */
#define MODEL_ROOT_MAX		512U

/* What a picture is made for: the days, today and the calendars hidden (a bit each). */
struct model_span {
	struct cal_date from;
	struct cal_date to;
	struct cal_date today;
	uint64_t hidden;
};

/* One picture: its turns sorted in the order of a day, and the turns of each day. */
struct cal_picture {
	uint64_t revision;
	struct model_span span;
	struct cal_calendar calendars[CAL_LOCAL_MAX];
	struct cal_turn *turns;
	size_t count;
	size_t room;
	char **words;
	size_t word_count;
	size_t word_room;
	int64_t first_day;
	size_t day_count;
	uint32_t *day_start;
	uint32_t *day_turns;
	int partial;
};

/* The accounts' events: a picture of their turns and their calendars. */
struct cal_part {
	struct cal_picture *picture;
	struct cal_calendar *calendars;
	size_t calendar_count;
	unsigned char *concealed;	/* one a given event: deleted on the screen, not listed */
	size_t event_count;
};

/* What the walk of one item's turns holds; joined is set for an account's event, item for the store's. */
struct model_walk {
	struct cal_picture *picture;
	const struct cal_item *item;
	const struct cal_joined *joined;
	long index;
	unsigned marks;
	const struct ce_event *last_event;
	const char *last_title;
	int64_t center;
	int error;
};

/* What the walk of one item's alarms holds. */
struct model_ringing {
	long item;
	int (*each)(void *context, long item, const struct ce_ring *ring);
	void *context;
};

/* What the thread gives the window thread. */
struct model_result {
	struct cal_data *data;
	struct cal_picture *picture;
	uint64_t revision;
	unsigned zone;
};

/* The model: the thread's state under the lock, the rest the window thread's. */
static struct {
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t wake;
	int running;
	int stop;
	int job;
	struct model_span job_span;
	uint64_t job_revision;
	uint64_t job_stamp;
	unsigned job_zone;
	struct model_result *result;
	char root[MODEL_ROOT_MAX];
	void (*notify)(void *context);
	void *context;

	struct cal_picture *picture;
	struct model_span want;
	unsigned zone;
	int ranged;
	int loaded;
	struct cal_part *part;
	struct cal_calendar calendars[CAL_CALENDARS];

	/* The colors chosen for this computer's calendars, by number (a bit for each chosen). */
	kl_color local_colors[CAL_LOCAL_MAX];
	uint64_t local_colored;
} model = { .lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER };

static void *model_work(void *unused);
static void model_ask(int job);
static void model_install(struct model_result *result);
static void model_result_free(struct model_result *result);
static void model_want(void);
static void model_today(struct cal_date *today);
static struct cal_picture *model_build(const struct cal_data *data, const struct model_span *span);
static int model_today_outside(const struct model_span *span, struct cal_date *next);
static int model_finish(struct cal_picture *picture);
static void model_calendars(struct cal_picture *picture, const struct cal_data *data, uint64_t hidden);
static int model_expand(struct cal_picture *picture, const struct cal_data *data, const struct cal_date *from, const struct cal_date *to);
static int model_expand_joined(struct cal_part *part, const struct cal_joined *events, size_t event_count, const struct cal_date *from, const struct cal_date *to);
static int model_walk_group(struct model_walk *walk, const struct ce_group *group, int64_t first, int64_t last);
static int model_memo_turn(struct model_walk *walk);
static int model_take_turn(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static int model_add(struct model_walk *walk, const struct cal_turn *turn);
static const char *model_word(struct cal_picture *picture, const char *text);
static void model_trim(struct cal_picture *picture, int64_t center);
static int model_time_compare(const void *left, const void *right);
static int model_day_compare(const void *left, const void *right);
static int model_head_compare(const struct cal_turn *one, const struct cal_turn *other);
static int model_rank(const struct cal_turn *turn);
static int model_index(struct cal_picture *picture);
static void model_number(struct cal_picture *picture);
static void model_picture_free(struct cal_picture *picture);
static size_t model_day(const struct cal_picture *picture, const struct cal_date *date, int every, struct cal_turn *turns, size_t capacity, size_t *all);
static void model_day_list(const struct cal_picture *picture, const struct cal_date *date, size_t *at, size_t *end);
static const struct cal_turn *model_store_turn(const struct cal_picture *picture, size_t *at, size_t end, int every);
static const struct cal_turn *model_part_turn(const struct cal_part *part, size_t *at, size_t end, int every);
static int64_t model_midnight(const struct cal_date *date);
static int64_t model_date_day(const struct cal_date *date);
static void model_clock_date(int64_t instant, struct cal_date *date, int *minute);
static void model_rebuild(void);
static int model_ring(void *context, const struct ce_ring *ring);

/*
 * Starts the model's thread and asks it to read the store's root.
 */
int
cal_model_open(
	const char *root,
	void (*notify)(void *context),
	void *context)
{
	int error;

	if (model.running)
		return EBUSY;
	(void)snprintf(model.root, sizeof(model.root), "%s", root);
	model.notify = notify;
	model.context = context;
	model.stop = 0;
	model.job = MODEL_JOB_NONE;
	model_want();

	error = pthread_create(&model.thread, NULL, model_work, NULL);
	if (error != 0)
		return error;
	model.running = 1;
	model_ask(MODEL_JOB_LOAD);

	/* Succeeded: the thread reads. */
	return 0;
}

/*
 * Ends the thread and frees the pictures.
 */
void
cal_model_close(void)
{
	if (model.running) {
		(void)pthread_mutex_lock(&model.lock);
		model.stop = 1;
		(void)pthread_cond_signal(&model.wake);
		(void)pthread_mutex_unlock(&model.lock);
		(void)pthread_join(model.thread, NULL);
		model.running = 0;
	}
	model_result_free(model.result);
	model.result = NULL;
	model_picture_free(model.picture);
	model.picture = NULL;
	cal_part_free(model.part);
	model.part = NULL;
	model.ranged = 0;
	model.loaded = 0;
	model.want.hidden = 0;
}

/*
 * Asks the thread to read the files again if they changed.
 */
void
cal_model_rescan(void)
{
	if (model.running)
		model_ask(MODEL_JOB_RESCAN);
}

/*
 * Reads everything again for another time zone of this computer: the times
 * shown, which were worked out in the one before.
 */
void
cal_model_zone(void)
{
	model.zone++;
	if (model.running)
		model_ask(MODEL_JOB_LOAD);
}

/*
 * Reports the newest picture, made again when what it shows changed.
 */
const struct cal_picture *
cal_model_take(void)
{
	struct model_result *result;
	const struct cal_picture *picture;

	/* What the thread read. */
	result = NULL;
	if (model.running) {
		(void)pthread_mutex_lock(&model.lock);
		result = model.result;
		model.result = NULL;
		(void)pthread_mutex_unlock(&model.lock);
	}
	if (result != NULL)
		model_install(result);

	/* A picture of the store when the one there is old. */
	model_want();
	picture = model.picture;
	if (picture == NULL ||
	    picture->revision != cal_store_revision() ||
	    memcmp(&picture->span, &model.want, sizeof(model.want)) != 0)
		model_rebuild();

	return model.picture;
}

/*
 * Makes a part of the accounts' events over some days, and today when it
 * lies outside them.  It reads nothing of the model's, so that any thread may
 * make one.
 */
struct cal_part *
cal_part_make(
	const struct cal_days *days,
	const struct cal_calendar *calendars,
	size_t calendar_count,
	const struct cal_joined *events,
	size_t event_count)
{
	struct cal_part *part;
	struct cal_date next;
	size_t at;
	int outside;
	int error;

	/* Refuses missing arguments. */
	if (days == NULL || (calendars == NULL && calendar_count != 0) || (events == NULL && event_count != 0))
		return NULL;

	/* The calendars that fit beside the local ones are copied. */
	if (calendar_count > CAL_CALENDARS - CAL_LOCAL_MAX)
		calendar_count = CAL_CALENDARS - CAL_LOCAL_MAX;
	part = calloc(1U, sizeof(*part));
	if (part == NULL)
		return NULL;
	part->calendars = calloc(calendar_count + 1U, sizeof(*part->calendars));
	part->picture = calloc(1U, sizeof(*part->picture));
	part->concealed = calloc(event_count + 1U, sizeof(*part->concealed));
	part->event_count = event_count;
	if (part->calendars == NULL || part->picture == NULL || part->concealed == NULL) {
		cal_part_free(part);
		return NULL;
	}
	if (calendar_count != 0)
		memcpy(part->calendars, calendars, calendar_count * sizeof(*part->calendars));
	part->calendar_count = calendar_count;

	/* Each keeps the color it came with, and alerts until the user's choices are applied. */
	for (at = 0; at < calendar_count; at++) {
		part->calendars[at].own = part->calendars[at].color;
		part->calendars[at].quiet = 0;
	}

	/* The turns over the days, made as the store's picture is. */
	part->picture->span.from = days->from;
	part->picture->span.to = days->to;
	part->picture->span.today = days->today;
	error = model_expand_joined(part, events, event_count, &days->from, &days->to);
	outside = model_today_outside(&part->picture->span, &next);
	if (error == 0 && outside != 0)
		error = model_expand_joined(part, events, event_count, &days->today, &next);
	if (error == 0)
		error = model_finish(part->picture);
	if (error != 0) {
		cal_part_free(part);
		return NULL;
	}

	/* Succeeded: the part is the caller's. */
	return part;
}

/*
 * Frees a part that was not given to the model.
 */
void
cal_part_free(
	struct cal_part *part)
{
	if (part == NULL)
		return;
	model_picture_free(part->picture);
	free(part->calendars);
	free(part->concealed);
	free(part);
}

/*
 * Takes a part to show with the store's events, in place of the one before.
 */
void
cal_model_join(
	struct cal_part *part)
{
	if (part == model.part)
		return;
	cal_part_free(model.part);
	model.part = part;
}

/*
 * Lists an event of the part no more, or again: the ones given to
 * cal_part_make, by their index.  A new part lists every one.
 */
void
cal_model_conceal(
	size_t item,
	int concealed)
{
	if (model.part == NULL || item >= model.part->event_count)
		return;
	model.part->concealed[item] = concealed != 0;
}

/*
 * Reports the days pictures are wanted for.
 */
void
cal_model_days(
	struct cal_days *days)
{
	model_want();
	days->from = model.want.from;
	days->to = model.want.to;
	days->today = model.want.today;
	days->zone = model.zone;
}

/*
 * Gives a calendar of the part another color, at once.
 */
void
cal_model_color(
	const char *key,
	kl_color color)
{
	char name[CAL_KEY_ROOM];
	size_t at;
	int order;
	unsigned count;
	unsigned list;

	/* This computer's are numbered; the choice stays through later pictures. */
	count = (unsigned)cal_list_count();
	for (list = 0; list < count; list++) {
		(void)snprintf(name, sizeof(name), "local/%s", cal_list_name(list));
		order = strcmp(name, key);
		if (order != 0)
			continue;
		model.local_colors[list] = color;
		model.local_colored |= (uint64_t)1 << list;
	}

	if (model.part == NULL)
		return;
	for (at = 0; at < model.part->calendar_count; at++) {
		order = strcmp(model.part->calendars[at].key, key);
		if (order == 0)
			model.part->calendars[at].color = color;
	}
}

/*
 * Reports a day's turns of the calendars shown.
 */
size_t
cal_picture_day(
	const struct cal_picture *picture,
	const struct cal_date *date,
	struct cal_turn *turns,
	size_t capacity,
	size_t *all)
{
	return model_day(picture, date, 0, turns, capacity, all);
}

/*
 * Reports a day's turns of every calendar, hidden or shown.
 */
size_t
cal_picture_day_every(
	const struct cal_picture *picture,
	const struct cal_date *date,
	struct cal_turn *turns,
	size_t capacity,
	size_t *all)
{
	return model_day(picture, date, 1, turns, capacity, all);
}

/*
 * Reports the calendars of a picture, then those of the accounts' part; the
 * list stays until the next call.
 */
const struct cal_calendar *
cal_picture_calendars(
	const struct cal_picture *picture,
	size_t *count)
{
	size_t total;
	unsigned list;

	if (picture == NULL) {
		*count = 0;
		return NULL;
	}

	/* The local calendars, then the accounts'. */
	memcpy(model.calendars, picture->calendars, sizeof(picture->calendars));
	for (list = 0; list < CAL_LOCAL_MAX; list++) {
		if ((model.local_colored & ((uint64_t)1 << list)) != 0U)
			model.calendars[list].color = model.local_colors[list];
	}
	total = CAL_LOCAL_MAX;
	if (model.part != NULL && model.part->calendar_count != 0) {
		memcpy(model.calendars + total, model.part->calendars, model.part->calendar_count * sizeof(*model.calendars));
		total += model.part->calendar_count;
	}
	*count = total;

	return model.calendars;
}

/*
 * Reports the series or event of a turn's number, or NULL.
 */
const struct ce_group *
cal_picture_group(
	const struct cal_picture *picture,
	int64_t event)
{
	if (picture == NULL)
		return NULL;
	return cal_store_group(cal_store_index(event));
}

/*
 * Tells whether turns were left out for being too many.
 */
int
cal_picture_partial(
	const struct cal_picture *picture)
{
	if (picture == NULL)
		return 0;
	if (model.part != NULL && model.part->picture->partial)
		return 1;
	return picture->partial;
}

/*
 * Widens the range the pictures hold to keep a year around the days shown.
 */
void
cal_model_range(
	const struct cal_date *first,
	const struct cal_date *last)
{
	struct cal_date near_first;
	struct cal_date near_last;
	struct cal_date from;
	struct cal_date to;
	int months;

	model_want();

	/* Well inside what is held: nothing to do. */
	near_first = *first;
	near_first.day = 1;
	cal_add_months(&near_first, -MODEL_MARGIN);
	near_last = *last;
	near_last.day = 1;
	cal_add_months(&near_last, MODEL_MARGIN);
	if (model_date_day(&near_first) >= model_date_day(&model.want.from) &&
	    model_date_day(&near_last) <= model_date_day(&model.want.to))
		return;

	/* A year around what is shown, joined to what is held unless that grows too long. */
	from = *first;
	from.day = 1;
	cal_add_months(&from, -MODEL_AROUND);
	to = *last;
	to.day = 1;
	cal_add_months(&to, MODEL_AROUND);
	if (model_date_day(&model.want.from) < model_date_day(&from)) {
		months = cal_month_index(&model.want.from, &to);
		if (months <= MODEL_MONTHS_MAX)
			from = model.want.from;
	}
	if (model_date_day(&model.want.to) > model_date_day(&to)) {
		months = cal_month_index(&from, &model.want.to);
		if (months <= MODEL_MONTHS_MAX)
			to = model.want.to;
	}
	model.want.from = from;
	model.want.to = to;
}

/*
 * Shows or hides a calendar.
 */
void
cal_model_show(
	const char *key,
	int shown)
{
	char name[CAL_KEY_ROOM];
	size_t at;
	int order;
	unsigned count;
	unsigned list;

	count = (unsigned)cal_list_count();
	for (list = 0; list < count; list++) {
		(void)snprintf(name, sizeof(name), "local/%s", cal_list_name(list));
		if (strcmp(name, key) != 0)
			continue;
		if (shown)
			model.want.hidden &= ~((uint64_t)1 << list);
		else
			model.want.hidden |= (uint64_t)1 << list;
	}

	/* A calendar of an account's part changes without being made again. */
	if (model.part == NULL)
		return;
	for (at = 0; at < model.part->calendar_count; at++) {
		order = strcmp(model.part->calendars[at].key, key);
		if (order == 0)
			model.part->calendars[at].shown = shown != 0;
	}
}

/*
 * Gives a calendar its own color again: a folder of this computer's the
 * color of its name, an account's the one it came with.
 */
void
cal_model_color_own(
	const char *key)
{
	char name[CAL_KEY_ROOM];
	size_t at;
	int order;
	unsigned count;
	unsigned list;

	count = (unsigned)cal_list_count();
	for (list = 0; list < count; list++) {
		(void)snprintf(name, sizeof(name), "local/%s", cal_list_name(list));
		order = strcmp(name, key);
		if (order == 0)
			model.local_colored &= ~((uint64_t)1 << list);
	}

	if (model.part == NULL)
		return;
	for (at = 0; at < model.part->calendar_count; at++) {
		order = strcmp(model.part->calendars[at].key, key);
		if (order == 0)
			model.part->calendars[at].color = model.part->calendars[at].own;
	}
}

/*
 * Keeps an account's calendar of the part quiet or not, at once (a folder of
 * this computer's is kept quiet by the view).
 */
void
cal_model_quiet(
	const char *key,
	int quiet)
{
	size_t at;
	int order;

	if (model.part == NULL)
		return;
	for (at = 0; at < model.part->calendar_count; at++) {
		order = strcmp(model.part->calendars[at].key, key);
		if (order == 0)
			model.part->calendars[at].quiet = quiet != 0;
	}
}

/*
 * Makes a new picture from the store now.
 */
int
cal_model_changed(void)
{
	model_want();
	model_rebuild();
	if (model.picture == NULL)
		return ENOMEM;

	/* Succeeded: the picture shows the store. */
	return 0;
}

/*
 * Tells whether the store holds what was read from the files.
 */
int
cal_model_loaded(void)
{
	return model.loaded;
}

/*
 * Gives the alarms of the kept events of the calendars shown.
 */
int
cal_model_rings(
	int64_t after,
	int64_t until,
	uint64_t hidden,
	int (*each)(void *context, long item, const struct ce_ring *ring),
	void *context)
{
	const struct cal_data *data;
	const struct cal_item *item;
	struct model_ringing ringing;
	size_t count;
	size_t index;
	int error;

	if (each == NULL)
		return EINVAL;
	data = cal_store_data();
	count = cal_data_count(data);

	/* Each event of a calendar not hidden. */
	ringing.each = each;
	ringing.context = context;
	for (index = 0; index < count; index++) {
		item = cal_data_item(data, index);
		if (item->memo || (hidden & ((uint64_t)1 << item->list)) != 0U)
			continue;
		ringing.item = (long)index;
		error = ce_rings(cal_data_group(data, index), after, until, ce_zone_system(), NULL, 0, model_ring, &ringing);
		if (error != 0)
			return error;
	}

	/* Succeeded: every alarm was given. */
	return 0;
}

/*
 * Reports the moment of the first alarm after until of the calendars shown.
 */
int64_t
cal_model_ring_next(
	int64_t until,
	uint64_t hidden)
{
	const struct cal_data *data;
	const struct cal_item *item;
	int64_t first;
	int64_t next;
	size_t count;
	size_t index;

	data = cal_store_data();
	count = cal_data_count(data);
	first = INT64_MAX;
	for (index = 0; index < count; index++) {
		item = cal_data_item(data, index);
		if (item->memo || (hidden & ((uint64_t)1 << item->list)) != 0U)
			continue;
		next = ce_ring_next(cal_data_group(data, index), until, ce_zone_system(), NULL, 0);
		if (next < first)
			first = next;
	}

	return first;
}

/*
 * Gives the alarms of accounts' events whose moment lies after after and up
 * to until, each with its number.
 */
int
cal_model_other_rings(
	const struct cal_alarmed *events,
	size_t count,
	int64_t after,
	int64_t until,
	int (*each)(void *context, long item, const struct ce_ring *ring),
	void *context)
{
	struct model_ringing ringing;
	size_t index;
	int error;

	if (each == NULL || (events == NULL && count != 0U))
		return EINVAL;

	/* Each event given, with its calendar's alarms. */
	ringing.each = each;
	ringing.context = context;
	for (index = 0; index < count; index++) {
		ringing.item = events[index].item;
		error = ce_rings(events[index].group, after, until, ce_zone_system(), events[index].standard, events[index].standard_count, model_ring, &ringing);
		if (error != 0)
			return error;
	}

	/* Succeeded: every alarm was given. */
	return 0;
}

/*
 * Reports the moment of the first alarm after until of accounts' events, or
 * INT64_MAX.
 */
int64_t
cal_model_other_ring_next(
	const struct cal_alarmed *events,
	size_t count,
	int64_t until)
{
	int64_t first;
	int64_t next;
	size_t index;

	first = INT64_MAX;
	for (index = 0; events != NULL && index < count; index++) {
		next = ce_ring_next(events[index].group, until, ce_zone_system(), events[index].standard, events[index].standard_count);
		if (next < first)
			first = next;
	}

	return first;
}

/* Passes one alarm on with the item it is of. */
static int
model_ring(
	void *context,
	const struct ce_ring *ring)
{
	struct model_ringing *ringing;

	ringing = context;

	return ringing->each(ringing->context, ringing->item, ring);
}

/* The thread: reads and makes a picture as asked, until the model closes. */
static void *
model_work(
	void *unused)
{
	struct model_result *result;
	struct model_result *old;
	struct model_span span;
	uint64_t revision;
	uint64_t stamp;
	unsigned zone;
	int job;

	UNUSED_PARAMETER(unused);
	for (;;) {
		(void)pthread_mutex_lock(&model.lock);
		while (!model.stop && model.job == MODEL_JOB_NONE)
			(void)pthread_cond_wait(&model.wake, &model.lock);
		if (model.stop) {
			(void)pthread_mutex_unlock(&model.lock);
			break;
		}
		job = model.job;
		model.job = MODEL_JOB_NONE;
		span = model.job_span;
		revision = model.job_revision;
		stamp = model.job_stamp;
		zone = model.job_zone;
		(void)pthread_mutex_unlock(&model.lock);

		/* Files that did not change are not read again. */
		if (job == MODEL_JOB_RESCAN && cal_store_scan(model.root) == stamp)
			continue;

		result = calloc(1U, sizeof(*result));
		if (result == NULL)
			continue;
		result->revision = revision;
		result->zone = zone;
		result->data = cal_store_read(model.root);
		if (result->data != NULL)
			result->picture = model_build(result->data, &span);
		if (result->picture == NULL) {
			model_result_free(result);
			continue;
		}

		/* A result not taken yet is replaced by the newer one. */
		(void)pthread_mutex_lock(&model.lock);
		old = model.result;
		model.result = result;
		(void)pthread_mutex_unlock(&model.lock);
		model_result_free(old);
		if (model.notify != NULL)
			model.notify(model.context);
	}

	return NULL;
}

/* Asks the thread for a job, for what the pictures show now. */
static void
model_ask(
	int job)
{
	(void)pthread_mutex_lock(&model.lock);
	if (job > model.job)
		model.job = job;
	model.job_span = model.want;
	model.job_revision = cal_store_revision();
	model.job_stamp = cal_store_stamp();
	model.job_zone = model.zone;
	(void)pthread_cond_signal(&model.wake);
	(void)pthread_mutex_unlock(&model.lock);
}

/* Puts what the thread read into the store and shows its picture, unless the store or the time zone changed since. */
static void
model_install(
	struct model_result *result)
{
	int error;

	if (result->revision != cal_store_revision() || result->zone != model.zone) {
		model_result_free(result);
		model_ask(MODEL_JOB_LOAD);
		return;
	}

	/* The store takes the data over. */
	error = cal_store_adopt(result->data);
	result->data = NULL;
	if (error == 0) {
		model.loaded = 1;
		model_number(result->picture);
		result->picture->revision = cal_store_revision();
		model_picture_free(model.picture);
		model.picture = result->picture;
		result->picture = NULL;
	}
	model_result_free(result);
}

/* Frees a result and what it still holds. */
static void
model_result_free(
	struct model_result *result)
{
	if (result == NULL)
		return;
	cal_data_free(result->data);
	model_picture_free(result->picture);
	free(result);
}

/* Sets the range first, a year around today, and today's date. */
static void
model_want(void)
{
	model_today(&model.want.today);
	if (model.ranged)
		return;
	model.want.from = model.want.today;
	model.want.from.day = 1;
	cal_add_months(&model.want.from, -MODEL_AROUND);
	model.want.to = model.want.today;
	model.want.to.day = 1;
	cal_add_months(&model.want.to, MODEL_AROUND + 1);
	model.ranged = 1;
}

/* Today's date on the system's clock. */
static void
model_today(
	struct cal_date *today)
{
	int minute;

	model_clock_date((int64_t)time(NULL), today, &minute);
}

/* Makes a picture of data for a span; NULL without memory. */
static struct cal_picture *
model_build(
	const struct cal_data *data,
	const struct model_span *span)
{
	struct cal_picture *picture;
	struct cal_date next;
	int outside;
	int error;

	picture = calloc(1U, sizeof(*picture));
	if (picture == NULL)
		return NULL;
	picture->span = *span;
	model_calendars(picture, data, span->hidden);

	/* The range, and today's when it lies outside (the reminders look at it). */
	error = model_expand(picture, data, &span->from, &span->to);
	outside = model_today_outside(span, &next);
	if (error == 0 && outside != 0)
		error = model_expand(picture, data, &span->today, &next);

	/* The turns cut to the most, sorted and listed for each day. */
	if (error == 0)
		error = model_finish(picture);
	if (error != 0) {
		model_picture_free(picture);
		return NULL;
	}

	/* Succeeded: the picture is the caller's. */
	return picture;
}

/* Tells whether today lies outside a span's days, and gives the day after today. */
static int
model_today_outside(
	const struct model_span *span,
	struct cal_date *next)
{
	int64_t today;
	int64_t from;
	int64_t to;

	*next = span->today;
	cal_add_days(next, 1);
	today = model_date_day(&span->today);
	from = model_date_day(&span->from);
	to = model_date_day(&span->to);

	return today < from || today >= to;
}

/* Cuts a picture's turns to the most, sorts them and lists each day's. */
static int
model_finish(
	struct cal_picture *picture)
{
	int64_t center;
	int error;

	center = (model_midnight(&picture->span.from) + model_midnight(&picture->span.to)) / 2;
	model_trim(picture, center);
	if (picture->count != 0)
		qsort(picture->turns, picture->count, sizeof(*picture->turns), model_day_compare);
	error = model_index(picture);
	if (error != 0)
		return error;

	/* Succeeded: the picture is ready. */
	return 0;
}

/* Puts the local calendars of data into a picture, each at its number; the others' keys stay empty. */
static void
model_calendars(
	struct cal_picture *picture,
	const struct cal_data *data,
	uint64_t hidden)
{
	struct cal_calendar *calendar;
	uint64_t there;
	unsigned list;

	there = cal_data_there(data);
	for (list = 0; list < CAL_LOCAL_MAX; list++) {
		if ((there & ((uint64_t)1 << list)) == 0U)
			continue;
		calendar = &picture->calendars[list];
		(void)snprintf(calendar->key, sizeof(calendar->key), "local/%s", cal_list_name(list));
		(void)snprintf(calendar->name, sizeof(calendar->name), "%s", cal_list_name(list));
		calendar->color = cal_list_color(list);
		calendar->shown = (hidden & ((uint64_t)1 << list)) == 0U;
		calendar->can_write = 1;
	}
}

/* Adds the turns of every item of data that touch a range of days. */
static int
model_expand(
	struct cal_picture *picture,
	const struct cal_data *data,
	const struct cal_date *from,
	const struct cal_date *to)
{
	struct model_walk walk;
	size_t count;
	size_t index;
	int64_t first;
	int64_t last;
	int error;

	first = model_midnight(from);
	last = model_midnight(to);
	memset(&walk, 0, sizeof(walk));
	walk.picture = picture;
	walk.center = (first + last) / 2;
	count = cal_data_count(data);
	for (index = 0; index < count; index++) {
		walk.item = cal_data_item(data, index);
		walk.index = (long)index;

		/* A memo lies on its own day. */
		if (walk.item->memo) {
			if (model_date_day(&walk.item->date) >= model_date_day(from) &&
			    model_date_day(&walk.item->date) < model_date_day(to)) {
				error = model_memo_turn(&walk);
				if (error != 0)
					return error;
			}
			continue;
		}

		error = model_walk_group(&walk, cal_data_group(data, index), first, last);
		if (error != 0)
			return error;
	}

	/* Succeeded: the turns are in. */
	return 0;
}

/* Adds the turns of the accounts' events that touch a range of days. */
static int
model_expand_joined(
	struct cal_part *part,
	const struct cal_joined *events,
	size_t event_count,
	const struct cal_date *from,
	const struct cal_date *to)
{
	struct model_walk walk;
	size_t index;
	int64_t first;
	int64_t last;
	int error;

	first = model_midnight(from);
	last = model_midnight(to);
	memset(&walk, 0, sizeof(walk));
	walk.picture = part->picture;
	walk.center = (first + last) / 2;
	for (index = 0; index < event_count; index++) {
		/* An event of a calendar left out, or without its series, is not shown. */
		if (events[index].calendar >= part->calendar_count || events[index].group == NULL || events[index].group->master == NULL)
			continue;
		walk.joined = &events[index];
		walk.index = (long)index;
		error = model_walk_group(&walk, events[index].group, first, last);
		if (error != 0)
			return error;
	}

	/* Succeeded: the turns are in. */
	return 0;
}

/* Adds the turns of one series or event, marked as repeating or only partly shown. */
static int
model_walk_group(
	struct model_walk *walk,
	const struct ce_group *group,
	int64_t first,
	int64_t last)
{
	unsigned partly;
	int error;

	walk->last_event = NULL;
	walk->marks = 0;
	if (group->rule_count != 0 || group->date_count != 0 || group->spread != 0 || group->change_count != 0 || group->master->original[0] != '\0')
		walk->marks = CAL_TURN_REPEATS;
	if (group->partly != 0)
		walk->marks |= CAL_TURN_PARTLY;

	partly = 0;
	error = ce_group_each(group, first, last, ce_zone_system(), model_take_turn, walk, &partly);
	if (walk->error != 0)
		return walk->error;
	if (error == ENOMEM)
		return ENOMEM;

	/* Succeeded: the turns are in. */
	return 0;
}

/* Adds the one turn of a memo. */
static int
model_memo_turn(
	struct model_walk *walk)
{
	struct cal_turn turn;
	const char *words;

	memset(&turn, 0, sizeof(turn));
	turn.title = model_word(walk->picture, walk->item->title);
	words = walk->item->text != NULL ? walk->item->text : walk->item->title;
	turn.memo = model_word(walk->picture, words);
	if (turn.title == NULL || turn.memo == NULL)
		return ENOMEM;
	turn.calendar = CAL_WORK;
	turn.item = walk->index;
	turn.first = walk->item->date;
	turn.last = walk->item->date;
	turn.all_day = 1;
	turn.instant = model_midnight(&walk->item->date);

	return model_add(walk, &turn);
}

/* Takes one turn of an event, on the system's clock. */
static int
model_take_turn(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct model_walk *walk;
	struct cal_turn made;
	struct cal_date end_date;
	int end_minute;
	int error;

	walk = context;
	memset(&made, 0, sizeof(made));

	/* A declined turn of an account is left out, unless the declining was refused. */
	if (walk->joined != NULL && event->answer == CE_ANSWER_NO && (walk->joined->marks & CAL_TURN_REFUSED) == 0U)
		return 0;

	/* The turns of one event share its title. */
	if (walk->last_event != event) {
		walk->last_title = model_word(walk->picture, event->title != NULL ? event->title : "");
		if (walk->last_title == NULL) {
			walk->error = ENOMEM;
			return 1;
		}
		walk->last_event = event;
	}
	made.title = walk->last_title;
	made.item = walk->index;
	(void)snprintf(made.name, sizeof(made.name), "%s", turn->name);
	made.instant = turn->instant;
	made.marks = walk->marks;
	made.all_day = event->start.all_day;

	/* The store's turn takes its list; an account's its calendar and marks. */
	if (walk->joined == NULL) {
		made.calendar = (unsigned)walk->item->list;
	} else {
		made.calendar = walk->joined->calendar;
		made.marks |= walk->joined->marks & (CAL_TURN_WAITING | CAL_TURN_REFUSED);
		if ((event->can & CE_CAN_ANSWER) != 0U && event->answer == CE_ANSWER_NONE)
			made.marks |= CAL_TURN_ASKED;
	}

	/* A date's turn ends at the midnight after its last day. */
	if (made.all_day != 0) {
		made.first.year = turn->clock.year;
		made.first.month = turn->clock.month;
		made.first.day = turn->clock.day;
		made.last = made.first;
		if (end > turn->instant) {
			model_clock_date(end - 1, &end_date, &end_minute);
			if (model_date_day(&end_date) > model_date_day(&made.first))
				made.last = end_date;
		}
	} else {
		model_clock_date(turn->instant, &made.first, &made.start);
		made.last = made.first;
		made.end = made.start;
		if (end > turn->instant) {
			model_clock_date(end - 1, &made.last, &end_minute);
			model_clock_date(end, &end_date, &made.end);
			if (model_date_day(&end_date) != model_date_day(&made.last))
				made.end = 24 * 60;
		}
	}

	error = model_add(walk, &made);
	if (error != 0) {
		walk->error = error;
		return 1;
	}

	return 0;
}

/* Puts a turn into the picture, dropping the farthest when there are far too many. */
static int
model_add(
	struct model_walk *walk,
	const struct cal_turn *turn)
{
	struct cal_picture *picture;
	struct cal_turn *turns;
	size_t room;

	picture = walk->picture;
	if (picture->count >= 2U * CAL_TURNS_MAX)
		model_trim(picture, walk->center);
	if (picture->count == picture->room) {
		room = picture->room * 2U + 256U;
		turns = realloc(picture->turns, room * sizeof(*turns));
		if (turns == NULL)
			return ENOMEM;
		picture->turns = turns;
		picture->room = room;
	}
	picture->turns[picture->count++] = *turn;

	/* Succeeded: the turn is kept. */
	return 0;
}

/* Keeps a copy of a text for as long as the picture. */
static const char *
model_word(
	struct cal_picture *picture,
	const char *text)
{
	char **words;
	char *copy;
	size_t length;
	size_t room;

	if (picture->word_count == picture->word_room) {
		room = picture->word_room * 2U + 256U;
		words = realloc(picture->words, room * sizeof(*words));
		if (words == NULL)
			return NULL;
		picture->words = words;
		picture->word_room = room;
	}
	length = strlen(text) + 1U;
	copy = malloc(length);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, length);
	picture->words[picture->word_count++] = copy;

	return copy;
}

/* Keeps the turns nearest a moment, and marks the picture partial. */
static void
model_trim(
	struct cal_picture *picture,
	int64_t center)
{
	size_t low;

	if (picture->count <= CAL_TURNS_MAX)
		return;

	/* In time order the nearest are one run; its start is moved while the next is nearer than the first. */
	qsort(picture->turns, picture->count, sizeof(*picture->turns), model_time_compare);
	low = 0;
	while (low + CAL_TURNS_MAX < picture->count &&
	       center - picture->turns[low].instant > picture->turns[low + CAL_TURNS_MAX].instant - center)
		low++;
	memmove(picture->turns, picture->turns + low, CAL_TURNS_MAX * sizeof(*picture->turns));
	picture->count = CAL_TURNS_MAX;
	picture->partial = 1;
}

/* Orders turns by the moment they start. */
static int
model_time_compare(
	const void *left,
	const void *right)
{
	const struct cal_turn *one;
	const struct cal_turn *other;

	one = left;
	other = right;
	if (one->instant != other->instant)
		return one->instant < other->instant ? -1 : 1;
	return 0;
}

/* Orders turns as a day lists them: all day, over more days, by start and title, then memos. */
static int
model_day_compare(
	const void *left,
	const void *right)
{
	const struct cal_turn *one;
	const struct cal_turn *other;
	int order;

	one = left;
	other = right;
	order = model_head_compare(one, other);
	if (order != 0)
		return order;
	if (one->item != other->item)
		return one->item < other->item ? -1 : 1;
	if (one->instant != other->instant)
		return one->instant < other->instant ? -1 : 1;
	return 0;
}

/* Orders turns by what a day's order shows: their group, day, start and title. */
static int
model_head_compare(
	const struct cal_turn *one,
	const struct cal_turn *other)
{
	int64_t a;
	int64_t b;
	int words;

	a = model_rank(one);
	b = model_rank(other);
	if (a != b)
		return a < b ? -1 : 1;
	if (one->memo != NULL)
		return 0;
	a = model_date_day(&one->first);
	b = model_date_day(&other->first);
	if (a != b)
		return a < b ? -1 : 1;
	if (one->start != other->start)
		return one->start < other->start ? -1 : 1;
	words = strcmp(one->title, other->title);
	if (words != 0)
		return words < 0 ? -1 : 1;
	return 0;
}

/* The group of a turn in a day's order. */
static int
model_rank(
	const struct cal_turn *turn)
{
	if (turn->memo != NULL)
		return 3;
	if (turn->all_day != 0)
		return 0;
	if (model_date_day(&turn->last) > model_date_day(&turn->first))
		return 1;
	return 2;
}

/* Makes the lists of the turns of each day, in the turns' order. */
static int
model_index(
	struct cal_picture *picture)
{
	const struct cal_turn *turn;
	int64_t first;
	int64_t last;
	int64_t low;
	int64_t high;
	int64_t day;
	uint32_t *fill;
	size_t entries;
	size_t index;

	/* The days the turns lie on. */
	low = 0;
	high = -1;
	entries = 0;
	for (index = 0; index < picture->count; index++) {
		turn = &picture->turns[index];
		first = model_date_day(&turn->first);
		last = model_date_day(&turn->last);
		if (high < low || first < low)
			low = first;
		if (high < low || last > high)
			high = last;
		entries += (size_t)(last - first) + 1U;
		if (entries > MODEL_ENTRIES_MAX) {
			picture->count = index;
			picture->partial = 1;
			break;
		}
	}
	picture->first_day = low;
	picture->day_count = high < low ? 0U : (size_t)(high - low) + 1U;

	/* How many each day has, then where each day's list starts, then the lists. */
	picture->day_start = calloc(picture->day_count + 1U, sizeof(*picture->day_start));
	fill = calloc(picture->day_count + 1U, sizeof(*fill));
	if (picture->day_start == NULL || fill == NULL) {
		free(fill);
		return ENOMEM;
	}
	for (index = 0; index < picture->count; index++) {
		turn = &picture->turns[index];
		last = model_date_day(&turn->last);
		for (day = model_date_day(&turn->first); day <= last; day++)
			picture->day_start[day - low + 1]++;
	}
	for (index = 1; index <= picture->day_count; index++)
		picture->day_start[index] += picture->day_start[index - 1U];
	picture->day_turns = malloc(((size_t)picture->day_start[picture->day_count] + 1U) * sizeof(*picture->day_turns));
	if (picture->day_turns == NULL) {
		free(fill);
		return ENOMEM;
	}
	for (index = 0; index < picture->count; index++) {
		turn = &picture->turns[index];
		last = model_date_day(&turn->last);
		for (day = model_date_day(&turn->first); day <= last; day++) {
			picture->day_turns[picture->day_start[day - low] + fill[day - low]] = (uint32_t)index;
			fill[day - low]++;
		}
	}
	free(fill);

	/* Succeeded: each day has its list. */
	return 0;
}

/* Gives each turn the number its item has in the store. */
static void
model_number(
	struct cal_picture *picture)
{
	size_t index;

	for (index = 0; index < picture->count; index++)
		picture->turns[index].event = cal_store_number(picture->turns[index].item);
}

/* Frees a picture. */
static void
model_picture_free(
	struct cal_picture *picture)
{
	size_t index;

	if (picture == NULL)
		return;
	for (index = 0; index < picture->word_count; index++)
		free(picture->words[index]);
	free(picture->words);
	free(picture->turns);
	free(picture->day_start);
	free(picture->day_turns);
	free(picture);
}

/* Lists a day's turns, the accounts' merged in, the hidden calendars' too when every. */
static size_t
model_day(
	const struct cal_picture *picture,
	const struct cal_date *date,
	int every,
	struct cal_turn *turns,
	size_t capacity,
	size_t *all)
{
	const struct cal_turn *one;
	const struct cal_turn *other;
	const struct cal_turn *next;
	size_t at;
	size_t end;
	size_t joined_at;
	size_t joined_end;
	size_t written;
	size_t total;
	int order;

	if (all != NULL)
		*all = 0;
	if (picture == NULL)
		return 0;

	/* The day's list of the store, and that of the accounts when there is one. */
	model_day_list(picture, date, &at, &end);
	joined_at = 0;
	joined_end = 0;
	if (model.part != NULL)
		model_day_list(model.part->picture, date, &joined_at, &joined_end);

	/* The two lists are in a day's order, and merged; of equals the store's is first. */
	written = 0;
	total = 0;
	for (;;) {
		one = model_store_turn(picture, &at, end, every);
		other = model_part_turn(model.part, &joined_at, joined_end, every);
		if (one == NULL && other == NULL)
			break;
		order = -1;
		if (one == NULL)
			order = 1;
		else if (other != NULL)
			order = model_head_compare(one, other);
		next = one;
		if (order > 0) {
			next = other;
			joined_at++;
		} else {
			at++;
		}

		/* Every turn is counted; those there is room for are written. */
		total++;
		if (written >= capacity)
			continue;
		turns[written] = *next;
		if (order > 0) {
			turns[written].calendar += CAL_LOCAL_MAX;
			turns[written].event = -1;
		}
		written++;
	}
	if (all != NULL)
		*all = total;

	return written;
}

/* The bounds of a day's list in a picture, none when the day is outside it. */
static void
model_day_list(
	const struct cal_picture *picture,
	const struct cal_date *date,
	size_t *at,
	size_t *end)
{
	int64_t day;

	*at = 0;
	*end = 0;
	day = model_date_day(date) - picture->first_day;
	if (day < 0 || (size_t)day >= picture->day_count)
		return;
	*at = picture->day_start[day];
	*end = picture->day_start[day + 1];
}

/* The next of the store's turns in a day's list to be listed, or NULL; *at stays on it. */
static const struct cal_turn *
model_store_turn(
	const struct cal_picture *picture,
	size_t *at,
	size_t end,
	int every)
{
	const struct cal_turn *turn;

	for (; *at < end; (*at)++) {
		turn = &picture->turns[picture->day_turns[*at]];
		if (every || turn->memo != NULL || (picture->span.hidden & ((uint64_t)1 << turn->calendar)) == 0U)
			return turn;
	}

	return NULL;
}

/* The next of the accounts' turns in a day's list to be listed, or NULL; *at stays on it. */
static const struct cal_turn *
model_part_turn(
	const struct cal_part *part,
	size_t *at,
	size_t end,
	int every)
{
	const struct cal_turn *turn;

	for (; *at < end; (*at)++) {
		turn = &part->picture->turns[part->picture->day_turns[*at]];
		if (part->concealed[turn->item])
			continue;
		if (every || part->calendars[turn->calendar].shown)
			return turn;
	}

	return NULL;
}

/* The moment a day begins on the system's clock. */
static int64_t
model_midnight(
	const struct cal_date *date)
{
	struct ce_time clock;

	memset(&clock, 0, sizeof(clock));
	clock.year = date->year;
	clock.month = date->month;
	clock.day = date->day;

	return ce_zone_instant(ce_zone_system(), &clock, NULL);
}

/* A date's number of days. */
static int64_t
model_date_day(
	const struct cal_date *date)
{
	return ce_days(date->year, date->month, date->day);
}

/* The date and minute of a moment on the system's clock. */
static void
model_clock_date(
	int64_t instant,
	struct cal_date *date,
	int *minute)
{
	struct ce_time clock;
	int east;

	ce_zone_clock(ce_zone_system(), instant, &clock, &east);
	date->year = clock.year;
	date->month = clock.month;
	date->day = clock.day;
	*minute = clock.hour * 60 + clock.minute;
}

/* Makes a picture of the store as it is now. */
static void
model_rebuild(void)
{
	struct cal_picture *picture;

	picture = model_build(cal_store_data(), &model.want);
	if (picture == NULL)
		return;
	model_number(picture);
	picture->revision = cal_store_revision();
	model_picture_free(model.picture);
	model.picture = picture;
}

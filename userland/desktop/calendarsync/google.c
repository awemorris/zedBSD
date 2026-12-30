/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests to Google Calendar and the list of an account's calendars.
 *
 * The list is read page after page, at most 200 calendars, the main one first.
 * A calendar that was removed, that only tells busy times or whose element
 * cannot be read is left out.  An answer of 403 is told apart by its reason: a
 * rate limit is waited for (here "quotaExceeded" counts requests, not room),
 * and "forbidden" refuses the one request.
 *
 * A calendar the account owns or may write takes changes; the others are only
 * looked at.
 */

#include "userland/desktop/calendarsync/google.h"
#include "userland/desktop/calendarsync/google-event.h"
#include "userland/desktop/calendarsync/google-internal.h"

#include "userland/desktop/libonline/link.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The most a reply's body may be, and the sizes of the calendar list. */
#define GC_BODY_MAX		(16ULL * 1024ULL * 1024ULL)
#define GC_CALENDARS_MAX	200U
#define GC_CALENDARS_PAGE	250U
#define GC_PAGES_MAX		400U

/* 1: changes are sent.  A test turns it off to stand for a build that only looks. */
#ifndef CALENDARSYNC_GOOGLE_WRITES
#define CALENDARSYNC_GOOGLE_WRITES	1
#endif

static void gc_calendars(struct ol_worker *worker, const char *base, struct cs_found *found, struct ol_outcome *outcome);
static int calendars_page(struct mj_value *root, struct cs_found *found);
static void calendars_first(struct cs_found *found);
static int list_url(const char *base, const char *token, char **url);
static void outcome_end(struct ol_outcome *outcome, unsigned kind);

/* The reasons of a 403 that only ask to wait, and those that refuse one request. */
static const char *const gc_rate_words[] = {
	"rateLimitExceeded",
	"userRateLimitExceeded",
	"quotaExceeded",
	"dailyLimitExceeded"
};

static const char *const gc_refused_words[] = {
	"forbiddenForNonOrganizer",
	"forbidden"
};

static const struct cs_service gc_row = {
	KL_ONLINE_SERVICE_GOOGLE,
	CALENDARSYNC_GOOGLE_WRITES,
	gc_calendars,
	gc_page,
	NULL,
	gc_scope,
	0,
	gc_create,
	gc_created,
	gc_fetch,
	gc_change,
	gc_remove,
	gc_others,
	NULL,
	gc_answer,
	gc_cancelled,
	1
};

/*
 * Google Calendar.
 */
const struct cs_service *
gc_service(void)
{
	/* The one row of this service. */
	return &gc_row;
}

/*
 * Makes one GET to the service.
 *
 * *root is the caller's JSON object on OL_DONE, else NULL.  The body of the
 * reply is released here in every case.
 */
void
gc_get(
	struct ol_worker *worker,
	const char *url,
	unsigned flags,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	struct ol_call call;
	struct mj_value *parsed;
	int error;

	/* The request: the token comes from the session. */
	*root = NULL;
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	call.request.output_max = GC_BODY_MAX;
	call.request.cancel = ol_worker_cancel(worker);
	call.flags = flags;
	call.cost = 1U;
	call.classify = gc_classify;
	ol_session_call(ol_worker_session(worker), ol_worker_http(worker), &call, outcome);
	if (outcome->kind != OL_DONE) {
		ol_reply_clear(&outcome->reply);
		return;
	}

	/* The answer must be a JSON object. */
	parsed = NULL;
	error = ol_json_parse(outcome->reply.body, outcome->reply.length, &parsed);
	ol_reply_clear(&outcome->reply);
	if (error == ENOMEM) {
		outcome_end(outcome, OL_FAILED);
		return;
	}
	if (error != 0 || parsed == NULL || parsed->type != MJ_OBJECT) {
		mj_free(parsed);
		outcome_end(outcome, OL_BROKEN);
		return;
	}

	/* Succeeded: the object is the caller's. */
	*root = parsed;
}

/*
 * Decides what a 403 means; every other answer keeps what the session made of
 * it (a lost sync token among them).
 */
unsigned
gc_classify(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	size_t at;
	int differ;

	(void)call;

	/* Only a 403 means more than its status. */
	if (reply->status != 403)
		return kind;

	/* A rate limit, of the user or of the program. */
	for (at = 0; at < sizeof(gc_rate_words) / sizeof(gc_rate_words[0]); at++) {
		differ = strcasecmp(word, gc_rate_words[at]);
		if (differ == 0)
			return OL_WAIT;
	}

	/* A thing this account may not do, which the rest of the account can. */
	for (at = 0; at < sizeof(gc_refused_words) / sizeof(gc_refused_words[0]); at++) {
		differ = strcasecmp(word, gc_refused_words[at]);
		if (differ == 0)
			return OL_REFUSED;
	}

	/* Succeeded: the session's own meaning. */
	return kind;
}

/* Reads the list of the account's calendars. */
static void
gc_calendars(
	struct ol_worker *worker,
	const char *base,
	struct cs_found *found,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	struct mj_value *next;
	char *url;
	size_t pages;
	int error;

	/* Starts with nothing found and the first page's address. */
	found->calendars = calloc(GC_CALENDARS_MAX, sizeof(*found->calendars));
	found->count = 0U;
	root = NULL;
	url = NULL;
	error = list_url(base, NULL, &url);
	if (found->calendars == NULL || error != 0) {
		outcome_end(outcome, OL_FAILED);
		goto fail;
	}

	/* Page after page until the service has no more. */
	for (pages = 0U; pages < GC_PAGES_MAX; pages++) {
		gc_get(worker, url, 0U, &root, outcome);
		if (outcome->kind != OL_DONE)
			goto fail;
		error = calendars_page(root, found);
		if (error == ENOMEM) {
			outcome_end(outcome, OL_FAILED);
			goto fail;
		}
		if (error != 0) {
			outcome_end(outcome, OL_BROKEN);
			goto fail;
		}

		/* The next page, unless there is none or no room. */
		next = mj_get(root, "nextPageToken");
		if (next == NULL || found->count == GC_CALENDARS_MAX)
			break;
		if (next->type != MJ_STRING || next->text == NULL || next->text[0] == '\0') {
			outcome_end(outcome, OL_BROKEN);
			goto fail;
		}
		free(url);
		url = NULL;
		error = list_url(base, next->text, &url);
		mj_free(root);
		root = NULL;
		if (error != 0) {
			outcome_end(outcome, OL_FAILED);
			goto fail;
		}
	}
	if (pages == GC_PAGES_MAX) {
		outcome_end(outcome, OL_BROKEN);
		goto fail;
	}

	/* The main calendar first, then the service's order. */
	calendars_first(found);
	mj_free(root);
	free(url);
	outcome_end(outcome, OL_DONE);
	return;

fail:
	mj_free(root);
	free(url);
	cs_calendars_free(found->calendars, found->count);
	found->calendars = NULL;
	found->count = 0U;
}

/* Takes the calendars of one page; one that cannot be read or shown is left out. */
static int
calendars_page(
	struct mj_value *root,
	struct cs_found *found)
{
	struct mj_value *items;
	struct mj_value *element;
	int order;
	int error;

	/* A page without its list is not a list. */
	items = mj_get(root, "items");
	if (items == NULL || items->type != MJ_ARRAY)
		return EINVAL;

	/* Each calendar up to the limit. */
	for (element = items->child; element != NULL; element = element->next) {
		if (found->count == GC_CALENDARS_MAX)
			break;
		order = (int)found->count;
		error = gc_calendar_read(element, order, &found->calendars[found->count]);
		if (error == ENOMEM)
			return ENOMEM;
		if (error == 0)
			found->count++;
	}

	/* Succeeded: the page is taken. */
	return 0;
}

/* Moves the main calendar to the front and numbers the list. */
static void
calendars_first(
	struct cs_found *found)
{
	struct ce_calendar main_calendar;
	size_t at;

	/* The first one the service calls the primary calendar. */
	for (at = 0; at < found->count; at++) {
		if (found->calendars[at].first)
			break;
	}
	if (at < found->count) {
		main_calendar = found->calendars[at];
		memmove(&found->calendars[1], &found->calendars[0], at * sizeof(main_calendar));
		found->calendars[0] = main_calendar;
	}

	/* Their places in the list. */
	for (at = 0; at < found->count; at++)
		found->calendars[at].order = (int)at;
}

/* Makes the address of one page of the list; token NULL for the first. */
static int
list_url(
	const char *base,
	const char *token,
	char **url)
{
	char *encoded;
	size_t room;
	size_t token_room;
	int error;

	/* The token made fit to stand in the address. */
	*url = NULL;
	encoded = NULL;
	token_room = 1U;
	if (token != NULL) {
		token_room = strlen(token) * 3U + 1U;
		encoded = malloc(token_room);
		if (encoded == NULL)
			return ENOMEM;
		error = ol_link_encode(token, encoded, token_room);
		if (error != 0) {
			free(encoded);
			return error;
		}
	}

	/* The address itself. */
	room = strlen(base) + token_room + 80U;
	*url = malloc(room);
	if (*url == NULL) {
		free(encoded);
		return ENOMEM;
	}
	if (encoded == NULL)
		(void)snprintf(*url, room, "%s/users/me/calendarList?maxResults=%u", base, GC_CALENDARS_PAGE);
	else
		(void)snprintf(*url, room, "%s/users/me/calendarList?maxResults=%u&pageToken=%s", base, GC_CALENDARS_PAGE, encoded);
	free(encoded);

	/* Succeeded: the caller owns the address. */
	return 0;
}

/* Gives an outcome that is not a request's own. */
static void
outcome_end(
	struct ol_outcome *outcome,
	unsigned kind)
{
	/* The reply was released where it was read. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	outcome->word[0] = '\0';
	if (kind == OL_FAILED)
		errno = ENOMEM;
}

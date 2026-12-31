/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendars kept by Microsoft Graph: how a request is made, and the list of an
 * account's calendars.
 *
 * Every request asks for ids that stay the same when an event is moved.  The
 * list comes in pages; a page that fails, is not a list or points at another
 * server fails the whole list, so the table never follows a part of it.  The
 * account's main calendar comes first.
 */

#include "userland/desktop/calendarsync/graph.h"
#include "userland/desktop/calendarsync/graph-internal.h"

#include "userland/desktop/calendarsync/graph-event.h"
#include "userland/desktop/libonline/link.h"
#include "userland/desktop/libonline/session.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of one reply. */
#define CG_OUTPUT_MAX		(16U * 1024U * 1024U)

/* The most calendars taken from one account. */
#define CG_CALENDARS_MAX	200U

/* The most pages of one list; a service that goes on for ever is broken. */
#define CG_PAGES_MAX		400U

/* The calendars one page is asked to hold. */
#define CG_CALENDARS_PAGE	100U

/* How often a calendar without changes to ask for is read whole. */
#ifndef CG_POLL_MS
#define CG_POLL_MS		(30LL * 60LL * 1000LL)
#endif

/* Whether its calendars may be written; a test builds it without. */
#ifndef CG_WRITES
#define CG_WRITES		1
#endif

static void cg_calendars(struct ol_worker *worker, const char *base, struct cs_found *found, struct ol_outcome *outcome);
static int calendars_page(struct mj_value *root, struct cs_found *found);
static void calendars_first(struct cs_found *found);
static void outcome_end(struct ol_outcome *outcome, unsigned kind, const char *word);

static const struct cs_service cg_row = {
	KL_ONLINE_SERVICE_MICROSOFT_WORK,
	CG_WRITES,
	cg_calendars,
	cg_page,
	cg_page_end,
	cg_scope,
	CG_POLL_MS,
	cg_create,
	cg_created,
	cg_fetch,
	cg_change,
	cg_remove,
	cg_others,
	cg_as_told,
	cg_answer,
	cg_cancelled,
	0
};

/*
 * Microsoft Graph, for accounts of a company or a school and for personal
 * ones.
 */
const struct cs_service *
cg_service(void)
{
	/* The one row of this service. */
	return &cg_row;
}

/*
 * Makes one GET to the service.
 *
 * *root is the caller's JSON object on OL_DONE, else NULL.  The body of the
 * reply is released here in every case.
 */
void
cg_get(
	struct ol_worker *worker,
	const char *url,
	unsigned flags,
	unsigned most,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	/* Classified as every request is. */
	cg_get_classified(worker, url, flags, most, NULL, root, outcome);
}

/*
 * Makes one GET to the service whose classification the caller has the last
 * word on; otherwise as cg_get.
 */
void
cg_get_classified(
	struct ol_worker *worker,
	const char *url,
	unsigned flags,
	unsigned most,
	cg_classify_fn *classify,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	struct ol_session *session;
	struct ol_http *http;
	struct ol_cancel *cancel;
	struct ol_header header;
	struct ol_call call;
	struct mj_value *parsed;
	char prefer[96];
	int error;

	/* Nothing is given unless the request succeeds. */
	*root = NULL;

	/* One header asks for lasting ids and for the page size. */
	(void)snprintf(prefer, sizeof(prefer), "IdType=\"ImmutableId\", odata.maxpagesize=%u", most);
	header.name = "Prefer";
	header.value = prefer;

	/* A GET of one page. */
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	cancel = ol_worker_cancel(worker);
	call.request.method = "GET";
	call.request.url = url;
	call.request.headers = &header;
	call.request.header_count = 1U;
	call.request.output_max = CG_OUTPUT_MAX;
	call.request.cancel = cancel;
	call.flags = flags;
	call.cost = 1U;
	call.classify = classify;
	session = ol_worker_session(worker);
	http = ol_worker_http(worker);
	ol_session_call(session, http, &call, outcome);
	if (outcome->kind != OL_DONE) {
		ol_reply_clear(&outcome->reply);
		return;
	}

	/* The answer is a JSON object. */
	parsed = NULL;
	error = EINVAL;
	if (outcome->reply.body != NULL)
		error = ol_json_parse(outcome->reply.body, outcome->reply.length, &parsed);
	ol_reply_clear(&outcome->reply);
	if (error == ENOMEM) {
		outcome_end(outcome, OL_FAILED, "");
		return;
	}
	if (error != 0 || parsed->type != MJ_OBJECT) {
		mj_free(parsed);
		outcome_end(outcome, OL_BROKEN, "");
		return;
	}

	/* Succeeded: the caller owns the object. */
	*root = parsed;
}

/* Reads the whole list of the account's calendars, or nothing. */
static void
cg_calendars(
	struct ol_worker *worker,
	const char *base,
	struct cs_found *found,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	struct mj_value *next;
	char *url;
	size_t length;
	size_t pages;
	int same;
	int error;

	/* Starts with nothing found and the first page's address. */
	found->calendars = calloc(CG_CALENDARS_MAX, sizeof(*found->calendars));
	found->count = 0U;
	length = strlen(base) + 64U;
	url = malloc(length);
	root = NULL;
	if (found->calendars == NULL || url == NULL) {
		outcome_end(outcome, OL_FAILED, "");
		goto fail;
	}
	(void)snprintf(url, length, "%s/me/calendars?$top=%u", base, CG_CALENDARS_PAGE);

	/* Page after page until the service has no more. */
	for (pages = 0U; pages < CG_PAGES_MAX; pages++) {
		cg_get(worker, url, 0U, CG_CALENDARS_PAGE, &root, outcome);

		/* An account without a mailbox has no calendars. */
		if (outcome->kind == OL_MISSING) {
			outcome_end(outcome, OL_DENIED, "no_mailbox");
			goto fail;
		}
		if (outcome->kind != OL_DONE)
			goto fail;
		error = calendars_page(root, found);
		if (error == ENOMEM) {
			outcome_end(outcome, OL_FAILED, "");
			goto fail;
		}
		if (error != 0) {
			outcome_end(outcome, OL_BROKEN, "");
			goto fail;
		}

		/* The next page, on the same server, unless there is none or no room. */
		next = mj_get(root, "@odata.nextLink");
		if (next == NULL || found->count == CG_CALENDARS_MAX)
			break;
		same = 0;
		if (next->type == MJ_STRING && next->text != NULL)
			same = ol_link_same_server(next->text, base);
		if (!same) {
			outcome_end(outcome, OL_BROKEN, "");
			goto fail;
		}
		free(url);
		url = strdup(next->text);
		mj_free(root);
		root = NULL;
		if (url == NULL) {
			outcome_end(outcome, OL_FAILED, "");
			goto fail;
		}
	}
	if (pages == CG_PAGES_MAX) {
		outcome_end(outcome, OL_BROKEN, "");
		goto fail;
	}

	/* The main calendar first, then the service's order. */
	calendars_first(found);
	mj_free(root);
	free(url);
	outcome_end(outcome, OL_DONE, "");
	return;

fail:
	mj_free(root);
	free(url);
	cs_calendars_free(found->calendars, found->count);
	found->calendars = NULL;
	found->count = 0U;
}

/* Takes the calendars of one page; one that cannot be read is left out. */
static int
calendars_page(
	struct mj_value *root,
	struct cs_found *found)
{
	struct mj_value *value;
	struct mj_value *element;
	int order;
	int error;

	/* A page without its list is not a list. */
	value = mj_get(root, "value");
	if (value == NULL || value->type != MJ_ARRAY)
		return EINVAL;

	/* Each calendar up to the limit. */
	for (element = value->child; element != NULL; element = element->next) {
		if (found->count == CG_CALENDARS_MAX)
			break;
		order = (int)found->count;
		error = cg_calendar_read(element, order, &found->calendars[found->count]);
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

	/* The first one the service calls its main calendar. */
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

/* Gives an outcome that is not a request's own. */
static void
outcome_end(
	struct ol_outcome *outcome,
	unsigned kind,
	const char *word)
{
	/* The reply was released where it was read. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

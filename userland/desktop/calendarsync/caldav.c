/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendars kept by a CalDAV service (RFC 4791), which is iCloud's for an
 * Apple account: the way to the account's calendars and their list; their
 * events are read in caldav-read.c.
 *
 * The way goes from the service's start address to the user's principal, from
 * it to the calendar home, and lists the home's collections.  The service
 * moves an account to a host of its own with redirects; they are followed
 * here, a few times at most, and the session refuses a host the credential may
 * not go to before anything is sent.  What was found is kept in the account's
 * table (k/home), so a later list costs one request; it is found again after a
 * day, or once when the home is not there any more.  Nothing is written to the
 * table unless the whole list was read.
 *
 * A calendar is named by the path of its collection, as the service writes it,
 * so it stays the same calendar when the account moves to another host.
 */

#include "userland/desktop/calendarsync/caldav-internal.h"

#include "userland/desktop/libonline/daemon.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* The most bytes of one reply. */
#define CD_OUTPUT_MAX		(16U * 1024U * 1024U)

/* The most calendars taken from one account. */
#define CD_CALENDARS_MAX	200U

/* The most of the user's addresses that are kept. */
#define CD_MAILS_MAX		64U

/* The most redirects one request follows. */
#define CD_REDIRECTS		3U

/* How long what was found is used before it is found again, in seconds. */
#define CD_HOME_SECONDS		86400

/* The record of what was found. */
#define CD_HOME_KEY		"k/home"
#define CD_HOME_VERSION		1

/* The requests of the way and of the list. */
static const char cd_principal_body[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
	"<D:propfind xmlns:D=\"DAV:\"><D:prop><D:current-user-principal/></D:prop></D:propfind>";

static const char cd_home_body[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
	"<D:propfind xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\"><D:prop>"
	"<C:calendar-home-set/><C:calendar-user-address-set/>"
	"</D:prop></D:propfind>";

static const char cd_list_body[] =
	"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
	"<D:propfind xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\""
	" xmlns:A=\"http://apple.com/ns/ical/\" xmlns:S=\"http://calendarserver.org/ns/\"><D:prop>"
	"<D:resourcetype/><D:displayname/><A:calendar-color/><A:calendar-order/>"
	"<C:supported-calendar-component-set/><D:current-user-privilege-set/>"
	"<D:sync-token/><D:supported-report-set/><S:getctag/>"
	"</D:prop></D:propfind>";

/* One calendar of the list with the place the service gives it. */
struct cd_ranked {
	struct ce_calendar calendar;
	long rank;		/* calendar-order */
	int ranked;		/* it has one */
	size_t arrival;		/* its place in the answer */
};

static void cd_calendars(struct ol_worker *worker, const char *base, struct cs_found *found, struct ol_outcome *outcome);
static void cd_discover(struct ol_worker *worker, const char *base, struct cd_home *home, struct ol_outcome *outcome);
static void cd_discover_home(struct ol_worker *worker, char **url, struct cd_home *home, struct ol_outcome *outcome);
static int cd_home_write(struct ol_db *db, const struct cd_home *home, int64_t at);
static int cd_home_write_text(const struct cd_home *home, int64_t at, char **text, size_t *length);
static int cd_home_parse(struct mj_value *root, struct cd_home *home, int64_t *at);
static int cd_mail_add(struct cd_home *home, const char *mail);
static int cd_list_read(const struct cs_xml *xml, const char *url, struct cs_found *found);
static int cd_calendar_read(const struct cs_xml *xml, size_t response, const char *url, struct cd_ranked *ranked);
static int cd_calendar_shown(const struct cs_xml *xml, size_t response);
static int cd_calendar_path(const struct cs_xml *xml, size_t response, const char *url, char **path);
static int cd_calendar_name(const struct cs_xml *xml, size_t response, char **name);
static void cd_calendar_look(const struct cs_xml *xml, size_t response, struct cd_ranked *ranked);
static int cd_calendar_writable(const struct cs_xml *xml, size_t response);
static int cd_calendar_etag(const struct cs_xml *xml, size_t response, char **etag);
static int cd_ranked_compare(const void *left, const void *right);
static size_t cd_first_response(const struct cs_xml *xml);
static int cd_property_href(const struct cs_xml *xml, size_t response, const char *space, const char *name, char **href);
static int cd_trimmed(const char *text, char **copy);
static int cd_hex(const char *text, size_t count, uint32_t *number);
static void cd_request(struct ol_worker *worker, const char *method, const char *url, const char *depth, const char *body, struct ol_outcome *outcome);
static unsigned cd_classify(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static int cd_moved(int status);
static int cd_dav_has(const char *header, const char *token);
static void cd_outcome_end(struct ol_outcome *outcome, unsigned kind);

static const struct cs_service cd_row = {
	KL_ONLINE_SERVICE_APPLE,
	0,
	cd_calendars,
	cd_page,
	cd_page_end,
	cd_scope,
	0,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	0
};

/*
 * CalDAV, for Apple accounts.
 */
const struct cs_service *
cd_service(void)
{
	/* The one row of this service. */
	return &cd_row;
}

/*
 * Reads what the discovery found before from the account's table.
 *
 * at is the time it was found, in seconds.  ENOENT when nothing was kept,
 * EINVAL when the record cannot be read.  The caller releases home with
 * cd_home_clear.
 */
int
cd_home_read(
	struct ol_db *db,
	struct cd_home *home,
	int64_t *at)
{
	struct mj_value *root;
	void *value;
	size_t length;
	int error;

	/* Nothing is given unless the record can be read. */
	memset(home, 0, sizeof(*home));
	*at = 0;
	value = NULL;
	length = 0U;
	error = ol_db_get(db, CD_HOME_KEY, &value, &length);
	if (error != 0)
		return error;

	/* The record is one JSON object. */
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return EINVAL;
	error = cd_home_parse(root, home, at);
	mj_free(root);
	if (error != 0) {
		cd_home_clear(home);
		return error;
	}

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/*
 * Releases what a cd_home holds and empties it.
 */
void
cd_home_clear(
	struct cd_home *home)
{
	size_t at;

	/* Each address, the list and the URL. */
	for (at = 0; at < home->mail_count; at++)
		free(home->mails[at]);
	free(home->mails);
	free(home->url);
	memset(home, 0, sizeof(*home));
}

/*
 * Makes one request that reads, following the redirects of the service, and
 * gives its answer as XML.
 *
 * *url is replaced by the address that answered.  *xml is the caller's on
 * OL_DONE, else NULL.  An answer that is not a multistatus is OL_BROKEN.  The
 * DAV header of the answer stays in outcome->reply.dav.
 */
void
cd_ask(
	struct ol_worker *worker,
	const char *method,
	char **url,
	const char *depth,
	const char *body,
	struct cs_xml **xml,
	struct ol_outcome *outcome)
{
	char dav[sizeof(outcome->reply.dav)];
	struct cs_xml *read;
	char *next;
	const char *space;
	const char *name;
	size_t root;
	unsigned hops;
	int moved;
	int differs;
	int error;

	/* Nothing is given unless the request succeeds. */
	*xml = NULL;

	/* The request, and again at the address a redirect names. */
	for (hops = 0U; ; hops++) {
		cd_request(worker, method, *url, depth, body, outcome);
		if (outcome->kind != OL_DONE) {
			ol_reply_clear(&outcome->reply);
			return;
		}
		moved = cd_moved(outcome->status);
		if (!moved)
			break;

		/* A service that goes on moving is broken. */
		if (hops == CD_REDIRECTS || outcome->reply.location == NULL) {
			cd_outcome_end(outcome, OL_BROKEN);
			return;
		}
		next = NULL;
		error = cd_resolve(*url, outcome->reply.location, &next);
		ol_reply_clear(&outcome->reply);
		if (error == ENOMEM) {
			cd_outcome_end(outcome, OL_FAILED);
			return;
		}
		if (error != 0) {
			cd_outcome_end(outcome, OL_BROKEN);
			return;
		}
		free(*url);
		*url = next;
	}

	/* A request that reads is answered with a multistatus. */
	if (outcome->status != 207 || outcome->reply.body == NULL) {
		cd_outcome_end(outcome, OL_BROKEN);
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", "xml");
		return;
	}
	read = NULL;
	error = cs_xml_read(outcome->reply.body, outcome->reply.length, &read);
	if (error == ENOMEM) {
		cd_outcome_end(outcome, OL_FAILED);
		return;
	}

	/* An answer too large keeps no word; one that is not XML says so. */
	if (error != 0) {
		cd_outcome_end(outcome, OL_BROKEN);
		if (error != EMSGSIZE)
			(void)snprintf(outcome->word, sizeof(outcome->word), "%s", "xml");
		return;
	}

	/* The one element of the document. */
	root = cs_xml_next(read, 0U, NULL, NULL, 0U);
	name = cs_xml_name(read, root, &space);
	differs = strcmp(name, "multistatus") != 0 || strcmp(space, CD_DAV) != 0;
	if (root == 0U || differs) {
		cs_xml_free(read);
		cd_outcome_end(outcome, OL_BROKEN);
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", "xml");
		return;
	}

	/* The DAV header stays for the caller; the body goes. */
	memcpy(dav, outcome->reply.dav, sizeof(dav));
	ol_reply_clear(&outcome->reply);
	memcpy(outcome->reply.dav, dav, sizeof(dav));

	/* Succeeded: the caller owns the document. */
	*xml = read;
}

/*
 * Makes an address of an href as written in an answer or a redirect.
 *
 * href is an https URL, a path from the root, or a path next to the one of
 * base.  EINVAL for anything that is not https, a host written with a user,
 * a network path ("//host") and a byte no URL holds.
 */
int
cd_resolve(
	const char *base,
	const char *href,
	char **url)
{
	const char *host;
	const char *path;
	const char *slash;
	const char *colon;
	char *made;
	size_t host_length;
	size_t keep;
	size_t length;
	size_t at;
	int absolute;
	int differs;

	/* Nothing is given unless the address can be made. */
	*url = NULL;
	if (base == NULL || href == NULL || href[0] == '\0')
		return EINVAL;

	/* No byte a URL cannot hold. */
	for (at = 0; href[at] != '\0'; at++) {
		if ((unsigned char)href[at] <= 0x20U || (unsigned char)href[at] >= 0x7fU)
			return EINVAL;
	}

	/* An absolute URL is taken as it is. */
	differs = strncasecmp(href, "https://", 8U);
	absolute = differs == 0;
	if (absolute) {
		host = href + 8;
		host_length = strcspn(host, "/?#");
		colon = memchr(host, '@', host_length);
		if (host_length == 0U || colon != NULL)
			return EINVAL;
		length = strlen(href);
		if (length > OL_HTTP_URL_MAX)
			return EINVAL;
		made = strdup(href);
		if (made == NULL)
			return ENOMEM;
		*url = made;
		return 0;
	}

	/* Any other scheme, and a path that names a host, are refused. */
	keep = strcspn(href, "/?#");
	colon = memchr(href, ':', keep);
	if (colon != NULL)
		return EINVAL;
	differs = strncmp(href, "//", 2U);
	if (differs == 0)
		return EINVAL;

	/* The rest is read against the base. */
	differs = strncasecmp(base, "https://", 8U);
	if (differs != 0)
		return EINVAL;
	host = base + 8;
	host_length = strcspn(host, "/?#");
	if (host_length == 0U)
		return EINVAL;
	path = host + host_length;

	/* A path from the root keeps the host; another one also the base's collections. */
	keep = 8U + host_length;
	slash = NULL;
	if (href[0] != '/') {
		for (at = 0; path[at] != '\0' && path[at] != '?' && path[at] != '#'; at++) {
			if (path[at] == '/')
				slash = path + at;
		}
		if (slash != NULL)
			keep = (size_t)(slash - base) + 1U;
	}
	length = keep + strlen(href) + 2U;
	if (length > OL_HTTP_URL_MAX)
		return EINVAL;
	made = malloc(length);
	if (made == NULL)
		return ENOMEM;
	if (href[0] != '/' && slash == NULL)
		(void)snprintf(made, length, "%.*s/%s", (int)keep, base, href);
	else
		(void)snprintf(made, length, "%.*s%s", (int)keep, base, href);

	/* Succeeded: the caller owns the address. */
	*url = made;
	return 0;
}

/*
 * Gives the property of one response of a multistatus: the element of that
 * name in a propstat whose status went well, 0 for none.  A property the
 * service says it lacks is not there.
 */
size_t
cd_property(
	const struct cs_xml *xml,
	size_t response,
	const char *space,
	const char *name)
{
	const char *text;
	size_t propstat;
	size_t status;
	size_t prop;
	size_t found;
	int code;

	/* Each propstat of the response that went well. */
	propstat = 0U;
	for (;;) {
		propstat = cs_xml_next(xml, response, CD_DAV, "propstat", propstat);
		if (propstat == 0U)
			break;
		status = cs_xml_next(xml, propstat, CD_DAV, "status", 0U);
		if (status == 0U)
			continue;
		text = cs_xml_text(xml, status);
		code = cd_status(text);
		if (code < 200 || code > 299)
			continue;
		prop = cs_xml_next(xml, propstat, CD_DAV, "prop", 0U);
		if (prop == 0U)
			continue;
		found = cs_xml_next(xml, prop, space, name, 0U);
		if (found != 0U)
			return found;
	}

	/* Succeeded: the property is not there. */
	return 0U;
}

/*
 * Gives the status of a status line such as "HTTP/1.1 207 Multi-Status", 0
 * when the text is not one.
 */
int
cd_status(
	const char *line)
{
	const char *space;
	int differs;
	int value;
	int at;

	/* The version, then a space. */
	while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n')
		line++;
	differs = strncmp(line, "HTTP/", 5U);
	if (differs != 0)
		return 0;
	space = strchr(line, ' ');
	if (space == NULL)
		return 0;

	/* Three digits. */
	value = 0;
	for (at = 1; at <= 3; at++) {
		if (space[at] < '0' || space[at] > '9')
			return 0;
		value = value * 10 + (space[at] - '0');
	}
	if (space[4] >= '0' && space[4] <= '9')
		return 0;

	/* Succeeded: the number. */
	return value;
}

/* Reads the list of the account's calendars, finding the home first when it is not known. */
static void
cd_calendars(
	struct ol_worker *worker,
	const char *base,
	struct cs_found *found,
	struct ol_outcome *outcome)
{
	struct cd_home home;
	struct cs_xml *xml;
	struct ol_db *db;
	char *url;
	int64_t found_at;
	int64_t now;
	int64_t age;
	int cached;
	int changed;
	int scheduling;
	int gone;
	int differs;
	int error;

	/* Nothing is found yet. */
	memset(outcome, 0, sizeof(*outcome));
	memset(&home, 0, sizeof(home));
	found->count = 0U;
	found->calendars = NULL;
	xml = NULL;
	url = NULL;
	changed = 0;

	/* What was found before, unless it is a day old. */
	db = ol_worker_db(worker);
	now = (int64_t)time(NULL);
	error = cd_home_read(db, &home, &found_at);
	if (error == ENOMEM) {
		cd_outcome_end(outcome, OL_FAILED);
		return;
	}
	cached = error == 0;
	if (cached) {
		age = now - ol_time_read(found_at, now);
		if (age >= CD_HOME_SECONDS) {
			cd_home_clear(&home);
			cached = 0;
		}
	}

	/* The list of the home; a home that moved is found once more. */
	for (;;) {
		if (!cached) {
			cd_discover(worker, base, &home, outcome);
			if (outcome->kind != OL_DONE)
				goto fail;
			found_at = now;
			changed = 1;
		}
		url = strdup(home.url);
		if (url == NULL) {
			cd_outcome_end(outcome, OL_FAILED);
			goto fail;
		}
		cd_ask(worker, "PROPFIND", &url, "1", cd_list_body, &xml, outcome);
		if (outcome->kind == OL_DONE)
			break;
		gone = outcome->status == 404 || outcome->status == 410;
		if (!gone)
			goto fail;
		if (!cached) {
			cd_outcome_end(outcome, OL_BROKEN);
			goto fail;
		}
		cached = 0;
		cd_home_clear(&home);
		free(url);
		url = NULL;
	}

	/* The service says with every list whether it sends invitations itself. */
	scheduling = cd_dav_has(outcome->reply.dav, "calendar-auto-schedule");
	if (scheduling != home.scheduling) {
		home.scheduling = scheduling;
		changed = 1;
	}

	/* A redirect of the list is where the home is now. */
	differs = strcmp(url, home.url);
	if (differs != 0) {
		free(home.url);
		home.url = url;
		url = NULL;
		changed = 1;
	}

	/* The calendars of the answer. */
	error = cd_list_read(xml, url != NULL ? url : home.url, found);
	if (error == ENOMEM) {
		cd_outcome_end(outcome, OL_FAILED);
		goto fail;
	}
	if (error != 0) {
		cd_outcome_end(outcome, OL_BROKEN);
		goto fail;
	}

	/* What was found is kept only now that the whole list was read. */
	if (changed) {
		error = cd_home_write(db, &home, found_at);
		if (error != 0) {
			cs_calendars_free(found->calendars, found->count);
			found->calendars = NULL;
			found->count = 0U;
			cd_outcome_end(outcome, OL_FAILED);
			goto fail;
		}
	}

	/* Succeeded: the list is whole. */
	cs_xml_free(xml);
	free(url);
	cd_home_clear(&home);
	cd_outcome_end(outcome, OL_DONE);
	return;

fail:
	cs_xml_free(xml);
	free(url);
	cd_home_clear(&home);
}

/*
 * Finds the principal of the account and then its calendar home.  A way that
 * cannot be walked is OL_BROKEN; failures of the account or the network keep
 * their kind.  home is filled on OL_DONE.
 */
static void
cd_discover(
	struct ol_worker *worker,
	const char *base,
	struct cd_home *home,
	struct ol_outcome *outcome)
{
	struct cs_xml *xml;
	char *url;
	char *href;
	char *next;
	size_t response;
	int error;

	/* The principal at the start address. */
	xml = NULL;
	href = NULL;
	next = NULL;
	url = strdup(base);
	if (url == NULL) {
		cd_outcome_end(outcome, OL_FAILED);
		return;
	}
	cd_ask(worker, "PROPFIND", &url, "0", cd_principal_body, &xml, outcome);
	if (outcome->kind != OL_DONE)
		goto out;
	response = cd_first_response(xml);
	error = cd_property_href(xml, response, CD_DAV, "current-user-principal", &href);
	if (error == 0)
		error = cd_resolve(url, href, &next);
	if (error == ENOMEM) {
		cd_outcome_end(outcome, OL_FAILED);
		goto out;
	}
	if (error != 0) {
		cd_outcome_end(outcome, OL_BROKEN);
		goto out;
	}

	/* The home of the principal. */
	cd_discover_home(worker, &next, home, outcome);

out:
	/* A principal or a home that is missing leaves the account broken, not gone. */
	if (outcome->kind == OL_MISSING || outcome->kind == OL_MARK_GONE)
		cd_outcome_end(outcome, OL_BROKEN);
	cs_xml_free(xml);
	free(url);
	free(href);
	free(next);
}

/* Reads the home set and the user's addresses of the principal at *url. */
static void
cd_discover_home(
	struct ol_worker *worker,
	char **url,
	struct cd_home *home,
	struct ol_outcome *outcome)
{
	const struct ol_account *account;
	struct cs_xml *xml;
	char *href;
	char *address;
	const char *text;
	size_t response;
	size_t set;
	size_t element;
	int differs;
	int error;

	/* The principal's two properties. */
	xml = NULL;
	href = NULL;
	cd_ask(worker, "PROPFIND", url, "0", cd_home_body, &xml, outcome);
	if (outcome->kind != OL_DONE)
		return;
	response = cd_first_response(xml);
	error = cd_property_href(xml, response, CD_CALDAV, "calendar-home-set", &href);
	if (error == 0)
		error = cd_resolve(*url, href, &home->url);
	if (error != 0)
		goto out;

	/* The account's own address first. */
	account = ol_worker_account(worker);
	error = cd_mail_add(home, account->address);
	if (error != 0)
		goto out;

	/* The addresses the service knows the user by. */
	set = cd_property(xml, response, CD_CALDAV, "calendar-user-address-set");
	element = 0U;
	for (;;) {
		if (set == 0U)
			break;
		element = cs_xml_next(xml, set, CD_DAV, "href", element);
		if (element == 0U)
			break;
		text = cs_xml_text(xml, element);
		address = NULL;
		error = cd_trimmed(text, &address);
		if (error == ENOMEM)
			goto out;
		if (error != 0) {
			error = 0;
			continue;
		}
		differs = strncasecmp(address, "mailto:", 7U);
		error = 0;
		if (differs == 0)
			error = cd_mail_add(home, address + 7);
		free(address);
		if (error != 0)
			goto out;
	}

out:
	if (error == ENOMEM)
		cd_outcome_end(outcome, OL_FAILED);
	else if (error != 0)
		cd_outcome_end(outcome, OL_BROKEN);
	cs_xml_free(xml);
	free(href);
}

/* Writes what was found into the account's table. */
static int
cd_home_write(
	struct ol_db *db,
	const struct cd_home *home,
	int64_t at)
{
	struct ol_batch *batch;
	char *text;
	size_t length;
	int error;

	/* The record's text. */
	text = NULL;
	length = 0U;
	error = cd_home_write_text(home, at, &text, &length);
	if (error != 0)
		return error;

	/* One commit. */
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error == 0)
		error = ol_batch_put(batch, CD_HOME_KEY, text, length);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	free(text);

	/* Succeeded or why the table did not take it. */
	return error;
}

/* Gives the JSON text of a record of what was found. */
static int
cd_home_write_text(
	const struct cd_home *home,
	int64_t at,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	struct mj_value *mails;
	struct mj_value *mail;
	size_t index;
	int error;

	/* The object with its version, time, address and switch. */
	root = mj_new(MJ_OBJECT);
	mails = mj_new(MJ_ARRAY);
	if (root == NULL || mails == NULL) {
		mj_free(root);
		mj_free(mails);
		return ENOMEM;
	}
	error = ol_json_set_integer(root, "v", CD_HOME_VERSION);
	if (error == 0)
		error = ol_json_set_integer(root, "at", at);
	if (error == 0)
		error = ol_json_set_text(root, "home", home->url);
	if (error == 0)
		error = ol_json_set_integer(root, "scheduling", home->scheduling);

	/* The user's addresses. */
	for (index = 0U; error == 0 && index < home->mail_count; index++) {
		mail = mj_new(MJ_STRING);
		if (mail == NULL) {
			error = ENOMEM;
			break;
		}
		mail->text = strdup(home->mails[index]);
		if (mail->text == NULL) {
			mj_free(mail);
			error = ENOMEM;
			break;
		}
		mj_append(mails, mail);
	}
	if (error == 0)
		error = mj_attach(root, "mails", mails);
	if (error != 0)
		mj_free(mails);

	/* The text. */
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(root);

	/* Succeeded or why no text was made. */
	return error;
}

/* Reads the parsed record of what was found. */
static int
cd_home_parse(
	struct mj_value *root,
	struct cd_home *home,
	int64_t *at)
{
	struct mj_value *mails;
	struct mj_value *mail;
	const char *url;
	int64_t version;
	int64_t scheduling;
	int error;

	/* A record of this version with an address and a time. */
	if (root->type != MJ_OBJECT)
		return EINVAL;
	error = ol_json_integer(root, "v", &version);
	if (error != 0 || version != CD_HOME_VERSION)
		return EINVAL;
	error = ol_json_integer(root, "at", at);
	if (error != 0)
		return EINVAL;
	error = ol_json_integer(root, "scheduling", &scheduling);
	if (error != 0)
		return EINVAL;
	url = ol_json_text(root, "home");
	mails = ol_json_array(root, "mails");
	if (url == NULL || url[0] == '\0' || mails == NULL)
		return EINVAL;

	/* Its copies. */
	home->scheduling = scheduling != 0;
	home->url = strdup(url);
	if (home->url == NULL)
		return ENOMEM;
	for (mail = mails->child; mail != NULL; mail = mail->next) {
		if (mail->type != MJ_STRING || mail->text == NULL)
			return EINVAL;
		error = cd_mail_add(home, mail->text);
		if (error != 0)
			return error;
	}

	/* Succeeded: the copy is whole. */
	return 0;
}

/* Adds one address, unless it is empty, already there or past the limit. */
static int
cd_mail_add(
	struct cd_home *home,
	const char *mail)
{
	char **mails;
	char *copy;
	size_t at;
	int differs;

	/* Nothing to add. */
	if (mail[0] == '\0' || home->mail_count == CD_MAILS_MAX)
		return 0;
	for (at = 0; at < home->mail_count; at++) {
		differs = strcasecmp(home->mails[at], mail);
		if (differs == 0)
			return 0;
	}

	/* Makes room and keeps a copy. */
	mails = realloc(home->mails, (home->mail_count + 1U) * sizeof(*mails));
	if (mails == NULL)
		return ENOMEM;
	home->mails = mails;
	copy = strdup(mail);
	if (copy == NULL)
		return ENOMEM;
	home->mails[home->mail_count] = copy;
	home->mail_count++;

	/* Succeeded: the address is kept. */
	return 0;
}

/* Takes the calendars of the home's answer, in the service's order. */
static int
cd_list_read(
	const struct cs_xml *xml,
	const char *url,
	struct cs_found *found)
{
	struct cd_ranked *list;
	struct ce_calendar *calendars;
	size_t root;
	size_t response;
	size_t count;
	size_t at;
	int error;

	/* Room for the most calendars there can be. */
	list = calloc(CD_CALENDARS_MAX, sizeof(*list));
	calendars = calloc(CD_CALENDARS_MAX, sizeof(*calendars));
	if (list == NULL || calendars == NULL) {
		free(list);
		free(calendars);
		return ENOMEM;
	}

	/* Each response that is a calendar to show. */
	error = 0;
	count = 0U;
	response = 0U;
	root = cs_xml_next(xml, 0U, NULL, NULL, 0U);
	while (count < CD_CALENDARS_MAX) {
		response = cs_xml_next(xml, root, CD_DAV, "response", response);
		if (response == 0U)
			break;
		error = cd_calendar_read(xml, response, url, &list[count]);
		if (error == ENOMEM)
			break;
		if (error != 0) {
			error = 0;
			continue;
		}
		list[count].arrival = count;
		count++;
	}

	/* Without memory nothing is given. */
	if (error != 0) {
		for (at = 0; at < count; at++)
			ce_calendar_clear(&list[at].calendar);
		free(list);
		free(calendars);
		return error;
	}

	/* The service's order; the first of them is the main calendar. */
	qsort(list, count, sizeof(*list), cd_ranked_compare);
	for (at = 0; at < count; at++) {
		calendars[at] = list[at].calendar;
		calendars[at].order = (int)at;
		calendars[at].first = at == 0U;
	}
	free(list);
	found->calendars = calendars;
	found->count = count;

	/* Succeeded: the list is taken. */
	return 0;
}

/* Reads one response as a calendar; ENOENT: it is none that is shown. */
static int
cd_calendar_read(
	const struct cs_xml *xml,
	size_t response,
	const char *url,
	struct cd_ranked *ranked)
{
	struct ce_calendar *calendar;
	int shown;
	int error;

	/* Only calendars of events. */
	shown = cd_calendar_shown(xml, response);
	if (!shown)
		return ENOENT;
	memset(ranked, 0, sizeof(*ranked));
	calendar = &ranked->calendar;

	/* The path is its name, and the stream comes from it. */
	error = cd_calendar_path(xml, response, url, &calendar->id);
	if (error == 0)
		error = ce_stream_of(calendar->id, calendar->stream);
	if (error == 0)
		error = cd_calendar_name(xml, response, &calendar->name);
	if (error == 0)
		error = cd_calendar_etag(xml, response, &calendar->etag);
	if (error != 0) {
		ce_calendar_clear(calendar);
		return error;
	}

	/* Its colour and place, and whether it may be written. */
	cd_calendar_look(xml, response, ranked);
	calendar->can_write = cd_calendar_writable(xml, response);
	calendar->selected = 1;
	calendar->mode = CE_MODE_DELTA;

	/* Succeeded: the calendar is read. */
	return 0;
}

/* Tells whether a response is a calendar that holds events. */
static int
cd_calendar_shown(
	const struct cs_xml *xml,
	size_t response)
{
	const char *text;
	const char *component;
	size_t status;
	size_t type;
	size_t set;
	size_t element;
	size_t calendar;
	int code;
	int differs;

	/* A response that says the collection is gone. */
	status = cs_xml_next(xml, response, CD_DAV, "status", 0U);
	if (status != 0U) {
		text = cs_xml_text(xml, status);
		code = cd_status(text);
		if (code == 404)
			return 0;
	}

	/* A collection that is a calendar. */
	type = cd_property(xml, response, CD_DAV, "resourcetype");
	if (type == 0U)
		return 0;
	calendar = cs_xml_next(xml, type, CD_CALDAV, "calendar", 0U);
	if (calendar == 0U)
		return 0;

	/* One that says what it holds must hold events. */
	set = cd_property(xml, response, CD_CALDAV, "supported-calendar-component-set");
	if (set == 0U)
		return 1;
	element = 0U;
	for (;;) {
		element = cs_xml_next(xml, set, CD_CALDAV, "comp", element);
		if (element == 0U)
			break;
		component = cs_xml_attribute(xml, element, "name");
		if (component == NULL)
			continue;
		differs = strcasecmp(component, "VEVENT");
		if (differs == 0)
			return 1;
	}

	/* Succeeded: it holds no events (reminders, say). */
	return 0;
}

/* Gives the path of a response's collection, as the service writes it. */
static int
cd_calendar_path(
	const struct cs_xml *xml,
	size_t response,
	const char *url,
	char **path)
{
	const char *text;
	const char *start;
	char *href;
	char *whole;
	size_t element;
	size_t length;
	int error;

	/* The href of the response. */
	element = cs_xml_next(xml, response, CD_DAV, "href", 0U);
	if (element == 0U)
		return ENOENT;
	text = cs_xml_text(xml, element);
	href = NULL;
	error = cd_trimmed(text, &href);
	if (error != 0)
		return error;
	whole = NULL;
	error = cd_resolve(url, href, &whole);
	free(href);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return ENOENT;

	/* The part after the host, which must fit in a record. */
	start = strchr(whole + 8, '/');
	if (start == NULL) {
		free(whole);
		return ENOENT;
	}
	length = strlen(start);
	if (length > CE_CALENDAR_ID_MAX) {
		free(whole);
		return ENOENT;
	}
	*path = strdup(start);
	free(whole);
	if (*path == NULL)
		return ENOMEM;

	/* Succeeded: the caller owns the path. */
	return 0;
}

/* Gives the name of a calendar, cut to the length of a record; "Calendar" without one. */
static int
cd_calendar_name(
	const struct cs_xml *xml,
	size_t response,
	char **name)
{
	const char *text;
	size_t element;
	size_t length;
	int error;

	/* The display name, if the service gives one. */
	element = cd_property(xml, response, CD_DAV, "displayname");
	text = "";
	if (element != 0U)
		text = cs_xml_text(xml, element);
	error = cd_trimmed(text, name);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		*name = strdup("Calendar");
		if (*name == NULL)
			return ENOMEM;
		return 0;
	}

	/* A name too long is cut at the start of a character. */
	length = strlen(*name);
	if (length > CE_CALENDAR_NAME_MAX) {
		length = CE_CALENDAR_NAME_MAX;
		while (length > 0U && ((unsigned char)(*name)[length] & 0xc0U) == 0x80U)
			length--;
		(*name)[length] = '\0';
	}

	/* Succeeded: the caller owns the name. */
	return 0;
}

/* Reads the colour and the place the service gives a calendar. */
static void
cd_calendar_look(
	const struct cs_xml *xml,
	size_t response,
	struct cd_ranked *ranked)
{
	const char *text;
	char *end;
	uint32_t color;
	size_t element;
	size_t length;
	long rank;
	int error;

	/* "#RRGGBB" with an opacity behind it or not. */
	element = cd_property(xml, response, CD_APPLE, "calendar-color");
	if (element != 0U) {
		text = cs_xml_text(xml, element);
		length = strlen(text);
		if ((length == 7U || length == 9U) && text[0] == '#') {
			error = cd_hex(text + 1, 6U, &color);
			if (error == 0) {
				ranked->calendar.has_color = 1;
				ranked->calendar.color = color;
			}
		}
	}

	/* A number; calendars without one come after those with. */
	element = cd_property(xml, response, CD_APPLE, "calendar-order");
	if (element == 0U)
		return;
	text = cs_xml_text(xml, element);
	errno = 0;
	rank = strtol(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0')
		return;
	ranked->rank = rank;
	ranked->ranked = 1;
}

/* Tells whether the user may write a calendar: yes unless the service says otherwise. */
static int
cd_calendar_writable(
	const struct cs_xml *xml,
	size_t response)
{
	static const char *const writing[] = { "write", "write-content", "all" };
	size_t type;
	size_t set;
	size_t privilege;
	size_t found;
	size_t subscribed;
	size_t at;

	/* A subscribed calendar is another's. */
	type = cd_property(xml, response, CD_DAV, "resourcetype");
	subscribed = 0U;
	if (type != 0U)
		subscribed = cs_xml_next(xml, type, CD_SERVER, "subscribed", 0U);
	if (subscribed != 0U)
		return 0;

	/* Without the property the service does not say. */
	set = cd_property(xml, response, CD_DAV, "current-user-privilege-set");
	if (set == 0U)
		return 1;
	privilege = 0U;
	for (;;) {
		privilege = cs_xml_next(xml, set, CD_DAV, "privilege", privilege);
		if (privilege == 0U)
			break;
		for (at = 0; at < sizeof(writing) / sizeof(writing[0]); at++) {
			found = cs_xml_next(xml, privilege, CD_DAV, writing[at], 0U);
			if (found != 0U)
				return 1;
		}
	}

	/* Succeeded: it is only to be looked at. */
	return 0;
}

/*
 * Gives what the changes of a calendar are asked with: NULL when the service
 * has sync-collection and a token for it, else its getctag, "-" without one.
 */
static int
cd_calendar_etag(
	const struct cs_xml *xml,
	size_t response,
	char **etag)
{
	const char *text;
	char *ctag;
	size_t token;
	size_t set;
	size_t supported;
	size_t report;
	size_t found;
	size_t element;
	size_t length;
	int error;

	/* A token and the report that takes it. */
	*etag = NULL;
	token = cd_property(xml, response, CD_DAV, "sync-token");
	set = cd_property(xml, response, CD_DAV, "supported-report-set");
	text = "";
	if (token != 0U)
		text = cs_xml_text(xml, token);
	supported = 0U;
	found = 0U;
	for (;;) {
		if (set == 0U || text[0] == '\0')
			break;
		supported = cs_xml_next(xml, set, CD_DAV, "supported-report", supported);
		if (supported == 0U)
			break;
		report = cs_xml_next(xml, supported, CD_DAV, "report", 0U);
		if (report == 0U)
			continue;
		found = cs_xml_next(xml, report, CD_DAV, "sync-collection", 0U);
		if (found != 0U)
			return 0;
	}

	/* Else the collection's tag, which changes when something in it does. */
	element = cd_property(xml, response, CD_SERVER, "getctag");
	text = "";
	if (element != 0U)
		text = cs_xml_text(xml, element);
	ctag = NULL;
	error = cd_trimmed(text, &ctag);
	if (error == ENOMEM)
		return ENOMEM;
	if (error == 0) {
		length = strlen(ctag);
		if (length <= CE_CALENDAR_ETAG_MAX) {
			*etag = ctag;
			return 0;
		}
		free(ctag);
	}
	*etag = strdup("-");
	if (*etag == NULL)
		return ENOMEM;

	/* Succeeded: the caller owns the text. */
	return 0;
}

/* Orders calendars by the service's number, those without one after, as they came. */
static int
cd_ranked_compare(
	const void *left,
	const void *right)
{
	const struct cd_ranked *first;
	const struct cd_ranked *second;

	/* Numbered ones first. */
	first = left;
	second = right;
	if (first->ranked != second->ranked)
		return second->ranked - first->ranked;
	if (first->ranked && first->rank < second->rank)
		return -1;
	if (first->ranked && first->rank > second->rank)
		return 1;
	if (first->arrival < second->arrival)
		return -1;
	if (first->arrival > second->arrival)
		return 1;

	/* Succeeded: the same place. */
	return 0;
}

/* Gives the first response of a multistatus, 0 for none. */
static size_t
cd_first_response(
	const struct cs_xml *xml)
{
	size_t root;
	size_t response;

	/* The response of a request of depth 0. */
	root = cs_xml_next(xml, 0U, NULL, NULL, 0U);
	response = cs_xml_next(xml, root, CD_DAV, "response", 0U);

	/* Succeeded: its number. */
	return response;
}

/* Gives the text of the href in a property of a response; ENOENT: there is none. */
static int
cd_property_href(
	const struct cs_xml *xml,
	size_t response,
	const char *space,
	const char *name,
	char **href)
{
	const char *text;
	size_t property;
	size_t element;
	int error;

	/* The property and the href in it. */
	*href = NULL;
	if (response == 0U)
		return ENOENT;
	property = cd_property(xml, response, space, name);
	if (property == 0U)
		return ENOENT;
	element = cs_xml_next(xml, property, CD_DAV, "href", 0U);
	if (element == 0U)
		return ENOENT;
	text = cs_xml_text(xml, element);
	error = cd_trimmed(text, href);

	/* Succeeded or why there is none. */
	return error;
}

/* Copies a text without the white space around it; ENOENT: nothing is left. */
static int
cd_trimmed(
	const char *text,
	char **copy)
{
	size_t length;

	/* Past the space in front, then up to the space behind. */
	*copy = NULL;
	while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n')
		text++;
	length = strlen(text);
	while (length > 0U &&
	       (text[length - 1U] == ' ' || text[length - 1U] == '\t' ||
		text[length - 1U] == '\r' || text[length - 1U] == '\n'))
		length--;
	if (length == 0U)
		return ENOENT;
	*copy = malloc(length + 1U);
	if (*copy == NULL)
		return ENOMEM;
	memcpy(*copy, text, length);
	(*copy)[length] = '\0';

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/* Reads hexadecimal digits as a number; EINVAL for another character. */
static int
cd_hex(
	const char *text,
	size_t count,
	uint32_t *number)
{
	uint32_t value;
	size_t at;
	int digit;

	/* One digit after another. */
	value = 0U;
	for (at = 0; at < count; at++) {
		if (text[at] >= '0' && text[at] <= '9')
			digit = text[at] - '0';
		else if (text[at] >= 'a' && text[at] <= 'f')
			digit = text[at] - 'a' + 10;
		else if (text[at] >= 'A' && text[at] <= 'F')
			digit = text[at] - 'A' + 10;
		else
			return EINVAL;
		value = value * 16U + (uint32_t)digit;
	}

	/* Succeeded: the number is read. */
	*number = value;
	return 0;
}

/* Sends one request that reads; the reply stays in outcome. */
static void
cd_request(
	struct ol_worker *worker,
	const char *method,
	const char *url,
	const char *depth,
	const char *body,
	struct ol_outcome *outcome)
{
	struct ol_session *session;
	struct ol_http *http;
	struct ol_header headers[2];
	struct ol_call call;

	/* The body is XML; a depth, where one is given, says how far the answer goes. */
	headers[0].name = "Content-Type";
	headers[0].value = "application/xml; charset=utf-8";
	headers[1].name = "Depth";
	headers[1].value = depth;

	/* A request that changes nothing, so it may be asked again. */
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = method;
	call.request.url = url;
	call.request.headers = headers;
	call.request.header_count = 1U;
	if (depth != NULL)
		call.request.header_count = 2U;
	call.request.body = body;
	call.request.body_length = strlen(body);
	call.request.output_max = CD_OUTPUT_MAX;
	call.request.cancel = ol_worker_cancel(worker);
	call.cost = 1U;
	call.classify = cd_classify;
	session = ol_worker_session(worker);
	http = ol_worker_http(worker);
	ol_session_call(session, http, &call, outcome);
}

/* Lets a redirect through to the caller; every other answer keeps its meaning. */
static unsigned
cd_classify(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	int moved;

	(void)call;
	(void)word;

	/* The session follows redirects only of a GET. */
	moved = cd_moved(reply->status);
	if (moved)
		return OL_DONE;

	/* Succeeded: the session's own meaning. */
	return kind;
}

/* Tells whether a status sends the same request elsewhere. */
static int
cd_moved(
	int status)
{
	/* The redirects that keep the method and body in WebDAV's use. */
	if (status == 301 || status == 302 || status == 307 || status == 308)
		return 1;

	/* Succeeded: it is none. */
	return 0;
}

/* Tells whether a DAV header names a token. */
static int
cd_dav_has(
	const char *header,
	const char *token)
{
	size_t length;
	size_t size;
	int differs;

	/* The header is a list with commas. */
	length = strlen(token);
	for (;;) {
		while (*header == ' ' || *header == ',' || *header == '\t')
			header++;
		if (*header == '\0')
			break;
		size = strcspn(header, ", \t");
		if (size == length) {
			differs = strncasecmp(header, token, length);
			if (differs == 0)
				return 1;
		}
		header += size;
	}

	/* Succeeded: it is not there. */
	return 0;
}

/* Gives an outcome that is not a request's own. */
static void
cd_outcome_end(
	struct ol_outcome *outcome,
	unsigned kind)
{
	/* Whatever the last reply held is released. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	outcome->word[0] = '\0';
}

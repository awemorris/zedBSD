/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Cookies (RFC 6265): an instance's cookie jar, the cookies of its
 * responses and of its pages' document.cookie, and the Cookie header of
 * a request.
 *
 * A cookie has a name, a value, a domain (the request's host, or its
 * Domain attribute, which must domain-match the host), a path (its Path
 * attribute, or the request path's directory), flags (host-only without a
 * Domain, Secure, HttpOnly) and an expiry.  Max-Age, or else Expires,
 * gives it an expiry (RFC 6265 section 5.3, step 3) and makes it
 * persistent; without either it is a session cookie, which lasts as long
 * as the jar.  A cookie whose expiry has passed is removed when it is set,
 * when a request or a script would see it, and when the jar is opened.
 * A script (document.cookie) neither sees nor sets an HttpOnly cookie.
 * SameSite (Strict, Lax or None; anything else, or none, is Lax by
 * default) decides which requests carry a cookie and which responses may
 * set it, by how the request stands to the site of its cookies
 * (net_cookie_context): a cross-site request carries only the None ones
 * and sets nothing else; a top-level navigation from another site carries
 * all but the Strict ones (with an unsafe method, only the None ones and
 * those without SameSite set in the last two minutes) and may set any.
 * A None cookie must be Secure.
 * A Partitioned cookie, which must be Secure too, is another cookie than the
 * one of its name without the attribute: neither replaces or removes the
 * other.  It is kept apart for the site's own pages and for the site inside
 * other sites' pages (all of those together), and goes only where it was set.
 * A Domain that is a public suffix makes a host-only cookie when it is
 * the host itself, and no cookie otherwise.  Only a secure URL (https,
 * wss, or a loopback host: localhost, a name under it, 127.0.0.0/8,
 * [::1]) sets or gets a Secure cookie, and an insecure one may not set a
 * cookie over a Secure one of its name.  A name starting with __Secure-
 * (in any case) needs Secure; one starting with __Host- also needs no
 * Domain and a Path of "/"; a cookie without a name may not have a value
 * that starts with either.
 *
 * The jar keeps its persistent cookies in the instance's storage
 * (BROWSER_STORAGE_COOKIES, one record per cookie, storage/records.h): it
 * reads them all when it is opened, and queues a write when one is set and
 * a remove when one goes.  The queue writes behind (storage/queue.h), so
 * no call here waits for the disk.  Session cookies are never written.
 * Since every record of the space is in the jar after the opening, the key
 * of a new record is chosen among the keys the jar holds, without reading.
 *
 * The jar is shared by the page's thread (document.cookie, the blocking
 * fetches) and the loaders' network threads (their requests and
 * responses), so each call below holds the jar's lock while it reads or
 * changes it.  The storage queue's lock is taken inside it.
 */

#include "net/net.h"
#include "userland/desktop/website/psl.h"
#include "base/thread.h"
#include "base/os-time.h"
#include "storage/queue.h"
#include "storage/records.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most cookies a jar keeps, at least the 3000 of RFC 6265 section 6.1 (cookie_least_used is dropped first). */
#define COOKIE_MAX		3300U

/* Per-domain cap: exceeding COOKIE_DOMAIN_MAX trims that domain down to COOKIE_DOMAIN_KEEP. */
#define COOKIE_DOMAIN_MAX	180U
#define COOKIE_DOMAIN_KEEP	150U

/* The most octets a cookie's name and value have together (RFC 6265bis 5.7): a larger cookie is not kept. */
#define COOKIE_PAIR_MAX		4096U

/* The most octets the value of an attribute has (RFC 6265bis 5.6): an attribute with a longer one is ignored. */
#define COOKIE_ATTRIBUTE_MAX	1024U

/* The most collision numbers tried for the key of a cookie's record (storage/records.h). */
#define COOKIE_COLLISIONS	16U

/* The expiry of a session cookie, which has none. */
#define COOKIE_SESSION		INT64_C(-1)

/* The latest expiry kept, 9999-12-31 23:59:59.999 UTC in milliseconds: later ones are this. */
#define COOKIE_EXPIRY_MAX	INT64_C(253402300799999)

/* How long a cookie without SameSite still goes with a cross-site top-level POST (Lax with its unsafe methods). */
#define COOKIE_LAX_UNSAFE_AGE	INT64_C(120000)

/* Milliseconds in a second and in a day. */
#define COOKIE_SECOND		INT64_C(1000)
#define COOKIE_DAY		INT64_C(86400000)

/* The most changes a jar keeps for its watches; past that the oldest goes. */
#define COOKIE_CHANGES		256U

/*
 * One cookie of a jar: malloc'd strings, its flags, its times and the key
 * of its record in the storage.
 */
struct cookie {
	char *name;
	char *value;
	char *domain;
	char *path;
	int host_only;
	int secure;
	int http_only;
	unsigned same_site;	/* WB_STORAGE_COOKIE_SAME_SITE_* as its record had it (unset until SameSite is read) */
	unsigned partition;	/* WB_STORAGE_COOKIE_PARTITION_*, or 0 for one that is not Partitioned */
	int64_t expires;	/* ms since 1970 UTC, or COOKIE_SESSION */
	int64_t created;	/* when it was first set, kept when it is replaced */
	int64_t used;		/* when it was last sent or read; changed in memory only */
	char key[BROWSER_STORAGE_KEY_MAX + 1];	/* its record's key, "" when it has none (a session cookie) */
};

/*
 * One change of a jar's cookies, kept while somebody watches: the cookie as
 * it is now, or as it was when it was removed, and the change's number.
 */
struct cookie_change {
	struct cookie cookie;
	uint64_t serial;
	int removed;
};

/* One that is told of a jar's changes; it is on the jar's list from net_cookie_watch_add to net_cookie_watch_remove. */
struct net_cookie_watch {
	struct net_cookie_watch *next;
	void (*wake)(void *context);
	void *context;
};

/*
 * An instance's cookie jar: the cookies in the order they were first set
 * (one set again keeps its place), under the lock, the record keys whose
 * startup reads failed (up to COOKIE_MAX, dynamically grown), and the
 * storage queue their records go to.  It lives as long as its instance;
 * the instance's views (and their loaders) are gone before it is closed.
 */
struct net_cookie_jar {
	struct cookie cookies[COOKIE_MAX];
	size_t count;
	char **unread_keys;
	size_t unread_count;
	size_t unread_capacity;
	struct wb_mutex lock;
	struct wb_storage_queue *queue;

	/* The watches, and the changes made while there is one, oldest at change_first (under the lock). */
	struct net_cookie_watch *watches;
	struct cookie_change changes[COOKIE_CHANGES];
	size_t change_first;
	size_t change_count;

	/* The number of the last change; read without the lock. */
	uint64_t serial;
};

/*
 * The month names of a cookie date, by their first three letters in lower
 * case (January first).  The table is constant for the life of the
 * program.
 */
static const char *const cookie_months[12] = {
	"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"
};

/*
 * The days of each month of a year that is not a leap year (January
 * first).  The table is constant for the life of the program.
 */
static const int cookie_month_days[12] = {
	31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
};

static int cookie_load(struct net_cookie_jar *jar);
static int cookie_load_one(struct net_cookie_jar *jar, const char *key, int64_t now);
static int cookie_from_record(const struct wb_storage_cookie *record, const char *key, struct cookie *cookie);
static void cookie_sort(struct net_cookie_jar *jar);
static size_t cookie_least_used(const struct net_cookie_jar *jar, int64_t now);
static const char *cookie_domain_key(const char *domain);
static int cookie_domain_counts(const char *domain, const char *key);
static size_t cookie_domain_victim(const struct net_cookie_jar *jar, const char *key, int64_t now);
static void cookie_trim_domain(struct net_cookie_jar *jar, const char *domain, int64_t now);
static int cookie_store(struct net_cookie_jar *jar, const struct net_url *url, int context, int64_t served, const char *header, size_t length, int from_script);
static int cookie_pairs(struct net_cookie_jar *jar, const struct net_url *url, int context, int for_script, struct wb_buffer *out);
static int cookie_fits(const struct cookie *cookie, const struct net_url *url, int context, int for_script, int64_t now);
static int cookie_list(struct net_cookie_jar *jar, const struct net_url *url, int context, struct wb_buffer *out);
static int cookie_write(const struct cookie *cookie, const char *unset_same_site, struct wb_buffer *out);
static int cookie_changes_write(struct net_cookie_jar *jar, const struct net_url *url, int context, uint64_t since, struct wb_buffer *out);
static void cookie_change_add(struct net_cookie_jar *jar, struct cookie *cookie, int removed);
static void cookie_changes_clear(struct net_cookie_jar *jar);
static int cookie_duplicate(const struct cookie *from, struct cookie *to);
static int cookie_unchanged(const struct cookie *old, const struct cookie *cookie);
static void cookie_order_by_path(struct cookie **chosen, size_t count);
static int cookie_sent(const struct cookie *cookie, int context, int64_t now);
static unsigned cookie_partition(int context);
static const char *cookie_site_scheme(const char *scheme);
static int cookie_site_address(const char *host);
static const char *cookie_site_host(const char *host);
static int64_t cookie_now(void);
static int cookie_max_age(const char *value, size_t length, int64_t now, int64_t *expires);
static int cookie_date_delimiter(unsigned char c);
static int cookie_date_time(const char *token, size_t length, int *hour, int *minute, int *second);
static int cookie_date_digits(const char *token, size_t length, size_t least, size_t most, int *number);
static int cookie_date_month(const char *token, size_t length, int *month);
static int64_t cookie_days_from_civil(int64_t year, int month, int day);
static int cookie_days_in_month(int year, int month);
static void cookie_record(const struct cookie *cookie, struct wb_storage_cookie *record);
static void cookie_choose_key(struct net_cookie_jar *jar, struct cookie *cookie);
static int cookie_key_used(const struct net_cookie_jar *jar, const char *key);
static int cookie_save(struct net_cookie_jar *jar, const struct cookie *cookie);
static void cookie_unread_add(struct net_cookie_jar *jar, const char *key);
static size_t cookie_unread_index(const struct net_cookie_jar *jar, const char *key);
static void cookie_unread_take(struct net_cookie_jar *jar, const char *key);
static void cookie_unread_remove_for(struct net_cookie_jar *jar, const struct cookie *cookie);
static char *cookie_copy(const char *text, size_t length);
static void cookie_free(struct cookie *cookie);
static void cookie_remove(struct net_cookie_jar *jar, size_t index, int forget);
static int cookie_same(const struct cookie *a, const struct cookie *b);
static int cookie_domain_matches(const char *host, const char *domain);
static int cookie_path_matches(const char *request_path, const char *path);
static void cookie_default_path(const char *request_path, struct wb_buffer *out);
static int cookie_attribute(const char *text, size_t length, const char *name, const char **value, size_t *value_length);
static void cookie_lower(char *text);
static int cookie_secure_url(const struct net_url *url);
static int cookie_prefixed(const char *text, const char *prefix);
static int cookie_has_control(const char *text, size_t length);
static int cookie_shadows_secure(const struct net_cookie_jar *jar, const struct cookie *cookie);

/*
 * Opens a cookie jar over a storage queue, with the persistent cookies
 * the queue's backend keeps.
 *
 * queue: the instance's storage queue (a queue without a backend keeps
 *        nothing); borrowed until net_cookie_jar_close.
 * Records that do not decode, that have expired, that repeat a cookie
 * read before or that would pass the jar's limit are removed from the
 * storage.  A record whose read fails is skipped without removing it.
 * A list or a read that fails leaves the jar with what was read (an empty
 * jar at worst).  Waits for the storage; the caller holds no lock.
 * Returns 0, or ENOMEM (nothing is left open).
 */
int
net_cookie_jar_open(
	struct wb_storage_queue *queue,
	struct net_cookie_jar **jar)
{
	struct net_cookie_jar *made;
	int error;

	/* The jar, empty. */
	*jar = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Its lock and its storage. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}
	made->queue = queue;

	/* The cookies its storage kept; only a lack of memory fails the opening. */
	error = cookie_load(made);
	if (error != 0) {
		net_cookie_jar_close(made);
		return error;
	}

	/* Succeeded: the jar has the persistent cookies that are still alive. */
	*jar = made;
	return 0;
}

/*
 * Closes a cookie jar: frees its cookies (their records stay in the
 * storage).  No other call on the jar may be in progress or follow.  NULL
 * does nothing.
 */
void
net_cookie_jar_close(
	struct net_cookie_jar *jar)
{
	size_t index;

	/* No jar. */
	if (jar == NULL)
		return;

	/* Each cookie's strings. */
	for (index = 0; index < jar->count; index++)
		cookie_free(&jar->cookies[index]);

	/* Each remembered unread startup record key. */
	for (index = 0; index < jar->unread_count; index++)
		free(jar->unread_keys[index]);
	free(jar->unread_keys);

	/* The changes kept for watches (the watches themselves are removed by their owners). */
	cookie_changes_clear(jar);

	/* Then the lock and the jar. */
	wb_mutex_destroy(&jar->lock);
	free(jar);
}

/*
 * Keeps the cookie a Set-Cookie header of a response to a URL sets (or
 * deletes, for one already expired).  A header that sets nothing, and a
 * NULL jar, keep nothing.  Returns 0 or ENOMEM.
 */
int
net_cookie_store(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	const char *header,
	size_t length)
{
	int error;

	/* When the response was sent is not known. */
	error = net_cookie_store_served(jar, url, context, -1, header, length);
	if (error != 0)
		return error;

	/* Succeeded: the jar is up to date. */
	return 0;
}

/*
 * As net_cookie_store, for a response the server sent at served, its Date in
 * milliseconds since 1970 UTC (-1: not known): an Expires is a time of the
 * server's clock, and the cookie lasts here as long as it does by that clock.
 */
int
net_cookie_store_served(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	int64_t served,
	const char *header,
	size_t length)
{
	int error;

	/* Without a jar nothing is kept. */
	if (jar == NULL)
		return 0;

	/* A response may set any cookie. */
	wb_mutex_lock(&jar->lock);

	error = cookie_store(jar, url, context, served, header, length, 0);

	wb_mutex_unlock(&jar->lock);

	/* The jar could not take it. */
	if (error != 0)
		return error;

	/* Succeeded: the jar is up to date. */
	return 0;
}

/*
 * Keeps the cookie a script sets with document.cookie on a document of a
 * URL, in the form of a Set-Cookie header.  A cookie marked HttpOnly, and
 * one that would replace an HttpOnly cookie, is ignored, as is everything
 * with a NULL jar.  Returns 0 or ENOMEM.
 */
int
net_cookie_store_script(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	const char *text,
	size_t length)
{
	int error;

	/* Without a jar nothing is kept. */
	if (jar == NULL)
		return 0;

	/* A script may not touch the cookies only HTTP sees. */
	wb_mutex_lock(&jar->lock);

	error = cookie_store(jar, url, context, -1, text, length, 1);

	wb_mutex_unlock(&jar->lock);

	/* The jar could not take it. */
	if (error != 0)
		return error;

	/* Succeeded: the jar is up to date. */
	return 0;
}

/*
 * Appends the Cookie header of a request to a URL ("Cookie: a=b; c=d"
 * and CR LF), when any cookie of the jar is for it (never with a NULL
 * jar).
 */
int
net_cookie_header(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	struct wb_buffer *out)
{
	struct wb_buffer pairs;
	int error;

	/* Without a jar there is no cookie to send. */
	if (jar == NULL)
		return 0;

	/* The pairs are gathered apart from the header. */
	wb_buffer_init(&pairs);

	/* The name and value pairs of every cookie for the URL. */
	wb_mutex_lock(&jar->lock);

	error = cookie_pairs(jar, url, context, 0, &pairs);

	wb_mutex_unlock(&jar->lock);

	/* The header, when there is a cookie. */
	if (error == 0 && pairs.length != 0)
		error = wb_buffer_printf(out, "Cookie: %s\r\n", wb_buffer_string(&pairs));
	wb_buffer_release(&pairs);
	if (error != 0)
		return error;

	/* Succeeded: the header is written (or there was none to write). */
	return 0;
}

/*
 * Appends what document.cookie reads on a document of a URL: the pairs of
 * the jar's cookies for it that are not HttpOnly ("a=b; c=d", or nothing;
 * nothing with a NULL jar).
 */
int
net_cookie_string(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	struct wb_buffer *out)
{
	int error;

	/* Without a jar a script sees no cookie. */
	if (jar == NULL)
		return 0;

	/* The pairs a script may see. */
	wb_mutex_lock(&jar->lock);

	error = cookie_pairs(jar, url, context, 1, out);

	wb_mutex_unlock(&jar->lock);

	/* The pairs could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the pairs are written. */
	return 0;
}

/*
 * Appends the cookies document.cookie reads on a document of a URL, each
 * with its attributes and in its order: the fields name, value, domain
 * (empty for a host-only cookie), path, expiry in milliseconds since 1970
 * UTC (empty for a session cookie), Secure ("0" or "1") and SameSite ("s",
 * "l" or "n"; an unset one reads as "l"), with a unit separator (0x1f)
 * between them and a record separator (0x1e) after each cookie.  No cookie
 * holds either byte (nor a NULL jar any cookie).
 */
int
net_cookie_list(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	struct wb_buffer *out)
{
	int error;

	/* Without a jar a script sees no cookie. */
	if (jar == NULL)
		return 0;

	/* The cookies a script may see. */
	wb_mutex_lock(&jar->lock);

	error = cookie_list(jar, url, context, out);

	wb_mutex_unlock(&jar->lock);

	/* The list could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the list is written. */
	return 0;
}

/*
 * Starts watching a jar: from now on its changes are kept (net_cookie_changes
 * reads them) and wake is called with context at each, on whichever thread
 * made it and with the jar's lock held, so it must not call the jar.  A NULL
 * jar has no changes (*watch is NULL).  Returns 0 or ENOMEM.
 */
int
net_cookie_watch_add(
	struct net_cookie_jar *jar,
	void (*wake)(void *context),
	void *context,
	struct net_cookie_watch **watch)
{
	struct net_cookie_watch *made;

	/* Without a jar there is nothing to watch. */
	*watch = NULL;
	if (jar == NULL)
		return 0;

	/* The watch. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->wake = wake;
	made->context = context;

	/* Puts it on the jar's list. */
	wb_mutex_lock(&jar->lock);

	made->next = jar->watches;
	jar->watches = made;

	wb_mutex_unlock(&jar->lock);

	/* Succeeded: the jar is watched. */
	*watch = made;
	return 0;
}

/*
 * Stops a watch: once this returns its wake is not called again.  The last
 * watch takes the kept changes with it.  NULL does nothing.
 */
void
net_cookie_watch_remove(
	struct net_cookie_jar *jar,
	struct net_cookie_watch *watch)
{
	struct net_cookie_watch **link;

	/* Nothing to stop. */
	if (jar == NULL || watch == NULL)
		return;

	/* Takes it off the list, and the changes with the last one. */
	wb_mutex_lock(&jar->lock);

	for (link = &jar->watches; *link != NULL; link = &(*link)->next) {
		if (*link == watch) {
			*link = watch->next;
			break;
		}
	}
	if (jar->watches == NULL)
		cookie_changes_clear(jar);

	wb_mutex_unlock(&jar->lock);

	/* Succeeded: the watch is gone. */
	free(watch);
}

/* Reports the number of a jar's last change (0 for none, and for a NULL jar). */
uint64_t
net_cookie_changed(
	struct net_cookie_jar *jar)
{
	uint64_t serial;

	/* Without a jar nothing changes. */
	if (jar == NULL)
		return 0;

	/* The number, without the lock. */
	serial = portable_atomic_load(&jar->serial, PORTABLE_ACQUIRE);

	/* Succeeded: the last change's number. */
	return serial;
}

/*
 * Appends the changes after *since that a script may see for a URL, oldest
 * first, and moves *since to the jar's last one: each is the field "+" (the
 * cookie was set) or "-" (it was removed), a unit separator and the cookie in
 * the form of net_cookie_list, but with an empty SameSite for a removed cookie
 * that had none.  Changes older than the ones kept are lost.
 */
int
net_cookie_changes(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	uint64_t *since,
	struct wb_buffer *out)
{
	int error;

	/* Without a jar there are none. */
	if (jar == NULL)
		return 0;

	/* Those after *since, and the new *since. */
	wb_mutex_lock(&jar->lock);

	error = cookie_changes_write(jar, url, context, *since, out);
	if (error == 0)
		*since = portable_atomic_load(&jar->serial, PORTABLE_RELAXED);

	wb_mutex_unlock(&jar->lock);

	/* The changes could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the changes are written. */
	return 0;
}

/* Reads every cookie record of the jar's storage into the jar, oldest first. */
static int
cookie_load(
	struct net_cookie_jar *jar)
{
	struct wb_buffer keys;
	const char *key;
	size_t count;
	size_t index;
	int64_t now;
	int error;

	/* The keys of the space; a list that fails leaves the jar empty. */
	wb_buffer_init(&keys);
	count = 0;
	error = wb_storage_queue_list(jar->queue, BROWSER_STORAGE_COOKIES, &keys, &count);
	if (error == ENOMEM) {
		wb_buffer_release(&keys);
		return ENOMEM;
	}
	if (error != 0) {
		wb_buffer_release(&keys);
		return 0;
	}

	/* Each record, until the memory runs out (each key ends with its NUL). */
	now = cookie_now();
	key = (const char *)keys.data;
	for (index = 0; index < count; index++) {
		error = cookie_load_one(jar, key, now);
		if (error != 0)
			break;
		key += strlen(key) + 1U;
	}
	wb_buffer_release(&keys);
	if (error != 0)
		return error;

	/* The jar's order is the order the cookies were set in. */
	cookie_sort(jar);

	/* Succeeded: the jar holds the records that are still alive. */
	return 0;
}

/*
 * Reads one cookie record into the jar; a record the jar does not keep is
 * removed from the storage.  Returns 0 or ENOMEM.
 */
static int
cookie_load_one(
	struct net_cookie_jar *jar,
	const char *key,
	int64_t now)
{
	struct wb_storage_cookie record;
	struct wb_buffer bytes;
	struct cookie cookie;
	const unsigned char *original;
	size_t original_length;
	size_t index;
	int found;
	int same;
	int error;

	/* The record's bytes. */
	wb_buffer_init(&bytes);
	found = 0;
	error = wb_storage_queue_read(jar->queue, BROWSER_STORAGE_COOKIES, key, &bytes, &found);
	if (error == ENOMEM) {
		wb_buffer_release(&bytes);
		return ENOMEM;
	}

	/* A record that could not be read is skipped so a transient I/O error does not erase it, and its key is remembered. */
	if (error != 0) {
		cookie_unread_add(jar, key);
		wb_buffer_release(&bytes);
		return 0;
	}

	/* A record gone since the list. */
	if (!found) {
		wb_buffer_release(&bytes);
		return 0;
	}

	/* A record that does not decode, or whose cookie has expired or has bytes no cookie may have, is removed. */
	error = wb_storage_cookie_decode(bytes.data, bytes.length, &record, &original, &original_length);
	if (error != 0 || record.expires <= now || cookie_has_control(record.name, record.name_length) ||
	    cookie_has_control(record.value, record.value_length)) {
		wb_buffer_release(&bytes);
		(void)wb_storage_queue_remove(jar->queue, BROWSER_STORAGE_COOKIES, key);
		return 0;
	}

	/* The cookie's own copy. */
	error = cookie_from_record(&record, key, &cookie);
	wb_buffer_release(&bytes);
	if (error != 0)
		return error;

	/* A second record of a cookie read before. */
	for (index = 0; index < jar->count; index++) {
		same = cookie_same(&jar->cookies[index], &cookie);
		if (same)
			break;
	}

	/* That one, and one past the jar's limit, are removed. */
	if (index < jar->count || jar->count == COOKIE_MAX) {
		cookie_free(&cookie);
		(void)wb_storage_queue_remove(jar->queue, BROWSER_STORAGE_COOKIES, key);
		return 0;
	}

	/* Succeeded: the jar has the cookie. */
	jar->cookies[jar->count] = cookie;
	jar->count++;
	return 0;
}

/* Makes a jar's cookie from a decoded record kept under a key. */
static int
cookie_from_record(
	const struct wb_storage_cookie *record,
	const char *key,
	struct cookie *cookie)
{
	/* The strings, each a copy of its own. */
	memset(cookie, 0, sizeof(*cookie));
	cookie->name = cookie_copy(record->name, record->name_length);
	cookie->value = cookie_copy(record->value, record->value_length);
	cookie->domain = cookie_copy(record->domain, record->domain_length);
	cookie->path = cookie_copy(record->path, record->path_length);
	if (cookie->name == NULL || cookie->value == NULL || cookie->domain == NULL || cookie->path == NULL) {
		cookie_free(cookie);
		return ENOMEM;
	}

	/* The flags. */
	if ((record->flags & WB_STORAGE_COOKIE_SECURE) != 0)
		cookie->secure = 1;
	if ((record->flags & WB_STORAGE_COOKIE_HTTP_ONLY) != 0)
		cookie->http_only = 1;
	if ((record->flags & WB_STORAGE_COOKIE_HOST_ONLY) != 0)
		cookie->host_only = 1;
	cookie->same_site = record->flags & WB_STORAGE_COOKIE_SAME_SITE;
	cookie->partition = record->flags & WB_STORAGE_COOKIE_PARTITION;

	/* The times and the key. */
	cookie->expires = record->expires;
	cookie->created = record->created;
	cookie->used = record->used;
	strcpy(cookie->key, key);

	/* Succeeded: the cookie is made. */
	return 0;
}

/* Orders a jar's cookies by when they were set, the oldest first (an insertion sort keeps equal ones in place). */
static void
cookie_sort(
	struct net_cookie_jar *jar)
{
	struct cookie moving;
	size_t index;
	size_t place;

	/* Each cookie moves down past the later-set ones before it. */
	for (index = 1; index < jar->count; index++) {
		moving = jar->cookies[index];
		place = index;
		while (place > 0 && jar->cookies[place - 1U].created > moving.created) {
			jar->cookies[place] = jar->cookies[place - 1U];
			place--;
		}
		jar->cookies[place] = moving;
	}
}

/* Finds the cookie a full jar drops: an expired one, or else the one used the longest ago (of equal ones the first set). */
static size_t
cookie_least_used(
	const struct net_cookie_jar *jar,
	int64_t now)
{
	size_t index;
	size_t least;

	/* Compares each cookie with the least lately used so far. */
	least = 0;
	for (index = 0; index < jar->count; index++) {
		if (jar->cookies[index].expires != COOKIE_SESSION && jar->cookies[index].expires <= now)
			return index;

		/* One used before it takes its place. */
		if (jar->cookies[index].used < jar->cookies[least].used)
			least = index;
	}

	/* The one to drop. */
	return least;
}

/* Returns the name a cookie's domain is limited by: its registrable domain (eTLD+1), or the domain itself for an IP address and one without. */
static const char *
cookie_domain_key(
	const char *domain)
{
	const char *registrable;
	size_t length;

	/* An IP address has no parts that another address shares. */
	length = strlen(domain);
	if (domain[0] == '[' || (length > 0 && domain[length - 1U] >= '0' && domain[length - 1U] <= '9'))
		return domain;

	/* A name by the public suffix list. */
	registrable = net_psl_registrable_domain(domain);
	return registrable != NULL ? registrable : domain;
}

/*
 * Tells whether a cookie of a domain counts towards the limit of a key of cookie_domain_key.  The suffix list is read
 * only for a domain of the key's name or below it: a script may set many cookies in a full jar.
 */
static int
cookie_domain_counts(
	const char *domain,
	const char *key)
{
	int matches;

	/* A domain of another name is of another site. */
	matches = cookie_domain_matches(domain, key);
	if (!matches)
		return 0;

	/* One below it may still be a site of its own, under a public suffix. */
	return strcmp(cookie_domain_key(domain), key) == 0;
}

/*
 * Selects the cookie of a domain to evict first per RFC 6265bis section 5.4:
 * expired cookies first, then non-Secure before Secure, then oldest last-access
 * time (tie-broken by earliest creation time).
 */
static size_t
cookie_domain_victim(
	const struct net_cookie_jar *jar,
	const char *key,
	int64_t now)
{
	const struct cookie *candidate;
	const struct cookie *best;
	size_t index;
	size_t victim;
	int found;

	/* Scans only cookies belonging to the target registrable domain. */
	victim = 0;
	found = 0;
	for (index = 0; index < jar->count; index++) {
		candidate = &jar->cookies[index];
		if (!cookie_domain_counts(candidate->domain, key))
			continue;
		if (candidate->expires != COOKIE_SESSION && candidate->expires <= now)
			return index;
		if (!found) {
			victim = index;
			found = 1;
			continue;
		}
		best = &jar->cookies[victim];
		if (!candidate->secure && best->secure) {
			victim = index;
		} else if (candidate->secure == best->secure) {
			if (candidate->used < best->used ||
			    (candidate->used == best->used && candidate->created < best->created))
				victim = index;
		}
	}

	/* The chosen victim index within the domain. */
	return victim;
}

/* Enforces the per-domain cookie cap, trimming a domain above COOKIE_DOMAIN_MAX down to COOKIE_DOMAIN_KEEP. */
static void
cookie_trim_domain(
	struct net_cookie_jar *jar,
	const char *domain,
	int64_t now)
{
	const char *key;
	char *saved_key;
	size_t index;
	size_t count;
	size_t victim;

	/* Fast path when the domain is within its limit. */
	key = cookie_domain_key(domain);
	count = 0;
	for (index = 0; index < jar->count; index++) {
		if (cookie_domain_counts(jar->cookies[index].domain, key))
			count++;
	}
	if (count <= COOKIE_DOMAIN_MAX)
		return;

	/* Copies the key before removing cookies that may own the original domain pointer. */
	saved_key = strdup(key);
	if (saved_key == NULL)
		return;
	while (count > COOKIE_DOMAIN_KEEP) {
		victim = cookie_domain_victim(jar, saved_key, now);
		cookie_remove(jar, victim, 1);
		count--;
	}
	free(saved_key);
}

/*
 * Keeps the cookie of a Set-Cookie header (or of document.cookie when
 * from_script is set, which leaves HttpOnly cookies alone).
 */
static int
cookie_store(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	int64_t served,
	const char *header,
	size_t length,
	int from_script)
{
	struct cookie cookie;
	struct cookie *kept;
	struct wb_buffer path;
	const char *pair_end;
	const char *equals;
	const char *attributes;
	const char *name;
	const char *value;
	const char *next;
	size_t value_length;
	size_t name_length;
	size_t index;
	size_t dropped;
	int64_t now;
	int64_t max_age_expires;
	int64_t date_expires;
	int has_max_age;
	int has_expires;
	unsigned same_site;
	int path_given;
	int secure_url;
	int allowed;
	int expired;
	int matches;
	int found;
	int replaced;
	int differs;
	int save_error;
	struct cookie gone;
	struct cookie set;
	int removed_copied;
	int unchanged;
	int watched;
	int duplicated;

	/* A cookie with a control byte anywhere is ignored (RFC 6265bis, step 1 of the parsing of a Set-Cookie). */
	if (cookie_has_control(header, length))
		return 0;

	/* The name and value before the first semicolon (a pair without '=' has an empty name per RFC 6265bis section 5.6). */
	memset(&cookie, 0, sizeof(cookie));
	pair_end = memchr(header, ';', length);
	if (pair_end == NULL)
		pair_end = header + length;
	equals = memchr(header, '=', (size_t)(pair_end - header));
	if (equals == NULL) {
		name = header;
		name_length = 0;
		value = header;
	} else {
		name = header;
		while (name < equals && (*name == ' ' || *name == '\t'))
			name++;
		name_length = (size_t)(equals - name);
		while (name_length > 0 && (name[name_length - 1U] == ' ' || name[name_length - 1U] == '\t'))
			name_length--;
		value = equals + 1;
	}
	while (value < pair_end && (*value == ' ' || *value == '\t'))
		value++;
	value_length = (size_t)(pair_end - value);
	while (value_length > 0 && (value[value_length - 1U] == ' ' || value[value_length - 1U] == '\t'))
		value_length--;
	if (name_length == 0 && value_length == 0)
		return 0;

	/* Too large a cookie is dropped: servers close the connection on a request whose header it would swell. */
	if (name_length > COOKIE_PAIR_MAX || value_length > COOKIE_PAIR_MAX - name_length)
		return 0;

	/* Its own copies of them. */
	cookie.name = cookie_copy(name, name_length);
	cookie.value = cookie_copy(value, value_length);

	/* The attributes after it. */
	now = cookie_now();
	has_max_age = 0;
	has_expires = 0;
	max_age_expires = 0;
	date_expires = 0;
	same_site = WB_STORAGE_COOKIE_SAME_SITE_UNSET;
	path_given = 0;
	attributes = pair_end;
	while (attributes < header + length) {
		attributes++;
		while (attributes < header + length && *attributes == ' ')
			attributes++;
		next = memchr(attributes, ';', (size_t)(header + length - attributes));
		if (next == NULL)
			next = header + length;

		/* Domain: a leading dot dropped, in lower case. */
		found = cookie_attribute(attributes, (size_t)(next - attributes), "domain", &value, &value_length);
		if (found && value_length > 0) {
			if (*value == '.') {
				value++;
				value_length--;
			}

			/* A later Domain replaces an earlier one. */
			free(cookie.domain);
			cookie.domain = cookie_copy(value, value_length);
		}

		/* Path: only one that starts with a slash. */
		found = cookie_attribute(attributes, (size_t)(next - attributes), "path", &value, &value_length);
		if (found && value_length > 0 && *value == '/') {
			free(cookie.path);
			cookie.path = cookie_copy(value, value_length);
			path_given = 1;
		}

		/* Max-Age: seconds from now (zero or less is already over); a later valid one replaces an earlier one. */
		found = cookie_attribute(attributes, (size_t)(next - attributes), "max-age", &value, &value_length);
		if (found) {
			found = cookie_max_age(value, value_length, now, &max_age_expires);
			if (found)
				has_max_age = 1;
		}

		/* Expires: a cookie date (RFC 6265 section 5.1.1); one that does not parse is ignored. */
		found = cookie_attribute(attributes, (size_t)(next - attributes), "expires", &value, &value_length);
		if (found) {
			found = net_cookie_date(value, value_length, &date_expires);
			if (found)
				has_expires = 1;
		}

		/* The flags. */
		found = cookie_attribute(attributes, (size_t)(next - attributes), "secure", &value, &value_length);
		if (found)
			cookie.secure = 1;
		found = cookie_attribute(attributes, (size_t)(next - attributes), "httponly", &value, &value_length);
		if (found)
			cookie.http_only = 1;

		/* Partitioned: kept apart from a cookie of the same name without it, in the part of the top-level site or in that of an embedded one. */
		found = cookie_attribute(attributes, (size_t)(next - attributes), "partitioned", &value, &value_length);
		if (found)
			cookie.partition = cookie_partition(context);

		/* SameSite: Strict, Lax or None in any case; another value leaves it unset (Lax by default). A later one replaces an earlier one. */
		found = cookie_attribute(attributes, (size_t)(next - attributes), "samesite", &value, &value_length);
		if (found) {
			same_site = WB_STORAGE_COOKIE_SAME_SITE_UNSET;
			if (value_length == 6U && cookie_attribute(value, value_length, "strict", &value, &value_length))
				same_site = WB_STORAGE_COOKIE_SAME_SITE_STRICT;
			else if (value_length == 3U && cookie_attribute(value, value_length, "lax", &value, &value_length))
				same_site = WB_STORAGE_COOKIE_SAME_SITE_LAX;
			else if (value_length == 4U && cookie_attribute(value, value_length, "none", &value, &value_length))
				same_site = WB_STORAGE_COOKIE_SAME_SITE_NONE;
		}
		attributes = next;
	}

	/* The expiry: Max-Age before Expires (RFC 6265 section 5.3, step 3); neither makes a session cookie. */
	cookie.expires = COOKIE_SESSION;
	if (has_max_age) {
		cookie.expires = max_age_expires;
	} else if (has_expires) {
		cookie.expires = date_expires;

		/* The date is by the server's clock: one that is off from this one's moves it by as much. */
		if (served >= 0) {
			cookie.expires += now - served;
			if (cookie.expires < 0)
				cookie.expires = 0;
			if (cookie.expires > COOKIE_EXPIRY_MAX)
				cookie.expires = COOKIE_EXPIRY_MAX;
		}
	}

	/* Whether it is over already, and its times (a replaced cookie's creation time is kept below). */
	expired = 0;
	if (cookie.expires != COOKIE_SESSION && cookie.expires <= now)
		expired = 1;
	cookie.created = now;
	cookie.used = now;
	cookie.same_site = same_site;

	/* A None or a Partitioned cookie must be Secure; any but None is set only by a same-site request or a top-level navigation. */
	if (((same_site == WB_STORAGE_COOKIE_SAME_SITE_NONE || cookie.partition != 0) && !cookie.secure)
	    || (same_site != WB_STORAGE_COOKIE_SAME_SITE_NONE && context == NET_COOKIE_CROSS_SITE)) {
		cookie_free(&cookie);
		return 0;
	}

	/* No Domain: the request's host alone; a Domain must cover the host. */
	if (cookie.domain != NULL)
		cookie_lower(cookie.domain);
	if (cookie.domain == NULL && url->host != NULL) {
		cookie.domain = cookie_copy(url->host, strlen(url->host));
		cookie.host_only = 1;
	}

	/* A Domain that is a public suffix: a host-only cookie when it is the host itself, else no cookie. */
	if (!cookie.host_only && cookie.domain != NULL && url->host != NULL && net_psl_registrable_domain(cookie.domain) == NULL) {
		if (strcmp(cookie.domain, url->host) != 0) {
			cookie_free(&cookie);
			return 0;
		}
		cookie.host_only = 1;
	}

	/* A cookie that could not be copied, or whose domain misses the host, is not kept. */
	matches = 0;
	if (cookie.domain != NULL && cookie.name != NULL && cookie.value != NULL && url->host != NULL)
		matches = cookie_domain_matches(url->host, cookie.domain);
	if (!matches) {
		cookie_free(&cookie);
		return 0;
	}

	/* No Path: the directory of the request's path. */
	if (cookie.path == NULL) {
		wb_buffer_init(&path);
		cookie_default_path(url->path, &path);
		cookie.path = cookie_copy(wb_buffer_string(&path), path.length);
		wb_buffer_release(&path);
	}

	/* A path that could not be copied. */
	if (cookie.path == NULL) {
		cookie_free(&cookie);
		return ENOMEM;
	}

	/* Secure only from a secure URL; the prefixes; an insecure URL leaves a Secure cookie of the name alone. */
	secure_url = cookie_secure_url(url);
	allowed = 1;
	if (cookie.secure && !secure_url)
		allowed = 0;
	if (cookie.name[0] == '\0' && (cookie_prefixed(cookie.value, "__secure-") || cookie_prefixed(cookie.value, "__host-")))
		allowed = 0;
	if (cookie_prefixed(cookie.name, "__secure-") && !cookie.secure)
		allowed = 0;
	if (cookie_prefixed(cookie.name, "__host-") && (!cookie.secure || !cookie.host_only || !path_given || strcmp(cookie.path, "/") != 0))
		allowed = 0;
	if (allowed && !secure_url && cookie_shadows_secure(jar, &cookie))
		allowed = 0;
	if (!allowed) {
		cookie_free(&cookie);
		return 0;
	}

	/* A script cannot set a cookie only HTTP may see. */
	if (from_script && cookie.http_only) {
		cookie_free(&cookie);
		return 0;
	}

	/* A cookie of the same name, domain and path is replaced (or only removed when expired). */
	replaced = 0;
	removed_copied = 0;
	unchanged = 0;
	watched = jar->watches != NULL;
	for (index = 0; index < jar->count; index++) {
		matches = cookie_same(&jar->cookies[index], &cookie);
		if (!matches)
			continue;

		/* A script cannot replace an HttpOnly cookie either. */
		if (from_script && jar->cookies[index].http_only) {
			cookie_free(&cookie);
			return 0;
		}

		/*
		 * The old cookie gives way.  Its creation time stays with the
		 * new one (RFC 6265 section 5.3, step 11.3) when the value is
		 * the same; another value makes the cookie a new one, which a
		 * site that leads back to itself by a POST may have set only
		 * now (COOKIE_LAX_UNSAFE_AGE).  A persistent new
		 * one takes over its record's key, so the write replaces the
		 * record; otherwise the record goes with it (a session cookie
		 * left in its place must not come back after a restart).
		 */
		differs = strcmp(jar->cookies[index].value, cookie.value);
		if (differs == 0)
			cookie.created = jar->cookies[index].created;

		/* What a watch is told of: the cookie that goes (for one removed), or whether anything changed. */
		if (watched) {
			if (expired) {
				duplicated = cookie_duplicate(&jar->cookies[index], &gone);
				if (duplicated == 0)
					removed_copied = 1;
			} else {
				unchanged = cookie_unchanged(&jar->cookies[index], &cookie);
			}
		}
		if (!expired && cookie.expires != COOKIE_SESSION && jar->cookies[index].key[0] != '\0') {
			strcpy(cookie.key, jar->cookies[index].key);
			cookie_remove(jar, index, 0);
		} else {
			cookie_remove(jar, index, 1);
		}
		replaced = 1;
		break;
	}

	/*
	 * When no loaded cookie matched and an expired or session cookie arrived,
	 * remove any unreadable startup record with the same key so it cannot
	 * come back on the next startup.
	 */
	if (replaced == 0 && jar->unread_count > 0) {
		if (expired != 0 || cookie.expires == COOKIE_SESSION)
			cookie_unread_remove_for(jar, &cookie);
	}

	/* An expired cookie is only removed. */
	if (expired) {
		cookie_free(&cookie);
		if (removed_copied)
			cookie_change_add(jar, &gone, 1);
		return 0;
	}

	/* A full jar drops a cookie; the new one, which replaces none, then goes to the end. */
	if (jar->count == COOKIE_MAX) {
		dropped = cookie_least_used(jar, now);
		cookie_remove(jar, dropped, 1);
		index = jar->count;
	}

	/* A persistent cookie without a record yet gets a key that no other record of the jar has. */
	if (cookie.expires != COOKIE_SESSION && cookie.key[0] == '\0')
		cookie_choose_key(jar, &cookie);

	/* The jar keeps the cookie, in the place of the one it replaces (index; the end when it replaces none). */
	memmove(&jar->cookies[index + 1U], &jar->cookies[index], (jar->count - index) * sizeof(jar->cookies[0]));
	jar->cookies[index] = cookie;
	kept = &jar->cookies[index];
	jar->count++;

	/* Its record is queued (a failure leaves it in memory only); a queued write forgets any remembered unread key. */
	if (kept->key[0] != '\0') {
		save_error = cookie_save(jar, kept);
		if (save_error == 0 && jar->unread_count > 0)
			cookie_unread_take(jar, kept->key);
	}

	/* Tells the watches, unless the cookie is as it was (a copy that cannot be made loses only this news). */
	if (watched && !unchanged) {
		duplicated = cookie_duplicate(kept, &set);
		if (duplicated == 0)
			cookie_change_add(jar, &set, 0);
	}

	/* Enforces the per-domain limit, removing excess cookies from memory and storage. */
	cookie_trim_domain(jar, kept->domain, now);

	/* Succeeded: the jar keeps the cookie. */
	return 0;
}

/*
 * Appends the name and value pairs of the cookies for a URL, separated by
 * "; " (only the ones a script may see when for_script is set), the ones
 * with the longer paths first.  An expired cookie is removed instead; each
 * one written is marked used.
 */
static int
cookie_pairs(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	int for_script,
	struct wb_buffer *out)
{
	struct cookie **chosen;
	struct cookie *cookie;
	size_t index;
	size_t count;
	int64_t now;
	int written;
	int matches;
	int error;

	/* A URL without a host, or an empty jar, has no cookie. */
	if (url->host == NULL || jar->count == 0)
		return 0;

	/* Room to hold every cookie of the jar. */
	chosen = malloc(jar->count * sizeof(*chosen));
	if (chosen == NULL)
		return ENOMEM;

	/* Each cookie whose domain, path and security fit the URL, in the jar's order. */
	now = cookie_now();
	count = 0;
	index = 0;
	while (index < jar->count) {
		cookie = &jar->cookies[index];

		/* An expired cookie goes, the next one moving into its place. */
		if (cookie->expires != COOKIE_SESSION && cookie->expires <= now) {
			cookie_remove(jar, index, 1);
			continue;
		}

		/* Whether the URL is for it. */
		index++;
		matches = cookie_fits(cookie, url, context, for_script, now);
		if (!matches)
			continue;

		/* It goes; a removal later only moves the entries after it, so the pointer stays. */
		chosen[count] = cookie;
		count++;
	}

	/* The longer paths are listed first (RFC 6265 section 5.4). */
	cookie_order_by_path(chosen, count);

	/* The pairs are written. */
	written = 0;
	error = 0;
	for (index = 0; error == 0 && index < count; index++) {
		cookie = chosen[index];

		/* "; " between them. */
		if (written)
			error = wb_buffer_append_string(out, "; ");

		/* The name (when it has one) and the value; the use is kept in memory, not written to the storage. */
		written = 1;
		cookie->used = now;
		if (error == 0 && cookie->name[0] != '\0')
			error = wb_buffer_printf(out, "%s=", cookie->name);
		if (error == 0)
			error = wb_buffer_append_string(out, cookie->value);
	}
	free(chosen);

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the pairs are written (or there was none). */
	return 0;
}

/*
 * Tells whether a cookie is for a URL (its domain, path and Secure fit it),
 * whether a script may see it when for_script is set, and whether its
 * SameSite lets it go in the context.  Its expiry is not looked at.
 */
static int
cookie_fits(
	const struct cookie *cookie,
	const struct net_url *url,
	int context,
	int for_script,
	int64_t now)
{
	int matches;
	int secure_url;

	/* The domain: the host itself, or a host below it. */
	if (url->host == NULL)
		return 0;
	if (cookie->host_only) {
		matches = !strcmp(url->host, cookie->domain);
	} else {
		matches = cookie_domain_matches(url->host, cookie->domain);
	}

	/* The path must fit too. */
	if (!matches)
		return 0;
	matches = cookie_path_matches(url->path, cookie->path);
	if (!matches)
		return 0;

	/* A Partitioned cookie goes only where the site stands as it did when it was set. */
	if (cookie->partition != 0 && cookie->partition != cookie_partition(context))
		return 0;

	/* A Secure cookie goes to a secure URL only. */
	if (cookie->secure) {
		secure_url = cookie_secure_url(url);
		if (!secure_url)
			return 0;
	}

	/* A script does not see an HttpOnly cookie; SameSite keeps it from some requests. */
	if (for_script && cookie->http_only)
		return 0;
	return cookie_sent(cookie, context, now);
}

/*
 * Appends the cookies a script may see for a URL, in the form of
 * net_cookie_list.  An expired cookie is removed instead; each one written
 * is marked used.
 */
static int
cookie_list(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	struct wb_buffer *out)
{
	struct cookie *cookie;
	size_t index;
	int64_t now;
	int matches;
	int error;

	/* A URL without a host has no cookies. */
	if (url->host == NULL)
		return 0;

	/* Each cookie for the URL, in the jar's order. */
	now = cookie_now();
	error = 0;
	index = 0;
	while (error == 0 && index < jar->count) {
		cookie = &jar->cookies[index];

		/* An expired cookie goes, the next one moving into its place. */
		if (cookie->expires != COOKIE_SESSION && cookie->expires <= now) {
			cookie_remove(jar, index, 1);
			continue;
		}

		/* Whether the URL is for it. */
		index++;
		matches = cookie_fits(cookie, url, context, 1, now);
		if (!matches)
			continue;

		/* Its record; the use is kept in memory, not written to the storage. */
		cookie->used = now;
		error = cookie_write(cookie, "l", out);
	}

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the list is written. */
	return 0;
}

/* Appends one cookie in the form of net_cookie_list (unset_same_site for one without SameSite). */
static int
cookie_write(
	const struct cookie *cookie,
	const char *unset_same_site,
	struct wb_buffer *out)
{
	const char *domain;
	const char *same_site;
	int error;

	/* A host-only cookie has no domain to show. */
	domain = cookie->domain;
	if (cookie->host_only)
		domain = "";

	/* SameSite, or what stands for none. */
	same_site = unset_same_site;
	if (cookie->same_site == WB_STORAGE_COOKIE_SAME_SITE_LAX)
		same_site = "l";
	if (cookie->same_site == WB_STORAGE_COOKIE_SAME_SITE_STRICT)
		same_site = "s";
	if (cookie->same_site == WB_STORAGE_COOKIE_SAME_SITE_NONE)
		same_site = "n";

	/* The name, the value, the domain and the path. */
	error = wb_buffer_printf(out, "%s\x1f%s\x1f%s\x1f%s\x1f", cookie->name, cookie->value, domain, cookie->path);
	if (error != 0)
		return error;

	/* The expiry, empty for a session cookie. */
	if (cookie->expires != COOKIE_SESSION) {
		error = wb_buffer_printf(out, "%lld", (long long)cookie->expires);
		if (error != 0)
			return error;
	}

	/* The flags, and the end of the record. */
	error = wb_buffer_printf(out, "\x1f%d\x1f%s\x1e", cookie->secure != 0, same_site);
	if (error != 0)
		return error;

	/* Succeeded: the cookie is written. */
	return 0;
}

/* Appends the kept changes after since that a script may see for a URL, in the form of net_cookie_changes. */
static int
cookie_changes_write(
	struct net_cookie_jar *jar,
	const struct net_url *url,
	int context,
	uint64_t since,
	struct wb_buffer *out)
{
	const struct cookie_change *change;
	const char *unset;
	const char *sign;
	size_t index;
	int64_t now;
	int matches;
	int error;

	/* Each change from the oldest kept. */
	now = cookie_now();
	error = 0;
	for (index = 0; index < jar->change_count && error == 0; index++) {
		change = &jar->changes[(jar->change_first + index) % COOKIE_CHANGES];
		if (change->serial <= since)
			continue;

		/* Whether the URL is for it. */
		matches = cookie_fits(&change->cookie, url, context, 1, now);
		if (!matches)
			continue;

		/* A removed cookie tells no SameSite it never had. */
		sign = "+";
		unset = "l";
		if (change->removed) {
			sign = "-";
			unset = "";
		}
		error = wb_buffer_printf(out, "%s\x1f", sign);
		if (error == 0)
			error = cookie_write(&change->cookie, unset, out);
	}

	/* Reports a buffer that could not grow. */
	if (error != 0)
		return error;

	/* Succeeded: the changes are written. */
	return 0;
}

/*
 * Keeps one change for the watches and wakes each of them.  The cookie's
 * strings become the jar's; a full ring drops its oldest change.
 */
static void
cookie_change_add(
	struct net_cookie_jar *jar,
	struct cookie *cookie,
	int removed)
{
	struct cookie_change *change;
	struct net_cookie_watch *watch;
	uint64_t serial;

	/* The place after the newest, the oldest's when the ring is full. */
	if (jar->change_count == COOKIE_CHANGES) {
		cookie_free(&jar->changes[jar->change_first].cookie);
		jar->change_first = (jar->change_first + 1U) % COOKIE_CHANGES;
		jar->change_count--;
	}
	change = &jar->changes[(jar->change_first + jar->change_count) % COOKIE_CHANGES];
	jar->change_count++;

	/* The change and its number. */
	serial = portable_atomic_load(&jar->serial, PORTABLE_RELAXED) + 1U;
	change->cookie = *cookie;
	change->serial = serial;
	change->removed = removed;
	portable_atomic_store(&jar->serial, serial, PORTABLE_RELEASE);

	/* Each watch hears of it. */
	for (watch = jar->watches; watch != NULL; watch = watch->next)
		watch->wake(watch->context);
}

/* Frees the kept changes. */
static void
cookie_changes_clear(
	struct net_cookie_jar *jar)
{
	size_t index;

	/* Each one's strings. */
	for (index = 0; index < jar->change_count; index++)
		cookie_free(&jar->changes[(jar->change_first + index) % COOKIE_CHANGES].cookie);
	jar->change_first = 0;
	jar->change_count = 0;
}

/* Copies a cookie with strings of its own.  0, or ENOMEM (nothing is left). */
static int
cookie_duplicate(
	const struct cookie *from,
	struct cookie *to)
{
	/* The plain fields, then the strings. */
	*to = *from;
	to->name = cookie_copy(from->name, strlen(from->name));
	to->value = cookie_copy(from->value, strlen(from->value));
	to->domain = cookie_copy(from->domain, strlen(from->domain));
	to->path = cookie_copy(from->path, strlen(from->path));
	if (to->name == NULL || to->value == NULL || to->domain == NULL || to->path == NULL) {
		cookie_free(to);
		return ENOMEM;
	}

	/* Succeeded: the copy is made. */
	return 0;
}

/* Tells whether a cookie set over another of its name, domain and path changes nothing a script could tell. */
static int
cookie_unchanged(
	const struct cookie *old,
	const struct cookie *cookie)
{
	int differs;

	/* The value. */
	differs = strcmp(old->value, cookie->value);
	if (differs != 0)
		return 0;

	/* The attributes. */
	if (old->secure != cookie->secure || old->http_only != cookie->http_only)
		return 0;
	if (old->same_site != cookie->same_site || old->expires != cookie->expires)
		return 0;

	/* Succeeded: it is the same. */
	return 1;
}

/* Orders cookies to be written by the length of their paths, the longest first (an insertion sort keeps equal ones in place). */
static void
cookie_order_by_path(
	struct cookie **chosen,
	size_t count)
{
	struct cookie *moving;
	size_t index;
	size_t place;
	size_t length;
	size_t before;

	/* Each cookie moves down past the shorter-pathed ones before it. */
	for (index = 1; index < count; index++) {
		moving = chosen[index];
		length = strlen(moving->path);
		place = index;
		while (place > 0) {
			before = strlen(chosen[place - 1U]->path);
			if (before >= length)
				break;
			chosen[place] = chosen[place - 1U];
			place--;
		}
		chosen[place] = moving;
	}
}

/* Tells whether a cookie's SameSite lets it go with a request (or a script) in a context (a NET_COOKIE_*). */
static int
cookie_sent(
	const struct cookie *cookie,
	int context,
	int64_t now)
{
	/* The same site carries every cookie. */
	if (context == NET_COOKIE_SAME_SITE)
		return 1;

	/* A top-level navigation from another site with a safe method: all but the Strict ones. */
	if (context == NET_COOKIE_LAX)
		return cookie->same_site != WB_STORAGE_COOKIE_SAME_SITE_STRICT;

	/* With an unsafe method: also the ones without SameSite that were set lately. */
	if (context == NET_COOKIE_LAX_UNSAFE && cookie->same_site == WB_STORAGE_COOKIE_SAME_SITE_UNSET)
		return now - cookie->created <= COOKIE_LAX_UNSAFE_AGE;

	/* Otherwise only the None ones. */
	return cookie->same_site == WB_STORAGE_COOKIE_SAME_SITE_NONE;
}

/* The partition of a Partitioned cookie that is set, or may be sent, in a context (a NET_COOKIE_*). */
static unsigned
cookie_partition(
	int context)
{
	/* A site inside another site's page, or asked by one. */
	if (context == NET_COOKIE_CROSS_SITE)
		return WB_STORAGE_COOKIE_PARTITION_EMBEDDED;

	/* The top-level site's own. */
	return WB_STORAGE_COOKIE_PARTITION_OWN;
}

/*
 * Works out how a request to a URL stands to the site of its cookies (a
 * NET_COOKIE_*), on each of its hops: of the same site when its URL is of
 * the site for cookies and of the site of the document that started it;
 * otherwise a top-level navigation is Lax (with GET or HEAD) or Lax with
 * an unsafe method, and anything else is cross-site.  No send, or one
 * without a site and an initiator, is of the same site.
 */
int
net_cookie_context(
	const struct net_url *url,
	const struct net_send *send)
{
	const char *method;
	int same;

	/* A request of the browser's own. */
	if (send == NULL)
		return NET_COOKIE_SAME_SITE;

	/* The site for cookies (none: the URL's own) and the initiator (none: the browser) must both be of the URL's site. */
	same = 1;
	if (send->cookie_site != NULL && !net_site_same(send->cookie_site, url))
		same = 0;
	if (same && send->cookie_initiator != NULL && !net_site_same(send->cookie_initiator, url))
		same = 0;
	if (same)
		return NET_COOKIE_SAME_SITE;

	/* A top-level navigation from another site. */
	if (send->cookie_top_level) {
		method = send->method;
		if (method == NULL || strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0)
			return NET_COOKIE_LAX;
		return NET_COOKIE_LAX_UNSAFE;
	}

	/* Anything else from another site. */
	return NET_COOKIE_CROSS_SITE;
}

/*
 * Appends the site of a URL as text, "scheme://host": the scheme with ws as
 * http and wss as https, and the registrable domain (an IP address, or a
 * host that is a public suffix, the host itself), without a port.  Two URLs
 * net_site_same finds of one site give the same text.  Returns 0, ENOENT for
 * a URL without a host, or ENOMEM.
 */
int
net_site_text(
	const struct net_url *url,
	struct wb_buffer *out)
{
	const char *scheme;
	const char *host;
	int error;

	/* A URL without a host is of no site. */
	if (url->scheme == NULL || url->host == NULL || url->host[0] == '\0')
		return ENOENT;

	/* The scheme a site is of. */
	scheme = cookie_site_scheme(url->scheme);
	error = wb_buffer_append_string(out, scheme);
	if (error != 0)
		return error;
	error = wb_buffer_append_string(out, "://");
	if (error != 0)
		return error;

	/* The host that stands for the site. */
	host = cookie_site_host(url->host);
	error = wb_buffer_append_string(out, host);
	if (error != 0)
		return error;

	/* Succeeded: the site's text is appended. */
	return 0;
}

/*
 * Tells whether a URL or an origin (text; "null" and anything else that
 * does not parse is opaque, of no site) is of the same site as a URL: the
 * same scheme (ws as http, wss as https) and the same registrable domain
 * (an IP address, or a host that is a public suffix, the same host).
 */
int
net_site_same(
	const char *text,
	const struct net_url *url)
{
	struct net_url other;
	const char *mine;
	const char *theirs;
	int address;
	int same;

	/* An opaque origin is of no site; so are URLs without a host. */
	memset(&other, 0, sizeof(other));
	if (net_url_parse(text, strlen(text), NULL, &other) != 0)
		return 0;
	same = 0;
	if (other.host == NULL || url->host == NULL || other.host[0] == '\0')
		goto done;

	/* The scheme. */
	if (strcmp(cookie_site_scheme(other.scheme), cookie_site_scheme(url->scheme)) != 0)
		goto done;

	/* An IP address is its own site. */
	address = cookie_site_address(url->host);
	if (address) {
		same = strcmp(other.host, url->host) == 0;
		goto done;
	}

	/* The registrable domains, or the hosts themselves when either is a public suffix. */
	mine = net_psl_registrable_domain(url->host);
	theirs = net_psl_registrable_domain(other.host);
	if (mine == NULL || theirs == NULL)
		same = strcmp(other.host, url->host) == 0;
	else
		same = strcmp(mine, theirs) == 0;

done:
	net_url_release(&other);
	return same;
}

/* The scheme a site is of: ws as http, wss as https, any other as it is. */
static const char *
cookie_site_scheme(
	const char *scheme)
{
	if (strcmp(scheme, "ws") == 0)
		return "http";
	if (strcmp(scheme, "wss") == 0)
		return "https";
	return scheme;
}

/* Tells whether a host is an IP address: its last character a digit, or in brackets. */
static int
cookie_site_address(
	const char *host)
{
	size_t length;

	/* An IPv6 address is written in brackets. */
	if (host[0] == '[')
		return 1;

	/* The name of an IPv4 address ends with a digit; no domain's top label does. */
	length = strlen(host);
	if (length != 0 && host[length - 1U] >= '0' && host[length - 1U] <= '9')
		return 1;

	/* A domain name. */
	return 0;
}

/* The host that stands for a host's site: its registrable domain, or itself for an IP address and a public suffix. */
static const char *
cookie_site_host(
	const char *host)
{
	const char *domain;
	int address;

	/* An IP address has no domain above it. */
	address = cookie_site_address(host);
	if (address)
		return host;

	/* A public suffix (and no domain at all) has no registrable domain. */
	domain = net_psl_registrable_domain(host);
	if (domain == NULL)
		return host;

	/* Succeeded: a pointer into the host. */
	return domain;
}

/* Reports the wall clock in milliseconds since 1970-01-01 00:00 UTC, the unit of the cookies' times. */
static int64_t
cookie_now(void)
{
	int64_t nanoseconds;

	/* The system's wall clock. */
	nanoseconds = wb_os_wall_ns();

	/* Succeeded: the time in milliseconds. */
	return nanoseconds / INT64_C(1000000);
}

/*
 * Reads a Max-Age value (RFC 6265 section 5.2.2): an optional '-' and
 * digits.  Reports 1 with the expiry it gives (now when it is zero or
 * less, so the cookie is over), or 0 for a value to ignore.
 */
static int
cookie_max_age(
	const char *value,
	size_t length,
	int64_t now,
	int64_t *expires)
{
	int64_t seconds;
	size_t index;
	int negative;

	/* An optional minus sign, then at least one digit. */
	index = 0;
	negative = 0;
	if (length > 0 && value[0] == '-') {
		negative = 1;
		index = 1;
	}
	if (index == length)
		return 0;

	/* The digits, saturating at the latest expiry kept. */
	seconds = 0;
	for (; index < length; index++) {
		if (value[index] < '0' || value[index] > '9')
			return 0;
		if (seconds < COOKIE_EXPIRY_MAX / COOKIE_SECOND)
			seconds = seconds * 10 + (value[index] - '0');
	}

	/* Zero or less ends the cookie now. */
	if (negative || seconds == 0) {
		*expires = now;
		return 1;
	}

	/* Succeeded: the expiry, no later than the latest kept. */
	*expires = COOKIE_EXPIRY_MAX;
	if (seconds < (COOKIE_EXPIRY_MAX - now) / COOKIE_SECOND)
		*expires = now + seconds * COOKIE_SECOND;
	return 1;
}

/*
 * Parses a cookie date (RFC 6265 section 5.1.1): the first time, day of
 * the month, month and year among its tokens, a year of two digits read
 * as 1970 to 2069.  Reports 1 with the time in milliseconds since 1970 UTC
 * (no later than COOKIE_EXPIRY_MAX), or 0 when it is not a date.
 */
int
net_cookie_date(
	const char *text,
	size_t length,
	int64_t *time)
{
	const char *token;
	size_t token_length;
	size_t index;
	int64_t days;
	int found_time;
	int found_day;
	int found_month;
	int found_year;
	int hour;
	int minute;
	int second;
	int day;
	int month;
	int year;
	int found;
	int delimiter;
	int days_in_month;

	/* Each token between delimiters, tried as the parts not found yet in the algorithm's order. */
	found_time = 0;
	found_day = 0;
	found_month = 0;
	found_year = 0;
	hour = 0;
	minute = 0;
	second = 0;
	day = 0;
	month = 0;
	year = 0;
	index = 0;
	while (index < length) {
		/* The delimiters before the token. */
		delimiter = cookie_date_delimiter((unsigned char)text[index]);
		if (delimiter) {
			index++;
			continue;
		}

		/* The token, up to the next delimiter. */
		token = text + index;
		token_length = 0;
		while (index < length) {
			delimiter = cookie_date_delimiter((unsigned char)text[index]);
			if (delimiter)
				break;
			index++;
			token_length++;
		}

		/* The first token of each kind counts: the time, the day of the month, the month, the year. */
		if (!found_time) {
			found = cookie_date_time(token, token_length, &hour, &minute, &second);
			if (found) {
				found_time = 1;
				continue;
			}
		}
		if (!found_day) {
			found = cookie_date_digits(token, token_length, 1, 2, &day);
			if (found) {
				found_day = 1;
				continue;
			}
		}
		if (!found_month) {
			found = cookie_date_month(token, token_length, &month);
			if (found) {
				found_month = 1;
				continue;
			}
		}
		if (!found_year) {
			found = cookie_date_digits(token, token_length, 2, 4, &year);
			if (found)
				found_year = 1;
		}
	}

	/* A date without all four parts is not one. */
	if (!found_time || !found_day || !found_month || !found_year)
		return 0;

	/* Two-digit years: 70 to 99 are 1970 to 1999, 0 to 69 are 2000 to 2069. */
	if (year >= 70 && year <= 99) {
		year += 1900;
	} else if (year >= 0 && year <= 69) {
		year += 2000;
	}

	/* The parts must be in range, and the day must exist in its month. */
	if (day < 1 || day > 31 || year < 1601 || hour > 23 || minute > 59 || second > 59)
		return 0;
	days_in_month = cookie_days_in_month(year, month);
	if (day > days_in_month)
		return 0;

	/* Succeeded: the time, no later than the latest kept. */
	days = cookie_days_from_civil(year, month, day);
	*time = days * COOKIE_DAY + ((int64_t)hour * 3600 + (int64_t)minute * 60 + second) * COOKIE_SECOND;
	if (*time > COOKIE_EXPIRY_MAX)
		*time = COOKIE_EXPIRY_MAX;
	return 1;
}

/* Tells whether a byte is a delimiter of a cookie date (%x09, %x20-2F, %x3B-40, %x5B-60, %x7B-7E). */
static int
cookie_date_delimiter(
	unsigned char c)
{
	/* The tab and the four ranges of ASCII. */
	if (c == 0x09)
		return 1;
	if (c >= 0x20 && c <= 0x2f)
		return 1;
	if (c >= 0x3b && c <= 0x40)
		return 1;
	if (c >= 0x5b && c <= 0x60)
		return 1;
	if (c >= 0x7b && c <= 0x7e)
		return 1;

	/* Anything else is part of a token. */
	return 0;
}

/*
 * Reads a time token: 1*2DIGIT ":" 1*2DIGIT ":" 1*2DIGIT, then nothing or
 * a non-digit and anything.  Reports 1 with its parts, or 0.
 */
static int
cookie_date_time(
	const char *token,
	size_t length,
	int *hour,
	int *minute,
	int *second)
{
	int parts[3];
	size_t index;
	size_t digits;
	int part;

	/* The three numbers, a colon after the first two. */
	index = 0;
	for (part = 0; part < 3; part++) {
		parts[part] = 0;
		digits = 0;
		while (index < length && digits < 2U && token[index] >= '0' && token[index] <= '9') {
			parts[part] = parts[part] * 10 + (token[index] - '0');
			index++;
			digits++;
		}

		/* A part without a digit. */
		if (digits == 0)
			return 0;

		/* The colon after the hour and the minute. */
		if (part < 2) {
			if (index == length || token[index] != ':')
				return 0;
			index++;
		}
	}

	/* What follows must not be a third digit. */
	if (index < length && token[index] >= '0' && token[index] <= '9')
		return 0;

	/* Succeeded: the time's parts. */
	*hour = parts[0];
	*minute = parts[1];
	*second = parts[2];
	return 1;
}

/*
 * Reads a token of least to most digits, then nothing or a non-digit and
 * anything (the day of the month, the year).  Reports 1 with the number,
 * or 0.
 */
static int
cookie_date_digits(
	const char *token,
	size_t length,
	size_t least,
	size_t most,
	int *number)
{
	size_t index;
	int value;

	/* The digits at the start. */
	value = 0;
	index = 0;
	while (index < length && index < most && token[index] >= '0' && token[index] <= '9') {
		value = value * 10 + (token[index] - '0');
		index++;
	}

	/* Too few, or one more digit than allowed. */
	if (index < least)
		return 0;
	if (index < length && token[index] >= '0' && token[index] <= '9')
		return 0;

	/* Succeeded: the number. */
	*number = value;
	return 1;
}

/* Reads a month token by its first three letters in any case; reports 1 with the month (1 to 12), or 0. */
static int
cookie_date_month(
	const char *token,
	size_t length,
	int *month)
{
	char letters[4];
	size_t index;
	int differs;
	int c;

	/* The first three letters in lower case. */
	if (length < 3U)
		return 0;
	for (index = 0; index < 3U; index++) {
		c = (unsigned char)token[index];
		if (c >= 'A' && c <= 'Z')
			c += 0x20;
		letters[index] = (char)c;
	}
	letters[3] = '\0';

	/* The month whose name starts with them. */
	for (index = 0; index < 12U; index++) {
		differs = strcmp(letters, cookie_months[index]);
		if (differs == 0) {
			*month = (int)index + 1;
			return 1;
		}
	}

	/* No month. */
	return 0;
}

/*
 * Reports the days from 1970-01-01 to a date of the proleptic Gregorian
 * calendar.
 *
 * Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
 * Date Algorithms" (2021-09-01), days_from_civil,
 * https://howardhinnant.github.io/date_algorithms.html, donated to the
 * public domain by its author.
 */
static int64_t
cookie_days_from_civil(
	int64_t year,
	int month,
	int day)
{
	int64_t era;
	int64_t year_of_era;
	int64_t day_of_year;
	int64_t day_of_era;

	/* The year counted from March, so that the leap day is the last of it, and its era of 400 years. */
	if (month <= 2)
		year--;
	era = year / 400;
	if (year < 0)
		era = (year - 399) / 400;
	year_of_era = year - era * 400;

	/* The day of that year (from March) and of the era. */
	if (month > 2) {
		day_of_year = (153 * (month - 3) + 2) / 5 + day - 1;
	} else {
		day_of_year = (153 * (month + 9) + 2) / 5 + day - 1;
	}
	day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;

	/* Succeeded: the days since 1970-01-01, which is 719468 days after 0000-03-01. */
	return era * 146097 + day_of_era - 719468;
}

/* Reports the number of days in a month (1 to 12) of a Gregorian year. */
static int
cookie_days_in_month(
	int year,
	int month)
{
	int leap;

	/* February of a leap year has one more. */
	leap = 0;
	if ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)
		leap = 1;
	if (month == 2 && leap)
		return 29;

	/* Succeeded: the month's days. */
	return cookie_month_days[month - 1];
}

/* Fills the record of a cookie (its strings borrowed). */
static void
cookie_record(
	const struct cookie *cookie,
	struct wb_storage_cookie *record)
{
	/* The strings. */
	memset(record, 0, sizeof(*record));
	record->name = cookie->name;
	record->name_length = strlen(cookie->name);
	record->value = cookie->value;
	record->value_length = strlen(cookie->value);
	record->domain = cookie->domain;
	record->domain_length = strlen(cookie->domain);
	record->path = cookie->path;
	record->path_length = strlen(cookie->path);

	/* The times. */
	record->expires = cookie->expires;
	record->created = cookie->created;
	record->used = cookie->used;

	/* The flags. */
	record->flags = cookie->same_site | cookie->partition;
	if (cookie->secure)
		record->flags |= WB_STORAGE_COOKIE_SECURE;
	if (cookie->http_only)
		record->flags |= WB_STORAGE_COOKIE_HTTP_ONLY;
	if (cookie->host_only)
		record->flags |= WB_STORAGE_COOKIE_HOST_ONLY;
}

/*
 * Gives a persistent cookie the key of its record: the first of its keys
 * (by collision number) that no other cookie of the jar holds.  A cookie
 * for which none is left, or whose key cannot be made, keeps no record
 * ("" key) and lives in memory only.
 */
static void
cookie_choose_key(
	struct net_cookie_jar *jar,
	struct cookie *cookie)
{
	struct wb_storage_cookie record;
	struct wb_buffer original;
	unsigned collision;
	int used;
	int error;

	/* The original key: the domain, the path and the name. */
	cookie->key[0] = '\0';
	cookie_record(cookie, &record);
	wb_buffer_init(&original);
	error = wb_storage_cookie_original_key(&record, &original);
	if (error != 0) {
		wb_buffer_release(&original);
		return;
	}

	/* Each collision number until a key is free. */
	for (collision = 0; collision < COOKIE_COLLISIONS; collision++) {
		error = wb_storage_key_text(original.data, original.length, collision, cookie->key);
		if (error != 0)
			break;
		used = cookie_key_used(jar, cookie->key);
		if (!used) {
			wb_buffer_release(&original);
			return;
		}
	}

	/* No key: the cookie is not saved. */
	wb_buffer_release(&original);
	cookie->key[0] = '\0';
}

/* Tells whether a cookie of the jar holds a record's key. */
static int
cookie_key_used(
	const struct net_cookie_jar *jar,
	const char *key)
{
	size_t index;
	int differs;

	/* Each cookie's key. */
	for (index = 0; index < jar->count; index++) {
		differs = strcmp(jar->cookies[index].key, key);
		if (differs == 0)
			return 1;
	}

	/* No cookie holds it. */
	return 0;
}

/*
 * Queues the write of a cookie's record under its key.  A record that
 * cannot be made or queued leaves the cookie in memory (it is written
 * again when it is set again); the queue keeps a backend's error for the
 * view to tell.  Returns 0 when queued, or an errno value on failure.
 */
static int
cookie_save(
	struct net_cookie_jar *jar,
	const struct cookie *cookie)
{
	struct wb_storage_cookie record;
	struct wb_buffer bytes;
	int error;

	/* The record's bytes. */
	cookie_record(cookie, &record);
	wb_buffer_init(&bytes);
	error = wb_storage_cookie_encode(&record, &bytes);

	/* Queued for the storage thread, which writes it behind. */
	if (error == 0)
		error = wb_storage_queue_write(jar->queue, BROWSER_STORAGE_COOKIES, cookie->key, bytes.data, bytes.length);
	wb_buffer_release(&bytes);

	/* Reports why the record could not be encoded or queued. */
	if (error != 0)
		return error;

	/* Succeeded: the record write is queued. */
	return 0;
}

/*
 * Remembers the key of a startup cookie record that could not be read,
 * up to COOKIE_MAX keys.  Out-of-memory skips remembering without failing.
 */
static void
cookie_unread_add(
	struct net_cookie_jar *jar,
	const char *key)
{
	char **grown;
	char *copy;
	size_t index;
	size_t capacity;

	/* Enforces the jar's cookie count cap on remembered unread keys. */
	if (jar->unread_count >= COOKIE_MAX)
		return;

	/* Ignores a key already remembered. */
	index = cookie_unread_index(jar, key);
	if (index != jar->unread_count)
		return;

	/* Grows the key pointer array when full; lack of memory skips remembering. */
	if (jar->unread_count == jar->unread_capacity) {
		capacity = 16U;
		if (jar->unread_capacity > 0)
			capacity = jar->unread_capacity * 2U;
		if (capacity > COOKIE_MAX)
			capacity = COOKIE_MAX;
		grown = realloc(jar->unread_keys, capacity * sizeof(*grown));
		if (grown == NULL)
			return;
		jar->unread_keys = grown;
		jar->unread_capacity = capacity;
	}

	/* Stores a copy of the key string; lack of memory skips remembering. */
	copy = cookie_copy(key, strlen(key));
	if (copy == NULL)
		return;
	jar->unread_keys[jar->unread_count] = copy;
	jar->unread_count++;
}

/* Reports where key is among the jar's remembered unread keys (unread_count when it is not there). */
static size_t
cookie_unread_index(
	const struct net_cookie_jar *jar,
	const char *key)
{
	size_t index;
	int differs;

	/* The first remembered key that is the same. */
	for (index = 0; index < jar->unread_count; index++) {
		differs = strcmp(jar->unread_keys[index], key);
		if (differs == 0)
			return index;
	}

	/* Key was not among the remembered unread records. */
	return jar->unread_count;
}

/* Forgets key from the jar's remembered unread keys, if present. */
static void
cookie_unread_take(
	struct net_cookie_jar *jar,
	const char *key)
{
	size_t index;

	/* Nothing to forget for a key that is not remembered. */
	index = cookie_unread_index(jar, key);
	if (index == jar->unread_count)
		return;

	/* The last entry takes the forgotten one's slot. */
	free(jar->unread_keys[index]);
	jar->unread_count--;
	if (index != jar->unread_count)
		jar->unread_keys[index] = jar->unread_keys[jar->unread_count];
}

/*
 * Computes the storage record key for cookie and, if that key was unreadable
 * at startup and is not held by a loaded cookie, queues its removal.  The
 * key is forgotten only when the removal is queued, so a refused removal is
 * asked again by a later call.
 */
static void
cookie_unread_remove_for(
	struct net_cookie_jar *jar,
	const struct cookie *cookie)
{
	struct wb_storage_cookie record;
	struct wb_buffer original;
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	unsigned collision;
	unsigned max_collisions;
	size_t index;
	int used;
	int error;

	/* Builds the cookie's original key (domain, path, name). */
	cookie_record(cookie, &record);
	wb_buffer_init(&original);
	error = wb_storage_cookie_original_key(&record, &original);
	if (error != 0) {
		wb_buffer_release(&original);
		return;
	}

	/* Short keys encode uniquely at collision 0; long hashed keys probe up to COOKIE_COLLISIONS. */
	max_collisions = COOKIE_COLLISIONS;
	if (original.length <= BROWSER_STORAGE_KEY_MAX / 2U)
		max_collisions = 1U;

	/* Removes the first matching remembered unread key not owned by a loaded cookie. */
	for (collision = 0; collision < max_collisions; collision++) {
		error = wb_storage_key_text(original.data, original.length, collision, key);
		if (error != 0)
			break;
		used = cookie_key_used(jar, key);
		if (used != 0)
			continue;
		index = cookie_unread_index(jar, key);
		if (index == jar->unread_count)
			continue;
		error = wb_storage_queue_remove(jar->queue, BROWSER_STORAGE_COOKIES, key);
		if (error == 0)
			cookie_unread_take(jar, key);
		break;
	}

	wb_buffer_release(&original);
}

/* Copies a text into a new string. */
static char *
cookie_copy(
	const char *text,
	size_t length)
{
	char *copy;

	/* The bytes and a terminator. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;
	if (length > 0)
		memcpy(copy, text, length);
	copy[length] = '\0';

	/* The copy. */
	return copy;
}

/* Frees a cookie's strings. */
static void
cookie_free(
	struct cookie *cookie)
{
	/* The four strings. */
	free(cookie->name);
	free(cookie->value);
	free(cookie->domain);
	free(cookie->path);
	memset(cookie, 0, sizeof(*cookie));
}

/*
 * Removes the jar's cookie at an index, the later ones moving down; with
 * forget, its record (when it has one) is removed from the storage too.
 */
static void
cookie_remove(
	struct net_cookie_jar *jar,
	size_t index,
	int forget)
{
	/* The record, queued for removal. */
	if (forget && jar->cookies[index].key[0] != '\0')
		(void)wb_storage_queue_remove(jar->queue, BROWSER_STORAGE_COOKIES, jar->cookies[index].key);

	/* The cookie's strings, then the gap closed. */
	cookie_free(&jar->cookies[index]);
	memmove(&jar->cookies[index], &jar->cookies[index + 1U], (jar->count - index - 1U) * sizeof(jar->cookies[0]));
	jar->count--;
}

/* Tells whether two cookies have the same name, domain, path and partition (one replaces the other). */
static int
cookie_same(
	const struct cookie *a,
	const struct cookie *b)
{
	int differs;

	/* The name, the domain, then the path. */
	differs = strcmp(a->name, b->name);
	if (differs != 0)
		return 0;
	differs = strcmp(a->domain, b->domain);
	if (differs != 0)
		return 0;
	differs = strcmp(a->path, b->path);
	if (differs != 0 || a->partition != b->partition)
		return 0;

	/* The same cookie. */
	return 1;
}

/* Tells whether a host domain-matches a domain: the same, or a subdomain of it (not an IP address). */
static int
cookie_domain_matches(
	const char *host,
	const char *domain)
{
	size_t host_length;
	size_t domain_length;
	int differs;

	/* The same string. */
	differs = strcmp(host, domain);
	if (differs == 0)
		return 1;

	/* A host that ends with a dot and the domain. */
	host_length = strlen(host);
	domain_length = strlen(domain);
	if (host_length <= domain_length || domain_length == 0)
		return 0;
	differs = strcmp(host + host_length - domain_length, domain);
	if (differs != 0)
		return 0;
	if (host[host_length - domain_length - 1U] != '.')
		return 0;

	/* An IP address has no subdomains. */
	if (host[0] == '[' || (host[host_length - 1U] >= '0' && host[host_length - 1U] <= '9'))
		return 0;
	return 1;
}

/* Tells whether a request path path-matches a cookie's path. */
static int
cookie_path_matches(
	const char *request_path,
	const char *path)
{
	size_t length;
	int differs;

	/* The same path. */
	if (request_path[0] == '\0')
		request_path = "/";
	differs = strcmp(request_path, path);
	if (differs == 0)
		return 1;

	/* A prefix that ends in a slash, or is followed by one. */
	length = strlen(path);
	differs = strncmp(request_path, path, length);
	if (differs != 0)
		return 0;
	if (length > 0 && path[length - 1U] == '/')
		return 1;
	if (request_path[length] == '/')
		return 1;
	return 0;
}

/* Writes the default path of a request path: its directory (up to the last slash), or "/". */
static void
cookie_default_path(
	const char *request_path,
	struct wb_buffer *out)
{
	const char *last;

	/* A path not starting with a slash, or with only the first slash, is "/". */
	last = strrchr(request_path, '/');
	if (request_path[0] != '/' || last == request_path) {
		wb_buffer_append_string(out, "/");
		return;
	}

	/* Up to the last slash. */
	wb_buffer_append(out, request_path, (size_t)(last - request_path));
}

/* Finds an attribute (name, and an optional =value) in one attribute's text; nonzero when it is that one. */
static int
cookie_attribute(
	const char *text,
	size_t length,
	const char *name,
	const char **value,
	size_t *value_length)
{
	size_t name_length;
	size_t index;
	size_t end;
	int c;

	/* The name in any case, then the end or =. */
	name_length = strlen(name);
	if (length < name_length)
		return 0;
	for (index = 0; index < name_length; index++) {
		c = (unsigned char)text[index];
		if (c >= 'A' && c <= 'Z')
			c += 0x20;
		if (c != (unsigned char)name[index])
			return 0;
	}

	/* Spaces, then the end or "=". */
	index = name_length;
	while (index < length && text[index] == ' ')
		index++;
	if (index < length && text[index] != '=')
		return 0;

	/* The value after =, without surrounding spaces. */
	*value = text + length;
	*value_length = 0;
	if (index < length) {
		index++;
		while (index < length && text[index] == ' ')
			index++;
		end = length;
		while (end > index && text[end - 1U] == ' ')
			end--;
		*value = text + index;
		*value_length = end - index;
	}

	/* One with too long a value is as if it was not there. */
	if (*value_length > COOKIE_ATTRIBUTE_MAX)
		return 0;

	/* The attribute. */
	return 1;
}

/* Folds a string's ASCII letters to lower case. */
static void
cookie_lower(
	char *text)
{
	/* Each byte. */
	for (; *text != '\0'; text++) {
		if (*text >= 'A' && *text <= 'Z')
			*text = (char)(*text + 0x20);
	}
}

/* Tells whether a URL is secure for cookies: https or wss, or http or ws to a loopback host (localhost, a name under it, 127.0.0.0/8 or [::1]). */
static int
cookie_secure_url(
	const struct net_url *url)
{
	const char *host;
	size_t length;

	/* The secure schemes. */
	if (strcmp(url->scheme, "https") == 0 || strcmp(url->scheme, "wss") == 0)
		return 1;
	host = url->host;
	if (host == NULL || (strcmp(url->scheme, "http") != 0 && strcmp(url->scheme, "ws") != 0))
		return 0;

	/* A loopback host (the URL parser writes an IPv4 address in dotted decimal and a host ending in a number is one). */
	length = strlen(host);
	if (strcmp(host, "localhost") == 0 || strcmp(host, "[::1]") == 0)
		return 1;
	if (length > 10U && strcmp(host + length - 10U, ".localhost") == 0)
		return 1;
	return strncmp(host, "127.", 4) == 0 && host[length - 1U] >= '0' && host[length - 1U] <= '9';
}

/* Tells whether a text starts with a prefix (given in lower case), ignoring the case of the text. */
static int
cookie_prefixed(
	const char *text,
	const char *prefix)
{
	int c;

	/* Each byte of the prefix; a short text differs at its end. */
	for (; *prefix != '\0'; prefix++, text++) {
		c = (unsigned char)*text;
		if (c >= 'A' && c <= 'Z')
			c += 0x20;
		if (c != (unsigned char)*prefix)
			return 0;
	}
	return 1;
}

/* Tells whether a cookie's text has a control byte (a tab aside): a line's end would end the Cookie header it is sent in. */
static int
cookie_has_control(
	const char *text,
	size_t length)
{
	size_t index;

	for (index = 0; index < length; index++) {
		if (((unsigned char)text[index] < 0x20U && text[index] != '\t') || text[index] == 0x7f)
			return 1;
	}
	return 0;
}

/* Tells whether the jar holds a Secure cookie of the cookie's name whose domain and path overlap its own. */
static int
cookie_shadows_secure(
	const struct net_cookie_jar *jar,
	const struct cookie *cookie)
{
	const struct cookie *old;
	size_t index;

	/* Each cookie of the jar. */
	for (index = 0; index < jar->count; index++) {
		old = &jar->cookies[index];
		if (!old->secure || strcmp(old->name, cookie->name) != 0)
			continue;
		if (!cookie_domain_matches(old->domain, cookie->domain) && !cookie_domain_matches(cookie->domain, old->domain))
			continue;
		if (cookie_path_matches(cookie->path, old->path))
			return 1;
	}
	return 0;
}

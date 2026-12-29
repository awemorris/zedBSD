/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Google Drive v3 remote adapter implementing root, paginated listing, delta
 * changes, metadata lookup, child search, emptiness check, ranged content
 * reads, storage quota queries, and the changes sent to the service: new
 * folders and files under ids taken from the service beforehand, resumable
 * uploads that continue after a cut, renames and moves, and moves into the
 * service's trash (gdrive.h).  Nothing here deletes a file for good.
 */

#include "userland/desktop/cloudsync/gdrive.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"

#define GDRIVE_COST_LIST		100U
#define GDRIVE_COST_GET			5U
#define GDRIVE_COST_CONTENT		200U
#define GDRIVE_COST_WRITE		50U

/* One piece of a resumable upload; a multiple of 256 KiB, as the service asks. */
#define GDRIVE_CHUNK			(8U * 1024U * 1024U)

/* How many ids are asked for at once. */
#define GDRIVE_ID_BATCH			100U

/* Bounds that keep one upload call from going round for ever. */
#define GDRIVE_SESSIONS_MAX		2U
#define GDRIVE_QUERIES_MAX		3U
#define GDRIVE_STUCK_MAX		3U

#define GDRIVE_INCOMPLETE_STREAK_MAX	3U
#define GDRIVE_INCOMPLETE_WAIT_MS	3600000LL
#define GDRIVE_CHILD_PAGES_MAX		10U

#define GDRIVE_FILE_FIELDS \
	"id,name,mimeType,parents,trashed,size,sha256Checksum," \
	"headRevisionId,createdTime,modifiedTime,webViewLink,ownedByMe," \
	"shortcutDetails,capabilities(canEdit,canTrash,canRename,canDownload)"

#define GDRIVE_FOLDER_MIME		"application/vnd.google-apps.folder"
#define GDRIVE_SHORTCUT_MIME		"application/vnd.google-apps.shortcut"
#define GDRIVE_APPS_MIME_PREFIX		"application/vnd.google-apps."

/*
 * Internal state for one Google Drive remote adapter instance.
 */
struct cl_gdrive {
	char *base;
	char **hosts;
	size_t host_count;
	int64_t (*now_mono)(void);
	pthread_mutex_t lock;
	unsigned incomplete_streak;
	int64_t incomplete_wait_until;
	char *upload_host;		/* host[:port] of base: where an upload's own URL may be when no hosts were given */
	char *ids[GDRIVE_ID_BATCH];	/* ids taken from the service and not used yet (lock) */
	size_t id_count;
};

/*
 * What an earlier try of one change left behind (the k/send record): the id a
 * new thing is made under, and the session that holds the bytes already sent.
 * The session is only continued when everything it was opened with still holds.
 */
struct gdrive_state {
	char *id;			/* NULL: none taken */
	char *url;			/* the session's own URL, a secret; NULL: none */
	char *version;			/* of the bytes the session takes */
	char *target;			/* what the session makes: a file id, or parent/name */
	uint64_t size;
	int64_t modified;
};

/*
 * One upload: the file that receives the bytes and, for a new file, what it is
 * called and where it goes.
 */
struct gdrive_target {
	const char *id;			/* the file's id at the service */
	const struct cl_edit *edit;	/* a new file; NULL: new bytes of an existing one */
	const struct cl_item *seen;	/* new bytes: what the file was before; NULL for a new file */
};

static char *gdrive_strdup(const char *src);
static void gdrive_free_hosts(char **hosts, size_t count);
static int gdrive_str_contains_ci(const char *haystack, const char *needle);
static int64_t gdrive_now_mono(const struct cl_gdrive *gd);
static int gdrive_url_encode(const char *src, char **out);
static int gdrive_file_url(const struct cl_gdrive *gd, const char *collection, const char *id, const char *query, const char *fields, char **out);
static int gdrive_query_escape(const char *src, char **out);
static int gdrive_build_url(const struct cl_gdrive *gd, const char *path_and_query, char **out);
static int gdrive_normalize_sha256(const char *raw, char out[67]);
static int gdrive_check_id_key(const char *id);
static unsigned gdrive_classify_common(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static unsigned gdrive_classify_read(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static int gdrive_is_unsafe_word(const char *word);
static void gdrive_call(const struct cl_gdrive *gd, struct ol_session *session, struct ol_http *http, struct ol_cancel *cancel, const char *method, const char *url, unsigned flags, unsigned cost, unsigned (*classify)(const struct ol_call *, const struct ol_reply *, const char *, unsigned), int64_t range_start, int64_t range_end, uint64_t output_max, struct ol_outcome *outcome);
static int gdrive_parse_file(struct mj_value *file_obj, char id_out[1025], struct cl_item *item_out, int *omit_out, int *trashed_out);
static int gdrive_encode_full_mark(const char *start_tok, const char *page_tok, char **out);
static int gdrive_encode_changes_mark(const char *changes_tok, char **out);
static int gdrive_decode_full_mark(const char *mark, char **start_out, char **page_out);
static int gdrive_decode_changes_mark(const char *mark, char **changes_out);
static void gdrive_page_clear(struct ol_page *page);
static int gdrive_fetch_start_token(const struct cl_gdrive *gd, struct cl_line *line, char **token_out, struct ol_outcome *outcome);
static void gdrive_record_incomplete(struct cl_gdrive *gd, struct ol_outcome *outcome);
static void gdrive_clear_incomplete(struct cl_gdrive *gd);
static void gdrive_page_full(struct cl_gdrive *gd, struct cl_line *line, const char *mark, struct ol_page *page, struct ol_outcome *outcome);
static void gdrive_page_changes(struct cl_gdrive *gd, struct cl_line *line, const char *mark, struct ol_page *page, struct ol_outcome *outcome);

static void gdrive_root(void *remote, struct cl_line *line, char id[1025], struct ol_outcome *outcome);
static void gdrive_page(void *remote, struct cl_line *line, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void gdrive_item(void *remote, struct cl_line *line, const char *id, struct cl_item *item, struct ol_outcome *outcome);
static void gdrive_child(void *remote, struct cl_line *line, const char *parent, const char *name, char id[1025], struct cl_item *item, struct ol_outcome *outcome);
static void gdrive_empty(void *remote, struct cl_line *line, const char *id, int *empty, struct ol_outcome *outcome);
static void gdrive_read(void *remote, struct cl_line *line, const char *id, const struct cl_item *item, uint64_t offset, uint64_t length, int (*sink)(void *context, uint64_t offset, const void *bytes, size_t length), void *context, struct ol_outcome *outcome);
static void gdrive_space(void *remote, struct cl_line *line, uint64_t *total, uint64_t *left, struct ol_outcome *outcome);
static void gdrive_make(void *remote, struct cl_line *line, const struct cl_edit *edit, struct cl_send *send, char id[1025], struct cl_item *item, struct ol_outcome *outcome);
static void gdrive_content(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, struct cl_send *send, struct cl_item *item, struct ol_outcome *outcome);
static void gdrive_change(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, const struct cl_edit *edit, struct cl_item *item, struct ol_outcome *outcome);
static void gdrive_bin(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, struct ol_outcome *outcome);
static void gdrive_set_outcome(struct ol_outcome *outcome, unsigned kind, const char *word);
static void gdrive_write_words(struct ol_outcome *outcome);
static unsigned gdrive_classify_upload(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static void gdrive_send_request(const struct cl_gdrive *gd, struct cl_line *line, const char *method, const char *url, const char *body, size_t body_length, const struct ol_header *headers, size_t header_count, int source, uint64_t offset, uint64_t length, unsigned flags, unsigned (*classify)(const struct ol_call *, const struct ol_reply *, const char *, unsigned), struct ol_outcome *outcome);
static int gdrive_format_time(int64_t seconds, char out[80]);
static int gdrive_add_text(struct mj_value *object, const char *key, const char *text);
static int gdrive_body(const char *id, const char *name, const char *parent, const char *mime, int64_t modified, int trashed, char **out, size_t *length);
static int gdrive_url_allowed(const struct cl_gdrive *gd, const char *url);
static int gdrive_state_load(const struct cl_send *send, struct gdrive_state *state);
static int gdrive_state_save(const struct cl_send *send, const struct gdrive_state *state);
static void gdrive_state_clear(struct gdrive_state *state);
static void gdrive_state_drop_session(struct gdrive_state *state);
static int gdrive_take_id(struct cl_gdrive *gd, struct cl_line *line, char **id_out, struct ol_outcome *outcome);
static int gdrive_folder_gone(const struct cl_gdrive *gd, struct cl_line *line, const char *id, int *gone, struct ol_outcome *outcome);
static int gdrive_matches(const struct cl_item *item, int folder, const char *version, uint64_t size);
static int gdrive_other_bytes(const struct cl_item *item, const char *version);
static void gdrive_finish(struct cl_gdrive *gd, struct cl_line *line, const char *id, int folder, uint64_t size, struct cl_item *item, struct ol_outcome *outcome);
static void gdrive_made_before(struct cl_gdrive *gd, struct cl_line *line, const char *id, const struct cl_edit *edit, const struct cl_send *send, struct cl_item *item, struct ol_outcome *outcome);
static int gdrive_session_lost(struct cl_gdrive *gd, struct cl_line *line, const struct gdrive_target *target, const struct cl_send *send, struct cl_item *item, struct ol_outcome *outcome);
static void gdrive_session_start(const struct cl_gdrive *gd, struct cl_line *line, const struct gdrive_target *target, const struct cl_send *send, struct gdrive_state *state, struct ol_outcome *outcome);
static void gdrive_session_put(const struct cl_gdrive *gd, struct cl_line *line, const struct cl_send *send, const char *url, uint64_t from, uint64_t end, int query, struct ol_outcome *outcome);
static int gdrive_range_next(const char *range, uint64_t *next);
static void gdrive_upload(struct cl_gdrive *gd, struct cl_line *line, const struct gdrive_target *target, const struct cl_send *send, struct gdrive_state *state, struct cl_item *item, struct ol_outcome *outcome);

/*
 * Static remote vtable for Google Drive.
 */
static const struct cl_remote gdrive_vtable = {
	"Google Drive",
	CL_NAMES_ANY,
	's',
	0,
	gdrive_root,
	gdrive_page,
	gdrive_item,
	gdrive_child,
	gdrive_empty,
	gdrive_read,
	gdrive_make,
	gdrive_content,
	gdrive_change,
	gdrive_bin,
	gdrive_space
};

/*
 * Allocates and initializes a Google Drive remote adapter instance.
 */
int
cl_gdrive_open(
	const struct cl_gdrive_options *options,
	struct cl_gdrive **gdrive_out)
{
	struct cl_gdrive *gd;
	const char *base_src;
	const char *host;
	size_t base_len;
	size_t host_len;
	size_t i;
	int error;

	/* Validates output pointer before allocating state. */
	if (gdrive_out == NULL)
		return EINVAL;
	*gdrive_out = NULL;

	/* Allocates zero-initialized adapter state. */
	gd = calloc(1U, sizeof(*gd));
	if (gd == NULL)
		return ENOMEM;

	/* Stores normalized base URL without trailing slash. */
	base_src = CL_GDRIVE_BASE;
	if (options != NULL && options->base != NULL && options->base[0] != '\0')
		base_src = options->base;
	base_len = strlen(base_src);
	while (base_len > 0U && base_src[base_len - 1U] == '/')
		base_len--;
	gd->base = malloc(base_len + 1U);
	if (gd->base == NULL) {
		free(gd);
		return ENOMEM;
	}
	if (base_len > 0U)
		memcpy(gd->base, base_src, base_len);
	gd->base[base_len] = '\0';

	/* Keeps the base's host[:port] for judging an upload's own URL. */
	host = strstr(gd->base, "://");
	host = host != NULL ? host + 3 : gd->base;
	host_len = strcspn(host, "/");
	gd->upload_host = malloc(host_len + 1U);
	if (gd->upload_host == NULL) {
		cl_gdrive_close(gd);
		return ENOMEM;
	}
	memcpy(gd->upload_host, host, host_len);
	gd->upload_host[host_len] = '\0';

	/* Copies optional host allowlist overrides. */
	if (options != NULL && options->hosts != NULL && options->host_count > 0U) {
		gd->hosts = calloc(options->host_count, sizeof(*gd->hosts));
		if (gd->hosts == NULL) {
			cl_gdrive_close(gd);
			return ENOMEM;
		}
		gd->host_count = options->host_count;
		for (i = 0U; i < gd->host_count; i++) {
			if (options->hosts[i] == NULL)
				continue;
			gd->hosts[i] = gdrive_strdup(options->hosts[i]);
			if (gd->hosts[i] == NULL) {
				cl_gdrive_close(gd);
				return ENOMEM;
			}
		}
	}

	if (options != NULL)
		gd->now_mono = options->now_mono;

	/* Initializes the mutex protecting incomplete-search backoff state. */
	error = pthread_mutex_init(&gd->lock, NULL);
	if (error != 0) {
		cl_gdrive_close(gd);
		return error;
	}

	*gdrive_out = gd;

	/* Succeeded: caller owns *gdrive_out. */
	return 0;
}

/*
 * Releases all resources owned by gdrive.
 */
void
cl_gdrive_close(
	struct cl_gdrive *gdrive)
{
	size_t i;

	/* Accepts NULL safely. */
	if (gdrive == NULL)
		return;

	/* Releases synchronization state and owned strings. */
	(void)pthread_mutex_destroy(&gdrive->lock);
	gdrive_free_hosts(gdrive->hosts, gdrive->host_count);
	for (i = 0U; i < gdrive->id_count; i++)
		free(gdrive->ids[i]);
	free(gdrive->upload_host);
	free(gdrive->base);
	free(gdrive);
}

/*
 * Returns the static cl_remote function table for Google Drive.
 */
const struct cl_remote *
cl_gdrive_remote(
	const struct cl_gdrive *gdrive)
{
	(void)gdrive;

	/* Returns the shared Google Drive vtable. */
	return &gdrive_vtable;
}

/* Duplicates a NUL-terminated string using standard malloc. */
static char *
gdrive_strdup(
	const char *src)
{
	size_t len;
	char *copy;

	len = strlen(src);
	copy = malloc(len + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, src, len + 1U);
	return copy;
}

/* Frees a duplicated host allowlist array. */
static void
gdrive_free_hosts(
	char **hosts,
	size_t count)
{
	size_t i;

	if (hosts == NULL)
		return;
	for (i = 0U; i < count; i++)
		free(hosts[i]);
	free(hosts);
}

/* Case-insensitive ASCII substring match. */
static int
gdrive_str_contains_ci(
	const char *haystack,
	const char *needle)
{
	size_t hlen;
	size_t nlen;
	size_t i;

	if (haystack == NULL || needle == NULL)
		return 0;
	nlen = strlen(needle);
	if (nlen == 0U)
		return 1;
	hlen = strlen(haystack);
	if (nlen > hlen)
		return 0;
	for (i = 0U; i <= hlen - nlen; i++) {
		if (strncasecmp(haystack + i, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

/* Returns monotonic milliseconds from the configured clock or ol_clock_ms. */
static int64_t
gdrive_now_mono(
	const struct cl_gdrive *gd)
{
	if (gd != NULL && gd->now_mono != NULL)
		return gd->now_mono();
	return ol_clock_ms();
}

/* Percent-encodes src for safe inclusion in a URL path segment or query value. */
static int
gdrive_url_encode(
	const char *src,
	char **out)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t len;
	size_t pos;
	size_t i;
	char *buf;
	unsigned char ch;

	*out = NULL;
	if (src == NULL)
		return EINVAL;

	len = strlen(src);
	if (len > (SIZE_MAX - 1U) / 3U)
		return EOVERFLOW;
	buf = malloc(len * 3U + 1U);
	if (buf == NULL)
		return ENOMEM;

	pos = 0U;
	for (i = 0U; i < len; i++) {
		ch = (unsigned char)src[i];
		if ((ch >= 'A' && ch <= 'Z') ||
		    (ch >= 'a' && ch <= 'z') ||
		    (ch >= '0' && ch <= '9') ||
		    ch == '-' || ch == '_' || ch == '.' || ch == '~') {
			buf[pos++] = (char)ch;
		} else {
			buf[pos++] = '%';
			buf[pos++] = hex[(ch >> 4) & 0x0fU];
			buf[pos++] = hex[ch & 0x0fU];
		}
	}
	buf[pos] = '\0';
	*out = buf;
	return 0;
}

/* Escapes backslashes and single quotes for Google Drive q single-quoted strings. */
static int
gdrive_query_escape(
	const char *src,
	char **out)
{
	size_t len;
	size_t pos;
	size_t i;
	char *buf;

	*out = NULL;
	if (src == NULL)
		return EINVAL;

	len = strlen(src);
	if (len > (SIZE_MAX - 1U) / 2U)
		return EOVERFLOW;
	buf = malloc(len * 2U + 1U);
	if (buf == NULL)
		return ENOMEM;

	pos = 0U;
	for (i = 0U; i < len; i++) {
		if (src[i] == '\\' || src[i] == '\'')
			buf[pos++] = '\\';
		buf[pos++] = src[i];
	}
	buf[pos] = '\0';
	*out = buf;
	return 0;
}

/* Concatenates gd->base with path_and_query into a newly allocated URL string. */
static int
gdrive_build_url(
	const struct cl_gdrive *gd,
	const char *path_and_query,
	char **out)
{
	size_t blen;
	size_t plen;
	char *buf;

	*out = NULL;
	if (gd == NULL || gd->base == NULL || path_and_query == NULL)
		return EINVAL;
	blen = strlen(gd->base);
	plen = strlen(path_and_query);
	buf = malloc(blen + plen + 1U);
	if (buf == NULL)
		return ENOMEM;
	memcpy(buf, gd->base, blen);
	memcpy(buf + blen, path_and_query, plen + 1U);
	*out = buf;
	return 0;
}

/* Normalizes a 64-character SHA-256 digest string into "s:<lowercase hex>". */
static int
gdrive_normalize_sha256(
	const char *raw,
	char out[67])
{
	size_t i;
	unsigned char ch;

	if (raw == NULL || raw[0] == '\0')
		return EINVAL;

	out[0] = 's';
	out[1] = ':';
	for (i = 0U; i < 64U; i++) {
		ch = (unsigned char)raw[i];
		if (ch >= '0' && ch <= '9') {
			out[2U + i] = (char)ch;
		} else if (ch >= 'a' && ch <= 'f') {
			out[2U + i] = (char)ch;
		} else if (ch >= 'A' && ch <= 'F') {
			out[2U + i] = (char)(ch - 'A' + 'a');
		} else {
			return EINVAL;
		}
	}
	if (raw[64] != '\0')
		return EINVAL;
	out[66] = '\0';
	return 0;
}

/* Checks that id fits inside the database i/drive/<id> key cap. */
static int
gdrive_check_id_key(
	const char *id)
{
	char key[OL_DB_KEY_MAX + 1U];

	return ol_key(key, sizeof(key), "drive", id);
}

/* Maps Google Drive HTTP status and error reason words to ol_kind. */
static unsigned
gdrive_classify_common(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	/* Mark-bearing pagination treats 400, 404, and 410 as expired mark state. */
	if (call != NULL && (call->flags & OL_CALL_MARK) != 0U) {
		if (reply->status == 400 || reply->status == 404 || reply->status == 410)
			return OL_MARK_GONE;
	}

	if (reply->status == 429)
		return OL_WAIT;

	/* Maps documented Google Drive 403 reason words without halting the account on rate or item errors. */
	if (reply->status == 403) {
		if (word != NULL && word[0] != '\0') {
			if (strcasecmp(word, "rateLimitExceeded") == 0 ||
			    strcasecmp(word, "userRateLimitExceeded") == 0 ||
			    strcasecmp(word, "sharingRateLimitExceeded") == 0 ||
			    strcasecmp(word, "dailyLimitExceeded") == 0)
				return OL_WAIT;
			if (strcasecmp(word, "storageQuotaExceeded") == 0 ||
			    strcasecmp(word, "activeItemCreationLimitExceeded") == 0 ||
			    strcasecmp(word, "quotaExceeded") == 0)
				return OL_FULL;
			if (strcasecmp(word, "insufficientFilePermissions") == 0 ||
			    strcasecmp(word, "numChildrenInNonRootLimitExceeded") == 0 ||
			    strcasecmp(word, "myDriveHierarchyDepthLimitExceeded") == 0 ||
			    strcasecmp(word, "fileNotDownloadable") == 0 ||
			    strcasecmp(word, "cannotDownloadAbusiveFile") == 0 ||
			    strcasecmp(word, "cannotDownloadFile") == 0 ||
			    strcasecmp(word, "downloadRestrictedForRevision") == 0 ||
			    strcasecmp(word, "fileNotExportable") == 0)
				return OL_REFUSED;
			if (strcasecmp(word, "domainPolicy") == 0 ||
			    strcasecmp(word, "appNotAuthorizedToFile") == 0)
				return OL_DENIED;
		}
		return OL_DENIED;
	}

	return kind;
}

/* Adjusts 403 classification during content downloads so unsafe files do not halt the account. */
static unsigned
gdrive_classify_read(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	unsigned mapped;

	mapped = gdrive_classify_common(call, reply, word, kind);
	if (reply->status == 403 && mapped == OL_DENIED) {
		if (word == NULL ||
		    (strcasecmp(word, "domainPolicy") != 0 &&
		     strcasecmp(word, "appNotAuthorizedToFile") != 0)) {
			return OL_REFUSED;
		}
	}
	return mapped;
}

/* Reports 1 when a 403 error word indicates a non-downloadable or abusive file. */
static int
gdrive_is_unsafe_word(
	const char *word)
{
	if (word == NULL || word[0] == '\0')
		return 1;
	if (strcasecmp(word, "fileNotDownloadable") == 0 ||
	    strcasecmp(word, "cannotDownloadAbusiveFile") == 0 ||
	    strcasecmp(word, "cannotDownloadFile") == 0 ||
	    strcasecmp(word, "downloadRestrictedForRevision") == 0 ||
	    strcasecmp(word, "fileNotExportable") == 0)
		return 1;
	if (gdrive_str_contains_ci(word, "abuse") != 0 ||
	    gdrive_str_contains_ci(word, "malware") != 0)
		return 1;
	if (strcasecmp(word, "insufficientFilePermissions") == 0 ||
	    strcasecmp(word, "domainPolicy") == 0 ||
	    strcasecmp(word, "appNotAuthorizedToFile") == 0)
		return 0;
	return 1;
}

/* Executes one Google Drive HTTPS call through ol_session_call. */
static void
gdrive_call(
	const struct cl_gdrive *gd,
	struct ol_session *session,
	struct ol_http *http,
	struct ol_cancel *cancel,
	const char *method,
	const char *url,
	unsigned flags,
	unsigned cost,
	unsigned (*classify)(const struct ol_call *, const struct ol_reply *, const char *, unsigned),
	int64_t range_start,
	int64_t range_end,
	uint64_t output_max,
	struct ol_outcome *outcome)
{
	struct ol_call call;

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = method;
	call.request.url = url;
	call.request.hosts = (const char *const *)gd->hosts;
	call.request.host_count = gd->host_count;
	call.request.range_start = range_start;
	call.request.range_end = range_end;
	call.request.output_max = output_max;
	call.request.cancel = cancel;
	call.flags = flags;
	call.cost = cost;
	call.classify = classify != NULL ? classify : gdrive_classify_common;

	ol_session_call(session, http, &call, outcome);
}

/*
 * Converts one Drive File JSON object into a validated cl_item.
 *
 * Sets *omit_out = 1 when the item has no parents (shared-with-me entry not
 * placed in My Drive) and should be hidden without counting as skipped.
 * Sets *trashed_out = 1 when trashed is true.
 * Returns 0 on success (or omit/trashed), or EINVAL/ENOMEM on malformed/oversized data.
 */
static int
gdrive_parse_file(
	struct mj_value *file_obj,
	char id_out[1025],
	struct cl_item *item_out,
	int *omit_out,
	int *trashed_out)
{
	const char *id;
	const char *name;
	const char *mime;
	const char *sha256;
	const char *head_rev;
	const char *web_link;
	const char *time_str;
	struct mj_value *parents;
	struct mj_value *first_parent;
	struct mj_value *caps;
	struct cl_item item;
	int trashed;
	int owned_by_me;
	int has_owned;
	int can_edit;
	int has_can_edit;
	int can_download;
	int has_can_download;
	int unsafe_flag;
	int has_size;
	int64_t size_val;
	int64_t sec;
	int nsec;
	char sha_ver[67];
	int error;

	*omit_out = 0;
	*trashed_out = 0;
	id_out[0] = '\0';
	memset(&item, 0, sizeof(item));

	if (file_obj == NULL || file_obj->type != MJ_OBJECT)
		return EINVAL;

	/* Validates required id and checks database key size cap. */
	id = ol_json_text(file_obj, "id");
	if (id == NULL || id[0] == '\0' || strlen(id) > CL_ID_MAX)
		return EINVAL;
	if (gdrive_check_id_key(id) != 0)
		return EINVAL;

	/* Reports trashed items immediately so callers treat them as gone. */
	trashed = 0;
	if (mj_get(file_obj, "trashed") != NULL) {
		if (ol_json_boolean(file_obj, "trashed", &trashed) != 0)
			return EINVAL;
		if (trashed != 0) {
			(void)snprintf(id_out, 1025U, "%s", id);
			*trashed_out = 1;
			return 0;
		}
	}

	/* Omits items without parents (items shared with user outside My Drive). */
	parents = mj_get(file_obj, "parents");
	if (parents == NULL ||
	    (parents->type == MJ_LITERAL && parents->text != NULL &&
	     strcmp(parents->text, "null") == 0)) {
		*omit_out = 1;
		return 0;
	}
	if (parents->type != MJ_ARRAY)
		return EINVAL;
	first_parent = parents->child;
	if (first_parent == NULL) {
		*omit_out = 1;
		return 0;
	}
	if (first_parent->type != MJ_STRING ||
	    first_parent->text == NULL ||
	    first_parent->text[0] == '\0' ||
	    strlen(first_parent->text) > CL_ID_MAX)
		return EINVAL;

	/* Validates required non-empty name within CL_NAME_MAX. */
	name = ol_json_text(file_obj, "name");
	if (name == NULL || name[0] == '\0' || strlen(name) > CL_NAME_MAX)
		return EINVAL;

	/* Validates optional size field (Drive encodes int64 sizes as strings). */
	has_size = 0;
	size_val = 0;
	if (mj_get(file_obj, "size") != NULL) {
		error = ol_json_integer(file_obj, "size", &size_val);
		if (error != 0 || size_val < 0)
			return EINVAL;
		has_size = 1;
	}

	/* Classifies kind and version per Google Drive item conversion rules. */
	mime = ol_json_text(file_obj, "mimeType");
	sha256 = ol_json_text(file_obj, "sha256Checksum");
	head_rev = ol_json_text(file_obj, "headRevisionId");

	if (mime != NULL && strcmp(mime, GDRIVE_FOLDER_MIME) == 0) {
		item.kind = CL_FOLDER;
		item.size = 0ULL;
	} else if (sha256 != NULL && sha256[0] != '\0') {
		if (gdrive_normalize_sha256(sha256, sha_ver) != 0)
			return EINVAL;
		item.kind = CL_FILE;
		item.size = (uint64_t)size_val;
		item.version = gdrive_strdup(sha_ver);
		if (item.version == NULL) {
			cl_item_clear(&item);
			return ENOMEM;
		}
	} else if (has_size != 0 && head_rev != NULL && head_rev[0] != '\0') {
		size_t rev_len;

		rev_len = strlen(head_rev);
		if (2U + rev_len > CL_VERSION_MAX) {
			cl_item_clear(&item);
			return EINVAL;
		}
		item.kind = CL_FILE;
		item.size = (uint64_t)size_val;
		item.version = malloc(2U + rev_len + 1U);
		if (item.version == NULL) {
			cl_item_clear(&item);
			return ENOMEM;
		}
		item.version[0] = 'r';
		item.version[1] = ':';
		memcpy(item.version + 2U, head_rev, rev_len + 1U);
	} else if (mime != NULL && strcmp(mime, GDRIVE_SHORTCUT_MIME) == 0) {
		item.kind = CL_SHORTCUT;
		item.size = 0ULL;
	} else if (mime != NULL &&
		   strncmp(mime, GDRIVE_APPS_MIME_PREFIX, strlen(GDRIVE_APPS_MIME_PREFIX)) == 0) {
		item.kind = CL_DOCUMENT;
		item.size = 0ULL;
	} else {
		item.kind = CL_DOCUMENT;
		item.size = 0ULL;
	}

	/* Duplicates parent and name strings. */
	item.parent = gdrive_strdup(first_parent->text);
	item.name = gdrive_strdup(name);
	if (item.parent == NULL || item.name == NULL) {
		cl_item_clear(&item);
		return ENOMEM;
	}

	/* Extracts optional webViewLink URL. */
	web_link = ol_json_text(file_obj, "webViewLink");
	if (web_link != NULL && web_link[0] != '\0' && strlen(web_link) <= CL_URL_MAX) {
		item.url = gdrive_strdup(web_link);
		if (item.url == NULL) {
			cl_item_clear(&item);
			return ENOMEM;
		}
	}

	/* Extracts RFC 3339 created and modified timestamps when present. */
	time_str = ol_json_text(file_obj, "createdTime");
	if (time_str != NULL && time_str[0] != '\0') {
		sec = 0;
		nsec = 0;
		if (ol_json_time(time_str, &sec, &nsec) == 0)
			item.created = sec;
	}
	time_str = ol_json_text(file_obj, "modifiedTime");
	if (time_str != NULL && time_str[0] != '\0') {
		sec = 0;
		nsec = 0;
		if (ol_json_time(time_str, &sec, &nsec) == 0)
			item.modified = sec;
	}

	/* Computes read_only and unsafe from ownership and capabilities. */
	owned_by_me = 1;
	has_owned = 0;
	if (mj_get(file_obj, "ownedByMe") != NULL) {
		if (ol_json_boolean(file_obj, "ownedByMe", &owned_by_me) == 0)
			has_owned = 1;
	}
	can_edit = 1;
	has_can_edit = 0;
	can_download = 1;
	has_can_download = 0;
	caps = ol_json_object(file_obj, "capabilities");
	if (caps != NULL) {
		if (mj_get(caps, "canEdit") != NULL &&
		    ol_json_boolean(caps, "canEdit", &can_edit) == 0)
			has_can_edit = 1;
		if (mj_get(caps, "canDownload") != NULL &&
		    ol_json_boolean(caps, "canDownload", &can_download) == 0)
			has_can_download = 1;
	}
	if ((has_can_edit != 0 && can_edit == 0) ||
	    (has_owned != 0 && owned_by_me == 0 && has_can_edit == 0))
		item.read_only = 1;

	unsafe_flag = 0;
	if (item.kind == (unsigned)CL_FILE && has_can_download != 0 && can_download == 0)
		unsafe_flag = 1;
	if (mj_get(file_obj, "abusive") != NULL) {
		int bval;

		bval = 0;
		if (ol_json_boolean(file_obj, "abusive", &bval) == 0 && bval != 0)
			unsafe_flag = 1;
	}
	if (mj_get(file_obj, "malware") != NULL) {
		int bval;

		bval = 0;
		if (ol_json_boolean(file_obj, "malware", &bval) == 0 && bval != 0)
			unsafe_flag = 1;
	}
	item.unsafe = unsafe_flag;

	(void)snprintf(id_out, 1025U, "%s", id);
	*item_out = item;
	return 0;
}

/* Encodes a full-listing mark JSON string {"start":"...","page":"..."}. */
static int
gdrive_encode_full_mark(
	const char *start_tok,
	const char *page_tok,
	char **out)
{
	struct mj_value *obj;
	size_t len;
	int error;

	*out = NULL;
	obj = mj_new(MJ_OBJECT);
	if (obj == NULL)
		return ENOMEM;
	error = ol_json_set_text(obj, "start", start_tok);
	if (error == 0 && page_tok != NULL && page_tok[0] != '\0')
		error = ol_json_set_text(obj, "page", page_tok);
	if (error == 0)
		error = ol_json_write(obj, out, &len);
	mj_free(obj);
	return error;
}

/* Encodes an incremental changes mark JSON string {"changes":"..."}. */
static int
gdrive_encode_changes_mark(
	const char *changes_tok,
	char **out)
{
	struct mj_value *obj;
	size_t len;
	int error;

	*out = NULL;
	obj = mj_new(MJ_OBJECT);
	if (obj == NULL)
		return ENOMEM;
	error = ol_json_set_text(obj, "changes", changes_tok);
	if (error == 0)
		error = ol_json_write(obj, out, &len);
	mj_free(obj);
	return error;
}

/* Decodes {"start","page"} from a full-listing continuation mark. */
static int
gdrive_decode_full_mark(
	const char *mark,
	char **start_out,
	char **page_out)
{
	struct mj_value *root;
	const char *s;
	const char *p;

	*start_out = NULL;
	*page_out = NULL;
	if (mark == NULL || mark[0] == '\0')
		return EINVAL;
	root = NULL;
	if (ol_json_parse(mark, strlen(mark), &root) != 0)
		return EINVAL;
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		return EINVAL;
	}
	s = ol_json_text(root, "start");
	if (s == NULL || s[0] == '\0') {
		mj_free(root);
		return EINVAL;
	}
	*start_out = gdrive_strdup(s);
	if (*start_out == NULL) {
		mj_free(root);
		return ENOMEM;
	}
	p = ol_json_text(root, "page");
	if (p != NULL && p[0] != '\0') {
		*page_out = gdrive_strdup(p);
		if (*page_out == NULL) {
			free(*start_out);
			*start_out = NULL;
			mj_free(root);
			return ENOMEM;
		}
	}
	mj_free(root);
	return 0;
}

/* Decodes {"changes"} from an incremental sync mark. */
static int
gdrive_decode_changes_mark(
	const char *mark,
	char **changes_out)
{
	struct mj_value *root;
	const char *c;

	*changes_out = NULL;
	if (mark == NULL || mark[0] == '\0')
		return EINVAL;
	root = NULL;
	if (ol_json_parse(mark, strlen(mark), &root) != 0)
		return EINVAL;
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		return EINVAL;
	}
	c = ol_json_text(root, "changes");
	if (c == NULL || c[0] == '\0') {
		mj_free(root);
		return EINVAL;
	}
	*changes_out = gdrive_strdup(c);
	mj_free(root);
	if (*changes_out == NULL)
		return ENOMEM;
	return 0;
}

/* Frees any partially populated items and marks in page. */
static void
gdrive_page_clear(
	struct ol_page *page)
{
	size_t i;

	if (page == NULL)
		return;
	for (i = 0U; i < page->count; i++) {
		free(page->items[i].id);
		free(page->items[i].value);
	}
	free(page->items);
	free(page->next);
	free(page->done);
	if (page->extra != NULL)
		ol_batch_free(page->extra);
	memset(page, 0, sizeof(*page));
}

/* Fetches the initial changes startPageToken before full file listing starts. */
static int
gdrive_fetch_start_token(
	const struct cl_gdrive *gd,
	struct cl_line *line,
	char **token_out,
	struct ol_outcome *outcome)
{
	char *url;
	struct mj_value *root;
	const char *tok;

	*token_out = NULL;
	if (gdrive_build_url(gd, "/drive/v3/changes/startPageToken", &url) != 0) {
		outcome->kind = OL_FAILED;
		return ENOMEM;
	}

	gdrive_call(gd,
		    line->session,
		    line->http,
		    line->cancel,
		    "GET",
		    url,
		    0U,
		    GDRIVE_COST_GET,
		    gdrive_classify_common,
		    -1,
		    -1,
		    0U,
		    outcome);
	free(url);
	if (outcome->kind != OL_DONE)
		return EIO;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return EPROTO;
	}
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return EPROTO;
	}
	tok = ol_json_text(root, "startPageToken");
	if (tok == NULL || tok[0] == '\0') {
		mj_free(root);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return EPROTO;
	}
	*token_out = gdrive_strdup(tok);
	mj_free(root);
	ol_outcome_clear(outcome);
	if (*token_out == NULL) {
		outcome->kind = OL_FAILED;
		return ENOMEM;
	}
	return 0;
}

/* Increments incompleteSearch streak and arms the 1-hour wait at 3 strikes. */
static void
gdrive_record_incomplete(
	struct cl_gdrive *gd,
	struct ol_outcome *outcome)
{
	int64_t now;

	now = gdrive_now_mono(gd);
	(void)pthread_mutex_lock(&gd->lock);

	gd->incomplete_streak++;
	if (gd->incomplete_streak >= GDRIVE_INCOMPLETE_STREAK_MAX) {
		gd->incomplete_wait_until = now + GDRIVE_INCOMPLETE_WAIT_MS;
		outcome->retry_at = gd->incomplete_wait_until;
	}

	(void)pthread_mutex_unlock(&gd->lock);
}

/* Clears the incompleteSearch streak after a complete listing page finishes. */
static void
gdrive_clear_incomplete(
	struct cl_gdrive *gd)
{
	(void)pthread_mutex_lock(&gd->lock);
	gd->incomplete_streak = 0U;
	gd->incomplete_wait_until = 0;
	(void)pthread_mutex_unlock(&gd->lock);
}

/* Fetches one page of files.list for initial or reset full synchronization. */
static void
gdrive_page_full(
	struct cl_gdrive *gd,
	struct cl_line *line,
	const char *mark,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	char *start_tok;
	char *page_tok;
	char *enc_page;
	char *enc_fields;
	char *path_buf;
	char *url;
	size_t path_cap;
	struct mj_value *root;
	struct mj_value *files_arr;
	struct mj_value *entry;
	const char *next_tok;
	int incomplete;
	size_t count;
	size_t cap;
	unsigned call_flags;
	int64_t now;
	int error;

	start_tok = NULL;
	page_tok = NULL;

	/* Honors the 1-hour cooldown when incompleteSearch happened 3 times in a row. */
	now = gdrive_now_mono(gd);
	(void)pthread_mutex_lock(&gd->lock);
	if (gd->incomplete_wait_until > 0) {
		if (now < gd->incomplete_wait_until) {
			outcome->kind = OL_BROKEN;
			outcome->retry_at = gd->incomplete_wait_until;
			(void)pthread_mutex_unlock(&gd->lock);
			return;
		}
		gd->incomplete_wait_until = 0;
	}
	(void)pthread_mutex_unlock(&gd->lock);

	/* Parses existing full-listing mark or fetches startPageToken before page 1. */
	if (mark != NULL && mark[0] != '\0') {
		error = gdrive_decode_full_mark(mark, &start_tok, &page_tok);
		if (error != 0) {
			if (error == ENOMEM) {
				outcome->kind = OL_FAILED;
				return;
			}
		}
	}
	if (start_tok == NULL) {
		if (gdrive_fetch_start_token(gd, line, &start_tok, outcome) != 0)
			return;
	}

	/* Builds the files.list URL with required corpus, spaces, query, and fields. */
	enc_fields = NULL;
	if (gdrive_url_encode("nextPageToken,incompleteSearch,files(" GDRIVE_FILE_FIELDS ")", &enc_fields) != 0) {
		free(start_tok);
		free(page_tok);
		outcome->kind = OL_FAILED;
		return;
	}
	enc_page = NULL;
	if (page_tok != NULL && page_tok[0] != '\0') {
		if (gdrive_url_encode(page_tok, &enc_page) != 0) {
			free(enc_fields);
			free(start_tok);
			free(page_tok);
			outcome->kind = OL_FAILED;
			return;
		}
	}

	path_cap = 256U + strlen(enc_fields) + (enc_page != NULL ? strlen(enc_page) : 0U);
	path_buf = malloc(path_cap);
	if (path_buf == NULL) {
		free(enc_page);
		free(enc_fields);
		free(start_tok);
		free(page_tok);
		outcome->kind = OL_FAILED;
		return;
	}
	if (enc_page != NULL) {
		(void)snprintf(path_buf,
			       path_cap,
			       "/drive/v3/files?corpora=user&spaces=drive&pageSize=1000&q=trashed%%3Dfalse&fields=%s&pageToken=%s",
			       enc_fields,
			       enc_page);
		call_flags = OL_CALL_MARK;
	} else {
		(void)snprintf(path_buf,
			       path_cap,
			       "/drive/v3/files?corpora=user&spaces=drive&pageSize=1000&q=trashed%%3Dfalse&fields=%s",
			       enc_fields);
		call_flags = 0U;
	}
	free(enc_page);
	free(enc_fields);
	free(page_tok);

	url = NULL;
	if (gdrive_build_url(gd, path_buf, &url) != 0) {
		free(path_buf);
		free(start_tok);
		outcome->kind = OL_FAILED;
		return;
	}
	free(path_buf);

	gdrive_call(gd,
		    line->session,
		    line->http,
		    line->cancel,
		    "GET",
		    url,
		    call_flags,
		    GDRIVE_COST_LIST,
		    gdrive_classify_common,
		    -1,
		    -1,
		    OL_HTTP_BODY_MAX,
		    outcome);
	free(url);
	if (outcome->kind != OL_DONE) {
		free(start_tok);
		return;
	}

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		free(start_tok);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		free(start_tok);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}

	/* Treats any page with incompleteSearch = true as BROKEN so SWEEP never deletes unseen items. */
	incomplete = 0;
	if (mj_get(root, "incompleteSearch") != NULL) {
		if (ol_json_boolean(root, "incompleteSearch", &incomplete) != 0) {
			mj_free(root);
			free(start_tok);
			ol_outcome_clear(outcome);
			outcome->kind = OL_BROKEN;
			return;
		}
		if (incomplete != 0) {
			mj_free(root);
			free(start_tok);
			ol_outcome_clear(outcome);
			outcome->kind = OL_BROKEN;
			gdrive_record_incomplete(gd, outcome);
			return;
		}
	}

	files_arr = ol_json_array(root, "files");
	if (files_arr == NULL) {
		mj_free(root);
		free(start_tok);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}

	/* Converts every listed file into ol_item entries. */
	count = 0U;
	cap = 0U;
	for (entry = files_arr->child; entry != NULL; entry = entry->next) {
		char item_id[1025];
		struct cl_item ci;
		int omit;
		int trashed;
		char *json_val;
		size_t json_len;

		memset(&ci, 0, sizeof(ci));
		omit = 0;
		trashed = 0;
		error = gdrive_parse_file(entry, item_id, &ci, &omit, &trashed);
		if (error == ENOMEM) {
			cl_item_clear(&ci);
			gdrive_page_clear(page);
			mj_free(root);
			free(start_tok);
			ol_outcome_clear(outcome);
			outcome->kind = OL_FAILED;
			return;
		}
		if (error != 0) {
			cl_item_clear(&ci);
			page->skipped++;
			continue;
		}
		if (omit != 0) {
			cl_item_clear(&ci);
			continue;
		}

		if (count == cap) {
			size_t new_cap;
			struct ol_item *grown;

			new_cap = (cap == 0U) ? 16U : cap * 2U;
			grown = realloc(page->items, new_cap * sizeof(*grown));
			if (grown == NULL) {
				cl_item_clear(&ci);
				gdrive_page_clear(page);
				mj_free(root);
				free(start_tok);
				ol_outcome_clear(outcome);
				outcome->kind = OL_FAILED;
				return;
			}
			page->items = grown;
			cap = new_cap;
		}

		page->items[count].id = gdrive_strdup(item_id);
		if (page->items[count].id == NULL) {
			cl_item_clear(&ci);
			gdrive_page_clear(page);
			mj_free(root);
			free(start_tok);
			ol_outcome_clear(outcome);
			outcome->kind = OL_FAILED;
			return;
		}
		if (trashed != 0) {
			page->items[count].gone = 1;
			page->items[count].value = NULL;
			page->items[count].length = 0U;
		} else {
			json_val = NULL;
			json_len = 0U;
			error = cl_item_store(&ci, &json_val, &json_len);
			cl_item_clear(&ci);
			if (error != 0) {
				free(page->items[count].id);
				gdrive_page_clear(page);
				mj_free(root);
				free(start_tok);
				ol_outcome_clear(outcome);
				outcome->kind = (error == ENOMEM) ? OL_FAILED : OL_BROKEN;
				return;
			}
			page->items[count].gone = 0;
			page->items[count].value = json_val;
			page->items[count].length = json_len;
		}
		count++;
		page->count = count;
	}

	/* Emits next continuation mark or transitions to initial changes mark on completion. */
	next_tok = ol_json_text(root, "nextPageToken");
	if (next_tok != NULL && next_tok[0] != '\0') {
		error = gdrive_encode_full_mark(start_tok, next_tok, &page->next);
	} else {
		gdrive_clear_incomplete(gd);
		error = gdrive_encode_changes_mark(start_tok, &page->done);
	}

	mj_free(root);
	free(start_tok);
	ol_outcome_clear(outcome);
	if (error != 0) {
		gdrive_page_clear(page);
		outcome->kind = OL_FAILED;
		return;
	}
	outcome->kind = OL_DONE;
}

/* Fetches one page of changes.list for incremental synchronization. */
static void
gdrive_page_changes(
	struct cl_gdrive *gd,
	struct cl_line *line,
	const char *mark,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	char *changes_tok;
	char *enc_tok;
	char *enc_fields;
	char *path_buf;
	char *url;
	size_t path_cap;
	struct mj_value *root;
	struct mj_value *changes_arr;
	struct mj_value *entry;
	const char *next_tok;
	const char *new_start;
	size_t count;
	size_t cap;
	int error;

	changes_tok = NULL;
	error = gdrive_decode_changes_mark(mark, &changes_tok);
	if (error != 0) {
		outcome->kind = (error == ENOMEM) ? OL_FAILED : OL_MARK_GONE;
		return;
	}

	enc_tok = NULL;
	enc_fields = NULL;
	if (gdrive_url_encode(changes_tok, &enc_tok) != 0 ||
	    gdrive_url_encode("nextPageToken,newStartPageToken,changes(changeType,removed,fileId,file(" GDRIVE_FILE_FIELDS "))", &enc_fields) != 0) {
		free(enc_tok);
		free(enc_fields);
		free(changes_tok);
		outcome->kind = OL_FAILED;
		return;
	}
	free(changes_tok);

	path_cap = 256U + strlen(enc_tok) + strlen(enc_fields);
	path_buf = malloc(path_cap);
	if (path_buf == NULL) {
		free(enc_tok);
		free(enc_fields);
		outcome->kind = OL_FAILED;
		return;
	}
	(void)snprintf(path_buf,
		       path_cap,
		       "/drive/v3/changes?pageToken=%s&spaces=drive&pageSize=1000&includeRemoved=true&restrictToMyDrive=true&fields=%s",
		       enc_tok,
		       enc_fields);
	free(enc_tok);
	free(enc_fields);

	url = NULL;
	if (gdrive_build_url(gd, path_buf, &url) != 0) {
		free(path_buf);
		outcome->kind = OL_FAILED;
		return;
	}
	free(path_buf);

	gdrive_call(gd,
		    line->session,
		    line->http,
		    line->cancel,
		    "GET",
		    url,
		    OL_CALL_MARK,
		    GDRIVE_COST_LIST,
		    gdrive_classify_common,
		    -1,
		    -1,
		    OL_HTTP_BODY_MAX,
		    outcome);
	free(url);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}

	changes_arr = ol_json_array(root, "changes");
	if (changes_arr == NULL) {
		mj_free(root);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}

	/* Converts every file change into a live or gone ol_item entry. */
	count = 0U;
	cap = 0U;
	for (entry = changes_arr->child; entry != NULL; entry = entry->next) {
		const char *change_type;
		const char *file_id;
		struct mj_value *file_obj;
		int removed;
		char parsed_id[1025];
		struct cl_item ci;
		int omit;
		int trashed;
		char *json_val;
		size_t json_len;

		if (entry->type != MJ_OBJECT) {
			page->skipped++;
			continue;
		}
		change_type = ol_json_text(entry, "changeType");
		if (change_type == NULL || strcmp(change_type, "file") != 0)
			continue;

		file_obj = ol_json_object(entry, "file");
		file_id = ol_json_text(entry, "fileId");
		if ((file_id == NULL || file_id[0] == '\0') && file_obj != NULL)
			file_id = ol_json_text(file_obj, "id");
		if (file_id == NULL || file_id[0] == '\0' || strlen(file_id) > CL_ID_MAX) {
			page->skipped++;
			continue;
		}
		if (gdrive_check_id_key(file_id) != 0) {
			page->skipped++;
			continue;
		}

		removed = 0;
		if (mj_get(entry, "removed") != NULL &&
		    ol_json_boolean(entry, "removed", &removed) != 0) {
			page->skipped++;
			continue;
		}

		if (removed != 0) {
			if (count == cap) {
				size_t new_cap;
				struct ol_item *grown;

				new_cap = (cap == 0U) ? 16U : cap * 2U;
				grown = realloc(page->items, new_cap * sizeof(*grown));
				if (grown == NULL) {
					gdrive_page_clear(page);
					mj_free(root);
					ol_outcome_clear(outcome);
					outcome->kind = OL_FAILED;
					return;
				}
				page->items = grown;
				cap = new_cap;
			}
			page->items[count].id = gdrive_strdup(file_id);
			if (page->items[count].id == NULL) {
				gdrive_page_clear(page);
				mj_free(root);
				ol_outcome_clear(outcome);
				outcome->kind = OL_FAILED;
				return;
			}
			page->items[count].gone = 1;
			page->items[count].value = NULL;
			page->items[count].length = 0U;
			count++;
			page->count = count;
			continue;
		}

		if (file_obj == NULL) {
			page->skipped++;
			continue;
		}

		memset(&ci, 0, sizeof(ci));
		omit = 0;
		trashed = 0;
		error = gdrive_parse_file(file_obj, parsed_id, &ci, &omit, &trashed);
		if (error == ENOMEM) {
			cl_item_clear(&ci);
			gdrive_page_clear(page);
			mj_free(root);
			ol_outcome_clear(outcome);
			outcome->kind = OL_FAILED;
			return;
		}
		if (error != 0) {
			cl_item_clear(&ci);
			page->skipped++;
			continue;
		}
		if (omit != 0) {
			cl_item_clear(&ci);
			continue;
		}

		if (count == cap) {
			size_t new_cap;
			struct ol_item *grown;

			new_cap = (cap == 0U) ? 16U : cap * 2U;
			grown = realloc(page->items, new_cap * sizeof(*grown));
			if (grown == NULL) {
				cl_item_clear(&ci);
				gdrive_page_clear(page);
				mj_free(root);
				ol_outcome_clear(outcome);
				outcome->kind = OL_FAILED;
				return;
			}
			page->items = grown;
			cap = new_cap;
		}

		page->items[count].id = gdrive_strdup(parsed_id);
		if (page->items[count].id == NULL) {
			cl_item_clear(&ci);
			gdrive_page_clear(page);
			mj_free(root);
			ol_outcome_clear(outcome);
			outcome->kind = OL_FAILED;
			return;
		}
		if (trashed != 0) {
			page->items[count].gone = 1;
			page->items[count].value = NULL;
			page->items[count].length = 0U;
		} else {
			json_val = NULL;
			json_len = 0U;
			error = cl_item_store(&ci, &json_val, &json_len);
			cl_item_clear(&ci);
			if (error != 0) {
				free(page->items[count].id);
				gdrive_page_clear(page);
				mj_free(root);
				ol_outcome_clear(outcome);
				outcome->kind = (error == ENOMEM) ? OL_FAILED : OL_BROKEN;
				return;
			}
			page->items[count].gone = 0;
			page->items[count].value = json_val;
			page->items[count].length = json_len;
		}
		count++;
		page->count = count;
	}

	/* Records nextPageToken or final newStartPageToken for subsequent sync rounds. */
	next_tok = ol_json_text(root, "nextPageToken");
	new_start = ol_json_text(root, "newStartPageToken");
	if (next_tok != NULL && next_tok[0] != '\0') {
		error = gdrive_encode_changes_mark(next_tok, &page->next);
	} else if (new_start != NULL && new_start[0] != '\0') {
		error = gdrive_encode_changes_mark(new_start, &page->done);
	} else {
		mj_free(root);
		gdrive_page_clear(page);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}

	mj_free(root);
	ol_outcome_clear(outcome);
	if (error != 0) {
		gdrive_page_clear(page);
		outcome->kind = OL_FAILED;
		return;
	}
	outcome->kind = OL_DONE;
}

/* Fetches the Drive root folder identifier via GET /drive/v3/files/root. */
static void
gdrive_root(
	void *remote,
	struct cl_line *line,
	char id[1025],
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	char *url;
	struct mj_value *root;
	const char *root_id;

	gd = (struct cl_gdrive *)remote;
	id[0] = '\0';
	if (gd == NULL || line == NULL || line->session == NULL || line->http == NULL) {
		outcome->kind = OL_FAILED;
		return;
	}

	if (gdrive_build_url(gd, "/drive/v3/files/root?fields=id", &url) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	gdrive_call(gd,
		    line->session,
		    line->http,
		    line->cancel,
		    "GET",
		    url,
		    0U,
		    GDRIVE_COST_GET,
		    gdrive_classify_common,
		    -1,
		    -1,
		    0U,
		    outcome);
	free(url);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}
	root_id = ol_json_text(root, "id");
	if (root_id == NULL || root_id[0] == '\0' || strlen(root_id) > CL_ID_MAX) {
		mj_free(root);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}

	(void)snprintf(id, 1025U, "%s", root_id);
	mj_free(root);
	ol_outcome_clear(outcome);
	outcome->kind = OL_DONE;
}

/* Fetches one full-listing or incremental-changes page for ol_sync_run. */
static void
gdrive_page(
	void *remote,
	struct cl_line *line,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;

	gd = (struct cl_gdrive *)remote;
	memset(page, 0, sizeof(*page));
	if (gd == NULL || line == NULL || line->session == NULL || line->http == NULL) {
		outcome->kind = OL_FAILED;
		return;
	}

	if (whole != 0 || mark == NULL || mark[0] == '\0')
		gdrive_page_full(gd, line, mark, page, outcome);
	else
		gdrive_page_changes(gd, line, mark, page, outcome);
}

/* Fetches metadata for a single file id and converts it to struct cl_item. */
static void
gdrive_item(
	void *remote,
	struct cl_line *line,
	const char *id,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	char *enc_id;
	char *enc_fields;
	char *path_buf;
	char *url;
	size_t path_cap;
	struct mj_value *root;
	char parsed_id[1025];
	int omit;
	int trashed;
	int error;

	gd = (struct cl_gdrive *)remote;
	memset(item, 0, sizeof(*item));
	if (gd == NULL || line == NULL || line->session == NULL ||
	    line->http == NULL || id == NULL || id[0] == '\0') {
		outcome->kind = OL_FAILED;
		return;
	}

	enc_id = NULL;
	enc_fields = NULL;
	if (gdrive_url_encode(id, &enc_id) != 0 ||
	    gdrive_url_encode(GDRIVE_FILE_FIELDS, &enc_fields) != 0) {
		free(enc_id);
		free(enc_fields);
		outcome->kind = OL_FAILED;
		return;
	}

	path_cap = 64U + strlen(enc_id) + strlen(enc_fields);
	path_buf = malloc(path_cap);
	if (path_buf == NULL) {
		free(enc_id);
		free(enc_fields);
		outcome->kind = OL_FAILED;
		return;
	}
	(void)snprintf(path_buf, path_cap, "/drive/v3/files/%s?fields=%s", enc_id, enc_fields);
	free(enc_id);
	free(enc_fields);

	url = NULL;
	if (gdrive_build_url(gd, path_buf, &url) != 0) {
		free(path_buf);
		outcome->kind = OL_FAILED;
		return;
	}
	free(path_buf);

	gdrive_call(gd,
		    line->session,
		    line->http,
		    line->cancel,
		    "GET",
		    url,
		    0U,
		    GDRIVE_COST_GET,
		    gdrive_classify_common,
		    -1,
		    -1,
		    0U,
		    outcome);
	free(url);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}
	ol_outcome_clear(outcome);

	omit = 0;
	trashed = 0;
	error = gdrive_parse_file(root, parsed_id, item, &omit, &trashed);
	mj_free(root);
	if (error == ENOMEM) {
		cl_item_clear(item);
		outcome->kind = OL_FAILED;
		return;
	}
	if (error != 0) {
		cl_item_clear(item);
		outcome->kind = OL_BROKEN;
		return;
	}
	if (omit != 0 || trashed != 0) {
		cl_item_clear(item);
		outcome->kind = OL_MISSING;
		return;
	}

	outcome->kind = OL_DONE;
}

/* Looks up a child matching (parent, name), selecting the oldest createdTime if multiple exist. */
static void
gdrive_child(
	void *remote,
	struct cl_line *line,
	const char *parent,
	const char *name,
	char id[1025],
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	char *esc_parent;
	char *esc_name;
	char *q_raw;
	char *enc_q;
	char *enc_fields;
	char *page_tok;
	size_t q_cap;
	unsigned pages;
	int found;
	char best_id[1025];
	struct cl_item best_item;

	gd = (struct cl_gdrive *)remote;
	id[0] = '\0';
	memset(item, 0, sizeof(*item));
	if (gd == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    parent == NULL || parent[0] == '\0' || name == NULL || name[0] == '\0') {
		outcome->kind = OL_FAILED;
		return;
	}

	/* Escapes backslash and single quote inside the Drive query string. */
	esc_parent = NULL;
	esc_name = NULL;
	if (gdrive_query_escape(parent, &esc_parent) != 0 ||
	    gdrive_query_escape(name, &esc_name) != 0) {
		free(esc_parent);
		free(esc_name);
		outcome->kind = OL_FAILED;
		return;
	}

	q_cap = 64U + strlen(esc_parent) + strlen(esc_name);
	q_raw = malloc(q_cap);
	if (q_raw == NULL) {
		free(esc_parent);
		free(esc_name);
		outcome->kind = OL_FAILED;
		return;
	}
	(void)snprintf(q_raw,
		       q_cap,
		       "'%s' in parents and name = '%s' and trashed = false",
		       esc_parent,
		       esc_name);
	free(esc_parent);
	free(esc_name);

	enc_q = NULL;
	enc_fields = NULL;
	if (gdrive_url_encode(q_raw, &enc_q) != 0 ||
	    gdrive_url_encode("nextPageToken,files(" GDRIVE_FILE_FIELDS ")", &enc_fields) != 0) {
		free(q_raw);
		free(enc_q);
		free(enc_fields);
		outcome->kind = OL_FAILED;
		return;
	}
	free(q_raw);

	found = 0;
	best_id[0] = '\0';
	memset(&best_item, 0, sizeof(best_item));
	page_tok = NULL;

	/* Scans matching pages to pick the oldest createdTime candidate. */
	for (pages = 0U; pages < GDRIVE_CHILD_PAGES_MAX; pages++) {
		char *enc_page;
		char *path_buf;
		char *url;
		size_t path_cap;
		struct mj_value *root;
		struct mj_value *files_arr;
		struct mj_value *entry;
		const char *next_tok;

		enc_page = NULL;
		if (page_tok != NULL && page_tok[0] != '\0') {
			if (gdrive_url_encode(page_tok, &enc_page) != 0) {
				free(page_tok);
				free(enc_q);
				free(enc_fields);
				cl_item_clear(&best_item);
				outcome->kind = OL_FAILED;
				return;
			}
		}

		path_cap = 160U + strlen(enc_q) + strlen(enc_fields) + (enc_page != NULL ? strlen(enc_page) : 0U);
		path_buf = malloc(path_cap);
		if (path_buf == NULL) {
			free(enc_page);
			free(page_tok);
			free(enc_q);
			free(enc_fields);
			cl_item_clear(&best_item);
			outcome->kind = OL_FAILED;
			return;
		}
		if (enc_page != NULL) {
			(void)snprintf(path_buf,
				       path_cap,
				       "/drive/v3/files?corpora=user&spaces=drive&pageSize=1000&q=%s&fields=%s&pageToken=%s",
				       enc_q,
				       enc_fields,
				       enc_page);
		} else {
			(void)snprintf(path_buf,
				       path_cap,
				       "/drive/v3/files?corpora=user&spaces=drive&pageSize=1000&q=%s&fields=%s",
				       enc_q,
				       enc_fields);
		}
		free(enc_page);

		url = NULL;
		if (gdrive_build_url(gd, path_buf, &url) != 0) {
			free(path_buf);
			free(page_tok);
			free(enc_q);
			free(enc_fields);
			cl_item_clear(&best_item);
			outcome->kind = OL_FAILED;
			return;
		}
		free(path_buf);

		gdrive_call(gd,
			    line->session,
			    line->http,
			    line->cancel,
			    "GET",
			    url,
			    0U,
			    GDRIVE_COST_LIST,
			    gdrive_classify_common,
			    -1,
			    -1,
			    OL_HTTP_BODY_MAX,
			    outcome);
		free(url);
		if (outcome->kind != OL_DONE) {
			free(page_tok);
			free(enc_q);
			free(enc_fields);
			cl_item_clear(&best_item);
			return;
		}

		root = NULL;
		if (outcome->reply.body == NULL ||
		    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0 ||
		    root->type != MJ_OBJECT) {
			mj_free(root);
			free(page_tok);
			free(enc_q);
			free(enc_fields);
			cl_item_clear(&best_item);
			ol_outcome_clear(outcome);
			outcome->kind = OL_BROKEN;
			return;
		}
		ol_outcome_clear(outcome);

		files_arr = ol_json_array(root, "files");
		if (files_arr == NULL) {
			mj_free(root);
			free(page_tok);
			free(enc_q);
			free(enc_fields);
			cl_item_clear(&best_item);
			outcome->kind = OL_BROKEN;
			return;
		}

		for (entry = files_arr->child; entry != NULL; entry = entry->next) {
			char cand_id[1025];
			struct cl_item cand_item;
			int omit;
			int trashed;
			int err;
			int take;

			memset(&cand_item, 0, sizeof(cand_item));
			omit = 0;
			trashed = 0;
			err = gdrive_parse_file(entry, cand_id, &cand_item, &omit, &trashed);
			if (err == ENOMEM) {
				cl_item_clear(&cand_item);
				mj_free(root);
				free(page_tok);
				free(enc_q);
				free(enc_fields);
				cl_item_clear(&best_item);
				outcome->kind = OL_FAILED;
				return;
			}
			if (err != 0 || omit != 0 || trashed != 0) {
				cl_item_clear(&cand_item);
				continue;
			}
			if (cand_item.name == NULL || strcmp(cand_item.name, name) != 0) {
				cl_item_clear(&cand_item);
				continue;
			}

			take = 0;
			if (found == 0) {
				take = 1;
			} else if (cand_item.created < best_item.created) {
				take = 1;
			} else if (cand_item.created == best_item.created &&
				   strcmp(cand_id, best_id) < 0) {
				take = 1;
			}
			if (take != 0) {
				cl_item_clear(&best_item);
				best_item = cand_item;
				(void)snprintf(best_id, sizeof(best_id), "%s", cand_id);
				found = 1;
			} else {
				cl_item_clear(&cand_item);
			}
		}

		free(page_tok);
		page_tok = NULL;
		next_tok = ol_json_text(root, "nextPageToken");
		if (next_tok != NULL && next_tok[0] != '\0') {
			page_tok = gdrive_strdup(next_tok);
			mj_free(root);
			if (page_tok == NULL) {
				free(enc_q);
				free(enc_fields);
				cl_item_clear(&best_item);
				outcome->kind = OL_FAILED;
				return;
			}
		} else {
			mj_free(root);
			break;
		}
	}

	free(page_tok);
	free(enc_q);
	free(enc_fields);

	if (found == 0) {
		cl_item_clear(&best_item);
		outcome->kind = OL_MISSING;
		return;
	}

	(void)snprintf(id, 1025U, "%s", best_id);
	*item = best_item;
	outcome->kind = OL_DONE;
}

/* Reports whether a folder currently has zero non-trashed children. */
static void
gdrive_empty(
	void *remote,
	struct cl_line *line,
	const char *id,
	int *empty,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	char *esc_id;
	char *q_raw;
	char *enc_q;
	char *enc_fields;
	char *path_buf;
	char *url;
	size_t q_cap;
	size_t path_cap;
	struct mj_value *root;
	struct mj_value *files_arr;

	gd = (struct cl_gdrive *)remote;
	*empty = 0;
	if (gd == NULL || line == NULL || line->session == NULL ||
	    line->http == NULL || id == NULL || id[0] == '\0') {
		outcome->kind = OL_FAILED;
		return;
	}

	esc_id = NULL;
	if (gdrive_query_escape(id, &esc_id) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	q_cap = 48U + strlen(esc_id);
	q_raw = malloc(q_cap);
	if (q_raw == NULL) {
		free(esc_id);
		outcome->kind = OL_FAILED;
		return;
	}
	(void)snprintf(q_raw, q_cap, "'%s' in parents and trashed = false", esc_id);
	free(esc_id);

	enc_q = NULL;
	enc_fields = NULL;
	if (gdrive_url_encode(q_raw, &enc_q) != 0 ||
	    gdrive_url_encode("files(id)", &enc_fields) != 0) {
		free(q_raw);
		free(enc_q);
		free(enc_fields);
		outcome->kind = OL_FAILED;
		return;
	}
	free(q_raw);

	path_cap = 128U + strlen(enc_q) + strlen(enc_fields);
	path_buf = malloc(path_cap);
	if (path_buf == NULL) {
		free(enc_q);
		free(enc_fields);
		outcome->kind = OL_FAILED;
		return;
	}
	(void)snprintf(path_buf,
		       path_cap,
		       "/drive/v3/files?corpora=user&spaces=drive&pageSize=1&q=%s&fields=%s",
		       enc_q,
		       enc_fields);
	free(enc_q);
	free(enc_fields);

	url = NULL;
	if (gdrive_build_url(gd, path_buf, &url) != 0) {
		free(path_buf);
		outcome->kind = OL_FAILED;
		return;
	}
	free(path_buf);

	gdrive_call(gd,
		    line->session,
		    line->http,
		    line->cancel,
		    "GET",
		    url,
		    0U,
		    GDRIVE_COST_LIST,
		    gdrive_classify_common,
		    -1,
		    -1,
		    0U,
		    outcome);
	free(url);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0 ||
	    root->type != MJ_OBJECT) {
		mj_free(root);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}
	ol_outcome_clear(outcome);

	files_arr = ol_json_array(root, "files");
	if (files_arr == NULL) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}
	*empty = (files_arr->child == NULL) ? 1 : 0;
	mj_free(root);
	outcome->kind = OL_DONE;
}

/* Reads a byte range from a Drive blob file using alt=media without acknowledgeAbuse. */
static void
gdrive_read(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *item,
	uint64_t offset,
	uint64_t length,
	int (*sink)(void *context, uint64_t offset, const void *bytes, size_t length),
	void *context,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	char *enc_id;
	char *path_buf;
	char *url;
	size_t path_cap;
	uint64_t req_len;
	int64_t range_end;

	gd = (struct cl_gdrive *)remote;
	if (gd == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    id == NULL || id[0] == '\0' || sink == NULL) {
		outcome->kind = OL_FAILED;
		return;
	}

	/* Refuses locally flagged unsafe files before sending any request. */
	if (item != NULL && item->unsafe != 0) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "unsafe");
		return;
	}

	if (length == 0ULL) {
		outcome->kind = OL_DONE;
		return;
	}
	if (item != NULL && offset >= item->size) {
		outcome->kind = OL_DONE;
		return;
	}

	req_len = length;
	if (item != NULL && item->size - offset < req_len)
		req_len = item->size - offset;
	if (req_len > OL_HTTP_BODY_MAX)
		req_len = OL_HTTP_BODY_MAX;
	if (offset > (uint64_t)INT64_MAX - req_len) {
		outcome->kind = OL_FAILED;
		return;
	}
	range_end = (int64_t)(offset + req_len - 1ULL);

	enc_id = NULL;
	if (gdrive_url_encode(id, &enc_id) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	path_cap = 48U + strlen(enc_id);
	path_buf = malloc(path_cap);
	if (path_buf == NULL) {
		free(enc_id);
		outcome->kind = OL_FAILED;
		return;
	}
	(void)snprintf(path_buf, path_cap, "/drive/v3/files/%s?alt=media", enc_id);
	free(enc_id);

	url = NULL;
	if (gdrive_build_url(gd, path_buf, &url) != 0) {
		free(path_buf);
		outcome->kind = OL_FAILED;
		return;
	}
	free(path_buf);

	gdrive_call(gd,
		    line->session,
		    line->http,
		    line->cancel,
		    "GET",
		    url,
		    0U,
		    GDRIVE_COST_CONTENT,
		    gdrive_classify_read,
		    (int64_t)offset,
		    range_end,
		    req_len,
		    outcome);
	free(url);

	if (outcome->kind == OL_REFUSED && outcome->status == 403 &&
	    gdrive_is_unsafe_word(outcome->word) != 0) {
		(void)snprintf(outcome->word, sizeof(outcome->word), "unsafe");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;

	/* Verifies Content-Range total against expected item size and delivers bytes to sink. */
	if (item != NULL && outcome->reply.content_total >= 0 &&
	    (uint64_t)outcome->reply.content_total != item->size) {
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}
	if (outcome->reply.length == 0U ||
	    (uint64_t)outcome->reply.length > req_len ||
	    (item != NULL && (uint64_t)outcome->reply.length != req_len)) {
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}
	if (sink(context, offset, outcome->reply.body, outcome->reply.length) != 0) {
		ol_outcome_clear(outcome);
		outcome->kind = OL_FAILED;
		return;
	}

	ol_outcome_clear(outcome);
	outcome->kind = OL_DONE;
}

/* Queries total and remaining Drive storage quota via GET /drive/v3/about. */
static void
gdrive_space(
	void *remote,
	struct cl_line *line,
	uint64_t *total,
	uint64_t *left,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	char *url;
	struct mj_value *root;
	struct mj_value *sq;
	int64_t limit_val;
	int64_t usage_val;

	gd = (struct cl_gdrive *)remote;
	*total = UINT64_MAX;
	*left = UINT64_MAX;
	if (gd == NULL || line == NULL || line->session == NULL || line->http == NULL) {
		outcome->kind = OL_FAILED;
		return;
	}

	if (gdrive_build_url(gd, "/drive/v3/about?fields=storageQuota", &url) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	gdrive_call(gd,
		    line->session,
		    line->http,
		    line->cancel,
		    "GET",
		    url,
		    0U,
		    GDRIVE_COST_GET,
		    gdrive_classify_common,
		    -1,
		    -1,
		    0U,
		    outcome);
	free(url);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0 ||
	    root->type != MJ_OBJECT) {
		mj_free(root);
		ol_outcome_clear(outcome);
		outcome->kind = OL_BROKEN;
		return;
	}
	ol_outcome_clear(outcome);

	sq = ol_json_object(root, "storageQuota");
	if (sq == NULL) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}

	if (mj_get(sq, "limit") == NULL) {
		*total = UINT64_MAX;
		*left = UINT64_MAX;
		mj_free(root);
		outcome->kind = OL_DONE;
		return;
	}

	if (ol_json_integer(sq, "limit", &limit_val) != 0 || limit_val < 0) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}
	usage_val = 0;
	if (mj_get(sq, "usage") != NULL &&
	    (ol_json_integer(sq, "usage", &usage_val) != 0 || usage_val < 0)) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}

	*total = (uint64_t)limit_val;
	*left = (usage_val >= limit_val) ? 0ULL : (uint64_t)(limit_val - usage_val);
	mj_free(root);
	outcome->kind = OL_DONE;
}

/*
 * Changes sent to the service.
 *
 * Every change may be sent again after an answer was lost.  A new thing is
 * made under an id taken from the service and saved before the request that
 * uses it, so a second try finds the first one instead of making another.  An
 * upload keeps its session URL and goes on from what the service says it has.
 * A removal moves the thing into the service's trash.
 */

/* Replaces an outcome with one judged here, keeping the HTTP status. */
static void
gdrive_set_outcome(
	struct ol_outcome *outcome,
	unsigned kind,
	const char *word)
{
	int status;

	/* The old reply is released, which also wipes the struct. */
	status = outcome->status;
	ol_outcome_clear(outcome);

	outcome->kind = kind;
	outcome->status = status;
	outcome->reply.content_start = -1;
	outcome->reply.content_total = -1;
	if (word != NULL)
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

/* Turns the service's reason words into the words the queue shows. */
static void
gdrive_write_words(
	struct ol_outcome *outcome)
{
	/* Only a refusal of this one change carries a word for the user. */
	if (outcome->kind != OL_REFUSED)
		return;

	/* A file of another owner may not be changed or trashed. */
	if (strcasecmp(outcome->word, "insufficientFilePermissions") == 0) {
		(void)snprintf(outcome->word, sizeof(outcome->word), "read_only");
		return;
	}

	if (outcome->status == 413)
		(void)snprintf(outcome->word, sizeof(outcome->word), "large");
}

/* Classifies an answer of an upload's own URL, where 308 means "go on". */
static unsigned
gdrive_classify_upload(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	unsigned mapped;

	if (reply->status == 308)
		return OL_DONE;

	mapped = gdrive_classify_common(call, reply, word, kind);

	/* A refused session is opened again; it does not stop the account. */
	if (reply->status == 403 && mapped == OL_DENIED)
		return OL_REFUSED;

	return mapped;
}

/* Sends one request of a change, with a body from memory or from the source file. */
static void
gdrive_send_request(
	const struct cl_gdrive *gd,
	struct cl_line *line,
	const char *method,
	const char *url,
	const char *body,
	size_t body_length,
	const struct ol_header *headers,
	size_t header_count,
	int source,
	uint64_t offset,
	uint64_t length,
	unsigned flags,
	unsigned (*classify)(const struct ol_call *, const struct ol_reply *, const char *, unsigned),
	struct ol_outcome *outcome)
{
	struct ol_call call;

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = method;
	call.request.url = url;
	call.request.hosts = (const char *const *)gd->hosts;
	call.request.host_count = gd->host_count;
	call.request.headers = headers;
	call.request.header_count = header_count;
	call.request.cancel = line->cancel;
	call.flags = flags;
	call.cost = GDRIVE_COST_WRITE;
	call.classify = classify;

	if (body != NULL) {
		call.request.body = body;
		call.request.body_length = body_length;
	}

	/* A piece of the file is read from the source as it is sent. */
	if (source >= 0 && length > 0U) {
		call.request.body_file = source;
		call.request.body_offset = (int64_t)offset;
		call.request.body_file_length = (int64_t)length;
	}

	/* The call starts from an empty outcome; the last reply is released. */
	ol_outcome_clear(outcome);
	ol_session_call(line->session, line->http, &call, outcome);
}

/* Writes a time of seconds since 1970 as the service reads it (RFC 3339). */
static int
gdrive_format_time(
	int64_t seconds,
	char out[80])
{
	struct tm parts;
	time_t when;

	when = (time_t)seconds;
	if (gmtime_r(&when, &parts) == NULL)
		return EINVAL;
	if (parts.tm_year < -1900 || parts.tm_year > 8099)
		return EINVAL;

	(void)snprintf(out, 80U, "%04d-%02d-%02dT%02d:%02d:%02d.000Z",
		       parts.tm_year + 1900,
		       parts.tm_mon + 1,
		       parts.tm_mday,
		       parts.tm_hour,
		       parts.tm_min,
		       parts.tm_sec);
	return 0;
}

/* Adds one string member to a JSON object when the string is given. */
static int
gdrive_add_text(
	struct mj_value *object,
	const char *key,
	const char *text)
{
	if (text == NULL)
		return 0;
	return ol_json_set_text(object, key, text);
}

/* Writes the metadata of a create or update request; absent members are NULL, -1 or 0. */
static int
gdrive_body(
	const char *id,
	const char *name,
	const char *parent,
	const char *mime,
	int64_t modified,
	int trashed,
	char **out,
	size_t *length)
{
	struct mj_value *object;
	struct mj_value *parents;
	struct mj_value *entry;
	char when[80];
	int error;

	*out = NULL;
	*length = 0U;
	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;

	error = gdrive_add_text(object, "id", id);
	if (error == 0)
		error = gdrive_add_text(object, "name", name);
	if (error == 0)
		error = gdrive_add_text(object, "mimeType", mime);

	/* One parent, as a one-element array. */
	if (error == 0 && parent != NULL) {
		parents = mj_new(MJ_ARRAY);
		entry = mj_new(MJ_STRING);
		if (parents == NULL || entry == NULL) {
			mj_free(parents);
			mj_free(entry);
			error = ENOMEM;
		} else {
			entry->text = gdrive_strdup(parent);
			mj_append(parents, entry);
			if (entry->text == NULL)
				error = ENOMEM;
			else
				error = mj_attach(object, "parents", parents);
			if (error != 0)
				mj_free(parents);
		}
	}

	if (error == 0 && modified >= 0) {
		if (gdrive_format_time(modified, when) == 0)
			error = gdrive_add_text(object, "modifiedTime", when);
	}

	/* Into the trash, never a permanent delete. */
	if (error == 0 && trashed != 0)
		error = ol_json_set_boolean(object, "trashed", 1);

	if (error == 0)
		error = ol_json_write(object, out, length);
	mj_free(object);
	return error;
}

/* Builds <base><collection>[/<id>]?[<query>&]fields=<fields>. */
static int
gdrive_file_url(
	const struct cl_gdrive *gd,
	const char *collection,
	const char *id,
	const char *query,
	const char *fields,
	char **out)
{
	char *enc_id;
	char *enc_fields;
	char *path;
	size_t cap;
	int error;

	*out = NULL;
	enc_id = NULL;
	enc_fields = NULL;
	if (id != NULL) {
		error = gdrive_url_encode(id, &enc_id);
		if (error != 0)
			return error;
	}
	error = gdrive_url_encode(fields, &enc_fields);
	if (error != 0) {
		free(enc_id);
		return error;
	}

	cap = 32U + strlen(collection) + strlen(enc_fields) +
	      (enc_id != NULL ? strlen(enc_id) : 0U) +
	      (query != NULL ? strlen(query) : 0U);
	path = malloc(cap);
	if (path == NULL) {
		free(enc_id);
		free(enc_fields);
		return ENOMEM;
	}
	(void)snprintf(path, cap, "%s%s%s?%s%sfields=%s",
		       collection,
		       enc_id != NULL ? "/" : "",
		       enc_id != NULL ? enc_id : "",
		       query != NULL ? query : "",
		       query != NULL ? "&" : "",
		       enc_fields);
	free(enc_id);
	free(enc_fields);

	error = gdrive_build_url(gd, path, out);
	free(path);
	return error;
}

/* Reports 1 when an upload's URL points where this account's uploads may go. */
static int
gdrive_url_allowed(
	const struct cl_gdrive *gd,
	const char *url)
{
	const char *one_host[1];

	if (strlen(url) > CL_URL_MAX)
		return 0;
	if (gd->host_count > 0U)
		return ol_http_host_allowed(url, (const char *const *)gd->hosts, gd->host_count);

	one_host[0] = gd->upload_host;
	return ol_http_host_allowed(url, one_host, 1U);
}

/* Reads the k/send record of one change; an absent record leaves state empty. */
static int
gdrive_state_load(
	const struct cl_send *send,
	struct gdrive_state *state)
{
	struct mj_value *root;
	const char *text;
	char *saved;
	int64_t number;
	int error;

	memset(state, 0, sizeof(*state));
	state->modified = -1;
	if (send->saved == NULL)
		return 0;

	saved = NULL;
	error = send->saved(send->context, &saved);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	if (saved == NULL)
		return 0;

	root = NULL;
	error = ol_json_parse(saved, strlen(saved), &root);
	free(saved);
	if (error == ENOMEM)
		return ENOMEM;

	/* A record that does not read is as if there were none. */
	if (error != 0 || root->type != MJ_OBJECT) {
		mj_free(root);
		return 0;
	}

	error = 0;
	text = ol_json_text(root, "id");
	if (text != NULL && text[0] != '\0' && strlen(text) <= CL_ID_MAX) {
		state->id = gdrive_strdup(text);
		if (state->id == NULL)
			error = ENOMEM;
	}
	text = ol_json_text(root, "url");
	if (error == 0 && text != NULL && text[0] != '\0') {
		state->url = gdrive_strdup(text);
		if (state->url == NULL)
			error = ENOMEM;
	}
	text = ol_json_text(root, "v");
	if (error == 0 && text != NULL) {
		state->version = gdrive_strdup(text);
		if (state->version == NULL)
			error = ENOMEM;
	}
	text = ol_json_text(root, "to");
	if (error == 0 && text != NULL) {
		state->target = gdrive_strdup(text);
		if (state->target == NULL)
			error = ENOMEM;
	}
	if (ol_json_integer(root, "n", &number) == 0 && number >= 0)
		state->size = (uint64_t)number;
	if (ol_json_integer(root, "m", &number) == 0)
		state->modified = number;

	mj_free(root);
	if (error != 0)
		gdrive_state_clear(state);
	return error;
}

/* Commits the k/send record of one change before anything relies on it. */
static int
gdrive_state_save(
	const struct cl_send *send,
	const struct gdrive_state *state)
{
	struct mj_value *object;
	char *text;
	size_t length;
	int error;

	/* Without a way to keep the record nothing may be made. */
	if (send->save == NULL)
		return EINVAL;

	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;

	error = gdrive_add_text(object, "id", state->id);
	if (error == 0)
		error = gdrive_add_text(object, "url", state->url);
	if (error == 0 && state->url != NULL) {
		error = gdrive_add_text(object, "v", state->version);
		if (error == 0)
			error = gdrive_add_text(object, "to", state->target);
		if (error == 0)
			error = ol_json_set_integer(object, "n", (int64_t)state->size);
		if (error == 0)
			error = ol_json_set_integer(object, "m", state->modified);
	}

	text = NULL;
	length = 0U;
	if (error == 0)
		error = ol_json_write(object, &text, &length);
	mj_free(object);
	if (error == 0)
		error = send->save(send->context, text);
	free(text);
	return error;
}

/* Releases the strings of one k/send record. */
static void
gdrive_state_clear(
	struct gdrive_state *state)
{
	free(state->id);
	gdrive_state_drop_session(state);
	memset(state, 0, sizeof(*state));
	state->modified = -1;
}

/* Forgets the session of a record; the id of a new thing stays. */
static void
gdrive_state_drop_session(
	struct gdrive_state *state)
{
	free(state->url);
	free(state->version);
	free(state->target);
	state->url = NULL;
	state->version = NULL;
	state->target = NULL;
	state->size = 0ULL;
}

/* Takes one unused id, asking the service for a batch when none is left. */
static int
gdrive_take_id(
	struct cl_gdrive *gd,
	struct cl_line *line,
	char **id_out,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	struct mj_value *ids;
	struct mj_value *entry;
	char *url;
	char *copy;

	*id_out = NULL;
	(void)pthread_mutex_lock(&gd->lock);
	if (gd->id_count > 0U) {
		gd->id_count--;
		*id_out = gd->ids[gd->id_count];
	}
	(void)pthread_mutex_unlock(&gd->lock);
	if (*id_out != NULL)
		return 0;

	url = NULL;
	if (gdrive_build_url(gd, "/drive/v3/files/generateIds?count=100&space=drive&type=files&fields=ids", &url) != 0) {
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return ENOMEM;
	}
	ol_outcome_clear(outcome);
	gdrive_call(gd, line->session, line->http, line->cancel, "GET", url, 0U,
		    GDRIVE_COST_GET, gdrive_classify_common, -1, -1, 0U, outcome);
	free(url);
	if (outcome->kind != OL_DONE)
		return EIO;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0 ||
	    root->type != MJ_OBJECT) {
		mj_free(root);
		gdrive_set_outcome(outcome, OL_BROKEN, NULL);
		return EPROTO;
	}
	ids = ol_json_array(root, "ids");

	/* One for this change, the rest into the pool for the next ones. */
	(void)pthread_mutex_lock(&gd->lock);
	for (entry = ids != NULL ? ids->child : NULL; entry != NULL; entry = entry->next) {
		if (entry->type != MJ_STRING || entry->text == NULL || entry->text[0] == '\0')
			continue;
		if (strlen(entry->text) > CL_ID_MAX || gdrive_check_id_key(entry->text) != 0)
			continue;
		if (*id_out != NULL && gd->id_count >= GDRIVE_ID_BATCH)
			break;
		copy = gdrive_strdup(entry->text);
		if (copy == NULL)
			break;
		if (*id_out == NULL)
			*id_out = copy;
		else
			gd->ids[gd->id_count++] = copy;
	}
	(void)pthread_mutex_unlock(&gd->lock);
	mj_free(root);

	if (*id_out == NULL) {
		gdrive_set_outcome(outcome, OL_BROKEN, NULL);
		return EPROTO;
	}
	return 0;
}

/*
 * Looks whether a folder is still one things can be put into.  A trashed
 * folder reads as gone: what is put there would be deleted with it later.
 */
static int
gdrive_folder_gone(
	const struct cl_gdrive *gd,
	struct cl_line *line,
	const char *id,
	int *gone,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	const char *mime;
	char *url;
	int trashed;

	*gone = 0;
	url = NULL;
	if (gdrive_file_url(gd, "/drive/v3/files", id, NULL, "id,trashed,mimeType", &url) != 0) {
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return ENOMEM;
	}
	ol_outcome_clear(outcome);
	gdrive_call(gd, line->session, line->http, line->cancel, "GET", url, 0U,
		    GDRIVE_COST_GET, gdrive_classify_common, -1, -1, 0U, outcome);
	free(url);
	if (outcome->kind == OL_MISSING) {
		*gone = 1;
		return 0;
	}
	if (outcome->kind != OL_DONE)
		return EIO;

	root = NULL;
	trashed = 0;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0 ||
	    root->type != MJ_OBJECT) {
		mj_free(root);
		gdrive_set_outcome(outcome, OL_BROKEN, NULL);
		return EPROTO;
	}
	mime = ol_json_text(root, "mimeType");
	(void)ol_json_boolean(root, "trashed", &trashed);
	if (trashed != 0 || mime == NULL || strcmp(mime, GDRIVE_FOLDER_MIME) != 0)
		*gone = 1;
	mj_free(root);
	return 0;
}

/* Reports 1 when a thing found at the service is the one this change makes. */
static int
gdrive_matches(
	const struct cl_item *item,
	int folder,
	const char *version,
	uint64_t size)
{
	if (folder != 0)
		return item->kind == (unsigned)CL_FOLDER ? 1 : 0;
	if (item->kind == (unsigned)CL_FOLDER)
		return 0;

	/* Two empty files hold the same bytes, whatever the service calls them. */
	if (size == 0ULL)
		return item->size == 0ULL ? 1 : 0;

	if (item->kind != (unsigned)CL_FILE || item->size != size)
		return 0;
	return cl_item_same(item, version);
}

/* Reports 1 when a file's SHA-256 says it holds other bytes than the version sent. */
static int
gdrive_other_bytes(
	const struct cl_item *item,
	const char *version)
{
	if (item->version == NULL || version == NULL)
		return 0;
	if (strncmp(item->version, "s:", 2U) != 0 || strncmp(version, "s:", 2U) != 0)
		return 0;
	return strcmp(item->version, version) != 0 ? 1 : 0;
}

/*
 * Turns the answer of an accepted change into an item.  An answer without the
 * SHA-256 is asked for once more; when the item cannot be read the change is
 * of unknown outcome and is checked again later.
 */
static void
gdrive_finish(
	struct cl_gdrive *gd,
	struct cl_line *line,
	const char *id,
	int folder,
	uint64_t size,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	char parsed_id[1025];
	int omit;
	int trashed;
	int whole;

	root = NULL;
	whole = 0;
	omit = 0;
	trashed = 0;
	if (outcome->reply.body != NULL &&
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) == 0 &&
	    gdrive_parse_file(root, parsed_id, item, &omit, &trashed) == 0 &&
	    omit == 0 && trashed == 0 && strcmp(parsed_id, id) == 0) {
		if (folder != 0 || size == 0ULL)
			whole = 1;
		else if (item->kind == (unsigned)CL_FILE && item->version != NULL && item->version[0] == 's')
			whole = 1;
	}
	mj_free(root);
	if (whole != 0) {
		gdrive_set_outcome(outcome, OL_DONE, NULL);
		return;
	}

	cl_item_clear(item);
	ol_outcome_clear(outcome);
	gdrive_item(gd, line, id, item, outcome);
	if (outcome->kind != OL_DONE) {
		cl_item_clear(item);
		gdrive_set_outcome(outcome, OL_UNKNOWN, NULL);
	}
}

/*
 * Judges the file already at a new thing's id: the same one is done, another
 * one (changed after it was made) gives the id up and reports the name as
 * taken, so both contents stay.  OL_MISSING: nothing is there.
 */
static void
gdrive_made_before(
	struct cl_gdrive *gd,
	struct cl_line *line,
	const char *id,
	const struct cl_edit *edit,
	const struct cl_send *send,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	ol_outcome_clear(outcome);
	gdrive_item(gd, line, id, item, outcome);
	if (outcome->kind != OL_DONE)
		return;
	if (gdrive_matches(item, edit->folder, send->version, send->size) != 0)
		return;

	cl_item_clear(item);
	if (send->save == NULL || send->save(send->context, NULL) != 0) {
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}
	gdrive_set_outcome(outcome, OL_CONFLICT, "exists");
}

/*
 * Looks what became of an upload whose session the service no longer knows.
 * Returns 0 when a new session is to be opened, 1 when outcome says the end.
 */
static int
gdrive_session_lost(
	struct cl_gdrive *gd,
	struct cl_line *line,
	const struct gdrive_target *target,
	const struct cl_send *send,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	const char *before;

	if (target->edit != NULL) {
		gdrive_made_before(gd, line, target->id, target->edit, send, item, outcome);
		return outcome->kind == OL_MISSING ? 0 : 1;
	}

	ol_outcome_clear(outcome);
	gdrive_item(gd, line, target->id, item, outcome);
	if (outcome->kind == OL_MISSING) {
		gdrive_set_outcome(outcome, OL_CONFLICT, NULL);
		return 1;
	}
	if (outcome->kind != OL_DONE)
		return 1;

	/*
	 * The bytes count as arrived only when they can be told apart from the
	 * ones the file had before.
	 */
	before = target->seen != NULL ? target->seen->version : NULL;
	if (before != NULL && send->version != NULL && strcmp(before, send->version) != 0 &&
	    gdrive_matches(item, 0, send->version, send->size) != 0)
		return 1;

	cl_item_clear(item);
	return 0;
}

/* Opens a resumable session and saves its URL before any byte is sent to it. */
static void
gdrive_session_start(
	const struct cl_gdrive *gd,
	struct cl_line *line,
	const struct gdrive_target *target,
	const struct cl_send *send,
	struct gdrive_state *state,
	struct ol_outcome *outcome)
{
	struct ol_header headers[3];
	const char *method;
	char length_text[24];
	char *url;
	char *body;
	char *location;
	char *version;
	char *key;
	size_t body_length;
	size_t key_cap;
	int error;

	body = NULL;
	body_length = 0U;
	url = NULL;
	if (target->edit != NULL) {
		method = "POST";
		error = gdrive_body(target->id, target->edit->name, target->edit->parent, NULL,
				    send->modified, 0, &body, &body_length);
		if (error == 0)
			error = gdrive_file_url(gd, "/upload/drive/v3/files", NULL, "uploadType=resumable",
						GDRIVE_FILE_FIELDS, &url);
	} else {
		method = "PATCH";
		error = gdrive_body(NULL, NULL, NULL, NULL, send->modified, 0, &body, &body_length);
		if (error == 0)
			error = gdrive_file_url(gd, "/upload/drive/v3/files", target->id, "uploadType=resumable",
						GDRIVE_FILE_FIELDS, &url);
	}
	if (error != 0) {
		free(body);
		free(url);
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}

	(void)snprintf(length_text, sizeof(length_text), "%llu", (unsigned long long)send->size);
	headers[0].name = "Content-Type";
	headers[0].value = "application/json; charset=UTF-8";
	headers[1].name = "X-Upload-Content-Type";
	headers[1].value = "application/octet-stream";
	headers[2].name = "X-Upload-Content-Length";
	headers[2].value = length_text;

	gdrive_send_request(gd, line, method, url, body, body_length, headers, 3U,
			    -1, 0U, 0U, OL_CALL_WRITE, gdrive_classify_common, outcome);
	free(body);
	free(url);
	if (outcome->kind != OL_DONE)
		return;

	/* The session URL is used only when it is one of this account's hosts. */
	location = outcome->reply.location;
	if (outcome->status != 200 || location == NULL || gdrive_url_allowed(gd, location) == 0) {
		gdrive_set_outcome(outcome, OL_BROKEN, NULL);
		return;
	}

	/* What the session was opened with, to tell later whether it still fits. */
	version = gdrive_strdup(send->version != NULL ? send->version : "");
	key_cap = strlen(target->id) + 1U;
	if (target->edit != NULL)
		key_cap = strlen(target->edit->parent) + strlen(target->edit->name) + 2U;
	key = malloc(key_cap);
	if (key != NULL) {
		if (target->edit != NULL)
			(void)snprintf(key, key_cap, "%s/%s", target->edit->parent, target->edit->name);
		else
			(void)snprintf(key, key_cap, "%s", target->id);
	}
	gdrive_state_drop_session(state);
	state->url = gdrive_strdup(location);
	state->version = version;
	state->target = key;
	state->size = send->size;
	state->modified = send->modified;
	if (state->url == NULL || state->version == NULL || state->target == NULL ||
	    gdrive_state_save(send, state) != 0) {
		gdrive_state_drop_session(state);
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}
	gdrive_set_outcome(outcome, OL_DONE, NULL);
}

/* Sends one piece of the file to a session, or asks how much it has (query). */
static void
gdrive_session_put(
	const struct cl_gdrive *gd,
	struct cl_line *line,
	const struct cl_send *send,
	const char *url,
	uint64_t from,
	uint64_t end,
	int query,
	struct ol_outcome *outcome)
{
	struct ol_header header;
	char range[80];
	size_t header_count;
	uint64_t length;
	unsigned flags;
	int source;

	header_count = 1U;
	range[0] = '\0';
	source = -1;
	length = 0U;
	flags = OL_CALL_PLAIN;
	if (query != 0) {
		(void)snprintf(range, sizeof(range), "bytes */%llu", (unsigned long long)send->size);
	} else {
		flags |= OL_CALL_WRITE;
		source = send->source;
		length = end - from;

		/* An empty file is a single request without a range. */
		if (send->size == 0ULL)
			header_count = 0U;
		else
			(void)snprintf(range, sizeof(range), "bytes %llu-%llu/%llu",
				       (unsigned long long)from,
				       (unsigned long long)(end - 1ULL),
				       (unsigned long long)send->size);
	}
	header.name = "Content-Range";
	header.value = range;

	gdrive_send_request(gd, line, "PUT", url, NULL, 0U, &header, header_count,
			    source, from, length, flags, gdrive_classify_upload, outcome);
}

/* Reads "bytes=0-N" of a 308 answer; no Range means nothing was received. */
static int
gdrive_range_next(
	const char *range,
	uint64_t *next)
{
	const char *digit;
	uint64_t last;

	*next = 0U;
	if (range[0] == '\0')
		return 0;
	if (strncmp(range, "bytes=0-", 8U) != 0)
		return EINVAL;

	digit = range + 8;
	if (*digit == '\0')
		return EINVAL;
	last = 0U;
	while (*digit >= '0' && *digit <= '9') {
		if (last > (UINT64_MAX - 10U) / 10U)
			return EINVAL;
		last = last * 10U + (uint64_t)(*digit - '0');
		digit++;
	}
	if (*digit != '\0')
		return EINVAL;

	*next = last + 1U;
	return 0;
}

/*
 * Sends the bytes of a file through a resumable session, continuing a saved
 * one.  The place to go on from is always the one the service states.  Before
 * the last piece the caller's version check runs, so a change made at the
 * service meanwhile is not overwritten.
 */
static void
gdrive_upload(
	struct cl_gdrive *gd,
	struct cl_line *line,
	const struct gdrive_target *target,
	const struct cl_send *send,
	struct gdrive_state *state,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	uint64_t position;
	uint64_t next;
	uint64_t end;
	uint64_t round;
	uint64_t limit;
	unsigned sessions;
	unsigned queries;
	unsigned stuck;
	int known;
	int query;
	int result;

	position = 0U;
	known = 0;
	sessions = 0U;
	queries = 0U;
	stuck = 0U;
	limit = send->size / GDRIVE_CHUNK + 64U;

	for (round = 0U; round < limit; round++) {
		if (state->url == NULL) {
			/* A second new session is the last: the outcome of the first stands. */
			if (sessions >= GDRIVE_SESSIONS_MAX) {
				if (outcome->kind == OL_DONE)
					gdrive_set_outcome(outcome, OL_UNKNOWN, NULL);
				return;
			}
			sessions++;
			gdrive_session_start(gd, line, target, send, state, outcome);
			if (outcome->kind != OL_DONE) {
				if (target->edit != NULL && outcome->status == 409) {
					gdrive_made_before(gd, line, target->id, target->edit, send, item, outcome);
					if (outcome->kind == OL_MISSING) {
						(void)send->save(send->context, NULL);
						gdrive_set_outcome(outcome, OL_CONFLICT, "exists");
					}
				}
				return;
			}
			position = 0U;
			known = 1;
			stuck = 0U;
		}

		query = known != 0 ? 0 : 1;
		if (query != 0) {
			gdrive_session_put(gd, line, send, state->url, 0U, 0U, 1, outcome);
		} else {
			end = position + GDRIVE_CHUNK;
			if (end > send->size)
				end = send->size;

			/* Looks at the file once more before the piece that replaces it. */
			if (end == send->size && send->last != NULL) {
				result = send->last(send->context);
				if (result == ESTALE) {
					gdrive_set_outcome(outcome, OL_CONFLICT, NULL);
					return;
				}
				if (result != 0) {
					gdrive_set_outcome(outcome, OL_FAILED, NULL);
					return;
				}
			}
			gdrive_session_put(gd, line, send, state->url, position, end, 0, outcome);
		}

		if (outcome->kind == OL_DONE && outcome->status == 308) {
			/* The service's Range says where to go on, not what was sent. */
			if (gdrive_range_next(outcome->reply.range, &next) != 0 || next > send->size) {
				gdrive_set_outcome(outcome, OL_BROKEN, NULL);
				return;
			}
			if (send->progress != NULL && send->progress(send->context, next) != 0) {
				gdrive_set_outcome(outcome, OL_FAILED, NULL);
				return;
			}
			if (query == 0) {
				if (next <= position)
					stuck++;
				else
					stuck = 0U;
				if (stuck >= GDRIVE_STUCK_MAX) {
					gdrive_set_outcome(outcome, OL_BROKEN, NULL);
					return;
				}
			}
			position = next;
			known = 1;

			/* Every byte is there but the session did not end: ask, then start again. */
			if (send->size > 0U && position >= send->size) {
				if (query != 0) {
					gdrive_state_drop_session(state);
					if (gdrive_state_save(send, state) != 0) {
						gdrive_set_outcome(outcome, OL_FAILED, NULL);
						return;
					}
				} else {
					known = 0;
				}
			}
			continue;
		}

		if (outcome->kind == OL_DONE) {
			if (send->progress != NULL)
				(void)send->progress(send->context, send->size);
			gdrive_finish(gd, line, target->id, 0, send->size, item, outcome);

			/*
			 * The service keeps a file's bytes as sent, so other
			 * bytes in the answer are a later writer's.
			 */
			if (outcome->kind == OL_DONE && gdrive_other_bytes(item, send->version) != 0) {
				cl_item_clear(item);
				if (target->edit == NULL) {
					gdrive_set_outcome(outcome, OL_CONFLICT, NULL);
				} else if (send->save == NULL || send->save(send->context, NULL) != 0) {
					gdrive_set_outcome(outcome, OL_FAILED, NULL);
				} else {
					gdrive_set_outcome(outcome, OL_CONFLICT, "exists");
				}
			}
			return;
		}

		/* A session the service forgot: the file may have arrived before. */
		if (outcome->status == 404 || outcome->status == 410) {
			if (gdrive_session_lost(gd, line, target, send, item, outcome) != 0)
				return;
		} else if (target->edit != NULL && outcome->status == 409) {
			gdrive_made_before(gd, line, target->id, target->edit, send, item, outcome);
			if (outcome->kind == OL_MISSING) {
				(void)send->save(send->context, NULL);
				gdrive_set_outcome(outcome, OL_CONFLICT, "exists");
			}
			return;
		} else if (outcome->kind == OL_REFUSED && outcome->status >= 400 && outcome->status < 500) {
			/* Any other refusal of the session: a new one, once. */
		} else if (query == 0 && (outcome->kind == OL_UNKNOWN || outcome->kind == OL_BROKEN)) {
			/* The answer was lost: ask what arrived before sending more. */
			queries++;
			if (queries > GDRIVE_QUERIES_MAX)
				return;
			known = 0;
			continue;
		} else {
			return;
		}

		/* Opens a new session in the next round. */
		gdrive_state_drop_session(state);
		if (gdrive_state_save(send, state) != 0) {
			gdrive_set_outcome(outcome, OL_FAILED, NULL);
			return;
		}
	}

	gdrive_set_outcome(outcome, OL_UNKNOWN, NULL);
}

/* Makes a new folder or file under an id saved before the first request. */
static void
gdrive_make(
	void *remote,
	struct cl_line *line,
	const struct cl_edit *edit,
	struct cl_send *send,
	char id[1025],
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	struct gdrive_state state;
	struct gdrive_target target;
	struct ol_header header;
	struct cl_item found;
	char found_id[1025];
	char *new_id;
	char *body;
	char *url;
	size_t body_length;
	size_t key_length;
	int gone;
	int stale;
	int error;

	gd = (struct cl_gdrive *)remote;
	id[0] = '\0';
	memset(item, 0, sizeof(*item));
	if (gd == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    edit == NULL || send == NULL || edit->parent == NULL || edit->parent[0] == '\0' ||
	    edit->name == NULL || edit->name[0] == '\0') {
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}
	if (gdrive_state_load(send, &state) != 0) {
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}
	ol_outcome_clear(outcome);

	/* An earlier try may have made it already. */
	if (state.id != NULL) {
		gdrive_made_before(gd, line, state.id, edit, send, item, outcome);
		if (outcome->kind != OL_MISSING) {
			if (outcome->kind == OL_DONE)
				(void)snprintf(id, 1025U, "%s", state.id);
			goto done;
		}
	}

	if (gdrive_folder_gone(gd, line, edit->parent, &gone, outcome) != 0)
		goto done;
	if (gone != 0) {
		gdrive_set_outcome(outcome, OL_REFUSED, "gone");
		goto done;
	}

	/* The service allows two things of one name; the engine decides what they are. */
	memset(&found, 0, sizeof(found));
	ol_outcome_clear(outcome);
	gdrive_child(gd, line, edit->parent, edit->name, found_id, &found, outcome);
	if (outcome->kind == OL_DONE) {
		cl_item_clear(&found);
		gdrive_set_outcome(outcome, OL_CONFLICT, "exists");
		goto done;
	}
	if (outcome->kind != OL_MISSING)
		goto done;

	/* The id is committed before any request that makes something under it. */
	if (state.id == NULL) {
		if (gdrive_take_id(gd, line, &new_id, outcome) != 0)
			goto done;
		state.id = new_id;
		if (gdrive_state_save(send, &state) != 0) {
			gdrive_set_outcome(outcome, OL_FAILED, NULL);
			goto done;
		}
	}

	if (edit->folder != 0 || send->size == 0ULL) {
		body = NULL;
		url = NULL;
		error = gdrive_body(state.id, edit->name, edit->parent,
				    edit->folder != 0 ? GDRIVE_FOLDER_MIME : "application/octet-stream",
				    send->modified, 0, &body, &body_length);
		if (error == 0)
			error = gdrive_file_url(gd, "/drive/v3/files", NULL, NULL, GDRIVE_FILE_FIELDS, &url);
		if (error != 0) {
			free(body);
			free(url);
			gdrive_set_outcome(outcome, OL_FAILED, NULL);
			goto done;
		}
		header.name = "Content-Type";
		header.value = "application/json; charset=UTF-8";
		gdrive_send_request(gd, line, "POST", url, body, body_length, &header, 1U,
				    -1, 0U, 0U, OL_CALL_WRITE, gdrive_classify_common, outcome);
		free(body);
		free(url);
		if (outcome->kind == OL_DONE) {
			gdrive_finish(gd, line, state.id, edit->folder, 0U, item, outcome);
		} else if (outcome->status == 409) {
			gdrive_made_before(gd, line, state.id, edit, send, item, outcome);
			if (outcome->kind == OL_MISSING) {
				(void)send->save(send->context, NULL);
				gdrive_set_outcome(outcome, OL_CONFLICT, "exists");
			}
		}
	} else {
		/* A saved session is continued only when it makes exactly this file. */
		key_length = strlen(edit->parent);
		stale = send->restart != 0 || state.version == NULL || state.target == NULL ||
			send->version == NULL || strcmp(state.version, send->version) != 0 ||
			state.size != send->size || state.modified != send->modified ||
			strncmp(state.target, edit->parent, key_length) != 0 ||
			state.target[key_length] != '/' || strcmp(state.target + key_length + 1, edit->name) != 0;
		if (state.url != NULL && stale != 0)
			gdrive_state_drop_session(&state);

		memset(&target, 0, sizeof(target));
		target.id = state.id;
		target.edit = edit;
		gdrive_upload(gd, line, &target, send, &state, item, outcome);
	}

	/* A missing folder under the new thing is what the user can act on. */
	if (outcome->kind == OL_MISSING) {
		if (gdrive_folder_gone(gd, line, edit->parent, &gone, outcome) != 0)
			goto done;
		gdrive_set_outcome(outcome, gone != 0 ? OL_REFUSED : OL_BROKEN, gone != 0 ? "gone" : NULL);
		goto done;
	}
	if (outcome->kind == OL_DONE)
		(void)snprintf(id, 1025U, "%s", state.id);

done:
	gdrive_write_words(outcome);
	gdrive_state_clear(&state);
}

/* Sends new bytes of an existing file; the version check is the caller's. */
static void
gdrive_content(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *seen,
	struct cl_send *send,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	struct gdrive_state state;
	struct gdrive_target target;
	int stale;

	gd = (struct cl_gdrive *)remote;
	memset(item, 0, sizeof(*item));
	if (gd == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    id == NULL || id[0] == '\0' || send == NULL) {
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}
	if (gdrive_state_load(send, &state) != 0) {
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}
	ol_outcome_clear(outcome);

	/*
	 * A session is continued only for the same bytes into the same file;
	 * an empty file always takes a new one.
	 */
	stale = send->restart != 0 || send->size == 0ULL || state.version == NULL || state.target == NULL ||
		send->version == NULL || strcmp(state.version, send->version) != 0 ||
		state.size != send->size || state.modified != send->modified ||
		strcmp(state.target, id) != 0;
	if (state.url != NULL && stale != 0)
		gdrive_state_drop_session(&state);

	memset(&target, 0, sizeof(target));
	target.id = id;
	target.seen = seen;
	gdrive_upload(gd, line, &target, send, &state, item, outcome);

	/* A file that is gone differs from the one the change began from. */
	if (outcome->kind == OL_MISSING)
		gdrive_set_outcome(outcome, OL_CONFLICT, NULL);

	gdrive_write_words(outcome);
	gdrive_state_clear(&state);
}

/*
 * Renames, moves, or sets the time of one thing, sending only what differs.
 * The service allows two things of one name, so a name already in use is not
 * refused: both stay.
 */
static void
gdrive_change(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *seen,
	const struct cl_edit *edit,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	struct ol_header header;
	const char *name;
	char *enc_new;
	char *enc_old;
	char *query;
	char *url;
	char *body;
	size_t body_length;
	size_t cap;
	int64_t modified;
	int moves;
	int gone;
	int error;

	gd = (struct cl_gdrive *)remote;
	memset(item, 0, sizeof(*item));
	if (gd == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    id == NULL || id[0] == '\0' || seen == NULL || edit == NULL) {
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}
	ol_outcome_clear(outcome);

	moves = edit->parent != NULL && edit->parent[0] != '\0' && seen->parent != NULL &&
		strcmp(edit->parent, seen->parent) != 0;
	name = NULL;
	if (edit->name != NULL && edit->name[0] != '\0' &&
	    (seen->name == NULL || strcmp(edit->name, seen->name) != 0))
		name = edit->name;
	modified = -1;
	if (edit->modified >= 0 && edit->modified != seen->modified)
		modified = edit->modified;

	if (moves == 0 && name == NULL && modified < 0) {
		gdrive_item(gd, line, id, item, outcome);
		return;
	}

	/* A folder that is gone would take the thing into the trash with it. */
	if (moves != 0) {
		if (gdrive_folder_gone(gd, line, edit->parent, &gone, outcome) != 0)
			goto done;
		if (gone != 0) {
			gdrive_set_outcome(outcome, OL_REFUSED, "gone");
			goto done;
		}
	}

	enc_new = NULL;
	enc_old = NULL;
	query = NULL;
	url = NULL;
	body = NULL;
	error = 0;
	if (moves != 0) {
		error = gdrive_url_encode(edit->parent, &enc_new);
		if (error == 0)
			error = gdrive_url_encode(seen->parent, &enc_old);
		if (error == 0) {
			cap = 40U + strlen(enc_new) + strlen(enc_old);
			query = malloc(cap);
			if (query == NULL)
				error = ENOMEM;
			else
				(void)snprintf(query, cap, "addParents=%s&removeParents=%s", enc_new, enc_old);
		}
	}
	if (error == 0)
		error = gdrive_file_url(gd, "/drive/v3/files", id, query, GDRIVE_FILE_FIELDS, &url);
	if (error == 0)
		error = gdrive_body(NULL, name, NULL, NULL, modified, 0, &body, &body_length);
	free(enc_new);
	free(enc_old);
	free(query);
	if (error != 0) {
		free(url);
		free(body);
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}

	header.name = "Content-Type";
	header.value = "application/json; charset=UTF-8";
	gdrive_send_request(gd, line, "PATCH", url, body, body_length, &header, 1U,
			    -1, 0U, 0U, OL_CALL_WRITE, gdrive_classify_common, outcome);
	free(url);
	free(body);

	if (outcome->kind == OL_DONE) {
		gdrive_finish(gd, line, id, seen->kind == (unsigned)CL_FOLDER ? 1 : 0, seen->size, item, outcome);
	} else if (outcome->kind == OL_MISSING && moves != 0) {
		/* Either the thing or the new folder is gone; the folder is looked at. */
		if (gdrive_folder_gone(gd, line, edit->parent, &gone, outcome) != 0)
			goto done;
		gdrive_set_outcome(outcome, gone != 0 ? OL_REFUSED : OL_MISSING, gone != 0 ? "gone" : NULL);
	}

done:
	gdrive_write_words(outcome);
}

/* Moves one thing into the service's trash; the version check is the caller's. */
static void
gdrive_bin(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *seen,
	struct ol_outcome *outcome)
{
	struct cl_gdrive *gd;
	struct ol_header header;
	struct mj_value *root;
	char *url;
	char *body;
	size_t body_length;
	int trashed;
	int error;

	(void)seen;
	gd = (struct cl_gdrive *)remote;
	if (gd == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    id == NULL || id[0] == '\0') {
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}
	ol_outcome_clear(outcome);

	url = NULL;
	body = NULL;
	error = gdrive_file_url(gd, "/drive/v3/files", id, NULL, "id,trashed", &url);
	if (error == 0)
		error = gdrive_body(NULL, NULL, NULL, NULL, -1, 1, &body, &body_length);
	if (error != 0) {
		free(url);
		free(body);
		gdrive_set_outcome(outcome, OL_FAILED, NULL);
		return;
	}

	header.name = "Content-Type";
	header.value = "application/json; charset=UTF-8";
	gdrive_send_request(gd, line, "PATCH", url, body, body_length, &header, 1U,
			    -1, 0U, 0U, OL_CALL_WRITE, gdrive_classify_common, outcome);
	free(url);
	free(body);
	if (outcome->kind != OL_DONE) {
		gdrive_write_words(outcome);
		return;
	}

	/* Only an answer that says it is in the trash ends the change. */
	root = NULL;
	trashed = 0;
	if (outcome->reply.body != NULL &&
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) == 0 &&
	    root->type == MJ_OBJECT)
		(void)ol_json_boolean(root, "trashed", &trashed);
	mj_free(root);
	gdrive_set_outcome(outcome, trashed != 0 ? OL_DONE : OL_BROKEN, NULL);
}

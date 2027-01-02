/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Microsoft Graph OneDrive adapter implementing struct cl_remote
 * (onedrive.h): the adapter itself and its reading callbacks.  The writing
 * callbacks are in onedrive-write.c.
 */

#include "userland/desktop/cloudsync/onedrive.h"
#include "userland/desktop/cloudsync/onedrive-internal.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"

#define ONEDRIVE_DEFAULT_BASE	"https://graph.microsoft.com/v1.0"
#define ONEDRIVE_FALLBACK_URL	"https://onedrive.live.com/"
#define ONEDRIVE_DL_TTL_MS	300000LL
#define ONEDRIVE_DL_CACHE_MAX	512U
#define ONEDRIVE_CHUNK_DEFAULT	(8ULL * 1024ULL * 1024ULL)
#define ONEDRIVE_SIZE_MAX	(1ULL << 53)

/*
 * Short-lived in-memory download URL cache entry keyed by item identifier.
 *
 * Entries live at most five minutes and are never persisted or logged.
 */
struct onedrive_dl_entry {
	char *id;
	char *url;
	int64_t expires_at;
	int64_t last_used;
};

static int64_t onedrive_now_ms(const struct cl_onedrive *od);
static int onedrive_ascii_lower(int ch);
static int onedrive_ascii_ieq(const char *left, const char *right);
static int onedrive_is_json_null(const struct mj_value *val);
static const char *onedrive_pick_web_url(const char *primary, const char *secondary);
static int onedrive_extract_deep_code(const struct ol_reply *reply, char *code_out, size_t room);
static unsigned onedrive_classify_hook(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static void onedrive_cache_put(struct cl_onedrive *od, const char *id, const char *url);
static int onedrive_cache_get(struct cl_onedrive *od, const char *id, char **url_out);
static void onedrive_cache_drop(struct cl_onedrive *od, const char *id);
static void onedrive_remember_root(struct cl_onedrive *od, const char *root_id);
static int onedrive_resolve_parent(struct cl_onedrive *od, struct mj_value *obj, char *out, size_t room);
static int onedrive_parse_timestamp(struct mj_value *obj, const char *key, int64_t *sec_out, int *bad_type);
static void onedrive_fetch_item(struct cl_onedrive *od, struct cl_line *line, const char *id, struct cl_item *item_out, char **dl_url_out, struct ol_outcome *outcome);
static void onedrive_find_url(struct cl_onedrive *od, struct cl_line *line, const char *id, char **dl_url_out, struct ol_outcome *outcome);
static void onedrive_page_clear_local(struct ol_page *page);

static void onedrive_root(void *remote, struct cl_line *line, char id[1025], struct ol_outcome *outcome);
static void onedrive_page(void *remote, struct cl_line *line, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void onedrive_item(void *remote, struct cl_line *line, const char *id, struct cl_item *item, struct ol_outcome *outcome);
static void onedrive_child(void *remote, struct cl_line *line, const char *parent, const char *name, char id[1025], struct cl_item *item, struct ol_outcome *outcome);
static void onedrive_empty(void *remote, struct cl_line *line, const char *id, int *empty, struct ol_outcome *outcome);
static void onedrive_read(void *remote, struct cl_line *line, const char *id, const struct cl_item *item, uint64_t offset, uint64_t length, int (*sink)(void *context, uint64_t offset, const void *bytes, size_t length), void *context, struct ol_outcome *outcome);
static void onedrive_space(void *remote, struct cl_line *line, uint64_t *total, uint64_t *left, struct ol_outcome *outcome);

/*
 * Static OneDrive adapter vtable wired into cl_account_options.
 */
static const struct cl_remote onedrive_vtable = {
	"onedrive",
	CL_NAMES_ONEDRIVE,
	'q',
	1,
	onedrive_root,
	onedrive_page,
	onedrive_item,
	onedrive_child,
	onedrive_empty,
	onedrive_read,
	cl_onedrive_make,
	cl_onedrive_content,
	cl_onedrive_change,
	cl_onedrive_bin,
	onedrive_space
};

/*
 * Allocates and initializes a OneDrive remote service adapter.
 *
 * Returns 0 on success or an errno value on failure.
 */
int
cl_onedrive_open(
	const struct cl_onedrive_options *options,
	struct cl_onedrive **onedrive)
{
	struct cl_onedrive *od;
	const char *base;
	size_t base_len;
	int error;

	/* Validates arguments and clears the output pointer. */
	if (onedrive == NULL)
		return EINVAL;
	*onedrive = NULL;

	base = ONEDRIVE_DEFAULT_BASE;
	if (options != NULL && options->base != NULL && options->base[0] != '\0')
		base = options->base;

	/* Allocates the adapter handle and strips any trailing slash from base. */
	od = calloc(1U, sizeof(*od));
	if (od == NULL)
		return ENOMEM;

	base_len = strlen(base);
	while (base_len > 0U && base[base_len - 1U] == '/')
		base_len--;
	if (base_len == 0U) {
		free(od);
		return EINVAL;
	}
	od->base = malloc(base_len + 1U);
	if (od->base == NULL) {
		free(od);
		return ENOMEM;
	}
	memcpy(od->base, base, base_len);
	od->base[base_len] = '\0';

	if (options != NULL)
		od->now_mono = options->now_mono;

	/* Initializes the mutex protecting root_id and the download URL cache. */
	error = pthread_mutex_init(&od->lock, NULL);
	if (error != 0) {
		free(od->base);
		free(od);
		return error;
	}
	od->lock_ready = 1;

	*onedrive = od;

	/* Succeeded: caller owns the adapter until cl_onedrive_close. */
	return 0;
}

/*
 * Releases all memory and cached download URLs held by onedrive.
 */
void
cl_onedrive_close(
	struct cl_onedrive *onedrive)
{
	size_t index;

	/* Ignores a NULL handle safely. */
	if (onedrive == NULL)
		return;

	/* Releases cached download URLs without leaving strings in memory. */
	for (index = 0U; index < onedrive->dl_count; index++) {
		free(onedrive->dl_cache[index].id);
		free(onedrive->dl_cache[index].url);
	}
	free(onedrive->dl_cache);

	if (onedrive->lock_ready != 0)
		(void)pthread_mutex_destroy(&onedrive->lock);
	free(onedrive->base);
	free(onedrive);
}

/*
 * Returns the static cl_remote vtable for OneDrive.
 */
const struct cl_remote *
cl_onedrive_remote(void)
{
	/* Returns the immutable OneDrive vtable. */
	return &onedrive_vtable;
}

/*
 * Percent-encodes one URL path segment according to RFC 3986.
 */
int
cl_onedrive_encode_component(
	const char *src,
	char *dst,
	size_t room,
	int allow_bang)
{
	static const char hex[] = "0123456789ABCDEF";
	size_t index;
	size_t out;
	unsigned char ch;
	int keep;

	if (src == NULL || dst == NULL || room == 0U)
		return EINVAL;

	/* Encodes every byte outside RFC 3986 unreserved characters (and optional '!'). */
	out = 0U;
	for (index = 0U; src[index] != '\0'; index++) {
		ch = (unsigned char)src[index];
		keep = 0;
		if ((ch >= 'A' && ch <= 'Z') ||
		    (ch >= 'a' && ch <= 'z') ||
		    (ch >= '0' && ch <= '9') ||
		    ch == '-' || ch == '.' || ch == '_' || ch == '~') {
			keep = 1;
		} else if (allow_bang != 0 && ch == '!') {
			keep = 1;
		}

		if (keep != 0) {
			if (out + 1U >= room)
				return EMSGSIZE;
			dst[out++] = (char)ch;
		} else {
			if (out + 3U >= room)
				return EMSGSIZE;
			dst[out++] = '%';
			dst[out++] = hex[(ch >> 4) & 0x0fU];
			dst[out++] = hex[ch & 0x0fU];
		}
	}
	dst[out] = '\0';

	/* Succeeded: encoded component fits within room. */
	return 0;
}

/*
 * Formats od->base + suffix into out while checking OL_HTTP_URL_MAX.
 */
int
cl_onedrive_format_url(
	const struct cl_onedrive *od,
	const char *suffix,
	char *out,
	size_t room)
{
	int written;

	if (od == NULL || od->base == NULL || suffix == NULL || out == NULL || room == 0U)
		return EINVAL;

	written = snprintf(out, room, "%s%s", od->base, suffix);
	if (written < 0 || (size_t)written >= room || (size_t)written > OL_HTTP_URL_MAX)
		return EMSGSIZE;

	/* Succeeded: full URL formatted safely. */
	return 0;
}

/*
 * Validates that text is an https:// URL without control characters.
 */
int
cl_onedrive_valid_https_url(
	const char *text,
	size_t max_len)
{
	size_t len;
	size_t index;
	unsigned char ch;

	if (text == NULL || text[0] == '\0')
		return 0;
	len = strlen(text);
	if (len > max_len || len < 8U)
		return 0;
	if (strncmp(text, "https://", 8U) != 0)
		return 0;

	/* Rejects ASCII control characters, DEL, and whitespace in URLs. */
	for (index = 0U; index < len; index++) {
		ch = (unsigned char)text[index];
		if (ch <= 0x20U || ch >= 0x7fU)
			return 0;
	}

	/* Accepted as a safe https:// URL. */
	return 1;
}

/*
 * Executes call through ol_session_call and normalizes OneDrive error words.
 */
void
cl_onedrive_call(
	struct cl_line *line,
	struct ol_call *call,
	int item_scoped,
	struct ol_outcome *outcome)
{
	char deep[65];

	call->classify = onedrive_classify_hook;
	if (call->request.cancel == NULL && line->cancel != NULL)
		call->request.cancel = line->cancel;

	/* Tells the line's owner of the bytes as they arrive. */
	call->request.progress = line->progress;
	call->request.context = line->progress_context;
	ol_session_call(line->session, line->http, call, outcome);

	if (outcome->kind == OL_CANCELLED)
		return;

	/* Applies deepest innerError code when nested deeper than one level. */
	if (onedrive_extract_deep_code(&outcome->reply, deep, sizeof(deep)) != 0 &&
	    strcmp(deep, outcome->word) != 0) {
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", deep);
	}

	/* Maps Graph error codes and statuses onto desktop vocabulary words. */
	if (item_scoped != 0 &&
	    (outcome->kind == OL_DENIED || outcome->status == 403) &&
	    onedrive_ascii_ieq(outcome->word, "accessDenied") != 0) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "read_only");
		return;
	}

	if (outcome->kind == OL_FULL || outcome->status == 507 ||
	    onedrive_ascii_ieq(outcome->word, "quotaLimitReached") != 0) {
		outcome->kind = OL_FULL;
		(void)snprintf(outcome->word, sizeof(outcome->word), "full");
		return;
	}

	if (outcome->status == 423 ||
	    onedrive_ascii_ieq(outcome->word, "resourceLocked") != 0) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "locked");
		return;
	}

	if (outcome->kind == OL_CONFLICT || outcome->status == 409 ||
	    onedrive_ascii_ieq(outcome->word, "nameAlreadyExists") != 0) {
		if (onedrive_ascii_ieq(outcome->word, "nameAlreadyExists") != 0 ||
		    outcome->status == 409) {
			outcome->kind = OL_CONFLICT;
			(void)snprintf(outcome->word, sizeof(outcome->word), "exists");
		}
	}
}

/*
 * Validates and converts one Graph driveItem JSON object into struct cl_item.
 */
int
cl_onedrive_parse_item(
	struct cl_onedrive *od,
	struct mj_value *obj,
	char id_out[1025],
	struct cl_item *item_out,
	char **dl_url_out,
	int *is_root_out,
	int *is_deleted_out,
	int *invalid_out)
{
	struct mj_value *id_val;
	struct mj_value *root_val;
	struct mj_value *del_val;
	struct mj_value *name_val;
	struct mj_value *size_val;
	struct mj_value *etag_val;
	struct mj_value *pkg_val;
	struct mj_value *rem_val;
	struct mj_value *fld_val;
	struct mj_value *file_val;
	struct mj_value *mal_val;
	struct mj_value *fs_val;
	struct mj_value *hashes_val;
	struct mj_value *qxh_val;
	struct mj_value *dl_val;
	char key_chk[OL_DB_KEY_MAX + 1U];
	char parent_buf[1025];
	struct cl_item parsed;
	int64_t size_i64;
	uint64_t size_u64;
	int64_t ts_sec;
	int has_ts;
	int bad_type;
	const char *chosen_url;

	*is_root_out = 0;
	*is_deleted_out = 0;
	*invalid_out = 0;
	id_out[0] = '\0';
	if (dl_url_out != NULL)
		*dl_url_out = NULL;
	memset(&parsed, 0, sizeof(parsed));

	if (obj == NULL || obj->type != MJ_OBJECT) {
		*invalid_out = 1;
		return 0;
	}

	/* Validates id string and checks that i/drive/<id> fits OL_DB_KEY_MAX. */
	id_val = mj_get(obj, "id");
	if (id_val == NULL || id_val->type != MJ_STRING ||
	    id_val->text == NULL || id_val->text[0] == '\0' ||
	    strlen(id_val->text) > CL_ID_MAX) {
		*invalid_out = 1;
		return 0;
	}
	if (ol_key(key_chk, sizeof(key_chk), "drive", id_val->text) != 0) {
		*invalid_out = 1;
		return 0;
	}
	(void)snprintf(id_out, 1025U, "%s", id_val->text);

	/* Skips root drive items without counting them in page->skipped. */
	root_val = mj_get(obj, "root");
	if (root_val != NULL && onedrive_is_json_null(root_val) == 0) {
		if (root_val->type != MJ_OBJECT) {
			*invalid_out = 1;
			return 0;
		}
		onedrive_remember_root(od, id_out);
		*is_root_out = 1;
		return 0;
	}

	/* Marks deleted items as gone without requiring name or parentReference. */
	del_val = mj_get(obj, "deleted");
	if (del_val != NULL && onedrive_is_json_null(del_val) == 0) {
		if (del_val->type != MJ_OBJECT) {
			*invalid_out = 1;
			return 0;
		}
		*is_deleted_out = 1;
		return 0;
	}

	/* Requires a non-empty name and resolvable parent on all live items. */
	name_val = mj_get(obj, "name");
	if (name_val == NULL || name_val->type != MJ_STRING ||
	    name_val->text == NULL || name_val->text[0] == '\0' ||
	    strlen(name_val->text) > CL_NAME_MAX) {
		*invalid_out = 1;
		return 0;
	}
	if (onedrive_resolve_parent(od, obj, parent_buf, sizeof(parent_buf)) != 0) {
		*invalid_out = 1;
		return 0;
	}

	/* Validates optional byte size within 0..2^53. */
	size_u64 = 0ULL;
	size_val = mj_get(obj, "size");
	if (size_val != NULL && onedrive_is_json_null(size_val) == 0) {
		if (ol_json_integer(obj, "size", &size_i64) != 0 ||
		    size_i64 < 0 || (uint64_t)size_i64 > ONEDRIVE_SIZE_MAX) {
			*invalid_out = 1;
			return 0;
		}
		size_u64 = (uint64_t)size_i64;
	}

	/* Type-checks known facet objects before selecting item kind. */
	pkg_val = mj_get(obj, "package");
	if (pkg_val != NULL && onedrive_is_json_null(pkg_val) == 0 && pkg_val->type != MJ_OBJECT) {
		*invalid_out = 1;
		return 0;
	}
	if (onedrive_is_json_null(pkg_val) != 0)
		pkg_val = NULL;

	rem_val = mj_get(obj, "remoteItem");
	if (rem_val != NULL && onedrive_is_json_null(rem_val) == 0 && rem_val->type != MJ_OBJECT) {
		*invalid_out = 1;
		return 0;
	}
	if (onedrive_is_json_null(rem_val) != 0)
		rem_val = NULL;

	fld_val = mj_get(obj, "folder");
	if (fld_val != NULL && onedrive_is_json_null(fld_val) == 0 && fld_val->type != MJ_OBJECT) {
		*invalid_out = 1;
		return 0;
	}
	if (onedrive_is_json_null(fld_val) != 0)
		fld_val = NULL;

	file_val = mj_get(obj, "file");
	if (file_val != NULL && onedrive_is_json_null(file_val) == 0 && file_val->type != MJ_OBJECT) {
		*invalid_out = 1;
		return 0;
	}
	if (onedrive_is_json_null(file_val) != 0)
		file_val = NULL;

	mal_val = mj_get(obj, "malware");
	if (mal_val != NULL && onedrive_is_json_null(mal_val) == 0 && mal_val->type != MJ_OBJECT) {
		*invalid_out = 1;
		return 0;
	}
	if (onedrive_is_json_null(mal_val) != 0)
		mal_val = NULL;

	fs_val = mj_get(obj, "fileSystemInfo");
	if (fs_val != NULL && onedrive_is_json_null(fs_val) == 0 && fs_val->type != MJ_OBJECT) {
		*invalid_out = 1;
		return 0;
	}
	if (onedrive_is_json_null(fs_val) != 0)
		fs_val = NULL;

	etag_val = mj_get(obj, "eTag");
	if (etag_val != NULL && onedrive_is_json_null(etag_val) == 0) {
		if (etag_val->type != MJ_STRING || etag_val->text == NULL) {
			*invalid_out = 1;
			return 0;
		}
		if (strlen(etag_val->text) <= CL_ETAG_MAX) {
			parsed.etag = strdup(etag_val->text);
			if (parsed.etag == NULL)
				return ENOMEM;
		}
	}

	parsed.name = strdup(name_val->text);
	parsed.parent = strdup(parent_buf);
	if (parsed.name == NULL || parsed.parent == NULL) {
		cl_item_clear(&parsed);
		return ENOMEM;
	}
	parsed.size = size_u64;
	parsed.unsafe = (mal_val != NULL) ? 1 : 0;

	/* Selects kind, version, and web URL according to Graph facet precedence. */
	if (pkg_val != NULL) {
		parsed.kind = CL_DOCUMENT;
		chosen_url = onedrive_pick_web_url(ol_json_text(obj, "webUrl"), NULL);
		parsed.url = strdup(chosen_url);
		if (parsed.url == NULL) {
			cl_item_clear(&parsed);
			return ENOMEM;
		}
	} else if (rem_val != NULL) {
		parsed.kind = CL_SHORTCUT;
		chosen_url = onedrive_pick_web_url(ol_json_text(obj, "webUrl"),
						   ol_json_text(rem_val, "webUrl"));
		parsed.url = strdup(chosen_url);
		if (parsed.url == NULL) {
			cl_item_clear(&parsed);
			return ENOMEM;
		}
	} else if (fld_val != NULL) {
		parsed.kind = CL_FOLDER;
	} else if (file_val != NULL || mal_val != NULL) {
		const char *qxh_text;

		parsed.kind = CL_FILE;
		qxh_text = NULL;
		if (file_val != NULL) {
			hashes_val = mj_get(file_val, "hashes");
			if (hashes_val != NULL && onedrive_is_json_null(hashes_val) == 0) {
				if (hashes_val->type != MJ_OBJECT) {
					cl_item_clear(&parsed);
					*invalid_out = 1;
					return 0;
				}
				qxh_val = mj_get(hashes_val, "quickXorHash");
				if (qxh_val != NULL && onedrive_is_json_null(qxh_val) == 0) {
					if (qxh_val->type != MJ_STRING || qxh_val->text == NULL ||
					    qxh_val->text[0] == '\0' ||
					    strlen(qxh_val->text) > CL_VERSION_MAX - 2U) {
						cl_item_clear(&parsed);
						*invalid_out = 1;
						return 0;
					}
					qxh_text = qxh_val->text;
				}
			}
		}
		if (qxh_text != NULL) {
			size_t vlen;

			vlen = strlen(qxh_text) + 3U;
			parsed.version = malloc(vlen);
			if (parsed.version == NULL) {
				cl_item_clear(&parsed);
				return ENOMEM;
			}
			(void)snprintf(parsed.version, vlen, "q:%s", qxh_text);
		} else if (parsed.etag != NULL && parsed.etag[0] != '\0' &&
			   strlen(parsed.etag) <= CL_VERSION_MAX - 2U) {
			size_t vlen;

			vlen = strlen(parsed.etag) + 3U;
			parsed.version = malloc(vlen);
			if (parsed.version == NULL) {
				cl_item_clear(&parsed);
				return ENOMEM;
			}
			(void)snprintf(parsed.version, vlen, "e:%s", parsed.etag);
		}
	} else {
		parsed.kind = CL_DOCUMENT;
		chosen_url = onedrive_pick_web_url(ol_json_text(obj, "webUrl"), NULL);
		parsed.url = strdup(chosen_url);
		if (parsed.url == NULL) {
			cl_item_clear(&parsed);
			return ENOMEM;
		}
	}

	/* Extracts createdDateTime and fileSystemInfo.lastModifiedDateTime (or lastModifiedDateTime). */
	bad_type = 0;
	(void)onedrive_parse_timestamp(obj, "createdDateTime", &ts_sec, &bad_type);
	if (bad_type != 0) {
		cl_item_clear(&parsed);
		*invalid_out = 1;
		return 0;
	}
	parsed.created = ts_sec;

	has_ts = 0;
	if (fs_val != NULL) {
		has_ts = onedrive_parse_timestamp(fs_val, "lastModifiedDateTime", &ts_sec, &bad_type);
		if (bad_type != 0) {
			cl_item_clear(&parsed);
			*invalid_out = 1;
			return 0;
		}
	}
	if (has_ts == 0) {
		(void)onedrive_parse_timestamp(obj, "lastModifiedDateTime", &ts_sec, &bad_type);
		if (bad_type != 0) {
			cl_item_clear(&parsed);
			*invalid_out = 1;
			return 0;
		}
	}
	parsed.modified = ts_sec;

	/* Extracts optional pre-authenticated download URL without saving it on cl_item. */
	if (dl_url_out != NULL) {
		dl_val = mj_get(obj, "@microsoft.graph.downloadUrl");
		if (dl_val != NULL && dl_val->type == MJ_STRING &&
		    cl_onedrive_valid_https_url(dl_val->text, OL_HTTP_URL_MAX) != 0) {
			*dl_url_out = strdup(dl_val->text);
			if (*dl_url_out == NULL) {
				cl_item_clear(&parsed);
				return ENOMEM;
			}
		}
	}

	if (item_out != NULL) {
		cl_item_clear(item_out);
		*item_out = parsed;
	} else {
		cl_item_clear(&parsed);
	}

	/* Succeeded: item metadata parsed and validated. */
	return 0;
}

/* Returns monotonic milliseconds from options->now_mono or ol_clock_ms. */
static int64_t
onedrive_now_ms(
	const struct cl_onedrive *od)
{
	int64_t now;

	if (od != NULL && od->now_mono != NULL) {
		now = od->now_mono();
		return now;
	}

	now = ol_clock_ms();

	/* Returns the monotonic timestamp in milliseconds. */
	return now;
}

/* Converts one ASCII uppercase character to lowercase. */
static int
onedrive_ascii_lower(
	int ch)
{
	if (ch >= 'A' && ch <= 'Z')
		return ch + ('a' - 'A');

	/* Leaves non-uppercase bytes untouched. */
	return ch;
}

/* Compares two NUL-terminated ASCII strings case-insensitively. */
static int
onedrive_ascii_ieq(
	const char *left,
	const char *right)
{
	size_t index;
	int lch;
	int rch;

	if (left == NULL || right == NULL)
		return 0;

	/* Compares byte by byte using ASCII folding only. */
	for (index = 0U; left[index] != '\0' && right[index] != '\0'; index++) {
		lch = onedrive_ascii_lower((unsigned char)left[index]);
		rch = onedrive_ascii_lower((unsigned char)right[index]);
		if (lch != rch)
			return 0;
	}
	if (left[index] != right[index])
		return 0;

	/* Both strings matched case-insensitively. */
	return 1;
}

/* Reports 1 when val represents a JSON null literal. */
static int
onedrive_is_json_null(
	const struct mj_value *val)
{
	if (val == NULL)
		return 0;
	if (val->type == MJ_LITERAL && val->text != NULL &&
	    strcmp(val->text, "null") == 0) {
		return 1;
	}

	/* Not a JSON null literal. */
	return 0;
}

/* Selects the first valid https:// URL or falls back to onedrive.live.com. */
static const char *
onedrive_pick_web_url(
	const char *primary,
	const char *secondary)
{
	if (cl_onedrive_valid_https_url(primary, CL_URL_MAX) != 0)
		return primary;
	if (cl_onedrive_valid_https_url(secondary, CL_URL_MAX) != 0)
		return secondary;

	/* Falls back when no safe https:// webUrl was supplied. */
	return ONEDRIVE_FALLBACK_URL;
}

/* Walks Graph error.innerError to the deepest code string if present. */
static int
onedrive_extract_deep_code(
	const struct ol_reply *reply,
	char *code_out,
	size_t room)
{
	struct mj_value *root;
	struct mj_value *err_obj;
	struct mj_value *cur;
	const char *deep_code;
	const char *code_str;

	if (code_out == NULL || room == 0U)
		return 0;
	code_out[0] = '\0';
	if (reply == NULL || reply->body == NULL || reply->length == 0U)
		return 0;

	root = NULL;
	if (ol_json_parse(reply->body, reply->length, &root) != 0)
		return 0;
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		return 0;
	}

	err_obj = ol_json_object(root, "error");
	if (err_obj == NULL) {
		mj_free(root);
		return 0;
	}

	/* Walks nested innerError objects until no deeper innerError remains. */
	deep_code = ol_json_text(err_obj, "code");
	cur = ol_json_object(err_obj, "innerError");
	while (cur != NULL) {
		code_str = ol_json_text(cur, "code");
		if (code_str != NULL && code_str[0] != '\0')
			deep_code = code_str;
		cur = ol_json_object(cur, "innerError");
	}

	if (deep_code == NULL || deep_code[0] == '\0') {
		mj_free(root);
		return 0;
	}

	ol_detail_code(deep_code, code_out, room);
	mj_free(root);

	/* Reports whether a non-empty sanitized code was extracted. */
	return (code_out[0] != '\0') ? 1 : 0;
}

/* Maps Graph-specific status codes and innerError codes inside ol_session_call. */
static unsigned
onedrive_classify_hook(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	char deep[65];
	const char *eff_word;

	/* A redirect that is asked for instead of followed is the answer. */
	if (call->request.stay != 0 && reply != NULL && reply->status == 302 && reply->location != NULL)
		return OL_DONE;

	/* Uses the innermost Graph error code when deeper innerError nesting exists. */
	eff_word = word;
	if (onedrive_extract_deep_code(reply, deep, sizeof(deep)) != 0)
		eff_word = deep;

	if (eff_word != NULL && eff_word[0] != '\0') {
		if (onedrive_ascii_ieq(eff_word, "resyncChangesApplyDifferences") != 0 ||
		    onedrive_ascii_ieq(eff_word, "resyncChangesUploadDifferences") != 0) {
			return OL_MARK_GONE;
		}
		if (onedrive_ascii_ieq(eff_word, "quotaLimitReached") != 0)
			return OL_FULL;
		if (onedrive_ascii_ieq(eff_word, "resourceLocked") != 0)
			return OL_REFUSED;
		if (onedrive_ascii_ieq(eff_word, "nameAlreadyExists") != 0)
			return OL_CONFLICT;
	}

	if (reply != NULL && reply->status == 507)
		return OL_FULL;
	if (reply != NULL && reply->status == 423)
		return OL_REFUSED;

	/* Preserves session's default classification for all other replies. */
	return kind;
}

/* Stores or refreshes a short-lived downloadUrl entry in memory only. */
static void
onedrive_cache_put(
	struct cl_onedrive *od,
	const char *id,
	const char *url)
{
	int64_t now;
	size_t index;
	size_t evict_idx;
	char *dup_id;
	char *dup_url;

	if (od == NULL || id == NULL || id[0] == '\0' || url == NULL || url[0] == '\0')
		return;

	now = onedrive_now_ms(od);
	dup_url = strdup(url);
	if (dup_url == NULL)
		return;

	(void)pthread_mutex_lock(&od->lock);

	/* Updates an existing entry for id when present. */
	for (index = 0U; index < od->dl_count; index++) {
		if (strcmp(od->dl_cache[index].id, id) == 0) {
			free(od->dl_cache[index].url);
			od->dl_cache[index].url = dup_url;
			od->dl_cache[index].expires_at = now + ONEDRIVE_DL_TTL_MS;
			od->dl_cache[index].last_used = now;
			(void)pthread_mutex_unlock(&od->lock);
			return;
		}
	}

	/* Evicts the oldest entry when the bounded cache reaches capacity. */
	if (od->dl_count >= ONEDRIVE_DL_CACHE_MAX) {
		evict_idx = 0U;
		for (index = 1U; index < od->dl_count; index++) {
			if (od->dl_cache[index].last_used < od->dl_cache[evict_idx].last_used)
				evict_idx = index;
		}
		free(od->dl_cache[evict_idx].id);
		free(od->dl_cache[evict_idx].url);
		od->dl_cache[evict_idx] = od->dl_cache[od->dl_count - 1U];
		od->dl_count--;
	}

	/* Grows cache storage if needed and inserts the new entry. */
	if (od->dl_count == od->dl_cap) {
		size_t new_cap;
		struct onedrive_dl_entry *grown;

		new_cap = (od->dl_cap == 0U) ? 32U : od->dl_cap * 2U;
		if (new_cap > ONEDRIVE_DL_CACHE_MAX)
			new_cap = ONEDRIVE_DL_CACHE_MAX;
		grown = realloc(od->dl_cache, new_cap * sizeof(*grown));
		if (grown == NULL) {
			free(dup_url);
			(void)pthread_mutex_unlock(&od->lock);
			return;
		}
		od->dl_cache = grown;
		od->dl_cap = new_cap;
	}

	dup_id = strdup(id);
	if (dup_id == NULL) {
		free(dup_url);
		(void)pthread_mutex_unlock(&od->lock);
		return;
	}

	od->dl_cache[od->dl_count].id = dup_id;
	od->dl_cache[od->dl_count].url = dup_url;
	od->dl_cache[od->dl_count].expires_at = now + ONEDRIVE_DL_TTL_MS;
	od->dl_cache[od->dl_count].last_used = now;
	od->dl_count++;

	(void)pthread_mutex_unlock(&od->lock);
}

/* Retrieves a valid unexpired downloadUrl copy from memory if present. */
static int
onedrive_cache_get(
	struct cl_onedrive *od,
	const char *id,
	char **url_out)
{
	int64_t now;
	size_t index;

	*url_out = NULL;
	if (od == NULL || id == NULL || id[0] == '\0')
		return 0;

	now = onedrive_now_ms(od);
	(void)pthread_mutex_lock(&od->lock);

	for (index = 0U; index < od->dl_count; index++) {
		if (strcmp(od->dl_cache[index].id, id) != 0)
			continue;
		if (now >= od->dl_cache[index].expires_at) {
			free(od->dl_cache[index].id);
			free(od->dl_cache[index].url);
			od->dl_cache[index] = od->dl_cache[od->dl_count - 1U];
			od->dl_count--;
			break;
		}
		*url_out = strdup(od->dl_cache[index].url);
		od->dl_cache[index].last_used = now;
		(void)pthread_mutex_unlock(&od->lock);
		return (*url_out != NULL) ? 1 : 0;
	}

	(void)pthread_mutex_unlock(&od->lock);

	/* Not cached or already expired. */
	return 0;
}

/* Removes any cached downloadUrl for id after an expiry error. */
static void
onedrive_cache_drop(
	struct cl_onedrive *od,
	const char *id)
{
	size_t index;

	if (od == NULL || id == NULL || id[0] == '\0')
		return;

	(void)pthread_mutex_lock(&od->lock);

	for (index = 0U; index < od->dl_count; index++) {
		if (strcmp(od->dl_cache[index].id, id) == 0) {
			free(od->dl_cache[index].id);
			free(od->dl_cache[index].url);
			od->dl_cache[index] = od->dl_cache[od->dl_count - 1U];
			od->dl_count--;
			break;
		}
	}

	(void)pthread_mutex_unlock(&od->lock);
}

/* Records the drive root identifier when discovered from root or delta. */
static void
onedrive_remember_root(
	struct cl_onedrive *od,
	const char *root_id)
{
	if (od == NULL || root_id == NULL || root_id[0] == '\0')
		return;
	if (strlen(root_id) >= sizeof(od->root_id))
		return;

	(void)pthread_mutex_lock(&od->lock);

	if (od->root_id[0] == '\0')
		(void)snprintf(od->root_id, sizeof(od->root_id), "%s", root_id);

	(void)pthread_mutex_unlock(&od->lock);
}

/* Resolves parentReference.id, falling back to root_id only for "/root:" paths. */
static int
onedrive_resolve_parent(
	struct cl_onedrive *od,
	struct mj_value *obj,
	char *out,
	size_t room)
{
	struct mj_value *pref;
	struct mj_value *pid_val;
	struct mj_value *path_val;
	const char *path_str;
	size_t path_len;
	int is_root_path;

	if (room == 0U)
		return EINVAL;
	out[0] = '\0';

	pref = mj_get(obj, "parentReference");
	if (pref == NULL || onedrive_is_json_null(pref) != 0 || pref->type != MJ_OBJECT)
		return EINVAL;

	/* Uses explicit parentReference.id when present and valid. */
	pid_val = mj_get(pref, "id");
	if (pid_val != NULL && onedrive_is_json_null(pid_val) == 0) {
		if (pid_val->type != MJ_STRING || pid_val->text == NULL ||
		    pid_val->text[0] == '\0' || strlen(pid_val->text) > CL_ID_MAX ||
		    strlen(pid_val->text) + 1U > room) {
			return EINVAL;
		}
		(void)snprintf(out, room, "%s", pid_val->text);
		return 0;
	}

	/* Allows missing parentReference.id only when parentReference.path names root. */
	is_root_path = 0;
	path_val = mj_get(pref, "path");
	if (path_val != NULL && onedrive_is_json_null(path_val) == 0) {
		if (path_val->type != MJ_STRING || path_val->text == NULL)
			return EINVAL;
		path_str = path_val->text;
		path_len = strlen(path_str);
		if (strcmp(path_str, "/drive/root:") == 0 ||
		    (path_len >= 6U && strcmp(path_str + path_len - 6U, "/root:") == 0)) {
			is_root_path = 1;
		}
	}
	if (is_root_path == 0)
		return EINVAL;

	(void)pthread_mutex_lock(&od->lock);
	if (od->root_id[0] != '\0' && strlen(od->root_id) + 1U <= room)
		(void)snprintf(out, room, "%s", od->root_id);
	(void)pthread_mutex_unlock(&od->lock);

	if (out[0] == '\0')
		return EINVAL;

	/* Succeeded: parent identifier resolved. */
	return 0;
}

/* Parses an optional RFC 3339 timestamp field, flagging non-string JSON values. */
static int
onedrive_parse_timestamp(
	struct mj_value *obj,
	const char *key,
	int64_t *sec_out,
	int *bad_type)
{
	struct mj_value *val;
	int64_t sec;
	int nsec;
	int error;

	*sec_out = 0;
	*bad_type = 0;
	if (obj == NULL || key == NULL)
		return 0;

	val = mj_get(obj, key);
	if (val == NULL || onedrive_is_json_null(val) != 0)
		return 0;
	if (val->type != MJ_STRING || val->text == NULL) {
		*bad_type = 1;
		return 0;
	}

	sec = 0;
	nsec = 0;
	error = ol_json_time(val->text, &sec, &nsec);
	if (error != 0)
		return 0;

	*sec_out = sec;

	/* Succeeded: timestamp parsed into *sec_out. */
	return 1;
}

/* Fetches one driveItem by id including @microsoft.graph.downloadUrl and caches the URL. */
static void
onedrive_fetch_item(
	struct cl_onedrive *od,
	struct cl_line *line,
	const char *id,
	struct cl_item *item_out,
	char **dl_url_out,
	struct ol_outcome *outcome)
{
	char enc_id[OL_HTTP_URL_MAX];
	char suffix[OL_HTTP_URL_MAX];
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	struct mj_value *root;
	char parsed_id[1025];
	char *dl_url;
	int is_root;
	int is_deleted;
	int invalid;
	int error;

	if (dl_url_out != NULL)
		*dl_url_out = NULL;
	if (item_out != NULL)
		cl_item_clear(item_out);

	if (cl_onedrive_encode_component(id, enc_id, sizeof(enc_id), 1) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	if (snprintf(suffix, sizeof(suffix),
		     "/me/drive/items/%s?%s,@microsoft.graph.downloadUrl",
		     enc_id,
		     CL_ONEDRIVE_SELECT) >= (int)sizeof(suffix)) {
		outcome->kind = OL_FAILED;
		return;
	}
	if (cl_onedrive_format_url(od, suffix, url, sizeof(url)) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	call.cost = 1U;

	cl_onedrive_call(line, &call, 1, outcome);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_reply_clear(&outcome->reply);
		outcome->kind = OL_BROKEN;
		return;
	}
	ol_reply_clear(&outcome->reply);

	dl_url = NULL;
	is_root = 0;
	is_deleted = 0;
	invalid = 0;
	error = cl_onedrive_parse_item(od,
				    root,
				    parsed_id,
				    item_out,
				    &dl_url,
				    &is_root,
				    &is_deleted,
				    &invalid);
	mj_free(root);
	if (error != 0) {
		free(dl_url);
		outcome->kind = OL_FAILED;
		return;
	}
	if (is_deleted != 0) {
		free(dl_url);
		outcome->kind = OL_MISSING;
		return;
	}
	if (is_root != 0 || invalid != 0) {
		free(dl_url);
		outcome->kind = OL_BROKEN;
		return;
	}

	if (dl_url != NULL)
		onedrive_cache_put(od, parsed_id, dl_url);
	if (dl_url_out != NULL)
		*dl_url_out = dl_url;
	else
		free(dl_url);
}

/*
 * Finds the pre-authenticated address of a file's bytes and caches it: the
 * item's @microsoft.graph.downloadUrl, or, as the service may leave that out of
 * a selection, where /content redirects to.  The redirect is not followed here,
 * so that the address gets the Range and never the credential.
 */
static void
onedrive_find_url(
	struct cl_onedrive *od,
	struct cl_line *line,
	const char *id,
	char **dl_url_out,
	struct ol_outcome *outcome)
{
	char enc_id[3U * 1024U + 1U];
	char suffix[sizeof(enc_id) + 64U];
	char url[OL_HTTP_URL_MAX + 1U];
	struct cl_item fetched;
	struct ol_call call;
	int unsafe;
	int valid;

	/* The item says whether its bytes are handed over, and maybe where they are. */
	memset(&fetched, 0, sizeof(fetched));
	onedrive_fetch_item(od, line, id, &fetched, dl_url_out, outcome);
	unsafe = fetched.unsafe;
	cl_item_clear(&fetched);
	if (outcome->kind != OL_DONE)
		return;
	if (unsafe != 0) {
		free(*dl_url_out);
		*dl_url_out = NULL;
		outcome->kind = OL_DENIED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "unsafe");
		return;
	}
	if (*dl_url_out != NULL)
		return;

	/* Asks where the content is. */
	if (cl_onedrive_encode_component(id, enc_id, sizeof(enc_id), 1) != 0 ||
	    snprintf(suffix, sizeof(suffix), "/me/drive/items/%s/content", enc_id) >= (int)sizeof(suffix) ||
	    cl_onedrive_format_url(od, suffix, url, sizeof(url)) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	ol_outcome_clear(outcome);
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	call.request.stay = 1;
	call.cost = 1U;
	cl_onedrive_call(line, &call, 1, outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* Only an https address is taken. */
	valid = cl_onedrive_valid_https_url(outcome->reply.location, OL_HTTP_URL_MAX);
	if (valid == 0) {
		outcome->kind = OL_BROKEN;
		(void)snprintf(outcome->word, sizeof(outcome->word), "no_address");
	} else {
		*dl_url_out = strdup(outcome->reply.location);
		if (*dl_url_out == NULL)
			outcome->kind = OL_FAILED;
		else
			onedrive_cache_put(od, id, *dl_url_out);
	}
	ol_reply_clear(&outcome->reply);
}

/* Releases all allocations owned by a partially built ol_page. */
static void
onedrive_page_clear_local(
	struct ol_page *page)
{
	size_t index;

	if (page == NULL)
		return;
	for (index = 0U; index < page->count; index++) {
		free(page->items[index].id);
		free(page->items[index].value);
	}
	free(page->items);
	free(page->next);
	free(page->done);
	if (page->extra != NULL)
		ol_batch_free(page->extra);
	memset(page, 0, sizeof(*page));
}

/* Remote vtable callback: fetches the root folder identifier without logging driveType. */
static void
onedrive_root(
	void *remote,
	struct cl_line *line,
	char id[1025],
	struct ol_outcome *outcome)
{
	struct cl_onedrive *od;
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	struct mj_value *root;
	const char *rid;

	od = (struct cl_onedrive *)remote;
	id[0] = '\0';
	if (od == NULL || line == NULL || line->session == NULL || line->http == NULL || outcome == NULL) {
		if (outcome != NULL)
			outcome->kind = OL_FAILED;
		return;
	}

	if (cl_onedrive_format_url(od, "/me/drive/root?$select=id", url, sizeof(url)) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	call.cost = 1U;

	cl_onedrive_call(line, &call, 0, outcome);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_reply_clear(&outcome->reply);
		outcome->kind = OL_BROKEN;
		return;
	}
	ol_reply_clear(&outcome->reply);

	rid = ol_json_text(root, "id");
	if (rid == NULL || rid[0] == '\0' || strlen(rid) > CL_ID_MAX) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}
	(void)snprintf(id, 1025U, "%s", rid);
	onedrive_remember_root(od, id);
	mj_free(root);
}

/* Remote vtable callback: fetches one delta page and converts items into ol_page. */
static void
onedrive_page(
	void *remote,
	struct cl_line *line,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct cl_onedrive *od;
	char initial_url[OL_HTTP_URL_MAX + 1U];
	char suffix[512];
	struct ol_call call;
	struct mj_value *root;
	struct mj_value *arr;
	struct mj_value *elem;
	const char *next_link;
	const char *delta_link;
	size_t arr_count;
	size_t cap;
	struct ol_page out_page;

	(void)whole;
	od = (struct cl_onedrive *)remote;
	memset(page, 0, sizeof(*page));
	if (od == NULL || line == NULL || line->session == NULL || line->http == NULL || outcome == NULL) {
		if (outcome != NULL)
			outcome->kind = OL_FAILED;
		return;
	}

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.cost = 1U;

	/* Uses the opaque nextLink/deltaLink URL as-is when resuming, else initial delta. */
	if (mark != NULL && mark[0] != '\0') {
		call.request.url = mark;
		call.flags = OL_CALL_MARK;
	} else {
		if (snprintf(suffix, sizeof(suffix),
			     "/me/drive/root/delta?%s&$top=500",
			     CL_ONEDRIVE_SELECT) >= (int)sizeof(suffix)) {
			outcome->kind = OL_FAILED;
			return;
		}
		if (cl_onedrive_format_url(od, suffix, initial_url, sizeof(initial_url)) != 0) {
			outcome->kind = OL_FAILED;
			return;
		}
		call.request.url = initial_url;
	}

	/* A page of many items with long names and addresses is larger than the usual limit. */
	call.request.output_max = (uint64_t)OL_HTTP_BODY_MAX;
	cl_onedrive_call(line, &call, 0, outcome);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_reply_clear(&outcome->reply);
		outcome->kind = OL_BROKEN;
		return;
	}
	ol_reply_clear(&outcome->reply);

	if (root->type != MJ_OBJECT) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}

	arr = ol_json_array(root, "value");
	if (arr == NULL) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}

	/* Counts elements to pre-allocate the output item array. */
	arr_count = 0U;
	for (elem = arr->child; elem != NULL; elem = elem->next)
		arr_count++;

	memset(&out_page, 0, sizeof(out_page));
	cap = (arr_count > 0U) ? arr_count : 1U;
	out_page.items = calloc(cap, sizeof(*out_page.items));
	if (out_page.items == NULL) {
		mj_free(root);
		outcome->kind = OL_FAILED;
		return;
	}

	/* Converts each delta element, skipping malformed entries with page->skipped++. */
	for (elem = arr->child; elem != NULL; elem = elem->next) {
		char parsed_id[1025];
		struct cl_item ci;
		int is_root;
		int is_deleted;
		int invalid;
		int error;
		char *json_val;
		size_t json_len;

		memset(&ci, 0, sizeof(ci));
		is_root = 0;
		is_deleted = 0;
		invalid = 0;
		error = cl_onedrive_parse_item(od,
					    elem,
					    parsed_id,
					    &ci,
					    NULL,
					    &is_root,
					    &is_deleted,
					    &invalid);
		if (error != 0) {
			cl_item_clear(&ci);
			onedrive_page_clear_local(&out_page);
			mj_free(root);
			outcome->kind = OL_FAILED;
			return;
		}
		if (is_root != 0) {
			cl_item_clear(&ci);
			continue;
		}
		if (invalid != 0) {
			cl_item_clear(&ci);
			out_page.skipped++;
			continue;
		}

		if (is_deleted != 0) {
			out_page.items[out_page.count].id = strdup(parsed_id);
			if (out_page.items[out_page.count].id == NULL) {
				cl_item_clear(&ci);
				onedrive_page_clear_local(&out_page);
				mj_free(root);
				outcome->kind = OL_FAILED;
				return;
			}
			out_page.items[out_page.count].gone = 1;
			out_page.count++;
			cl_item_clear(&ci);
			continue;
		}

		json_val = NULL;
		json_len = 0U;
		error = cl_item_store(&ci, &json_val, &json_len);
		cl_item_clear(&ci);
		if (error != 0) {
			onedrive_page_clear_local(&out_page);
			mj_free(root);
			outcome->kind = OL_FAILED;
			return;
		}

		out_page.items[out_page.count].id = strdup(parsed_id);
		if (out_page.items[out_page.count].id == NULL) {
			free(json_val);
			onedrive_page_clear_local(&out_page);
			mj_free(root);
			outcome->kind = OL_FAILED;
			return;
		}
		out_page.items[out_page.count].gone = 0;
		out_page.items[out_page.count].value = json_val;
		out_page.items[out_page.count].length = json_len;
		out_page.count++;
	}

	/* Preserves the opaque continuation or completion link for ol_sync_run. */
	next_link = ol_json_text(root, "@odata.nextLink");
	delta_link = ol_json_text(root, "@odata.deltaLink");
	if (next_link != NULL && next_link[0] != '\0') {
		out_page.next = strdup(next_link);
		if (out_page.next == NULL) {
			onedrive_page_clear_local(&out_page);
			mj_free(root);
			outcome->kind = OL_FAILED;
			return;
		}
	} else if (delta_link != NULL && delta_link[0] != '\0') {
		out_page.done = strdup(delta_link);
		if (out_page.done == NULL) {
			onedrive_page_clear_local(&out_page);
			mj_free(root);
			outcome->kind = OL_FAILED;
			return;
		}
	} else {
		onedrive_page_clear_local(&out_page);
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}

	mj_free(root);
	*page = out_page;
}

/* Remote vtable callback: fetches metadata for one item by identifier. */
static void
onedrive_item(
	void *remote,
	struct cl_line *line,
	const char *id,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_onedrive *od;

	od = (struct cl_onedrive *)remote;
	if (od == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    id == NULL || id[0] == '\0' || item == NULL || outcome == NULL) {
		if (outcome != NULL)
			outcome->kind = OL_FAILED;
		return;
	}

	onedrive_fetch_item(od, line, id, item, NULL, outcome);
}

/* Remote vtable callback: looks up a direct child by parent id and name. */
static void
onedrive_child(
	void *remote,
	struct cl_line *line,
	const char *parent,
	const char *name,
	char id[1025],
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_onedrive *od;
	char enc_parent[OL_HTTP_URL_MAX];
	char enc_name[OL_HTTP_URL_MAX];
	char suffix[OL_HTTP_URL_MAX];
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	struct mj_value *root;
	char *dl_url;
	int is_root;
	int is_deleted;
	int invalid;
	int error;

	od = (struct cl_onedrive *)remote;
	id[0] = '\0';
	if (item != NULL)
		cl_item_clear(item);
	if (od == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    parent == NULL || parent[0] == '\0' || name == NULL || name[0] == '\0' ||
	    outcome == NULL) {
		if (outcome != NULL)
			outcome->kind = OL_FAILED;
		return;
	}

	if (cl_onedrive_encode_component(parent, enc_parent, sizeof(enc_parent), 1) != 0 ||
	    cl_onedrive_encode_component(name, enc_name, sizeof(enc_name), 0) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	if (snprintf(suffix, sizeof(suffix),
		     "/me/drive/items/%s:/%s?%s",
		     enc_parent,
		     enc_name,
		     CL_ONEDRIVE_SELECT) >= (int)sizeof(suffix)) {
		outcome->kind = OL_FAILED;
		return;
	}
	if (cl_onedrive_format_url(od, suffix, url, sizeof(url)) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	call.cost = 1U;

	cl_onedrive_call(line, &call, 1, outcome);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_reply_clear(&outcome->reply);
		outcome->kind = OL_BROKEN;
		return;
	}
	ol_reply_clear(&outcome->reply);

	dl_url = NULL;
	is_root = 0;
	is_deleted = 0;
	invalid = 0;
	error = cl_onedrive_parse_item(od,
				    root,
				    id,
				    item,
				    &dl_url,
				    &is_root,
				    &is_deleted,
				    &invalid);
	mj_free(root);
	if (error != 0) {
		free(dl_url);
		outcome->kind = OL_FAILED;
		return;
	}
	if (is_deleted != 0) {
		free(dl_url);
		id[0] = '\0';
		outcome->kind = OL_MISSING;
		return;
	}
	if (is_root != 0 || invalid != 0) {
		free(dl_url);
		id[0] = '\0';
		outcome->kind = OL_BROKEN;
		return;
	}
	if (dl_url != NULL) {
		onedrive_cache_put(od, id, dl_url);
		free(dl_url);
	}
}

/* Remote vtable callback: checks whether folder id currently has zero children. */
static void
onedrive_empty(
	void *remote,
	struct cl_line *line,
	const char *id,
	int *empty,
	struct ol_outcome *outcome)
{
	struct cl_onedrive *od;
	char enc_id[OL_HTTP_URL_MAX];
	char suffix[OL_HTTP_URL_MAX];
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	struct mj_value *root;
	struct mj_value *arr;

	od = (struct cl_onedrive *)remote;
	if (empty != NULL)
		*empty = 0;
	if (od == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    id == NULL || id[0] == '\0' || empty == NULL || outcome == NULL) {
		if (outcome != NULL)
			outcome->kind = OL_FAILED;
		return;
	}

	if (cl_onedrive_encode_component(id, enc_id, sizeof(enc_id), 1) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	if (snprintf(suffix, sizeof(suffix),
		     "/me/drive/items/%s/children?$top=1&$select=id",
		     enc_id) >= (int)sizeof(suffix)) {
		outcome->kind = OL_FAILED;
		return;
	}
	if (cl_onedrive_format_url(od, suffix, url, sizeof(url)) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	call.cost = 1U;

	cl_onedrive_call(line, &call, 1, outcome);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_reply_clear(&outcome->reply);
		outcome->kind = OL_BROKEN;
		return;
	}
	ol_reply_clear(&outcome->reply);

	arr = ol_json_array(root, "value");
	if (arr == NULL) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}

	*empty = (arr->child == NULL) ? 1 : 0;
	mj_free(root);
}

/* Remote vtable callback: streams a byte range from downloadUrl without credentials. */
static void
onedrive_read(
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
	struct cl_onedrive *od;
	char *dl_url;
	uint64_t req_len;
	struct ol_call call;
	int retried_url;
	int sink_err;

	od = (struct cl_onedrive *)remote;
	if (od == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    id == NULL || id[0] == '\0' || sink == NULL || outcome == NULL) {
		if (outcome != NULL)
			outcome->kind = OL_FAILED;
		return;
	}

	/* Never issues a network request for malware-flagged files. */
	if (item != NULL && item->unsafe != 0) {
		outcome->kind = OL_DENIED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "unsafe");
		return;
	}

	/* Avoids issuing an HTTP request for zero-byte reads. */
	if (length == 0ULL) {
		outcome->kind = OL_DONE;
		return;
	}
	if (item != NULL && item->size == 0ULL) {
		outcome->kind = OL_DONE;
		return;
	}

	req_len = length;
	if (req_len > (uint64_t)OL_HTTP_BODY_MAX)
		req_len = (uint64_t)OL_HTTP_BODY_MAX;
	if (offset > (uint64_t)INT64_MAX ||
	    req_len - 1ULL > (uint64_t)INT64_MAX - offset) {
		outcome->kind = OL_FAILED;
		return;
	}

	dl_url = NULL;
	if (onedrive_cache_get(od, id, &dl_url) == 0) {
		onedrive_find_url(od, line, id, &dl_url, outcome);
		if (outcome->kind != OL_DONE)
			return;
	}

	/* Executes plain Range GET and refreshes downloadUrl once on 401/403/404/410. */
	retried_url = 0;
	for (;;) {
		ol_outcome_clear(outcome);
		outcome->reply.content_start = -1;
		outcome->reply.content_total = -1;

		memset(&call, 0, sizeof(call));
		ol_request_init(&call.request);
		call.request.method = "GET";
		call.request.url = dl_url;
		call.request.range_start = (int64_t)offset;
		call.request.range_end = (int64_t)(offset + req_len - 1ULL);
		call.request.output = -1;
		call.request.output_max = (uint64_t)OL_HTTP_BODY_MAX;
		call.flags = OL_CALL_PLAIN;
		call.cost = 1U;

		cl_onedrive_call(line, &call, 1, outcome);

		if (retried_url == 0 &&
		    (outcome->status == 401 || outcome->status == 403 ||
		     outcome->status == 404 || outcome->status == 410)) {
			onedrive_cache_drop(od, id);
			free(dl_url);
			dl_url = NULL;
			ol_outcome_clear(outcome);

			onedrive_find_url(od, line, id, &dl_url, outcome);
			if (outcome->kind != OL_DONE)
				return;
			retried_url = 1;
			continue;
		}
		break;
	}

	/* Accepts HTTP 200 without Range only when the read started at offset 0. */
	if (outcome->kind == OL_BROKEN && outcome->status == 200) {
		size_t deliver_len;

		if (offset != 0ULL) {
			free(dl_url);
			return;
		}

		ol_outcome_clear(outcome);
		outcome->reply.content_start = -1;
		outcome->reply.content_total = -1;

		memset(&call, 0, sizeof(call));
		ol_request_init(&call.request);
		call.request.method = "GET";
		call.request.url = dl_url;
		call.request.output = -1;
		call.request.output_max = (uint64_t)OL_HTTP_BODY_MAX;
		call.flags = OL_CALL_PLAIN;
		call.cost = 1U;

		cl_onedrive_call(line, &call, 1, outcome);
		free(dl_url);
		dl_url = NULL;

		if (outcome->kind != OL_DONE || outcome->status != 200) {
			ol_reply_clear(&outcome->reply);
			if (outcome->kind == OL_DONE)
				outcome->kind = OL_BROKEN;
			return;
		}
		if (item != NULL && (uint64_t)outcome->reply.length != item->size) {
			ol_reply_clear(&outcome->reply);
			outcome->kind = OL_BROKEN;
			return;
		}
		deliver_len = outcome->reply.length;
		if ((uint64_t)deliver_len > req_len)
			deliver_len = (size_t)req_len;
		sink_err = 0;
		if (deliver_len > 0U)
			sink_err = sink(context, offset, outcome->reply.body, deliver_len);
		ol_reply_clear(&outcome->reply);
		if (sink_err != 0)
			outcome->kind = OL_FAILED;
		return;
	}

	free(dl_url);
	dl_url = NULL;

	if (outcome->kind != OL_DONE)
		return;

	/* Verifies 206 status, Content-Range start, total size, and slice bounds. */
	if (outcome->status != 206 ||
	    outcome->reply.content_start != (int64_t)offset) {
		ol_reply_clear(&outcome->reply);
		outcome->kind = OL_BROKEN;
		return;
	}
	if (item != NULL) {
		if (outcome->reply.content_total < 0 ||
		    (uint64_t)outcome->reply.content_total != item->size) {
			ol_reply_clear(&outcome->reply);
			outcome->kind = OL_BROKEN;
			return;
		}
		if (offset + (uint64_t)outcome->reply.length > item->size) {
			ol_reply_clear(&outcome->reply);
			outcome->kind = OL_BROKEN;
			return;
		}
	}
	if ((uint64_t)outcome->reply.length > req_len) {
		ol_reply_clear(&outcome->reply);
		outcome->kind = OL_BROKEN;
		return;
	}

	sink_err = 0;
	if (outcome->reply.length > 0U)
		sink_err = sink(context, offset, outcome->reply.body, outcome->reply.length);
	ol_reply_clear(&outcome->reply);
	if (sink_err != 0)
		outcome->kind = OL_FAILED;
}

/* Remote vtable callback: reads total and remaining drive quota bytes. */
static void
onedrive_space(
	void *remote,
	struct cl_line *line,
	uint64_t *total,
	uint64_t *left,
	struct ol_outcome *outcome)
{
	struct cl_onedrive *od;
	char url[OL_HTTP_URL_MAX + 1U];
	struct ol_call call;
	struct mj_value *root;
	struct mj_value *quota;
	int64_t total_val;
	int64_t rem_val;
	int64_t used_val;
	uint64_t total_u64;
	uint64_t left_u64;
	int err_total;
	int err_rem;

	od = (struct cl_onedrive *)remote;
	if (total != NULL)
		*total = UINT64_MAX;
	if (left != NULL)
		*left = UINT64_MAX;
	if (od == NULL || line == NULL || line->session == NULL || line->http == NULL ||
	    total == NULL || left == NULL || outcome == NULL) {
		if (outcome != NULL)
			outcome->kind = OL_FAILED;
		return;
	}

	if (cl_onedrive_format_url(od, "/me/drive?$select=id,driveType,quota", url, sizeof(url)) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = "GET";
	call.request.url = url;
	call.cost = 1U;

	cl_onedrive_call(line, &call, 0, outcome);
	if (outcome->kind != OL_DONE)
		return;

	root = NULL;
	if (outcome->reply.body == NULL ||
	    ol_json_parse(outcome->reply.body, outcome->reply.length, &root) != 0) {
		ol_reply_clear(&outcome->reply);
		outcome->kind = OL_BROKEN;
		return;
	}
	ol_reply_clear(&outcome->reply);

	quota = ol_json_object(root, "quota");
	if (quota == NULL) {
		mj_free(root);
		outcome->kind = OL_BROKEN;
		return;
	}

	total_u64 = UINT64_MAX;
	total_val = 0;
	err_total = ol_json_integer(quota, "total", &total_val);
	if (err_total == 0 && total_val >= 0)
		total_u64 = (uint64_t)total_val;

	left_u64 = UINT64_MAX;
	rem_val = 0;
	err_rem = ol_json_integer(quota, "remaining", &rem_val);
	if (err_rem == 0) {
		left_u64 = (rem_val > 0) ? (uint64_t)rem_val : 0ULL;
	} else if (err_rem == ENOENT && total_u64 != UINT64_MAX) {
		used_val = 0;
		if (ol_json_integer(quota, "used", &used_val) == 0 && used_val >= 0) {
			if ((uint64_t)used_val >= total_u64)
				left_u64 = 0ULL;
			else
				left_u64 = total_u64 - (uint64_t)used_val;
		}
	}

	*total = total_u64;
	*left = left_u64;
	mj_free(root);
}

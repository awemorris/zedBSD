/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Configurable in-memory fake cloud service implementation for testing
 * cloudsync engine and accounts (cloud-remote-model.h).
 */

#include "tests/cloud-remote-model.h"

#include <errno.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "userland/desktop/cloudsync/hash.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/tls.h"

static void model_compute_version(struct cl_model *m, const uint8_t *bytes, size_t len, char out[80]);
static int model_name_eq(const struct cl_model *m, const char *a, const char *b);
static struct cl_model_item *model_find_id_locked(struct cl_model *m, const char *id);
static int model_is_trashed_locked(struct cl_model *m, const struct cl_model_item *it);
static struct cl_model_item *model_alloc_item_locked(struct cl_model *m);
static struct cl_model_item *model_find_child_locked(struct cl_model *m, const char *parent, const char *name, const char *skip_id);
static void model_record_event_locked(struct cl_model *m, const char *id, int gone);
static void model_push_history_locked(struct cl_model_item *it);
static void model_fill_cl_item_locked(const struct cl_model_item *it, struct cl_item *out);
static int model_read_all_source(int fd, uint64_t size, uint8_t **out_bytes, size_t *out_len);
static int model_match_fault_locked(struct cl_model *m, int op, const char *name, struct cl_model_fault *out_fault);
static void model_enter_call(struct cl_model *m);
static void model_leave_call(struct cl_model *m);

static void model_root(void *remote, struct cl_line *line, char id[1025], struct ol_outcome *outcome);
static void model_page(void *remote, struct cl_line *line, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void model_item(void *remote, struct cl_line *line, const char *id, struct cl_item *item, struct ol_outcome *outcome);
static void model_child(void *remote, struct cl_line *line, const char *parent, const char *name, char id[1025], struct cl_item *item, struct ol_outcome *outcome);
static void model_empty(void *remote, struct cl_line *line, const char *id, int *empty, struct ol_outcome *outcome);
static void model_read(void *remote, struct cl_line *line, const char *id, const struct cl_item *item, uint64_t offset, uint64_t length, int (*sink)(void *context, uint64_t offset, const void *bytes, size_t length), void *context, struct ol_outcome *outcome);
static void model_make(void *remote, struct cl_line *line, const struct cl_edit *edit, struct cl_send *send, char id[1025], struct cl_item *item, struct ol_outcome *outcome);
static void model_content(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, struct cl_send *send, struct cl_item *item, struct ol_outcome *outcome);
static void model_change(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, const struct cl_edit *edit, struct cl_item *item, struct ol_outcome *outcome);
static void model_bin(void *remote, struct cl_line *line, const char *id, const struct cl_item *seen, struct ol_outcome *outcome);
static void model_space(void *remote, struct cl_line *line, uint64_t *total, uint64_t *left, struct ol_outcome *outcome);

/*
 * Initializes a fake cloud service model with root folder "R1".
 */
void
cl_model_init(
	struct cl_model *m,
	char hash_mode,
	int same_folded,
	int allow_same_name,
	unsigned names_rules)
{
	struct cl_model_item *root;

	memset(m, 0, sizeof(*m));
	(void)pthread_mutex_init(&m->lock, NULL);

	(void)snprintf(m->root_id, sizeof(m->root_id), "R1");
	m->hash_mode = hash_mode;
	m->same_folded = same_folded;
	m->allow_same_name = allow_same_name;
	m->names_rules = names_rules;
	m->page_size = 50U;
	m->quota_total = UINT64_MAX;
	m->next_id = 1ULL;
	m->next_ver = 1ULL;
	m->mark_epoch = 1ULL;

	m->vtable.name = (names_rules == CL_NAMES_ONEDRIVE) ? "OneDrive" : "Google Drive";
	m->vtable.names = names_rules;
	m->vtable.hash = (hash_mode == 's') ? 's' : 'q';
	m->vtable.same_folded = same_folded;
	m->vtable.root = model_root;
	m->vtable.page = model_page;
	m->vtable.item = model_item;
	m->vtable.child = model_child;
	m->vtable.empty = model_empty;
	m->vtable.read = model_read;
	m->vtable.make = model_make;
	m->vtable.content = model_content;
	m->vtable.change = model_change;
	m->vtable.bin = model_bin;
	m->vtable.space = model_space;

	m->item_cap = 64U;
	m->items = calloc(m->item_cap, sizeof(*m->items));
	m->event_cap = 128U;
	m->events = calloc(m->event_cap, sizeof(*m->events));

	root = model_alloc_item_locked(m);
	if (root == NULL)
		return;
	root->used = 1;
	(void)snprintf(root->id, sizeof(root->id), "%s", m->root_id);
	(void)snprintf(root->name, sizeof(root->name), "root");
	root->kind = CL_FOLDER;
	(void)snprintf(root->etag, sizeof(root->etag), "e%llu", (unsigned long long)m->next_ver++);
	model_record_event_locked(m, root->id, 0);
}

/*
 * Releases all memory owned by the fake cloud model.
 */
void
cl_model_destroy(
	struct cl_model *m)
{
	size_t i;
	size_t h;

	for (i = 0U; i < m->item_count; i++) {
		free(m->items[i].bytes);
		for (h = 0U; h < m->items[i].history_count; h++)
			free(m->items[i].history[h].bytes);
		free(m->items[i].history);
	}
	free(m->items);
	free(m->events);
	(void)pthread_mutex_destroy(&m->lock);
	memset(m, 0, sizeof(*m));
}

/*
 * Adds a fault injection rule to the model.
 */
void
cl_model_add_fault(
	struct cl_model *m,
	const struct cl_model_fault *f)
{
	(void)pthread_mutex_lock(&m->lock);
	if (m->fault_count < 32U) {
		m->faults[m->fault_count] = *f;
		m->faults[m->fault_count].active = 1;
		m->fault_count++;
	}
	(void)pthread_mutex_unlock(&m->lock);
}

/*
 * Removes all fault injection rules from the model.
 */
void
cl_model_clear_faults(
	struct cl_model *m)
{
	(void)pthread_mutex_lock(&m->lock);
	m->fault_count = 0U;
	(void)pthread_mutex_unlock(&m->lock);
}

/*
 * Directly creates a remote file (simulating another machine) and records a delta event.
 */
int
cl_model_put_file(
	struct cl_model *m,
	const char *parent,
	const char *name,
	const void *bytes,
	size_t len,
	int64_t modified,
	char id_out[128])
{
	struct cl_model_item *it;

	(void)pthread_mutex_lock(&m->lock);
	it = model_alloc_item_locked(m);
	if (it == NULL) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOMEM;
	}
	memset(it, 0, sizeof(*it));
	it->used = 1;
	(void)snprintf(it->id, sizeof(it->id), "F%llu", (unsigned long long)m->next_id++);
	(void)snprintf(it->parent, sizeof(it->parent), "%s", parent != NULL ? parent : m->root_id);
	(void)snprintf(it->name, sizeof(it->name), "%s", name);
	it->kind = CL_FILE;
	if (len > 0U) {
		it->bytes = malloc(len);
		if (it->bytes == NULL) {
			m->item_count--;
			(void)pthread_mutex_unlock(&m->lock);
			return ENOMEM;
		}
		memcpy(it->bytes, bytes, len);
	}
	it->len = len;
	it->modified = modified;
	model_compute_version(m, it->bytes, len, it->version);
	(void)snprintf(it->etag, sizeof(it->etag), "e%llu", (unsigned long long)m->next_ver++);
	m->quota_used += len;
	model_record_event_locked(m, it->id, 0);
	if (id_out != NULL)
		(void)snprintf(id_out, 128U, "%s", it->id);
	(void)pthread_mutex_unlock(&m->lock);
	return 0;
}

/*
 * Directly creates a remote folder (simulating another machine).
 */
int
cl_model_mkdir(
	struct cl_model *m,
	const char *parent,
	const char *name,
	char id_out[128])
{
	struct cl_model_item *it;

	(void)pthread_mutex_lock(&m->lock);
	it = model_alloc_item_locked(m);
	if (it == NULL) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOMEM;
	}
	memset(it, 0, sizeof(*it));
	it->used = 1;
	(void)snprintf(it->id, sizeof(it->id), "D%llu", (unsigned long long)m->next_id++);
	(void)snprintf(it->parent, sizeof(it->parent), "%s", parent != NULL ? parent : m->root_id);
	(void)snprintf(it->name, sizeof(it->name), "%s", name);
	it->kind = CL_FOLDER;
	(void)snprintf(it->etag, sizeof(it->etag), "e%llu", (unsigned long long)m->next_ver++);
	model_record_event_locked(m, it->id, 0);
	if (id_out != NULL)
		(void)snprintf(id_out, 128U, "%s", it->id);
	(void)pthread_mutex_unlock(&m->lock);
	return 0;
}

/*
 * Directly updates an existing remote file's bytes and version.
 */
int
cl_model_update_file(
	struct cl_model *m,
	const char *id,
	const void *bytes,
	size_t len,
	int64_t modified)
{
	struct cl_model_item *it;
	uint8_t *copy;

	(void)pthread_mutex_lock(&m->lock);
	it = model_find_id_locked(m, id);
	if (it == NULL || model_is_trashed_locked(m, it) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOENT;
	}
	copy = NULL;
	if (len > 0U) {
		copy = malloc(len);
		if (copy == NULL) {
			(void)pthread_mutex_unlock(&m->lock);
			return ENOMEM;
		}
		memcpy(copy, bytes, len);
	}
	model_push_history_locked(it);
	if (m->quota_used >= it->len)
		m->quota_used -= it->len;
	free(it->bytes);
	it->bytes = copy;
	it->len = len;
	it->modified = modified;
	model_compute_version(m, it->bytes, len, it->version);
	(void)snprintf(it->etag, sizeof(it->etag), "e%llu", (unsigned long long)m->next_ver++);
	m->quota_used += len;
	model_record_event_locked(m, it->id, 0);
	(void)pthread_mutex_unlock(&m->lock);
	return 0;
}

/*
 * Directly moves or renames an existing remote item.
 */
int
cl_model_move(
	struct cl_model *m,
	const char *id,
	const char *new_parent,
	const char *new_name)
{
	struct cl_model_item *it;

	(void)pthread_mutex_lock(&m->lock);
	it = model_find_id_locked(m, id);
	if (it == NULL || model_is_trashed_locked(m, it) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOENT;
	}
	if (new_parent != NULL && new_parent[0] != '\0')
		(void)snprintf(it->parent, sizeof(it->parent), "%s", new_parent);
	if (new_name != NULL && new_name[0] != '\0')
		(void)snprintf(it->name, sizeof(it->name), "%s", new_name);
	(void)snprintf(it->etag, sizeof(it->etag), "e%llu", (unsigned long long)m->next_ver++);
	model_record_event_locked(m, it->id, 0);
	(void)pthread_mutex_unlock(&m->lock);
	return 0;
}

/*
 * Directly moves an item into the remote trash and records a gone delta event.
 */
/* Makes an item a document, a shortcut or a read-only file, with its URL. */
int
cl_model_set_kind(
	struct cl_model *m,
	const char *id,
	unsigned kind,
	const char *url,
	int read_only)
{
	struct cl_model_item *it;

	(void)pthread_mutex_lock(&m->lock);
	it = model_find_id_locked(m, id);
	if (it == NULL) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOENT;
	}
	it->kind = kind;
	it->read_only = read_only;
	(void)snprintf(it->url, sizeof(it->url), "%s", url != NULL ? url : "");
	model_record_event_locked(m, id, 0);
	(void)pthread_mutex_unlock(&m->lock);
	return 0;
}

int
cl_model_trash(
	struct cl_model *m,
	const char *id)
{
	struct cl_model_item *it;

	(void)pthread_mutex_lock(&m->lock);
	it = model_find_id_locked(m, id);
	if (it == NULL || model_is_trashed_locked(m, it) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOENT;
	}
	it->trashed = 1;
	model_record_event_locked(m, it->id, 1);
	(void)pthread_mutex_unlock(&m->lock);
	return 0;
}

/*
 * Takes an item out of the trash, as a user does on the service, when its
 * folder is live and no live item has its name. Events name it and all that
 * comes back with it.
 */
int
cl_model_restore(
	struct cl_model *m,
	const char *id)
{
	struct cl_model_item *it;
	struct cl_model_item *parent;
	size_t i;

	(void)pthread_mutex_lock(&m->lock);
	it = model_find_id_locked(m, id);
	if (it == NULL || it->trashed == 0) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOENT;
	}
	parent = model_find_id_locked(m, it->parent);
	if (strcmp(it->parent, m->root_id) != 0 &&
	    (parent == NULL || model_is_trashed_locked(m, parent) != 0)) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOENT;
	}
	if (model_find_child_locked(m, it->parent, it->name, it->id) != NULL) {
		(void)pthread_mutex_unlock(&m->lock);
		return EEXIST;
	}

	it->trashed = 0;
	model_record_event_locked(m, it->id, 0);
	for (i = 0U; i < m->item_count; i++) {
		struct cl_model_item *below;
		const struct cl_model_item *up;

		below = &m->items[i];
		if (below->used == 0 || below == it || model_is_trashed_locked(m, below) != 0)
			continue;
		for (up = below; up != NULL; up = model_find_id_locked(m, up->parent)) {
			if (up == it) {
				model_record_event_locked(m, below->id, 0);
				break;
			}
		}
	}
	(void)pthread_mutex_unlock(&m->lock);
	return 0;
}

/*
 * Increments the delta mark epoch so existing sync marks expire with OL_MARK_GONE.
 */
void
cl_model_invalidate_marks(
	struct cl_model *m)
{
	(void)pthread_mutex_lock(&m->lock);
	m->mark_epoch++;
	(void)pthread_mutex_unlock(&m->lock);
}

/*
 * Finds a live item by parent and name (matching model's folded rule) and
 * copies a snapshot into out (caller frees out->bytes if non-NULL).
 */
int
cl_model_find_live(
	struct cl_model *m,
	const char *parent,
	const char *name,
	struct cl_model_item *out)
{
	struct cl_model_item *it;

	(void)pthread_mutex_lock(&m->lock);
	it = model_find_child_locked(m, parent != NULL ? parent : m->root_id, name, NULL);
	if (it == NULL) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOENT;
	}
	if (out != NULL) {
		*out = *it;
		out->bytes = NULL;
		out->history = NULL;
		out->history_count = 0U;
		out->history_cap = 0U;
		if (it->len > 0U && it->bytes != NULL) {
			out->bytes = malloc(it->len);
			if (out->bytes != NULL)
				memcpy(out->bytes, it->bytes, it->len);
		}
	}
	(void)pthread_mutex_unlock(&m->lock);
	return 0;
}

/*
 * Counts how many live items exist under (parent, name).
 */
size_t
cl_model_count_live(
	struct cl_model *m,
	const char *parent,
	const char *name)
{
	size_t i;
	size_t cnt;
	const char *p;

	p = parent != NULL ? parent : m->root_id;
	cnt = 0U;
	(void)pthread_mutex_lock(&m->lock);
	for (i = 0U; i < m->item_count; i++) {
		if (m->items[i].used != 0 && model_is_trashed_locked(m, &m->items[i]) == 0 &&
		    strcmp(m->items[i].parent, p) == 0 &&
		    model_name_eq(m, m->items[i].name, name) != 0) {
			cnt++;
		}
	}
	(void)pthread_mutex_unlock(&m->lock);
	return cnt;
}

/*
 * Reads a snapshot of item id (including trashed items) into out.
 */
int
cl_model_get_item(
	struct cl_model *m,
	const char *id,
	struct cl_model_item *out)
{
	struct cl_model_item *it;

	(void)pthread_mutex_lock(&m->lock);
	it = model_find_id_locked(m, id);
	if (it == NULL) {
		(void)pthread_mutex_unlock(&m->lock);
		return ENOENT;
	}
	if (out != NULL) {
		*out = *it;
		out->bytes = NULL;
		out->history = NULL;
		out->history_count = 0U;
		out->history_cap = 0U;
		if (it->len > 0U && it->bytes != NULL) {
			out->bytes = malloc(it->len);
			if (out->bytes != NULL)
				memcpy(out->bytes, it->bytes, it->len);
		}
	}
	(void)pthread_mutex_unlock(&m->lock);
	return 0;
}

/*
 * Reports 1 if the exact byte sequence exists in any live, trashed, or
 * historical version of any item in the model.
 */
int
cl_model_has_bytes(
	struct cl_model *m,
	const void *bytes,
	size_t len)
{
	size_t i;
	size_t h;
	int found;

	found = 0;
	(void)pthread_mutex_lock(&m->lock);
	for (i = 0U; i < m->item_count && found == 0; i++) {
		if (m->items[i].used == 0)
			continue;
		if (m->items[i].kind == (unsigned)CL_FILE && m->items[i].len == len &&
		    (len == 0U || (m->items[i].bytes != NULL && memcmp(m->items[i].bytes, bytes, len) == 0))) {
			found = 1;
			break;
		}
		for (h = 0U; h < m->items[i].history_count; h++) {
			if (m->items[i].history[h].len == len &&
			    (len == 0U || (m->items[i].history[h].bytes != NULL &&
					   memcmp(m->items[i].history[h].bytes, bytes, len) == 0))) {
				found = 1;
				break;
			}
		}
	}
	(void)pthread_mutex_unlock(&m->lock);
	return found;
}

static void
model_compute_version(
	struct cl_model *m,
	const uint8_t *bytes,
	size_t len,
	char out[80])
{
	if (m->hash_mode == 's') {
		unsigned char dig[SHA256_DIGEST_LENGTH];
		static const char hex[] = "0123456789abcdef";
		size_t i;

		SHA256(bytes != NULL ? bytes : (const unsigned char *)"", len, dig);
		out[0] = 's';
		out[1] = ':';
		for (i = 0U; i < SHA256_DIGEST_LENGTH; i++) {
			out[2U + i * 2U] = hex[(dig[i] >> 4) & 0x0fU];
			out[2U + i * 2U + 1U] = hex[dig[i] & 0x0fU];
		}
		out[2U + SHA256_DIGEST_LENGTH * 2U] = '\0';
	} else if (m->hash_mode == 'q') {
		struct cl_quickxor qx;
		char qbuf[29];

		cl_quickxor_begin(&qx);
		if (len > 0U && bytes != NULL)
			cl_quickxor_add(&qx, bytes, len);
		cl_quickxor_end(&qx, qbuf);
		(void)snprintf(out, 80U, "q:%s", qbuf);
	} else {
		(void)snprintf(out, 80U, "e:%llu", (unsigned long long)m->next_ver);
	}
}

static int
model_name_eq(
	const struct cl_model *m,
	const char *a,
	const char *b)
{
	if (m->same_folded != 0)
		return cl_name_same_folded(a, b);
	return strcmp(a, b) == 0 ? 1 : 0;
}

static struct cl_model_item *
model_find_id_locked(
	struct cl_model *m,
	const char *id)
{
	size_t i;

	if (id == NULL || id[0] == '\0')
		return NULL;
	for (i = 0U; i < m->item_count; i++) {
		if (m->items[i].used != 0 && strcmp(m->items[i].id, id) == 0)
			return &m->items[i];
	}
	return NULL;
}

static int
model_is_trashed_locked(
	struct cl_model *m,
	const struct cl_model_item *it)
{
	const struct cl_model_item *cur;
	size_t hops;

	cur = it;
	for (hops = 0U; hops <= m->item_count && cur != NULL; hops++) {
		if (cur->trashed != 0)
			return 1;
		if (strcmp(cur->id, m->root_id) == 0 || cur->parent[0] == '\0')
			return 0;
		cur = model_find_id_locked(m, cur->parent);
	}
	return 1;
}

static struct cl_model_item *
model_alloc_item_locked(
	struct cl_model *m)
{
	if (m->item_count == m->item_cap) {
		size_t new_cap;
		struct cl_model_item *grown;

		new_cap = (m->item_cap == 0U) ? 64U : m->item_cap * 2U;
		grown = realloc(m->items, new_cap * sizeof(*grown));
		if (grown == NULL)
			return NULL;
		m->items = grown;
		m->item_cap = new_cap;
	}
	return &m->items[m->item_count++];
}

static struct cl_model_item *
model_find_child_locked(
	struct cl_model *m,
	const char *parent,
	const char *name,
	const char *skip_id)
{
	size_t i;

	if (parent == NULL || name == NULL)
		return NULL;
	for (i = 0U; i < m->item_count; i++) {
		if (m->items[i].used != 0 && model_is_trashed_locked(m, &m->items[i]) == 0 &&
		    (skip_id == NULL || strcmp(m->items[i].id, skip_id) != 0) &&
		    strcmp(m->items[i].parent, parent) == 0 &&
		    model_name_eq(m, m->items[i].name, name) != 0) {
			return &m->items[i];
		}
	}
	return NULL;
}

static void
model_record_event_locked(
	struct cl_model *m,
	const char *id,
	int gone)
{
	if (m->event_count == m->event_cap) {
		size_t new_cap;
		struct cl_model_event *grown;

		new_cap = (m->event_cap == 0U) ? 128U : m->event_cap * 2U;
		grown = realloc(m->events, new_cap * sizeof(*grown));
		if (grown == NULL)
			return;
		m->events = grown;
		m->event_cap = new_cap;
	}
	(void)snprintf(m->events[m->event_count].id, sizeof(m->events[m->event_count].id), "%s", id);
	m->events[m->event_count].gone = gone;
	m->event_count++;
}

static void
model_push_history_locked(
	struct cl_model_item *it)
{
	struct cl_model_history *h;

	if (it->history_count == it->history_cap) {
		size_t new_cap;
		struct cl_model_history *grown;

		new_cap = (it->history_cap == 0U) ? 8U : it->history_cap * 2U;
		grown = realloc(it->history, new_cap * sizeof(*grown));
		if (grown == NULL)
			return;
		it->history = grown;
		it->history_cap = new_cap;
	}
	h = &it->history[it->history_count++];
	memset(h, 0, sizeof(*h));
	(void)snprintf(h->version, sizeof(h->version), "%s", it->version);
	h->len = it->len;
	h->modified = it->modified;
	if (it->len > 0U && it->bytes != NULL) {
		h->bytes = malloc(it->len);
		if (h->bytes != NULL)
			memcpy(h->bytes, it->bytes, it->len);
	}
}

static void
model_fill_cl_item_locked(
	const struct cl_model_item *it,
	struct cl_item *out)
{
	memset(out, 0, sizeof(*out));
	out->kind = it->kind;
	out->parent = it->parent[0] != '\0' ? strdup(it->parent) : NULL;
	out->name = strdup(it->name);
	out->version = it->version[0] != '\0' ? strdup(it->version) : NULL;
	out->etag = it->etag[0] != '\0' ? strdup(it->etag) : NULL;
	out->size = (uint64_t)it->len;
	out->modified = it->modified;
	out->created = it->created;
	out->read_only = it->read_only;
	out->unsafe = it->unsafe;
	out->url = it->url[0] != '\0' ? strdup(it->url) : NULL;
}

static int
model_read_all_source(
	int fd,
	uint64_t size,
	uint8_t **out_bytes,
	size_t *out_len)
{
	uint8_t *buf;
	size_t got;

	*out_bytes = NULL;
	*out_len = (size_t)size;
	if (size == 0ULL)
		return 0;
	buf = malloc((size_t)size);
	if (buf == NULL)
		return ENOMEM;
	got = 0U;
	while (got < (size_t)size) {
		ssize_t r;

		r = pread(fd, buf + got, (size_t)size - got, (off_t)got);
		if (r <= 0) {
			free(buf);
			return r < 0 ? errno : EIO;
		}
		got += (size_t)r;
	}
	*out_bytes = buf;
	return 0;
}

static int
model_match_fault_locked(
	struct cl_model *m,
	int op,
	const char *name,
	struct cl_model_fault *out_fault)
{
	size_t i;

	for (i = 0U; i < m->fault_count; i++) {
		struct cl_model_fault *f;

		f = &m->faults[i];
		if (f->active == 0)
			continue;
		if (f->op_filter != 0 && f->op_filter != op)
			continue;
		if (f->target_name[0] != '\0' && (name == NULL || strcmp(f->target_name, name) != 0))
			continue;
		*out_fault = *f;
		if (f->sticky == 0)
			f->active = 0;
		return 1;
	}
	return 0;
}

/*
 * Holds a read while the gate is shut, until a pass is there for it; 1 when it
 * was cancelled meanwhile.
 */
static int
model_gate_wait(
	struct cl_model *m,
	struct cl_line *line)
{
	int cancelled;
	int held;

	for (;;) {
		(void)pthread_mutex_lock(&m->lock);
		held = m->read_gate;
		if (held != 0 && m->read_passes != 0U) {
			m->read_passes--;
			held = 0;
		}
		(void)pthread_mutex_unlock(&m->lock);
		if (held == 0)
			return 0;
		cancelled = 0;
		if (line != NULL && line->cancel != NULL)
			cancelled = ol_cancel_is_set(line->cancel);
		if (cancelled != 0)
			return 1;
		(void)usleep(1000U);
	}
}

static void
model_enter_call(
	struct cl_model *m)
{
	int delay;

	(void)pthread_mutex_lock(&m->lock);
	m->active_calls++;
	if (m->active_calls > m->max_concurrent_calls)
		m->max_concurrent_calls = m->active_calls;
	delay = m->io_delay_ms;
	(void)pthread_mutex_unlock(&m->lock);

	if (delay > 0)
		(void)usleep((useconds_t)delay * 1000U);
}

static void
model_leave_call(
	struct cl_model *m)
{
	(void)pthread_mutex_lock(&m->lock);
	m->active_calls--;
	(void)pthread_mutex_unlock(&m->lock);
}

static void
model_root(
	void *remote,
	struct cl_line *line,
	char id[1025],
	struct ol_outcome *outcome)
{
	struct cl_model *m;

	(void)line;
	m = (struct cl_model *)remote;
	(void)pthread_mutex_lock(&m->lock);
	(void)snprintf(id, 1025U, "%s", m->root_id);
	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
}

static void
model_page(
	void *remote,
	struct cl_line *line,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct cl_model *m;
	struct cl_model_fault flt;
	size_t start_idx;
	size_t limit;
	size_t i;

	(void)line;
	m = (struct cl_model *)remote;
	memset(page, 0, sizeof(*page));

	(void)pthread_mutex_lock(&m->lock);
	m->page_count++;
	if (model_match_fault_locked(m, 5, NULL, &flt) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		if (flt.kind == CL_MODEL_FAULT_OUTCOME) {
			outcome->kind = flt.outcome_kind;
			outcome->status = flt.status;
			(void)snprintf(outcome->word, sizeof(outcome->word), "%s", flt.word);
			return;
		}
	}

	if (whole != 0 || mark == NULL || mark[0] == '\0') {
		uint64_t ep;
		size_t total;
		size_t count;

		ep = m->mark_epoch;
		start_idx = 0U;
		if (mark != NULL && sscanf(mark, "F:%llu:%zu", (unsigned long long *)&ep, &start_idx) == 2) {
			if (ep != m->mark_epoch) {
				(void)pthread_mutex_unlock(&m->lock);
				outcome->kind = OL_MARK_GONE;
				return;
			}
		}
		total = m->item_count;
		limit = m->page_size > 0U ? m->page_size : 50U;
		count = 0U;
		if (start_idx < total)
			count = total - start_idx;
		if (count > limit)
			count = limit;
		if (count > 0U) {
			page->items = calloc(count, sizeof(*page->items));
			for (i = 0U; i < count; i++) {
				struct cl_model_item *it;
				struct cl_item ci;
				char *json;
				size_t jlen;

				it = &m->items[start_idx + i];
				page->items[i].id = strdup(it->id);
				page->items[i].gone = model_is_trashed_locked(m, it) != 0 ? 1 : 0;
				if (page->items[i].gone == 0) {
					model_fill_cl_item_locked(it, &ci);
					json = NULL;
					jlen = 0U;
					(void)cl_item_store(&ci, &json, &jlen);
					cl_item_clear(&ci);
					page->items[i].value = json;
					page->items[i].length = jlen;
				}
			}
			page->count = count;
		}
		if (start_idx + count < total) {
			char nbuf[64];

			(void)snprintf(nbuf, sizeof(nbuf), "F:%llu:%zu", (unsigned long long)m->mark_epoch, start_idx + count);
			page->next = strdup(nbuf);
		} else {
			char dbuf[64];

			(void)snprintf(dbuf, sizeof(dbuf), "D:%llu:%zu", (unsigned long long)m->mark_epoch, m->event_count);
			page->done = strdup(dbuf);
		}
	} else {
		uint64_t ep;
		size_t total;
		size_t count;

		ep = 0ULL;
		start_idx = 0U;
		if (sscanf(mark, "D:%llu:%zu", (unsigned long long *)&ep, &start_idx) != 2 ||
		    ep != m->mark_epoch) {
			(void)pthread_mutex_unlock(&m->lock);
			outcome->kind = OL_MARK_GONE;
			return;
		}
		total = m->event_count;
		limit = m->page_size > 0U ? m->page_size : 50U;
		count = 0U;
		if (start_idx < total)
			count = total - start_idx;
		if (count > limit)
			count = limit;
		if (count > 0U) {
			page->items = calloc(count, sizeof(*page->items));
			for (i = 0U; i < count; i++) {
				struct cl_model_event *ev;
				struct cl_model_item *it;
				struct cl_item ci;
				char *json;
				size_t jlen;

				ev = &m->events[start_idx + i];
				it = model_find_id_locked(m, ev->id);
				page->items[i].id = strdup(ev->id);
				page->items[i].gone = (ev->gone != 0 || it == NULL || model_is_trashed_locked(m, it) != 0) ? 1 : 0;
				if (page->items[i].gone == 0 && it != NULL) {
					model_fill_cl_item_locked(it, &ci);
					json = NULL;
					jlen = 0U;
					(void)cl_item_store(&ci, &json, &jlen);
					cl_item_clear(&ci);
					page->items[i].value = json;
					page->items[i].length = jlen;
				}
			}
			page->count = count;
		}
		if (start_idx + count < total) {
			char nbuf[64];

			(void)snprintf(nbuf, sizeof(nbuf), "D:%llu:%zu", (unsigned long long)m->mark_epoch, start_idx + count);
			page->next = strdup(nbuf);
		} else {
			char dbuf[64];

			(void)snprintf(dbuf, sizeof(dbuf), "D:%llu:%zu", (unsigned long long)m->mark_epoch, total);
			page->done = strdup(dbuf);
		}
	}

	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
}

static void
model_item(
	void *remote,
	struct cl_line *line,
	const char *id,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_model *m;
	struct cl_model_fault flt;
	struct cl_model_item *it;

	(void)line;
	m = (struct cl_model *)remote;
	memset(item, 0, sizeof(*item));

	(void)pthread_mutex_lock(&m->lock);
	if (model_match_fault_locked(m, 6, id, &flt) != 0 &&
	    flt.kind == CL_MODEL_FAULT_OUTCOME) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = flt.outcome_kind;
		outcome->status = flt.status;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", flt.word);
		return;
	}
	it = model_find_id_locked(m, id);
	if (it == NULL || model_is_trashed_locked(m, it) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_MISSING;
		return;
	}
	model_fill_cl_item_locked(it, item);
	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
}

static void
model_child(
	void *remote,
	struct cl_line *line,
	const char *parent,
	const char *name,
	char id[1025],
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_model *m;
	struct cl_model_fault flt;
	struct cl_model_item *it;

	(void)line;
	m = (struct cl_model *)remote;
	id[0] = '\0';
	memset(item, 0, sizeof(*item));

	(void)pthread_mutex_lock(&m->lock);
	if (model_match_fault_locked(m, 7, name, &flt) != 0 &&
	    flt.kind == CL_MODEL_FAULT_OUTCOME) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = flt.outcome_kind;
		outcome->status = flt.status;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", flt.word);
		return;
	}
	it = model_find_child_locked(m, parent, name, NULL);
	if (it == NULL) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_MISSING;
		return;
	}
	(void)snprintf(id, 1025U, "%s", it->id);
	model_fill_cl_item_locked(it, item);
	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
}

static void
model_empty(
	void *remote,
	struct cl_line *line,
	const char *id,
	int *empty,
	struct ol_outcome *outcome)
{
	struct cl_model *m;
	struct cl_model_item *it;
	size_t i;

	(void)line;
	m = (struct cl_model *)remote;
	*empty = 1;

	(void)pthread_mutex_lock(&m->lock);
	it = model_find_id_locked(m, id);
	if (it == NULL || model_is_trashed_locked(m, it) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_MISSING;
		return;
	}
	for (i = 0U; i < m->item_count; i++) {
		if (m->items[i].used != 0 && m->items[i].trashed == 0 &&
		    strcmp(m->items[i].parent, id) == 0) {
			*empty = 0;
			break;
		}
	}
	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
}

static void
model_read(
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
	struct cl_model *m;
	struct cl_model_item *it;
	struct cl_model_fault flt;
	uint8_t *copy;
	uint64_t avail;
	uint64_t done;
	uint64_t piece;
	int64_t trickled;
	int has_fault;
	int waited;
	int cancelled;

	(void)item;
	m = (struct cl_model *)remote;

	/* Takes a copy of the bytes, so that the sink runs without the model's lock. */
	(void)pthread_mutex_lock(&m->lock);
	m->read_count++;
	m->read_length = length;
	it = model_find_id_locked(m, id);
	if (it == NULL || model_is_trashed_locked(m, it) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_MISSING;
		return;
	}
	has_fault = model_match_fault_locked(m, 8, it->name, &flt);
	if (has_fault != 0 && flt.advance_mono_ms > 0 && m->advance_clock != NULL)
		m->advance_clock(flt.advance_mono_ms);
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_OUTCOME) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = flt.outcome_kind;
		outcome->status = flt.status;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", flt.word);
		return;
	}
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_BEFORE) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_OFFLINE;
		return;
	}
	avail = 0ULL;
	if (offset < (uint64_t)it->len) {
		avail = (uint64_t)it->len - offset;
		if (avail > length)
			avail = length;
	}

	/* A cut in the middle delivers only the first bytes of the range. */
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_MID && avail > flt.cut_mid_bytes)
		avail = flt.cut_mid_bytes;
	copy = NULL;
	if (avail > 0ULL) {
		copy = malloc((size_t)avail);
		if (copy == NULL) {
			(void)pthread_mutex_unlock(&m->lock);
			outcome->kind = OL_FAILED;
			return;
		}
		memcpy(copy, it->bytes + offset, (size_t)avail);
	}
	(void)pthread_mutex_unlock(&m->lock);

	/* One byte of the file comes with a bit turned. */
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_WRONG_BYTE &&
	    flt.cut_mid_bytes >= offset && flt.cut_mid_bytes - offset < avail)
		copy[flt.cut_mid_bytes - offset] ^= 1U;

	/* A slow line: some bytes every 30 seconds, kept until all are there. */
	for (trickled = 0; has_fault != 0 && trickled < flt.trickle_ms; trickled += 30000) {
		m->advance_clock(30000);
		if (line != NULL && line->progress != NULL)
			line->progress(line->progress_context, (uint64_t)trickled, avail);

		/* Long enough for a watchdog to look. */
		(void)usleep(250000U);
		cancelled = 0;
		if (line != NULL && line->cancel != NULL)
			cancelled = ol_cancel_is_set(line->cancel);
		if (cancelled != 0) {
			free(copy);
			outcome->kind = OL_CANCELLED;
			return;
		}
	}

	/* A slow service: waits before the first byte until a cancel. */
	if (has_fault != 0 && flt.delay_ms > 0) {
		for (waited = 0; waited < flt.delay_ms; waited += 10) {
			cancelled = 0;
			if (line != NULL && line->cancel != NULL)
				cancelled = ol_cancel_is_set(line->cancel);
			if (cancelled != 0) {
				free(copy);
				outcome->kind = OL_CANCELLED;
				return;
			}
			(void)usleep(10000U);
		}
	}

	/* A test holds the reads to look at what waits. */
	cancelled = model_gate_wait(m, line);
	if (cancelled != 0) {
		free(copy);
		outcome->kind = OL_CANCELLED;
		return;
	}

	/* Hands the bytes over in pieces, as a transfer arrives. */
	for (done = 0ULL; done < avail; done += piece) {
		piece = avail - done;
		if (piece > 256ULL * 1024ULL)
			piece = 256ULL * 1024ULL;
		if (sink(context, offset + done, copy + done, (size_t)piece) != 0) {
			free(copy);
			outcome->kind = OL_FAILED;
			return;
		}
	}
	free(copy);

	/* A cut ends the transfer with the outcome the fault names. */
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_MID) {
		outcome->kind = flt.outcome_kind;
		return;
	}
	outcome->kind = OL_DONE;
}

static void
model_make(
	void *remote,
	struct cl_line *line,
	const struct cl_edit *edit,
	struct cl_send *send,
	char id[1025],
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_model *m;
	struct cl_model_fault flt;
	int has_fault;
	uint8_t *bytes;
	size_t len;
	struct cl_model_item *parent_it;
	struct cl_model_item *it;
	const char *refused;

	(void)line;
	m = (struct cl_model *)remote;
	id[0] = '\0';
	memset(item, 0, sizeof(*item));

	model_enter_call(m);

	refused = cl_name_refused(m->names_rules, edit->name);
	if (refused != NULL) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", refused);
		model_leave_call(m);
		return;
	}

	(void)pthread_mutex_lock(&m->lock);
	m->make_count++;
	has_fault = model_match_fault_locked(m, 1, edit->name, &flt);
	if (has_fault != 0 && flt.advance_mono_ms > 0 && m->advance_clock != NULL)
		m->advance_clock(flt.advance_mono_ms);

	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_BEFORE) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_UNKNOWN;
		outcome->reply.sent = 1;
		model_leave_call(m);
		return;
	}
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_OUTCOME) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = flt.outcome_kind;
		outcome->status = flt.status;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", flt.word);
		model_leave_call(m);
		return;
	}

	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_MID) {
		uint64_t at;
		int stop;

		m->cut_mid_hits++;
		at = flt.cut_mid_bytes <= send->size ? flt.cut_mid_bytes : send->size;
		(void)pthread_mutex_unlock(&m->lock);
		if (send != NULL && send->save != NULL) {
			char sbuf[32];

			(void)snprintf(sbuf, sizeof(sbuf), "%llu", (unsigned long long)at);
			(void)send->save(send->context, sbuf);
		}
		stop = (send != NULL && send->progress != NULL) ? send->progress(send->context, at) : 0;
		if (stop != 0) {
			outcome->kind = OL_REFUSED;
			(void)snprintf(outcome->word, sizeof(outcome->word), "stalled");
		} else {
			outcome->kind = OL_UNKNOWN;
			outcome->reply.sent = 1;
		}
		model_leave_call(m);
		return;
	}

	parent_it = model_find_id_locked(m, edit->parent);
	if (parent_it == NULL || model_is_trashed_locked(m, parent_it) != 0 ||
	    parent_it->kind != (unsigned)CL_FOLDER) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "gone");
		model_leave_call(m);
		return;
	}

	if (m->allow_same_name == 0 &&
	    model_find_child_locked(m, edit->parent, edit->name, NULL) != NULL) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_CONFLICT;
		(void)snprintf(outcome->word, sizeof(outcome->word), "exists");
		model_leave_call(m);
		return;
	}

	bytes = NULL;
	len = 0U;
	if (edit->folder == 0) {
		if (m->quota_total != UINT64_MAX && m->quota_used + send->size > m->quota_total) {
			(void)pthread_mutex_unlock(&m->lock);
			outcome->kind = OL_FULL;
			model_leave_call(m);
			return;
		}
		if (model_read_all_source(send->source, send->size, &bytes, &len) != 0) {
			(void)pthread_mutex_unlock(&m->lock);
			outcome->kind = OL_FAILED;
			model_leave_call(m);
			return;
		}
		if (m->rewrite_bytes != 0) {
			static const char suffix[] = " [rw]";
			uint8_t *grown;

			grown = realloc(bytes, len + sizeof(suffix) - 1U);
			if (grown != NULL) {
				bytes = grown;
				memcpy(bytes + len, suffix, sizeof(suffix) - 1U);
				len += sizeof(suffix) - 1U;
			}
		}
	}

	it = model_alloc_item_locked(m);
	if (it == NULL) {
		free(bytes);
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_FAILED;
		model_leave_call(m);
		return;
	}
	memset(it, 0, sizeof(*it));
	it->used = 1;
	(void)snprintf(it->id, sizeof(it->id), "%s%llu",
		       edit->folder != 0 ? "D" : "F",
		       (unsigned long long)m->next_id++);
	(void)snprintf(it->parent, sizeof(it->parent), "%s", edit->parent);
	(void)snprintf(it->name, sizeof(it->name), "%s", edit->name);
	it->kind = edit->folder != 0 ? (unsigned)CL_FOLDER : (unsigned)CL_FILE;
	it->bytes = bytes;
	it->len = len;
	it->modified = edit->modified >= 0 ? edit->modified : (m->now_wall != NULL ? m->now_wall() : 100);
	if (edit->folder == 0) {
		model_compute_version(m, it->bytes, it->len, it->version);
		m->quota_used += len;
	}
	(void)snprintf(it->etag, sizeof(it->etag), "e%llu", (unsigned long long)m->next_ver++);
	model_record_event_locked(m, it->id, 0);

	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_AFTER) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_UNKNOWN;
		outcome->reply.sent = 1;
		model_leave_call(m);
		return;
	}

	(void)snprintf(id, 1025U, "%s", it->id);
	model_fill_cl_item_locked(it, item);
	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
	model_leave_call(m);
}

static void
model_content(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *seen,
	struct cl_send *send,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_model *m;
	struct cl_model_fault flt;
	int has_fault;
	struct cl_model_item *it;
	uint8_t *bytes;
	size_t len;

	(void)line;
	m = (struct cl_model *)remote;
	memset(item, 0, sizeof(*item));

	model_enter_call(m);

	(void)pthread_mutex_lock(&m->lock);
	m->content_count++;
	it = model_find_id_locked(m, id);
	has_fault = model_match_fault_locked(m, 2, it != NULL ? it->name : id, &flt);
	if (has_fault != 0 && flt.advance_mono_ms > 0 && m->advance_clock != NULL)
		m->advance_clock(flt.advance_mono_ms);

	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_BEFORE) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_UNKNOWN;
		outcome->reply.sent = 1;
		model_leave_call(m);
		return;
	}
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_OUTCOME) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = flt.outcome_kind;
		outcome->status = flt.status;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", flt.word);
		model_leave_call(m);
		return;
	}
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_MID) {
		uint64_t at;
		int stop;

		m->cut_mid_hits++;
		at = flt.cut_mid_bytes <= send->size ? flt.cut_mid_bytes : send->size;
		(void)pthread_mutex_unlock(&m->lock);
		stop = (send != NULL && send->progress != NULL) ? send->progress(send->context, at) : 0;
		if (stop != 0) {
			outcome->kind = OL_REFUSED;
			(void)snprintf(outcome->word, sizeof(outcome->word), "stalled");
		} else {
			outcome->kind = OL_UNKNOWN;
			outcome->reply.sent = 1;
		}
		model_leave_call(m);
		return;
	}

	if (m->bump_before_last != 0 && strcmp(m->bump_target_id, id) == 0 && it != NULL) {
		m->bump_before_last = 0;
		(void)snprintf(it->version, sizeof(it->version), "bumped-%llu", (unsigned long long)m->next_ver++);
		(void)snprintf(it->etag, sizeof(it->etag), "e%llu", (unsigned long long)m->next_ver++);
	}
	(void)pthread_mutex_unlock(&m->lock);

	if (send != NULL && send->last != NULL) {
		if (send->last(send->context) != 0) {
			outcome->kind = OL_CONFLICT;
			model_leave_call(m);
			return;
		}
	}

	(void)pthread_mutex_lock(&m->lock);
	it = model_find_id_locked(m, id);
	if (it == NULL || model_is_trashed_locked(m, it) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_MISSING;
		model_leave_call(m);
		return;
	}
	if (seen != NULL && seen->version != NULL && strcmp(it->version, seen->version) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_CONFLICT;
		model_leave_call(m);
		return;
	}
	if (m->quota_total != UINT64_MAX && m->quota_used - it->len + send->size > m->quota_total) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_FULL;
		model_leave_call(m);
		return;
	}

	bytes = NULL;
	len = 0U;
	if (model_read_all_source(send->source, send->size, &bytes, &len) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_FAILED;
		model_leave_call(m);
		return;
	}
	if (m->rewrite_bytes != 0) {
		static const char suffix[] = " [rw]";
		uint8_t *grown;

		grown = realloc(bytes, len + sizeof(suffix) - 1U);
		if (grown != NULL) {
			bytes = grown;
			memcpy(bytes + len, suffix, sizeof(suffix) - 1U);
			len += sizeof(suffix) - 1U;
		}
	}

	model_push_history_locked(it);
	if (m->quota_used >= it->len)
		m->quota_used -= it->len;
	free(it->bytes);
	it->bytes = bytes;
	it->len = len;
	it->modified = send->modified >= 0 ? send->modified : it->modified;
	model_compute_version(m, it->bytes, it->len, it->version);
	(void)snprintf(it->etag, sizeof(it->etag), "e%llu", (unsigned long long)m->next_ver++);
	m->quota_used += len;
	model_record_event_locked(m, it->id, 0);

	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_AFTER) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_UNKNOWN;
		outcome->reply.sent = 1;
		model_leave_call(m);
		return;
	}

	model_fill_cl_item_locked(it, item);
	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
	model_leave_call(m);
}

static void
model_change(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *seen,
	const struct cl_edit *edit,
	struct cl_item *item,
	struct ol_outcome *outcome)
{
	struct cl_model *m;
	struct cl_model_fault flt;
	int has_fault;
	struct cl_model_item *it;
	const char *dst_parent;
	const char *dst_name;

	(void)line;
	m = (struct cl_model *)remote;
	memset(item, 0, sizeof(*item));

	model_enter_call(m);
	(void)pthread_mutex_lock(&m->lock);
	m->change_count++;
	it = model_find_id_locked(m, id);
	has_fault = model_match_fault_locked(m, 3, it != NULL ? it->name : id, &flt);
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_BEFORE) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_UNKNOWN;
		outcome->reply.sent = 1;
		model_leave_call(m);
		return;
	}
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_OUTCOME) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = flt.outcome_kind;
		outcome->status = flt.status;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", flt.word);
		model_leave_call(m);
		return;
	}

	if (it == NULL || model_is_trashed_locked(m, it) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_MISSING;
		model_leave_call(m);
		return;
	}
	if (seen != NULL && seen->etag != NULL && strcmp(it->etag, seen->etag) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_CONFLICT;
		model_leave_call(m);
		return;
	}

	dst_parent = (edit->parent != NULL && edit->parent[0] != '\0') ? edit->parent : it->parent;
	dst_name = (edit->name != NULL && edit->name[0] != '\0') ? edit->name : it->name;
	{
		struct cl_model_item *dp_it;

		dp_it = model_find_id_locked(m, dst_parent);
		if (dp_it == NULL || model_is_trashed_locked(m, dp_it) != 0 ||
		    dp_it->kind != (unsigned)CL_FOLDER) {
			(void)pthread_mutex_unlock(&m->lock);
			outcome->kind = OL_REFUSED;
			(void)snprintf(outcome->word, sizeof(outcome->word), "gone");
			model_leave_call(m);
			return;
		}
	}
	if (m->allow_same_name == 0 &&
	    model_find_child_locked(m, dst_parent, dst_name, it->id) != NULL) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_CONFLICT;
		(void)snprintf(outcome->word, sizeof(outcome->word), "exists");
		model_leave_call(m);
		return;
	}

	/* A part the edit leaves alone is the item's own, not copied onto itself. */
	if (dst_parent != it->parent)
		(void)snprintf(it->parent, sizeof(it->parent), "%s", dst_parent);
	if (dst_name != it->name)
		(void)snprintf(it->name, sizeof(it->name), "%s", dst_name);
	if (edit->modified >= 0)
		it->modified = edit->modified;
	(void)snprintf(it->etag, sizeof(it->etag), "e%llu", (unsigned long long)m->next_ver++);
	model_record_event_locked(m, it->id, 0);

	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_AFTER) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_UNKNOWN;
		outcome->reply.sent = 1;
		model_leave_call(m);
		return;
	}

	model_fill_cl_item_locked(it, item);
	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
	model_leave_call(m);
}

static void
model_bin(
	void *remote,
	struct cl_line *line,
	const char *id,
	const struct cl_item *seen,
	struct ol_outcome *outcome)
{
	struct cl_model *m;
	struct cl_model_fault flt;
	int has_fault;
	struct cl_model_item *it;

	(void)line;
	m = (struct cl_model *)remote;

	model_enter_call(m);
	(void)pthread_mutex_lock(&m->lock);
	m->bin_count++;
	it = model_find_id_locked(m, id);
	has_fault = model_match_fault_locked(m, 4, it != NULL ? it->name : id, &flt);
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_BEFORE) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_UNKNOWN;
		outcome->reply.sent = 1;
		model_leave_call(m);
		return;
	}
	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_OUTCOME) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = flt.outcome_kind;
		outcome->status = flt.status;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", flt.word);
		model_leave_call(m);
		return;
	}

	if (it == NULL || model_is_trashed_locked(m, it) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_MISSING;
		model_leave_call(m);
		return;
	}
	if (seen != NULL && seen->version != NULL && strcmp(it->version, seen->version) != 0) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_CONFLICT;
		model_leave_call(m);
		return;
	}

	it->trashed = 1;
	model_record_event_locked(m, it->id, 1);

	if (has_fault != 0 && flt.kind == CL_MODEL_FAULT_CUT_AFTER) {
		(void)pthread_mutex_unlock(&m->lock);
		outcome->kind = OL_UNKNOWN;
		outcome->reply.sent = 1;
		model_leave_call(m);
		return;
	}

	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
	model_leave_call(m);
}

static void
model_space(
	void *remote,
	struct cl_line *line,
	uint64_t *total,
	uint64_t *left,
	struct ol_outcome *outcome)
{
	struct cl_model *m;

	(void)line;
	m = (struct cl_model *)remote;
	(void)pthread_mutex_lock(&m->lock);
	*total = m->quota_total;
	if (m->quota_total == UINT64_MAX)
		*left = UINT64_MAX;
	else if (m->quota_used >= m->quota_total)
		*left = 0ULL;
	else
		*left = m->quota_total - m->quota_used;
	(void)pthread_mutex_unlock(&m->lock);
	outcome->kind = OL_DONE;
}

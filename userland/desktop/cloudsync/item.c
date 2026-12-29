/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * JSON serialization and bounded validation for cloud item, copy, write, and
 * edit table records (item.h).
 */

#include "userland/desktop/cloudsync/item.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "userland/desktop/libonline/json.h"

static int item_valid_sha256(const char *hex);
static int item_valid_opt_str(const char *text, size_t max_len);
static int item_set_opt_str(struct mj_value *obj, const char *key, const char *text, size_t max_len);
static int item_set_u64(struct mj_value *obj, const char *key, uint64_t value);
static int item_get_str(struct mj_value *obj, const char *key, int required, size_t max_len, char **out);
static int item_get_fixed_str(struct mj_value *obj, const char *key, int required, size_t max_len, char *out, size_t out_cap);
static int item_get_sha256(struct mj_value *obj, const char *key, char out[65]);
static int item_get_u64(struct mj_value *obj, const char *key, int required, uint64_t *out);
static int item_get_i64(struct mj_value *obj, const char *key, int required, int64_t fallback, int64_t *out);
static int item_get_bool(struct mj_value *obj, const char *key, int *out);
static uint64_t item_units_for_size(uint64_t size);
static int item_parse_object(const void *bytes, size_t length, struct mj_value **root_out);

/*
 * Serializes a cloud item descriptor into a bounded JSON object string.
 */
int
cl_item_store(
	const struct cl_item *item,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	int error;

	/* Validates required fields and field byte caps before building JSON. */
	if (item == NULL || text == NULL || length == NULL)
		return EINVAL;
	*text = NULL;
	*length = 0U;
	if (item->kind > (unsigned)CL_SHORTCUT)
		return EINVAL;
	if (item->name == NULL || item->name[0] == '\0' || strlen(item->name) > CL_NAME_MAX)
		return EINVAL;
	if (item_valid_opt_str(item->parent, CL_ID_MAX) != 0 ||
	    item_valid_opt_str(item->version, CL_VERSION_MAX) != 0 ||
	    item_valid_opt_str(item->ours, CL_VERSION_MAX) != 0 ||
	    item_valid_opt_str(item->etag, CL_ETAG_MAX) != 0 ||
	    item_valid_opt_str(item->url, CL_URL_MAX) != 0)
		return EINVAL;

	/* Builds the JSON object and serializes it through ol_json_write. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_integer(root, "kind", (int64_t)item->kind);
	if (error == 0)
		error = ol_json_set_text(root, "name", item->name);
	if (error == 0)
		error = item_set_opt_str(root, "parent", item->parent, CL_ID_MAX);
	if (error == 0)
		error = item_set_opt_str(root, "version", item->version, CL_VERSION_MAX);
	if (error == 0)
		error = item_set_opt_str(root, "ours", item->ours, CL_VERSION_MAX);
	if (error == 0)
		error = item_set_opt_str(root, "etag", item->etag, CL_ETAG_MAX);
	if (error == 0)
		error = item_set_opt_str(root, "url", item->url, CL_URL_MAX);
	if (error == 0)
		error = item_set_u64(root, "size", item->size);
	if (error == 0)
		error = ol_json_set_integer(root, "modified", item->modified);
	if (error == 0)
		error = ol_json_set_integer(root, "created", item->created);
	if (error == 0)
		error = ol_json_set_boolean(root, "read_only", item->read_only != 0);
	if (error == 0)
		error = ol_json_set_boolean(root, "unsafe", item->unsafe != 0);
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(root);

	/* Propagates serialization or validation failure cleanly. */
	if (error != 0)
		return error;

	/* Succeeded: caller owns the serialized JSON text. */
	return 0;
}

/*
 * Parses and validates a cloud item JSON record, ignoring unknown keys.
 */
int
cl_item_read(
	const void *bytes,
	size_t length,
	struct cl_item *item)
{
	struct mj_value *root;
	struct cl_item parsed;
	int64_t kind_val;
	int error;

	/* Rejects null outputs and parses the JSON root object. */
	if (item == NULL)
		return EINVAL;
	memset(&parsed, 0, sizeof(parsed));
	error = item_parse_object(bytes, length, &root);
	if (error != 0)
		return error;

	/* Extracts and validates kind, required name, and optional fields. */
	error = item_get_i64(root, "kind", 1, 0, &kind_val);
	if (error != 0 || kind_val < (int64_t)CL_FOLDER || kind_val > (int64_t)CL_SHORTCUT)
		error = EINVAL;
	if (error == 0)
		parsed.kind = (unsigned)kind_val;
	if (error == 0)
		error = item_get_str(root, "name", 1, CL_NAME_MAX, &parsed.name);
	if (error == 0 && parsed.name[0] == '\0')
		error = EINVAL;
	if (error == 0)
		error = item_get_str(root, "parent", 0, CL_ID_MAX, &parsed.parent);
	if (error == 0)
		error = item_get_str(root, "version", 0, CL_VERSION_MAX, &parsed.version);
	if (error == 0)
		error = item_get_str(root, "ours", 0, CL_VERSION_MAX, &parsed.ours);
	if (error == 0)
		error = item_get_str(root, "etag", 0, CL_ETAG_MAX, &parsed.etag);
	if (error == 0)
		error = item_get_str(root, "url", 0, CL_URL_MAX, &parsed.url);
	if (error == 0)
		error = item_get_u64(root, "size", 0, &parsed.size);
	if (error == 0)
		error = item_get_i64(root, "modified", 0, 0, &parsed.modified);
	if (error == 0)
		error = item_get_i64(root, "created", 0, 0, &parsed.created);
	if (error == 0)
		error = item_get_bool(root, "read_only", &parsed.read_only);
	if (error == 0)
		error = item_get_bool(root, "unsafe", &parsed.unsafe);
	mj_free(root);

	/* Discards partial allocations if any field failed validation. */
	if (error != 0) {
		cl_item_clear(&parsed);
		return error;
	}

	/* Replaces caller state only after full validation succeeds. */
	cl_item_clear(item);
	*item = parsed;
	return 0;
}

/*
 * Frees all owned strings in item and resets every field to zero.
 */
void
cl_item_clear(
	struct cl_item *item)
{
	/* Allows clearing NULL safely. */
	if (item == NULL)
		return;
	free(item->parent);
	free(item->name);
	free(item->version);
	free(item->ours);
	free(item->etag);
	free(item->url);
	memset(item, 0, sizeof(*item));
}

/*
 * Reports 1 when version matches either item->version or item->ours.
 */
int
cl_item_same(
	const struct cl_item *item,
	const char *version)
{
	int same;

	/* Rejects null or empty version strings. */
	if (item == NULL || version == NULL || version[0] == '\0')
		return 0;

	/* Checks the remote item's current version first. */
	if (item->version != NULL && item->version[0] != '\0') {
		same = strcmp(item->version, version);
		if (same == 0)
			return 1;
	}

	/* Checks the locally uploaded version tag when the service rewrote bytes. */
	if (item->ours != NULL && item->ours[0] != '\0') {
		same = strcmp(item->ours, version);
		if (same == 0)
			return 1;
	}

	/* Neither version matched. */
	return 0;
}

/*
 * Serializes a local cached copy record into a bounded JSON object string.
 */
int
cl_copy_store(
	const struct cl_copy *copy,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	struct mj_value *ranges_json;
	int error;

	/* Validates SHA-256 format and version cap before building JSON. */
	if (copy == NULL || text == NULL || length == NULL)
		return EINVAL;
	*text = NULL;
	*length = 0U;
	if (item_valid_opt_str(copy->version, CL_VERSION_MAX) != 0)
		return EINVAL;
	if (item_valid_sha256(copy->sha256) != 0)
		return EINVAL;

	/* Builds the JSON object including serialized unit ranges. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	ranges_json = NULL;
	error = item_set_u64(root, "file", copy->file);
	if (error == 0)
		error = item_set_u64(root, "size", copy->size);
	if (error == 0)
		error = item_set_opt_str(root, "version", copy->version, CL_VERSION_MAX);
	if (error == 0)
		error = ol_json_set_text(root, "sha256", copy->sha256);
	if (error == 0)
		error = cl_ranges_store(&copy->ranges, &ranges_json);
	if (error == 0) {
		error = mj_attach(root, "ranges", ranges_json);
		if (error == 0)
			ranges_json = NULL;
	}
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(ranges_json);
	mj_free(root);

	/* Propagates validation or serialization failure. */
	if (error != 0)
		return error;

	/* Succeeded: caller owns the serialized JSON text. */
	return 0;
}

/*
 * Parses and validates a local copy JSON record, ignoring unknown keys.
 */
int
cl_copy_read(
	const void *bytes,
	size_t length,
	struct cl_copy *copy)
{
	struct mj_value *root;
	struct mj_value *ranges_json;
	struct cl_copy parsed;
	uint64_t units;
	int error;

	/* Rejects null outputs and parses the JSON object root. */
	if (copy == NULL)
		return EINVAL;
	memset(&parsed, 0, sizeof(parsed));
	error = item_parse_object(bytes, length, &root);
	if (error != 0)
		return error;

	/* Validates required fields, SHA-256 hex, and unit ranges. */
	error = item_get_u64(root, "file", 1, &parsed.file);
	if (error == 0)
		error = item_get_u64(root, "size", 1, &parsed.size);
	if (error == 0)
		error = item_get_str(root, "version", 0, CL_VERSION_MAX, &parsed.version);
	if (error == 0)
		error = item_get_sha256(root, "sha256", parsed.sha256);
	if (error == 0) {
		ranges_json = mj_get(root, "ranges");
		if (ranges_json == NULL) {
			error = EINVAL;
		} else {
			units = item_units_for_size(parsed.size);
			error = cl_ranges_read(ranges_json, units, &parsed.ranges);
		}
	}
	mj_free(root);

	/* Releases partial allocations if any check failed. */
	if (error != 0) {
		cl_copy_clear(&parsed);
		return error;
	}

	/* Replaces caller state atomically on success. */
	cl_copy_clear(copy);
	*copy = parsed;
	return 0;
}

/*
 * Frees all heap memory owned by copy and resets its fields to zero.
 */
void
cl_copy_clear(
	struct cl_copy *copy)
{
	/* Allows clearing NULL safely. */
	if (copy == NULL)
		return;
	free(copy->version);
	cl_ranges_clear(&copy->ranges);
	memset(copy, 0, sizeof(*copy));
}

/*
 * Serializes an active local write record into a bounded JSON object string.
 */
int
cl_write_store(
	const struct cl_write *write,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	int error;

	/* Validates required fields, bounds, and base SHA-256 before building JSON. */
	if (write == NULL || text == NULL || length == NULL)
		return EINVAL;
	*text = NULL;
	*length = 0U;
	if (write->file == 0ULL)
		return EINVAL;
	if (write->object == NULL || write->object[0] == '\0' || strlen(write->object) > CL_ID_MAX)
		return EINVAL;
	if (write->boot[0] == '\0' || strlen(write->boot) > 32U)
		return EINVAL;
	if (write->parent == NULL || strlen(write->parent) > CL_ID_MAX)
		return EINVAL;
	if (write->name == NULL || write->name[0] == '\0' || strlen(write->name) > CL_NAME_MAX)
		return EINVAL;
	if (item_valid_opt_str(write->base, CL_VERSION_MAX) != 0 ||
	    item_valid_opt_str(write->replaces, CL_ID_MAX) != 0 ||
	    item_valid_opt_str(write->replaces_version, CL_VERSION_MAX) != 0)
		return EINVAL;
	if (item_valid_sha256(write->base_sha256) != 0)
		return EINVAL;

	/* Builds and serializes the JSON representation. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = item_set_u64(root, "file", write->file);
	if (error == 0)
		error = ol_json_set_text(root, "object", write->object);
	if (error == 0)
		error = ol_json_set_text(root, "boot", write->boot);
	if (error == 0)
		error = item_set_opt_str(root, "base", write->base, CL_VERSION_MAX);
	if (error == 0)
		error = ol_json_set_text(root, "base_sha256", write->base_sha256);
	if (error == 0)
		error = ol_json_set_text(root, "parent", write->parent);
	if (error == 0)
		error = ol_json_set_text(root, "name", write->name);
	if (error == 0)
		error = item_set_opt_str(root, "replaces", write->replaces, CL_ID_MAX);
	if (error == 0)
		error = item_set_opt_str(root, "replaces_version", write->replaces_version, CL_VERSION_MAX);
	if (error == 0)
		error = ol_json_set_integer(root, "modified", write->modified);
	if (error == 0)
		error = ol_json_set_integer(root, "since", write->since);
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(root);

	/* Propagates validation or serialization failure. */
	if (error != 0)
		return error;

	/* Succeeded: caller owns the serialized JSON text. */
	return 0;
}

/*
 * Parses and validates an active local write JSON record, ignoring unknown keys.
 */
int
cl_write_read(
	const void *bytes,
	size_t length,
	struct cl_write *write)
{
	struct mj_value *root;
	struct cl_write parsed;
	int error;

	/* Rejects null outputs and parses the JSON object root. */
	if (write == NULL)
		return EINVAL;
	memset(&parsed, 0, sizeof(parsed));
	parsed.modified = -1;
	error = item_parse_object(bytes, length, &root);
	if (error != 0)
		return error;

	/* Extracts required fields file, object, boot, parent, and name. */
	error = item_get_u64(root, "file", 1, &parsed.file);
	if (error == 0 && parsed.file == 0ULL)
		error = EINVAL;
	if (error == 0)
		error = item_get_str(root, "object", 1, CL_ID_MAX, &parsed.object);
	if (error == 0 && parsed.object[0] == '\0')
		error = EINVAL;
	if (error == 0)
		error = item_get_fixed_str(root, "boot", 1, 32U, parsed.boot, sizeof(parsed.boot));
	if (error == 0 && parsed.boot[0] == '\0')
		error = EINVAL;
	if (error == 0)
		error = item_get_str(root, "parent", 1, CL_ID_MAX, &parsed.parent);
	if (error == 0)
		error = item_get_str(root, "name", 1, CL_NAME_MAX, &parsed.name);
	if (error == 0 && parsed.name[0] == '\0')
		error = EINVAL;

	/* Extracts optional base, SHA-256, replacement, and timestamp fields. */
	if (error == 0)
		error = item_get_str(root, "base", 0, CL_VERSION_MAX, &parsed.base);
	if (error == 0)
		error = item_get_sha256(root, "base_sha256", parsed.base_sha256);
	if (error == 0)
		error = item_get_str(root, "replaces", 0, CL_ID_MAX, &parsed.replaces);
	if (error == 0)
		error = item_get_str(root, "replaces_version", 0, CL_VERSION_MAX, &parsed.replaces_version);
	if (error == 0)
		error = item_get_i64(root, "modified", 0, -1, &parsed.modified);
	if (error == 0)
		error = item_get_i64(root, "since", 0, 0, &parsed.since);
	mj_free(root);

	/* Releases partial allocations if any check failed. */
	if (error != 0) {
		cl_write_clear(&parsed);
		return error;
	}

	/* Replaces caller state atomically on success. */
	cl_write_clear(write);
	*write = parsed;
	return 0;
}

/*
 * Frees all owned strings in write and resets every field to zero.
 */
void
cl_write_clear(
	struct cl_write *write)
{
	/* Allows clearing NULL safely. */
	if (write == NULL)
		return;
	free(write->object);
	free(write->base);
	free(write->parent);
	free(write->name);
	free(write->replaces);
	free(write->replaces_version);
	memset(write, 0, sizeof(*write));
}

/*
 * Serializes a queued edit patch and up to CL_SENT_MAX uncertain attempts
 * into a bounded JSON object string.
 */
int
cl_edit_store(
	const struct cl_edit *edit,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	struct mj_value *sent_arr;
	struct mj_value *sent_obj;
	unsigned index;
	int error;

	/* Validates operation code, string bounds, and sent array count. */
	if (edit == NULL || text == NULL || length == NULL)
		return EINVAL;
	*text = NULL;
	*length = 0U;
	if (edit->op < (unsigned)CL_MAKE || edit->op > (unsigned)CL_REMOVE)
		return EINVAL;
	if (edit->sent_count > CL_SENT_MAX)
		return EINVAL;
	if (item_valid_opt_str(edit->parent, CL_ID_MAX) != 0 ||
	    item_valid_opt_str(edit->name, CL_NAME_MAX) != 0 ||
	    item_valid_opt_str(edit->version, CL_VERSION_MAX) != 0 ||
	    item_valid_opt_str(edit->replaces, CL_ID_MAX) != 0 ||
	    item_valid_opt_str(edit->replaces_version, CL_VERSION_MAX) != 0)
		return EINVAL;
	for (index = 0U; index < edit->sent_count; index++) {
		if (item_valid_opt_str(edit->sent[index].parent, CL_ID_MAX) != 0 ||
		    item_valid_opt_str(edit->sent[index].name, CL_NAME_MAX) != 0 ||
		    item_valid_opt_str(edit->sent[index].version, CL_VERSION_MAX) != 0)
			return EINVAL;
	}

	/* Builds the patch object and attaches any uncertain prior sent attempts. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_integer(root, "op", (int64_t)edit->op);
	if (error == 0)
		error = ol_json_set_boolean(root, "folder", edit->folder != 0);
	if (error == 0)
		error = item_set_opt_str(root, "parent", edit->parent, CL_ID_MAX);
	if (error == 0)
		error = item_set_opt_str(root, "name", edit->name, CL_NAME_MAX);
	if (error == 0)
		error = item_set_opt_str(root, "version", edit->version, CL_VERSION_MAX);
	if (error == 0)
		error = item_set_opt_str(root, "replaces", edit->replaces, CL_ID_MAX);
	if (error == 0)
		error = item_set_opt_str(root, "replaces_version", edit->replaces_version, CL_VERSION_MAX);
	if (error == 0)
		error = ol_json_set_integer(root, "modified", edit->modified);
	if (error == 0)
		error = ol_json_set_boolean(root, "tree", edit->tree != 0);
	if (error == 0)
		error = ol_json_set_boolean(root, "early", edit->early != 0);
	if (error == 0 && edit->sent_count > 0U) {
		sent_arr = mj_new(MJ_ARRAY);
		if (sent_arr == NULL) {
			error = ENOMEM;
		} else {
			error = mj_attach(root, "sent", sent_arr);
			if (error != 0)
				mj_free(sent_arr);
		}
		for (index = 0U; error == 0 && index < edit->sent_count; index++) {
			sent_obj = mj_new(MJ_OBJECT);
			if (sent_obj == NULL) {
				error = ENOMEM;
				break;
			}
			mj_append(sent_arr, sent_obj);
			error = item_set_opt_str(sent_obj, "parent", edit->sent[index].parent, CL_ID_MAX);
			if (error == 0)
				error = item_set_opt_str(sent_obj, "name", edit->sent[index].name, CL_NAME_MAX);
			if (error == 0)
				error = item_set_opt_str(sent_obj, "version", edit->sent[index].version, CL_VERSION_MAX);
		}
	}
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(root);

	/* Propagates validation or serialization failure. */
	if (error != 0)
		return error;

	/* Succeeded: caller owns the serialized JSON text. */
	return 0;
}

/*
 * Parses and validates a queued edit JSON record, ignoring unknown keys.
 */
int
cl_edit_read(
	const void *bytes,
	size_t length,
	struct cl_edit *edit)
{
	struct mj_value *root;
	struct mj_value *sent_val;
	struct mj_value *entry;
	struct cl_edit parsed;
	int64_t op_val;
	int error;

	/* Rejects null outputs and parses the JSON object root. */
	if (edit == NULL)
		return EINVAL;
	memset(&parsed, 0, sizeof(parsed));
	parsed.modified = -1;
	error = item_parse_object(bytes, length, &root);
	if (error != 0)
		return error;

	/* Validates required operation code and optional patch fields. */
	error = item_get_i64(root, "op", 1, 0, &op_val);
	if (error != 0 || op_val < (int64_t)CL_MAKE || op_val > (int64_t)CL_REMOVE)
		error = EINVAL;
	if (error == 0)
		parsed.op = (unsigned)op_val;
	if (error == 0)
		error = item_get_bool(root, "folder", &parsed.folder);
	if (error == 0)
		error = item_get_str(root, "parent", 0, CL_ID_MAX, &parsed.parent);
	if (error == 0)
		error = item_get_str(root, "name", 0, CL_NAME_MAX, &parsed.name);
	if (error == 0)
		error = item_get_str(root, "version", 0, CL_VERSION_MAX, &parsed.version);
	if (error == 0)
		error = item_get_str(root, "replaces", 0, CL_ID_MAX, &parsed.replaces);
	if (error == 0)
		error = item_get_str(root, "replaces_version", 0, CL_VERSION_MAX, &parsed.replaces_version);
	if (error == 0)
		error = item_get_i64(root, "modified", 0, -1, &parsed.modified);
	if (error == 0)
		error = item_get_bool(root, "tree", &parsed.tree);
	if (error == 0)
		error = item_get_bool(root, "early", &parsed.early);

	/* Parses optional prior sent attempts array capped at CL_SENT_MAX entries. */
	if (error == 0) {
		sent_val = mj_get(root, "sent");
		if (sent_val != NULL) {
			if (sent_val->type != MJ_ARRAY) {
				error = EINVAL;
			} else {
				for (entry = sent_val->child; entry != NULL; entry = entry->next) {
					if (parsed.sent_count >= CL_SENT_MAX || entry->type != MJ_OBJECT) {
						error = EINVAL;
						break;
					}
					error = item_get_str(entry, "parent", 0, CL_ID_MAX, &parsed.sent[parsed.sent_count].parent);
					if (error == 0)
						error = item_get_str(entry, "name", 0, CL_NAME_MAX, &parsed.sent[parsed.sent_count].name);
					if (error == 0)
						error = item_get_str(entry, "version", 0, CL_VERSION_MAX, &parsed.sent[parsed.sent_count].version);
					if (error != 0)
						break;
					parsed.sent_count++;
				}
			}
		}
	}
	mj_free(root);

	/* Releases partial allocations if any check failed. */
	if (error != 0) {
		cl_edit_clear(&parsed);
		return error;
	}

	/* Replaces caller state atomically on success. */
	cl_edit_clear(edit);
	*edit = parsed;
	return 0;
}

/*
 * Frees all owned strings in edit and its sent array, resetting fields to zero.
 */
void
cl_edit_clear(
	struct cl_edit *edit)
{
	unsigned index;

	/* Allows clearing NULL safely. */
	if (edit == NULL)
		return;
	free(edit->parent);
	free(edit->name);
	free(edit->version);
	free(edit->replaces);
	free(edit->replaces_version);
	for (index = 0U; index < CL_SENT_MAX; index++) {
		free(edit->sent[index].parent);
		free(edit->sent[index].name);
		free(edit->sent[index].version);
	}
	memset(edit, 0, sizeof(*edit));
}

/* Validates that hex is either empty or 64 lowercase hexadecimal digits. */
static int
item_valid_sha256(
	const char *hex)
{
	size_t index;
	char ch;

	/* Accepts empty string to indicate unknown or unverified hash. */
	if (hex[0] == '\0')
		return 0;

	/* Requires exactly 64 lowercase hex characters. */
	for (index = 0U; index < 64U; index++) {
		ch = hex[index];
		if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
			return EINVAL;
	}
	if (hex[64] != '\0')
		return EINVAL;
	return 0;
}

/* Checks that an optional string pointer is NULL or within max_len bytes. */
static int
item_valid_opt_str(
	const char *text,
	size_t max_len)
{
	if (text == NULL)
		return 0;
	if (strlen(text) > max_len)
		return EINVAL;
	return 0;
}

/* Writes key into obj when text is non-NULL and within max_len bytes. */
static int
item_set_opt_str(
	struct mj_value *obj,
	const char *key,
	const char *text,
	size_t max_len)
{
	if (text == NULL)
		return 0;
	if (strlen(text) > max_len)
		return EINVAL;
	return ol_json_set_text(obj, key, text);
}

/* Writes an unsigned 64-bit integer as a JSON number field in obj. */
static int
item_set_u64(
	struct mj_value *obj,
	const char *key,
	uint64_t value)
{
	char text[32];

	snprintf(text, sizeof(text), "%llu", (unsigned long long)value);
	return mj_set(obj, key, MJ_NUMBER, text);
}

/* Extracts and duplicates a bounded string field from obj. */
static int
item_get_str(
	struct mj_value *obj,
	const char *key,
	int required,
	size_t max_len,
	char **out)
{
	struct mj_value *node;
	char *copy;

	*out = NULL;
	node = mj_get(obj, key);
	if (node == NULL) {
		if (required != 0)
			return EINVAL;
		return 0;
	}
	if (node->type != MJ_STRING || node->text == NULL)
		return EINVAL;
	if (strlen(node->text) > max_len)
		return EINVAL;
	copy = strdup(node->text);
	if (copy == NULL)
		return ENOMEM;
	*out = copy;
	return 0;
}

/* Extracts a bounded string field into a fixed-size caller buffer. */
static int
item_get_fixed_str(
	struct mj_value *obj,
	const char *key,
	int required,
	size_t max_len,
	char *out,
	size_t out_cap)
{
	struct mj_value *node;
	size_t len;

	if (out_cap > 0U)
		out[0] = '\0';
	node = mj_get(obj, key);
	if (node == NULL) {
		if (required != 0)
			return EINVAL;
		return 0;
	}
	if (node->type != MJ_STRING || node->text == NULL)
		return EINVAL;
	len = strlen(node->text);
	if (len > max_len || len >= out_cap)
		return EINVAL;
	memcpy(out, node->text, len + 1U);
	return 0;
}

/* Extracts and validates an optional SHA-256 hex string into out[65]. */
static int
item_get_sha256(
	struct mj_value *obj,
	const char *key,
	char out[65])
{
	int error;

	error = item_get_fixed_str(obj, key, 0, 64U, out, 65U);
	if (error != 0)
		return error;
	return item_valid_sha256(out);
}

/* Extracts an unsigned 64-bit integer from a JSON number field in obj. */
static int
item_get_u64(
	struct mj_value *obj,
	const char *key,
	int required,
	uint64_t *out)
{
	struct mj_value *node;
	const char *cursor;
	uint64_t value;
	unsigned digit;

	*out = 0ULL;
	node = mj_get(obj, key);
	if (node == NULL) {
		if (required != 0)
			return EINVAL;
		return 0;
	}
	if (node->type != MJ_NUMBER || node->text == NULL || node->text[0] == '\0')
		return EINVAL;
	value = 0ULL;
	for (cursor = node->text; *cursor != '\0'; cursor++) {
		if (*cursor < '0' || *cursor > '9')
			return EINVAL;
		digit = (unsigned)(*cursor - '0');
		if (value > (UINT64_MAX - (uint64_t)digit) / 10ULL)
			return EINVAL;
		value = value * 10ULL + (uint64_t)digit;
	}
	*out = value;
	return 0;
}

/* Extracts an int64_t field from obj, rejecting non-integer or out-of-range values. */
static int
item_get_i64(
	struct mj_value *obj,
	const char *key,
	int required,
	int64_t fallback,
	int64_t *out)
{
	struct mj_value *node;
	int error;

	*out = fallback;
	node = mj_get(obj, key);
	if (node == NULL) {
		if (required != 0)
			return EINVAL;
		return 0;
	}
	if (node->type != MJ_NUMBER)
		return EINVAL;
	error = ol_json_integer(obj, key, out);
	if (error != 0)
		return EINVAL;
	return 0;
}

/* Extracts an optional JSON boolean field, defaulting to 0 when omitted. */
static int
item_get_bool(
	struct mj_value *obj,
	const char *key,
	int *out)
{
	struct mj_value *node;
	int error;

	*out = 0;
	node = mj_get(obj, key);
	if (node == NULL)
		return 0;
	error = ol_json_boolean(obj, key, out);
	if (error != 0)
		return EINVAL;
	return 0;
}

/* Computes the number of 64 KiB units covering size bytes without overflow. */
static uint64_t
item_units_for_size(
	uint64_t size)
{
	uint64_t units;

	units = size / 65536ULL;
	if ((size % 65536ULL) != 0ULL)
		units++;
	return units;
}

/* Parses bytes into a JSON tree and requires the root value to be an object. */
static int
item_parse_object(
	const void *bytes,
	size_t length,
	struct mj_value **root_out)
{
	struct mj_value *root;
	int error;

	*root_out = NULL;
	error = ol_json_parse(bytes, length, &root);
	if (error != 0)
		return error;
	if (root == NULL || root->type != MJ_OBJECT) {
		mj_free(root);
		return EINVAL;
	}
	*root_out = root;
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Import maps: the maps of a document's <script type="importmap">, merged
 * into one, and the module specifiers resolved under it (the HTML
 * Standard's "Import maps" and "resolve a module specifier").
 *
 * A map is read with the parser of JSON.parse and kept as C strings, every
 * URL serialized (a local file's as its file: URL); script values are held
 * only while a map is read.  A later map adds rules and takes none away:
 * an older rule wins, and a rule that would change what a specifier
 * resolved to before the map came is left out.
 *
 * The Standard orders keys and scope prefixes by their UTF-16 code units.
 * The rules here are kept in the reverse order of strcmp, which orders
 * UTF-8 the same way but for a surrogate pair against a character from
 * U+E000 on.
 */

#define VM_SLOT_API 1

#include "page/page.h"
#include "bind/internal.h"
#include "base/os-file.h"
#include "net/net.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * One rule of a map: a key and the URL it stands for (NULL: the key is
 * blocked).  The integrity of a map is kept the same way, a module's URL and
 * its metadata.  The key is the first member: the searches read it there.
 */
struct import_rule {
	char *key;
	char *address;
};

/*
 * One scope of a map: the URL prefix of the modules it is for, and their
 * rules.  The prefix is the first member: the searches read it there.
 */
struct import_scope {
	char *prefix;
	/* struct import_rule, the keys descending. */
	struct wb_vector rules;
};

/* One specifier that was resolved: no map that comes later may change what it gave. */
struct import_seen {
	char *base;
	char *specifier;
	/* Whether the specifier is a URL, and whether its scheme is special. */
	int as_url;
	int special;
	/* The hash of the base and the specifier, and the next record of its bucket (its index and one, 0 for none). */
	uint32_t hash;
	size_t next;
};

/* The maps of one module state, merged, and what was resolved under them. */
struct page_import_map {
	/* struct import_rule, the keys descending. */
	struct wb_vector imports;
	/* struct import_scope, the prefixes descending. */
	struct wb_vector scopes;
	/* struct import_rule, the URLs descending. */
	struct wb_vector integrity;
	/* struct import_seen */
	struct wb_vector seen;
	/* The first record of each bucket of hashes (its index and one, 0 for none); the count is a power of two, 0 before the first record. */
	size_t *buckets;
	size_t bucket_count;
};

static void import_map_init(struct page_import_map *map);
static void import_map_clear(struct page_import_map *map);
static int import_map_ensure(struct page_modules *modules);
static void import_rules_release(struct wb_vector *rules);
static size_t import_search(const struct wb_vector *items, const char *key, int *found);
static int import_insert(struct wb_vector *items, size_t at, const void *item);
static int import_rules_put(struct wb_vector *rules, const char *key, const char *address);
static int import_ends_slash(const char *text);
static int import_url_like(const char *specifier);
static int import_url_parse(const char *text, const char *base, struct wb_buffer *out);
static int import_resolve_url_like(const char *specifier, const char *base, struct wb_buffer *out);
static int import_url_of(const char *location, struct wb_buffer *out);
static int import_url_special(const char *url, int *special);
static void import_warn(struct bind_window *window, const char *format, const char *name);
static int import_throw(struct vm_realm *realm, const char *message);
static int import_is_object(struct vm_realm *realm, const vm_value *value, int *is_object);
static int import_keys(struct vm_realm *realm, const vm_value *object, struct wb_vector *keys);
static int import_key_text(vm_value key, struct wb_buffer *out);
static int import_value_text(vm_value value, struct wb_buffer *out, int *is_string);
static int import_parse(struct bind_window *window, const uint16_t *text, size_t length, const char *base, struct page_import_map *map);
static int import_parse_section(struct bind_window *window, const vm_value *root, vm_value key, const char *name, const char *base, struct page_import_map *map);
static int import_parse_specifiers(struct bind_window *window, const vm_value *object, const char *base, struct wb_vector *rules);
static int import_parse_specifier(struct bind_window *window, const vm_value *object, vm_key key, const char *base, struct wb_vector *rules);
static int import_parse_scopes(struct bind_window *window, const vm_value *object, const char *base, struct wb_vector *scopes);
static int import_parse_scope(struct bind_window *window, const vm_value *object, vm_key key, const char *base, struct wb_vector *scopes);
static int import_parse_integrity(struct bind_window *window, const vm_value *object, const char *base, struct wb_vector *integrity);
static int import_scope_put(struct wb_vector *scopes, const char *prefix, struct wb_vector *rules);
static int import_scope_applies(const char *prefix, const char *base);
static int import_affects(const char *key, const struct import_seen *seen);
static void import_drop_seen(struct bind_window *window, struct wb_vector *rules, const struct import_seen *seen);
static int import_merge_rules(struct bind_window *window, struct wb_vector *into, struct wb_vector *from);
static int import_merge(struct bind_window *window, struct page_import_map *map, struct page_import_map *fresh);
static int import_match(const struct wb_vector *rules, const char *normalized, int as_url, int special, struct wb_buffer *url, const char **why);
static int import_seen_grow(struct page_import_map *map);
static int import_seen_add(struct page_modules *modules, const char *base, const char *specifier, int as_url, int special);

/*
 * Reads a map's text and merges it into a module state's map.
 *
 * A text that is not a map is reported to the window (a SyntaxError or a
 * TypeError in an error event) and changes nothing.  base is the document's
 * base URL when its script was prepared (a local file's as its path too).
 *
 * Returns 0, or ENOMEM.
 */
int
page_import_map_register(
	struct page_modules *modules,
	struct bind_window *window,
	const uint16_t *text,
	size_t length,
	const char *base)
{
	struct page_import_map fresh;
	struct wb_buffer base_url;
	struct vm_realm *realm;
	int status;

	/* Reads the text into a map of its own. */
	import_map_init(&fresh);
	wb_buffer_init(&base_url);
	status = import_url_of(base, &base_url);
	if (status == 0)
		status = import_parse(window, text, length, wb_buffer_string(&base_url), &fresh);
	wb_buffer_release(&base_url);

	/* A text that is not a map is an exception of the window's. */
	if (status == VM_THROWN) {
		import_map_clear(&fresh);
		realm = window->realm;
		bind_report_exception_at(window, realm->exception, 1U, 1U);
		realm->exception = VM_VALUE_UNDEFINED;
		return 0;
	}

	/* Adds its rules to the state's. */
	if (status == 0)
		status = import_map_ensure(modules);
	if (status == 0)
		status = import_merge(window, modules->import_map, &fresh);
	import_map_clear(&fresh);
	if (status != 0)
		return status;

	/* Succeeded: the map is in force. */
	return 0;
}

/*
 * Resolves a module specifier against a base URL (a local file's path too)
 * under a module state's map, and notes that it was resolved; writes the
 * serialized URL to url.
 *
 * A state of NULL has no map and notes nothing.  Returns 0; EINVAL when the
 * specifier names no URL, with *why saying what the map refused (NULL when
 * no rule of it was at fault); or ENOMEM.
 */
int
page_import_map_resolve(
	struct page_modules *modules,
	const char *base,
	const char *specifier,
	struct wb_buffer *url,
	const char **why)
{
	const struct page_import_map *map;
	const struct import_scope *scope;
	struct wb_buffer base_url;
	struct wb_buffer as_text;
	const char *normalized;
	size_t index;
	int applies;
	int as_url;
	int special;
	int status;

	*why = NULL;
	wb_buffer_init(&base_url);
	wb_buffer_init(&as_text);

	/* A specifier that is a URL is named by its serialization, any other by itself. */
	as_url = 0;
	special = 0;
	status = import_url_of(base, &base_url);
	if (status == 0) {
		status = import_resolve_url_like(specifier, wb_buffer_string(&base_url), &as_text);
		if (status == 0)
			as_url = 1;
		else if (status == EINVAL)
			status = 0;
	}
	normalized = specifier;
	if (as_url) {
		normalized = wb_buffer_string(&as_text);
		if (status == 0)
			status = import_url_special(normalized, &special);
	}
	if (status != 0)
		goto done;

	/* The scopes the base is in come first, the longest prefix first, then the imports. */
	map = NULL;
	if (modules != NULL)
		map = modules->import_map;
	status = ENOENT;
	for (index = 0; map != NULL && status == ENOENT && index < map->scopes.count; index++) {
		scope = wb_vector_at(&map->scopes, index);
		applies = import_scope_applies(scope->prefix, wb_buffer_string(&base_url));
		if (applies)
			status = import_match(&scope->rules, normalized, as_url, special, url, why);
	}
	if (map != NULL && status == ENOENT)
		status = import_match(&map->imports, normalized, as_url, special, url, why);

	/* A specifier no rule names is the URL it is. */
	if (status == ENOENT) {
		status = EINVAL;
		if (as_url)
			status = wb_buffer_append(url, as_text.data, as_text.length);
	}

	/* What was resolved stays as it was resolved. */
	if (status == 0 && modules != NULL)
		status = import_seen_add(modules, wb_buffer_string(&base_url), normalized, as_url, special);

done:
	wb_buffer_release(&as_text);
	wb_buffer_release(&base_url);
	if (status != 0)
		return status;

	/* Succeeded: the URL is written. */
	return 0;
}

/*
 * Tells whether a module's bytes match the integrity a map gives for its URL
 * (a local file's path too); a map that gives none matches.
 */
int
page_import_map_integrity_ok(
	const struct page_import_map *map,
	const char *url,
	const unsigned char *bytes,
	size_t length)
{
	const struct import_rule *rule;
	struct wb_buffer serialized;
	size_t at;
	int found;
	int matches;
	int status;

	/* No map says nothing of any module. */
	if (map == NULL || map->integrity.count == 0)
		return 1;

	/* A module whose URL cannot be written cannot be checked. */
	wb_buffer_init(&serialized);
	status = import_url_of(url, &serialized);
	if (status != 0) {
		wb_buffer_release(&serialized);
		return 0;
	}

	/* The metadata of its URL, if the map has any. */
	matches = 1;
	at = import_search(&map->integrity, wb_buffer_string(&serialized), &found);
	if (found) {
		rule = wb_vector_at(&map->integrity, at);
		matches = wb_integrity_matches(rule->address, bytes, length);
	}
	wb_buffer_release(&serialized);

	/* Succeeded: whether the bytes may run. */
	return matches;
}

/* Frees a module state's map and what it remembers (NULL is none). */
void
page_import_map_release(
	struct page_import_map *map)
{
	/* A state that had no map and resolved nothing. */
	if (map == NULL)
		return;
	import_map_clear(map);
	free(map);
}

/* Starts a map empty. */
static void
import_map_init(
	struct page_import_map *map)
{
	wb_vector_init(&map->imports, sizeof(struct import_rule));
	wb_vector_init(&map->scopes, sizeof(struct import_scope));
	wb_vector_init(&map->integrity, sizeof(struct import_rule));
	wb_vector_init(&map->seen, sizeof(struct import_seen));
	map->buckets = NULL;
	map->bucket_count = 0;
}

/* Frees what a map holds. */
static void
import_map_clear(
	struct page_import_map *map)
{
	struct import_scope *scope;
	struct import_seen *seen;
	size_t index;

	/* The rules, then the scopes with theirs. */
	import_rules_release(&map->imports);
	import_rules_release(&map->integrity);
	for (index = 0; index < map->scopes.count; index++) {
		scope = wb_vector_at(&map->scopes, index);
		free(scope->prefix);
		import_rules_release(&scope->rules);
	}
	wb_vector_release(&map->scopes);

	/* What was resolved. */
	for (index = 0; index < map->seen.count; index++) {
		seen = wb_vector_at(&map->seen, index);
		free(seen->base);
		free(seen->specifier);
	}
	wb_vector_release(&map->seen);
	free(map->buckets);
	map->buckets = NULL;
	map->bucket_count = 0;
}

/* Gives a module state its map, when it has none. */
static int
import_map_ensure(
	struct page_modules *modules)
{
	struct page_import_map *map;

	/* A state keeps one map for its whole life. */
	if (modules->import_map != NULL)
		return 0;
	map = malloc(sizeof(*map));
	if (map == NULL)
		return ENOMEM;
	import_map_init(map);
	modules->import_map = map;

	/* Succeeded: the state has a map. */
	return 0;
}

/* Frees a list of rules. */
static void
import_rules_release(
	struct wb_vector *rules)
{
	struct import_rule *rule;
	size_t index;

	/* A rule moved to another list holds nothing. */
	for (index = 0; index < rules->count; index++) {
		rule = wb_vector_at(rules, index);
		free(rule->key);
		free(rule->address);
	}
	wb_vector_release(rules);
}

/* Finds a key's place in rules or scopes, whose keys are descending: its index when found, else where it goes. */
static size_t
import_search(
	const struct wb_vector *items,
	const char *key,
	int *found)
{
	const char *const *at;
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* Halves the range until the key or its place is left. */
	*found = 0;
	low = 0;
	high = items->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		at = wb_vector_at(items, middle);
		order = strcmp(*at, key);
		if (order == 0) {
			*found = 1;
			return middle;
		}
		if (order > 0)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Where the key would be put. */
	return low;
}

/* Puts an item at a place of a vector, the ones from there on moving up. */
static int
import_insert(
	struct wb_vector *items,
	size_t at,
	const void *item)
{
	unsigned char *bytes;
	size_t size;
	int status;

	/* Grows the vector, then makes the gap. */
	status = wb_vector_push(items, item);
	if (status != 0)
		return status;
	size = items->item_size;
	bytes = items->items;
	memmove(bytes + (at + 1U) * size, bytes + at * size, (items->count - 1U - at) * size);
	memcpy(bytes + at * size, item, size);

	/* Succeeded: the item is in its place. */
	return 0;
}

/* Sets the address of a key in a list (NULL blocks it); a later rule of one map takes the earlier one's place. */
static int
import_rules_put(
	struct wb_vector *rules,
	const char *key,
	const char *address)
{
	struct import_rule rule;
	struct import_rule *held;
	char *copy;
	size_t at;
	int found;
	int status;

	/* The address's own copy. */
	copy = NULL;
	if (address != NULL) {
		copy = strdup(address);
		if (copy == NULL)
			return ENOMEM;
	}

	/* A key the list has already takes the new address. */
	at = import_search(rules, key, &found);
	if (found) {
		held = wb_vector_at(rules, at);
		free(held->address);
		held->address = copy;
		return 0;
	}

	/* A new rule. */
	rule.key = strdup(key);
	rule.address = copy;
	if (rule.key == NULL) {
		free(copy);
		return ENOMEM;
	}
	status = import_insert(rules, at, &rule);
	if (status != 0) {
		free(rule.key);
		free(rule.address);
		return status;
	}

	/* Succeeded: the rule is in the list. */
	return 0;
}

/* Tells whether a text ends with a slash. */
static int
import_ends_slash(
	const char *text)
{
	size_t length;

	/* An empty text ends with nothing. */
	length = strlen(text);
	if (length == 0)
		return 0;
	if (text[length - 1U] != '/')
		return 0;

	/* Succeeded: it ends with one. */
	return 1;
}

/* Tells whether a specifier is a URL relative to its base ("/", "./" or "../" first). */
static int
import_url_like(
	const char *specifier)
{
	if (strncmp(specifier, "/", 1U) == 0)
		return 1;
	if (strncmp(specifier, "./", 2U) == 0)
		return 1;
	if (strncmp(specifier, "../", 3U) == 0)
		return 1;
	return 0;
}

/* Parses a text as a URL against a base URL (NULL: none) and appends its serialization; EINVAL when it is no URL. */
static int
import_url_parse(
	const char *text,
	const char *base,
	struct wb_buffer *out)
{
	struct net_url base_url;
	struct net_url url;
	int status;

	/* The base, when there is one. */
	memset(&base_url, 0, sizeof(base_url));
	memset(&url, 0, sizeof(url));
	status = 0;
	if (base != NULL)
		status = net_url_parse(base, strlen(base), NULL, &base_url);

	/* The text against it. */
	if (status == 0 && base != NULL)
		status = net_url_parse(text, strlen(text), &base_url, &url);
	else if (status == 0)
		status = net_url_parse(text, strlen(text), NULL, &url);
	if (base != NULL)
		net_url_release(&base_url);
	if (status != 0) {
		if (status == ENOMEM)
			return status;
		return EINVAL;
	}

	/* The serialization. */
	status = net_url_serialize(&url, 0, out);
	net_url_release(&url);
	if (status != 0)
		return status;

	/* Succeeded: the URL is written. */
	return 0;
}

/* Resolves a specifier that is a URL: a relative one against the base, any other as it stands; EINVAL when it is none. */
static int
import_resolve_url_like(
	const char *specifier,
	const char *base,
	struct wb_buffer *out)
{
	int relative;
	int status;

	/* Only a specifier that starts as a path reads the base. */
	relative = import_url_like(specifier);
	if (!relative)
		base = NULL;
	status = import_url_parse(specifier, base, out);
	if (status != 0)
		return status;

	/* Succeeded: the URL is written. */
	return 0;
}

/* Writes a location as a serialized URL: a local file's path as its file: URL, a text that is no URL as it is. */
static int
import_url_of(
	const char *location,
	struct wb_buffer *out)
{
	int absolute;
	int status;

	/* A path names a file. */
	absolute = wb_os_path_is_absolute(location);
	if (absolute) {
		status = net_url_from_file_path(location, out);
		if (status != 0)
			return status;
		return 0;
	}

	/* A URL by its serialization. */
	status = import_url_parse(location, NULL, out);
	if (status == EINVAL) {
		wb_buffer_clear(out);
		status = wb_buffer_append_string(out, location);
	}
	if (status != 0)
		return status;

	/* Succeeded: the location is written. */
	return 0;
}

/* Tells whether a serialized URL's scheme is special. */
static int
import_url_special(
	const char *url,
	int *special)
{
	struct net_url parsed;
	int status;

	/* The URL was serialized here, so it parses. */
	memset(&parsed, 0, sizeof(parsed));
	*special = 0;
	status = net_url_parse(url, strlen(url), NULL, &parsed);
	if (status != 0) {
		if (status == ENOMEM)
			return status;
		return 0;
	}
	*special = net_url_is_special(&parsed);
	net_url_release(&parsed);

	/* Succeeded: whether it is special is told. */
	return 0;
}

/* Says on the console that a part of a map is left out (name is put at the format's %s). */
static void
import_warn(
	struct bind_window *window,
	const char *format,
	const char *name)
{
	struct wb_buffer message;
	int status;

	/* A warning that cannot be made is not said. */
	wb_buffer_init(&message);
	status = wb_buffer_printf(&message, format, name);
	if (status == 0)
		bind_console(window, BIND_CONSOLE_WARN, wb_buffer_string(&message));
	wb_buffer_release(&message);
}

/* Throws the TypeError of a text that is no map. */
static int
import_throw(
	struct vm_realm *realm,
	const char *message)
{
	int status;

	status = vm_throw_error(realm, VM_ERROR_TYPE, message);
	return status;
}

/* Tells whether a value is a JSON object (not an array and not a primitive). */
static int
import_is_object(
	struct vm_realm *realm,
	const vm_value *value,
	int *is_object)
{
	int is_array;
	int object;
	int status;

	/* A primitive is none. */
	*is_object = 0;
	object = vm_value_is_object(*value);
	if (!object)
		return 0;

	/* Neither is an array. */
	is_array = 0;
	status = vm_is_array(realm, *value, &is_array);
	if (status != 0)
		return status;
	if (!is_array)
		*is_object = 1;

	/* Succeeded: the answer is told. */
	return 0;
}

/* Lists the own enumerable string keys of a parsed object, into a vector the caller pins. */
static int
import_keys(
	struct vm_realm *realm,
	const vm_value *object,
	struct wb_vector *keys)
{
	uint32_t attributes;
	vm_value key;
	size_t index;
	size_t kept;
	int is_index;
	int is_string;
	int found;
	int status;

	/* All of them, then only the names that are strings and enumerable. */
	status = vm_own_property_keys(realm, vm_object_of(*object), keys);
	if (status != 0)
		return status;
	kept = 0;
	for (index = 0; index < keys->count; index++) {
		key = *(vm_value *)wb_vector_at(keys, index);
		is_index = vm_value_is_int32(key);
		is_string = vm_value_is_string(key);
		if (!is_index && !is_string)
			continue;
		status = vm_get_own_attributes(realm, vm_object_of(*object), key, &attributes, &found);
		if (status != 0)
			return status;
		if (!found || (attributes & VM_PROPERTY_ENUMERABLE) == 0U)
			continue;
		/* Read again: the look at the attributes may have moved the key, and the caller pins the vector alone. */
		*(vm_value *)wb_vector_at(keys, kept) = *(vm_value *)wb_vector_at(keys, index);
		kept++;
	}
	keys->count = kept;

	/* Succeeded: the keys are listed. */
	return 0;
}

/* Writes a key's name as UTF-8. */
static int
import_key_text(
	vm_value key,
	struct wb_buffer *out)
{
	int is_index;
	int status;

	/* An array index is kept as a number. */
	is_index = vm_value_is_int32(key);
	if (is_index) {
		status = wb_buffer_printf(out, "%ld", (long)vm_value_as_int32(key));
		return status;
	}
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(key), out);
	return status;
}

/* Writes a value that is a string as UTF-8; *is_string is 0 for another value and for one a C string cannot hold. */
static int
import_value_text(
	vm_value value,
	struct wb_buffer *out,
	int *is_string)
{
	size_t length;
	int status;

	/* Only a string names anything. */
	*is_string = vm_value_is_string(value);
	if (!*is_string)
		return 0;
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), out);
	if (status != 0)
		return status;

	/* One with a NUL in it cannot be a C string. */
	length = strlen(wb_buffer_string(out));
	if (length != out->length)
		*is_string = 0;

	/* Succeeded: the text is written. */
	return 0;
}

/*
 * Reads a map's text into an empty map.  0; VM_THROWN with the SyntaxError
 * or TypeError of a text that is no map; or ENOMEM.
 */
static int
import_parse(
	struct bind_window *window,
	const uint16_t *text,
	size_t length,
	const char *base,
	struct page_import_map *map)
{
	struct wb_vector keys;
	struct wb_buffer name;
	struct vm_realm *realm;
	vm_value root;
	vm_value key;
	size_t mark;
	size_t index;
	int is_object;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &root);
	wb_vector_init(&keys, sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &keys);
	wb_buffer_init(&name);

	/* The text as JSON, whose top is an object. */
	is_object = 0;
	status = js_json_parse_units(realm, text, length, &root);
	if (status == 0)
		status = import_is_object(realm, &root, &is_object);
	if (status == 0 && !is_object)
		status = import_throw(realm, "Failed to parse the import map: it must be a JSON object");

	/* Each member by its name. */
	if (status == 0)
		status = import_keys(realm, &root, &keys);
	for (index = 0; status == 0 && index < keys.count; index++) {
		key = *(vm_value *)wb_vector_at(&keys, index);
		wb_buffer_clear(&name);
		status = import_key_text(key, &name);
		if (status == 0)
			status = import_parse_section(window, &root, key, wb_buffer_string(&name), base, map);
	}

	wb_buffer_release(&name);
	wb_vector_release(&keys);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the map is read. */
	return 0;
}

/* Reads one member of a map's object: imports, scopes or integrity; another is warned of. */
static int
import_parse_section(
	struct bind_window *window,
	const vm_value *root,
	vm_value key,
	const char *name,
	const char *base,
	struct page_import_map *map)
{
	struct vm_realm *realm;
	vm_value section;
	size_t mark;
	int is_imports;
	int is_scopes;
	int is_integrity;
	int is_object;
	int status;

	/* A member of another name is ignored. */
	is_imports = strcmp(name, "imports") == 0;
	is_scopes = strcmp(name, "scopes") == 0;
	is_integrity = strcmp(name, "integrity") == 0;
	if (!is_imports && !is_scopes && !is_integrity) {
		import_warn(window, "Import map: the key \"%s\" is ignored", name);
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &section);

	/* Each of the three is an object. */
	is_object = 0;
	status = vm_property_get(realm, root, key, &section);
	if (status == 0)
		status = import_is_object(realm, &section, &is_object);
	if (status == 0 && !is_object)
		status = import_throw(realm, "Failed to parse the import map: imports, scopes and integrity must be JSON objects");

	/* Its rules. */
	if (status == 0 && is_imports)
		status = import_parse_specifiers(window, &section, base, &map->imports);
	else if (status == 0 && is_scopes)
		status = import_parse_scopes(window, &section, base, &map->scopes);
	else if (status == 0)
		status = import_parse_integrity(window, &section, base, &map->integrity);

	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the member is read. */
	return 0;
}

/* Reads a specifier map (the imports, or a scope's) into a list of rules. */
static int
import_parse_specifiers(
	struct bind_window *window,
	const vm_value *object,
	const char *base,
	struct wb_vector *rules)
{
	struct wb_vector keys;
	struct vm_realm *realm;
	size_t mark;
	size_t index;
	int status;

	/* Keeps the keys for as long as they are read. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	wb_vector_init(&keys, sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &keys);

	/* Each rule in the object's order. */
	status = import_keys(realm, object, &keys);
	for (index = 0; status == 0 && index < keys.count; index++) {
		status = import_parse_specifier(window, object, *(vm_value *)wb_vector_at(&keys, index), base, rules);
	}

	wb_vector_release(&keys);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the rules are read. */
	return 0;
}

/* Reads one rule of a specifier map: its key normalized, and its address, NULL when it names none. */
static int
import_parse_specifier(
	struct bind_window *window,
	const vm_value *object,
	vm_key key,
	const char *base,
	struct wb_vector *rules)
{
	struct wb_buffer name;
	struct wb_buffer url;
	struct wb_buffer text;
	struct wb_buffer address;
	struct vm_realm *realm;
	const char *normalized;
	const char *held;
	vm_value value;
	size_t mark;
	size_t length;
	int is_string;
	int slash_missing;
	int status;

	/* The key as the map writes it; an empty one, or one with a NUL, names nothing. */
	wb_buffer_init(&name);
	status = import_key_text(key, &name);
	length = 0;
	if (status == 0)
		length = strlen(wb_buffer_string(&name));
	if (status != 0 || length == 0 || length != name.length) {
		if (status == 0)
			import_warn(window, "Import map: an empty or unusable key is ignored%s", "");
		wb_buffer_release(&name);
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	wb_buffer_init(&url);
	wb_buffer_init(&text);
	wb_buffer_init(&address);

	/* A key that is a URL is kept by its serialization. */
	normalized = wb_buffer_string(&name);
	status = import_resolve_url_like(wb_buffer_string(&name), base, &url);
	if (status == 0)
		normalized = wb_buffer_string(&url);
	else if (status == EINVAL)
		status = 0;

	/* The address is a URL; one that is none, or that cannot end a prefix, blocks the key. */
	held = NULL;
	is_string = 0;
	if (status == 0)
		status = vm_property_get(realm, object, key, &value);
	if (status == 0)
		status = import_value_text(value, &text, &is_string);
	if (status == 0 && !is_string)
		import_warn(window, "Import map: the address of \"%s\" must be a string", wb_buffer_string(&name));
	if (status == 0 && is_string) {
		status = import_resolve_url_like(wb_buffer_string(&text), base, &address);
		if (status == 0) {
			held = wb_buffer_string(&address);
			slash_missing = import_ends_slash(wb_buffer_string(&name));
			if (slash_missing)
				slash_missing = !import_ends_slash(held);
			if (slash_missing) {
				import_warn(window, "Import map: the address of \"%s\" must end with \"/\"", wb_buffer_string(&name));
				held = NULL;
			}
		} else if (status == EINVAL) {
			import_warn(window, "Import map: the address of \"%s\" is not a URL", wb_buffer_string(&name));
			status = 0;
		}
	}

	/* The rule. */
	if (status == 0)
		status = import_rules_put(rules, normalized, held);

	wb_buffer_release(&address);
	wb_buffer_release(&text);
	wb_buffer_release(&url);
	wb_buffer_release(&name);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the rule is read. */
	return 0;
}

/* Reads the scopes of a map. */
static int
import_parse_scopes(
	struct bind_window *window,
	const vm_value *object,
	const char *base,
	struct wb_vector *scopes)
{
	struct wb_vector keys;
	struct vm_realm *realm;
	size_t mark;
	size_t index;
	int status;

	/* Keeps the keys for as long as they are read. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	wb_vector_init(&keys, sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &keys);

	/* Each scope in the object's order. */
	status = import_keys(realm, object, &keys);
	for (index = 0; status == 0 && index < keys.count; index++) {
		status = import_parse_scope(window, object, *(vm_value *)wb_vector_at(&keys, index), base, scopes);
	}

	wb_vector_release(&keys);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the scopes are read. */
	return 0;
}

/* Reads one scope: its prefix against the base URL, and its rules. */
static int
import_parse_scope(
	struct bind_window *window,
	const vm_value *object,
	vm_key key,
	const char *base,
	struct wb_vector *scopes)
{
	struct wb_vector rules;
	struct wb_buffer name;
	struct wb_buffer prefix;
	struct vm_realm *realm;
	vm_value value;
	size_t mark;
	int is_object;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	wb_vector_init(&rules, sizeof(struct import_rule));
	wb_buffer_init(&name);
	wb_buffer_init(&prefix);

	/* A scope's value is a specifier map. */
	is_object = 0;
	status = import_key_text(key, &name);
	if (status == 0)
		status = vm_property_get(realm, object, key, &value);
	if (status == 0)
		status = import_is_object(realm, &value, &is_object);
	if (status == 0 && !is_object)
		status = import_throw(realm, "Failed to parse the import map: each scope must be a JSON object");

	/* A prefix that is no URL leaves its scope out. */
	if (status == 0) {
		status = import_url_parse(wb_buffer_string(&name), base, &prefix);
		if (status == EINVAL) {
			import_warn(window, "Import map: the scope \"%s\" is not a URL", wb_buffer_string(&name));
			status = 0;
			goto cleanup;
		}
	}

	/* Its rules; a later scope of the same prefix takes the earlier one's place. */
	if (status == 0)
		status = import_parse_specifiers(window, &value, base, &rules);
	if (status == 0)
		status = import_scope_put(scopes, wb_buffer_string(&prefix), &rules);

cleanup:
	import_rules_release(&rules);
	wb_buffer_release(&prefix);
	wb_buffer_release(&name);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the scope is read. */
	return 0;
}

/* Reads the integrity of a map: a module's URL and its metadata. */
static int
import_parse_integrity(
	struct bind_window *window,
	const vm_value *object,
	const char *base,
	struct wb_vector *integrity)
{
	struct wb_vector keys;
	struct wb_buffer name;
	struct wb_buffer url;
	struct wb_buffer text;
	struct vm_realm *realm;
	vm_value value;
	vm_value key;
	size_t mark;
	size_t index;
	int is_string;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	wb_vector_init(&keys, sizeof(vm_value));
	vm_pin_wb_vector(realm->heap, &keys);
	wb_buffer_init(&name);
	wb_buffer_init(&url);
	wb_buffer_init(&text);

	/* Each key that is a URL and whose value is a string. */
	status = import_keys(realm, object, &keys);
	for (index = 0; status == 0 && index < keys.count; index++) {
		key = *(vm_value *)wb_vector_at(&keys, index);
		wb_buffer_clear(&name);
		wb_buffer_clear(&url);
		wb_buffer_clear(&text);
		status = import_key_text(key, &name);
		if (status != 0)
			break;
		status = import_resolve_url_like(wb_buffer_string(&name), base, &url);
		if (status == EINVAL) {
			import_warn(window, "Import map: the integrity key \"%s\" is not a URL", wb_buffer_string(&name));
			status = 0;
			continue;
		}
		is_string = 0;
		if (status == 0)
			status = vm_property_get(realm, object, key, &value);
		if (status == 0)
			status = import_value_text(value, &text, &is_string);
		if (status == 0 && !is_string)
			import_warn(window, "Import map: the integrity of \"%s\" must be a string", wb_buffer_string(&name));
		else if (status == 0)
			status = import_rules_put(integrity, wb_buffer_string(&url), wb_buffer_string(&text));
	}

	wb_buffer_release(&text);
	wb_buffer_release(&url);
	wb_buffer_release(&name);
	wb_vector_release(&keys);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;

	/* Succeeded: the integrity is read. */
	return 0;
}

/* Puts a scope with its rules into the list (the rules move into it); a scope of the same prefix is replaced. */
static int
import_scope_put(
	struct wb_vector *scopes,
	const char *prefix,
	struct wb_vector *rules)
{
	struct import_scope scope;
	struct import_scope *held;
	size_t at;
	int found;
	int status;

	/* The rules of an earlier scope of the prefix go. */
	at = import_search(scopes, prefix, &found);
	if (found) {
		held = wb_vector_at(scopes, at);
		import_rules_release(&held->rules);
		held->rules = *rules;
		wb_vector_init(rules, sizeof(struct import_rule));
		return 0;
	}

	/* A new scope. */
	scope.prefix = strdup(prefix);
	if (scope.prefix == NULL)
		return ENOMEM;
	scope.rules = *rules;
	status = import_insert(scopes, at, &scope);
	if (status != 0) {
		free(scope.prefix);
		return status;
	}
	wb_vector_init(rules, sizeof(struct import_rule));

	/* Succeeded: the scope is in the list. */
	return 0;
}

/* Tells whether a scope is for a base URL: its prefix is the URL, or ends with a slash and starts it. */
static int
import_scope_applies(
	const char *prefix,
	const char *base)
{
	size_t length;
	int ends;
	int differs;

	/* The URL itself. */
	differs = strcmp(prefix, base);
	if (differs == 0)
		return 1;

	/* A directory or other prefix of it. */
	ends = import_ends_slash(prefix);
	if (!ends)
		return 0;
	length = strlen(prefix);
	differs = strncmp(base, prefix, length);
	if (differs != 0)
		return 0;

	/* Succeeded: the base is in the scope. */
	return 1;
}

/* Tells whether a rule's key would change what a specifier that was resolved gave. */
static int
import_affects(
	const char *key,
	const struct import_seen *seen)
{
	int ends;
	int differs;

	/* The same specifier. */
	differs = strcmp(key, seen->specifier);
	if (differs == 0)
		return 1;

	/* A prefix of it, for a specifier a prefix can apply to. */
	ends = import_ends_slash(key);
	if (!ends)
		return 0;
	differs = strncmp(seen->specifier, key, strlen(key));
	if (differs != 0)
		return 0;
	if (seen->as_url && !seen->special)
		return 0;

	/* Succeeded: the key would change it. */
	return 1;
}

/* Takes out of a new map's list the rules that would change what a specifier gave. */
static void
import_drop_seen(
	struct bind_window *window,
	struct wb_vector *rules,
	const struct import_seen *seen)
{
	struct import_rule *rule;
	struct import_rule *kept_at;
	size_t index;
	size_t kept;
	int affects;

	/* The rules that stay move down. */
	kept = 0;
	for (index = 0; index < rules->count; index++) {
		rule = wb_vector_at(rules, index);
		affects = import_affects(rule->key, seen);
		if (affects) {
			import_warn(window, "Import map: the rule for \"%s\" comes after the specifier was resolved and is ignored", rule->key);
			free(rule->key);
			free(rule->address);
			continue;
		}
		kept_at = wb_vector_at(rules, kept);
		*kept_at = *rule;
		kept++;
	}
	rules->count = kept;
}

/* Moves a new map's rules into a list that keeps its own: a key the list has already is ignored. */
static int
import_merge_rules(
	struct bind_window *window,
	struct wb_vector *into,
	struct wb_vector *from)
{
	struct import_rule *rule;
	size_t index;
	size_t at;
	int found;
	int status;

	/* Each rule of the new list. */
	for (index = 0; index < from->count; index++) {
		rule = wb_vector_at(from, index);
		at = import_search(into, rule->key, &found);
		if (found) {
			import_warn(window, "Import map: a rule for \"%s\" is already set and this one is ignored", rule->key);
			continue;
		}
		status = import_insert(into, at, rule);
		if (status != 0)
			return status;

		/* The rule's strings are the list's now. */
		rule->key = NULL;
		rule->address = NULL;
	}

	/* Succeeded: the rules are merged. */
	return 0;
}

/* Adds a new map's rules to a map (the new one keeps only what did not move). */
static int
import_merge(
	struct bind_window *window,
	struct page_import_map *map,
	struct page_import_map *fresh)
{
	struct import_scope *scope;
	struct import_scope *held;
	const struct import_seen *seen;
	size_t index;
	size_t count;
	size_t at;
	int applies;
	int found;
	int status;

	/* The scopes, without the rules that would change what was resolved in them. */
	for (index = 0; index < fresh->scopes.count; index++) {
		scope = wb_vector_at(&fresh->scopes, index);
		for (count = 0; count < map->seen.count; count++) {
			seen = wb_vector_at(&map->seen, count);
			applies = import_scope_applies(scope->prefix, seen->base);
			if (applies)
				import_drop_seen(window, &scope->rules, seen);
		}
		at = import_search(&map->scopes, scope->prefix, &found);
		if (found) {
			held = wb_vector_at(&map->scopes, at);
			status = import_merge_rules(window, &held->rules, &scope->rules);
			if (status != 0)
				return status;
			continue;
		}

		/* A scope of a new prefix moves as a whole. */
		status = import_insert(&map->scopes, at, scope);
		if (status != 0)
			return status;
		scope->prefix = NULL;
		wb_vector_init(&scope->rules, sizeof(struct import_rule));
	}

	/* The integrity, and then the imports without what would change what was resolved. */
	status = import_merge_rules(window, &map->integrity, &fresh->integrity);
	if (status != 0)
		return status;
	for (count = 0; count < map->seen.count; count++)
		import_drop_seen(window, &fresh->imports, wb_vector_at(&map->seen, count));
	status = import_merge_rules(window, &map->imports, &fresh->imports);
	if (status != 0)
		return status;

	/* Succeeded: the maps are one. */
	return 0;
}

/*
 * Looks a specifier up in one list of rules, the longest key first.  0 with
 * the URL written, ENOENT when no rule names it, EINVAL when the rule that
 * names it gives no URL (*why says why), or ENOMEM.
 */
static int
import_match(
	const struct wb_vector *rules,
	const char *normalized,
	int as_url,
	int special,
	struct wb_buffer *url,
	const char **why)
{
	const struct import_rule *rule;
	struct wb_buffer made;
	size_t index;
	size_t length;
	int ends;
	int differs;
	int status;

	/* The keys are descending, so a longer one that starts a shorter one comes first. */
	for (index = 0; index < rules->count; index++) {
		rule = wb_vector_at(rules, index);
		differs = strcmp(rule->key, normalized);
		if (differs == 0) {
			if (rule->address == NULL) {
				*why = "the import map blocks it";
				return EINVAL;
			}
			status = wb_buffer_append_string(url, rule->address);
			return status;
		}

		/* A key that ends with a slash is for what starts with it, unless the specifier is a URL of no special scheme. */
		ends = import_ends_slash(rule->key);
		if (!ends || (as_url && !special))
			continue;
		length = strlen(rule->key);
		differs = strncmp(normalized, rule->key, length);
		if (differs != 0)
			continue;
		if (rule->address == NULL) {
			*why = "the import map blocks it";
			return EINVAL;
		}

		/* The rest of the specifier against the address, which it may not leave. */
		wb_buffer_init(&made);
		status = import_url_parse(normalized + length, rule->address, &made);
		if (status == EINVAL)
			*why = "the rest of it does not resolve against the import map's address";
		differs = 0;
		if (status == 0)
			differs = strncmp(wb_buffer_string(&made), rule->address, strlen(rule->address));
		if (differs != 0) {
			*why = "it would leave the import map's address";
			status = EINVAL;
		}
		if (status == 0)
			status = wb_buffer_append(url, made.data, made.length);
		wb_buffer_release(&made);
		return status;
	}

	/* No rule names it. */
	return ENOENT;
}

/* Makes the buckets at least as many as the records will be with one more; without memory the old ones stay. */
static int
import_seen_grow(
	struct page_import_map *map)
{
	struct import_seen *seen;
	size_t *buckets;
	size_t count;
	size_t index;
	size_t at;

	/* Twice as many, when there are not enough. */
	if (map->seen.count < map->bucket_count)
		return 0;
	count = map->bucket_count != 0 ? map->bucket_count * 2U : 64U;
	buckets = calloc(count, sizeof(*buckets));
	if (buckets == NULL)
		return ENOMEM;

	/* Puts each record into its new bucket. */
	for (index = 0; index < map->seen.count; index++) {
		seen = wb_vector_at(&map->seen, index);
		at = seen->hash & (count - 1U);
		seen->next = buckets[at];
		buckets[at] = index + 1U;
	}
	free(map->buckets);
	map->buckets = buckets;
	map->bucket_count = count;

	/* Succeeded: there are enough. */
	return 0;
}

/* Remembers that a specifier was resolved against a base. */
static int
import_seen_add(
	struct page_modules *modules,
	const char *base,
	const char *specifier,
	int as_url,
	int special)
{
	const struct import_seen *held;
	struct page_import_map *map;
	struct import_seen seen;
	size_t index;
	size_t at;
	int differs;
	int status;

	/* A state without a map gets one, so that a map that comes later knows. */
	status = import_map_ensure(modules);
	if (status != 0)
		return status;

	/* The bucket of the specifier and the base. */
	map = modules->import_map;
	status = import_seen_grow(map);
	if (status != 0)
		return status;
	seen.hash = wb_hash_bytes(specifier, strlen(specifier)) * 31U + wb_hash_bytes(base, strlen(base));
	at = seen.hash & (map->bucket_count - 1U);

	/* Once for each specifier and base. */
	for (index = map->buckets[at]; index != 0; index = held->next) {
		held = wb_vector_at(&map->seen, index - 1U);
		if (held->hash != seen.hash || held->as_url != as_url || held->special != special)
			continue;
		differs = strcmp(held->specifier, specifier);
		if (differs != 0)
			continue;
		differs = strcmp(held->base, base);
		if (differs == 0)
			return 0;
	}

	/* The record, the first of its bucket. */
	seen.next = map->buckets[at];
	seen.as_url = as_url;
	seen.special = special;
	seen.base = strdup(base);
	seen.specifier = strdup(specifier);
	status = ENOMEM;
	if (seen.base != NULL && seen.specifier != NULL)
		status = wb_vector_push(&map->seen, &seen);
	if (status != 0) {
		free(seen.base);
		free(seen.specifier);
		return status;
	}
	map->buckets[at] = map->seen.count;

	/* Succeeded: it is remembered. */
	return 0;
}

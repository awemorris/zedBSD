/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sweep of records no catalogue lists and the rebuild of a lost catalogue
 * (storage/indexed-repair.h).
 *
 * Both first read every catalogue of one hash, then the manifests of the K's
 * none of them lists, and only then decide.  Only the sweep removes anything,
 * and only the records of a K that has no manifest at all.
 */

#include "storage/indexed-repair.h"

#include "storage/indexed-disk.h"
#include "storage/indexed-site.h"
#include "storage/indexed-table.h"

#include <errno.h>
#include <string.h>

/* One catalogue of the hash, read whole. */
struct repair_catalogue {
	struct wb_idb_catalogue catalogue;
	uint64_t number;			/* the collision number of its name */
	uint64_t checksum;			/* of the record */
	int changed;				/* the sweep set databases aside in it */
};

/* One manifest read of a K no catalogue lists; the fields after read are only of a good one. */
struct repair_manifest {
	uint64_t k;
	uint64_t database;
	enum wb_idb_repair_read read;
	int given_up;				/* damaged because it could not be read, not because of its bytes */
	uint64_t made;
	uint64_t used;				/* of its leaves and values */
	struct wb_buffer site;
	struct wb_units name;
	size_t owner;				/* sweep: the place of the catalogue it was set aside in, plus 1 */
};

/* What was read of one hash. */
struct repair_hash {
	struct wb_vector catalogues;		/* struct repair_catalogue, the good ones */
	struct wb_vector manifests;		/* struct repair_manifest */
	uint64_t damaged;			/* the lowest collision number of a damaged C */
	int untrusted;				/* a catalogue did not read right */
	int unknown;				/* a catalogue cannot be known now */
	int hidden;				/* a manifest cannot be known now */
};

static void repair_hash_init(struct repair_hash *hash);
static void repair_hash_release(struct repair_hash *hash);
static enum wb_idb_result repair_read_catalogues(struct wb_idb_io *io, uint64_t h, struct repair_hash *hash);
static enum wb_idb_result repair_read_manifests(struct wb_idb_io *io, uint64_t h, struct repair_hash *hash);
static enum wb_idb_result repair_read_one(struct wb_idb_io *io, const char *text, const struct wb_idb_name *name, struct repair_hash *hash);
static enum wb_idb_repair_read repair_manifest_record(struct wb_idb_io *io, const char *name, struct wb_idb_manifest *manifest, int *given_up);
static int repair_listed(const struct repair_hash *hash, uint64_t k);
static enum wb_idb_result repair_sweep_decide(struct wb_idb_io *io, uint64_t h, uint32_t day, struct repair_hash *hash, struct wb_vector *dead);
static enum wb_idb_result repair_sweep_keys(struct wb_idb_io *io, uint64_t h, const struct repair_hash *hash, struct wb_vector *keys);
static enum wb_idb_result repair_sweep_aside(struct wb_idb_io *io, uint64_t h, struct repair_hash *hash, uint64_t k, uint32_t day);
static enum wb_idb_result repair_sweep_write(struct wb_idb_io *io, uint64_t h, struct repair_hash *hash);
static enum wb_idb_result repair_sweep_remove(struct wb_idb_io *io, uint64_t h, const struct wb_vector *dead);
static const struct repair_manifest *repair_newest(const struct repair_hash *hash, const struct wb_buffer *site);
static enum wb_idb_result repair_fill(struct wb_idb_io *io, uint64_t h, uint32_t day, const struct repair_hash *hash, const struct repair_manifest *taken, struct wb_idb_catalogue *catalogue);
static enum wb_idb_result repair_fill_named(struct wb_idb_catalogue *catalogue, const struct repair_manifest *manifest, uint64_t used, uint32_t day);
static enum wb_idb_result repair_write(struct wb_idb_io *io, uint64_t h, uint64_t number, const struct wb_idb_catalogue *catalogue);
static void repair_note(const struct wb_idb_io *io, const struct repair_hash *hash, const struct wb_idb_catalogue *catalogue);
static int repair_same_site(const struct wb_buffer *left, const struct wb_buffer *right);
static int repair_same_name(const struct wb_units *left, const struct wb_units *right);

/*
 * Appends the names that start with a prefix.
 */
int
wb_idb_repair_names(
	struct wb_idb_io *io,
	const char *prefix,
	struct wb_vector *names)
{
	struct wb_idb_entry *entry;
	struct wb_idb_repair_name name;
	size_t length;
	int compared;
	int error;

	/* From the first name at or after the prefix while the names start so. */
	length = strlen(prefix);
	for (entry = wb_idb_io_names(io, prefix); entry != NULL; entry = wb_idb_table_next(entry)) {
		if (entry->key_length < length || entry->key_length >= sizeof(name.text))
			break;
		compared = memcmp(entry->key, prefix, length);
		if (compared != 0)
			break;
		memcpy(name.text, entry->key, entry->key_length);
		name.text[entry->key_length] = '\0';
		error = wb_vector_push(names, &name);
		if (error != 0)
			return error;
	}

	/* Succeeded: every name that starts so is there. */
	return 0;
}

/*
 * Appends the names of the records of a database, or of every database of a K.
 */
int
wb_idb_repair_record_names(
	struct wb_idb_io *io,
	uint64_t h,
	uint64_t k,
	uint64_t database,
	const char *kinds,
	struct wb_vector *names)
{
	struct wb_idb_repair_name exact;
	struct wb_idb_entry *entry;
	struct wb_idb_name under;
	char prefix[WB_IDB_NAME_MAX];
	size_t length;
	size_t i;
	int fields;
	int error;

	/* Each kind in the order asked. */
	for (i = 0; kinds[i] != '\0'; i++) {
		memset(&under, 0, sizeof(under));
		under.kind = kinds[i];
		under.h = h;
		under.k = k;
		under.database = database;

		/* The M of one database has nothing after its number: only its exact name is it. */
		if (under.kind == 'b' && database != 0) {
			wb_idb_name_write(&under, exact.text);
			length = strlen(exact.text);
			entry = wb_idb_io_names(io, exact.text);
			if (entry == NULL || entry->key_length != length)
				continue;
			error = wb_vector_push(names, &exact);
			if (error != 0)
				return error;
			continue;
		}

		/* The others begin with the database, or with the K alone. */
		fields = 3;
		if (database == 0)
			fields = 2;
		wb_idb_name_prefix(&under, fields, prefix);
		error = wb_idb_repair_names(io, prefix, names);
		if (error != 0)
			return error;
	}

	/* Succeeded: every record of them is named. */
	return 0;
}

/*
 * Gives the one catalogue of a storage key that records may be removed by.
 */
enum wb_idb_result
wb_idb_repair_sole_catalogue(
	struct wb_idb_io *io,
	uint64_t h,
	const struct wb_buffer *site,
	struct wb_idb_catalogue *catalogue,
	uint64_t *number,
	uint64_t *checksum,
	int *found)
{
	struct repair_hash hash;
	struct repair_catalogue *one;
	struct repair_catalogue *taken;
	enum wb_idb_result result;
	unsigned same_count;
	int ready;
	int same;
	size_t i;

	/* Nothing is found until all of it was read. */
	*found = 0;
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return ready;
	repair_hash_init(&hash);
	result = repair_read_catalogues(io, h, &hash);
	if (result != WB_IDB_OK) {
		repair_hash_release(&hash);
		return result;
	}

	/* One that does not read right may be of the same key, or list what another does. */
	taken = NULL;
	same_count = 0;
	for (i = 0; hash.untrusted == 0 && i < hash.catalogues.count; i++) {
		one = wb_vector_at(&hash.catalogues, i);
		same = repair_same_site(&one->catalogue.site, site);
		if (same == 0)
			continue;
		taken = one;
		same_count++;
	}

	/* Two of one key: which of them holds cannot be told here. */
	if (taken != NULL && same_count == 1U) {
		wb_idb_catalogue_release(catalogue);
		*catalogue = taken->catalogue;
		wb_idb_catalogue_init(&taken->catalogue);
		*number = taken->number;
		*checksum = taken->checksum;
		*found = 1;
	}
	repair_hash_release(&hash);

	/* Succeeded: *found says whether there is one. */
	return WB_IDB_OK;
}

/*
 * Reads and decodes a C record.
 */
enum wb_idb_repair_read
wb_idb_repair_read_catalogue(
	struct wb_idb_io *io,
	const char *name,
	struct wb_idb_catalogue *catalogue,
	uint64_t *checksum)
{
	struct wb_buffer record;
	enum wb_idb_read read;
	int error;

	/* Reads the record. */
	wb_buffer_init(&record);
	read = wb_idb_io_read(io, name, WB_IDB_RECORD_CATALOGUE, &record);
	if (read != WB_IDB_FOUND) {
		wb_buffer_release(&record);
		if (read == WB_IDB_ABSENT)
			return WB_IDB_REPAIR_ABSENT;
		if (read == WB_IDB_UNKNOWN)
			return WB_IDB_REPAIR_UNKNOWN;
		return WB_IDB_REPAIR_DAMAGED;
	}

	/* Decodes it; a newer version cannot be known. */
	error = wb_idb_catalogue_read(record.data, record.length, catalogue);
	if (error == 0)
		error = wb_idb_record_checksum(record.data, record.length, checksum);
	wb_buffer_release(&record);
	if (error == ENOMEM)
		return WB_IDB_REPAIR_NO_MEMORY;
	if (error == ENOTSUP)
		return WB_IDB_REPAIR_UNKNOWN;
	if (error != 0)
		return WB_IDB_REPAIR_DAMAGED;

	/* Succeeded: the catalogue is read. */
	return WB_IDB_REPAIR_GOOD;
}

/*
 * Reads and decodes an M record.
 */
enum wb_idb_repair_read
wb_idb_repair_read_manifest(
	struct wb_idb_io *io,
	const char *name,
	struct wb_idb_manifest *manifest)
{
	enum wb_idb_repair_read read;
	int given_up;

	/* Given up is told apart only for those who remove by it. */
	read = repair_manifest_record(io, name, manifest, &given_up);

	/* Succeeded or failed, as the read said. */
	return read;
}

/* Reads and decodes an M record; *given_up says that it is damaged only because it could not be read. */
static enum wb_idb_repair_read
repair_manifest_record(
	struct wb_idb_io *io,
	const char *name,
	struct wb_idb_manifest *manifest,
	int *given_up)
{
	struct wb_buffer record;
	enum wb_idb_read read;
	int error;

	/* Reads the record. */
	*given_up = 0;
	wb_buffer_init(&record);
	read = wb_idb_io_read(io, name, WB_IDB_RECORD_MANIFEST, &record);
	if (read != WB_IDB_FOUND) {
		if (read == WB_IDB_GIVEN_UP)
			*given_up = 1;
		wb_buffer_release(&record);
		if (read == WB_IDB_ABSENT)
			return WB_IDB_REPAIR_ABSENT;
		if (read == WB_IDB_UNKNOWN)
			return WB_IDB_REPAIR_UNKNOWN;
		return WB_IDB_REPAIR_DAMAGED;
	}

	/* Decodes it. */
	error = wb_idb_manifest_read(record.data, record.length, manifest);
	wb_buffer_release(&record);
	if (error == ENOMEM)
		return WB_IDB_REPAIR_NO_MEMORY;
	if (error == ENOTSUP)
		return WB_IDB_REPAIR_UNKNOWN;
	if (error != 0)
		return WB_IDB_REPAIR_DAMAGED;

	/* Succeeded: the manifest is read. */
	return WB_IDB_REPAIR_GOOD;
}

/*
 * Gives the lowest collision number no catalogue of the hash uses.
 */
int
wb_idb_repair_free_number(
	struct wb_idb_io *io,
	uint64_t h)
{
	struct wb_idb_name record;
	struct wb_idb_entry *entry;
	char name[WB_IDB_NAME_MAX];
	unsigned number;
	size_t length;

	/* Each number in turn; the name is in the table when a name that starts with it is the whole of it. */
	for (number = 0; number < WB_IDB_SITE_CATALOGUES; number++) {
		memset(&record, 0, sizeof(record));
		record.kind = 'c';
		record.h = h;
		record.number = number;
		wb_idb_name_write(&record, name);
		entry = wb_idb_io_names(io, name);
		length = strlen(name);
		if (entry == NULL || entry->key_length != length)
			return (int)number;
	}

	/* None is free. */
	return -1;
}

/*
 * Gives the bytes the leaves and values of a manifest take.
 */
uint64_t
wb_idb_repair_manifest_used(
	const struct wb_idb_manifest *manifest)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_leaf *leaf;
	const struct wb_idb_manifest_value *value;
	const struct wb_idb_manifest_tree *tree;
	uint64_t used;
	size_t i;
	size_t t;
	size_t j;

	/* Each store's trees (its data, its back and its indexes) and values. */
	used = 0;
	for (i = 0; i < manifest->stores.count; i++) {
		store = wb_vector_at(&manifest->stores, i);
		for (t = 0; t < store->indexes.count + 2U; t++) {
			if (t == 0) {
				tree = &store->data;
			} else if (t == 1) {
				tree = &store->back;
			} else {
				index = wb_vector_at(&store->indexes, t - 2U);
				tree = &index->tree;
			}
			for (j = 0; j < tree->leaves.count; j++) {
				leaf = wb_vector_at(&tree->leaves, j);
				used += leaf->length;
			}
		}
		for (j = 0; j < store->values.count; j++) {
			value = wb_vector_at(&store->values, j);
			used += value->length;
		}
	}

	/* Succeeded: their sum. */
	return used;
}

/*
 * Gives the bytes a database takes, its log records that can be read included.
 */
uint64_t
wb_idb_repair_database_used(
	struct wb_idb_io *io,
	uint64_t h,
	uint64_t k,
	uint64_t database,
	const struct wb_idb_manifest *manifest)
{
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	struct wb_idb_name under;
	struct wb_buffer record;
	char prefix[WB_IDB_NAME_MAX];
	enum wb_idb_read read;
	uint64_t used;
	size_t i;

	/* The leaves and values first. */
	used = 0;
	if (manifest != NULL)
		used = wb_idb_repair_manifest_used(manifest);

	/* Then the log records that can be read; without memory the count is only smaller. */
	memset(&under, 0, sizeof(under));
	under.kind = 'a';
	under.h = h;
	under.k = k;
	under.database = database;
	wb_idb_name_prefix(&under, 3, prefix);
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	(void)wb_idb_repair_names(io, prefix, &names);
	for (i = 0; i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		wb_buffer_init(&record);
		read = wb_idb_io_read(io, entry->text, WB_IDB_RECORD_LOG, &record);
		if (read == WB_IDB_FOUND)
			used += record.length;
		wb_buffer_release(&record);
	}
	wb_vector_release(&names);

	/* Succeeded: the bytes it takes, as far as they can be read. */
	return used;
}

/*
 * Gives the K's of a hash no one owns and nothing can bring back.
 */
enum wb_idb_result
wb_idb_repair_ownerless(
	struct wb_idb_io *io,
	uint64_t h,
	struct wb_vector *ks)
{
	struct repair_hash hash;
	const struct repair_manifest *manifest;
	const struct repair_manifest *other;
	const uint64_t *seen;
	enum wb_idb_result result;
	int kept;
	int ready;
	int error;
	size_t i;
	size_t j;

	/* Without the names nothing is known. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return ready;

	/* A catalogue that does not read right may own any K of the hash. */
	repair_hash_init(&hash);
	result = repair_read_catalogues(io, h, &hash);
	if (result == WB_IDB_OK && hash.untrusted == 0)
		result = repair_read_manifests(io, h, &hash);

	/* Each K with a damaged M and no M that cannot be read or known, once. */
	for (i = 0; result == WB_IDB_OK && i < hash.manifests.count; i++) {
		manifest = wb_vector_at(&hash.manifests, i);
		if (manifest->read != WB_IDB_REPAIR_DAMAGED || manifest->given_up != 0)
			continue;
		kept = 0;
		for (j = 0; j < hash.manifests.count; j++) {
			other = wb_vector_at(&hash.manifests, j);
			if (other->k == manifest->k && (other->read == WB_IDB_REPAIR_UNKNOWN || other->given_up != 0))
				kept = 1;
		}
		for (j = 0; kept == 0 && j < ks->count; j++) {
			seen = wb_vector_at(ks, j);
			if (*seen == manifest->k)
				kept = 1;
		}
		if (kept != 0)
			continue;
		error = wb_vector_push(ks, &manifest->k);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
	}
	repair_hash_release(&hash);

	/* Succeeded or failed, as the reads said. */
	return result;
}

/*
 * Takes care of the records of a hash no catalogue lists.
 */
enum wb_idb_result
wb_idb_repair_sweep(
	struct wb_idb_io *io,
	uint64_t h,
	uint32_t day)
{
	struct repair_hash hash;
	struct wb_vector dead;
	enum wb_idb_result result;
	int ready;

	/* Without the names nothing is known. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return ready;

	/* Every catalogue; one that does not read right hides which K's it lists, so nothing is done. */
	repair_hash_init(&hash);
	wb_vector_init(&dead, sizeof(uint64_t));
	result = repair_read_catalogues(io, h, &hash);
	if (result == WB_IDB_OK && hash.untrusted == 0) {
		result = repair_read_manifests(io, h, &hash);
		if (result == WB_IDB_OK)
			result = repair_sweep_decide(io, h, day, &hash, &dead);

		/* The catalogues are written before the removes, which wait for a write after them. */
		if (result == WB_IDB_OK)
			result = repair_sweep_write(io, h, &hash);
		if (result == WB_IDB_OK)
			result = repair_sweep_remove(io, h, &dead);
	}
	wb_vector_release(&dead);
	repair_hash_release(&hash);

	/* Succeeded or failed, as the reads said. */
	return result;
}

/*
 * Makes the catalogue of a storage key from the manifests no catalogue lists.
 */
enum wb_idb_result
wb_idb_repair_catalogue(
	struct wb_idb_io *io,
	uint64_t h,
	const struct wb_buffer *site,
	uint64_t now_ms,
	uint32_t day,
	struct wb_idb_catalogue *catalogue,
	uint64_t *number,
	int *found)
{
	struct repair_hash hash;
	const struct repair_manifest *taken;
	const struct repair_manifest *manifest;
	enum wb_idb_result result;
	uint64_t made;
	int ready;
	int free_number;
	int error;
	size_t i;

	/* Refuses missing arguments. */
	if (io == NULL || site == NULL || catalogue == NULL || number == NULL || found == NULL)
		return WB_IDB_FAILED;
	*found = 0;
	*number = WB_IDB_SITE_CATALOGUES;

	/* Without the names nothing is known. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return ready;

	/* Every catalogue, then every manifest no catalogue lists; one that cannot be known stops everything. */
	repair_hash_init(&hash);
	result = repair_read_catalogues(io, h, &hash);
	if (result == WB_IDB_OK && hash.unknown != 0)
		result = WB_IDB_STOPPED;
	if (result == WB_IDB_OK)
		result = repair_read_manifests(io, h, &hash);
	if (result == WB_IDB_OK && hash.hidden != 0)
		result = WB_IDB_STOPPED;
	if (result != WB_IDB_OK) {
		repair_hash_release(&hash);
		return result;
	}

	/* The storage key, and the damaged C that would be written over. */
	error = wb_buffer_append(&catalogue->site, site->data, site->length);
	if (error != 0) {
		repair_hash_release(&hash);
		return WB_IDB_NO_MEMORY;
	}
	*number = hash.damaged;

	/* With no good manifest of the key there is nothing to write; a new K is made after every one seen. */
	taken = repair_newest(&hash, site);
	if (taken == NULL) {
		made = now_ms;
		for (i = 0; i < hash.manifests.count; i++) {
			manifest = wb_vector_at(&hash.manifests, i);
			if (manifest->read == WB_IDB_REPAIR_GOOD && manifest->made >= made)
				made = manifest->made + 1U;
		}
		catalogue->made = made;
		repair_hash_release(&hash);
		return WB_IDB_OK;
	}

	/* The catalogue of the newest K: its databases listed or set aside, the others' set aside. */
	result = repair_fill(io, h, day, &hash, taken, catalogue);

	/* It goes over the lowest damaged C, else at a free number. */
	if (result == WB_IDB_OK && *number >= WB_IDB_SITE_CATALOGUES) {
		free_number = wb_idb_repair_free_number(io, h);
		if (free_number < 0)
			result = WB_IDB_FAILED;
		else
			*number = (uint64_t)free_number;
	}
	if (result == WB_IDB_OK)
		result = repair_write(io, h, *number, catalogue);
	if (result == WB_IDB_OK) {
		repair_note(io, &hash, catalogue);
		*found = 1;
	}
	repair_hash_release(&hash);

	/* Succeeded or failed, as the list and the write said. */
	return result;
}

/* Makes a hash nothing was read of. */
static void
repair_hash_init(
	struct repair_hash *hash)
{
	/* Empty lists, and no damaged C. */
	memset(hash, 0, sizeof(*hash));
	wb_vector_init(&hash->catalogues, sizeof(struct repair_catalogue));
	wb_vector_init(&hash->manifests, sizeof(struct repair_manifest));
	hash->damaged = WB_IDB_SITE_CATALOGUES;
}

/* Frees what was read of a hash. */
static void
repair_hash_release(
	struct repair_hash *hash)
{
	struct repair_catalogue *one;
	struct repair_manifest *manifest;
	size_t i;

	/* Each catalogue and each manifest, then the lists. */
	for (i = 0; i < hash->catalogues.count; i++) {
		one = wb_vector_at(&hash->catalogues, i);
		wb_idb_catalogue_release(&one->catalogue);
	}
	for (i = 0; i < hash->manifests.count; i++) {
		manifest = wb_vector_at(&hash->manifests, i);
		wb_buffer_release(&manifest->site);
		wb_units_release(&manifest->name);
	}
	wb_vector_release(&hash->catalogues);
	wb_vector_release(&hash->manifests);
}

/* Reads every catalogue of the hash, past any gap in the numbers. */
static enum wb_idb_result
repair_read_catalogues(
	struct wb_idb_io *io,
	uint64_t h,
	struct repair_hash *hash)
{
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	struct repair_catalogue one;
	struct wb_idb_name name;
	struct wb_idb_name under;
	char prefix[WB_IDB_NAME_MAX];
	enum wb_idb_repair_read read;
	enum wb_idb_result result;
	int error;
	size_t i;

	/* The names first: a read may change the table of names. */
	memset(&under, 0, sizeof(under));
	under.kind = 'c';
	under.h = h;
	wb_idb_name_prefix(&under, 1, prefix);
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	error = wb_idb_repair_names(io, prefix, &names);
	result = WB_IDB_OK;
	if (error != 0)
		result = WB_IDB_NO_MEMORY;

	/* Each is read, also after one that did not read right, so that each is tried again in time. */
	for (i = 0; result == WB_IDB_OK && i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		error = wb_idb_name_read(entry->text, &name);
		if (error != 0)
			continue;
		memset(&one, 0, sizeof(one));
		wb_idb_catalogue_init(&one.catalogue);
		one.number = name.number;
		read = wb_idb_repair_read_catalogue(io, entry->text, &one.catalogue, &one.checksum);
		if (read == WB_IDB_REPAIR_GOOD) {
			error = wb_vector_push(&hash->catalogues, &one);
			if (error == 0)
				continue;
			result = WB_IDB_NO_MEMORY;
		}
		wb_idb_catalogue_release(&one.catalogue);
		if (read == WB_IDB_REPAIR_NO_MEMORY)
			result = WB_IDB_NO_MEMORY;
		if (read == WB_IDB_REPAIR_UNKNOWN) {
			hash->untrusted = 1;
			hash->unknown = 1;
		}
		if (read == WB_IDB_REPAIR_DAMAGED) {
			hash->untrusted = 1;
			if (name.number < hash->damaged)
				hash->damaged = name.number;
		}
	}
	wb_vector_release(&names);

	/* Succeeded or failed, as the reads said. */
	return result;
}

/* Reads every manifest of the hash whose K no good catalogue lists. */
static enum wb_idb_result
repair_read_manifests(
	struct wb_idb_io *io,
	uint64_t h,
	struct repair_hash *hash)
{
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	struct wb_idb_name name;
	struct wb_idb_name under;
	char prefix[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int listed;
	int error;
	size_t i;

	/* The names first: a read may change the table of names. */
	memset(&under, 0, sizeof(under));
	under.kind = 'b';
	under.h = h;
	wb_idb_name_prefix(&under, 1, prefix);
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	error = wb_idb_repair_names(io, prefix, &names);
	result = WB_IDB_OK;
	if (error != 0)
		result = WB_IDB_NO_MEMORY;

	/* Every one is read, so that each that cannot be is tried again in time. */
	for (i = 0; result == WB_IDB_OK && i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		error = wb_idb_name_read(entry->text, &name);
		if (error != 0)
			continue;
		listed = repair_listed(hash, name.k);
		if (listed != 0)
			continue;
		result = repair_read_one(io, entry->text, &name, hash);
	}
	wb_vector_release(&names);

	/* Succeeded or failed, as the reads said. */
	return result;
}

/* Reads one manifest and notes what it came to; one that is not there is left out. */
static enum wb_idb_result
repair_read_one(
	struct wb_idb_io *io,
	const char *text,
	const struct wb_idb_name *name,
	struct repair_hash *hash)
{
	struct wb_idb_manifest manifest;
	struct repair_manifest one;
	enum wb_idb_repair_read read;
	int given_up;
	int error;

	/* Reads it. */
	wb_idb_manifest_init(&manifest);
	read = repair_manifest_record(io, text, &manifest, &given_up);
	if (read == WB_IDB_REPAIR_NO_MEMORY || read == WB_IDB_REPAIR_ABSENT) {
		wb_idb_manifest_release(&manifest);
		return read == WB_IDB_REPAIR_ABSENT ? WB_IDB_OK : WB_IDB_NO_MEMORY;
	}

	/* A manifest that is not of the K and number of its name is damaged. */
	if (read == WB_IDB_REPAIR_GOOD && (manifest.k != name->k || manifest.number != name->database))
		read = WB_IDB_REPAIR_DAMAGED;

	/* What a good one says is kept; its storage key and name are taken from it. */
	memset(&one, 0, sizeof(one));
	one.k = name->k;
	one.database = name->database;
	one.read = read;
	one.given_up = given_up;
	wb_buffer_init(&one.site);
	wb_units_init(&one.name);
	if (read == WB_IDB_REPAIR_GOOD) {
		one.made = manifest.made;
		one.used = wb_idb_repair_manifest_used(&manifest);
		one.site = manifest.site;
		one.name = manifest.name;
		wb_buffer_init(&manifest.site);
		wb_units_init(&manifest.name);
	}
	wb_idb_manifest_release(&manifest);
	if (read == WB_IDB_REPAIR_UNKNOWN)
		hash->hidden = 1;
	error = wb_vector_push(&hash->manifests, &one);
	if (error != 0) {
		wb_buffer_release(&one.site);
		wb_units_release(&one.name);
		return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: it is noted. */
	return WB_IDB_OK;
}

/* Tells whether a good catalogue lists a K, as its own or as one set aside. */
static int
repair_listed(
	const struct repair_hash *hash,
	uint64_t k)
{
	const struct repair_catalogue *one;
	const struct wb_idb_catalogue_aside *aside;
	size_t i;
	size_t j;

	/* Each catalogue's own K and those of its list set aside. */
	for (i = 0; i < hash->catalogues.count; i++) {
		one = wb_vector_at(&hash->catalogues, i);
		if (one->catalogue.k == k)
			return 1;
		for (j = 0; j < one->catalogue.aside.count; j++) {
			aside = wb_vector_at(&one->catalogue.aside, j);
			if (aside->k == k)
				return 1;
		}
	}

	/* None lists it. */
	return 0;
}

/*
 * Decides what becomes of each K no catalogue lists: one with no manifest goes
 * to dead; one whose manifests all read right has them set aside in the
 * catalogue of their storage key, when there is one; any other is left.
 */
static enum wb_idb_result
repair_sweep_decide(
	struct wb_idb_io *io,
	uint64_t h,
	uint32_t day,
	struct repair_hash *hash,
	struct wb_vector *dead)
{
	struct wb_vector keys;
	const struct repair_manifest *manifest;
	const uint64_t *k;
	enum wb_idb_result result;
	int any;
	int bad;
	int error;
	size_t i;
	size_t j;

	/* The K's of every record but the catalogues. */
	wb_vector_init(&keys, sizeof(uint64_t));
	result = repair_sweep_keys(io, h, hash, &keys);

	/* Each by its manifests. */
	for (i = 0; result == WB_IDB_OK && i < keys.count; i++) {
		k = wb_vector_at(&keys, i);
		any = 0;
		bad = 0;
		for (j = 0; j < hash->manifests.count; j++) {
			manifest = wb_vector_at(&hash->manifests, j);
			if (manifest->k != *k)
				continue;
			any = 1;
			if (manifest->read != WB_IDB_REPAIR_GOOD)
				bad = 1;
		}
		if (any == 0) {
			error = wb_vector_push(dead, k);
			if (error != 0)
				result = WB_IDB_NO_MEMORY;
			continue;
		}

		/* A damaged or hidden manifest keeps everything as it is. */
		if (bad == 0)
			result = repair_sweep_aside(io, h, hash, *k, day);
	}
	wb_vector_release(&keys);

	/* Succeeded or failed, as the memory said. */
	return result;
}

/* Gathers each K of the records of the hash that no catalogue lists, once. */
static enum wb_idb_result
repair_sweep_keys(
	struct wb_idb_io *io,
	uint64_t h,
	const struct repair_hash *hash,
	struct wb_vector *keys)
{
	static const char kinds[] = "bdae";
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	struct wb_idb_name under;
	struct wb_idb_name name;
	const uint64_t *seen;
	char prefix[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int listed;
	int error;
	size_t kind;
	size_t i;
	size_t j;

	/* Every name of every kind but the catalogue's. */
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	result = WB_IDB_OK;
	for (kind = 0; result == WB_IDB_OK && kinds[kind] != '\0'; kind++) {
		memset(&under, 0, sizeof(under));
		under.kind = kinds[kind];
		under.h = h;
		wb_idb_name_prefix(&under, 1, prefix);
		error = wb_idb_repair_names(io, prefix, &names);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
	}

	/* The K of each, once. */
	for (i = 0; result == WB_IDB_OK && i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		error = wb_idb_name_read(entry->text, &name);
		if (error != 0)
			continue;
		listed = repair_listed(hash, name.k);
		if (listed != 0)
			continue;
		for (j = 0; j < keys->count; j++) {
			seen = wb_vector_at(keys, j);
			if (*seen == name.k)
				break;
		}
		if (j < keys->count)
			continue;
		error = wb_vector_push(keys, &name.k);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
	}
	wb_vector_release(&names);

	/* Succeeded or failed, as the memory said. */
	return result;
}

/* Sets aside in memory the databases of a K whose storage key has a catalogue. */
static enum wb_idb_result
repair_sweep_aside(
	struct wb_idb_io *io,
	uint64_t h,
	struct repair_hash *hash,
	uint64_t k,
	uint32_t day)
{
	struct repair_manifest *manifest;
	struct repair_catalogue *one;
	uint64_t used;
	int same;
	int error;
	size_t i;
	size_t j;

	/* Each manifest of the K, in the first catalogue of its storage key. */
	for (i = 0; i < hash->manifests.count; i++) {
		manifest = wb_vector_at(&hash->manifests, i);
		if (manifest->k != k)
			continue;
		for (j = 0; j < hash->catalogues.count; j++) {
			one = wb_vector_at(&hash->catalogues, j);
			same = repair_same_site(&one->catalogue.site, &manifest->site);
			if (same == 0)
				continue;
			used = manifest->used + wb_idb_repair_database_used(io, h, k, manifest->database, NULL);
			error = wb_idb_catalogue_set_aside(&one->catalogue, k, manifest->database, day, 1, used);
			if (error != 0)
				return WB_IDB_NO_MEMORY;
			one->changed = 1;
			manifest->owner = j + 1U;
			break;
		}
	}

	/* Succeeded: each with a catalogue is noted there. */
	return WB_IDB_OK;
}

/* Writes the catalogues the sweep set databases aside in; one that cannot be written stays as it was. */
static enum wb_idb_result
repair_sweep_write(
	struct wb_idb_io *io,
	uint64_t h,
	struct repair_hash *hash)
{
	struct repair_catalogue *one;
	const struct repair_manifest *manifest;
	enum wb_idb_result result;
	size_t i;
	size_t j;

	/* Each changed catalogue. */
	for (i = 0; i < hash->catalogues.count; i++) {
		one = wb_vector_at(&hash->catalogues, i);
		if (one->changed == 0)
			continue;
		result = repair_write(io, h, one->number, &one->catalogue);
		if (result == WB_IDB_NO_MEMORY)
			return result;
		if (result != WB_IDB_OK)
			continue;
		for (j = 0; j < hash->manifests.count; j++) {
			manifest = wb_vector_at(&hash->manifests, j);
			if (manifest->owner == i + 1U)
				wb_idb_io_note(io, WB_IDB_NOTE_SET_ASIDE, &one->catalogue.site, &manifest->name);
		}
	}

	/* Succeeded: what could be written was. */
	return WB_IDB_OK;
}

/* Asks for the records of every K that has no manifest to be removed once something was written. */
static enum wb_idb_result
repair_sweep_remove(
	struct wb_idb_io *io,
	uint64_t h,
	const struct wb_vector *dead)
{
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	const uint64_t *k;
	int error;
	size_t i;

	/* The names are gathered first, so that nothing is asked for without all of them. */
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	for (i = 0; i < dead->count; i++) {
		k = wb_vector_at(dead, i);
		error = wb_idb_repair_record_names(io, h, *k, 0, "dae", &names);
		if (error != 0) {
			wb_vector_release(&names);
			return WB_IDB_NO_MEMORY;
		}
	}

	/* Each one, after a later write. */
	for (i = 0; i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		wb_idb_io_remove_later(io, entry->text);
	}
	wb_vector_release(&names);

	/* Succeeded: the removes wait. */
	return WB_IDB_OK;
}

/* Gives the good manifest of a storage key whose K was made last (the larger K of two made at once), NULL for none. */
static const struct repair_manifest *
repair_newest(
	const struct repair_hash *hash,
	const struct wb_buffer *site)
{
	const struct repair_manifest *manifest;
	const struct repair_manifest *newest;
	int same;
	size_t i;

	/* Each good manifest of the key. */
	newest = NULL;
	for (i = 0; i < hash->manifests.count; i++) {
		manifest = wb_vector_at(&hash->manifests, i);
		if (manifest->read != WB_IDB_REPAIR_GOOD)
			continue;
		same = repair_same_site(&manifest->site, site);
		if (same == 0)
			continue;
		if (newest == NULL ||
		    manifest->made > newest->made ||
		    (manifest->made == newest->made && manifest->k > newest->k))
			newest = manifest;
	}

	/* The newest, or none. */
	return newest;
}

/*
 * Fills the catalogue of the K of taken: of one name the larger number is
 * listed and the smaller set aside, the damaged manifests of the K and every
 * database of the key's other K's are set aside.
 */
static enum wb_idb_result
repair_fill(
	struct wb_idb_io *io,
	uint64_t h,
	uint32_t day,
	const struct repair_hash *hash,
	const struct repair_manifest *taken,
	struct wb_idb_catalogue *catalogue)
{
	const struct repair_manifest *manifest;
	enum wb_idb_result result;
	uint64_t used;
	int same;
	int error;
	size_t i;

	/* The K, when it was made, and today. */
	catalogue->k = taken->k;
	catalogue->made = taken->made;
	catalogue->day = day;
	catalogue->next = 1;

	/* Each manifest of the key, and the damaged ones of the K. */
	result = WB_IDB_OK;
	for (i = 0; result == WB_IDB_OK && i < hash->manifests.count; i++) {
		manifest = wb_vector_at(&hash->manifests, i);
		if (manifest->read != WB_IDB_REPAIR_GOOD) {
			if (manifest->k != catalogue->k)
				continue;
			error = wb_idb_catalogue_set_aside(catalogue, manifest->k, manifest->database, day, 0, 0);
			if (error != 0)
				result = WB_IDB_NO_MEMORY;
		} else {
			same = repair_same_site(&manifest->site, &catalogue->site);
			if (same == 0)
				continue;
			used = manifest->used + wb_idb_repair_database_used(io, h, manifest->k, manifest->database, NULL);
			if (manifest->k != catalogue->k) {
				error = wb_idb_catalogue_set_aside(catalogue, manifest->k, manifest->database, day, 1, used);
				if (error != 0)
					result = WB_IDB_NO_MEMORY;
				continue;
			}
			result = repair_fill_named(catalogue, manifest, used, day);
		}

		/* The next number is past every one of the K. */
		if (manifest->database >= catalogue->next)
			catalogue->next = manifest->database + 1U;
	}

	/* Succeeded or failed, as the memory said. */
	return result;
}

/* Lists a database of the catalogue's K, or sets aside the smaller number of two of its name. */
static enum wb_idb_result
repair_fill_named(
	struct wb_idb_catalogue *catalogue,
	const struct repair_manifest *manifest,
	uint64_t used,
	uint32_t day)
{
	const struct wb_idb_catalogue_database *listed;
	int same;
	int error;
	size_t i;

	/* One already listed under the name. */
	for (i = 0; i < catalogue->databases.count; i++) {
		listed = wb_vector_at(&catalogue->databases, i);
		same = repair_same_name(&listed->name, &manifest->name);
		if (same == 0)
			continue;

		/* The smaller number was made first and goes aside. */
		if (listed->number > manifest->database) {
			error = wb_idb_catalogue_set_aside(catalogue, catalogue->k, manifest->database, day, 1, used);
			return error != 0 ? WB_IDB_NO_MEMORY : WB_IDB_OK;
		}
		error = wb_idb_catalogue_set_aside(catalogue, catalogue->k, listed->number, day, 1, listed->used);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
		break;
	}

	/* It is listed. */
	error = wb_idb_catalogue_add(catalogue, manifest->database, manifest->name.data, manifest->name.length, used);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Succeeded: it is in the list. */
	return WB_IDB_OK;
}

/* Writes a catalogue at a collision number and waits for it: WB_IDB_OK, WB_IDB_NO_MEMORY or WB_IDB_STOPPED. */
static enum wb_idb_result
repair_write(
	struct wb_idb_io *io,
	uint64_t h,
	uint64_t number,
	const struct wb_idb_catalogue *catalogue)
{
	struct wb_idb_name record;
	struct wb_buffer bytes;
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int error;

	/* The name and the record. */
	memset(&record, 0, sizeof(record));
	record.kind = 'c';
	record.h = h;
	record.number = number;
	wb_idb_name_write(&record, name);
	wb_buffer_init(&bytes);
	error = wb_idb_catalogue_write(catalogue, &bytes);
	if (error != 0) {
		wb_buffer_release(&bytes);
		return error == ENOMEM ? WB_IDB_NO_MEMORY : WB_IDB_STOPPED;
	}

	/* The write. */
	result = wb_idb_io_write_now(io, name, bytes.data, bytes.length);
	wb_buffer_release(&bytes);
	if (result == WB_IDB_NO_MEMORY)
		return result;
	if (result != WB_IDB_OK)
		return WB_IDB_STOPPED;

	/* Succeeded: it is on the disk. */
	return WB_IDB_OK;
}

/* Tells of each database the rebuilt catalogue set aside, by its name when its manifest was read. */
static void
repair_note(
	const struct wb_idb_io *io,
	const struct repair_hash *hash,
	const struct wb_idb_catalogue *catalogue)
{
	const struct wb_idb_catalogue_aside *aside;
	const struct repair_manifest *manifest;
	struct wb_units unnamed;
	const struct wb_units *name;
	size_t i;
	size_t j;

	/* Each pair set aside. */
	wb_units_init(&unnamed);
	for (i = 0; i < catalogue->aside.count; i++) {
		aside = wb_vector_at(&catalogue->aside, i);
		name = &unnamed;
		for (j = 0; j < hash->manifests.count; j++) {
			manifest = wb_vector_at(&hash->manifests, j);
			if (manifest->k == aside->k && manifest->database == aside->number)
				name = &manifest->name;
		}
		wb_idb_io_note(io, WB_IDB_NOTE_SET_ASIDE, &catalogue->site, name);
	}
}

/* Tells whether two storage keys are the same bytes. */
static int
repair_same_site(
	const struct wb_buffer *left,
	const struct wb_buffer *right)
{
	int compared;

	/* The lengths, then the bytes. */
	if (left->length != right->length)
		return 0;
	if (left->length == 0)
		return 1;
	compared = memcmp(left->data, right->data, left->length);
	return compared == 0;
}

/* Tells whether two names are the same UTF-16 units. */
static int
repair_same_name(
	const struct wb_units *left,
	const struct wb_units *right)
{
	int compared;

	/* The lengths, then the units. */
	if (left->length != right->length)
		return 0;
	if (left->length == 0)
		return 1;
	compared = memcmp(left->data, right->data, left->length * sizeof(uint16_t));
	return compared == 0;
}

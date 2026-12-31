/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the IndexedDB engine as a whole under failures and power cuts:
 * the sites, databases, transactions, checkpoints and changes of version over
 * the crash store (tests/browser-storage-crash.h) behind the real storage
 * queue.
 *
 * A script drives three sites (two with the same hash H) of two database names
 * each through commits (with and without values of their own, two at once),
 * checkpoints one step at a time, changes of version, creations, deletions,
 * set-asides, closes and the passing of time.  Every script is run again with
 * the power cut at every write and remove, with any part of the changes no
 * directory flush covered kept, and goes on after the restart (once, once
 * after only the program ended, or with two more cuts).
 *
 * The oracle holds, for each database, the last state the engine told and the
 * changes begun since: in the same run only the changes still on their way may
 * show (a failed one never), after a restart a failed one may show as well
 * until a later change was told.  Contents are compared value by value, every
 * byte.
 *
 * Also: named scripts for the orders that are easy to get wrong, one record
 * made damaged, unreadable, newer or absent once, and a long random walk
 * without cuts.
 *
 *   browser-indexed-power-host-test [--scripts N] [--first S] [--named]
 *       [--split STRIDE] [--faults N] [--walk N]
 *   browser-indexed-power-host-test --replay WHAT CUT SECOND CUTSEED
 */

#define _GNU_SOURCE

#include "tests/browser-storage-crash.h"

#include "base/base.h"
#include "storage/indexed-catalogue.h"
#include "storage/indexed-checkpoint.h"
#include "storage/indexed-database.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-io.h"
#include "storage/indexed-key.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-name.h"
#include "storage/indexed-site.h"
#include "storage/indexed-transaction.h"
#include "storage/indexed-tree.h"
#include "storage/indexed-upgrade.h"
#include "storage/indexed-value.h"
#include "storage/indexed-bytes.h"
#include "storage/queue.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>
#include <browser/storage.h>

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The sites, names, stores and keys of the scripts. */
#define SITES		3U
#define NAMES		2U
#define WHOS		(SITES * NAMES)
#define STORES		2U
#define KEYS		9U

/* The records of a commit of more than one log record, and their length. */
#define BULK		520U
#define BULK_FIRST	1000U
#define BULK_LENGTH	32000U

/* The units of a value kept in V records. */
#define LONG_LENGTH	40000U

/* A cell that could not be read, and a bulk that is not whole. */
#define UNREADABLE	0xffffffffU
#define PARTIAL		0xfffffffeU

/* The limits of the harness. */
#define JOBS		4U
#define FAILED_MAX	24U
#define SET_MAX		4096U
#define EXTRA_MAX	1024U
#define DIRECTIVES	4U
#define TRACE_LINES	200U
#define STEPS		60U
#define NAMED_SEEDS	6U

/* A cut that never comes. */
#define NEVER		((size_t)-1)

/* What a database holds; all of it is compared. */
struct state {
	uint32_t present;
	uint32_t version;
	uint32_t cell[STORES][KEYS];	/* the id of the value of each key, 0 for none */
	uint32_t bulk;			/* the id of the values of the bulk keys */
};

enum delta_kind {
	DELTA_COMMIT,
	DELTA_UPGRADE,
	DELTA_REPLACE		/* a creation: the whole state */
};

/*
 * What one change does to a database.  A commit comes only onto the version it
 * was made on, a change of version only onto the version before it: a log
 * record of one version must never show on another.
 */
struct delta {
	enum delta_kind kind;
	uint32_t version;	/* of the commit, or the new one of the change */
	int64_t change[STORES][KEYS];	/* -1 unchanged, 0 removed, else the id */
	uint32_t bulk;
	struct state whole;
};

/* One change on its way. */
struct job {
	int used;
	int told;
	unsigned order;			/* of the telling */
	enum wb_idb_result result;
	unsigned who;
	unsigned store;
	struct delta delta;
	struct wb_idb_database *database;	/* of a creation, used until it is answered */
	struct bench *bench;
};

/* What one database may hold besides what was told. */
struct oracle {
	struct state confirmed;
	struct delta failed[FAILED_MAX];
	unsigned faileds;
	struct state *extra;		/* older states a cut may bring back */
	unsigned extras;
	int any;			/* a deletion was not written and its records went: anything may be left */
	int aside_asked;		/* the script set it aside */
};

/* A failure asked for by name: the next count changes of records of that kind. */
struct directive {
	char letter;		/* the first letter of the name */
	char op;		/* 'W' or 'X' */
	int placed;		/* done and told failed */
	unsigned count;
};

/* The backend: the crash store with failures and the point where the program ends. */
struct disk {
	struct wb_crash_store *store;
	uint64_t random;
	unsigned percent;
	struct directive directives[DIRECTIVES];
	size_t changes;			/* the writes and removes so far */
	size_t cut_at;
	int power;			/* the end at cut_at is a power cut */
	int dead;
	size_t catalogue_written;	/* one past the change that wrote a C last */
	unsigned catalogue_failures;
};

/* One run of a script. */
struct bench {
	struct disk disk;
	struct wb_storage_queue *queue;
	struct wb_idb_store *engine;
	struct wb_idb_database *held[WHOS];
	struct job jobs[JOBS];
	struct oracle oracles[WHOS];
	uint64_t now_ms;
	uint64_t engine_random;
	uint64_t random;		/* the script's own choices */
	uint32_t next_id;
	unsigned told_count;
	int strict_notes;		/* a set-aside nobody asked for is a violation */
	int checking;			/* in the check after a restart */
};

static const char *const site_keys[SITES] = { "https://a.example", "https://b.example", "https://c.example" };
static const char *const database_names[NAMES] = { "x", "y" };

static struct wb_buffer key_bytes[KEYS];
static struct wb_buffer bulk_bytes[BULK];

static char trace[TRACE_LINES][300];
static unsigned trace_count;
static int violated;
static int verbose;		/* a replay says every change */
static const char *replay_line = "";
static unsigned long long runs_total;
static unsigned long long cuts_total;
static unsigned long long opens_checked;
static unsigned long long walk_operations;
static unsigned long long stopped_opens;	/* opens a fault stopped, each checked to change nothing */
static const char *program_name;		/* to say how a violation runs again */

#define TRACE(...)	do { \
	(void)snprintf(trace[trace_count % TRACE_LINES], sizeof(trace[0]), __VA_ARGS__); \
	if (verbose != 0) \
		printf("  > %s\n", trace[trace_count % TRACE_LINES]); \
	trace_count++; \
} while (0)

static void violation(struct bench *bench, const char *what, const char *detail);
static int dump_record(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
static uint64_t next_random(uint64_t *state);
static void setup_keys(void);
static void make_value(struct wb_buffer *out, uint32_t id, size_t length);
static const struct wb_buffer *value_bytes(uint32_t id, size_t length);
static size_t value_length(uint32_t id);
static uint32_t new_id(struct bench *bench, int is_long);

static void bench_start(struct bench *bench, uint64_t seed, unsigned percent);
static void bench_stop(struct bench *bench);
static void engine_start(struct bench *bench);
static void engine_stop(struct bench *bench);
static int dead(struct bench *bench);
static int op_run(struct bench *bench);
static int drain(struct bench *bench);
static void settle(struct bench *bench);
static void op_close(struct bench *bench);
static int jobs_on(const struct bench *bench, unsigned who);
static int creating_on(const struct bench *bench, unsigned site);
static struct job *job_new(struct bench *bench, unsigned who, enum delta_kind kind);
static void job_done(void *context, enum wb_idb_result result);
static void delta_clear(struct delta *delta, enum delta_kind kind);
static void apply(struct state *state, const struct delta *delta);
static void add_failed(struct bench *bench, unsigned who, const struct delta *delta);
static void told_clear(struct oracle *oracle);
static unsigned states_of(struct bench *bench, unsigned who, int boot, struct state *set);
static int allowed(struct bench *bench, unsigned who, const struct state *seen, int boot);
static void describe(const struct state *state, char *out, size_t size);
static int read_state(struct wb_idb_database *database, struct state *state);
static struct wb_idb_site *site_of(struct bench *bench, unsigned who, enum wb_idb_result *result);
static int op_hold(struct bench *bench, unsigned who, int *absent);
static int op_create(struct bench *bench, unsigned who, const struct delta *puts);
static int op_commit(struct bench *bench, unsigned who, unsigned store, const struct delta *delta);
static int op_upgrade(struct bench *bench, unsigned who, const struct delta *delta);
static void op_checkpoint(struct bench *bench, unsigned who);
static int op_delete(struct bench *bench, unsigned who);
static int op_aside(struct bench *bench, unsigned who);
static void random_delta(struct bench *bench, struct delta *delta, enum delta_kind kind, unsigned store);
static int random_step(struct bench *bench);
static int random_steps(struct bench *bench, unsigned steps);
static void boot(struct bench *bench, int cut);
static enum wb_idb_result put_value(struct wb_idb_transaction *transaction, uint32_t store, const struct wb_buffer *key, const struct wb_buffer *value);

/* The named scripts. */
typedef int (*scenario_fn)(struct bench *bench);
static void fresh_engine(struct bench *bench);
static int scenario_failed_log_values(struct bench *bench);
static int scenario_failed_manifest_remove(struct bench *bench);
static int scenario_aborted_log_on_upgrade(struct bench *bench);
static int scenario_log_on_reverted_manifest(struct bench *bench);
static int scenario_checkpoint_while_rewriting(struct bench *bench);
static int scenario_creating_and_sweep(struct bench *bench);
static int scenario_split_log(struct bench *bench);

static const struct {
	const char *name;
	scenario_fn run;
} scenarios[] = {
	{ "failed-log-values", scenario_failed_log_values },
	{ "failed-manifest-remove", scenario_failed_manifest_remove },
	{ "aborted-log-on-upgrade", scenario_aborted_log_on_upgrade },
	{ "log-on-reverted-manifest", scenario_log_on_reverted_manifest },
	{ "checkpoint-while-rewriting", scenario_checkpoint_while_rewriting },
	{ "creating-and-sweep", scenario_creating_and_sweep },
	{ "split-log", scenario_split_log }
};
#define SCENARIOS	(sizeof(scenarios) / sizeof(scenarios[0]))
#define SPLIT_SCENARIO	(SCENARIOS - 1U)

/* Prints a violation with what is needed to see and run it again. */
static void
violation(
	struct bench *bench,
	const char *what,
	const char *detail)
{
	unsigned i;
	unsigned first;

	if (violated != 0)
		return;
	violated = 1;
	printf("VIOLATION: %s: %s\n", what, detail);
	printf("replay: %s %s\n", program_name, replay_line);
	first = trace_count > TRACE_LINES ? trace_count - TRACE_LINES : 0U;
	for (i = first; i < trace_count; i++)
		printf("  op %s\n", trace[i % TRACE_LINES]);
	if (bench != NULL) {
		printf("  records after %zu changes:\n", bench->disk.changes);
		(void)wb_crash_store_foreach(bench->disk.store, BROWSER_STORAGE_INDEXED, dump_record, NULL);
	}
}

static int
dump_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct wb_idb_catalogue catalogue;
	struct wb_idb_catalogue_database *database;
	struct wb_idb_catalogue_aside *aside;
	struct wb_idb_manifest manifest;
	size_t i;

	(void)context;
	(void)space;
	printf("    %s %zu", key, length);

	/* A catalogue says its K and its databases, a manifest whose it is. */
	if (key[0] == 'c') {
		wb_idb_catalogue_init(&catalogue);
		if (wb_idb_catalogue_read(bytes, length, &catalogue) == 0) {
			printf(" %.*s K=%016llx:", (int)catalogue.site.length, (const char *)catalogue.site.data,
			    (unsigned long long)catalogue.k);
			for (i = 0; i < catalogue.databases.count; i++) {
				database = wb_vector_at(&catalogue.databases, i);
				printf(" %llu=%c", (unsigned long long)database->number, (char)database->name.data[0]);
			}
			for (i = 0; i < catalogue.aside.count; i++) {
				aside = wb_vector_at(&catalogue.aside, i);
				printf(" aside %016llx/%llu", (unsigned long long)aside->k, (unsigned long long)aside->number);
			}
		}
		wb_idb_catalogue_release(&catalogue);
	} else if (key[0] == 'b') {
		wb_idb_manifest_init(&manifest);
		if (wb_idb_manifest_read(bytes, length, &manifest) == 0) {
			printf(" %.*s/%c v%llu", (int)manifest.site.length, (const char *)manifest.site.data,
			    (char)manifest.name.data[0], (unsigned long long)manifest.version);
		}
		wb_idb_manifest_release(&manifest);
	}
	printf("\n");
	return 0;
}

static uint64_t
next_random(
	uint64_t *state)
{
	*state ^= *state >> 12;
	*state ^= *state << 25;
	*state ^= *state >> 27;
	return *state * UINT64_C(2685821657736338717);
}

static void
setup_keys(void)
{
	struct wb_idb_key_writer writer;
	unsigned i;

	for (i = 0; i < KEYS + BULK; i++) {
		wb_idb_key_writer_begin(&writer);
		if (wb_idb_key_writer_number(&writer, i < KEYS ? (double)(i + 1U) : (double)(BULK_FIRST + i - KEYS)) != 0 ||
		    wb_idb_key_writer_end(&writer) != 0) {
			printf("FAIL setup: key\n");
			exit(1);
		}
		if (i < KEYS) {
			wb_buffer_init(&key_bytes[i]);
			(void)wb_buffer_append(&key_bytes[i], writer.key.data, writer.key.length);
		} else {
			wb_buffer_init(&bulk_bytes[i - KEYS]);
			(void)wb_buffer_append(&bulk_bytes[i - KEYS], writer.key.data, writer.key.length);
		}
		wb_idb_key_writer_release(&writer);
	}
}

/* The serialized string of an id: "id=NNNNNNNN;" and letters. */
static void
make_value(
	struct wb_buffer *out,
	uint32_t id,
	size_t length)
{
	static uint16_t units[LONG_LENGTH];
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	char head[16];
	size_t i;
	size_t head_length;

	(void)snprintf(head, sizeof(head), "id=%08u;", id);
	head_length = strlen(head);
	for (i = 0; i < length; i++)
		units[i] = i < head_length ? (uint16_t)head[i] : (uint16_t)('a' + (i + id) % 26U);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	out->length = 0;
	if (wb_idb_value_begin(&writer, out) != 0 || wb_idb_value_put(&writer, &item) != 0) {
		printf("FAIL setup: value\n");
		exit(1);
	}
}

/* The bytes of a value, kept for the next time. */
static const struct wb_buffer *
value_bytes(
	uint32_t id,
	size_t length)
{
	static struct {
		uint32_t id;
		size_t length;
		struct wb_buffer bytes;
	} cache[128];
	unsigned at;

	at = (id + (unsigned)length) % 128U;
	if (cache[at].id != id || cache[at].length != length || cache[at].bytes.length == 0) {
		make_value(&cache[at].bytes, id, length);
		cache[at].id = id;
		cache[at].length = length;
	}
	return &cache[at].bytes;
}

/* An odd id is a long value. */
static size_t
value_length(
	uint32_t id)
{
	return (id & 1U) != 0 ? LONG_LENGTH : 16U + id % 7U;
}

static uint32_t
new_id(
	struct bench *bench,
	int is_long)
{
	bench->next_id++;
	return bench->next_id * 2U + (is_long != 0 ? 1U : 0U);
}

/* The backend's calls: the failures and the end of the program, then the crash store. */
static int
disk_change(
	struct disk *disk,
	char op,
	unsigned space,
	const char *key,
	const void *bytes,
	size_t length)
{
	const struct browser_storage_calls *inner;
	struct directive *directive;
	uint64_t sample;
	size_t change;
	unsigned i;
	int error;
	int placed;
	int result;

	inner = wb_crash_store_calls();
	if (disk->dead != 0)
		return 0;

	/* The program ends here: the change may or may not have reached the disk. */
	if (disk->changes >= disk->cut_at) {
		if ((next_random(&disk->random) >> 40 & 1U) != 0) {
			wb_crash_store_fail_placed(disk->store, wb_crash_store_attempts(disk->store), EIO);
			if (op == 'W')
				(void)inner->write(disk->store, space, key, bytes, length);
			else
				(void)inner->remove(disk->store, space, key);
			wb_crash_store_fail_placed(disk->store, 0, 0);
		}
		if (verbose != 0)
			printf("    end at %c %s\n", op, key);
		if (disk->power != 0)
			wb_crash_store_cut_now(disk->store);
		disk->dead = 1;
		return 0;
	}
	change = disk->changes++;

	/* A failure asked for by name, else one by chance: half of them placed. */
	error = 0;
	placed = 0;
	for (i = 0; i < DIRECTIVES; i++) {
		directive = &disk->directives[i];
		if (directive->count == 0 || directive->op != op || directive->letter != key[0])
			continue;
		directive->count--;
		error = EIO;
		placed = directive->placed;
		break;
	}
	if (error == 0 && disk->percent != 0) {
		sample = next_random(&disk->random);
		if ((sample >> 20) % 100U < disk->percent) {
			error = (sample >> 50 & 1U) != 0 ? EIO : ENOSPC;
			placed = (int)(sample >> 51 & 1U);
		}
	}
	if (verbose != 0)
		printf("    %zu %c %s%s\n", change, op, key, error == 0 ? "" : (placed != 0 ? " failed, placed" : " failed"));
	if (error != 0 && key[0] == 'c' && op == 'W')
		disk->catalogue_failures++;
	if (error != 0 && placed == 0)
		return error;
	if (error != 0)
		wb_crash_store_fail_placed(disk->store, wb_crash_store_attempts(disk->store), error);
	if (op == 'W')
		result = inner->write(disk->store, space, key, bytes, length);
	else
		result = inner->remove(disk->store, space, key);
	if (error != 0)
		wb_crash_store_fail_placed(disk->store, 0, 0);
	if (result == 0 && op == 'W' && key[0] == 'c')
		disk->catalogue_written = change + 1U;
	return result;
}

static int
disk_read(void *context, unsigned space, const char *key, struct browser_storage_sink *sink, int *found)
{
	struct disk *disk = context;

	return wb_crash_store_calls()->read(disk->store, space, key, sink, found);
}

static int
disk_write(void *context, unsigned space, const char *key, const void *bytes, size_t length)
{
	return disk_change(context, 'W', space, key, bytes, length);
}

static int
disk_remove(void *context, unsigned space, const char *key)
{
	return disk_change(context, 'X', space, key, NULL, 0);
}

static int
disk_list(void *context, unsigned space, int (*each)(void *each_context, const char *key), void *each_context)
{
	struct disk *disk = context;

	return wb_crash_store_calls()->list(disk->store, space, each, each_context);
}

static int
disk_clear(void *context, unsigned space)
{
	struct disk *disk = context;

	return wb_crash_store_calls()->clear(disk->store, space);
}

static const struct browser_storage_calls disk_calls = {
	BROWSER_STORAGE_VERSION,
	disk_read,
	disk_write,
	disk_remove,
	disk_list,
	disk_clear,
	NULL,
	NULL
};

/* The hash: a.example and b.example share H. */
static uint64_t
bench_hash(
	void *context,
	const unsigned char *bytes,
	size_t length)
{
	(void)context;
	return memmem(bytes, length, "c.example", 9) != NULL ? UINT64_C(0x22) : UINT64_C(0x11);
}

static int
bench_random(
	void *context,
	void *bytes,
	size_t length)
{
	struct bench *bench = context;
	unsigned char *out = bytes;
	size_t i;

	for (i = 0; i < length; i++)
		out[i] = (unsigned char)(next_random(&bench->engine_random) >> 56);
	return 0;
}

static uint64_t
bench_now(
	void *context)
{
	struct bench *bench = context;

	return bench->now_ms;
}

static uint64_t
bench_wall(
	void *context)
{
	struct bench *bench = context;

	return UINT64_C(1790000000000) + bench->now_ms;
}

static void
bench_wake(
	void *context)
{
	(void)context;
}

static void
bench_note(
	void *context,
	int what,
	const struct wb_buffer *site,
	const struct wb_units *name)
{
	struct bench *bench = context;
	unsigned who;
	int letter;

	if (what != WB_IDB_NOTE_SET_ASIDE)
		return;
	letter = name != NULL && name->length != 0 ? (int)name->data[0] : '?';
	TRACE("note: %.*s/%c set aside after %zu changes", (int)site->length, (const char *)site->data, letter,
	    bench->disk.changes);
	if (bench->strict_notes == 0)
		return;

	/* A database the script set aside, or one whose deletion was not written, may be told. */
	for (who = 0; who < WHOS; who++) {
		if (site->length != strlen(site_keys[who / NAMES]) || memcmp(site->data, site_keys[who / NAMES], site->length) != 0)
			continue;
		if (bench->oracles[who].any != 0)
			return;
		if (bench->oracles[who].aside_asked != 0 && letter == database_names[who % NAMES][0])
			return;
	}
	violation(bench, "set aside", "the engine set a database aside with nothing damaged");
}

static void
engine_start(
	struct bench *bench)
{
	struct wb_idb_io_calls calls;

	if (wb_storage_queue_open(&disk_calls, &bench->disk, &bench->queue) != 0) {
		printf("FAIL setup: queue\n");
		exit(1);
	}
	memset(&calls, 0, sizeof(calls));
	calls.context = bench;
	calls.hash = bench_hash;
	calls.random = bench_random;
	calls.now_ms = bench_now;
	calls.wall_ms = bench_wall;
	calls.wake = bench_wake;
	calls.note = bench_note;
	if (wb_idb_store_open(bench->queue, &calls, &bench->engine) != WB_IDB_OK) {
		printf("FAIL setup: store\n");
		exit(1);
	}
}

static void
engine_stop(
	struct bench *bench)
{
	wb_idb_store_close(bench->engine);
	bench->engine = NULL;
	wb_storage_queue_close(bench->queue);
	bench->queue = NULL;
	memset(bench->held, 0, sizeof(bench->held));
}

static void
bench_start(
	struct bench *bench,
	uint64_t seed,
	unsigned percent)
{
	unsigned who;

	memset(bench, 0, sizeof(*bench));
	bench->random = seed * UINT64_C(0x9e3779b97f4a7c15) + 1U;
	bench->engine_random = seed * UINT64_C(0xd1b54a32d192ed03) + 7U;
	bench->disk.random = seed * UINT64_C(0xaef17502108ef2d9) + 3U;
	bench->disk.percent = percent;
	bench->disk.cut_at = NEVER;
	bench->now_ms = 1000000;
	bench->strict_notes = 1;
	for (who = 0; who < WHOS; who++) {
		bench->oracles[who].extra = malloc(EXTRA_MAX * sizeof(struct state));
		if (bench->oracles[who].extra == NULL)
			exit(1);
	}
	if (wb_crash_store_create(&bench->disk.store) != 0)
		exit(1);
	wb_crash_store_cut_any(bench->disk.store, 1U << BROWSER_STORAGE_INDEXED, next_random(&bench->random));
	engine_start(bench);
}

static void
bench_stop(
	struct bench *bench)
{
	unsigned who;

	engine_stop(bench);
	wb_crash_store_destroy(bench->disk.store);
	for (who = 0; who < WHOS; who++)
		free(bench->oracles[who].extra);
}

/* Waits for the queue and tells whether the program has ended. */
static int
dead(
	struct bench *bench)
{
	wb_storage_queue_flush(bench->queue);
	return bench->disk.dead;
}

static int
jobs_on(
	const struct bench *bench,
	unsigned who)
{
	unsigned i;
	int count;

	count = 0;
	for (i = 0; i < JOBS; i++) {
		if (bench->jobs[i].used != 0 && bench->jobs[i].who == who)
			count++;
	}
	return count;
}

static int
creating_on(
	const struct bench *bench,
	unsigned site)
{
	unsigned i;

	for (i = 0; i < JOBS; i++) {
		if (bench->jobs[i].used != 0 && bench->jobs[i].who / NAMES == site && bench->jobs[i].delta.kind == DELTA_REPLACE)
			return 1;
	}
	return 0;
}

static struct job *
job_new(
	struct bench *bench,
	unsigned who,
	enum delta_kind kind)
{
	unsigned i;
	struct job *job;

	for (i = 0; i < JOBS; i++) {
		job = &bench->jobs[i];
		if (job->used != 0)
			continue;
		memset(job, 0, sizeof(*job));
		job->used = 1;
		job->who = who;
		job->bench = bench;
		delta_clear(&job->delta, kind);
		return job;
	}
	return NULL;
}

static void
job_done(
	void *context,
	enum wb_idb_result result)
{
	struct job *job = context;

	job->told = 1;
	job->result = result;
	job->order = ++job->bench->told_count;
}

static void
delta_clear(
	struct delta *delta,
	enum delta_kind kind)
{
	unsigned store;
	unsigned key;

	memset(delta, 0, sizeof(*delta));
	delta->kind = kind;
	for (store = 0; store < STORES; store++) {
		for (key = 0; key < KEYS; key++)
			delta->change[store][key] = -1;
	}
}

static void
apply(
	struct state *state,
	const struct delta *delta)
{
	unsigned store;
	unsigned key;

	if (delta->kind == DELTA_REPLACE) {
		*state = delta->whole;
		return;
	}
	if (state->present == 0)
		return;
	if (delta->kind == DELTA_COMMIT && state->version != delta->version)
		return;
	if (delta->kind == DELTA_UPGRADE) {
		if (state->version + 1U != delta->version)
			return;
		state->version = delta->version;
	}
	for (store = 0; store < STORES; store++) {
		for (key = 0; key < KEYS; key++) {
			if (delta->change[store][key] >= 0)
				state->cell[store][key] = (uint32_t)delta->change[store][key];
		}
	}
	if (delta->bulk != 0)
		state->bulk = delta->bulk;
}

static void
add_failed(
	struct bench *bench,
	unsigned who,
	const struct delta *delta)
{
	struct oracle *oracle = &bench->oracles[who];

	/* So many failures in a row do not happen; the database is then not checked. */
	if (oracle->faileds == FAILED_MAX) {
		oracle->any = 1;
		return;
	}
	oracle->failed[oracle->faileds++] = *delta;
}

/* A change told complete: the disk holds it, nothing older comes back. */
static void
told_clear(
	struct oracle *oracle)
{
	oracle->faileds = 0;
	oracle->extras = 0;
}

static unsigned
set_add(
	struct state *set,
	unsigned count,
	const struct state *state)
{
	unsigned i;

	for (i = 0; i < count; i++) {
		if (memcmp(&set[i], state, sizeof(*state)) == 0)
			return count;
	}
	if (count < SET_MAX)
		set[count++] = *state;
	return count;
}

/*
 * The states a database may hold: in the same run the told one with any of the
 * changes on their way; after a restart also the failed ones, and the older
 * states a cut may bring back.
 */
static unsigned
states_of(
	struct bench *bench,
	unsigned who,
	int boot_check,
	struct state *set)
{
	struct oracle *oracle = &bench->oracles[who];
	const struct delta *deltas[JOBS + FAILED_MAX];
	struct state next;
	unsigned count;
	unsigned before;
	unsigned total;
	unsigned i;
	unsigned j;

	count = set_add(set, 0, &oracle->confirmed);
	total = 0;
	if (boot_check != 0) {
		for (i = 0; i < oracle->extras; i++)
			count = set_add(set, count, &oracle->extra[i]);
		for (i = 0; i < oracle->faileds; i++)
			deltas[total++] = &oracle->failed[i];
	}
	for (i = 0; i < JOBS; i++) {
		if (bench->jobs[i].used != 0 && bench->jobs[i].who == who)
			deltas[total++] = &bench->jobs[i].delta;
	}
	for (i = 0; i < total; i++) {
		before = count;
		for (j = 0; j < before; j++) {
			next = set[j];
			apply(&next, deltas[i]);
			count = set_add(set, count, &next);
		}
	}
	if (count >= SET_MAX)
		violation(bench, "harness", "too many states");
	return count;
}

static void
describe(
	const struct state *state,
	char *out,
	size_t size)
{
	unsigned store;
	unsigned key;
	int at;

	at = snprintf(out, size, "present=%u v=%u bulk=%u", state->present, state->version, state->bulk);
	for (store = 0; store < STORES; store++) {
		at += snprintf(out + at, size - (size_t)at, " s%u:", store);
		for (key = 0; key < KEYS; key++)
			at += snprintf(out + at, size - (size_t)at, "%u,", state->cell[store][key]);
	}
}

static int
allowed(
	struct bench *bench,
	unsigned who,
	const struct state *seen,
	int boot_check)
{
	static struct state set[SET_MAX];
	char text[512];
	char line[800];
	unsigned count;
	unsigned i;

	opens_checked++;
	count = states_of(bench, who, boot_check, set);
	for (i = 0; i < count; i++) {
		if (memcmp(&set[i], seen, sizeof(*seen)) == 0)
			return 1;
	}
	describe(seen, text, sizeof(text));
	(void)snprintf(line, sizeof(line), "%s/%s holds %s (%s)", site_keys[who / NAMES], database_names[who % NAMES], text,
	    boot_check != 0 ? "after a restart" : "in the run");
	violation(bench, "content", line);
	for (i = 0; i < count && i < 8U; i++) {
		describe(&set[i], text, sizeof(text));
		printf("  allowed %s\n", text);
	}
	return 0;
}

/* Reads one value of an item, giving its id; 0 for bytes that are not a value of the test's. */
static uint32_t
read_value(
	struct wb_idb_tree *view,
	const struct wb_idb_seen *seen,
	int bulk,
	struct wb_buffer *value)
{
	const unsigned char *bytes;
	const unsigned char *head;
	const struct wb_buffer *expected;
	size_t length;
	uint32_t id;
	enum wb_idb_result result;

	if (seen->outside != 0) {
		value->length = 0;
		result = wb_idb_tree_value(view, seen, value);
		if (result == WB_IDB_UNREADABLE || result == WB_IDB_LOST)
			return UNREADABLE;
		if (result != WB_IDB_OK)
			return 0;
		bytes = value->data;
		length = value->length;
	} else {
		bytes = seen->payload.data;
		length = seen->payload.length;
	}
	head = memmem(bytes, length, "id=", 3);
	if (head == NULL || (size_t)(bytes + length - head) < 12U)
		return 0;
	id = (uint32_t)strtoul((const char *)head + 3, NULL, 10);
	expected = value_bytes(id, bulk != 0 ? BULK_LENGTH : value_length(id));
	if (expected->length != length || memcmp(expected->data, bytes, length) != 0)
		return 0;
	return id;
}

/*
 * Reads what a database holds.  Returns 0, or -1 when a part of it cannot be
 * read (a single value that cannot is told in its cell).
 */
static int
read_state(
	struct wb_idb_database *database,
	struct state *state)
{
	const struct wb_idb_manifest_store *listed;
	struct wb_idb_tree view;
	struct wb_idb_seen seen;
	struct wb_buffer value;
	enum wb_idb_result result;
	unsigned store;
	unsigned key;
	unsigned bulk_count;
	uint32_t bulk_id;
	uint32_t id;
	int present;
	int bad;

	memset(state, 0, sizeof(*state));
	state->present = 1;
	state->version = (uint32_t)database->manifest.version;
	if (database->manifest.stores.count != STORES)
		return -1;
	bad = 0;
	bulk_count = 0;
	bulk_id = 0;
	wb_buffer_init(&value);
	for (store = 0; store < STORES && bad == 0; store++) {
		listed = wb_vector_at(&database->manifest.stores, store);
		wb_idb_database_tree(database, NULL, listed->id, WB_IDB_TREE_DATA, 0, &view);
		memset(&seen, 0, sizeof(seen));
		present = 0;
		result = wb_idb_tree_step(&view, NULL, 0, 0, 1, &seen, &present);
		while (result == WB_IDB_OK && present != 0) {
			for (key = 0; key < KEYS; key++) {
				if (seen.key.length == key_bytes[key].length &&
				    memcmp(seen.key.data, key_bytes[key].data, seen.key.length) == 0)
					break;
			}
			if (key < KEYS) {
				id = read_value(&view, &seen, 0, &value);
				if (id == 0)
					bad = 1;
				state->cell[store][key] = id;
			} else {
				id = read_value(&view, &seen, 1, &value);
				if (id == 0 || (bulk_id != 0 && id != bulk_id))
					bad = 1;
				bulk_id = id;
				bulk_count++;
			}
			result = wb_idb_tree_step(&view, seen.key.data, seen.key.length, 0, 0, &seen, &present);
		}
		if (result != WB_IDB_OK)
			bad = 1;
		wb_idb_seen_release(&seen);
	}
	wb_buffer_release(&value);
	state->bulk = bulk_count == 0 ? 0U : (bulk_count == BULK ? bulk_id : PARTIAL);
	return bad != 0 ? -1 : 0;
}

static struct wb_idb_site *
site_of(
	struct bench *bench,
	unsigned who,
	enum wb_idb_result *result)
{
	struct wb_idb_site *site;
	const char *key;

	key = site_keys[who / NAMES];
	site = NULL;
	*result = wb_idb_site_open(bench->engine, (const unsigned char *)key, strlen(key), &site);
	return site;
}

static void
units_of(
	struct wb_units *units,
	const char *text)
{
	uint16_t unit;
	size_t i;

	wb_units_init(units);
	for (i = 0; text[i] != '\0'; i++) {
		unit = (uint16_t)text[i];
		(void)wb_units_append(units, &unit, 1);
	}
}

/*
 * Holds the database of who, reading it when it is not held, and checks what
 * it holds when nothing of it is on its way.  *absent is 1 when the engine
 * says there is none.  Returns 1 when it is held.
 */
static int
op_hold(
	struct bench *bench,
	unsigned who,
	int *absent)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_units name;
	struct state seen;
	enum wb_idb_result result;
	int present;

	*absent = 0;
	if (bench->held[who] != NULL)
		return 1;
	if (creating_on(bench, who / NAMES) != 0)
		return 0;
	site = site_of(bench, who, &result);
	if (result != WB_IDB_OK)
		return 0;
	units_of(&name, database_names[who % NAMES]);
	database = NULL;
	present = 0;
	result = wb_idb_site_database(site, &name, &database, &present);
	wb_units_release(&name);
	if (result != WB_IDB_OK || bench->disk.dead != 0)
		return 0;
	if (present != 0)
		bench->held[who] = database;
	else
		*absent = 1;
	if (jobs_on(bench, who) != 0 || bench->oracles[who].any != 0)
		return present;
	memset(&seen, 0, sizeof(seen));
	if (present != 0 && read_state(database, &seen) != 0) {
		if (dead(bench) == 0)
			violation(bench, "read", "a database cannot be read in the run");
		return present;
	}
	if (dead(bench) == 0)
		(void)allowed(bench, who, &seen, 0);
	return present;
}

static void
op_close(
	struct bench *bench)
{
	struct wb_idb_site *site;
	enum wb_idb_result result;
	unsigned who;

	for (who = 0; who < WHOS; who++) {
		if (bench->held[who] == NULL)
			continue;
		site = site_of(bench, who, &result);
		if (result != WB_IDB_OK)
			continue;
		wb_idb_site_leave(site, bench->held[who]);
		bench->held[who] = NULL;
	}
}

static enum wb_idb_result
put_value(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	const struct wb_buffer *key,
	const struct wb_buffer *value)
{
	struct wb_idb_put put;

	memset(&put, 0, sizeof(put));
	put.store = store;
	put.key = key->data;
	put.key_length = key->length;
	put.value = value->data;
	put.length = value->length;
	return wb_idb_transaction_put(transaction, &put);
}

/* Makes the requests of a delta in a transaction, the stores taken by their place. */
static enum wb_idb_result
requests(
	struct wb_idb_transaction *transaction,
	const uint32_t *stores,
	const struct delta *delta)
{
	struct wb_idb_range range;
	enum wb_idb_result result;
	unsigned store;
	unsigned key;
	unsigned i;
	uint32_t id;

	for (store = 0; store < STORES; store++) {
		for (key = 0; key < KEYS; key++) {
			if (delta->change[store][key] < 0)
				continue;
			id = (uint32_t)delta->change[store][key];
			if (id != 0) {
				result = put_value(transaction, stores[store], &key_bytes[key], value_bytes(id, value_length(id)));
			} else {
				memset(&range, 0, sizeof(range));
				range.lower = key_bytes[key].data;
				range.lower_length = key_bytes[key].length;
				range.lower_including = 1;
				range.upper = key_bytes[key].data;
				range.upper_length = key_bytes[key].length;
				range.upper_including = 1;
				result = wb_idb_transaction_delete(transaction, stores[store], &range);
			}
			if (result != WB_IDB_OK)
				return result;
		}
	}
	for (i = 0; delta->bulk != 0 && i < BULK; i++) {
		result = put_value(transaction, stores[0], &bulk_bytes[i], value_bytes(delta->bulk, BULK_LENGTH));
		if (result != WB_IDB_OK)
			return result;
	}
	return WB_IDB_OK;
}

/* The ids of the two stores of a database. */
static void
store_ids(
	const struct wb_idb_manifest *shape,
	uint32_t *stores)
{
	const struct wb_idb_manifest_store *store;
	unsigned i;

	for (i = 0; i < STORES; i++) {
		stores[i] = 0;
		if (i < shape->stores.count) {
			store = wb_vector_at(&shape->stores, i);
			stores[i] = store->id;
		}
	}
}

/* Makes a database with stores s0 and s1 holding the puts.  Returns 1 when the program ended. */
static int
op_create(
	struct bench *bench,
	unsigned who,
	const struct delta *puts)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct wb_idb_store_shape shape;
	struct wb_units name;
	struct job *job;
	enum wb_idb_result result;
	uint32_t stores[STORES];
	unsigned i;

	site = site_of(bench, who, &result);
	if (result != WB_IDB_OK)
		return dead(bench);
	units_of(&name, database_names[who % NAMES]);
	database = NULL;
	result = wb_idb_site_new(site, &name, &database);
	wb_units_release(&name);
	if (result != WB_IDB_OK)
		return dead(bench);
	job = job_new(bench, who, DELTA_REPLACE);
	transaction = NULL;
	result = job == NULL ? WB_IDB_FAILED : wb_idb_upgrade_open(database, 1, &transaction);
	for (i = 0; result == WB_IDB_OK && i < STORES; i++) {
		memset(&shape, 0, sizeof(shape));
		units_of(&shape.name, i == 0 ? "s0" : "s1");
		shape.path.kind = WB_IDB_PATH_NONE;
		wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
		result = wb_idb_upgrade_store_new(transaction, &shape, &stores[i]);
		wb_units_release(&shape.name);
	}
	if (result == WB_IDB_OK)
		result = requests(transaction, stores, puts);
	if (result != WB_IDB_OK) {
		if (transaction != NULL)
			wb_idb_transaction_abort(transaction);
		if (job != NULL)
			job->used = 0;
		(void)wb_idb_site_created(site, database, WB_IDB_FAILED);
		wb_idb_site_leave(site, database);
		return dead(bench);
	}
	job->database = database;
	job->delta.whole.present = 1;
	job->delta.whole.version = 1;
	for (i = 0; i < STORES * KEYS; i++) {
		if (puts->change[i / KEYS][i % KEYS] > 0)
			job->delta.whole.cell[i / KEYS][i % KEYS] = (uint32_t)puts->change[i / KEYS][i % KEYS];
	}
	job->delta.whole.bulk = puts->bulk;
	TRACE("create %u", who);
	wb_idb_transaction_commit(transaction, job_done, job);
	return dead(bench);
}

/* Commits a delta to one store of a held database (or the bulk keys). */
static int
op_commit(
	struct bench *bench,
	unsigned who,
	unsigned store,
	const struct delta *delta)
{
	struct wb_idb_database *database = bench->held[who];
	struct wb_idb_transaction *transaction;
	struct job *job;
	enum wb_idb_result result;
	uint32_t stores[STORES];

	if (database == NULL || database->lost != 0 || database->upgrade != NULL)
		return dead(bench);
	job = job_new(bench, who, DELTA_COMMIT);
	if (job == NULL)
		return dead(bench);
	transaction = NULL;
	result = wb_idb_transaction_open(database, 1, &transaction);
	if (result == WB_IDB_OK) {
		store_ids(&database->manifest, stores);
		result = requests(transaction, stores, delta);
		if (result != WB_IDB_OK)
			wb_idb_transaction_abort(transaction);
	}
	if (result != WB_IDB_OK) {
		job->used = 0;
		return dead(bench);
	}
	job->store = store;
	job->delta = *delta;
	job->delta.version = (uint32_t)database->manifest.version;
	TRACE("commit %u store %u bulk %u", who, store, delta->bulk);
	wb_idb_transaction_commit(transaction, job_done, job);
	return dead(bench);
}

static int
op_upgrade(
	struct bench *bench,
	unsigned who,
	const struct delta *delta)
{
	struct wb_idb_database *database = bench->held[who];
	struct wb_idb_transaction *transaction;
	struct job *job;
	enum wb_idb_result result;
	uint32_t stores[STORES];
	uint32_t version;

	if (database == NULL || database->lost != 0 || database->upgrade != NULL || jobs_on(bench, who) != 0)
		return dead(bench);
	job = job_new(bench, who, DELTA_UPGRADE);
	if (job == NULL)
		return dead(bench);
	version = bench->oracles[who].confirmed.version + 1U;
	transaction = NULL;
	result = wb_idb_upgrade_open(database, version, &transaction);
	if (result == WB_IDB_OK) {
		store_ids(wb_idb_transaction_shape(transaction), stores);
		result = requests(transaction, stores, delta);
		if (result != WB_IDB_OK)
			wb_idb_transaction_abort(transaction);
	}
	if (result != WB_IDB_OK) {
		job->used = 0;
		return dead(bench);
	}
	job->delta = *delta;
	job->delta.kind = DELTA_UPGRADE;
	job->delta.version = version;
	TRACE("upgrade %u to %u", who, version);
	wb_idb_transaction_commit(transaction, job_done, job);
	return dead(bench);
}

static void
op_checkpoint(
	struct bench *bench,
	unsigned who)
{
	struct wb_idb_database *database = bench->held[who];

	if (database == NULL || database->checkpoint != NULL || database->lost != 0)
		return;
	TRACE("checkpoint %u", who);
	wb_idb_checkpoint_start(database);
}

/* Whether what a call told stands: the program did not end, or the C the answer rests on was written first. */
static int
durable(
	struct bench *bench,
	size_t started)
{
	return dead(bench) == 0 || bench->disk.catalogue_written > started;
}

static int
op_delete(
	struct bench *bench,
	unsigned who)
{
	struct wb_idb_site *site;
	struct oracle *oracle = &bench->oracles[who];
	struct wb_units name;
	struct state *set;
	struct delta gone;
	enum wb_idb_result result;
	unsigned failures;
	unsigned count;
	size_t started;

	if (jobs_on(bench, who) != 0)
		return 0;
	site = site_of(bench, who, &result);
	if (result != WB_IDB_OK)
		return dead(bench);
	if (bench->held[who] != NULL) {
		wb_idb_site_leave(site, bench->held[who]);
		bench->held[who] = NULL;
	}
	started = bench->disk.changes;
	failures = bench->disk.catalogue_failures;
	units_of(&name, database_names[who % NAMES]);
	result = wb_idb_site_remove(site, &name);
	wb_units_release(&name);
	TRACE("delete %u -> %d", who, (int)result);
	delta_clear(&gone, DELTA_REPLACE);

	/*
	 * A C that could not be written makes the engine remove the records before
	 * it tries again, while nothing flushed the removal of M: a cut may bring
	 * M back without its records.  Anything may be left of a database deleted.
	 */
	if (bench->disk.catalogue_failures > failures)
		oracle->any = 1;
	if (result == WB_IDB_OK) {
		if (durable(bench, started) != 0) {
			memset(&oracle->confirmed, 0, sizeof(oracle->confirmed));
			told_clear(oracle);
		} else {
			add_failed(bench, who, &gone);
		}
	} else if (result == WB_IDB_FAILED && oracle->any == 0) {
		/* The database may come back whole after a restart. */
		set = malloc(SET_MAX * sizeof(*set));
		if (set == NULL)
			exit(1);
		count = states_of(bench, who, 1, set);
		if (count > EXTRA_MAX)
			violation(bench, "harness", "too many older states");
		else
			memcpy(oracle->extra, set, count * sizeof(*set));
		oracle->extras = count > EXTRA_MAX ? 0 : count;
		free(set);
		oracle->faileds = 0;
		memset(&oracle->confirmed, 0, sizeof(oracle->confirmed));
	}
	return dead(bench);
}

static int
op_aside(
	struct bench *bench,
	unsigned who)
{
	struct wb_idb_site *site;
	struct oracle *oracle = &bench->oracles[who];
	struct state old;
	enum wb_idb_result result;
	size_t started;

	if (bench->held[who] == NULL || jobs_on(bench, who) != 0 || bench->held[who]->lost != 0)
		return 0;
	site = site_of(bench, who, &result);
	if (result != WB_IDB_OK)
		return dead(bench);
	started = bench->disk.changes;
	oracle->aside_asked = 1;
	old = oracle->confirmed;
	result = wb_idb_site_set_aside(site, bench->held[who]);
	TRACE("set aside %u -> %d", who, (int)result);
	wb_idb_site_leave(site, bench->held[who]);
	bench->held[who] = NULL;
	if (result == WB_IDB_OK && durable(bench, started) != 0) {
		memset(&oracle->confirmed, 0, sizeof(oracle->confirmed));
		told_clear(oracle);
	} else if (result == WB_IDB_OK || result == WB_IDB_STOPPED) {
		if (oracle->extras < EXTRA_MAX)
			oracle->extra[oracle->extras++] = old;
		memset(&oracle->confirmed, 0, sizeof(oracle->confirmed));
	}
	return dead(bench);
}

/* Takes what the engine told in the order it told it.  Returns 1 when the program ended. */
static int
take_told(
	struct bench *bench)
{
	struct job *job;
	struct job *first;
	struct oracle *oracle;
	struct wb_idb_site *site;
	enum wb_idb_result result;
	enum wb_idb_result opened;
	size_t started;
	unsigned i;
	unsigned who;

	for (;;) {
		first = NULL;
		for (i = 0; i < JOBS; i++) {
			job = &bench->jobs[i];
			if (job->used != 0 && job->told != 0 && (first == NULL || job->order < first->order))
				first = job;
		}
		if (first == NULL)
			return dead(bench);
		who = first->who;
		oracle = &bench->oracles[who];
		result = first->result;
		TRACE("told %u kind %d -> %d", who, (int)first->delta.kind, (int)result);
		if (first->delta.kind == DELTA_REPLACE) {
			started = bench->disk.changes;
			site = site_of(bench, who, &opened);
			if (opened == WB_IDB_OK) {
				result = wb_idb_site_created(site, first->database, result);
				wb_idb_site_leave(site, first->database);
			} else {
				result = WB_IDB_FAILED;
			}
			if (result == WB_IDB_OK && durable(bench, started) == 0)
				result = WB_IDB_FAILED;
			TRACE("created %u -> %d", who, (int)result);
		}
		if (result == WB_IDB_OK) {
			apply(&oracle->confirmed, &first->delta);
			told_clear(oracle);
		} else {
			add_failed(bench, who, &first->delta);
		}
		first->used = 0;
	}
}

/* One pass of the engine.  Returns 1 when the program ended. */
static int
op_run(
	struct bench *bench)
{
	if (dead(bench) != 0)
		return 1;
	wb_idb_store_run(bench->engine);
	wb_storage_queue_flush(bench->queue);
	return take_told(bench);
}

/* Runs until nothing is on its way and nothing is due soon.  Returns 1 when the program ended. */
static int
drain(
	struct bench *bench)
{
	uint32_t wait;
	unsigned round;
	unsigned i;
	unsigned busy;

	for (round = 0; round < 10000U; round++) {
		if (op_run(bench) != 0)
			return 1;
		busy = 0;
		for (i = 0; i < JOBS; i++)
			busy += bench->jobs[i].used != 0;
		wait = wb_idb_store_wait_ms(bench->engine);
		if (busy == 0 && wait > 50U)
			return 0;
		bench->now_ms += wait > 50U ? 2000U : wait;
	}
	violation(bench, "drain", "a change is never answered");
	return 0;
}

/* Runs until only what waits for a longer time is left, with nothing of the test's on its way. */
static void
settle(
	struct bench *bench)
{
	uint32_t wait;
	unsigned round;

	for (round = 0; round < 10000U; round++) {
		wb_storage_queue_flush(bench->queue);
		wb_idb_store_run(bench->engine);
		wb_storage_queue_flush(bench->queue);
		wait = wb_idb_store_wait_ms(bench->engine);
		if (wait > 50U)
			return;
		bench->now_ms += wait;
	}
	violation(bench, "settle", "the store never rests");
}

/*
 * One to three changes of a store (of both for a new database or a change of
 * version), the first a put that stays: a commit that writes nothing would not
 * make the disk forget a failed one before it.
 */
static void
random_delta(
	struct bench *bench,
	struct delta *delta,
	enum delta_kind kind,
	unsigned store)
{
	uint64_t sample;
	unsigned count;
	unsigned i;
	unsigned at;
	unsigned key;

	delta_clear(delta, kind);
	sample = next_random(&bench->random);
	count = 1U + (unsigned)(sample % 3U);
	for (i = 0; i < count; i++) {
		sample = next_random(&bench->random);
		at = kind == DELTA_COMMIT || i == 0 ? store : (unsigned)(sample >> 8 & 1U);
		key = (unsigned)((sample >> 16) % KEYS);
		if (i != 0 && kind != DELTA_REPLACE && (sample >> 32) % 3U == 0 && delta->change[at][key] < 0)
			delta->change[at][key] = 0;
		else
			delta->change[at][key] = new_id(bench, (sample >> 40) % 4U == 0);
	}
}

/* One step of a random script: a new operation, a pass of the engine, or time.  Returns 1 when the program ended. */
static int
random_step(
	struct bench *bench)
{
	static const uint32_t times[] = { 60U, 2000U, 5000U, 30000U };
	struct delta delta;
	uint64_t sample;
	unsigned who;
	unsigned pick;
	unsigned store;
	unsigned i;
	int absent;
	int held;

	sample = next_random(&bench->random);
	pick = (unsigned)(sample % 100U);
	if (pick >= 50U) {
		if (pick < 90U)
			return op_run(bench);
		if (pick < 95U) {
			bench->now_ms += times[(sample >> 8) % 4U];
			return op_run(bench);
		}
		TRACE("close");
		op_close(bench);
		return dead(bench);
	}

	who = (unsigned)((sample >> 16) % WHOS);
	if (bench->oracles[who].any != 0 || creating_on(bench, who / NAMES) != 0)
		return 0;
	held = op_hold(bench, who, &absent);
	if (dead(bench) != 0)
		return 1;
	store = (unsigned)((sample >> 32) % STORES);
	if (held == 0) {
		if (absent == 0 || jobs_on(bench, who) != 0)
			return 0;
		random_delta(bench, &delta, DELTA_REPLACE, store);
		return op_create(bench, who, &delta);
	}
	pick = (unsigned)((sample >> 40) % 100U);
	if (pick < 55U) {
		/* Two commits at once only on different stores, and none while the version changes. */
		for (i = 0; i < JOBS; i++) {
			if (bench->jobs[i].used != 0 && bench->jobs[i].who == who &&
			    (bench->jobs[i].delta.kind != DELTA_COMMIT || bench->jobs[i].store == store))
				return 0;
		}
		random_delta(bench, &delta, DELTA_COMMIT, store);
		return op_commit(bench, who, store, &delta);
	}
	if (pick < 75U) {
		op_checkpoint(bench, who);
		return dead(bench);
	}
	if (pick < 85U) {
		random_delta(bench, &delta, DELTA_UPGRADE, store);
		return op_upgrade(bench, who, &delta);
	}
	if (pick < 92U)
		return op_delete(bench, who);
	if (pick < 95U)
		return op_aside(bench, who);
	TRACE("close");
	op_close(bench);
	return dead(bench);
}

static int
random_steps(
	struct bench *bench,
	unsigned steps)
{
	unsigned i;

	for (i = 0; i < steps && violated == 0; i++) {
		if (random_step(bench) != 0)
			return 1;
	}
	return 0;
}

/*
 * The program starts again, after a power cut (cut) or only after its own end,
 * and every database is read and compared.
 */
static void
boot(
	struct bench *bench,
	int cut)
{
	static struct state *sets[WHOS];
	unsigned counts[WHOS];
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_units name;
	struct state seen;
	struct oracle *oracle;
	enum wb_idb_result result;
	unsigned percent;
	unsigned who;
	unsigned attempt;
	unsigned i;
	size_t cut_at;
	int power;
	int present;
	int found;

	TRACE("restart %s", cut != 0 ? "after a power cut" : "after the program ended");
	for (who = 0; who < WHOS; who++) {
		if (sets[who] == NULL)
			sets[who] = malloc(SET_MAX * sizeof(struct state));
		if (sets[who] == NULL)
			exit(1);
		counts[who] = states_of(bench, who, 1, sets[who]);
	}
	engine_stop(bench);
	if (cut != 0) {
		wb_crash_store_cut_now(bench->disk.store);
		wb_crash_store_reset_controls(bench->disk.store);
		wb_crash_store_cut_any(bench->disk.store, 1U << BROWSER_STORAGE_INDEXED, next_random(&bench->random));
	}
	memset(bench->jobs, 0, sizeof(bench->jobs));
	cut_at = bench->disk.cut_at;
	power = bench->disk.power;
	percent = bench->disk.percent;
	bench->disk.dead = 0;
	bench->disk.cut_at = NEVER;
	bench->disk.percent = 0;
	memset(bench->disk.directives, 0, sizeof(bench->disk.directives));
	engine_start(bench);

	for (who = 0; who < WHOS && violated == 0; who++) {
		oracle = &bench->oracles[who];
		site = NULL;
		result = WB_IDB_STOPPED;
		for (attempt = 0; attempt < 4U; attempt++) {
			site = site_of(bench, who, &result);
			database = NULL;
			present = 0;
			if (result == WB_IDB_OK) {
				units_of(&name, database_names[who % NAMES]);
				result = wb_idb_site_database(site, &name, &database, &present);
				wb_units_release(&name);
			}
			if (result == WB_IDB_OK)
				break;
			bench->now_ms += 2000U;
			settle(bench);
		}
		if (result != WB_IDB_OK) {
			violation(bench, "open", "a database cannot be opened after a restart");
			break;
		}
		memset(&seen, 0, sizeof(seen));
		found = present != 0 ? read_state(database, &seen) : 0;
		if (oracle->any == 0) {
			if (found != 0) {
				violation(bench, "read", "a database cannot be read after a restart");
				break;
			}
			for (i = 0; i < counts[who]; i++) {
				if (memcmp(&sets[who][i], &seen, sizeof(seen)) == 0)
					break;
			}
			opens_checked++;
			if (i == counts[who]) {
				char text[512];
				char line[800];

				describe(&seen, text, sizeof(text));
				(void)snprintf(line, sizeof(line), "%s/%s holds %s after a restart", site_keys[who / NAMES],
				    database_names[who % NAMES], text);
				violation(bench, "content", line);
				for (i = 0; i < counts[who] && i < 8U; i++) {
					describe(&sets[who][i], text, sizeof(text));
					printf("  allowed %s\n", text);
				}
				break;
			}
		}
		oracle->confirmed = seen;
		oracle->faileds = 0;
		oracle->extras = 0;
		if (cut == 0) {
			if (counts[who] > EXTRA_MAX)
				violation(bench, "harness", "too many older states");
			else
				memcpy(oracle->extra, sets[who], counts[who] * sizeof(struct state));
			oracle->extras = counts[who] > EXTRA_MAX ? 0 : counts[who];
		}
		if (present != 0)
			wb_idb_site_leave(site, database);
		settle(bench);
	}
	bench->disk.cut_at = cut_at;
	bench->disk.power = power;
	bench->disk.percent = percent;
}

/*
 * One run: the first part (a named script or a random one) ends at the change
 * cut, then the program goes on: second 0 restarts after a power cut; 1 after
 * the program ended, runs and cuts; 2 cuts, runs, cuts, runs and cuts.  The
 * gives the changes of the first part.
 */
static size_t
run_variant(
	int scenario,
	uint64_t seed,
	size_t cut,
	int second,
	uint64_t cut_seed)
{
	static const int rounds[3] = { 0, 1, 2 };
	struct bench bench;
	size_t total;
	int round;
	int flag;

	trace_count = 0;
	bench_start(&bench, seed, (unsigned)(scenario >= 0 ? 0U : (seed % 3U == 0 ? 0U : (seed % 3U == 1 ? 5U : 20U))));
	bench.disk.cut_at = cut;
	bench.disk.power = second != 1;
	bench.disk.random ^= cut_seed * UINT64_C(0x2545f4914f6cdd1d);
	wb_crash_store_cut_any(bench.disk.store, 1U << BROWSER_STORAGE_INDEXED, cut_seed * UINT64_C(0x9e3779b97f4a7c15) + 5U);
	if (scenario >= 0)
		(void)scenarios[scenario].run(&bench);
	else
		(void)random_steps(&bench, STEPS);
	total = bench.disk.changes;
	for (round = 0; round < rounds[second] && violated == 0; round++) {
		flag = second == 1 ? 0 : 1;
		boot(&bench, flag);
		bench.disk.cut_at = bench.disk.changes + (size_t)(next_random(&bench.random) % 12U);
		bench.disk.power = 1;
		(void)random_steps(&bench, STEPS / 2U);
	}
	if (violated == 0)
		boot(&bench, 1);
	bench_stop(&bench);
	runs_total++;
	return total;
}

static void
scripts_run(
	unsigned long count,
	uint64_t first)
{
	static char line[256];
	uint64_t seed;
	size_t total;
	size_t cut;
	int second;

	for (seed = first; seed < first + count && violated == 0; seed++) {
		(void)snprintf(line, sizeof(line), "--replay %llu -1 0 0", (unsigned long long)seed);
		replay_line = line;
		total = run_variant(-1, seed, NEVER, 0, seed);
		for (cut = 0; cut <= total && violated == 0; cut++) {
			for (second = 0; second < 3 && violated == 0; second++) {
				(void)snprintf(line, sizeof(line), "--replay %llu %zu %d %llu", (unsigned long long)seed, cut, second,
				    (unsigned long long)(seed * 31U + cut * 3U + (unsigned)second));
				replay_line = line;
				(void)run_variant(-1, seed, cut, second, seed * 31U + cut * 3U + (unsigned)second);
				cuts_total++;
			}
		}
	}
}

/*
 * Runs the named scripts cut at every change; the one of more than one log
 * record, long to run, on its own and cut at every stride-th change.  Each
 * script runs even when one before it failed, so that all that fail are told.
 */
static void
named_run(
	int split_only,
	size_t stride)
{
	static char line[256];
	unsigned long long before;
	size_t total;
	size_t cut;
	unsigned i;
	unsigned seed;
	int second;
	int failed;

	failed = violated;
	for (i = 0; i < SCENARIOS; i++) {
		if ((i == SPLIT_SCENARIO) != (split_only != 0))
			continue;
		violated = 0;
		before = runs_total;
		(void)snprintf(line, sizeof(line), "--replay %s -1 0 0", scenarios[i].name);
		replay_line = line;
		total = run_variant((int)i, 1U, NEVER, 0, 1U);
		for (cut = 0; cut <= total && violated == 0; cut += stride) {
			for (second = 0; second < 3 && violated == 0; second++) {
				for (seed = 0; seed < (split_only != 0 ? 1U : NAMED_SEEDS) && violated == 0; seed++) {
					(void)snprintf(line, sizeof(line), "--replay %s %zu %d %u", scenarios[i].name, cut, second,
					    seed * 97U + (unsigned)cut);
					replay_line = line;
					(void)run_variant((int)i, 1U + seed, cut, second, seed * 97U + cut);
					cuts_total++;
				}
			}
		}
		printf("named %s: %zu changes, %llu runs%s\n", scenarios[i].name, total, runs_total - before,
		    violated != 0 ? " VIOLATION" : "");
		failed |= violated;
	}
	violated = failed;
}

/* Puts one record of a database: the commit used by the named scripts. */
static int
commit_one(
	struct bench *bench,
	unsigned who,
	unsigned store,
	unsigned key,
	int is_long)
{
	struct delta delta;
	int absent;

	if (op_hold(bench, who, &absent) == 0)
		return dead(bench);
	delta_clear(&delta, DELTA_COMMIT);
	delta.change[store][key] = new_id(bench, is_long);
	return op_commit(bench, who, store, &delta);
}

static int
create_one(
	struct bench *bench,
	unsigned who,
	int is_long)
{
	struct delta delta;
	int absent;

	if (op_hold(bench, who, &absent) != 0 || absent == 0)
		return dead(bench);
	delta_clear(&delta, DELTA_REPLACE);
	delta.change[0][0] = new_id(bench, is_long);
	delta.change[1][1] = new_id(bench, 0);
	return op_create(bench, who, &delta);
}

static int
upgrade_one(
	struct bench *bench,
	unsigned who,
	int is_long)
{
	struct delta delta;
	int absent;

	if (op_hold(bench, who, &absent) == 0)
		return dead(bench);
	delta_clear(&delta, DELTA_UPGRADE);
	delta.change[0][3] = new_id(bench, is_long);
	delta.change[0][0] = 0;
	return op_upgrade(bench, who, &delta);
}

static void
arm(
	struct bench *bench,
	unsigned slot,
	char letter,
	char op,
	int placed,
	unsigned count)
{
	bench->disk.directives[slot].letter = letter;
	bench->disk.directives[slot].op = op;
	bench->disk.directives[slot].placed = placed;
	bench->disk.directives[slot].count = count;
}

/* Returns 1 as soon as the program ended. */
#define TRY(call)	do { if ((call) != 0) return 1; } while (0)

/* The indexes of who: site * 2 + name. */
#define A_X	0U
#define B_X	2U
#define C_X	4U

/* A commit whose L failed (yet is there) keeps its V until a later L; other writes go on. */
static int
scenario_failed_log_values(
	struct bench *bench)
{
	TRY(create_one(bench, C_X, 0));
	TRY(drain(bench));
	arm(bench, 0, 'a', 'W', 1, 1);
	TRY(commit_one(bench, C_X, 0, 1, 1));
	TRY(drain(bench));
	TRY(create_one(bench, A_X, 0));
	TRY(drain(bench));
	TRY(commit_one(bench, A_X, 0, 2, 1));
	TRY(drain(bench));
	op_close(bench);
	TRY(drain(bench));
	TRY(commit_one(bench, C_X, 1, 4, 0));
	return drain(bench);
}

/* A deletion whose M removal failed (yet is done): the database is never used again. */
static int
scenario_failed_manifest_remove(
	struct bench *bench)
{
	TRY(create_one(bench, A_X, 1));
	TRY(drain(bench));
	arm(bench, 0, 'b', 'X', 1, 1);
	TRY(op_delete(bench, A_X));
	TRY(commit_one(bench, A_X, 0, 1, 0));
	TRY(create_one(bench, A_X, 0));
	TRY(drain(bench));
	TRY(commit_one(bench, A_X, 0, 2, 0));
	TRY(drain(bench));
	TRY(create_one(bench, B_X, 0));
	TRY(drain(bench));
	arm(bench, 0, 'b', 'X', 0, 1);
	TRY(op_delete(bench, B_X));
	TRY(commit_one(bench, B_X, 0, 1, 0));
	bench->now_ms += 2000U;
	TRY(drain(bench));
	return create_one(bench, B_X, 0) != 0 ? 1 : drain(bench);
}

/* An aborted commit left on the disk must not come onto the version made after it. */
static int
scenario_aborted_log_on_upgrade(
	struct bench *bench)
{
	TRY(create_one(bench, A_X, 0));
	TRY(drain(bench));
	arm(bench, 0, 'a', 'W', 1, 1);
	arm(bench, 1, 'a', 'X', 0, 1);
	TRY(commit_one(bench, A_X, 0, 2, 0));
	TRY(drain(bench));
	TRY(upgrade_one(bench, A_X, 1));
	TRY(drain(bench));
	op_close(bench);
	TRY(drain(bench));
	TRY(commit_one(bench, C_X, 0, 1, 0));
	return drain(bench);
}

/* A commit on a new M seen but not flushed must not come onto the old one a cut brings back. */
static int
scenario_log_on_reverted_manifest(
	struct bench *bench)
{
	TRY(create_one(bench, A_X, 0));
	TRY(drain(bench));
	arm(bench, 0, 'b', 'W', 1, 1);
	arm(bench, 1, 'b', 'W', 0, 100);
	TRY(upgrade_one(bench, A_X, 0));
	TRY(drain(bench));
	boot(bench, 0);
	arm(bench, 0, 'a', 'W', 1, 1);
	TRY(commit_one(bench, A_X, 1, 2, 0));
	return drain(bench);
}

/* No checkpoint while the old M of a failed change of version has to be written again. */
static int
scenario_checkpoint_while_rewriting(
	struct bench *bench)
{
	TRY(create_one(bench, A_X, 0));
	TRY(drain(bench));
	TRY(commit_one(bench, A_X, 0, 1, 1));
	TRY(drain(bench));
	TRY(commit_one(bench, A_X, 1, 2, 0));
	TRY(drain(bench));
	arm(bench, 0, 'b', 'W', 1, 1);
	TRY(upgrade_one(bench, A_X, 0));
	TRY(drain(bench));
	op_checkpoint(bench, A_X);
	TRY(op_run(bench));
	TRY(op_run(bench));
	bench->now_ms += 2000U;
	TRY(drain(bench));
	TRY(commit_one(bench, A_X, 0, 4, 0));
	TRY(drain(bench));
	op_checkpoint(bench, A_X);
	return drain(bench);
}

/* A database being made and the sweep of the same H. */
static int
scenario_creating_and_sweep(
	struct bench *bench)
{
	int absent;

	TRY(create_one(bench, B_X, 0));
	TRY(drain(bench));
	TRY(dead(bench));

	/* A new engine sweeps the H of a.example at its first open, not at b.example's. */
	fresh_engine(bench);
	TRY(create_one(bench, A_X, 1));
	(void)op_hold(bench, B_X, &absent);
	TRY(dead(bench));
	TRY(commit_one(bench, B_X, 0, 2, 0));
	TRY(drain(bench));
	TRY(commit_one(bench, A_X, 0, 1, 0));
	return drain(bench);
}

/* A commit of more than one log record, then a checkpoint. */
static int
scenario_split_log(
	struct bench *bench)
{
	struct delta delta;
	int absent;

	TRY(create_one(bench, A_X, 0));
	TRY(drain(bench));
	if (op_hold(bench, A_X, &absent) == 0)
		return dead(bench);
	delta_clear(&delta, DELTA_COMMIT);
	bench->next_id++;
	delta.bulk = bench->next_id * 2U;
	TRY(op_commit(bench, A_X, 0, &delta));
	TRY(drain(bench));
	op_checkpoint(bench, A_X);
	TRY(drain(bench));
	return commit_one(bench, A_X, 1, 3, 0) != 0 ? 1 : drain(bench);
}

/* The records of the disk, copied to be put back. */
struct image {
	char (*keys)[WB_IDB_NAME_MAX];
	unsigned char **bytes;
	size_t *lengths;
	size_t count;
	size_t capacity;
};

static int
image_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct image *image = context;

	(void)space;
	if (image->count == image->capacity) {
		image->capacity = image->capacity == 0 ? 64U : image->capacity * 2U;
		image->keys = realloc(image->keys, image->capacity * sizeof(*image->keys));
		image->bytes = realloc(image->bytes, image->capacity * sizeof(*image->bytes));
		image->lengths = realloc(image->lengths, image->capacity * sizeof(*image->lengths));
	}
	(void)snprintf(image->keys[image->count], WB_IDB_NAME_MAX, "%s", key);
	image->bytes[image->count] = malloc(length + 1U);
	memcpy(image->bytes[image->count], bytes, length);
	image->lengths[image->count] = length;
	image->count++;
	return 0;
}

static void
image_release(
	struct image *image)
{
	size_t i;

	for (i = 0; i < image->count; i++)
		free(image->bytes[i]);
	free(image->keys);
	free(image->bytes);
	free(image->lengths);
	memset(image, 0, sizeof(*image));
}

static void
image_save(
	struct bench *bench,
	struct image *image)
{
	image_release(image);
	(void)wb_crash_store_foreach(bench->disk.store, BROWSER_STORAGE_INDEXED, image_record, image);
}

static size_t
image_find(
	const struct image *image,
	const char *key)
{
	size_t i;

	for (i = 0; i < image->count; i++) {
		if (strcmp(image->keys[i], key) == 0)
			return i;
	}
	return NEVER;
}

/* Puts the saved records back, and only them. */
static void
image_restore(
	struct bench *bench,
	const struct image *image)
{
	struct image now;
	size_t i;

	memset(&now, 0, sizeof(now));
	image_save(bench, &now);
	for (i = 0; i < now.count; i++)
		wb_crash_store_take(bench->disk.store, BROWSER_STORAGE_INDEXED, now.keys[i]);
	image_release(&now);
	for (i = 0; i < image->count; i++)
		(void)wb_crash_store_put(bench->disk.store, BROWSER_STORAGE_INDEXED, image->keys[i], image->bytes[i], image->lengths[i]);
}

/* How one database came out of an open with a fault. */
enum seen_kind {
	SEEN_STATE,
	SEEN_STOPPED,
	SEEN_FAILED
};

static enum seen_kind
look(
	struct bench *bench,
	unsigned who,
	struct state *seen)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_units name;
	enum wb_idb_result result;
	int present;
	int found;

	memset(seen, 0, sizeof(*seen));
	site = site_of(bench, who, &result);
	database = NULL;
	present = 0;
	if (result == WB_IDB_OK) {
		units_of(&name, database_names[who % NAMES]);
		result = wb_idb_site_database(site, &name, &database, &present);
		wb_units_release(&name);
	}
	if (result == WB_IDB_STOPPED)
		return SEEN_STOPPED;
	if (result != WB_IDB_OK)
		return SEEN_FAILED;
	if (present == 0)
		return SEEN_STATE;
	found = read_state(database, seen);
	wb_idb_site_leave(site, database);
	return found == 0 ? SEEN_STATE : SEEN_FAILED;
}

/* A commit into a healthy database, so that the removes that wait for a flush go. */
static void
flush_commit(
	struct bench *bench,
	unsigned who)
{
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct wb_units name;
	enum wb_idb_result result;
	uint32_t stores[STORES];
	struct delta delta;
	struct job *job;
	int present;

	site = site_of(bench, who, &result);
	if (result != WB_IDB_OK)
		return;
	units_of(&name, database_names[who % NAMES]);
	database = NULL;
	present = 0;
	result = wb_idb_site_database(site, &name, &database, &present);
	wb_units_release(&name);
	if (result != WB_IDB_OK || present == 0)
		return;
	job = job_new(bench, who, DELTA_COMMIT);
	transaction = NULL;
	if (job != NULL && wb_idb_transaction_open(database, 1, &transaction) == WB_IDB_OK) {
		store_ids(&database->manifest, stores);
		delta_clear(&delta, DELTA_COMMIT);
		delta.change[1][8] = new_id(bench, 0);
		if (requests(transaction, stores, &delta) == WB_IDB_OK) {
			wb_idb_transaction_commit(transaction, job_done, job);
			settle(bench);
		} else {
			wb_idb_transaction_abort(transaction);
		}
	}
	if (job != NULL)
		job->used = 0;
	wb_idb_site_leave(site, database);
	settle(bench);
}

/* The fields of a record's name after its kind, when it belongs to one database. */
static int
database_of(
	const char *key,
	struct wb_idb_name *name)
{
	if (wb_idb_name_read(key, name) != 0)
		return 0;
	return name->kind != 'c';
}

/* Restarts the engine over the records as they are, without any cut. */
static void
fresh_engine(
	struct bench *bench)
{
	engine_stop(bench);
	memset(bench->jobs, 0, sizeof(bench->jobs));
	engine_start(bench);
}

/* The fault kinds of the section. */
enum fault_kind {
	FAULT_DAMAGED,
	FAULT_EIO,
	FAULT_NEWER,
	FAULT_GONE_ONCE,
	FAULT_KINDS
};

static const char *const fault_names[FAULT_KINDS] = { "damaged", "eio", "newer", "absent once" };

/*
 * Makes one record faulty and checks that only its own database suffers, that
 * nothing of another is changed or removed, that an open that stops changes
 * nothing, and that all comes back once the fault is gone (when the engine did
 * not give the record up).
 */
static void
fault_one(
	struct bench *bench,
	const struct image *image,
	const struct state *wanted,
	const char *record,
	enum fault_kind kind)
{
	struct image twin_after = { 0 };
	struct image before = { 0 };
	struct image after = { 0 };
	struct wb_idb_name faulted;
	struct wb_idb_name other;
	struct wb_idb_manifest manifest;
	struct wb_buffer bytes;
	size_t at;
	size_t i;
	struct state seen;
	enum seen_kind came;
	char line[256];
	unsigned who;
	unsigned late;
	unsigned healthy;
	unsigned lost_cells;
	unsigned store;
	unsigned key;
	int number_known;
	int hurt;
	int same_h;
	int owner_site;
	size_t changes;
	int l_damaged;
	int hurt_any;
	const char *owner_key;
	const char *owner_name;

	(void)wb_idb_name_read(record, &faulted);
	(void)snprintf(line, sizeof(line), "%s %s", record, fault_names[kind]);
	TRACE("fault %s", line);

	/* What goes without any fault: records nothing names. */
	image_restore(bench, image);
	fresh_engine(bench);
	for (who = 0; who < WHOS; who++)
		(void)look(bench, who, &seen);
	for (who = 0; who < WHOS; who++) {
		if (wanted[who].present != 0)
			flush_commit(bench, who);
	}
	settle(bench);
	image_save(bench, &twin_after);
	image_restore(bench, image);

	/* Whose record it is, from the M of its database. */
	owner_key = NULL;
	owner_name = NULL;
	number_known = faulted.kind != 'c';
	wb_idb_manifest_init(&manifest);
	if (number_known != 0) {
		memset(&other, 0, sizeof(other));
		other = faulted;
		other.kind = 'b';
		other.number = 0;
		other.part = 0;
		{
			char manifest_name[WB_IDB_NAME_MAX];

			wb_idb_name_write(&other, manifest_name);
			at = image_find(image, manifest_name);
		}
		if (at != NEVER && wb_idb_manifest_read(image->bytes[at], image->lengths[at], &manifest) == 0) {
			for (who = 0; who < WHOS; who++) {
				if (manifest.site.length == strlen(site_keys[who / NAMES]) &&
				    memcmp(manifest.site.data, site_keys[who / NAMES], manifest.site.length) == 0 &&
				    manifest.name.length == 1 && manifest.name.data[0] == (uint16_t)database_names[who % NAMES][0]) {
					owner_key = site_keys[who / NAMES];
					owner_name = database_names[who % NAMES];
				}
			}
		}
	} else {
		struct wb_idb_catalogue catalogue;

		wb_idb_catalogue_init(&catalogue);
		at = image_find(image, record);
		if (wb_idb_catalogue_read(image->bytes[at], image->lengths[at], &catalogue) == 0) {
			for (i = 0; i < SITES; i++) {
				if (catalogue.site.length == strlen(site_keys[i]) &&
				    memcmp(catalogue.site.data, site_keys[i], catalogue.site.length) == 0)
					owner_key = site_keys[i];
			}
		}
		wb_idb_catalogue_release(&catalogue);
	}
	wb_idb_manifest_release(&manifest);

	/* The fault. */
	at = image_find(image, record);
	wb_buffer_init(&bytes);
	if (kind == FAULT_NEWER) {
		(void)wb_buffer_append(&bytes, image->bytes[at], image->lengths[at]);
		wb_idb_put_u32(bytes.data + 12, 2);
		(void)wb_idb_record_end(&bytes, 0);
		(void)wb_crash_store_put(bench->disk.store, BROWSER_STORAGE_INDEXED, record, bytes.data, bytes.length);
	} else {
		(void)wb_crash_store_read_fault(bench->disk.store, record,
		    kind == FAULT_DAMAGED ? EINVAL : (kind == FAULT_EIO ? EIO : ENOENT), kind == FAULT_GONE_ONCE ? 1 : 0);
	}
	fresh_engine(bench);
	bench->strict_notes = 0;

	for (late = 0; late < (kind == FAULT_EIO ? 2U : 1U) && violated == 0; late++) {
		if (late != 0) {
			/* The reads are tried again 2, 12 and 42 seconds after the first; give the engine its times. */
			for (i = 0; i < 6U; i++) {
				bench->now_ms += 31000U;
				settle(bench);
			}
		}
		for (who = 0; who < WHOS && violated == 0; who++) {
			same_h = (who / NAMES == 2U) == (faulted.h == UINT64_C(0x22));
			owner_site = owner_key != NULL && strcmp(owner_key, site_keys[who / NAMES]) == 0;
			hurt = 0;
			if (faulted.kind == 'c') {
				if (same_h != 0 && (kind == FAULT_NEWER || (kind == FAULT_EIO && late == 0) || (kind != FAULT_DAMAGED && owner_site == 0)))
					hurt = 1;
				/* A C the engine reads once again after a moment. */
				if (same_h != 0 && kind == FAULT_GONE_ONCE)
					hurt = 1;
			} else {
				hurt = owner_site != 0 && owner_name != NULL && strcmp(owner_name, database_names[who % NAMES]) == 0;
			}
			image_save(bench, &before);
			changes = bench->disk.changes;
			came = look(bench, who, &seen);
			wb_storage_queue_flush(bench->queue);
			if (came == SEEN_STOPPED) {
				stopped_opens++;
				if (bench->disk.changes != changes)
					violation(bench, "stopped open wrote or removed", line);
				image_save(bench, &after);
				for (i = 0; i < before.count; i++) {
					at = image_find(&after, before.keys[i]);
					if (at == NEVER || after.lengths[at] != before.lengths[i] ||
					    memcmp(after.bytes[at], before.bytes[i], before.lengths[i]) != 0)
						break;
				}
				if (i != before.count || after.count != before.count)
					violation(bench, "stopped open wrote", line);
			}
			if (faulted.kind == 'e' && hurt != 0 && came == SEEN_STATE && seen.present != 0) {
				/* Only the one value that lies in the record is unreadable. */
				lost_cells = 0;
				for (store = 0; store < STORES; store++) {
					for (key = 0; key < KEYS; key++) {
						if (seen.cell[store][key] != UNREADABLE)
							continue;
						lost_cells++;
						seen.cell[store][key] = wanted[who].cell[store][key];
					}
				}
				if (lost_cells > 1U || memcmp(&seen, &wanted[who], sizeof(seen)) != 0)
					violation(bench, "fault value", line);
				continue;
			}
			if (hurt == 0 && (came != SEEN_STATE || memcmp(&seen, &wanted[who], sizeof(seen)) != 0))
				violation(bench, "fault reaches another database", line);
		}
	}

	/* Nothing of the record's database (nor any database, for a C) was removed, and nothing was written over another. */
	healthy = 0;
	for (who = 0; who < WHOS; who++) {
		if (wanted[who].present != 0 && (owner_key == NULL || strcmp(owner_key, site_keys[who / NAMES]) != 0))
			healthy = who + 1U;
	}
	if (healthy != 0)
		flush_commit(bench, healthy - 1U);
	settle(bench);
	image_save(bench, &after);
	l_damaged = faulted.kind == 'a' && kind == FAULT_DAMAGED;
	hurt_any = 0;
	for (i = 0; i < image->count && violated == 0; i++) {
		if (image_find(&after, image->keys[i]) != NEVER || image_find(&twin_after, image->keys[i]) == NEVER)
			continue;
		if (database_of(image->keys[i], &other) == 0)
			continue;
		if (faulted.kind != 'c') {
			if (other.h != faulted.h || other.k != faulted.k || other.database != faulted.database)
				hurt_any = 1;
			else if (l_damaged == 0 && faulted.kind != 'e' &&
			    (kind == FAULT_EIO || kind == FAULT_NEWER || faulted.kind == 'b' || faulted.kind == 'd'))
				violation(bench, "a record of the faulted database was removed", line);
		} else {
			hurt_any = 1;
		}
	}
	if (hurt_any != 0)
		violation(bench, "a record of another database was removed", line);

	/* The fault gone: what was not given up comes back whole. */
	wb_crash_store_read_faults_clear(bench->disk.store);
	if (violated == 0 && (kind == FAULT_NEWER || kind == FAULT_GONE_ONCE)) {
		if (kind == FAULT_NEWER) {
			(void)wb_crash_store_put(bench->disk.store, BROWSER_STORAGE_INDEXED, record,
			    image->bytes[image_find(image, record)], image->lengths[image_find(image, record)]);
		}
		bench->now_ms += 2000U;
		fresh_engine(bench);
		for (who = 0; who < WHOS && violated == 0; who++) {
			came = look(bench, who, &seen);
			/* The commit of the check above changed one cell of the healthy database. */
			if (who + 1U == healthy)
				seen.cell[1][8] = wanted[who].cell[1][8];
			if (came != SEEN_STATE || memcmp(&seen, &wanted[who], sizeof(seen)) != 0)
				violation(bench, "not back after the fault", line);
		}
	}
	if (violated == 0 && kind == FAULT_EIO) {
		/* A failure before the record was given up passes: the same engine reads it again. */
		image_restore(bench, image);
		(void)wb_crash_store_read_fault(bench->disk.store, record, EIO, 0);
		fresh_engine(bench);
		for (who = 0; who < WHOS; who++)
			(void)look(bench, who, &seen);
		wb_crash_store_read_faults_clear(bench->disk.store);
		bench->now_ms += 2000U;
		settle(bench);
		for (who = 0; who < WHOS && violated == 0; who++) {
			came = look(bench, who, &seen);
			if (came != SEEN_STATE || memcmp(&seen, &wanted[who], sizeof(seen)) != 0)
				violation(bench, "a passing failure was not forgotten", line);
		}
	}
	bench->strict_notes = 1;
	wb_buffer_release(&bytes);
	image_release(&twin_after);
	image_release(&before);
	image_release(&after);
}

static void
faults_run(
	unsigned long seeds)
{
	static const char letters[] = "cbdae";
	static char line[64];
	struct bench bench;
	struct image image = { 0 };
	struct state wanted[WHOS];
	unsigned long long faulty = 0;
	unsigned long seed;
	unsigned letter;
	unsigned kind;
	unsigned who;
	size_t i;
	size_t found[256];
	size_t count;

	for (seed = 1; seed <= seeds && violated == 0; seed++) {
		(void)snprintf(line, sizeof(line), "--faults %lu", seed);
		replay_line = line;
		trace_count = 0;
		bench_start(&bench, seed * 3U, 0);
		(void)random_steps(&bench, 80);
		(void)drain(&bench);
		op_close(&bench);
		(void)drain(&bench);
		boot(&bench, 1);
		settle(&bench);
		for (who = 0; who < WHOS; who++) {
			if (look(&bench, who, &wanted[who]) != SEEN_STATE)
				violation(&bench, "faults setup", "a database cannot be read");
		}
		settle(&bench);
		engine_stop(&bench);
		engine_start(&bench);
		image_save(&bench, &image);
		for (letter = 0; letters[letter] != '\0' && violated == 0; letter++) {
			count = 0;
			for (i = 0; i < image.count && count < 256U; i++) {
				if (image.keys[i][0] == letters[letter])
					found[count++] = i;
			}
			if (count == 0)
				continue;
			i = found[next_random(&bench.random) % count];
			for (kind = 0; kind < FAULT_KINDS && violated == 0; kind++) {
				fault_one(&bench, &image, wanted, image.keys[i], (enum fault_kind)kind);
				faulty++;
			}
		}
		image_release(&image);
		bench_stop(&bench);
	}
	printf("faults: %llu runs with a fault over %lu scripts, %llu opens stopped%s\n", faulty, seeds, stopped_opens,
	    violated != 0 ? " VIOLATION" : "");
}

/* A long walk without failures or cuts, in sessions, checked against the table as it goes. */
static void
walk_run(
	unsigned long operations)
{
	static char line[64];
	struct bench bench;
	unsigned long done;
	unsigned long session;
	unsigned long in_session;
	unsigned who;
	int absent;

	done = 0;
	for (session = 0; done < operations && violated == 0; session++) {
		(void)snprintf(line, sizeof(line), "--walk %lu", operations);
		replay_line = line;
		trace_count = 0;
		bench_start(&bench, 1000003U + session, 0);
		for (in_session = 0; in_session < 2000U && done < operations && violated == 0; in_session++, done++) {
			(void)random_step(&bench);
			if (in_session % 200U == 199U) {
				(void)drain(&bench);
				op_close(&bench);
				(void)drain(&bench);
				for (who = 0; who < WHOS; who++) {
					if (bench.oracles[who].any == 0)
						(void)op_hold(&bench, who, &absent);
				}
			}
			if (in_session % 700U == 699U) {
				(void)drain(&bench);
				boot(&bench, 0);
			}
		}
		if (violated == 0) {
			(void)drain(&bench);
			boot(&bench, 1);
		}
		bench_stop(&bench);
	}
	walk_operations = done;
	printf("walk: %lu operations in %lu sessions%s\n", done, session, violated != 0 ? " VIOLATION" : "");
}

/* Runs one variant again, saying each operation. */
static void
replay(
	const char *what,
	long cut,
	int second,
	uint64_t cut_seed)
{
	static char line[256];
	int scenario;
	unsigned i;
	uint64_t seed;
	uint64_t scenario_seed;

	scenario = -1;
	for (i = 0; i < SCENARIOS; i++) {
		if (strcmp(what, scenarios[i].name) == 0)
			scenario = (int)i;
	}
	seed = scenario < 0 ? strtoull(what, NULL, 10) : 0;
	/* A named script's seed follows its cut seed. */
	scenario_seed = scenario < 0 || cut < 0 ? 1U : 1U + (cut_seed - (uint64_t)cut) / 97U;
	(void)snprintf(line, sizeof(line), "--replay %s %ld %d %llu", what, cut, second, (unsigned long long)cut_seed);
	replay_line = line;
	verbose = 1;
	(void)run_variant(scenario, scenario < 0 ? seed : scenario_seed, cut < 0 ? NEVER : (size_t)cut, second,
	    cut < 0 && scenario < 0 ? seed : (cut < 0 ? 1U : cut_seed));
	for (i = trace_count > TRACE_LINES ? trace_count - TRACE_LINES : 0U; i < trace_count; i++)
		printf("  op %s\n", trace[i % TRACE_LINES]);
}

int
main(
	int argc,
	char **argv)
{
	unsigned long scripts = 0;
	unsigned long faults = 0;
	unsigned long walk = 0;
	uint64_t first = 1;
	int named = 0;
	unsigned long split = 0;
	int i;

	if (browser_threads_set(browser_threads_posix()) != 0) {
		printf("FAIL setup: threads\n");
		return 1;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	program_name = argv[0];
	setup_keys();

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--replay") == 0 && i + 4 < argc) {
			replay(argv[i + 1], strtol(argv[i + 2], NULL, 10), atoi(argv[i + 3]), strtoull(argv[i + 4], NULL, 10));
			i += 4;
		} else if (strcmp(argv[i], "--named") == 0) {
			named = 1;
		} else if (strcmp(argv[i], "--split") == 0 && i + 1 < argc) {
			split = strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--scripts") == 0 && i + 1 < argc) {
			scripts = strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--first") == 0 && i + 1 < argc) {
			first = strtoull(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--faults") == 0 && i + 1 < argc) {
			faults = strtoul(argv[++i], NULL, 10);
		} else if (strcmp(argv[i], "--walk") == 0 && i + 1 < argc) {
			walk = strtoul(argv[++i], NULL, 10);
		} else {
			printf("FAIL usage\n");
			return 2;
		}
	}

	if (named != 0)
		named_run(0, 1);
	if (split != 0)
		named_run(1, split);
	if (faults != 0)
		faults_run(faults);
	if (walk != 0)
		walk_run(walk);
	if (scripts != 0)
		scripts_run(scripts, first);

	printf("runs=%llu cuts=%llu databases checked=%llu\n", runs_total, cuts_total, opens_checked);
	if (scripts != 0)
		printf("scripts %llu..%llu: %s\n", (unsigned long long)first, (unsigned long long)(first + scripts - 1U),
		    violated != 0 ? "violation" : "no violation");
	printf("%s\n", violated == 0 ? "PASS" : "FAIL");
	return violated == 0 ? 0 : 1;
}

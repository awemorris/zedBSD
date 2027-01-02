/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test suite for userland/desktop/libonline/db.[ch].
 *
 * Scenarios are invoked by name from tests/online-db-host-test.sh:
 *   basic          - puts, deletes, iteration, limits, reopen, reader refresh
 *   limit1m        - 1,000,000 entry ceiling and 1,000,001 rejection (ENOSPC)
 *   trunc          - 200-commit file truncated at every byte length in [lo, hi]
 *   flip           - 1-byte flip at every byte offset plus .bad- pruning
 *   blocks         - 512B and 4096B block corruptions of the final frame
 *   foreign_header - foreign-nonce frame rejection and header copy corruption
 *   version        - newer format version rejection (ENOTSUP) without modifying files
 *   edge_fixes     - multi-frame tail damage, backwards clock .bad- keep, compaction CRC, two writers, zero32, reader refresh
 *   file_max       - exact OL_DB_FILE_MAX, +1 overflow, and over-limit compaction rejection
 *   oom            - allocator failure at every allocation number (wrapped malloc/calloc/realloc/strdup)
 *   concurrent     - 10-second multi-process writer and reader across compactions
 *   tsan           - 4-thread concurrent access on shared writer and reader handles
 *   perf           - 100,000-entry throughput and reopen latency measurements
 *   churn          - ten rounds of 50,000 puts, deletion of half and 50,000 more puts,
 *                    checked against a model on the writer, a refreshing reader and a
 *                    freshly opened one
 *   compact_kill   - SIGKILL at every compaction stage (test-hook build)
 *   faults         - injected ENOSPC/EIO on pwrite, fsync and ftruncate (test-hook build)
 */

#include "userland/desktop/libonline/db.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The size of the churn scenario, and the byte counts its keys take in an index. */
#define CHURN_ROUNDS		10U
#define CHURN_BATCH		50000U
#define CHURN_KEYS		(2U * CHURN_ROUNDS * CHURN_BATCH)
#define CHURN_LETTERS		26U
#define CHURN_KEY_EXTRA		3U
#define CHURN_PACK_FLOOR	65536U

/*
 * Shared state passed to worker threads in the multi-thread concurrency scenario.
 */
struct tsan_ctx {
	struct ol_db *db;
	struct ol_db *writer_db;
	pthread_mutex_t stop_lock;
	int stop;
	int failed;
	int mode;
};

/*
 * Context passed to a thread waiting on a watcher while its handle breaks.
 */
struct broken_watch_ctx {
	struct ol_db_watch *watch;
	int64_t timeout_ms;
	int wait_result;
	uint64_t done_ms;
};

/*
 * What the churn scenario believes the table holds.
 *
 * Numbered keys are never reused, so one flag per number says whether the key
 * is live; each one-letter key remembers the round that last put it.  used and
 * waste count the key bytes the writer's index should hold, from the rule that
 * each key takes two bytes of length, its bytes and a NUL.
 */
struct churn_model {
	unsigned char *alive;
	unsigned next;
	int letters[CHURN_LETTERS];
	size_t used;
	size_t waste;
	unsigned packs;
	unsigned refusals;	/* packs refused so far */
	unsigned first_round;	/* the round of the first pack */
	int denied;		/* the next pack due is to be refused */
};

/*
 * Fault-injection state used only in the test-hook build.
 *
 * Accessed only on the single thread of the compact_kill and faults scenarios.
 */
#ifdef OL_DB_TEST_HOOKS
static int hook_kill_stage;
static int hook_pwrite_fail_at;
static int hook_pwrite_partial;
static int hook_pwrite_errno;
static int hook_pwrite_calls;
static int hook_fsync_fail_at;
static int hook_fsync_errno;
static int hook_fsync_calls;
static int hook_fsync_noop;
static int hook_ftruncate_fail;
static int hook_rename_calls;
#endif

#ifdef OL_DB_TEST_PACK_HOOK
/*
 * The packs the database has asked to make: how many, the key bytes the last
 * one saw, and whether the next is to be refused for lack of memory.  Only the
 * single-threaded churn scenario touches these.
 */
static unsigned churn_pack_calls;
static size_t churn_pack_used;
static size_t churn_pack_waste;
static int churn_pack_deny;
#endif

#ifdef OL_DB_WRAP_ALLOC
/* Allocator-wrap controls used only in the OOM sweep build. */
static long wrap_alloc_armed;
static long wrap_alloc_count;
static long wrap_alloc_fail_at;
#endif

static uint64_t now_ms(void);
static uint32_t next_rand(uint32_t *state);
static uint32_t ref_crc32_update(uint32_t crc, const unsigned char *data, size_t length);
static uint32_t ref_frame_crc(const unsigned char nonce[8], const unsigned char hdr[24], const unsigned char *payload, size_t payload_len);
static uint32_t read_le32(const unsigned char *bytes);
static int verify_crc32_compat(const char *dir);
static void *broken_watch_waiter(void *arg);
static int verify_watch_wait_broken_fstat(const char *dir);
static int read_entire_file(const char *path, unsigned char **data_out, size_t *size_out);
static int write_entire_file(const char *path, const unsigned char *data, size_t size);
static int count_bad_files(const char *dir_path, const char *base_name);
static int scenario_basic(const char *dir);
static int scenario_limit1m(const char *dir);
static int scenario_trunc(const char *dir, size_t lo, size_t hi);
static int scenario_flip(const char *dir);
static int scenario_blocks(const char *dir);
static int scenario_foreign_header(const char *dir);
static int scenario_version(const char *dir);
static int scenario_edge_fixes(const char *dir);
static int verify_reader_refuses_garbage(const char *dir);
static int scenario_file_max(const char *dir);
static int scenario_concurrent(const char *dir);
static void *tsan_reader_worker(void *arg);
static void *tsan_refresh_worker(void *arg);
static void *tsan_writer_worker(void *arg);
static int scenario_tsan(const char *dir);
static int scenario_perf(const char *dir);
static size_t churn_key(unsigned number, char *key);
static int churn_put_new(struct churn_model *model, struct ol_batch *batch, unsigned count);
static int churn_put_letters(struct churn_model *model, struct ol_batch *batch, unsigned round);
static int churn_delete_half(struct churn_model *model, struct ol_batch *batch);
static int churn_commit(struct churn_model *model, struct ol_db *writer, struct ol_db *reader, struct ol_batch *batch);
static int churn_verify(struct ol_db *db, const struct churn_model *model);
static int churn_verify_one(struct ol_db *db, const char *after, char *key, size_t room, const char *expected, const char *value);
static int scenario_churn(const char *dir);
#ifdef OL_DB_TEST_PACK_HOOK
int ol_db_test_pack(size_t used, size_t waste);
#endif
#ifdef OL_DB_TEST_HOOKS
extern uint32_t ol_db_test_crc32_update(uint32_t crc, const unsigned char *data, size_t length);
static int copy_file(const char *src, const char *dst);
static void hooks_reset(void);
static int verify_crc32_unit(void);
static int verify_watch_wait_broken_hooks(const char *dir);
static int scenario_compact_kill(const char *dir);
static int scenario_faults(const char *dir);
#endif
#ifdef OL_DB_WRAP_ALLOC
extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern char *__real_strdup(const char *s);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
char *__wrap_strdup(const char *s);
static int wrap_should_fail(void);
static void oom_fill_val(unsigned char *buf, int ver, size_t len);
static int oom_check_model(struct ol_db *db, const int lens[12], const int vers[12], unsigned char *scratch);
static int scenario_oom(const char *dir);
#endif

#ifdef OL_DB_TEST_HOOKS

/*
 * Fault-injecting replacement for pwrite used by the test-hook build.
 */
ssize_t
ol_db_test_pwrite(
	int fd,
	const void *buf,
	size_t count,
	off_t offset)
{
	ssize_t part;

	hook_pwrite_calls++;
	if (hook_pwrite_fail_at > 0 && hook_pwrite_calls == hook_pwrite_fail_at) {
		if (hook_pwrite_partial != 0 && count > 1U) {
			part = pwrite(fd, buf, count / 2U, offset);
			if (part > 0) {
				hook_pwrite_fail_at = hook_pwrite_calls + 1;
				hook_pwrite_partial = 0;
				return part;
			}
		}
		errno = hook_pwrite_errno;
		return -1;
	}
	return pwrite(fd, buf, count, offset);
}

/*
 * Fault-injecting replacement for fsync used by the test-hook build.
 */
int
ol_db_test_fsync(
	int fd)
{
	hook_fsync_calls++;
	if (hook_fsync_fail_at > 0 && hook_fsync_calls == hook_fsync_fail_at) {
		errno = hook_fsync_errno;
		return -1;
	}
	if (hook_fsync_noop != 0)
		return 0;
	return fsync(fd);
}

/*
 * Fault-injecting replacement for ftruncate used by the test-hook build.
 */
int
ol_db_test_ftruncate(
	int fd,
	off_t length)
{
	if (hook_ftruncate_fail != 0) {
		errno = EIO;
		return -1;
	}
	return ftruncate(fd, length);
}

/*
 * Counting replacement for rename used by the test-hook build.
 */
int
ol_db_test_rename(
	const char *old_path,
	const char *new_path)
{
	hook_rename_calls++;
	return rename(old_path, new_path);
}

/*
 * Stops the child process with SIGKILL when the target compaction stage arrives.
 */
void
ol_db_test_compact_stage(
	int stage)
{
	if (hook_kill_stage > 0 && stage == hook_kill_stage)
		(void)kill(getpid(), SIGKILL);
}

#endif

#ifdef OL_DB_WRAP_ALLOC

/*
 * Wrapped malloc injecting ENOMEM at wrap_alloc_fail_at when armed.
 */
void *
__wrap_malloc(
	size_t size)
{
	if (wrap_should_fail() != 0) {
		errno = ENOMEM;
		return NULL;
	}
	return __real_malloc(size);
}

/*
 * Wrapped calloc injecting ENOMEM at wrap_alloc_fail_at when armed.
 */
void *
__wrap_calloc(
	size_t nmemb,
	size_t size)
{
	if (wrap_should_fail() != 0) {
		errno = ENOMEM;
		return NULL;
	}
	return __real_calloc(nmemb, size);
}

/*
 * Wrapped realloc injecting ENOMEM at wrap_alloc_fail_at when armed.
 */
void *
__wrap_realloc(
	void *ptr,
	size_t size)
{
	if (wrap_should_fail() != 0) {
		errno = ENOMEM;
		return NULL;
	}
	return __real_realloc(ptr, size);
}

/*
 * Wrapped strdup injecting ENOMEM at wrap_alloc_fail_at when armed.
 */
char *
__wrap_strdup(
	const char *s)
{
	if (wrap_should_fail() != 0) {
		errno = ENOMEM;
		return NULL;
	}
	return __real_strdup(s);
}

#endif

/*
 * Dispatches one named database test scenario.
 */
int
main(
	int argc,
	char **argv)
{
	const char *name;
	const char *dir;
	size_t lo;
	size_t hi;
	int cmp;
	int result;

	/* Requires at least the scenario name and working directory. */
	if (argc < 3) {
		fprintf(stderr, "usage: %s <scenario> <dir> [args...]\n", argv[0]);
		return 2;
	}
	name = argv[1];
	dir = argv[2];
	result = 2;

	/* Dispatches the requested scenario. */
	cmp = strcmp(name, "basic");
	if (cmp == 0) {
		result = scenario_basic(dir);
		return result;
	}
	cmp = strcmp(name, "limit1m");
	if (cmp == 0) {
		result = scenario_limit1m(dir);
		return result;
	}
	cmp = strcmp(name, "trunc");
	if (cmp == 0) {
		lo = 0U;
		hi = 999999U;
		if (argc >= 5) {
			lo = (size_t)strtoul(argv[3], NULL, 10);
			hi = (size_t)strtoul(argv[4], NULL, 10);
		}
		result = scenario_trunc(dir, lo, hi);
		return result;
	}
	cmp = strcmp(name, "flip");
	if (cmp == 0) {
		result = scenario_flip(dir);
		return result;
	}
	cmp = strcmp(name, "blocks");
	if (cmp == 0) {
		result = scenario_blocks(dir);
		return result;
	}
	cmp = strcmp(name, "foreign_header");
	if (cmp == 0) {
		result = scenario_foreign_header(dir);
		return result;
	}
	cmp = strcmp(name, "version");
	if (cmp == 0) {
		result = scenario_version(dir);
		return result;
	}
	cmp = strcmp(name, "edge_fixes");
	if (cmp == 0) {
		result = scenario_edge_fixes(dir);
		return result;
	}
	cmp = strcmp(name, "file_max");
	if (cmp == 0) {
		result = scenario_file_max(dir);
		return result;
	}
	cmp = strcmp(name, "concurrent");
	if (cmp == 0) {
		result = scenario_concurrent(dir);
		return result;
	}
	cmp = strcmp(name, "tsan");
	if (cmp == 0) {
		result = scenario_tsan(dir);
		return result;
	}
	cmp = strcmp(name, "perf");
	if (cmp == 0) {
		result = scenario_perf(dir);
		return result;
	}
	cmp = strcmp(name, "churn");
	if (cmp == 0) {
		result = scenario_churn(dir);
		return result;
	}
#ifdef OL_DB_TEST_HOOKS
	cmp = strcmp(name, "compact_kill");
	if (cmp == 0) {
		result = scenario_compact_kill(dir);
		return result;
	}
	cmp = strcmp(name, "faults");
	if (cmp == 0) {
		result = scenario_faults(dir);
		return result;
	}
#endif
#ifdef OL_DB_WRAP_ALLOC
	cmp = strcmp(name, "oom");
	if (cmp == 0) {
		result = scenario_oom(dir);
		return result;
	}
#endif

	fprintf(stderr, "unknown scenario: %s\n", name);
	return result;
}

/* Returns monotonic time in milliseconds. */
static uint64_t
now_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* Advances a deterministic 32-bit xorshift PRNG for reproducible corruption tests. */
static uint32_t
next_rand(
	uint32_t *state)
{
	uint32_t x;

	x = *state;
	x ^= x << 13U;
	x ^= x >> 17U;
	x ^= x << 5U;
	*state = x;
	return x;
}

/* Reference bit-by-bit IEEE CRC-32 accumulator copied from the original implementation. */
static uint32_t
ref_crc32_update(
	uint32_t crc,
	const unsigned char *data,
	size_t length)
{
	size_t i;
	unsigned bit;

	/* Folds each byte one bit at a time with the reflected IEEE polynomial. */
	for (i = 0U; i < length; i++) {
		crc ^= (uint32_t)data[i];
		for (bit = 0U; bit < 8U; bit++) {
			if ((crc & 1U) != 0U)
				crc = (crc >> 1U) ^ 0xedb88320U;
			else
				crc >>= 1U;
		}
	}

	/* Returns the updated un-finalized reference CRC-32 state. */
	return crc;
}

/* Reference frame CRC-32 matching the on-disk nonce + length + serial + payload layout. */
static uint32_t
ref_frame_crc(
	const unsigned char nonce[8],
	const unsigned char hdr[24],
	const unsigned char *payload,
	size_t payload_len)
{
	uint32_t crc;

	/* Folds nonce, payload length and serial bytes, then optional payload bytes. */
	crc = 0xffffffffU;
	crc = ref_crc32_update(crc, nonce, 8U);
	crc = ref_crc32_update(crc, hdr + 4U, 12U);
	if (payload_len > 0U)
		crc = ref_crc32_update(crc, payload, payload_len);

	/* Returns the finalized IEEE CRC-32 value. */
	return crc ^ 0xffffffffU;
}

/* Decodes a little-endian 32-bit unsigned integer from four bytes. */
static uint32_t
read_le32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* Combines four bytes in little-endian order. */
	value = (uint32_t)bytes[0];
	value |= (uint32_t)bytes[1] << 8U;
	value |= (uint32_t)bytes[2] << 16U;
	value |= (uint32_t)bytes[3] << 24U;

	/* Returns the decoded 32-bit unsigned value. */
	return value;
}

/* Verifies pre-existing bit-by-bit database files open identically and new frames match reference CRC-32. */
static int
verify_crc32_compat(
	const char *dir)
{
	/* Exact 159-byte database written by the bit-by-bit CRC-32 implementation. */
	static const unsigned char legacy_db[159] = {
		0x4fU, 0x4cU, 0x44U, 0x42U, 0x30U, 0x30U, 0x30U, 0x31U, 0x48U, 0xaaU, 0xcbU, 0x9eU,
		0x3fU, 0xaeU, 0x43U, 0x24U, 0x4fU, 0x4cU, 0x44U, 0x42U, 0x30U, 0x30U, 0x30U, 0x31U,
		0x48U, 0xaaU, 0xcbU, 0x9eU, 0x3fU, 0xaeU, 0x43U, 0x24U, 0x4fU, 0x46U, 0x52U, 0x4dU,
		0x67U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
		0xc6U, 0xe0U, 0xabU, 0x25U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U, 0x00U, 0x05U, 0x00U,
		0x09U, 0x00U, 0x00U, 0x00U, 0x63U, 0x68U, 0x65U, 0x63U, 0x6bU, 0x31U, 0x32U, 0x33U,
		0x34U, 0x35U, 0x36U, 0x37U, 0x38U, 0x39U, 0x01U, 0x00U, 0x05U, 0x00U, 0x00U, 0x00U,
		0x00U, 0x00U, 0x65U, 0x6dU, 0x70U, 0x74U, 0x79U, 0x01U, 0x00U, 0x09U, 0x00U, 0x04U,
		0x00U, 0x00U, 0x00U, 0x74U, 0x6fU, 0x5fU, 0x64U, 0x65U, 0x6cU, 0x65U, 0x74U, 0x65U,
		0x67U, 0x6fU, 0x6eU, 0x65U, 0x01U, 0x00U, 0x0eU, 0x00U, 0x19U, 0x00U, 0x00U, 0x00U,
		0x75U, 0x74U, 0x66U, 0x38U, 0x2fU, 0xe6U, 0x97U, 0xa5U, 0xe6U, 0x9cU, 0xacU, 0xe8U,
		0xaaU, 0x9eU, 0x6fU, 0x6bU, 0x2dU, 0x76U, 0x61U, 0x6cU, 0x75U, 0x65U, 0x2dU, 0x30U,
		0x31U, 0x32U, 0x33U, 0x34U, 0x35U, 0x36U, 0x37U, 0x38U, 0x39U, 0x61U, 0x62U, 0x63U,
		0x64U, 0x65U, 0x66U
	};
	char sub[512];
	char path[1024];
	char key[32];
	unsigned char *raw;
	unsigned char *big_val;
	size_t raw_size;
	size_t pos;
	size_t len;
	size_t vlen;
	size_t entry_count;
	uint32_t rng;
	uint32_t plen;
	uint32_t stored_crc;
	uint32_t expected_crc;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	unsigned damaged;
	int cmp;
	int error;

	/* Writes the bit-by-bit generated file and opens it in both read-only and writer modes. */
	(void)snprintf(sub, sizeof(sub), "%s/crc_compat", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/legacy.db", sub);
	error = write_entire_file(path, legacy_db, sizeof(legacy_db));
	if (error != 0)
		return 1;

	/* Verifies read-only open recovers the exact four entries without damage. */
	db = NULL;
	damaged = 99U;
	error = ol_db_open(path, 0U, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 0U) {
		fprintf(stderr, "crc_compat: reader open err=%d dm=%u\n", error, damaged);
		ol_db_close(db);
		return 1;
	}
	entry_count = ol_db_count(db, NULL);
	if (entry_count != 4U) {
		fprintf(stderr, "crc_compat: expected 4 entries got %zu\n", entry_count);
		ol_db_close(db);
		return 1;
	}

	/* Verifies each key and value stored in the pre-existing file. */
	got = NULL;
	vlen = 0U;
	error = ol_db_get(db, "check", &got, &vlen);
	if (error != 0 || vlen != 9U) {
		free(got);
		ol_db_close(db);
		return 1;
	}
	cmp = strcmp((char *)got, "123456789");
	free(got);
	if (cmp != 0) {
		ol_db_close(db);
		return 1;
	}

	/* Verifies the zero-length value entry. */
	got = NULL;
	vlen = 99U;
	error = ol_db_get(db, "empty", &got, &vlen);
	if (error != 0 || vlen != 0U || ((char *)got)[0] != '\0') {
		free(got);
		ol_db_close(db);
		return 1;
	}
	free(got);

	/* Verifies the UTF-8 key and its 25-byte value. */
	got = NULL;
	vlen = 0U;
	error = ol_db_get(db, "utf8/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", &got, &vlen);
	if (error != 0 || vlen != 25U) {
		free(got);
		ol_db_close(db);
		return 1;
	}
	cmp = strcmp((char *)got, "ok-value-0123456789abcdef");
	free(got);
	if (cmp != 0) {
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Verifies writer open also accepts the pre-existing file cleanly. */
	db = NULL;
	damaged = 99U;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 0U) {
		fprintf(stderr, "crc_compat: writer open err=%d dm=%u\n", error, damaged);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Writes frames of varying lengths (0..64 plus 1 MiB) and checks every on-disk CRC against bit-by-bit. */
	(void)snprintf(path, sizeof(path), "%s/new.db", sub);
	db = NULL;
	damaged = 0U;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;

	big_val = malloc(1024U * 1024U);
	if (big_val == NULL) {
		ol_db_close(db);
		return 1;
	}
	rng = 0x51a7f3c9U;
	for (len = 0U; len < 1024U * 1024U; len++)
		big_val[len] = (unsigned char)(next_rand(&rng) & 0xffU);

	/* Commits values of length 0..16 plus a full 1 MiB value. */
	for (len = 0U; len <= 16U; len++) {
		(void)snprintf(key, sizeof(key), "v/%02zu", len);
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, key, big_val, len);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			free(big_val);
			ol_db_close(db);
			return 1;
		}
	}
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "v/1mib", big_val, 1024U * 1024U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	free(big_val);
	ol_db_close(db);
	if (error != 0)
		return 1;

	/* Reads the raw database bytes and verifies every frame CRC with the bit-by-bit reference. */
	raw = NULL;
	raw_size = 0U;
	error = read_entire_file(path, &raw, &raw_size);
	if (error != 0 || raw_size <= 32U) {
		free(raw);
		return 1;
	}
	pos = 32U;
	while (pos < raw_size) {
		if (raw_size - pos < 24U) {
			free(raw);
			return 1;
		}
		plen = read_le32(raw + pos + 4U);
		stored_crc = read_le32(raw + pos + 16U);
		if ((size_t)plen > raw_size - pos - 24U) {
			free(raw);
			return 1;
		}
		expected_crc = ref_frame_crc(raw + 8U, raw + pos, raw + pos + 24U, (size_t)plen);
		if (stored_crc != expected_crc) {
			fprintf(stderr, "crc_compat: frame at %zu stored=0x%08x ref=0x%08x\n",
				pos, stored_crc, expected_crc);
			free(raw);
			return 1;
		}
		pos += 24U + (size_t)plen;
	}
	free(raw);

	/* Succeeded: pre-existing file opened cleanly and every frame CRC matched reference bit-by-bit. */
	return 0;
}

/* Waits on a watcher with the configured timeout and records its result and finish timestamp. */
static void *
broken_watch_waiter(
	void *arg)
{
	struct broken_watch_ctx *ctx;

	/* Blocks until the watcher becomes ready, stops, breaks, or times out. */
	ctx = arg;
	ctx->wait_result = ol_db_watch_wait(ctx->watch, ctx->timeout_ms);
	ctx->done_ms = now_ms();

	/* Returns NULL when the wait finishes. */
	return NULL;
}

/* Verifies ol_db_watch_wait returns EIO immediately and wakes blocked waiters when fstat breaks a handle. */
static int
verify_watch_wait_broken_fstat(
	const char *dir)
{
	char sub[512];
	char path[1024];
	struct ol_db *w1;
	struct ol_db *w2;
	struct ol_db_watch *watch;
	struct ol_db_changes ch;
	struct ol_batch *batch;
	struct broken_watch_ctx ctx;
	struct timespec nap;
	pthread_t waiter;
	uint64_t t0;
	unsigned damaged;
	int wait_res;
	int error;

	/* Creates a fresh directory and opens two writer handles on the same database file. */
	(void)snprintf(sub, sizeof(sub), "%s/watch_broken_fstat", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub);
	w1 = NULL;
	w2 = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &w1, &damaged);
	if (error != 0)
		return 1;
	error = ol_db_open(path, OL_DB_WRITE, &w2, &damaged);
	if (error != 0) {
		ol_db_close(w1);
		return 1;
	}

	/* Opens a watcher on the second writer and drains its initial full-scan take. */
	watch = NULL;
	error = ol_db_watch_open(w2, &watch);
	if (error != 0) {
		ol_db_close(w2);
		ol_db_close(w1);
		return 1;
	}
	(void)ol_db_watch_take(watch, &ch);
	ol_db_changes_clear(&ch);

	/* Launches a thread blocked in an unbounded wait on w2's watcher. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.watch = watch;
	ctx.timeout_ms = -1;
	error = pthread_create(&waiter, NULL, broken_watch_waiter, &ctx);
	if (error != 0) {
		ol_db_watch_close(watch);
		ol_db_close(w2);
		ol_db_close(w1);
		return 1;
	}

	/* Lets the waiter enter pthread_cond_wait before breaking w2 via fstat size mismatch. */
	nap.tv_sec = 0;
	nap.tv_nsec = 30000000L;
	(void)nanosleep(&nap, NULL);

	/* Advances the file size through w1 so w2's commit detects mismatch and marks itself broken. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k/w1", "one", 3U);
	error = ol_db_commit(w1, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_watch_stop(watch);
		(void)pthread_join(waiter, NULL);
		ol_db_watch_close(watch);
		ol_db_close(w2);
		ol_db_close(w1);
		return 1;
	}

	/* Commits on w2, expecting EIO and an immediate EIO wakeup on the blocked waiter. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k/w2", "two", 3U);
	t0 = now_ms();
	error = ol_db_commit(w2, batch);
	ol_batch_free(batch);
	if (error != EIO) {
		ol_db_watch_stop(watch);
		(void)pthread_join(waiter, NULL);
		ol_db_watch_close(watch);
		ol_db_close(w2);
		ol_db_close(w1);
		return 1;
	}

	/* Joins the waiter and confirms it woke promptly with EIO. */
	(void)pthread_join(waiter, NULL);
	if (ctx.wait_result != EIO || ctx.done_ms - t0 > 200ULL) {
		fprintf(stderr, "watch_broken_fstat: waiter got %d dt=%llu expected EIO\n",
			ctx.wait_result, (unsigned long long)(ctx.done_ms - t0));
		ol_db_watch_close(watch);
		ol_db_close(w2);
		ol_db_close(w1);
		return 1;
	}

	/* Verifies subsequent immediate, bounded and unbounded waits all return EIO right away. */
	wait_res = ol_db_watch_wait(watch, 0);
	if (wait_res != EIO) {
		fprintf(stderr, "watch_broken_fstat: wait(0) got %d expected EIO\n", wait_res);
		ol_db_watch_close(watch);
		ol_db_close(w2);
		ol_db_close(w1);
		return 1;
	}
	wait_res = ol_db_watch_wait(watch, 1000);
	if (wait_res != EIO) {
		fprintf(stderr, "watch_broken_fstat: wait(1000) got %d expected EIO\n", wait_res);
		ol_db_watch_close(watch);
		ol_db_close(w2);
		ol_db_close(w1);
		return 1;
	}
	wait_res = ol_db_watch_wait(watch, -1);
	if (wait_res != EIO) {
		fprintf(stderr, "watch_broken_fstat: wait(-1) got %d expected EIO\n", wait_res);
		ol_db_watch_close(watch);
		ol_db_close(w2);
		ol_db_close(w1);
		return 1;
	}

	/* Verifies explicit ol_db_watch_stop takes precedence and returns ECANCELED. */
	ol_db_watch_stop(watch);
	wait_res = ol_db_watch_wait(watch, -1);
	ol_db_watch_close(watch);
	ol_db_close(w2);
	ol_db_close(w1);
	if (wait_res != ECANCELED) {
		fprintf(stderr, "watch_broken_fstat: wait after stop got %d expected ECANCELED\n", wait_res);
		return 1;
	}

	/* Succeeded: broken writer handle woke blocked watcher and reported EIO immediately. */
	return 0;
}

/* Reads an entire file into a malloc'd buffer. */
static int
read_entire_file(
	const char *path,
	unsigned char **data_out,
	size_t *size_out)
{
	struct stat st;
	unsigned char *buf;
	size_t total;
	size_t done;
	ssize_t got;
	int fd;

	*data_out = NULL;
	*size_out = 0U;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	if (fstat(fd, &st) != 0) {
		(void)close(fd);
		return errno;
	}
	total = (size_t)st.st_size;
	buf = malloc(total > 0U ? total : 1U);
	if (buf == NULL) {
		(void)close(fd);
		return ENOMEM;
	}
	done = 0U;
	while (done < total) {
		got = read(fd, buf + done, total - done);
		if (got <= 0) {
			free(buf);
			(void)close(fd);
			return EIO;
		}
		done += (size_t)got;
	}
	(void)close(fd);
	*data_out = buf;
	*size_out = total;
	return 0;
}

/* Writes an entire buffer to a file, truncating any existing contents. */
static int
write_entire_file(
	const char *path,
	const unsigned char *data,
	size_t size)
{
	size_t done;
	ssize_t put;
	int fd;

	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return errno;
	done = 0U;
	while (done < size) {
		put = write(fd, data + done, size - done);
		if (put <= 0) {
			(void)close(fd);
			return EIO;
		}
		done += (size_t)put;
	}
	(void)close(fd);
	return 0;
}

/* Counts files matching "<base_name>.bad-*" in dir_path. */
static int
count_bad_files(
	const char *dir_path,
	const char *base_name)
{
	DIR *d;
	struct dirent *e;
	char prefix[256];
	size_t plen;
	int count;

	(void)snprintf(prefix, sizeof(prefix), "%s.bad-", base_name);
	plen = strlen(prefix);
	d = opendir(dir_path);
	if (d == NULL)
		return -1;
	count = 0;
	for (;;) {
		e = readdir(d);
		if (e == NULL)
			break;
		if (strncmp(e->d_name, prefix, plen) == 0)
			count++;
	}
	(void)closedir(d);
	return count;
}

#ifdef OL_DB_TEST_HOOKS
/* Copies a file byte-for-byte to a destination path. */
static int
copy_file(
	const char *src,
	const char *dst)
{
	unsigned char *buf;
	size_t size;
	int error;

	error = read_entire_file(src, &buf, &size);
	if (error != 0)
		return error;
	error = write_entire_file(dst, buf, size);
	free(buf);
	return error;
}
#endif

/* Tests puts, deletes, iteration, limits, reopen, reader refresh and directory rename. */
static int
scenario_basic(
	const char *dir)
{
	char sub_a[512];
	char sub_b[512];
	char path[1024];
	char key_buf[600];
	char big_key[514];
	unsigned char *big_val;
	struct ol_db *db;
	struct ol_db *reader;
	struct ol_batch *batch;
	void *val;
	size_t vlen;
	unsigned damaged;
	unsigned changed;
	size_t count;
	uint64_t serial;
	int i;
	int error;

	/* Sets up a subdirectory that can be renamed to test reader ENOENT handling. */
	(void)snprintf(sub_a, sizeof(sub_a), "%s/dir_a", dir);
	(void)snprintf(sub_b, sizeof(sub_b), "%s/dir_b", dir);
	(void)mkdir(sub_a, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub_a);

	/* Opens a brand new database in writer mode. */
	db = NULL;
	damaged = 99U;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || db == NULL || damaged != 0U) {
		fprintf(stderr, "basic: open new failed err=%d damaged=%u\n", error, damaged);
		return 1;
	}
	if (ol_db_serial(db) != 0U || ol_db_count(db, NULL) != 0U) {
		fprintf(stderr, "basic: new db not empty\n");
		ol_db_close(db);
		return 1;
	}

	/* Commits an empty batch and verifies serial stays 0. */
	error = ol_batch_new(&batch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || ol_db_serial(db) != 0U) {
		fprintf(stderr, "basic: empty batch failed\n");
		ol_db_close(db);
		return 1;
	}

	/* Exercises same-batch overwrite, put+delete, delete+put, UTF-8 keys and empty value. */
	error = ol_batch_new(&batch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	if (ol_batch_put(batch, "a/1", "first", 5U) != 0 ||
	    ol_batch_put(batch, "a/1", "second", 6U) != 0 ||
	    ol_batch_put(batch, "a/2", "temp", 4U) != 0 ||
	    ol_batch_delete(batch, "a/2") != 0 ||
	    ol_batch_delete(batch, "a/3") != 0 ||
	    ol_batch_put(batch, "a/3", "reborn", 6U) != 0 ||
	    ol_batch_delete(batch, "missing") != 0 ||
	    ol_batch_put(batch, "b/empty", NULL, 0U) != 0 ||
	    ol_batch_put(batch, "b/\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e", "utf8", 4U) != 0) {
		fprintf(stderr, "basic: batch populate failed\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || ol_db_serial(db) != 1U) {
		fprintf(stderr, "basic: commit 1 failed err=%d\n", error);
		ol_db_close(db);
		return 1;
	}

	/* Verifies gets, NUL termination, counts and sorted prefix iteration. */
	if (ol_db_count(db, NULL) != 4U ||
	    ol_db_count(db, "a/") != 2U ||
	    ol_db_count(db, "b/") != 2U ||
	    ol_db_count(db, "z/") != 0U) {
		fprintf(stderr, "basic: count mismatch\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_db_get(db, "a/1", &val, &vlen);
	if (error != 0 || vlen != 6U || strcmp((char *)val, "second") != 0) {
		fprintf(stderr, "basic: get a/1 mismatch\n");
		free(val);
		ol_db_close(db);
		return 1;
	}
	free(val);
	error = ol_db_get(db, "a/2", &val, &vlen);
	if (error != ENOENT || val != NULL) {
		fprintf(stderr, "basic: deleted a/2 still present\n");
		free(val);
		ol_db_close(db);
		return 1;
	}
	error = ol_db_get(db, "b/empty", &val, &vlen);
	if (error != 0 || vlen != 0U || val == NULL || ((char *)val)[0] != '\0') {
		fprintf(stderr, "basic: empty value mismatch\n");
		free(val);
		ol_db_close(db);
		return 1;
	}
	free(val);

	/* Verifies ordered iteration with prefix and room limit check. */
	error = ol_db_next(db, "a/", NULL, key_buf, 2U);
	if (error != ERANGE) {
		fprintf(stderr, "basic: expected ERANGE on short room, got %d\n", error);
		ol_db_close(db);
		return 1;
	}
	error = ol_db_next(db, "a/", NULL, key_buf, sizeof(key_buf));
	if (error != 0 || strcmp(key_buf, "a/1") != 0) {
		fprintf(stderr, "basic: next 1 mismatch\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_db_next(db, "a/", key_buf, key_buf, sizeof(key_buf));
	if (error != 0 || strcmp(key_buf, "a/3") != 0) {
		fprintf(stderr, "basic: next 2 mismatch\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_db_next(db, "a/", key_buf, key_buf, sizeof(key_buf));
	if (error != ENOENT) {
		fprintf(stderr, "basic: expected ENOENT at end\n");
		ol_db_close(db);
		return 1;
	}

	/* Exercises invalid keys and size limits + 1. */
	error = ol_batch_new(&batch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	if (ol_batch_put(batch, "", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\nkey", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\x01key", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\x7fkey", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\xc2\x80key", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\xffkey", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\xc0\xafkey", "x", 1U) != EINVAL ||
	    ol_batch_put(batch, "bad\xed\xa0\x80key", "x", 1U) != EINVAL) {
		fprintf(stderr, "basic: invalid key accepted\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}

	/* Tests exact 512-byte key (pass) and 513-byte key (EMSGSIZE). */
	memset(big_key, 'k', 513U);
	big_key[513] = '\0';
	if (ol_batch_put(batch, big_key, "x", 1U) != EMSGSIZE) {
		fprintf(stderr, "basic: 513-byte key not rejected with EMSGSIZE\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	big_key[512] = '\0';
	if (ol_batch_put(batch, big_key, "ok512", 5U) != 0) {
		fprintf(stderr, "basic: 512-byte key rejected\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}

	/* Tests exact 1 MiB value (pass) and 1 MiB + 1 value (EMSGSIZE). */
	big_val = malloc(OL_DB_VALUE_MAX + 1U);
	if (big_val == NULL) {
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	memset(big_val, 'V', OL_DB_VALUE_MAX + 1U);
	if (ol_batch_put(batch, "big/over", big_val, OL_DB_VALUE_MAX + 1U) != EMSGSIZE) {
		fprintf(stderr, "basic: 1MiB+1 value not rejected with EMSGSIZE\n");
		free(big_val);
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	if (ol_batch_put(batch, "big/exact", big_val, OL_DB_VALUE_MAX) != 0) {
		fprintf(stderr, "basic: 1MiB value rejected\n");
		free(big_val);
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}

	/* Exceeds 16 MiB payload limit in one batch (must return EMSGSIZE). */
	error = 0;
	for (i = 0; i < 16; i++) {
		(void)snprintf(key_buf, sizeof(key_buf), "p/%02d", i);
		error = ol_batch_put(batch, key_buf, big_val, OL_DB_VALUE_MAX);
		if (error != 0)
			break;
	}
	if (error != EMSGSIZE) {
		fprintf(stderr, "basic: 16MiB payload limit did not trigger EMSGSIZE (got %d)\n", error);
		free(big_val);
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	free(big_val);

	/* Commits the valid items accumulated before hitting EMSGSIZE. */
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		fprintf(stderr, "basic: commit 2 failed err=%d\n", error);
		ol_db_close(db);
		return 1;
	}

	/* Reopens writer and verifies state survives close and open identically. */
	serial = ol_db_serial(db);
	count = ol_db_count(db, NULL);
	ol_db_close(db);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U || ol_db_serial(db) != serial || ol_db_count(db, NULL) != count) {
		fprintf(stderr, "basic: reopen mismatch\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_db_get(db, big_key, &val, &vlen);
	if (error != 0 || vlen != 5U || strcmp((char *)val, "ok512") != 0) {
		fprintf(stderr, "basic: 512-byte key lost on reopen\n");
		free(val);
		ol_db_close(db);
		return 1;
	}
	free(val);

	/* Opens a reader handle, verifies read-only refusal and incremental refresh. */
	reader = NULL;
	error = ol_db_open(path, 0U, &reader, &damaged);
	if (error != 0 || reader == NULL || damaged != 0U) {
		fprintf(stderr, "basic: reader open failed\n");
		ol_db_close(db);
		return 1;
	}
	error = ol_batch_new(&batch);
	if (error == 0) {
		(void)ol_batch_put(batch, "ro/fail", "x", 1U);
		if (ol_db_commit(reader, batch) != EROFS) {
			fprintf(stderr, "basic: reader commit did not return EROFS\n");
			ol_batch_free(batch);
			ol_db_close(reader);
			ol_db_close(db);
			return 1;
		}
		ol_batch_free(batch);
	}
	changed = 99U;
	if (ol_db_refresh(reader, &changed) != 0 || changed != 0U) {
		fprintf(stderr, "basic: idle refresh reported changed=%u\n", changed);
		ol_db_close(reader);
		ol_db_close(db);
		return 1;
	}

	/* Writer appends a new key; reader refreshes and observes it. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "fresh", "yes", 3U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(reader);
		ol_db_close(db);
		return 1;
	}
	if (ol_db_refresh(reader, &changed) != 0 || changed != 1U) {
		fprintf(stderr, "basic: refresh missed commit\n");
		ol_db_close(reader);
		ol_db_close(db);
		return 1;
	}
	error = ol_db_get(reader, "fresh", &val, &vlen);
	if (error != 0 || vlen != 3U || strcmp((char *)val, "yes") != 0) {
		fprintf(stderr, "basic: reader missing fresh key\n");
		free(val);
		ol_db_close(reader);
		ol_db_close(db);
		return 1;
	}
	free(val);

	/* Renames parent directory; refresh must return ENOENT while open handle still reads. */
	ol_db_close(db);
	if (rename(sub_a, sub_b) != 0) {
		fprintf(stderr, "basic: rename dir failed\n");
		ol_db_close(reader);
		return 1;
	}
	if (ol_db_refresh(reader, &changed) != ENOENT) {
		fprintf(stderr, "basic: refresh after dir rename did not return ENOENT\n");
		ol_db_close(reader);
		return 1;
	}
	error = ol_db_get(reader, "fresh", &val, &vlen);
	if (error != 0 || strcmp((char *)val, "yes") != 0) {
		fprintf(stderr, "basic: reader stopped reading after dir rename\n");
		free(val);
		ol_db_close(reader);
		return 1;
	}
	free(val);
	ol_db_close(reader);
	return 0;
}

/* Tests the exact 1,000,000 live-entry limit and ENOSPC on entry 1,000,001. */
static int
scenario_limit1m(
	const char *dir)
{
	char path[512];
	char key[16];
	struct ol_db *db;
	struct ol_batch *batch;
	unsigned damaged;
	unsigned b;
	unsigned k;
	int error;

	(void)snprintf(path, sizeof(path), "%s/limit1m.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		fprintf(stderr, "limit1m: open failed err=%d\n", error);
		return 1;
	}

	/* Inserts 1,000,000 tiny keys in 10 batches of 100,000. */
	for (b = 0U; b < 10U; b++) {
		error = ol_batch_new(&batch);
		if (error != 0) {
			ol_db_close(db);
			return 1;
		}
		for (k = 0U; k < 100000U; k++) {
			(void)snprintf(key, sizeof(key), "%07u", b * 100000U + k);
			error = ol_batch_put(batch, key, "", 0U);
			if (error != 0) {
				fprintf(stderr, "limit1m: batch put failed at %u err=%d\n", b * 100000U + k, error);
				ol_batch_free(batch);
				ol_db_close(db);
				return 1;
			}
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			fprintf(stderr, "limit1m: commit %u failed err=%d\n", b, error);
			ol_db_close(db);
			return 1;
		}
	}
	if (ol_db_count(db, NULL) != OL_DB_ENTRIES_MAX) {
		fprintf(stderr, "limit1m: count %zu != 1000000\n", ol_db_count(db, NULL));
		ol_db_close(db);
		return 1;
	}

	/* Attempts to insert entry 1,000,001, which must fail with ENOSPC. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "z/over", "1", 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != ENOSPC) {
		fprintf(stderr, "limit1m: 1,000,001st entry returned %d instead of ENOSPC\n", error);
		ol_db_close(db);
		return 1;
	}

	/* Overwriting an existing key at 1,000,000 entries must still succeed. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "0000000", "ok", 2U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		fprintf(stderr, "limit1m: overwrite at limit failed err=%d\n", error);
		ol_db_close(db);
		return 1;
	}

	ol_db_close(db);
	return 0;
}

/* Truncates a 200-commit database at every byte length in [lo, hi] and checks clean recovery. */
static int
scenario_trunc(
	const char *dir,
	size_t lo,
	size_t hi)
{
	char src_path[512];
	char work_path[512];
	char key_str[2];
	char val_str[2];
	unsigned char expected_present[201][26];
	char expected_val[201][26];
	size_t end_offset[201];
	unsigned char *src_bytes;
	size_t src_size;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	size_t len;
	size_t expect_k;
	size_t expect_file_size;
	size_t expect_count;
	int c;
	int k;
	int slot;
	int bad_count;
	int error;

	/* Builds the 200-commit reference file and snapshots every commit's exact state. */
	(void)snprintf(src_path, sizeof(src_path), "%s/src.db", dir);
	(void)snprintf(work_path, sizeof(work_path), "%s/work.db", dir);
	memset(expected_present, 0, sizeof(expected_present));
	memset(expected_val, 0, sizeof(expected_val));
	error = ol_db_open(src_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U) {
		fprintf(stderr, "trunc: open src failed\n");
		return 1;
	}
	if (stat(src_path, &st) != 0) {
		ol_db_close(db);
		return 1;
	}
	end_offset[0] = (size_t)st.st_size;
	key_str[1] = '\0';
	val_str[1] = '\0';
	for (c = 1; c <= 200; c++) {
		memcpy(expected_present[c], expected_present[c - 1], 26U);
		memcpy(expected_val[c], expected_val[c - 1], 26U);
		slot = (c - 1) % 26;
		key_str[0] = (char)('a' + slot);
		(void)ol_batch_new(&batch);
		if (c % 7 == 0) {
			(void)ol_batch_delete(batch, key_str);
			expected_present[c][slot] = 0U;
		} else {
			val_str[0] = (char)('0' + (c % 10));
			(void)ol_batch_put(batch, key_str, val_str, 1U);
			expected_present[c][slot] = 1U;
			expected_val[c][slot] = val_str[0];
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0 || stat(src_path, &st) != 0) {
			fprintf(stderr, "trunc: commit %d failed\n", c);
			ol_db_close(db);
			return 1;
		}
		end_offset[c] = (size_t)st.st_size;
	}
	ol_db_close(db);

	/* Loads the complete 200-commit file into memory. */
	error = read_entire_file(src_path, &src_bytes, &src_size);
	if (error != 0) {
		fprintf(stderr, "trunc: read src failed\n");
		return 1;
	}
	if (hi > src_size)
		hi = src_size;

	/* Tests every single truncated length in [lo, hi]. */
	for (len = lo; len <= hi; len++) {
		error = write_entire_file(work_path, src_bytes, len);
		if (error != 0) {
			free(src_bytes);
			return 1;
		}
		damaged = 99U;
		db = NULL;
		error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 0U) {
			fprintf(stderr, "trunc: len=%zu open err=%d damaged=%u\n", len, error, damaged);
			ol_db_close(db);
			free(src_bytes);
			return 1;
		}

		/* Determines the last commit completely contained within len bytes. */
		expect_k = 0U;
		for (k = 1; k <= 200; k++) {
			if (end_offset[k] <= len)
				expect_k = (size_t)k;
		}
		if (ol_db_serial(db) != (uint64_t)expect_k) {
			fprintf(stderr, "trunc: len=%zu serial=%llu expected=%zu\n",
				len, (unsigned long long)ol_db_serial(db), expect_k);
			ol_db_close(db);
			free(src_bytes);
			return 1;
		}

		/* Verifies every key matches the exact snapshot of commit expect_k. */
		expect_count = 0U;
		for (slot = 0; slot < 26; slot++) {
			key_str[0] = (char)('a' + slot);
			got = NULL;
			got_len = 0U;
			error = ol_db_get(db, key_str, &got, &got_len);
			if (expected_present[expect_k][slot] != 0U) {
				expect_count++;
				if (error != 0 || got_len != 1U || ((char *)got)[0] != expected_val[expect_k][slot]) {
					fprintf(stderr, "trunc: len=%zu key=%c mismatch\n", len, key_str[0]);
					free(got);
					ol_db_close(db);
					free(src_bytes);
					return 1;
				}
				free(got);
			} else if (error != ENOENT) {
				fprintf(stderr, "trunc: len=%zu unexpected key=%c\n", len, key_str[0]);
				free(got);
				ol_db_close(db);
				free(src_bytes);
				return 1;
			}
		}
		if (ol_db_count(db, NULL) != expect_count) {
			fprintf(stderr, "trunc: len=%zu count mismatch\n", len);
			ol_db_close(db);
			free(src_bytes);
			return 1;
		}
		ol_db_close(db);

		/* Verifies on-disk truncation size and absence of .bad- files. */
		expect_file_size = end_offset[expect_k];
		if (stat(work_path, &st) != 0 || (size_t)st.st_size != expect_file_size) {
			fprintf(stderr, "trunc: len=%zu file size %zu != expected %zu\n",
				len, (size_t)st.st_size, expect_file_size);
			free(src_bytes);
			return 1;
		}
	}

	/* Confirms no backup files were created during any truncation. */
	bad_count = count_bad_files(dir, "work.db");
	free(src_bytes);
	if (bad_count != 0) {
		fprintf(stderr, "trunc: unexpected .bad- files (%d)\n", bad_count);
		return 1;
	}
	return 0;
}

/* Flips every single byte of a 10-commit file one at a time and verifies damage vs tail rules. */
static int
scenario_flip(
	const char *dir)
{
	char src_path[512];
	char sub_dir[512];
	char work_path[1024];
	char key_str[2];
	char val_str[2];
	size_t frame_start[10];
	size_t frame_end[10];
	unsigned char *src_bytes;
	unsigned char *mut_bytes;
	size_t src_size;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	size_t b;
	int f;
	int hit_frame;
	int expect_damaged;
	int bad_count;
	int r;
	int error;

	/* Builds a compact 10-commit file with distinct keys 'a'..'j'. */
	(void)snprintf(src_path, sizeof(src_path), "%s/src.db", dir);
	error = ol_db_open(src_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	key_str[1] = '\0';
	val_str[1] = '\0';
	for (f = 0; f < 10; f++) {
		if (stat(src_path, &st) != 0) {
			ol_db_close(db);
			return 1;
		}
		frame_start[f] = (size_t)st.st_size;
		key_str[0] = (char)('a' + f);
		val_str[0] = (char)('0' + f);
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, key_str, val_str, 1U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0 || stat(src_path, &st) != 0) {
			ol_db_close(db);
			return 1;
		}
		frame_end[f] = (size_t)st.st_size;
	}
	ol_db_close(db);

	error = read_entire_file(src_path, &src_bytes, &src_size);
	if (error != 0)
		return 1;
	mut_bytes = malloc(src_size);
	if (mut_bytes == NULL) {
		free(src_bytes);
		return 1;
	}

	/* Flips each byte 0..src_size-1 in isolation and checks recovery invariants. */
	for (b = 0U; b < src_size; b++) {
		(void)snprintf(sub_dir, sizeof(sub_dir), "%s/b_%zu", dir, b);
		(void)mkdir(sub_dir, 0700);
		(void)snprintf(work_path, sizeof(work_path), "%s/data.db", sub_dir);
		memcpy(mut_bytes, src_bytes, src_size);
		mut_bytes[b] ^= 0xffU;
		error = write_entire_file(work_path, mut_bytes, src_size);
		if (error != 0) {
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}

		/* Determines which region byte b belongs to. */
		hit_frame = -1;
		for (f = 0; f < 10; f++) {
			if (b >= frame_start[f] && b < frame_end[f]) {
				hit_frame = f;
				break;
			}
		}
		expect_damaged = 1;
		if (hit_frame == 9)
			expect_damaged = 0;

		damaged = 99U;
		db = NULL;
		error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || (int)damaged != expect_damaged) {
			fprintf(stderr, "flip: byte=%zu (frame=%d) err=%d damaged=%u expected=%d\n",
				b, hit_frame, error, damaged, expect_damaged);
			ol_db_close(db);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}

		/* Checks every key: header flips keep all 10; frame flips lose only that frame. */
		for (f = 0; f < 10; f++) {
			key_str[0] = (char)('a' + f);
			got = NULL;
			got_len = 0U;
			error = ol_db_get(db, key_str, &got, &got_len);
			if (f == hit_frame) {
				if (error != ENOENT) {
					fprintf(stderr, "flip: byte=%zu hit frame %d still present\n", b, f);
					free(got);
					ol_db_close(db);
					free(mut_bytes);
					free(src_bytes);
					return 1;
				}
			} else {
				if (error != 0 || got_len != 1U || ((char *)got)[0] != (char)('0' + f)) {
					fprintf(stderr, "flip: byte=%zu lost undamaged frame %d\n", b, f);
					free(got);
					ol_db_close(db);
					free(mut_bytes);
					free(src_bytes);
					return 1;
				}
				free(got);
			}
		}
		ol_db_close(db);

		/* Verifies .bad- presence matches damaged status. */
		bad_count = count_bad_files(sub_dir, "data.db");
		if (bad_count != expect_damaged) {
			fprintf(stderr, "flip: byte=%zu bad_count=%d expected=%d\n",
				b, bad_count, expect_damaged);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
	}

	/* Verifies .bad- retention prunes old backups to at most 3 newest files. */
	(void)snprintf(sub_dir, sizeof(sub_dir), "%s/prune", dir);
	(void)mkdir(sub_dir, 0700);
	(void)snprintf(work_path, sizeof(work_path), "%s/data.db", sub_dir);
	for (r = 0; r < 5; r++) {
		memcpy(mut_bytes, src_bytes, src_size);
		mut_bytes[frame_start[2]] ^= 0x55U;
		error = write_entire_file(work_path, mut_bytes, src_size);
		if (error != 0) {
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 1U) {
			fprintf(stderr, "flip: prune round %d failed\n", r);
			ol_db_close(db);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		ol_db_close(db);
	}
	bad_count = count_bad_files(sub_dir, "data.db");
	free(mut_bytes);
	free(src_bytes);
	if (bad_count != 3) {
		fprintf(stderr, "flip: expected 3 pruned .bad- files, got %d\n", bad_count);
		return 1;
	}
	return 0;
}

/* Corrupts 512B and 4096B blocks of a large final frame with zeros, garbage and earlier file bytes. */
static int
scenario_blocks(
	const char *dir)
{
	char src_path[512];
	char work_path[512];
	char key_buf[32];
	unsigned char chunk_val[1024];
	unsigned char *src_bytes;
	unsigned char *mut_bytes;
	size_t src_size;
	size_t last_start;
	size_t last_len;
	size_t block_size;
	size_t num_blocks;
	size_t blk;
	size_t off;
	size_t span;
	size_t k;
	uint32_t rng;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	int mode;
	int trial;
	int changed_any;
	int bsize_idx;
	int i;
	int error;

	/* Builds 5 earlier commits (~10 KiB of valid earlier frames) then 1 large 48 KiB final commit. */
	(void)snprintf(src_path, sizeof(src_path), "%s/src.db", dir);
	(void)snprintf(work_path, sizeof(work_path), "%s/work.db", dir);
	error = ol_db_open(src_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	for (i = 0; i < 5; i++) {
		(void)ol_batch_new(&batch);
		(void)snprintf(key_buf, sizeof(key_buf), "prev/%d", i);
		memset(chunk_val, (int)('A' + i), sizeof(chunk_val));
		(void)ol_batch_put(batch, key_buf, chunk_val, sizeof(chunk_val));
		(void)snprintf(key_buf, sizeof(key_buf), "prev2/%d", i);
		(void)ol_batch_put(batch, key_buf, chunk_val, sizeof(chunk_val));
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			return 1;
		}
	}
	if (stat(src_path, &st) != 0) {
		ol_db_close(db);
		return 1;
	}
	last_start = (size_t)st.st_size;

	/* Commits the large 48 KiB final batch. */
	(void)ol_batch_new(&batch);
	for (i = 0; i < 48; i++) {
		(void)snprintf(key_buf, sizeof(key_buf), "last/%02d", i);
		memset(chunk_val, (int)('a' + (i % 26)), sizeof(chunk_val));
		(void)ol_batch_put(batch, key_buf, chunk_val, sizeof(chunk_val));
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	if (error != 0)
		return 1;

	error = read_entire_file(src_path, &src_bytes, &src_size);
	if (error != 0)
		return 1;
	mut_bytes = malloc(src_size);
	if (mut_bytes == NULL) {
		free(src_bytes);
		return 1;
	}
	last_len = src_size - last_start;
	rng = 0x12345678U;

	/* Corrupts each individual 512B and 4096B block with zeros, garbage, and earlier frames. */
	for (bsize_idx = 0; bsize_idx < 2; bsize_idx++) {
		block_size = bsize_idx == 0 ? 512U : 4096U;
		num_blocks = (last_len + block_size - 1U) / block_size;
		for (blk = 0U; blk < num_blocks; blk++) {
			for (mode = 0; mode < 3; mode++) {
				memcpy(mut_bytes, src_bytes, src_size);
				off = last_start + blk * block_size;
				span = block_size;
				if (off + span > src_size)
					span = src_size - off;
				if (mode == 0) {
					memset(mut_bytes + off, 0, span);
				} else if (mode == 1) {
					for (k = 0U; k < span; k++)
						mut_bytes[off + k] = (unsigned char)(next_rand(&rng) & 0xffU);
				} else {
					/* Copies bytes from the earlier valid frames of this same DB. */
					memcpy(mut_bytes + off, src_bytes + 32U + ((blk * 131U) % (last_start - 32U - span)), span);
				}
				if (memcmp(mut_bytes + off, src_bytes + off, span) == 0)
					mut_bytes[off] ^= 0xffU;

				error = write_entire_file(work_path, mut_bytes, src_size);
				if (error != 0) {
					free(mut_bytes);
					free(src_bytes);
					return 1;
				}
				damaged = 99U;
				error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
				if (error != 0 || damaged != 0U || ol_db_serial(db) != 5U || ol_db_count(db, NULL) != 10U) {
					fprintf(stderr, "blocks: single bsize=%zu blk=%zu mode=%d err=%d damaged=%u serial=%llu count=%zu\n",
						block_size, blk, mode, error, damaged,
						(unsigned long long)ol_db_serial(db), ol_db_count(db, NULL));
					ol_db_close(db);
					free(mut_bytes);
					free(src_bytes);
					return 1;
				}
				ol_db_close(db);
			}
		}
	}

	/* Runs 500 random multi-block corruptions (mixing 512B and 4096B blocks). */
	for (trial = 0; trial < 500; trial++) {
		block_size = (trial % 2 == 0) ? 512U : 4096U;
		num_blocks = (last_len + block_size - 1U) / block_size;
		memcpy(mut_bytes, src_bytes, src_size);
		changed_any = 0;
		for (blk = 0U; blk < num_blocks; blk++) {
			mode = (int)(next_rand(&rng) % 4U);
			if (mode == 3)
				continue;
			off = last_start + blk * block_size;
			span = block_size;
			if (off + span > src_size)
				span = src_size - off;
			if (mode == 0) {
				memset(mut_bytes + off, 0, span);
			} else if (mode == 1) {
				for (k = 0U; k < span; k++)
					mut_bytes[off + k] = (unsigned char)(next_rand(&rng) & 0xffU);
			} else {
				memcpy(mut_bytes + off, src_bytes + 32U + (next_rand(&rng) % (last_start - 32U - span)), span);
			}
			changed_any = 1;
		}
		if (changed_any == 0 || memcmp(mut_bytes + last_start, src_bytes + last_start, last_len) == 0)
			mut_bytes[last_start] ^= 0xffU;

		error = write_entire_file(work_path, mut_bytes, src_size);
		if (error != 0) {
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		damaged = 99U;
		error = ol_db_open(work_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 0U || ol_db_serial(db) != 5U || ol_db_count(db, NULL) != 10U) {
			fprintf(stderr, "blocks: random trial=%d err=%d damaged=%u serial=%llu count=%zu\n",
				trial, error, damaged, (unsigned long long)ol_db_serial(db), ol_db_count(db, NULL));
			ol_db_close(db);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		if (trial == 0 || trial == 499) {
			error = ol_db_get(db, "prev/4", &got, &got_len);
			if (error != 0 || got_len != 1024U || ((unsigned char *)got)[0] != 'E') {
				fprintf(stderr, "blocks: prev/4 content corrupted\n");
				free(got);
				ol_db_close(db);
				free(mut_bytes);
				free(src_bytes);
				return 1;
			}
			free(got);
		}
		ol_db_close(db);
	}

	free(mut_bytes);
	free(src_bytes);
	if (count_bad_files(dir, "work.db") != 0) {
		fprintf(stderr, "blocks: unexpected .bad- files created\n");
		return 1;
	}
	return 0;
}

/* Tests foreign-nonce frame rejection and single-copy vs dual-copy header corruption. */
static int
scenario_foreign_header(
	const char *dir)
{
	char path_a[512];
	char path_b[512];
	char sub[512];
	char work[1024];
	char bad_full[1024];
	unsigned char *bytes_a;
	unsigned char *bytes_b;
	unsigned char *foreign_frame;
	unsigned char *combined;
	unsigned char *bad_bytes;
	size_t size_a;
	size_t size_b;
	size_t foreign_len;
	size_t frame1_end;
	size_t frame2_end;
	size_t bad_size;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	DIR *d;
	struct dirent *e;
	size_t b;
	int i;
	int error;

	/* Creates DB B with 6 commits so its last frame has serial 6 (> DB A's serials). */
	(void)snprintf(path_b, sizeof(path_b), "%s/db_b.db", dir);
	error = ol_db_open(path_b, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	frame1_end = 32U;
	for (i = 0; i < 6; i++) {
		if (stat(path_b, &st) != 0) {
			ol_db_close(db);
			return 1;
		}
		frame1_end = (size_t)st.st_size;
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, "evil", "pwn", 3U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			return 1;
		}
	}
	ol_db_close(db);

	error = read_entire_file(path_b, &bytes_b, &size_b);
	if (error != 0)
		return 1;
	foreign_frame = bytes_b + frame1_end;
	foreign_len = size_b - frame1_end;

	/* Creates DB A with commit 1, commit 2 embedding foreign_frame inside a value, and commit 3. */
	(void)snprintf(path_a, sizeof(path_a), "%s/db_a.db", dir);
	error = ol_db_open(path_a, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		free(bytes_b);
		return 1;
	}
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k1", "v1", 2U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)stat(path_a, &st);
	frame1_end = (size_t)st.st_size;

	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "holder", foreign_frame, foreign_len);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)stat(path_a, &st);
	frame2_end = (size_t)st.st_size;

	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k3", "v3", 2U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);

	error = read_entire_file(path_a, &bytes_a, &size_a);
	if (error != 0) {
		free(bytes_b);
		return 1;
	}

	/* Case 1: Foreign frame inside corrupted middle frame's value must never be recovered. */
	(void)snprintf(sub, sizeof(sub), "%s/f_midval", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(work, sizeof(work), "%s/data.db", sub);
	combined = malloc(size_a + foreign_len + 16U);
	if (combined == NULL) {
		free(bytes_a);
		free(bytes_b);
		return 1;
	}
	memcpy(combined, bytes_a, size_a);
	combined[frame1_end] ^= 0xffU;
	(void)write_entire_file(work, combined, size_a);
	error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 2U ||
	    ol_db_get(db, "evil", &got, &got_len) != ENOENT) {
		fprintf(stderr, "foreign: midval test failed\n");
		ol_db_close(db);
		free(combined);
		free(bytes_a);
		free(bytes_b);
		return 1;
	}
	ol_db_close(db);

	/* Case 2: Foreign frame appended after corruption at the tail must not be recovered or mark damage. */
	(void)snprintf(sub, sizeof(sub), "%s/f_tail", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(work, sizeof(work), "%s/data.db", sub);
	memcpy(combined, bytes_a, size_a);
	memset(combined + size_a, 0xaa, 16U);
	memcpy(combined + size_a + 16U, foreign_frame, foreign_len);
	(void)write_entire_file(work, combined, size_a + 16U + foreign_len);
	error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 3U ||
	    ol_db_get(db, "evil", &got, &got_len) != ENOENT) {
		fprintf(stderr, "foreign: tail test failed err=%d damaged=%u count=%zu\n",
			error, damaged, ol_db_count(db, NULL));
		ol_db_close(db);
		free(combined);
		free(bytes_a);
		free(bytes_b);
		return 1;
	}
	ol_db_close(db);

	/* Case 3: Foreign frame placed after corruption inside a gap before a real frame. */
	(void)snprintf(sub, sizeof(sub), "%s/f_gap", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(work, sizeof(work), "%s/data.db", sub);
	memcpy(combined, bytes_a, frame1_end);
	memset(combined + frame1_end, 0x55, 8U);
	memcpy(combined + frame1_end + 8U, foreign_frame, foreign_len);
	memcpy(combined + frame1_end + 8U + foreign_len, bytes_a + frame2_end, size_a - frame2_end);
	(void)write_entire_file(work, combined, frame1_end + 8U + foreign_len + (size_a - frame2_end));
	error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 2U ||
	    ol_db_get(db, "evil", &got, &got_len) != ENOENT) {
		fprintf(stderr, "foreign: gap test failed\n");
		ol_db_close(db);
		free(combined);
		free(bytes_a);
		free(bytes_b);
		return 1;
	}
	ol_db_close(db);

	/* Header test 1: Flip every byte 0..15 of Copy 0; all 3 records must survive with damaged=1. */
	for (b = 0U; b < 16U; b++) {
		(void)snprintf(sub, sizeof(sub), "%s/h1_%zu", dir, b);
		(void)mkdir(sub, 0700);
		(void)snprintf(work, sizeof(work), "%s/data.db", sub);
		memcpy(combined, bytes_a, size_a);
		combined[b] ^= 0x01U;
		(void)write_entire_file(work, combined, size_a);
		error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 3U) {
			fprintf(stderr, "header: copy0 byte=%zu failed err=%d damaged=%u count=%zu\n",
				b, error, damaged, ol_db_count(db, NULL));
			ol_db_close(db);
			free(combined);
			free(bytes_a);
			free(bytes_b);
			return 1;
		}
		ol_db_close(db);
	}

	/* Header test 2: Corrupt BOTH copies; opens empty with damaged=1 and exact original in .bad-. */
	for (i = 0; i < 4; i++) {
		(void)snprintf(sub, sizeof(sub), "%s/h2_%d", dir, i);
		(void)mkdir(sub, 0700);
		(void)snprintf(work, sizeof(work), "%s/data.db", sub);
		memcpy(combined, bytes_a, size_a);
		if (i == 0) {
			combined[0] ^= 0xffU;
			combined[16] ^= 0xffU;
		} else if (i == 1) {
			combined[8] ^= 0x01U;
			combined[24] ^= 0x02U;
		} else if (i == 2) {
			combined[0] ^= 0xffU;
			combined[24] ^= 0xffU;
		} else {
			memset(combined, 0x5a, 32U);
		}
		(void)write_entire_file(work, combined, size_a);
		error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 0U || ol_db_serial(db) != 0U) {
			fprintf(stderr, "header: both copies case=%d failed\n", i);
			ol_db_close(db);
			free(combined);
			free(bytes_a);
			free(bytes_b);
			return 1;
		}
		ol_db_close(db);

		/* Verifies the .bad- backup contains every byte of the original corrupted file. */
		d = opendir(sub);
		bad_full[0] = '\0';
		if (d != NULL) {
			for (;;) {
				e = readdir(d);
				if (e == NULL)
					break;
				if (strncmp(e->d_name, "data.db.bad-", 12U) == 0) {
					(void)snprintf(bad_full, sizeof(bad_full), "%s/%s", sub, e->d_name);
					break;
				}
			}
			(void)closedir(d);
		}
		if (bad_full[0] == '\0' || read_entire_file(bad_full, &bad_bytes, &bad_size) != 0) {
			fprintf(stderr, "header: missing .bad- in case %d\n", i);
			free(combined);
			free(bytes_a);
			free(bytes_b);
			return 1;
		}
		if (bad_size != size_a || memcmp(bad_bytes, combined, size_a) != 0) {
			fprintf(stderr, "header: .bad- bytes differ in case %d\n", i);
			free(bad_bytes);
			free(combined);
			free(bytes_a);
			free(bytes_b);
			return 1;
		}
		free(bad_bytes);
	}

	free(combined);
	free(bytes_a);
	free(bytes_b);
	return 0;
}

/* Runs a writer process and reader process concurrently for 10 seconds across compactions. */
static int
scenario_concurrent(
	const char *dir)
{
	char path[512];
	char key_buf[32];
	char gen_str[32];
	unsigned char *churn;
	struct ol_db *db;
	struct ol_batch *batch;
	struct stat st;
	ino_t last_ino;
	int inode_changes;
	int refreshes;
	uint64_t start_ms;
	uint64_t prev_serial;
	uint64_t cur_serial;
	uint64_t prev_gen;
	uint64_t cur_gen;
	uint64_t key_gen;
	uint64_t gen;
	void *got;
	size_t got_len;
	unsigned damaged;
	unsigned changed;
	pid_t child;
	int status;
	int k;
	int error;

	/* Creates initial coherent generation 1 before forking. */
	(void)snprintf(path, sizeof(path), "%s/conc.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	(void)ol_batch_new(&batch);
	for (k = 0; k < 10; k++) {
		(void)snprintf(key_buf, sizeof(key_buf), "g/%d", k);
		(void)ol_batch_put(batch, key_buf, "1", 1U);
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	if (error != 0)
		return 1;

	/* Forks the writer process, which commits coherent generations with 256 KiB churn for 10s. */
	child = fork();
	if (child < 0)
		return 1;
	if (child == 0) {
		churn = malloc(256U * 1024U);
		if (churn == NULL)
			_exit(1);
		error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
		if (error != 0)
			_exit(1);
		start_ms = now_ms();
		gen = 2U;
		while (now_ms() - start_ms < 10000ULL) {
			(void)ol_batch_new(&batch);
			(void)snprintf(gen_str, sizeof(gen_str), "%llu", (unsigned long long)gen);
			for (k = 0; k < 10; k++) {
				(void)snprintf(key_buf, sizeof(key_buf), "g/%d", k);
				(void)ol_batch_put(batch, key_buf, gen_str, strlen(gen_str));
			}
			memset(churn, (int)(gen & 0xffU), 256U * 1024U);
			(void)ol_batch_put(batch, "churn", churn, 256U * 1024U);
			error = ol_db_commit(db, batch);
			ol_batch_free(batch);
			if (error != 0) {
				ol_db_close(db);
				free(churn);
				_exit(1);
			}
			gen++;
		}
		ol_db_close(db);
		free(churn);
		_exit(0);
	}

	/* Parent acts as the concurrent reader for 10 seconds, verifying monotonicity and atomicity. */
	error = ol_db_open(path, 0U, &db, &damaged);
	if (error != 0) {
		(void)kill(child, SIGKILL);
		(void)waitpid(child, &status, 0);
		return 1;
	}
	last_ino = 0;
	if (stat(path, &st) == 0)
		last_ino = st.st_ino;
	inode_changes = 0;
	refreshes = 0;
	prev_serial = ol_db_serial(db);
	prev_gen = 0U;
	start_ms = now_ms();
	while (now_ms() - start_ms < 10000ULL) {
		error = ol_db_refresh(db, &changed);
		if (error != 0) {
			fprintf(stderr, "concurrent: reader refresh err=%d\n", error);
			ol_db_close(db);
			(void)waitpid(child, &status, 0);
			return 1;
		}
		if (changed != 0U)
			refreshes++;
		if (stat(path, &st) == 0 && st.st_ino != last_ino) {
			last_ino = st.st_ino;
			inode_changes++;
		}
		cur_serial = ol_db_serial(db);
		if (cur_serial < prev_serial) {
			fprintf(stderr, "concurrent: serial went backwards %llu < %llu\n",
				(unsigned long long)cur_serial, (unsigned long long)prev_serial);
			ol_db_close(db);
			(void)waitpid(child, &status, 0);
			return 1;
		}
		prev_serial = cur_serial;

		/* Verifies all 10 keys report the exact same generation (no torn commits). */
		cur_gen = 0U;
		for (k = 0; k < 10; k++) {
			(void)snprintf(key_buf, sizeof(key_buf), "g/%d", k);
			error = ol_db_get(db, key_buf, &got, &got_len);
			if (error != 0) {
				fprintf(stderr, "concurrent: missing key %s err=%d\n", key_buf, error);
				ol_db_close(db);
				(void)waitpid(child, &status, 0);
				return 1;
			}
			key_gen = (uint64_t)strtoull((char *)got, NULL, 10);
			free(got);
			if (k == 0) {
				cur_gen = key_gen;
			} else if (key_gen != cur_gen) {
				fprintf(stderr, "concurrent: torn batch g/0=%llu g/%d=%llu\n",
					(unsigned long long)cur_gen, k, (unsigned long long)key_gen);
				ol_db_close(db);
				(void)waitpid(child, &status, 0);
				return 1;
			}
		}
		if (cur_gen < prev_gen) {
			fprintf(stderr, "concurrent: generation went backwards %llu < %llu\n",
				(unsigned long long)cur_gen, (unsigned long long)prev_gen);
			ol_db_close(db);
			(void)waitpid(child, &status, 0);
			return 1;
		}
		prev_gen = cur_gen;
	}
	ol_db_close(db);

	/* Waits for writer exit and verifies compactions were observed. */
	if (waitpid(child, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "concurrent: writer exited abnormally\n");
		return 1;
	}
	fprintf(stderr, "concurrent: refreshes=%d compactions=%d final_serial=%llu final_gen=%llu\n",
		refreshes, inode_changes, (unsigned long long)prev_serial, (unsigned long long)prev_gen);
	if (refreshes == 0 || inode_changes == 0) {
		fprintf(stderr, "concurrent: expected refreshes and compactions during 10s run\n");
		return 1;
	}
	return 0;
}

/* Reader thread worker used by the 4-thread TSan scenario. */
static void *
tsan_reader_worker(
	void *arg)
{
	struct tsan_ctx *ctx;
	char key_buf[64];
	void *got;
	size_t got_len;
	int done;
	int error;

	ctx = arg;
	for (;;) {
		(void)pthread_mutex_lock(&ctx->stop_lock);
		done = ctx->stop;
		(void)pthread_mutex_unlock(&ctx->stop_lock);
		if (done != 0)
			break;

		(void)ol_db_serial(ctx->db);
		(void)ol_db_count(ctx->db, "t/");
		error = ol_db_next(ctx->db, "t/", NULL, key_buf, sizeof(key_buf));
		if (error == 0) {
			got = NULL;
			got_len = 0U;
			error = ol_db_get(ctx->db, key_buf, &got, &got_len);
			if (error == 0)
				free(got);
			else if (error != ENOENT) {
				(void)pthread_mutex_lock(&ctx->stop_lock);
				ctx->failed = 1;
				(void)pthread_mutex_unlock(&ctx->stop_lock);
			}
		}
	}
	return NULL;
}

/* Refresh thread worker used by the 4-thread TSan scenario on a shared reader handle. */
static void *
tsan_refresh_worker(
	void *arg)
{
	struct tsan_ctx *ctx;
	unsigned changed;
	int done;
	int error;

	ctx = arg;
	for (;;) {
		(void)pthread_mutex_lock(&ctx->stop_lock);
		done = ctx->stop;
		(void)pthread_mutex_unlock(&ctx->stop_lock);
		if (done != 0)
			break;

		error = ol_db_refresh(ctx->db, &changed);
		if (error != 0) {
			(void)pthread_mutex_lock(&ctx->stop_lock);
			ctx->failed = 1;
			(void)pthread_mutex_unlock(&ctx->stop_lock);
		}
	}
	return NULL;
}

/* Writer thread worker committing updates and churn for the 4-thread TSan scenario. */
static void *
tsan_writer_worker(
	void *arg)
{
	struct tsan_ctx *ctx;
	struct ol_batch *batch;
	unsigned char *churn;
	char key_buf[32];
	char val_buf[32];
	unsigned iter;
	int done;
	int error;

	ctx = arg;
	churn = malloc(128U * 1024U);
	if (churn == NULL)
		return NULL;
	memset(churn, 'C', 128U * 1024U);
	iter = 0U;
	for (;;) {
		(void)pthread_mutex_lock(&ctx->stop_lock);
		done = ctx->stop;
		(void)pthread_mutex_unlock(&ctx->stop_lock);
		if (done != 0)
			break;

		(void)ol_batch_new(&batch);
		(void)snprintf(key_buf, sizeof(key_buf), "t/%u", iter % 16U);
		(void)snprintf(val_buf, sizeof(val_buf), "v%u", iter);
		(void)ol_batch_put(batch, key_buf, val_buf, strlen(val_buf));
		(void)ol_batch_put(batch, "churn", churn, 128U * 1024U);
		error = ol_db_commit(ctx->writer_db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			(void)pthread_mutex_lock(&ctx->stop_lock);
			ctx->failed = 1;
			(void)pthread_mutex_unlock(&ctx->stop_lock);
			break;
		}
		iter++;
	}
	free(churn);
	return NULL;
}

/* Exercises 4 threads sharing a writer handle and 4 threads sharing a reader handle under TSan. */
static int
scenario_tsan(
	const char *dir)
{
	char path[512];
	struct ol_db *wdb;
	struct ol_db *rdb;
	struct ol_batch *batch;
	struct tsan_ctx ctx;
	struct timespec nap;
	pthread_t threads[4];
	pthread_t bg_writer;
	unsigned damaged;
	int i;
	int error;

	(void)snprintf(path, sizeof(path), "%s/tsan.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &wdb, &damaged);
	if (error != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "t/0", "init", 4U);
	error = ol_db_commit(wdb, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(wdb);
		return 1;
	}

	/* Phase 1: 4 threads sharing one writer handle (1 writer + 3 readers). */
	memset(&ctx, 0, sizeof(ctx));
	(void)pthread_mutex_init(&ctx.stop_lock, NULL);
	ctx.db = wdb;
	ctx.writer_db = wdb;
	(void)pthread_create(&threads[0], NULL, tsan_writer_worker, &ctx);
	for (i = 1; i < 4; i++)
		(void)pthread_create(&threads[i], NULL, tsan_reader_worker, &ctx);
	nap.tv_sec = 2;
	nap.tv_nsec = 0;
	(void)nanosleep(&nap, NULL);
	(void)pthread_mutex_lock(&ctx.stop_lock);
	ctx.stop = 1;
	(void)pthread_mutex_unlock(&ctx.stop_lock);
	for (i = 0; i < 4; i++)
		(void)pthread_join(threads[i], NULL);
	if (ctx.failed != 0) {
		fprintf(stderr, "tsan: phase 1 failed\n");
		(void)pthread_mutex_destroy(&ctx.stop_lock);
		ol_db_close(wdb);
		return 1;
	}

	/* Phase 2: 4 threads sharing one reader handle (1 refresher + 3 readers) while writer runs. */
	error = ol_db_open(path, 0U, &rdb, &damaged);
	if (error != 0) {
		(void)pthread_mutex_destroy(&ctx.stop_lock);
		ol_db_close(wdb);
		return 1;
	}
	ctx.db = rdb;
	ctx.writer_db = wdb;
	ctx.stop = 0;
	(void)pthread_create(&bg_writer, NULL, tsan_writer_worker, &ctx);
	(void)pthread_create(&threads[0], NULL, tsan_refresh_worker, &ctx);
	for (i = 1; i < 4; i++)
		(void)pthread_create(&threads[i], NULL, tsan_reader_worker, &ctx);
	(void)nanosleep(&nap, NULL);
	(void)pthread_mutex_lock(&ctx.stop_lock);
	ctx.stop = 1;
	(void)pthread_mutex_unlock(&ctx.stop_lock);
	(void)pthread_join(bg_writer, NULL);
	for (i = 0; i < 4; i++)
		(void)pthread_join(threads[i], NULL);

	(void)pthread_mutex_destroy(&ctx.stop_lock);
	ol_db_close(rdb);
	ol_db_close(wdb);
	if (ctx.failed != 0) {
		fprintf(stderr, "tsan: phase 2 failed\n");
		return 1;
	}

	/* Phase 3: verifies concurrent watcher wake on handle break has no data races. */
	error = verify_watch_wait_broken_fstat(dir);
	if (error != 0) {
		fprintf(stderr, "tsan: phase 3 broken watch wake failed\n");
		return 1;
	}

	/* Succeeded: all TSan concurrency scenarios passed. */
	return 0;
}

/* Measures 100,000 entries in 1,000-entry batches, reopen latency and 1-entry commit latency. */
static int
scenario_perf(
	const char *dir)
{
	char path[512];
	char key[32];
	char val[64];
	struct ol_db *db;
	struct ol_batch *batch;
	unsigned damaged;
	uint64_t t0;
	uint64_t t1;
	uint64_t batch_ms;
	uint64_t open_ms;
	uint64_t single_ms;
	unsigned b;
	unsigned k;
	int error;

	(void)snprintf(path, sizeof(path), "%s/perf.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;

	/* Inserts 100,000 entries in 100 batches of 1,000. */
	memset(val, 'x', 48U);
	val[48] = '\0';
	t0 = now_ms();
	for (b = 0U; b < 100U; b++) {
		(void)ol_batch_new(&batch);
		for (k = 0U; k < 1000U; k++) {
			(void)snprintf(key, sizeof(key), "i/stream/%06u", b * 1000U + k);
			(void)ol_batch_put(batch, key, val, 48U);
		}
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			return 1;
		}
	}
	t1 = now_ms();
	batch_ms = t1 - t0;
	ol_db_close(db);

	/* Measures reopening the 100,000-entry database. */
	t0 = now_ms();
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	t1 = now_ms();
	open_ms = t1 - t0;
	if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 100000U) {
		ol_db_close(db);
		return 1;
	}

	/* Measures committing 1 entry into the 100,000-entry database. */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "i/stream/single", val, 48U);
	t0 = now_ms();
	error = ol_db_commit(db, batch);
	t1 = now_ms();
	single_ms = t1 - t0;
	ol_batch_free(batch);
	ol_db_close(db);
	if (error != 0)
		return 1;

	printf("perf: 100k_in_1k_batches=%llums (avg=%.2fms/batch) open_100k=%llums single_commit=%llums\n",
	       (unsigned long long)batch_ms,
	       (double)batch_ms / 100.0,
	       (unsigned long long)open_ms,
	       (unsigned long long)single_ms);
	return 0;
}

/* Writes the name of numbered key number and returns its length, now and then the longest allowed. */
static size_t
churn_key(
	unsigned number,
	char *key)
{
	size_t length;
	size_t wanted;

	/* Starts with the number at a fixed width, so the keys sort by number. */
	(void)snprintf(key, OL_DB_KEY_MAX + 1U, "k%07u", number);
	length = strlen(key);

	/* Pads the name to a varying length, and every thousandth or so to the limit. */
	wanted = length + number % 23U;
	if (number % 1009U == 5U)
		wanted = OL_DB_KEY_MAX;
	memset(key + length, 'x', wanted - length);
	key[wanted] = '\0';

	/* The length of the name. */
	return wanted;
}

/* Queues puts of the next count numbered keys. */
static int
churn_put_new(
	struct churn_model *model,
	struct ol_batch *batch,
	unsigned count)
{
	char key[OL_DB_KEY_MAX + 1U];
	char value[16];
	size_t length;
	unsigned i;
	unsigned number;
	int error;

	/* Gives out new numbers and records each as live. */
	for (i = 0U; i < count; i++) {
		number = model->next;
		length = churn_key(number, key);
		(void)snprintf(value, sizeof(value), "n%u", number);
		error = ol_batch_put(batch, key, value, strlen(value));
		if (error != 0)
			return error;
		model->alive[number] = 1U;
		model->used += length + CHURN_KEY_EXTRA;
		model->next++;
	}

	/* Succeeded: the puts are queued. */
	return 0;
}

/* Queues puts of every one-letter key, with the round as the value. */
static int
churn_put_letters(
	struct churn_model *model,
	struct ol_batch *batch,
	unsigned round)
{
	char key[2];
	char value[16];
	unsigned i;
	int error;

	/* Puts each letter, which takes room anew only when it was absent. */
	(void)snprintf(value, sizeof(value), "r%u", round);
	for (i = 0U; i < CHURN_LETTERS; i++) {
		key[0] = (char)('A' + (int)i);
		key[1] = '\0';
		error = ol_batch_put(batch, key, value, strlen(value));
		if (error != 0)
			return error;
		if (model->letters[i] < 0)
			model->used += 1U + CHURN_KEY_EXTRA;
		model->letters[i] = (int)round;
	}

	/* Succeeded: the puts are queued. */
	return 0;
}

/* Queues the deletion of every other live numbered key and of every other letter. */
static int
churn_delete_half(
	struct churn_model *model,
	struct ol_batch *batch)
{
	char key[OL_DB_KEY_MAX + 1U];
	size_t length;
	unsigned seen;
	unsigned number;
	unsigned i;
	int error;

	/* Deletes the first, third, fifth and so on of the live numbered keys. */
	seen = 0U;
	for (number = 0U; number < model->next; number++) {
		if (model->alive[number] == 0U)
			continue;
		seen++;
		if (seen % 2U == 0U)
			continue;
		length = churn_key(number, key);
		error = ol_batch_delete(batch, key);
		if (error != 0)
			return error;
		model->alive[number] = 0U;
		model->waste += length + CHURN_KEY_EXTRA;
	}

	/* Deletes every other letter. */
	for (i = 1U; i < CHURN_LETTERS; i += 2U) {
		if (model->letters[i] < 0)
			continue;
		key[0] = (char)('A' + (int)i);
		key[1] = '\0';
		error = ol_batch_delete(batch, key);
		if (error != 0)
			return error;
		model->letters[i] = -1;
		model->waste += 1U + CHURN_KEY_EXTRA;
	}

	/* Succeeded: the deletions are queued. */
	return 0;
}

/*
 * Commits a batch on the writer, checks that it packed its keys exactly when
 * the dead bytes passed both bounds, and brings the reader up to date.
 */
static int
churn_commit(
	struct churn_model *model,
	struct ol_db *writer,
	struct ol_db *reader,
	struct ol_batch *batch)
{
	unsigned changed;
	unsigned calls;
	int due;
	int error;

	/* Commits, counting only the packs of the writer's own commit. */
	calls = 0U;
#ifdef OL_DB_TEST_PACK_HOOK
	calls = churn_pack_calls;
#endif
	error = ol_db_commit(writer, batch);
	if (error != 0) {
		fprintf(stderr, "churn: commit failed: %d\n", error);
		return 1;
	}

	/* A pack is due once the dead bytes are more than half of those used and more than 64 KB. */
	due = 0;
	if (model->waste > model->used / 2U && model->waste > CHURN_PACK_FLOOR)
		due = 1;

#ifdef OL_DB_TEST_PACK_HOOK
	/* The database must have asked to pack exactly then, seeing the bytes the model counts. */
	if (churn_pack_calls - calls != (unsigned)due) {
		fprintf(stderr, "churn: %u packs for one commit, %d due (used %zu, dead %zu)\n",
			churn_pack_calls - calls, due, model->used, model->waste);
		return 1;
	}
	if (due != 0) {
		if (churn_pack_used != model->used || churn_pack_waste != model->waste) {
			fprintf(stderr, "churn: pack saw %zu/%zu, expected %zu/%zu\n",
				churn_pack_waste, churn_pack_used, model->waste, model->used);
			return 1;
		}
	}
#else
	(void)calls;
#endif

	/* A pack that was refused leaves the dead bytes for a later commit. */
	if (due != 0) {
		if (model->denied != 0) {
			model->denied = 0;
			model->refusals++;
		} else {
			model->used -= model->waste;
			model->waste = 0U;
			model->packs++;
		}
	}

	/* Takes the commit into the reader, which merges it or reopens a compacted file. */
	error = ol_db_refresh(reader, &changed);
	if (error != 0) {
		fprintf(stderr, "churn: refresh failed: %d\n", error);
		return 1;
	}

	/* Succeeded: writer and model agree on the packs. */
	return 0;
}

/* Checks that the next key after a cursor is the expected one, with its value. */
static int
churn_verify_one(
	struct ol_db *db,
	const char *after,
	char *key,
	size_t room,
	const char *expected,
	const char *value)
{
	void *got;
	size_t got_len;
	int cmp;
	int error;

	/* Steps to the next key in order. */
	error = ol_db_next(db, NULL, after, key, room);
	if (error != 0)
		return 1;
	cmp = strcmp(key, expected);
	if (cmp != 0)
		return 1;

	/* Reads its value through the index. */
	got = NULL;
	got_len = 0U;
	error = ol_db_get(db, key, &got, &got_len);
	if (error != 0)
		return 1;
	cmp = strcmp(got, value);
	free(got);
	if (cmp != 0)
		return 1;

	/* Succeeded: key and value are as expected. */
	return 0;
}

/* Walks every key of the table and compares it and its value with the model. */
static int
churn_verify(
	struct ol_db *db,
	const struct churn_model *model)
{
	char expected[OL_DB_KEY_MAX + 1U];
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	char value[16];
	const char *after;
	size_t live;
	unsigned number;
	unsigned i;
	int error;

	/* Walks the letters, which sort ahead of the numbered keys. */
	live = 0U;
	after = NULL;
	for (i = 0U; i < CHURN_LETTERS; i++) {
		if (model->letters[i] < 0)
			continue;
		expected[0] = (char)('A' + (int)i);
		expected[1] = '\0';
		(void)snprintf(value, sizeof(value), "r%d", model->letters[i]);
		error = churn_verify_one(db, after, key, sizeof(key), expected, value);
		if (error != 0)
			return 1;
		memcpy(previous, key, strlen(key) + 1U);
		after = previous;
		live++;
	}

	/* Walks the numbered keys in order. */
	for (number = 0U; number < model->next; number++) {
		if (model->alive[number] == 0U)
			continue;
		(void)churn_key(number, expected);
		(void)snprintf(value, sizeof(value), "n%u", number);
		error = churn_verify_one(db, after, key, sizeof(key), expected, value);
		if (error != 0)
			return 1;
		memcpy(previous, key, strlen(key) + 1U);
		after = previous;
		live++;
	}

	/* Nothing may follow the last key, and the count agrees. */
	error = ol_db_next(db, NULL, after, key, sizeof(key));
	if (error != ENOENT)
		return 1;
	if (ol_db_count(db, NULL) != live)
		return 1;

	/* Succeeded: the table holds exactly what the model does. */
	return 0;
}

/*
 * Ten rounds of putting 50,000 keys, deleting half of what is live and putting
 * 50,000 more, with keys from one byte to the longest, checked after each
 * round on the writer, on a reader that refreshes and on a new reader.
 */
static int
scenario_churn(
	const char *dir)
{
	char path[512];
	struct churn_model model;
	struct ol_db *writer;
	struct ol_db *reader;
	struct ol_db *fresh;
	struct ol_batch *batch;
	unsigned damaged;
	unsigned round;
	unsigned step;
	unsigned packs;
	unsigned i;
	int failed;
	int error;

	/* Starts from an empty model. */
	memset(&model, 0, sizeof(model));
	for (i = 0U; i < CHURN_LETTERS; i++)
		model.letters[i] = -1;
	model.alive = calloc(CHURN_KEYS, sizeof(*model.alive));
	if (model.alive == NULL)
		return 1;

	/* Opens the writer on an empty table and a reader beside it. */
	(void)snprintf(path, sizeof(path), "%s/churn.db", dir);
	writer = NULL;
	reader = NULL;
	failed = 1;
	error = ol_db_open(path, OL_DB_WRITE, &writer, &damaged);
	if (error != 0)
		goto done;
	error = ol_db_open(path, 0U, &reader, &damaged);
	if (error != 0)
		goto done;

	/* Runs the rounds: new keys, then deletion of half, then new keys again. */
	for (round = 0U; round < CHURN_ROUNDS; round++) {
		for (step = 0U; step < 3U; step++) {
			error = ol_batch_new(&batch);
			if (error != 0)
				goto done;
			if (step == 1U) {
				error = churn_delete_half(&model, batch);
			} else {
				error = churn_put_new(&model, batch, CHURN_BATCH);
				if (error == 0 && step == 0U)
					error = churn_put_letters(&model, batch, round);
			}
#ifdef OL_DB_TEST_PACK_HOOK
			/* Refuses the memory of the first pack, so a later commit has to try again. */
			if (error == 0 && model.refusals == 0U && model.waste > model.used / 2U && model.waste > CHURN_PACK_FLOOR) {
				churn_pack_deny = 1;
				model.denied = 1;
			}
#endif
			packs = model.packs;
			if (error == 0)
				error = churn_commit(&model, writer, reader, batch);
			if (model.packs != packs && packs == 0U)
				model.first_round = round;
			ol_batch_free(batch);
			if (error != 0) {
				fprintf(stderr, "churn: round %u step %u failed\n", round, step);
				goto done;
			}
		}

		/* The writer, the refreshed reader and a new reader all agree with the model. */
		error = churn_verify(writer, &model);
		if (error != 0) {
			fprintf(stderr, "churn: writer differs after round %u\n", round);
			goto done;
		}
		error = churn_verify(reader, &model);
		if (error != 0) {
			fprintf(stderr, "churn: refreshed reader differs after round %u\n", round);
			goto done;
		}
		fresh = NULL;
		error = ol_db_open(path, 0U, &fresh, &damaged);
		if (error != 0)
			goto done;
		error = churn_verify(fresh, &model);
		ol_db_close(fresh);
		if (error != 0) {
			fprintf(stderr, "churn: new reader differs after round %u\n", round);
			goto done;
		}
	}

	/* A writer opened again reads the same table. */
	ol_db_close(writer);
	writer = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &writer, &damaged);
	if (error != 0 || damaged != 0U)
		goto done;
	error = churn_verify(writer, &model);
	if (error != 0) {
		fprintf(stderr, "churn: reopened writer differs\n");
		goto done;
	}

#ifdef OL_DB_TEST_PACK_HOOK
	/* One pack was refused, and the keys were packed at least once all the same. */
	if (model.refusals != 1U || model.packs == 0U) {
		fprintf(stderr, "churn: %u packs refused, %u made\n", model.refusals, model.packs);
		goto done;
	}
	printf("churn: %u packs (the first in round %u, one refused before), %u keys given out\n",
	       model.packs, model.first_round, model.next);
#endif
	failed = 0;

done:
	ol_db_close(reader);
	ol_db_close(writer);
	free(model.alive);

	/* Reports whether every check held. */
	return failed;
}

#ifdef OL_DB_TEST_PACK_HOOK
/* Records a pack the database is about to make, and refuses it once when asked to. */
int
ol_db_test_pack(
	size_t used,
	size_t waste)
{
	churn_pack_calls++;
	churn_pack_used = used;
	churn_pack_waste = waste;

	/* Refuses the one pack the scenario marked, as if its memory were not there. */
	if (churn_pack_deny != 0) {
		churn_pack_deny = 0;
		return 1;
	}

	/* Lets the pack go on. */
	return 0;
}
#endif

#ifdef OL_DB_TEST_HOOKS

/* Resets all fault-injection counters to passthrough behavior. */
static void
hooks_reset(void)
{
	hook_kill_stage = 0;
	hook_pwrite_fail_at = 0;
	hook_pwrite_partial = 0;
	hook_pwrite_errno = 0;
	hook_pwrite_calls = 0;
	hook_fsync_fail_at = 0;
	hook_fsync_errno = 0;
	hook_fsync_calls = 0;
	hook_fsync_noop = 0;
	hook_ftruncate_fail = 0;
	hook_rename_calls = 0;
}

/* Kills a child with SIGKILL at each of the 6 compaction stages and verifies clean recovery. */
static int
scenario_compact_kill(
	const char *dir)
{
	char base_path[512];
	char sub[512];
	char work[1024];
	char new_path[1024];
	char key_buf[32];
	unsigned char *block;
	struct ol_db *db;
	struct ol_batch *batch;
	struct stat st;
	void *got;
	size_t got_len;
	unsigned damaged;
	pid_t child;
	int status;
	int stage;
	int i;
	int error;

	/* Builds a ~5 MiB DB just below the dead-ratio compaction trigger: 20 x 128 KiB live + 19 x 128 KiB churn. */
	hooks_reset();
	(void)snprintf(base_path, sizeof(base_path), "%s/precompact.db", dir);
	block = malloc(128U * 1024U);
	if (block == NULL)
		return 1;
	error = ol_db_open(base_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		free(block);
		return 1;
	}
	(void)ol_batch_new(&batch);
	for (i = 0; i < 20; i++) {
		(void)snprintf(key_buf, sizeof(key_buf), "live/%02d", i);
		memset(block, (int)('A' + i), 128U * 1024U);
		(void)ol_batch_put(batch, key_buf, block, 128U * 1024U);
	}
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(db);
		free(block);
		return 1;
	}
	for (i = 0; i < 19; i++) {
		(void)ol_batch_new(&batch);
		memset(block, (int)('0' + (i % 10)), 128U * 1024U);
		(void)ol_batch_put(batch, "churn", block, 128U * 1024U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			free(block);
			return 1;
		}
	}
	ol_db_close(db);
	if (hook_rename_calls != 0) {
		fprintf(stderr, "compact_kill: compacted too early during setup\n");
		free(block);
		return 1;
	}

	/* Exercises SIGKILL at every compaction stage 1..6. */
	for (stage = 1; stage <= 6; stage++) {
		(void)snprintf(sub, sizeof(sub), "%s/stage_%d", dir, stage);
		(void)mkdir(sub, 0700);
		(void)snprintf(work, sizeof(work), "%s/data.db", sub);
		(void)snprintf(new_path, sizeof(new_path), "%s/data.db.new", sub);
		error = copy_file(base_path, work);
		if (error != 0) {
			free(block);
			return 1;
		}

		child = fork();
		if (child < 0) {
			free(block);
			return 1;
		}
		if (child == 0) {
			hooks_reset();
			hook_kill_stage = stage;
			error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
			if (error != 0)
				_exit(2);
			for (i = 0; i < 4; i++) {
				(void)ol_batch_new(&batch);
				memset(block, (int)('a' + i), 128U * 1024U);
				(void)ol_batch_put(batch, "churn", block, 128U * 1024U);
				(void)ol_batch_put(batch, "after", "yes", 3U);
				(void)ol_db_commit(db, batch);
				ol_batch_free(batch);
			}
			ol_db_close(db);
			_exit(3);
		}
		if (waitpid(child, &status, 0) < 0 || !WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) {
			fprintf(stderr, "compact_kill: stage=%d child did not die from SIGKILL (status=0x%x)\n",
				stage, status);
			free(block);
			return 1;
		}

		/* Verifies reader sees a clean, unmixed database before writer even reopens. */
		hooks_reset();
		error = ol_db_open(work, 0U, &db, &damaged);
		if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 22U) {
			fprintf(stderr, "compact_kill: stage=%d reader open failed err=%d count=%zu\n",
				stage, error, ol_db_count(db, NULL));
			ol_db_close(db);
			free(block);
			return 1;
		}
		ol_db_close(db);

		/* Reopens writer: cleans up .new, reports damaged=0, all 22 keys intact. */
		error = ol_db_open(work, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 22U) {
			fprintf(stderr, "compact_kill: stage=%d writer reopen failed err=%d damaged=%u count=%zu\n",
				stage, error, damaged, ol_db_count(db, NULL));
			ol_db_close(db);
			free(block);
			return 1;
		}
		if (stat(new_path, &st) == 0 || count_bad_files(sub, "data.db") != 0) {
			fprintf(stderr, "compact_kill: stage=%d leftover .new or .bad-\n", stage);
			ol_db_close(db);
			free(block);
			return 1;
		}
		for (i = 0; i < 20; i++) {
			(void)snprintf(key_buf, sizeof(key_buf), "live/%02d", i);
			error = ol_db_get(db, key_buf, &got, &got_len);
			if (error != 0 || got_len != 128U * 1024U ||
			    ((unsigned char *)got)[0] != (unsigned char)('A' + i) ||
			    ((unsigned char *)got)[128U * 1024U - 1U] != (unsigned char)('A' + i)) {
				fprintf(stderr, "compact_kill: stage=%d key %s corrupted\n", stage, key_buf);
				free(got);
				ol_db_close(db);
				free(block);
				return 1;
			}
			free(got);
		}
		error = ol_db_get(db, "after", &got, &got_len);
		if (error != 0 || got_len != 3U || strcmp((char *)got, "yes") != 0) {
			fprintf(stderr, "compact_kill: stage=%d missing after key\n", stage);
			free(got);
			ol_db_close(db);
			free(block);
			return 1;
		}
		free(got);
		ol_db_close(db);
	}

	free(block);
	return 0;
}

/* Verifies slice-by-8 CRC-32 against the standard check vector and bit-by-bit reference. */
static int
verify_crc32_unit(void)
{
	static const unsigned char check_vec[9] = {
		'1', '2', '3', '4', '5', '6', '7', '8', '9'
	};
	unsigned char small_buf[80];
	unsigned char *big_buf;
	size_t align;
	size_t len;
	size_t pos;
	size_t step;
	uint32_t rng;
	uint32_t got;
	uint32_t expected;
	uint32_t chunked;

	/* Verifies the standard IEEE CRC-32 check value "123456789" -> 0xcbf43926 at every alignment. */
	for (align = 0U; align < 8U; align++) {
		memcpy(small_buf + align, check_vec, sizeof(check_vec));
		got = ol_db_test_crc32_update(0xffffffffU, small_buf + align, sizeof(check_vec)) ^ 0xffffffffU;
		if (got != 0xcbf43926U) {
			fprintf(stderr, "crc_unit: check vector align=%zu got=0x%08x expected=0xcbf43926\n",
				align, got);
			return 1;
		}
	}

	/* Fills a deterministic test buffer and checks all lengths 0..64 x alignments 0..7. */
	rng = 0x13579bdfU;
	for (pos = 0U; pos < sizeof(small_buf); pos++)
		small_buf[pos] = (unsigned char)(next_rand(&rng) & 0xffU);

	for (align = 0U; align < 8U; align++) {
		for (len = 0U; len <= 64U; len++) {
			got = ol_db_test_crc32_update(0xffffffffU, small_buf + align, len);
			expected = ref_crc32_update(0xffffffffU, small_buf + align, len);
			if (got != expected) {
				fprintf(stderr, "crc_unit: len=%zu align=%zu got=0x%08x ref=0x%08x\n",
					len, align, got, expected);
				return 1;
			}
			got = ol_db_test_crc32_update(0x12345678U, small_buf + align, len);
			expected = ref_crc32_update(0x12345678U, small_buf + align, len);
			if (got != expected) {
				fprintf(stderr, "crc_unit: seeded len=%zu align=%zu got=0x%08x ref=0x%08x\n",
					len, align, got, expected);
				return 1;
			}
		}
	}

	/* Allocates 1 MiB + 8 bytes of deterministic pseudo-random data and checks every alignment 0..7. */
	big_buf = malloc(1024U * 1024U + 8U);
	if (big_buf == NULL)
		return 1;
	rng = 0x2468ace1U;
	for (pos = 0U; pos < 1024U * 1024U + 8U; pos++)
		big_buf[pos] = (unsigned char)(next_rand(&rng) & 0xffU);

	for (align = 0U; align < 8U; align++) {
		got = ol_db_test_crc32_update(0xffffffffU, big_buf + align, 1024U * 1024U);
		expected = ref_crc32_update(0xffffffffU, big_buf + align, 1024U * 1024U);
		if (got != expected) {
			fprintf(stderr, "crc_unit: 1MiB align=%zu got=0x%08x ref=0x%08x\n",
				align, got, expected);
			free(big_buf);
			return 1;
		}
	}

	/* Verifies incremental chunked updates across odd chunk sizes match one-shot bit-by-bit CRC-32. */
	chunked = 0xffffffffU;
	pos = 0U;
	step = 1U;
	while (pos < 1024U * 1024U) {
		len = step;
		if (len > 1024U * 1024U - pos)
			len = 1024U * 1024U - pos;
		chunked = ol_db_test_crc32_update(chunked, big_buf + pos, len);
		pos += len;
		step = (step * 3U) % 4099U + 1U;
	}
	expected = ref_crc32_update(0xffffffffU, big_buf, 1024U * 1024U);
	free(big_buf);
	if (chunked != expected) {
		fprintf(stderr, "crc_unit: chunked 1MiB got=0x%08x ref=0x%08x\n", chunked, expected);
		return 1;
	}

	/* Succeeded: all slice-by-8 CRC-32 unit checks matched reference values. */
	return 0;
}

/* Verifies ol_db_watch_wait returns EIO when fsync or ftruncate breaks the owning handle. */
static int
verify_watch_wait_broken_hooks(
	const char *dir)
{
	char sub[512];
	char path[1024];
	struct ol_db *db;
	struct ol_db_watch *watch;
	struct ol_db_changes ch;
	struct ol_batch *batch;
	struct broken_watch_ctx ctx;
	struct timespec nap;
	pthread_t waiter;
	uint64_t t0;
	unsigned damaged;
	int wait_res;
	int error;

	/* Creates an isolated directory for broken-handle watcher hook tests. */
	(void)snprintf(sub, sizeof(sub), "%s/watch_broken_hooks", dir);
	(void)mkdir(sub, 0700);

	/* Subtest A: fsync EIO before wait -> wait(0), wait(1000) and wait(-1) return EIO immediately. */
	hooks_reset();
	(void)snprintf(path, sizeof(path), "%s/fsync_before.db", sub);
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	watch = NULL;
	error = ol_db_watch_open(db, &watch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(watch, &ch);
	ol_db_changes_clear(&ch);

	/* Breaks the handle by failing fsync on the next commit. */
	hooks_reset();
	hook_fsync_fail_at = 1;
	hook_fsync_errno = EIO;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k/fail", "v", 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	hooks_reset();
	if (error != EIO) {
		ol_db_watch_close(watch);
		ol_db_close(db);
		return 1;
	}

	/* Checks immediate, bounded and unbounded waits all report EIO without blocking. */
	wait_res = ol_db_watch_wait(watch, 0);
	if (wait_res != EIO) {
		fprintf(stderr, "watch_broken_hooks: subtest A wait(0) got %d expected EIO\n", wait_res);
		ol_db_watch_close(watch);
		ol_db_close(db);
		return 1;
	}
	wait_res = ol_db_watch_wait(watch, 1000);
	if (wait_res != EIO) {
		fprintf(stderr, "watch_broken_hooks: subtest A wait(1000) got %d expected EIO\n", wait_res);
		ol_db_watch_close(watch);
		ol_db_close(db);
		return 1;
	}
	wait_res = ol_db_watch_wait(watch, -1);
	ol_db_watch_close(watch);
	ol_db_close(db);
	if (wait_res != EIO) {
		fprintf(stderr, "watch_broken_hooks: subtest A wait(-1) got %d expected EIO\n", wait_res);
		return 1;
	}

	/* Subtest B: fsync EIO while a thread is already blocked in wait(-1) -> wakes promptly with EIO. */
	hooks_reset();
	(void)snprintf(path, sizeof(path), "%s/fsync_blocked.db", sub);
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	watch = NULL;
	error = ol_db_watch_open(db, &watch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(watch, &ch);
	ol_db_changes_clear(&ch);

	/* Launches a waiter thread blocked in an unbounded wait. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.watch = watch;
	ctx.timeout_ms = -1;
	error = pthread_create(&waiter, NULL, broken_watch_waiter, &ctx);
	if (error != 0) {
		ol_db_watch_close(watch);
		ol_db_close(db);
		return 1;
	}
	nap.tv_sec = 0;
	nap.tv_nsec = 30000000L;
	(void)nanosleep(&nap, NULL);

	/* Fails fsync on commit to break the handle and wake the waiter. */
	hooks_reset();
	hook_fsync_fail_at = 1;
	hook_fsync_errno = EIO;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k/wake", "v", 1U);
	t0 = now_ms();
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	hooks_reset();
	if (error != EIO) {
		ol_db_watch_stop(watch);
		(void)pthread_join(waiter, NULL);
		ol_db_watch_close(watch);
		ol_db_close(db);
		return 1;
	}
	(void)pthread_join(waiter, NULL);
	ol_db_watch_close(watch);
	ol_db_close(db);
	if (ctx.wait_result != EIO || ctx.done_ms - t0 > 200ULL) {
		fprintf(stderr, "watch_broken_hooks: subtest B got %d dt=%llu expected EIO\n",
			ctx.wait_result, (unsigned long long)(ctx.done_ms - t0));
		return 1;
	}

	/* Subtest C: partial pwrite + ftruncate failure breaks the handle -> wait(-1) returns EIO. */
	hooks_reset();
	(void)snprintf(path, sizeof(path), "%s/trunc_fail.db", sub);
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	watch = NULL;
	error = ol_db_watch_open(db, &watch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	(void)ol_db_watch_take(watch, &ch);
	ol_db_changes_clear(&ch);

	/* Breaks the handle via failed ftruncate rollback after partial pwrite. */
	hooks_reset();
	hook_pwrite_fail_at = 1;
	hook_pwrite_partial = 1;
	hook_pwrite_errno = ENOSPC;
	hook_ftruncate_fail = 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k/trunc", "payload", 7U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	hooks_reset();
	if (error != EIO) {
		ol_db_watch_close(watch);
		ol_db_close(db);
		return 1;
	}
	wait_res = ol_db_watch_wait(watch, -1);
	ol_db_watch_close(watch);
	ol_db_close(db);
	if (wait_res != EIO) {
		fprintf(stderr, "watch_broken_hooks: subtest C wait(-1) got %d expected EIO\n", wait_res);
		return 1;
	}

	/* Subtest D: handle breaks while initial all=1 is still undrained -> wait(-1) returns EIO immediately. */
	hooks_reset();
	(void)snprintf(path, sizeof(path), "%s/pending_broken.db", sub);
	db = NULL;
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	watch = NULL;
	error = ol_db_watch_open(db, &watch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}
	hooks_reset();
	hook_fsync_fail_at = 1;
	hook_fsync_errno = EIO;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k/pend", "v", 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	hooks_reset();
	if (error != EIO) {
		ol_db_watch_close(watch);
		ol_db_close(db);
		return 1;
	}
	wait_res = ol_db_watch_wait(watch, -1);
	ol_db_watch_close(watch);
	ol_db_close(db);
	if (wait_res != EIO) {
		fprintf(stderr, "watch_broken_hooks: subtest D wait(-1) got %d expected EIO\n", wait_res);
		return 1;
	}

	/* Succeeded: all broken-handle watcher hook checks reported EIO. */
	return 0;
}

/* Exercises injected ENOSPC and EIO on pwrite, fsync, ftruncate, backup copy and compaction. */
static int
scenario_faults(
	const char *dir)
{
	char path[512];
	char bad_path[512];
	char comp_path[512];
	char new_path[512];
	unsigned char *orig;
	unsigned char *after_bytes;
	unsigned char *block;
	size_t orig_size;
	size_t after_size;
	struct stat st;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	unsigned damaged;
	int i;
	int error;

	/* Case 0: Direct slice-by-8 CRC-32 verification across lengths, alignments and 1 MiB. */
	error = verify_crc32_unit();
	if (error != 0)
		return 1;

	/* Case 1: Partial pwrite fails with ENOSPC -> ftruncate reverts, handle remains usable. */
	hooks_reset();
	(void)snprintf(path, sizeof(path), "%s/f1.db", dir);
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k1", "v1", 2U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(db);
		return 1;
	}

	hooks_reset();
	hook_pwrite_fail_at = 1;
	hook_pwrite_partial = 1;
	hook_pwrite_errno = ENOSPC;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k2_fail", "should_not_persist", 18U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != ENOSPC) {
		fprintf(stderr, "faults: partial pwrite expected ENOSPC got %d\n", error);
		ol_db_close(db);
		return 1;
	}

	/* Handle must remain usable after rolled-back ENOSPC. */
	hooks_reset();
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k3_ok", "v3", 2U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		fprintf(stderr, "faults: commit after ENOSPC failed err=%d\n", error);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Reopens and verifies only commits that returned 0 exist. */
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 2U ||
	    ol_db_get(db, "k2_fail", &got, &got_len) != ENOENT) {
		fprintf(stderr, "faults: reopen after ENOSPC mismatch\n");
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* Case 2: pwrite fails AND ftruncate fails -> handle permanently EIO, reopen recovers. */
	hooks_reset();
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	hook_pwrite_fail_at = 1;
	hook_pwrite_partial = 1;
	hook_pwrite_errno = ENOSPC;
	hook_ftruncate_fail = 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k4_truncfail", "bad", 3U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != EIO) {
		fprintf(stderr, "faults: ftruncate failure expected EIO got %d\n", error);
		ol_db_close(db);
		return 1;
	}
	hooks_reset();
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k5_after_broken", "x", 1U);
	if (ol_db_commit(db, batch) != EIO || ol_db_get(db, "k1", &got, &got_len) != EIO) {
		fprintf(stderr, "faults: broken handle did not stay EIO\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	ol_batch_free(batch);
	ol_db_close(db);

	/* Reopening truncates the partial tail cleanly and keeps only 0-returning commits. */
	error = ol_db_open(path, OL_DB_WRITE, &db, &damaged);
	if (error != 0 || damaged != 0U || ol_db_count(db, NULL) != 2U ||
	    ol_db_get(db, "k4_truncfail", &got, &got_len) != ENOENT) {
		fprintf(stderr, "faults: reopen after ftruncate failure mismatch\n");
		ol_db_close(db);
		return 1;
	}

	/* Case 3: fsync fails with EIO -> commit returns EIO and handle stays permanently EIO. */
	hooks_reset();
	hook_fsync_fail_at = 1;
	hook_fsync_errno = EIO;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k6_fsyncfail", "x", 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != EIO) {
		fprintf(stderr, "faults: fsync failure expected EIO got %d\n", error);
		ol_db_close(db);
		return 1;
	}
	hooks_reset();
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k7_after_fsync", "x", 1U);
	if (ol_db_commit(db, batch) != EIO || ol_db_get(db, "k1", &got, &got_len) != EIO) {
		fprintf(stderr, "faults: handle after fsync failure did not stay EIO\n");
		ol_batch_free(batch);
		ol_db_close(db);
		return 1;
	}
	ol_batch_free(batch);
	ol_db_close(db);

	/* Case 4: ENOSPC while copying damaged file to .bad- -> returns ENOSPC, original unchanged. */
	(void)snprintf(bad_path, sizeof(bad_path), "%s/bad_enospc.db", dir);
	hooks_reset();
	error = ol_db_open(bad_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "a", "1", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "b", "2", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);

	error = read_entire_file(bad_path, &orig, &orig_size);
	if (error != 0)
		return 1;
	orig[0] ^= 0xffU;
	(void)write_entire_file(bad_path, orig, orig_size);

	hooks_reset();
	hook_pwrite_fail_at = 1;
	hook_pwrite_errno = ENOSPC;
	db = NULL;
	error = ol_db_open(bad_path, OL_DB_WRITE, &db, &damaged);
	if (error != ENOSPC || db != NULL) {
		fprintf(stderr, "faults: backup ENOSPC expected ENOSPC got %d\n", error);
		ol_db_close(db);
		free(orig);
		return 1;
	}
	error = read_entire_file(bad_path, &after_bytes, &after_size);
	if (error != 0 || after_size != orig_size || memcmp(orig, after_bytes, orig_size) != 0) {
		fprintf(stderr, "faults: original file modified after backup ENOSPC\n");
		free(after_bytes);
		free(orig);
		return 1;
	}
	free(after_bytes);
	free(orig);

	/* Case 5: ENOSPC during compaction -> commit succeeds, .new removed, backoff 4 MiB works. */
	(void)snprintf(comp_path, sizeof(comp_path), "%s/comp_fail.db", dir);
	(void)snprintf(new_path, sizeof(new_path), "%s/comp_fail.db.new", dir);
	hooks_reset();
	block = malloc(256U * 1024U);
	if (block == NULL)
		return 1;
	memset(block, 'Z', 256U * 1024U);
	error = ol_db_open(comp_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0) {
		free(block);
		return 1;
	}

	/* Writes 15 x 256 KiB overwrites (~3.75 MiB, just below > 4 MiB threshold). */
	for (i = 0; i < 15; i++) {
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, "churn", block, 256U * 1024U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			free(block);
			return 1;
		}
	}

	/* Commit 16 triggers compaction; fail the 2nd pwrite (inside compaction's .new write). */
	hooks_reset();
	hook_pwrite_fail_at = 2;
	hook_pwrite_errno = ENOSPC;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "churn", block, 256U * 1024U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || stat(new_path, &st) == 0 || hook_rename_calls != 0) {
		fprintf(stderr, "faults: compaction ENOSPC did not clean up and continue err=%d\n", error);
		ol_db_close(db);
		free(block);
		return 1;
	}

	/* Next commit grows < 4 MiB -> must NOT retry compaction yet (rename_calls stays 0). */
	hooks_reset();
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "churn", block, 256U * 1024U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || hook_rename_calls != 0) {
		fprintf(stderr, "faults: compaction retried before 4 MiB growth\n");
		ol_db_close(db);
		free(block);
		return 1;
	}

	/* Growing by another 4 MiB (16 more 256 KiB commits) must trigger compaction and succeed. */
	for (i = 0; i < 16; i++) {
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, "churn", block, 256U * 1024U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			free(block);
			return 1;
		}
	}
	if (hook_rename_calls == 0) {
		fprintf(stderr, "faults: compaction did not retry after 4 MiB growth\n");
		ol_db_close(db);
		free(block);
		return 1;
	}
	ol_db_close(db);
	free(block);

	/* Case 6: Broken writer handle wakes watchers and makes ol_db_watch_wait return EIO immediately. */
	error = verify_watch_wait_broken_hooks(dir);
	if (error != 0)
		return 1;

	/* Succeeded: all fault-injection cases passed. */
	return 0;
}

#endif

/* Tests newer format version rejection (ENOTSUP) with full directory immutability. */
static int
scenario_version(
	const char *dir)
{
	char src_path[512];
	char sub[512];
	char db_path[1024];
	char sib_new[1024];
	char sib_dmg[1024];
	char sib_bad[1024];
	unsigned char *src_bytes;
	unsigned char *mut_bytes;
	unsigned char *check_bytes;
	size_t src_size;
	size_t mut_size;
	size_t check_size;
	struct ol_db *db;
	struct ol_db *reader;
	struct ol_batch *batch;
	DIR *d;
	struct dirent *e;
	void *got;
	size_t got_len;
	unsigned damaged;
	unsigned changed;
	int entry_count;
	int c;
	int error;

	/* Creates a valid 2-commit baseline OLDB0001 file. */
	(void)snprintf(src_path, sizeof(src_path), "%s/src.db", dir);
	db = NULL;
	error = ol_db_open(src_path, OL_DB_WRITE, &db, &damaged);
	if (error != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k/1", "hello", 5U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	if (error != 0)
		return 1;
	if (read_entire_file(src_path, &src_bytes, &src_size) != 0)
		return 1;
	mut_bytes = malloc(src_size);
	if (mut_bytes == NULL) {
		free(src_bytes);
		return 1;
	}

	/*
	 * Tests 6 newer-version layouts that must return ENOTSUP without touching anything:
	 *   0: both copies OLDB0002
	 *   1: both copies OLDB9999
	 *   2: copy 0 OLDB0002, copy 1 garbage
	 *   3: copy 0 garbage, copy 1 OLDB9999
	 *   4: short 8-byte file "OLDB0002"
	 *   5: short 20-byte file "OLDB9999" + 12 bytes
	 */
	for (c = 0; c < 6; c++) {
		(void)snprintf(sub, sizeof(sub), "%s/ver_%d", dir, c);
		(void)mkdir(sub, 0700);
		(void)snprintf(db_path, sizeof(db_path), "%s/data.db", sub);
		(void)snprintf(sib_new, sizeof(sib_new), "%s/data.db.new", sub);
		(void)snprintf(sib_dmg, sizeof(sib_dmg), "%s/data.db.damaged", sub);
		(void)snprintf(sib_bad, sizeof(sib_bad), "%s/data.db.bad-123", sub);

		memcpy(mut_bytes, src_bytes, src_size);
		mut_size = src_size;
		if (c == 0) {
			memcpy(mut_bytes, "OLDB0002", 8U);
			memcpy(mut_bytes + 16U, "OLDB0002", 8U);
		} else if (c == 1) {
			memcpy(mut_bytes, "OLDB9999", 8U);
			memcpy(mut_bytes + 16U, "OLDB9999", 8U);
		} else if (c == 2) {
			memcpy(mut_bytes, "OLDB0002", 8U);
			memset(mut_bytes + 16U, 0x55, 16U);
		} else if (c == 3) {
			memset(mut_bytes, 0xaa, 16U);
			memcpy(mut_bytes + 16U, "OLDB9999", 8U);
		} else if (c == 4) {
			memcpy(mut_bytes, "OLDB0002", 8U);
			mut_size = 8U;
		} else {
			memcpy(mut_bytes, "OLDB9999", 8U);
			memset(mut_bytes + 8U, 0x33, 12U);
			mut_size = 20U;
		}
		if (write_entire_file(db_path, mut_bytes, mut_size) != 0 ||
		    write_entire_file(sib_new, (const unsigned char *)"KEEPNEW", 7U) != 0 ||
		    write_entire_file(sib_dmg, (const unsigned char *)"KEEPDMG", 7U) != 0 ||
		    write_entire_file(sib_bad, (const unsigned char *)"KEEPBAD", 7U) != 0) {
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}

		/* Both writer and reader must return ENOTSUP with damaged=0. */
		db = NULL;
		damaged = 99U;
		error = ol_db_open(db_path, OL_DB_WRITE, &db, &damaged);
		if (error != ENOTSUP || db != NULL || damaged != 0U) {
			fprintf(stderr, "version: case %d writer err=%d dm=%u\n", c, error, damaged);
			ol_db_close(db);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		db = NULL;
		damaged = 99U;
		error = ol_db_open(db_path, 0U, &db, &damaged);
		if (error != ENOTSUP || db != NULL || damaged != 0U) {
			fprintf(stderr, "version: case %d reader err=%d dm=%u\n", c, error, damaged);
			ol_db_close(db);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}

		/* Verifies exact 4 files remain in directory with identical byte contents. */
		entry_count = 0;
		d = opendir(sub);
		if (d == NULL) {
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		for (;;) {
			e = readdir(d);
			if (e == NULL)
				break;
			if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
				continue;
			entry_count++;
		}
		(void)closedir(d);
		if (entry_count != 4) {
			fprintf(stderr, "version: case %d dir entry count=%d expected 4\n", c, entry_count);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		if (read_entire_file(db_path, &check_bytes, &check_size) != 0 ||
		    check_size != mut_size || memcmp(check_bytes, mut_bytes, mut_size) != 0) {
			fprintf(stderr, "version: case %d data.db modified\n", c);
			free(check_bytes);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		free(check_bytes);
		if (read_entire_file(sib_new, &check_bytes, &check_size) != 0 ||
		    check_size != 7U || memcmp(check_bytes, "KEEPNEW", 7U) != 0) {
			fprintf(stderr, "version: case %d .new modified or deleted\n", c);
			free(check_bytes);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		free(check_bytes);
		if (read_entire_file(sib_dmg, &check_bytes, &check_size) != 0 ||
		    check_size != 7U || memcmp(check_bytes, "KEEPDMG", 7U) != 0) {
			fprintf(stderr, "version: case %d .damaged modified\n", c);
			free(check_bytes);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		free(check_bytes);
		if (read_entire_file(sib_bad, &check_bytes, &check_size) != 0 ||
		    check_size != 7U || memcmp(check_bytes, "KEEPBAD", 7U) != 0) {
			fprintf(stderr, "version: case %d .bad- modified\n", c);
			free(check_bytes);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		free(check_bytes);
	}

	/* Reader refresh hitting a replaced OLDB0002 file returns ENOTSUP and stays readable. */
	(void)snprintf(sub, sizeof(sub), "%s/ver_refresh", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(db_path, sizeof(db_path), "%s/data.db", sub);
	(void)snprintf(sib_new, sizeof(sib_new), "%s/v2.db", sub);
	if (write_entire_file(db_path, src_bytes, src_size) != 0) {
		free(mut_bytes);
		free(src_bytes);
		return 1;
	}
	reader = NULL;
	if (ol_db_open(db_path, 0U, &reader, &damaged) != 0) {
		free(mut_bytes);
		free(src_bytes);
		return 1;
	}
	memcpy(mut_bytes, src_bytes, src_size);
	memcpy(mut_bytes, "OLDB0002", 8U);
	memcpy(mut_bytes + 16U, "OLDB0002", 8U);
	if (write_entire_file(sib_new, mut_bytes, src_size) != 0 || rename(sib_new, db_path) != 0) {
		ol_db_close(reader);
		free(mut_bytes);
		free(src_bytes);
		return 1;
	}
	changed = 99U;
	error = ol_db_refresh(reader, &changed);
	if (error != ENOTSUP || changed != 0U) {
		fprintf(stderr, "version: refresh expected ENOTSUP got %d changed=%u\n", error, changed);
		ol_db_close(reader);
		free(mut_bytes);
		free(src_bytes);
		return 1;
	}
	got = NULL;
	got_len = 0U;
	if (ol_db_get(reader, "k/1", &got, &got_len) != 0 || strcmp((char *)got, "hello") != 0) {
		fprintf(stderr, "version: reader lost old view after ENOTSUP refresh\n");
		free(got);
		ol_db_close(reader);
		free(mut_bytes);
		free(src_bytes);
		return 1;
	}
	free(got);
	ol_db_close(reader);

	/* One copy OLDB0001 and the other copy OLDB0002 -> treated as damaged v1 and recovered. */
	for (c = 0; c < 2; c++) {
		(void)snprintf(sub, sizeof(sub), "%s/ver_half_%d", dir, c);
		(void)mkdir(sub, 0700);
		(void)snprintf(db_path, sizeof(db_path), "%s/data.db", sub);
		memcpy(mut_bytes, src_bytes, src_size);
		if (c == 0)
			memcpy(mut_bytes + 16U, "OLDB0002", 8U);
		else
			memcpy(mut_bytes, "OLDB0002", 8U);
		if (write_entire_file(db_path, mut_bytes, src_size) != 0) {
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		db = NULL;
		damaged = 0U;
		error = ol_db_open(db_path, OL_DB_WRITE, &db, &damaged);
		if (error != 0 || damaged != 1U || ol_db_count(db, NULL) != 1U) {
			fprintf(stderr, "version: half-v1 case %d err=%d dm=%u count=%zu\n",
				c, error, damaged, db != NULL ? ol_db_count(db, NULL) : 0U);
			ol_db_close(db);
			free(mut_bytes);
			free(src_bytes);
			return 1;
		}
		ol_db_close(db);
	}

	free(mut_bytes);
	free(src_bytes);
	return 0;
}

/* A file that is no table is an error to a reader, not an empty table, until the writer has put a table there; the writer keeps its bytes. */
static int
verify_reader_refuses_garbage(
	const char *dir)
{
	unsigned char garbage[4096];
	unsigned char *now;
	struct ol_db *reader;
	struct ol_db *writer;
	size_t size;
	size_t i;
	uint32_t seed;
	unsigned damaged;
	unsigned changed;
	char path[1024];
	int same;
	int error;

	/* Bytes that carry no header. */
	seed = 77U;
	for (i = 0U; i < sizeof(garbage); i++)
		garbage[i] = (unsigned char)next_rand(&seed);
	(void)snprintf(path, sizeof(path), "%s/garbage", dir);
	(void)mkdir(path, 0700);
	(void)snprintf(path, sizeof(path), "%s/garbage/data.db", dir);
	reader = NULL;
	writer = NULL;

	/* A reader that has the file open since it was empty. */
	if (write_entire_file(path, garbage, 0U) != 0 || ol_db_open(path, 0U, &reader, NULL) != 0)
		return 1;
	if (write_entire_file(path, garbage, sizeof(garbage)) != 0)
		return 1;
	error = ol_db_refresh(reader, &changed);
	ol_db_close(reader);
	if (error != EBADMSG) {
		fprintf(stderr, "garbage: reader refresh err=%d\n", error);
		return 1;
	}

	/* One that opens it now, which leaves the file as it is. */
	reader = NULL;
	error = ol_db_open(path, 0U, &reader, NULL);
	if (error != EBADMSG || reader != NULL) {
		fprintf(stderr, "garbage: reader open err=%d\n", error);
		ol_db_close(reader);
		return 1;
	}
	if (read_entire_file(path, &now, &size) != 0)
		return 1;
	same = size == sizeof(garbage) && memcmp(now, garbage, size) == 0;
	free(now);
	if (!same)
		return 1;

	/* The writer says the damage, keeps the bytes, and a reader reads again. */
	error = ol_db_open(path, OL_DB_WRITE, &writer, &damaged);
	if (error != 0 || damaged != 1U || ol_db_count(writer, "") != 0U)
		return 1;
	ol_db_close(writer);
	(void)snprintf(path, sizeof(path), "%s/garbage", dir);
	if (count_bad_files(path, "data.db") != 1)
		return 1;
	(void)snprintf(path, sizeof(path), "%s/garbage/data.db", dir);
	reader = NULL;
	error = ol_db_open(path, 0U, &reader, NULL);
	ol_db_close(reader);
	return error;
}

/* Exercises N1, N3, N4, N6, N7 and N8 edge-case fixes. */
static int
scenario_edge_fixes(
	const char *dir)
{
	char sub[512];
	char path[1024];
	char bad_path[1024];
	char key[64];
	unsigned char zero32[32];
	unsigned char garbage64[64];
	unsigned char *bytes;
	unsigned char *bad_bytes;
	unsigned char *churn;
	size_t size;
	size_t bad_size;
	size_t off1;
	size_t off2;
	size_t page_off;
	struct stat st0;
	struct stat st1;
	struct ol_db *db;
	struct ol_db *db2;
	struct ol_db *reader;
	struct ol_batch *batch;
	DIR *d;
	struct dirent *e;
	void *got;
	size_t got_len;
	unsigned damaged;
	unsigned changed;
	int found_own_bad;
	int hit_eio;
	int wfd;
	int i;
	int error;

	/* A file that is no table at all. */
	error = verify_reader_refuses_garbage(dir);
	if (error != 0) {
		fprintf(stderr, "edge_fixes: a reader of garbage\n");
		return 1;
	}

	/* N1a: 200-entry DB with last 4 KiB flipped -> damaged = 1. */
	(void)snprintf(sub, sizeof(sub), "%s/n1_4k", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub);
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
		return 1;
	for (i = 0; i < 200; i++) {
		(void)snprintf(key, sizeof(key), "q/%03d", i);
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, key, "value-of-the-change-which-is-about-this-long", 44U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error != 0) {
			ol_db_close(db);
			return 1;
		}
	}
	ol_db_close(db);
	if (read_entire_file(path, &bytes, &size) != 0)
		return 1;
	page_off = (size / 4096U) * 4096U;
	for (i = (int)page_off; i < (int)size; i++)
		bytes[i] ^= 0x5aU;
	(void)write_entire_file(path, bytes, size);
	free(bytes);
	db = NULL;
	damaged = 0U;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 1U) {
		fprintf(stderr, "edge [N1_4k]: expected damaged=1 got %u\n", damaged);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* N1b: last 2 frames each have 1 byte of value flipped -> damaged = 1; last 1 only -> 0. */
	(void)snprintf(sub, sizeof(sub), "%s/n1_2f", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub);
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "q/0", "0", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)stat(path, &st0);
	off1 = (size_t)st0.st_size;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "q/a", "1", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)stat(path, &st0);
	off2 = (size_t)st0.st_size;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "q/b", "2", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	if (read_entire_file(path, &bytes, &size) != 0)
		return 1;
	bytes[off1 + 35U] ^= 0x5aU;
	bytes[off2 + 35U] ^= 0x5aU;
	(void)write_entire_file(path, bytes, size);
	free(bytes);
	db = NULL;
	damaged = 0U;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 1U || ol_db_count(db, NULL) != 1U) {
		fprintf(stderr, "edge [N1_2f]: expected damaged=1 count=1 got dm=%u\n", damaged);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	(void)snprintf(sub, sizeof(sub), "%s/n1_1f", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub);
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "q/0", "0", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)stat(path, &st0);
	off1 = (size_t)st0.st_size;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "q/last", "9", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	if (read_entire_file(path, &bytes, &size) != 0)
		return 1;
	bytes[off1 + 36U] ^= 0x5aU;
	(void)write_entire_file(path, bytes, size);
	free(bytes);
	db = NULL;
	damaged = 99U;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 0U ||
	    count_bad_files(sub, "data.db") != 0) {
		fprintf(stderr, "edge [N1_1f]: expected clean truncate got dm=%u\n", damaged);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* N3: 3 future-timestamp .bad- files present -> newly created .bad- is retained (total 3). */
	(void)snprintf(sub, sizeof(sub), "%s/n3_clock", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub);
	for (i = 0; i < 3; i++) {
		(void)snprintf(bad_path, sizeof(bad_path), "%s/data.db.bad-999999990%d", sub, i);
		(void)write_entire_file(bad_path, (const unsigned char *)"OLD", 3U);
	}
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "q/1", "x", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "q/2", "y", 1U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	if (read_entire_file(path, &bytes, &size) != 0)
		return 1;
	bytes[40] ^= 0x5aU;
	(void)write_entire_file(path, bytes, size);
	db = NULL;
	damaged = 0U;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 1U) {
		free(bytes);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);
	if (count_bad_files(sub, "data.db") != 3) {
		fprintf(stderr, "edge [N3]: expected 3 .bad- files got %d\n", count_bad_files(sub, "data.db"));
		free(bytes);
		return 1;
	}
	found_own_bad = 0;
	d = opendir(sub);
	if (d != NULL) {
		for (;;) {
			e = readdir(d);
			if (e == NULL)
				break;
			if (strncmp(e->d_name, "data.db.bad-", 12U) == 0 &&
			    strncmp(e->d_name, "data.db.bad-99999999", 20U) != 0) {
				(void)snprintf(bad_path, sizeof(bad_path), "%s/%s", sub, e->d_name);
				if (read_entire_file(bad_path, &bad_bytes, &bad_size) == 0) {
					if (bad_size == size && memcmp(bad_bytes, bytes, size) == 0)
						found_own_bad = 1;
					free(bad_bytes);
				}
			}
		}
		(void)closedir(d);
	}
	free(bytes);
	if (found_own_bad == 0) {
		fprintf(stderr, "edge [N3]: newly created .bad- file was pruned away\n");
		return 1;
	}

	/* N4: corrupt 1 byte of a value on disk before compaction -> commit EIO, file intact, reopen damaged=1. */
	(void)snprintf(sub, sizeof(sub), "%s/n4_compcrc", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub);
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0)
		return 1;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "i/1", "AAAAAAAA", 8U);
	(void)ol_db_commit(db, batch);
	ol_batch_free(batch);
	(void)stat(path, &st0);
	if (read_entire_file(path, &bytes, &size) != 0) {
		ol_db_close(db);
		return 1;
	}
	bytes[32U + 24U + 8U + 3U] ^= 0x5aU;
	wfd = open(path, O_RDWR | O_CLOEXEC);
	if (wfd < 0 || pwrite(wfd, bytes + 32U + 24U + 8U + 3U, 1U, 32 + 24 + 8 + 3) != 1) {
		if (wfd >= 0)
			(void)close(wfd);
		free(bytes);
		ol_db_close(db);
		return 1;
	}
	(void)close(wfd);
	free(bytes);

	churn = malloc(256U * 1024U);
	if (churn == NULL) {
		ol_db_close(db);
		return 1;
	}
	memset(churn, 'X', 256U * 1024U);
	hit_eio = 0;
	for (i = 0; i < 24; i++) {
		(void)ol_batch_new(&batch);
		(void)ol_batch_put(batch, "churn", churn, 256U * 1024U);
		error = ol_db_commit(db, batch);
		ol_batch_free(batch);
		if (error == EIO) {
			hit_eio = 1;
			break;
		}
		if (error != 0) {
			free(churn);
			ol_db_close(db);
			return 1;
		}
	}
	free(churn);
	if (hit_eio == 0 || stat(path, &st1) != 0 || st1.st_ino != st0.st_ino) {
		fprintf(stderr, "edge [N4]: expected compaction EIO without rewrite (hit=%d)\n", hit_eio);
		ol_db_close(db);
		return 1;
	}
	if (read_entire_file(path, &bytes, &size) != 0) {
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	db = NULL;
	damaged = 0U;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 1U) {
		fprintf(stderr, "edge [N4]: reopen expected damaged=1 got %u\n", damaged);
		free(bytes);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);
	found_own_bad = 0;
	d = opendir(sub);
	if (d != NULL) {
		for (;;) {
			e = readdir(d);
			if (e == NULL)
				break;
			if (strncmp(e->d_name, "data.db.bad-", 12U) == 0) {
				(void)snprintf(bad_path, sizeof(bad_path), "%s/%s", sub, e->d_name);
				if (read_entire_file(bad_path, &bad_bytes, &bad_size) == 0) {
					if (bad_size == size && memcmp(bad_bytes, bytes, size) == 0)
						found_own_bad = 1;
					free(bad_bytes);
				}
			}
		}
		(void)closedir(d);
	}
	free(bytes);
	if (found_own_bad == 0) {
		fprintf(stderr, "edge [N4]: .bad- did not match original un-compacted file\n");
		return 1;
	}

	/* N6: Two writers open -> second writer's commit returns EIO and first commit survives. */
	(void)snprintf(sub, sizeof(sub), "%s/n6_twowriters", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub);
	db = NULL;
	db2 = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 ||
	    ol_db_open(path, OL_DB_WRITE, &db2, &damaged) != 0) {
		ol_db_close(db);
		ol_db_close(db2);
		return 1;
	}
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "q/A", "aaaa", 4U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(db);
		ol_db_close(db2);
		return 1;
	}
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "q/B", "bbbb", 4U);
	error = ol_db_commit(db2, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	ol_db_close(db2);
	if (error != EIO) {
		fprintf(stderr, "edge [N6]: second writer commit expected EIO got %d\n", error);
		return 1;
	}
	db = NULL;
	damaged = 99U;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 0U ||
	    ol_db_count(db, NULL) != 1U ||
	    ol_db_get(db, "q/A", &got, &got_len) != 0 || strcmp((char *)got, "aaaa") != 0) {
		fprintf(stderr, "edge [N6]: reopen after two writers mismatch\n");
		free(got);
		ol_db_close(db);
		return 1;
	}
	free(got);
	if (ol_db_get(db, "q/B", &got, &got_len) != ENOENT) {
		fprintf(stderr, "edge [N6]: q/B unexpectedly persisted\n");
		free(got);
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* N7: 32-byte all-zero file opens cleanly with damaged=0 and no .bad-. */
	(void)snprintf(sub, sizeof(sub), "%s/n7_zero32", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub);
	memset(zero32, 0, sizeof(zero32));
	if (write_entire_file(path, zero32, sizeof(zero32)) != 0)
		return 1;
	db = NULL;
	damaged = 99U;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 0U ||
	    ol_db_count(db, NULL) != 0U || count_bad_files(sub, "data.db") != 0) {
		fprintf(stderr, "edge [N7]: 32-byte zero file failed dm=%u bad=%d\n",
			damaged, count_bad_files(sub, "data.db"));
		ol_db_close(db);
		return 1;
	}
	ol_db_close(db);

	/* N8: a reader's refresh on an unreadable header is an error, with nothing changed, until the writer repairs it. */
	(void)snprintf(sub, sizeof(sub), "%s/n8_badhdr", dir);
	(void)mkdir(sub, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", sub);
	memset(garbage64, 0x77, sizeof(garbage64));
	if (write_entire_file(path, garbage64, 0U) != 0)
		return 1;
	reader = NULL;
	if (ol_db_open(path, 0U, &reader, &damaged) != 0)
		return 1;
	if (write_entire_file(path, garbage64, sizeof(garbage64)) != 0)
		return 1;
	for (i = 0; i < 3; i++) {
		changed = 99U;
		error = ol_db_refresh(reader, &changed);
		if (error != EBADMSG || changed != 0U) {
			fprintf(stderr, "edge [N8]: refresh %d err=%d changed=%u expected EBADMSG\n",
				i, error, changed);
			ol_db_close(reader);
			return 1;
		}
	}
	db = NULL;
	if (ol_db_open(path, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 1U) {
		ol_db_close(db);
		ol_db_close(reader);
		return 1;
	}
	ol_db_close(db);
	changed = 99U;
	if (ol_db_refresh(reader, &changed) != 0 || changed != 1U) {
		fprintf(stderr, "edge [N8]: refresh after repair expected changed=1 got %u\n", changed);
		ol_db_close(reader);
		return 1;
	}
	changed = 99U;
	if (ol_db_refresh(reader, &changed) != 0 || changed != 0U) {
		fprintf(stderr, "edge [N8]: second refresh after repair expected changed=0 got %u\n", changed);
		ol_db_close(reader);
		return 1;
	}
	ol_db_close(reader);

	/* Verifies pre-existing bit-by-bit DB compatibility and on-disk CRC-32 equivalence. */
	error = verify_crc32_compat(dir);
	if (error != 0)
		return 1;

	/* Verifies broken handle via fstat mismatch wakes blocked ol_db_watch_wait with EIO. */
	error = verify_watch_wait_broken_fstat(dir);
	if (error != 0)
		return 1;

	/* Succeeded: all edge-case checks passed. */
	return 0;
}

/* Exercises N9: exact OL_DB_FILE_MAX, +1 overflow, and compaction exceeding OL_DB_FILE_MAX. */
static int
scenario_file_max(
	const char *dir)
{
	char path1[512];
	char path2[512];
	char new_path[512];
	unsigned char *buf;
	struct stat st0;
	struct stat st1;
	struct ol_db *db;
	struct ol_batch *batch;
	void *got;
	size_t got_len;
	size_t fill_len;
	unsigned damaged;
	int error;

	/* Requires a small test-overridden OL_DB_FILE_MAX (~1.84 MiB). */
	if (OL_DB_FILE_MAX != 1843330ULL) {
		fprintf(stderr, "file_max: unexpected OL_DB_FILE_MAX=%llu\n",
			(unsigned long long)OL_DB_FILE_MAX);
		return 1;
	}
	buf = malloc(1024U * 1024U);
	if (buf == NULL)
		return 1;
	memset(buf, 'M', 1024U * 1024U);

	/* Subtest 1: exact OL_DB_FILE_MAX commit succeeds; +1 byte and post-limit fail ENOSPC. */
	(void)snprintf(path1, sizeof(path1), "%s/exact.db", dir);
	db = NULL;
	if (ol_db_open(path1, OL_DB_WRITE, &db, &damaged) != 0) {
		free(buf);
		return 1;
	}
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k1", buf, 1000000U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(db);
		free(buf);
		return 1;
	}

	/* Remaining bytes = 1843330 - (32 + 24 + 8 + 2 + 1000000) = 843264. Frame overhead = 34. */
	fill_len = 843264U - 34U;
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k2", buf, fill_len + 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != ENOSPC) {
		fprintf(stderr, "file_max: +1 byte commit expected ENOSPC got %d\n", error);
		ol_db_close(db);
		free(buf);
		return 1;
	}

	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k2", buf, fill_len);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		fprintf(stderr, "file_max: exact limit commit failed err=%d\n", error);
		ol_db_close(db);
		free(buf);
		return 1;
	}

	/* Any further commit at file_size == OL_DB_FILE_MAX must fail with ENOSPC (no underflow). */
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "k3", "x", 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	if (error != ENOSPC) {
		fprintf(stderr, "file_max: post-limit commit expected ENOSPC got %d\n", error);
		free(buf);
		return 1;
	}

	/* Reopening the exact-limit database succeeds cleanly. */
	db = NULL;
	damaged = 99U;
	if (ol_db_open(path1, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 0U ||
	    ol_db_count(db, NULL) != 2U) {
		fprintf(stderr, "file_max: reopen exact-limit db failed\n");
		ol_db_close(db);
		free(buf);
		return 1;
	}
	ol_db_close(db);

	/*
	 * Subtest 2: 3 x 614,400B entries in 1 frame + 1 deleted key fits in 1,843,329B,
	 * but compacting into 1 MiB frames needs 3 frame headers (1,843,334B > OL_DB_FILE_MAX).
	 * Compaction must fail without renaming, commit returns ENOSPC, and reopen succeeds.
	 */
	(void)snprintf(path2, sizeof(path2), "%s/compact_over.db", dir);
	(void)snprintf(new_path, sizeof(new_path), "%s/compact_over.db.new", dir);
	db = NULL;
	if (ol_db_open(path2, OL_DB_WRITE, &db, &damaged) != 0) {
		free(buf);
		return 1;
	}
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "a0", buf, 614400U);
	(void)ol_batch_put(batch, "a1", buf, 614400U);
	(void)ol_batch_put(batch, "a2", buf, 614400U);
	(void)ol_batch_put(batch, "d", "1", 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0) {
		ol_db_close(db);
		free(buf);
		return 1;
	}
	(void)ol_batch_new(&batch);
	(void)ol_batch_delete(batch, "d");
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0 || stat(path2, &st0) != 0) {
		ol_db_close(db);
		free(buf);
		return 1;
	}
	(void)ol_batch_new(&batch);
	(void)ol_batch_put(batch, "x", "1", 1U);
	error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	ol_db_close(db);
	free(buf);
	if (error != ENOSPC) {
		fprintf(stderr, "file_max: over-limit compaction expected ENOSPC got %d\n", error);
		return 1;
	}
	if (stat(path2, &st1) != 0 || st1.st_ino != st0.st_ino || stat(new_path, &st1) == 0) {
		fprintf(stderr, "file_max: over-limit compaction renamed or left .new\n");
		return 1;
	}

	/* Reopens cleanly with all three large keys intact. */
	db = NULL;
	damaged = 99U;
	if (ol_db_open(path2, OL_DB_WRITE, &db, &damaged) != 0 || damaged != 0U ||
	    ol_db_count(db, NULL) != 3U) {
		fprintf(stderr, "file_max: reopen after over-limit compaction failed\n");
		ol_db_close(db);
		return 1;
	}
	got = NULL;
	got_len = 0U;
	if (ol_db_get(db, "a2", &got, &got_len) != 0 || got_len != 614400U) {
		fprintf(stderr, "file_max: a2 lost after over-limit compaction\n");
		free(got);
		ol_db_close(db);
		return 1;
	}
	free(got);
	ol_db_close(db);

	return 0;
}

#ifdef OL_DB_WRAP_ALLOC
/* Increments the armed allocation counter and returns 1 on the targeted failure number. */
static int
wrap_should_fail(void)
{
	if (wrap_alloc_armed == 0)
		return 0;
	wrap_alloc_count++;
	if (wrap_alloc_fail_at > 0 && wrap_alloc_count == wrap_alloc_fail_at)
		return 1;
	return 0;
}

/* Generates deterministic value bytes for OOM model verification. */
static void
oom_fill_val(
	unsigned char *buf,
	int ver,
	size_t len)
{
	memset(buf, (int)('a' + (ver % 26)), len);
	if (len >= 4U)
		memcpy(buf, &ver, 4U);
}

/* Verifies db matches the 12-key OOM reference model exactly. */
static int
oom_check_model(
	struct ol_db *db,
	const int lens[12],
	const int vers[12],
	unsigned char *scratch)
{
	char key[16];
	void *got;
	size_t got_len;
	size_t live;
	int i;
	int error;

	live = 0U;
	for (i = 0; i < 12; i++) {
		(void)snprintf(key, sizeof(key), "k/%02d", i);
		got = NULL;
		got_len = 0U;
		error = ol_db_get(db, key, &got, &got_len);
		if (lens[i] < 0) {
			if (error != ENOENT) {
				free(got);
				return 1;
			}
			continue;
		}
		live++;
		if (error != 0 || got_len != (size_t)lens[i]) {
			free(got);
			return 2;
		}
		if (got_len > 0U) {
			oom_fill_val(scratch, vers[i], got_len);
			if (memcmp(got, scratch, got_len) != 0) {
				free(got);
				return 3;
			}
		}
		free(got);
	}
	if (ol_db_count(db, "k/") != live)
		return 4;
	return 0;
}

/* M: Injects ENOMEM at every allocation number across 40 commits, compaction, reader and repair. */
static int
scenario_oom(
	const char *dir)
{
	char path[600];
	char sub_dir[544];
	char bad_seed[640];
	char key[16];
	unsigned char *val_buf;
	unsigned char *chk_buf;
	struct ol_db *wdb;
	struct ol_db *rdb;
	struct ol_batch *batch;
	struct stat st;
	int model_len[12];
	int model_ver[12];
	int next_len[12];
	int next_ver[12];
	uint32_t rng;
	uint64_t prev_serial;
	unsigned damaged;
	unsigned changed;
	long n;
	long reached;
	int s;
	int j;
	int q;
	int idx;
	int ver;
	int vlen;
	int batch_err;
	int fd;
	int error;

	/* Uses no-op fsync so every allocation number 1..N completes quickly under ASan. */
	hooks_reset();
	hook_fsync_noop = 1;
	val_buf = malloc(8192U);
	chk_buf = malloc(8192U);
	if (val_buf == NULL || chk_buf == NULL) {
		free(val_buf);
		free(chk_buf);
		return 1;
	}

	/* Sweep 1: 40 commits (triggering multi-frame compaction) + concurrent reader, step=1. */
	(void)snprintf(path, sizeof(path), "%s/oom_main.db", dir);
	for (n = 1;; n++) {
		(void)unlink(path);
		rng = 12345U + (uint32_t)(n % 3);
		ver = 0;
		for (idx = 0; idx < 12; idx++) {
			model_len[idx] = -1;
			model_ver[idx] = 0;
		}
		wdb = NULL;
		rdb = NULL;
		if (ol_db_open(path, OL_DB_WRITE, &wdb, &damaged) != 0)
			return 1;
		for (s = 0; s < 6; s++) {
			(void)ol_batch_new(&batch);
			idx = (int)(next_rand(&rng) % 12U);
			ver++;
			vlen = (int)(next_rand(&rng) % 4096U);
			(void)snprintf(key, sizeof(key), "k/%02d", idx);
			oom_fill_val(val_buf, ver, (size_t)vlen);
			(void)ol_batch_put(batch, key, val_buf, (size_t)vlen);
			if (ol_db_commit(wdb, batch) != 0)
				return 1;
			ol_batch_free(batch);
			model_len[idx] = vlen;
			model_ver[idx] = ver;
		}
		if (ol_db_open(path, 0U, &rdb, &damaged) != 0)
			return 1;

		wrap_alloc_count = 0;
		wrap_alloc_fail_at = n;
		wrap_alloc_armed = 1;
		for (s = 0; s < 40; s++) {
			batch = NULL;
			if (ol_batch_new(&batch) != 0)
				continue;
			memcpy(next_len, model_len, sizeof(model_len));
			memcpy(next_ver, model_ver, sizeof(model_ver));
			q = 1 + (int)(next_rand(&rng) % 4U);
			batch_err = 0;
			for (j = 0; j < q; j++) {
				idx = (int)(next_rand(&rng) % 12U);
				(void)snprintf(key, sizeof(key), "k/%02d", idx);
				if (next_rand(&rng) % 5U == 0U) {
					batch_err = ol_batch_delete(batch, key);
					if (batch_err != 0)
						break;
					next_len[idx] = -1;
				} else {
					ver++;
					vlen = (int)(next_rand(&rng) % 4096U);
					oom_fill_val(val_buf, ver, (size_t)vlen);
					batch_err = ol_batch_put(batch, key, val_buf, (size_t)vlen);
					if (batch_err != 0)
						break;
					next_len[idx] = vlen;
					next_ver[idx] = ver;
				}
			}
			if (batch_err != 0) {
				ol_batch_free(batch);
				continue;
			}
			error = ol_db_commit(wdb, batch);
			ol_batch_free(batch);
			wrap_alloc_armed = 0;
			if (error == 0) {
				memcpy(model_len, next_len, sizeof(model_len));
				memcpy(model_ver, next_ver, sizeof(model_ver));
			} else if (error != ENOMEM) {
				fprintf(stderr, "oom: n=%ld commit unexpected err=%d\n", n, error);
				ol_db_close(rdb);
				ol_db_close(wdb);
				free(val_buf);
				free(chk_buf);
				return 1;
			}
			if (oom_check_model(wdb, model_len, model_ver, chk_buf) != 0) {
				fprintf(stderr, "oom: n=%ld writer model mismatch at step %d\n", n, s);
				ol_db_close(rdb);
				ol_db_close(wdb);
				free(val_buf);
				free(chk_buf);
				return 1;
			}
			prev_serial = ol_db_serial(rdb);
			wrap_alloc_armed = 1;
			error = ol_db_refresh(rdb, &changed);
			wrap_alloc_armed = 0;
			if (error != 0) {
				if (error != ENOMEM || ol_db_refresh(rdb, &changed) != 0) {
					fprintf(stderr, "oom: n=%ld reader refresh err=%d\n", n, error);
					ol_db_close(rdb);
					ol_db_close(wdb);
					free(val_buf);
					free(chk_buf);
					return 1;
				}
			}
			if (ol_db_serial(rdb) < prev_serial ||
			    oom_check_model(rdb, model_len, model_ver, chk_buf) != 0) {
				fprintf(stderr, "oom: n=%ld reader model mismatch\n", n);
				ol_db_close(rdb);
				ol_db_close(wdb);
				free(val_buf);
				free(chk_buf);
				return 1;
			}
			wrap_alloc_armed = 1;
		}
		wrap_alloc_armed = 0;
		reached = wrap_alloc_count;
		ol_db_close(rdb);
		ol_db_close(wdb);

		/* Final reopen must cleanly match the last acknowledged state. */
		wdb = NULL;
		damaged = 99U;
		if (ol_db_open(path, OL_DB_WRITE, &wdb, &damaged) != 0 || damaged != 0U ||
		    oom_check_model(wdb, model_len, model_ver, chk_buf) != 0) {
			fprintf(stderr, "oom: n=%ld final reopen mismatch dm=%u\n", n, damaged);
			ol_db_close(wdb);
			free(val_buf);
			free(chk_buf);
			return 1;
		}
		ol_db_close(wdb);
		if (reached < n)
			break;
	}
	if (hook_rename_calls == 0) {
		fprintf(stderr, "oom: compaction never triggered during 40-commit sweep\n");
		free(val_buf);
		free(chk_buf);
		return 1;
	}

	/* Sweep 2: Every allocation number on opening a damaged DB (fresh dir per n). */
	for (n = 1;; n++) {
		(void)snprintf(sub_dir, sizeof(sub_dir), "%s/dmg_%ld", dir, n);
		(void)mkdir(sub_dir, 0700);
		(void)snprintf(path, sizeof(path), "%s/oom_dmg.db", sub_dir);
		for (s = 0; s < 3; s++) {
			(void)snprintf(bad_seed, sizeof(bad_seed), "%s/oom_dmg.db.bad-%d", sub_dir, 100 + s);
			(void)write_entire_file(bad_seed, (const unsigned char *)"old", 3U);
		}
		wdb = NULL;
		if (ol_db_open(path, OL_DB_WRITE, &wdb, &damaged) != 0)
			return 1;
		st.st_size = 0;
		for (s = 0; s < 5; s++) {
			if (s == 2)
				(void)stat(path, &st);
			(void)ol_batch_new(&batch);
			(void)snprintf(key, sizeof(key), "k%d", s);
			(void)ol_batch_put(batch, key, "vvvv", 4U);
			(void)ol_db_commit(wdb, batch);
			ol_batch_free(batch);
		}
		ol_db_close(wdb);
		fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0 || pwrite(fd, "#", 1U, st.st_size + 34) != 1) {
			if (fd >= 0)
				(void)close(fd);
			return 1;
		}
		(void)close(fd);

		wrap_alloc_count = 0;
		wrap_alloc_fail_at = n;
		wrap_alloc_armed = 1;
		wdb = NULL;
		damaged = 0U;
		error = ol_db_open(path, OL_DB_WRITE, &wdb, &damaged);
		wrap_alloc_armed = 0;
		reached = wrap_alloc_count;

		if (error == 0) {
			if (damaged != 1U || ol_db_count(wdb, NULL) != 4U) {
				fprintf(stderr, "oom_dmg: n=%ld open ok but dm=%u count=%zu\n",
					n, damaged, ol_db_count(wdb, NULL));
				ol_db_close(wdb);
				free(val_buf);
				free(chk_buf);
				return 1;
			}
			ol_db_close(wdb);
		} else {
			wdb = NULL;
			damaged = 0U;
			if (ol_db_open(path, OL_DB_WRITE, &wdb, &damaged) != 0 ||
			    damaged != 1U || ol_db_count(wdb, NULL) != 4U) {
				fprintf(stderr, "oom_dmg: n=%ld recovery after ENOMEM failed dm=%u\n",
					n, damaged);
				ol_db_close(wdb);
				free(val_buf);
				free(chk_buf);
				return 1;
			}
			ol_db_close(wdb);
		}
		if (reached < n)
			break;
	}

	free(val_buf);
	free(chk_buf);
	return 0;
}
#endif

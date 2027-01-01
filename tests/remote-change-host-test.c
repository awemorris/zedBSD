/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the sending of changed files (userland/desktop/remotefiles/change.c)
 * of Remote Files, with the cache, the edits and the connection's keeper, over
 * the fake backend of tests/remote-backend-fake.c, with no mount.  A content
 * of the kernel is played by the test: a copy of the cache with its own
 * descriptor, which it writes and then releases.
 *
 * A spy stands between the framework and the fake: it counts the calls, keeps
 * what each write carried, and makes the n-th call of one operation fail with
 * an errno or cut the connection before or after it.  The sweep tries every
 * such point, for a released change and for one that is synced while it is
 * written, and checks that the new bytes are on the server, or are whole in
 * the directory of the changes with the change waiting or blocked; that one
 * failure with the connection kept never stops a change for good; and that
 * what another client wrote is left as it is.  The checks of what another
 * writes, and the sweep, are run with what three kinds of server tell of a
 * file.
 *
 * fsync is wrapped (--wrap) for the failures of the disk, with open and close
 * for the disk that loses bytes (tests/remote-disk-fake.h), and pread to make
 * the comparing of a long file slow.
 *
 *   remote-change-host-test DIR [--small]
 *   remote-change-host-test DIR --random SEED COUNT [all|sftp|smb]
 *
 * --small leaves out the file of 1 GiB.  --random runs only the random
 * sequences of cuts, COUNT of them from SEED with each kind of server, or the
 * one named.  Run through tests/remote-change-host-test.sh.
 */

#include "userland/desktop/remotefiles/change.h"
#include "userland/desktop/remotefiles/change-internal.h"
#include "tests/remote-backend-fake.h"
#include "tests/remote-disk-fake.h"
#include "userland/base/libcrypto/cryc-sha2.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define BOOT_ONE	"0123456789abcdef0123456789abcdef"
#define BOOT_TWO	"fedcba9876543210fedcba9876543210"

/* The operations the spy knows. */
enum spy_op {
	SPY_OPEN_FILE,
	SPY_WRITE,
	SPY_RESIZE,
	SPY_FLUSH,
	SPY_CLOSE_FILE,
	SPY_SET_FILE,
	SPY_LOOK_FILE,
	SPY_LOOK,
	SPY_READ,
	SPY_OPS
};

/* What the spy does to the chosen call. */
#define SPY_PASS	0
#define SPY_ERRNO	1
#define SPY_CUT_BEFORE	2
#define SPY_CUT_AFTER	3
#define SPY_STALL	4	/* a write: the server says nothing for a short while */
#define SPY_PART	5	/* a write: only some of its requests are done, then the connection ends */
#define STALL_SILENCE_MS 200

#define SPY_WRITES	256U
#define UNIT		65536U
#define NODE		7U

/* How long a thing that must happen is waited for. */
#define LONG_MS		20000

/* The most a scene of a cut waits for its change to end or stop. */
#define SCENE_MS	30000

/* The random sequences of the ordinary run with each kind of server, and the saves one keeps. */
#define RANDOM_ORDINARY	100U
#define RANDOM_VERSIONS	8U

/* What another client does in a random sequence. */
#define OTHER_NONE	0U
#define OTHER_BYTE	1U
#define OTHER_UNIT	2U
#define OTHER_APPEND	3U
#define OTHER_CUT	4U

/* The most rounds of a change that a server which tells nothing of a close is opened for. */
#define CHANGE_ROUNDS_MOST	5U

#define CHECK(condition)	check((condition), #condition, __LINE__)

/* What a server of one kind tells of a file, and how finely it keeps a time. */
struct server_kind {
	const char *name;
	unsigned hide;			/* RF_INFO_* */
	unsigned long grain_ns;
};

/* Something another client does right before the nth call of an operation; server is the connection's. */
typedef void (*spy_action)(void *server);

/* What the spy was told and what it saw; lock guards all of it. */
struct spy {
	pthread_mutex_t lock;
	int op;
	unsigned nth;
	int mode;
	int error;
	int persist;
	unsigned counts[SPY_OPS];
	unsigned failures;
	unsigned writes;
	uint64_t write_offset[SPY_WRITES];
	uint64_t write_size[SPY_WRITES];
	unsigned reads;			/* the reads of the server's file, counted like the writes */
	uint64_t read_offset[SPY_WRITES];
	uint64_t read_size[SPY_WRITES];
	int deny_read;			/* an open that asks to read is refused with EACCES */
	char refused_path[256];		/* of an open that asked to read and to write and was refused by the plan */
	int refused_error;		/* its errno, given to the open to write only that follows; 0: none */
	int write_delay_ms;
	int look_lie;
	size_t meddle_size;		/* somebody else writes this much after the next close */
	int retry_after;		/* the connection is checked after this operation; SPY_OPS: none */
	int replace_at_fault;		/* another client puts its file at the name when the fault first fires */
	int before_op;			/* the action runs before the before_nth call of this */
	unsigned before_nth;
	spy_action before;
	unsigned name_sets;		/* the calls that set attributes by a name, which nothing makes */
	int close_silent;		/* a close tells nothing of the file it closed */
	int look_file_error;		/* every look at an open file is refused with it */
	int delay_op;			/* the delay_nth call of this is answered delay_ms late */
	unsigned delay_nth;
	int delay_ms;
	int away;			/* at the planned cut the server takes no new connection until the test lets it */
	unsigned cuts;			/* the planned cuts made */
	uint64_t part_request;		/* SPY_PART: the bytes of one request, and the marks of those done */
	uint64_t part_requests;
	unsigned read_fail_from;	/* the reads of the server's file from this one on fail with EIO; 0: none */
	unsigned opened;		/* handles given and handles closed, not reset by a plan */
	unsigned closed;
	const struct rf_file *watched;	/* one handle whose closes are counted, until its place is given again */
	unsigned watched_closes;
	const struct rf_file *last_file;	/* the one the last write went through */
	unsigned closes_before_resize;	/* of the watched handle, when the file was last cut or lengthened */
	int write_failed;		/* a write failed and its handle has not been closed yet */
	unsigned used_after_failure;	/* calls that change a file, or an open, while write_failed */
	struct rf_server *server;
	char host[64];
};

/* The fsync a test waits for. */
struct fsync_result {
	pthread_mutex_t lock;
	pthread_cond_t wake;
	int calls;
	int error;
};

/* One world: a server, a cache, the edits and the changes, and what they were told. */
struct world {
	char root[1024];
	char cache_dir[1100];
	char edit_dir[1100];
	char host[64];
	struct rf_cache *store;
	struct rf_edits *edits;
	struct rf_server *server;
	struct rf_changes *changes;
	pthread_mutex_t lock;
	pthread_cond_t wake;
	unsigned ended;
	unsigned stored;
	unsigned troubles[2];		/* of NODE and NODE + 1 */
	struct rf_change_state trouble[2];
	char trouble_path[2][64];
	unsigned listed_in_callback;	/* what a list asked during the first telling held */
	struct rf_info stored_info;
	struct timespec stored_modified;
	int arm_fsync_on_stored;
	struct rf_change *sync_on_stored;	/* an fsync of it is asked while stored runs */
	struct fsync_result *sync_result;
	const char *boot;
	unsigned senders;
	int64_t retry_ms;
	int64_t sync_ms;
	int64_t still_ms;
	int64_t grow_ms;	/* 0: the framework's own */
	int was_connected;
	int lost;		/* the connection was gone once: its handles went with it */
	int forgotten;		/* the test halted the changes in a round: handles are left open */
};

/* What a content holds: the copy, its descriptor and what the file should be. */
struct content {
	struct rf_copy *copy;
	int descriptor;
	struct rf_change *change;
};

/* One scene of a cut: the world, the program's copy and the bytes it should end with. */
struct scene {
	struct world world;
	struct content content;
	struct rf_version seen;		/* of the server's file before anything */
	unsigned char *mine;		/* the local bytes of the last save */
	size_t size;
};

/* A generator of numbers that a seed repeats. */
struct dice {
	uint64_t state;
};

/* One random sequence: its scene, every save so far and another's write. */
struct random_run {
	struct dice dice;
	struct scene scene;
	size_t base;
	unsigned char *original;
	unsigned char *saved[RANDOM_VERSIONS];
	size_t saved_size[RANDOM_VERSIONS];
	unsigned versions;
	unsigned other;			/* OTHER_* */
	int written;			/* another wrote; snapshot is what it left */
	unsigned char *snapshot;
	size_t length;
};

/* How the sequences ended. */
struct random_counts {
	unsigned sent;
	unsigned stopped;
	unsigned shortened;
	unsigned failed;
};

static const struct rf_backend *spy_inner = &rf_fake_backend;
static struct rf_backend spy_backend;
static struct spy spy;
static int test_failures;
static const char *test_top;
static int test_small;
static unsigned world_count;
static int world_silence_ms;	/* the silence of the next world's server; 0: the server's own */
static int world_hash_ms;	/* the next world's time for hashes; 0: a minute */

/* What the file of marks said at a moment the spy chose; written by a sender before it goes on. */
static struct {
	struct world *world;
	unsigned char bytes[64U + 80U * 400U];
	ssize_t length;			/* of the file; -1: none */
	int sending;			/* a record said "sending 1" */
	unsigned reads;			/* made by then */
	unsigned writes;
} marks_seen;
/* The lost write that late_write does. */
static struct {
	const unsigned char *bytes;
	uint64_t offset;
	size_t length;
} late;
static struct random_run *random_run;	/* the sequence random_meanwhile writes in */
static struct world *stall_world;	/* the world of a sweep point, and the thread of its stall */
static pthread_t stall_thread;
static int stalling;

/* The kinds of server: SFTP version 3 tells no change time, no identity and no count; SMB no count. */
static const struct server_kind server_kinds[] = {
	{ "all", 0U, 1UL },
	{ "sftp", RF_INFO_CHANGED | RF_INFO_ID | RF_INFO_CHANGE, 1000000000UL },
	{ "smb", RF_INFO_CHANGE, 100UL },
};
static const struct server_kind *kind = &server_kinds[0];
static size_t theirs_size;	/* the bytes of the other client's file in the actions */

/* The first flush of each of wanted threads waits until all of them are there, or two seconds. */
static struct {
	pthread_mutex_t lock;
	pthread_cond_t wake;
	int wanted;		/* 0: nobody waits */
	int arrived;
} meet = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0 };

/* One thread that begins a change for another node of the same path. */
struct starter {
	struct world *world;
	struct rf_copy *copy;			/* NULL: a truncating open */
	const struct rf_version *seen;
	uint64_t node;
	struct rf_change *change;
	int descriptor;
	int error;
};

/* A call of the backend held by the test. */
static struct {
	pthread_mutex_t lock;
	pthread_cond_t wake;
	int entered;
	int released;
} hold = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0 };

/* The faults of fsync: the n-th from now on a directory or a file fails with fault_errno. */
static pthread_mutex_t fault_lock = PTHREAD_MUTEX_INITIALIZER;
static int fault_armed;
static int fault_directories;
static int fault_persist;
static int fault_errno;
static unsigned fault_skip;
static unsigned fault_hits;
static int fsync_quick;		/* the sweep, which checks nothing of a power failure, does not wait for the disk */
static size_t marks_write_of_theirs;	/* another client writes this much when the marks are next made durable; 0: nobody */
static atomic_int unlink_refused;	/* an unlink of a file of marks fails with EPERM while set */

/* The reads of one unit while slow_reads: each takes 2 ms and is counted. */
static pthread_mutex_t read_lock = PTHREAD_MUTEX_INITIALIZER;
static int slow_reads;
static unsigned unit_reads;

int __real_fsync(int descriptor);
int __wrap_fsync(int descriptor);
int __real_unlink(const char *path);
int __wrap_unlink(const char *path);
ssize_t __real_pread(int descriptor, void *bytes, size_t size, off_t offset);
ssize_t __wrap_pread(int descriptor, void *bytes, size_t size, off_t offset);

static void check(int condition, const char *text, int line);
static void fault_arm(int directories, unsigned skip, int persist, int error);
static void fault_disarm(void);
static unsigned fault_count(void);
static int64_t now_ms(void);
static void pause_ms(int ms);
static void pattern(unsigned char *bytes, size_t size, unsigned seed);
static void spy_setup(void);
static void spy_reset(const char *host);
static void server_plain(struct rf_fake_plan *plan);
static void server_refuse(const char *host);
static void spy_go_away(void);
static void spy_count_cut(void);
static void spy_cut_connection(void);
static int spy_write_part(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, const void *bytes, size_t size);
static void spy_before(int op, unsigned nth, spy_action action);
static void spy_plan(int op, unsigned nth, int mode, int error, int persist);
static unsigned spy_calls(int op);
static unsigned spy_failed(void);
static void world_open(struct world *world, unsigned senders, int64_t retry_ms);
static void world_start(struct world *world);
static void world_stop(struct world *world);
static void world_close(struct world *world);
static int spy_step(int op, void *server, int *error);
static void spy_meddle(void);
static void spy_retry(int op);
static int spy_delay(int op, struct rf_call *call);
static void spy_delay_plan(int op, unsigned nth, int ms);
static void spy_wrote_failed(void);
static void spy_changes_file(void);
static void on_phase(void *context, enum rf_phase phase, int error, const char *detail);
static void check_handles(struct world *world);
static void wait_calls(int op, unsigned count);
static void silent_start(struct world *world, unsigned char **mine, size_t *size, struct content *content, pthread_t *thread);
static void *reader_main(void *argument);
static void test_silent_server(void);
static void test_take_during_call(void);
static void test_take_during_close(void);
static void test_truncate_during_call(void);
static void test_blocked_left(void);
static void test_halt_silent(void);
static void test_unused_takes_over(void);
static void stall_start(void);
static void stall_end(void);
static void *stall_main(void *argument);
static void taken_begin(struct world *world, struct content *content, unsigned char **mine, size_t *size, struct rf_change **newer, int *descriptor);
static void test_unused_after_theirs(void);
static void test_unused_after_older_learned(void);
static void test_silent_long(void);
static void theirs_put(const char *host, const char *path, size_t size);
static int theirs_is(struct world *world, const char *path, size_t size);
static int spy_open_file(void *server, struct rf_call *call, const char *path, unsigned flags, unsigned mode, struct rf_info *info, struct rf_file **file);
static int spy_write(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, const void *bytes, size_t size);
static int spy_resize(void *server, struct rf_call *call, struct rf_file *file, uint64_t size);
static int spy_flush(void *server, struct rf_call *call, struct rf_file *file);
static int spy_close_file(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
static int spy_set(void *server, struct rf_call *call, const char *path, unsigned which, const struct rf_info *info);
static int spy_look_file(void *server, struct rf_call *call, struct rf_file *file, struct rf_info *info);
static int spy_set_file(void *server, struct rf_call *call, struct rf_file *file, unsigned which, const struct rf_info *info);
static int spy_look(void *server, struct rf_call *call, const char *path, int follow, struct rf_info *info);
static void slow_change(struct world *world, struct content *content, unsigned char **bytes, size_t *size);
static void held_begin(struct world *world, struct rf_change **change, int *descriptor);
static void *writer_main(void *argument);
static int sweep_point(int op, unsigned nth, int mode, int error, int persist, int synced, int other, int grows);
static void sweep_ask(struct world *world);
static void on_stored(void *context, uint64_t node, const struct rf_info *info, const struct timespec *modified, const struct timespec *changed);
static void on_ended(void *context, uint64_t node);
static void on_troubled(void *context, const struct rf_change_state *state);
static int wait_ended(struct world *world, unsigned count, int ms);
static unsigned ended_count(struct world *world);
static void counts(struct world *world, unsigned *waiting, unsigned *blocked);
static int wait_blocked(struct world *world, unsigned count, int ms);
static void wait_connected(struct world *world);
static void server_put(struct world *world, const char *path, size_t size, unsigned seed);
static int server_is(struct world *world, const char *path, const unsigned char *bytes, size_t size);
static void server_look(struct world *world, const char *path, struct rf_info *info);
static void content_open(struct world *world, const char *path, struct content *content);
static void content_close(struct content *content);
static void content_write(struct content *content, size_t offset, size_t size, unsigned seed);
static unsigned char *content_bytes(struct content *content, size_t *size);
static void content_begin(struct world *world, struct content *content);
static void content_release(struct world *world, struct content *content, enum rf_change_end end, long second);
static void result_open(struct fsync_result *result);
static void result_done(void *context, int error);
static int result_wait(struct fsync_result *result, int ms);
static int local_holds(struct world *world, const unsigned char *bytes, size_t size);
static unsigned record_count(struct world *world, const char *line);
static int record_says(struct world *world, const char *line);
static unsigned edit_files(struct world *world);
static void test_release(void);
static void test_unchanged(void);
static void test_sparse(void);
static ssize_t marks_load(struct world *world, unsigned char *bytes, size_t size);
static uint64_t marks_number(const unsigned char *bytes, unsigned count);
static void marks_capture(void *server);
static void marks_watch(struct world *world, int op, unsigned nth);
static void marks_piece_hashes(const unsigned char *bytes, size_t size, unsigned char *hashes);
static int marks_has_header(uint64_t size, uint64_t target);
static int marks_holds(uint64_t unit, int after, const unsigned char *bytes, size_t size);
static void empty_begin(struct world *world, const char *path, struct rf_change **change, int *descriptor);
static void empty_release(struct world *world, struct rf_change *change, int descriptor);
static int wait_no_edits(struct world *world, int ms);
static void test_marks(void);
static void test_learn(void);
static void rewrite_as_theirs(void *server);
static void other_before(int op, unsigned nth, size_t old_size, size_t new_size);
static void test_shrink_marks(size_t old_size, size_t new_size, size_t changed);
static void test_grow_marks(size_t old_size, size_t new_size);
static void test_resave_marks(void);
static void test_round_marks(void);
static void test_resend(int how);
static void test_resend_modify(void);
static void test_late_flush_lost(void);
static void test_other_at_marks(void);
static void test_marks_batch(void);
static void test_stale_marks(int removable);
static void test_write_error(int error);
static void scene_open(struct scene *scene, size_t base);
static void scene_close(struct scene *scene);
static void scene_write(int descriptor, size_t size, unsigned seed, int whole);
static void scene_keep(struct scene *scene, int descriptor);
static void scene_first(struct scene *scene, size_t size, unsigned seed, int whole);
static void scene_whole(struct scene *scene, size_t size, unsigned seed);
static int scene_again(struct scene *scene, size_t size, unsigned seed, int whole);
static int scene_over(struct scene *scene, size_t size, unsigned seed);
static void scene_cut(int op, unsigned nth, int mode);
static void scene_cut_part(unsigned nth, uint64_t request, uint64_t requests);
static int scene_offline(struct scene *scene);
static void scene_back(struct scene *scene);
static int scene_settle(struct scene *scene);
static int scene_error(struct scene *scene);
static void scene_done(struct scene *scene, const char *name);
static void scene_blocked(struct scene *scene, const char *name, const unsigned char *there, size_t length);
static unsigned char *scene_server(struct scene *scene, size_t *length);
static void scene_theirs_put(struct scene *scene, const unsigned char *bytes, size_t length);
static void scene_theirs_byte(struct scene *scene, size_t place);
static void scene_theirs_size(struct scene *scene, size_t size);
static void scene_marks_path(struct scene *scene, char *path, size_t size);
static void move_version(void *server);
static void move_version_twice(void *server);
static void move_version_always(void *server);
static void late_write(void *server);
static void resend_cut(void *server);
static void away_now(void *server);
static void table_hash(const unsigned char *bytes, size_t length, struct rf_unit_hash *hash);
static void test_piece_own(void);
static void test_size_own(void);
static void test_marks_copy(void);
static void test_cut_answer(void);
static void test_cut_resaved(void);
static void test_cut_part(void);
static void test_cut_other(void);
static void theirs_in_read(void *server);
static void test_cut_other_read(void);
static void test_cut_unknown(void);
static void test_cut_marks(void);
static void test_cut_unreadable(void);
static void test_cut_moving(void);
static void test_cut_resumed(void);
static void test_cut_shrunk(void);
static void test_cut_grown(void);
static void test_cut_theirs_shrunk(void);
static void test_cut_failing(void);
static void test_cut_saved_sending(void);
static void test_cut_unflushed(void);
static void test_cut_resend(void);
static void test_cut_sweep(void);
static unsigned random_below(struct dice *dice, unsigned limit);
static size_t random_size(struct dice *dice);
static void random_cut(struct dice *dice);
static void random_remember(struct random_run *run);
static unsigned char random_strange(struct random_run *run, size_t place, unsigned char there);
static void random_theirs(struct random_run *run);
static void random_meanwhile(void *server);
static void random_again(struct random_run *run);
static int random_sequence(uint64_t seed, struct random_counts *counts);
static void test_cut_random(uint64_t seed, unsigned count);
static int spy_read(void *server, struct rf_call *call, struct rf_file *file, uint64_t offset, uint64_t length, int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size), void *context, uint64_t *end);
static void test_read_only(void);
static void test_offline(void);
static void test_truncate(void);
static void test_held_unused(void);
static void test_held_used(void);
static void test_held_halt(void);
static void test_join(void);
static void test_fsync(void);
static void test_no_flush(void);
static void test_fsync_times(void);
static void test_refused(void);
static void test_refused_release(void);
static void test_conflict(void);
static void test_retries(void);
static void test_sent(void);
static void test_halt(void);
static void test_end_failure(void);
static void test_take_after_move(void);
static void test_sync_failure(void);
static void test_disk_lost(void);
static void test_disk_grow(void);
static void test_disk_passing(void);
static void test_disk_settled(void);
static void test_disk_newer(void);
static void test_left(void);
static void test_concurrent(void);
static void test_sweep(void);
static void test_other_between_fsyncs(void);
static void test_other_after_close(void);
static void test_other_after_failure(void);
static void check_unsure(struct world *world, const unsigned char *bytes, size_t size);
static void test_single_failures(void);
static void test_closed_unsure(void);
static void test_fsync_at_the_end(void);
static void slow_compare(struct world *world, struct content *content);
static unsigned reads_so_far(void);
static void test_long_compare(void);
static void theirs_change(void *server, const char *path, uint64_t offset, size_t size, uint64_t cut);
static void rename_as_theirs(void *server);
static void write_as_theirs(void *server);
static void test_other_appends(void);
static void test_other_truncates(void);
static void test_other_renames_in_round(void);
static void test_other_at_the_time(void);
static void test_other_unchanged(void);
static void test_time_refused(void);
static void test_partial_room(void);
static void test_close_silent(void);
static void hold_call(void *server);
static void test_emptying_unused(void);
static void test_same_path(void);
static void test_disk_full(void);
static void meet_fsync(void);
static void meet_arm(int threads);
static void *starter_main(void *argument);
static void test_begin_together(void);
static void grow_as_theirs(void *server);
static void shrink_as_theirs(void *server);
static void test_judged_handle(void);
static int wait_stopped(struct world *world);
static int stopped_with(struct world *world, int error);
static size_t server_length(struct world *world, const char *path);
static int server_starts(struct world *world, const char *path, const unsigned char *bytes, size_t size);
static void append_far(void *server);
static int tail_there(struct world *world, const char *path, size_t offset);
static void test_no_room(void);
static void test_no_room_appended(void);
static void test_no_room_overwriting(void);
static void test_grown_resumed(void);
static void test_grown_refused(void);
static void test_grown_eio(void);
static void test_flush_late(void);
static void test_shrink_appended(void);
static void test_taken_over_restore(void);
static void test_flush_wait(void);

/* The changes told of or listed, by node: NODE and NODE + 1. */
struct listed {
	unsigned count;
	struct rf_change_state states[4];
	char paths[4][64];
};

static int
list_one(
	void *context,
	const struct rf_change_state *state)
{
	struct listed *listed;

	listed = context;
	if (listed->count < 4U) {
		listed->states[listed->count] = *state;
		snprintf(listed->paths[listed->count], sizeof(listed->paths[0]), "%s", state->path);
		listed->states[listed->count].path = listed->paths[listed->count];
	}
	listed->count++;
	return 0;
}

static void
list_changes(
	struct world *world,
	struct listed *listed)
{
	memset(listed, 0, sizeof(*listed));
	CHECK(rf_changes_list(world->changes, list_one, listed) == 0);
}

static unsigned
troubles(
	struct world *world,
	unsigned which)
{
	unsigned count;

	(void)pthread_mutex_lock(&world->lock);
	count = world->troubles[which];
	(void)pthread_mutex_unlock(&world->lock);
	return count;
}

static int
wait_troubles(
	struct world *world,
	unsigned which,
	unsigned count)
{
	int64_t until;

	until = now_ms() + LONG_MS;
	while (troubles(world, which) < count) {
		if (now_ms() >= until)
			return 0;
		pause_ms(2);
	}
	return 1;
}

/* 1 when the last thing told of the node is this, and its path the file's. */
static int
told(
	struct world *world,
	unsigned which,
	int error,
	int partial,
	int doubtful)
{
	const struct rf_change_state *state;
	int same;

	(void)pthread_mutex_lock(&world->lock);
	state = &world->trouble[which];
	same = state->node == NODE + which && state->error == error && state->partial == partial && state->doubtful == doubtful &&
	       strcmp(world->trouble_path[which], which == 0 ? "a.txt" : "b.txt") == 0;
	if (same == 0)
		fprintf(stderr, "told: node %llu path %s error %d partial %d doubtful %d\n", (unsigned long long)state->node,
			world->trouble_path[which], state->error, state->partial, state->doubtful);
	(void)pthread_mutex_unlock(&world->lock);
	return same;
}

/* 1 when the list holds exactly one change, of a.txt, in this state. */
static int
listed_as(
	struct world *world,
	int error,
	int partial,
	int doubtful)
{
	struct listed listed;
	const struct rf_change_state *state;

	list_changes(world, &listed);
	state = &listed.states[0];
	if (listed.count != 1U || state->node != NODE || state->error != error || state->partial != partial || state->doubtful != doubtful ||
	    strcmp(state->path, "a.txt") != 0) {
		fprintf(stderr, "listed: %u, error %d partial %d doubtful %d\n", listed.count, state->error, state->partial, state->doubtful);
		return 0;
	}
	return 1;
}

/* The server is gone and stays away: no connection opens again. */
static void
server_away(
	struct world *world)
{
	server_refuse(world->host);
}

/* The server of a host takes no new connection. */
static void
server_refuse(
	const char *host)
{
	struct rf_fake_plan plan;

	server_plain(&plan);
	plan.operation = "open";
	plan.error = ECONNREFUSED;
	rf_fake_set(host, &plan);
}

/* Refuses new connections when the planned cut is to leave the server away. */
static void
spy_go_away(void)
{
	int away;

	(void)pthread_mutex_lock(&spy.lock);
	away = spy.away;
	(void)pthread_mutex_unlock(&spy.lock);
	if (away != 0)
		server_refuse(spy.host);
}

/* Counts a planned cut once it has been made. */
static void
spy_count_cut(void)
{
	(void)pthread_mutex_lock(&spy.lock);
	spy.cuts++;
	(void)pthread_mutex_unlock(&spy.lock);
}

/* Cuts the connection for the spy. */
static void
spy_cut_connection(void)
{
	spy_go_away();
	rf_fake_cut(spy.host);
	spy_count_cut();
}

static void
server_back(
	struct world *world)
{
	struct rf_fake_plan plan;

	server_plain(&plan);
	rf_fake_set(world->host, &plan);
	rf_server_retry(world->server);
}

/* A change of all of a.txt, of units, not yet released. */
static void
all_changed(
	struct world *world,
	struct content *content,
	unsigned units)
{
	server_put(world, "a.txt", (size_t)units * UNIT, 1);
	content_open(world, "a.txt", content);
	content_begin(world, content);
	content_write(content, 0, (size_t)units * UNIT, 2);
}

/* A change the server refuses is told once, with its errno; asked again it is not told again; another reason is. */
static void
test_told_blocked(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct fsync_result result;
	int descriptor;

	world_open(&world, 2, 20);
	all_changed(&world, &content, 5U);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	spy_plan(SPY_OPEN_FILE, 1, SPY_ERRNO, EACCES, 1);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_troubles(&world, 0, 1));
	CHECK(told(&world, 0, EACCES, 0, 0));
	CHECK(listed_as(&world, EACCES, 0, 0));
	CHECK(world.listed_in_callback == 1U);

	/* The same reason again: nothing more is told. */
	result_open(&result);
	rf_changes_sync(world.changes, joined, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == EACCES);
	pause_ms(200);
	CHECK(troubles(&world, 0) == 1U);
	CHECK(listed_as(&world, EACCES, 0, 0));

	/* Somebody else writes the file: another reason, told once more. */
	spy_plan(0, 0, SPY_PASS, 0, 0);
	server_put(&world, "a.txt", 6U * UNIT, 9);
	result_open(&result);
	rf_changes_sync(world.changes, joined, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == EIO);
	CHECK(wait_troubles(&world, 0, 2));
	CHECK(told(&world, 0, ESTALE, 0, 0));
	CHECK(listed_as(&world, ESTALE, 0, 0));
	rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("blocked: told once with its errno, again when the reason changed\n");
}

/* The connection goes in the middle and stays away: told once that the server has a part; before anything is sent, nothing is told. */
static void
test_told_disconnected(void)
{
	struct world world;
	struct content content;
	unsigned which;

	for (which = 0; which < 2; which++) {
		world_open(&world, 2, 20);
		all_changed(&world, &content, 40U);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		if (which == 0) {
			spy_plan(SPY_WRITE, 2, SPY_CUT_AFTER, 0, 0);
			server_away(&world);
		} else {
			server_away(&world);
			rf_fake_cut(world.host);
		}
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		if (which == 0) {
			CHECK(wait_troubles(&world, 0, 1));
			CHECK(told(&world, 0, 0, 1, 0));
		}
		pause_ms(500);
		CHECK(troubles(&world, 0) == (which == 0 ? 1U : 0U));
		CHECK(listed_as(&world, 0, which == 0 ? 1 : 0, 0));
		content_close(&content);
		world_close(&world);
	}
	printf("disconnected: told once when a part is there, not when nothing was sent\n");
}

/*
 * A change that was told of goes through while a program still has the file:
 * all 0 once, whether the program released it or still writes it.
 */
static void
test_told_healed(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct fsync_result result;
	struct listed listed;
	unsigned char *mine;
	size_t size;
	int descriptor;
	int writing;

	for (writing = 0; writing < 2; writing++) {
		world_open(&world, 2, 20);
		all_changed(&world, &content, 40U);
		mine = content_bytes(&content, &size);
		CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
		spy_plan(SPY_WRITE, 1, SPY_CUT_BEFORE, 0, 0);
		server_away(&world);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(wait_troubles(&world, 0, 1));
		CHECK(told(&world, 0, 0, 1, 0));
		if (writing != 0)
			CHECK(rf_changes_modify(world.changes, joined) == 0);
		server_back(&world);
		if (writing != 0) {
			wait_connected(&world);
			result_open(&result);
			rf_changes_sync(world.changes, joined, result_done, &result);
			CHECK(result_wait(&result, LONG_MS) == 0);
		}
		CHECK(wait_troubles(&world, 0, 2));
		CHECK(told(&world, 0, 0, 0, 0));
		list_changes(&world, &listed);
		if (writing != 0)
			CHECK(listed_as(&world, 0, 0, 0));
		else
			CHECK(listed.count == 0U);
		CHECK(server_is(&world, "a.txt", mine, size));
		rf_changes_leave(world.changes, joined, writing != 0 ? RF_CHANGE_CHANGED : RF_CHANGE_SAME, &info.modified, &info.changed);
		CHECK(wait_ended(&world, 1, LONG_MS));
		CHECK(troubles(&world, 0) == 2U);
		(void)close(descriptor);
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("healed while the file is open: all 0, once\n");
}

/* A change told of that then ends is not told again: ended says it. */
static void
test_told_ended(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct listed listed;
	int descriptor;

	world_open(&world, 2, 20);
	all_changed(&world, &content, 5U);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	spy_plan(SPY_OPEN_FILE, 1, SPY_ERRNO, EACCES, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_troubles(&world, 0, 1));
	CHECK(rf_changes_modify(world.changes, joined) == 0);
	rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &info.modified, &info.changed);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(troubles(&world, 0) == 1U);
	list_changes(&world, &listed);
	CHECK(listed.count == 0U);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("healed and ended: told by ended only\n");
}

/* A send that gives way and goes on, and a plain one, are not told of. */
static void
test_told_nothing(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	int descriptor;

	world_open(&world, 2, 20);
	all_changed(&world, &content, 5U);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 900;
	(void)pthread_mutex_unlock(&spy.lock);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	wait_calls(SPY_WRITE, 1);
	CHECK(listed_as(&world, 0, 0, 0));
	CHECK(rf_changes_modify(world.changes, joined) == 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 0;
	(void)pthread_mutex_unlock(&spy.lock);
	pause_ms(200);
	rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &info.modified, &info.changed);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(troubles(&world, 0) == 0U);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("giving way and a plain send: nothing told\n");
}

/*
 * A send that gave way to another change's fsync and then finds the server
 * gone is told of, though no send of it failed.
 */
static void
test_told_waiting(void)
{
	struct world world;
	struct content content;
	struct content other;
	struct rf_change *joined;
	struct rf_info info;
	struct fsync_result result;
	int descriptor;

	world_open(&world, 1, 20);
	server_put(&world, "b.txt", 5U * UNIT, 3);
	all_changed(&world, &content, 40U);
	content_open(&world, "b.txt", &other);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 900;
	(void)pthread_mutex_unlock(&spy.lock);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	wait_calls(SPY_WRITE, 2);
	CHECK(rf_changes_begin(world.changes, NODE + 1U, other.copy, &other.change) == 0);
	content_write(&other, 0, 5U * UNIT, 4);
	CHECK(rf_changes_join(world.changes, NODE + 1U, &joined, &info, &descriptor) == 0);
	result_open(&result);
	rf_changes_sync(world.changes, joined, result_done, &result);
	wait_calls(SPY_OPEN_FILE, 2);
	server_away(&world);
	rf_fake_cut(world.host);
	CHECK(wait_troubles(&world, 0, 1));
	CHECK(told(&world, 0, 0, 1, 0));
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 0;
	(void)pthread_mutex_unlock(&spy.lock);
	CHECK(result_wait(&result, LONG_MS) == ENETUNREACH);
	pause_ms(300);
	CHECK(troubles(&world, 0) == 1U);
	rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
	rf_changes_leave(world.changes, other.change, RF_CHANGE_CHANGED, &info.modified, &info.changed);
	(void)close(descriptor);
	content_close(&other);
	content_close(&content);
	world_close(&world);
	printf("gave way and then the server went: told once\n");
}

/* A growth the server has no room for is cut back: told with no part there. */
static void
test_told_cut_back(void)
{
	struct world world;
	struct content content;
	struct rf_fake_plan plan;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 5U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, 9U * UNIT, 2);
	server_plain(&plan);
	plan.room = 2U * UNIT;
	plan.partial = 1;
	rf_fake_set(world.host, &plan);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_troubles(&world, 0, 1));
	CHECK(wait_stopped(&world));
	CHECK(troubles(&world, 0) == 1U);
	CHECK(told(&world, 0, ENOSPC, 0, 0));
	CHECK(listed_as(&world, ENOSPC, 0, 0));
	content_close(&content);
	world_close(&world);
	printf("cut back for want of room: told with no part on the server\n");
}

/* A disk that lost bytes: told once, doubtful. */
static void
test_told_doubtful(void)
{
	struct world world;
	struct content content;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	disk_fake_arm(world.edit_dir, EIO, 110, 100, 1);
	content_begin(&world, &content);
	content_write(&content, 10, 200, 2);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_troubles(&world, 0, 1));
	CHECK(told(&world, 0, EIO, 0, 1));
	CHECK(listed_as(&world, EIO, 0, 1));
	pause_ms(200);
	CHECK(troubles(&world, 0) == 1U);
	content_close(&content);
	world_close(&world);
	printf("bytes lost on this disk: told once, doubtful\n");
}

/* A change held under a truncating open is not listed or told of; it is again when the open is thrown away. */
static void
test_told_held(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	struct rf_version version;
	struct listed listed;
	int descriptor;

	world_open(&world, 2, 20);
	all_changed(&world, &content, 5U);
	version = content.copy->version;
	spy_plan(SPY_OPEN_FILE, 1, SPY_ERRNO, EACCES, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_troubles(&world, 0, 1));
	CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &newer, &descriptor) == 0);
	list_changes(&world, &listed);
	CHECK(listed.count == 1U && listed.states[0].error == 0 && listed.states[0].partial == 0);
	pause_ms(200);
	CHECK(troubles(&world, 0) == 1U);
	rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(listed_as(&world, EACCES, 0, 0));
	CHECK(troubles(&world, 0) == 1U);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("held under a truncating open: not listed, not told of\n");
}

int
main(
	int argc,
	char **argv)
{
	unsigned index;

	if (argc < 2) {
		fprintf(stderr, "usage: remote-change-host-test DIR [--small]\n");
		return 2;
	}
	test_top = argv[1];
	if (argc > 2 && strcmp(argv[2], "--small") == 0)
		test_small = 1;
	setvbuf(stdout, NULL, _IOLBF, 0);
	spy_setup();

	/* Only the random sequences, of the kind named or of all. */
	if (argc > 4 && strcmp(argv[2], "--random") == 0) {
		for (index = 0; index < sizeof(server_kinds) / sizeof(server_kinds[0]); index++) {
			kind = &server_kinds[index];
			if (argc > 5 && strcmp(argv[5], kind->name) != 0)
				continue;
			test_cut_random(strtoull(argv[3], NULL, 10), (unsigned)strtoul(argv[4], NULL, 10));
		}
		printf("remote-change-host-test: %d failures\n", test_failures);
		return test_failures != 0;
	}

	test_release();
	test_unchanged();
	if (test_small == 0)
		test_sparse();
	test_read_only();
	test_marks();
	test_learn();

	/* Another's writing before the first write or cut, files that shrink and grow, and a save over one being sent. */
	other_before(SPY_READ, 2, 40U * (size_t)UNIT, 40U * (size_t)UNIT);
	other_before(SPY_LOOK_FILE, 1, 40U * (size_t)UNIT, 40U * (size_t)UNIT);
	other_before(SPY_LOOK_FILE, 1, 100U * 1024U, 90U * 1024U);
	printf("edges: another's writing before the first write or cut stops the change\n");
	test_shrink_marks(100U * 1024U, 90U * 1024U, 70000U);
	test_shrink_marks(20U * 1024U, 19U * 1024U, 10U);
	test_shrink_marks(20000U, 0, 0);
	test_grow_marks(40000U, 200000U);
	test_grow_marks(20000U, 100000U);
	test_resave_marks();
	test_round_marks();
	test_resend(0);
	test_resend(1);
	test_resend(2);
	test_resend_modify();
	test_late_flush_lost();
	test_other_at_marks();
	test_marks_batch();
	test_marks_copy();
	test_piece_own();
	test_size_own();
	test_stale_marks(1);
	test_stale_marks(0);
	test_write_error(EIO);
	test_write_error(ENOSPC);
	test_offline();
	test_truncate();
	test_held_unused();
	test_held_used();
	test_held_halt();
	test_join();
	test_refused();
	test_refused_release();
	test_silent_server();
	test_take_during_call();
	test_take_during_close();
	test_truncate_during_call();
	test_blocked_left();
	test_halt_silent();
	test_unused_takes_over();
	test_unused_after_theirs();
	test_unused_after_older_learned();
	test_silent_long();
	test_retries();
	test_sent();
	test_halt();
	test_end_failure();
	test_take_after_move();
	test_sync_failure();
	test_disk_lost();
	test_disk_grow();
	test_disk_passing();
	test_disk_settled();
	test_disk_newer();
	test_left();
	test_concurrent();
	test_closed_unsure();
	test_emptying_unused();
	test_same_path();
	test_begin_together();
	test_long_compare();
	test_disk_full();
	test_flush_wait();
	test_told_blocked();
	test_told_disconnected();
	test_told_healed();
	test_told_ended();
	test_told_nothing();
	test_told_waiting();
	test_told_cut_back();
	test_told_doubtful();
	test_told_held();

	/* What another writes, and the sweep, with every kind of server; the thread sanitizer takes one. */
	for (index = 0; index < sizeof(server_kinds) / sizeof(server_kinds[0]); index++) {
		kind = &server_kinds[index];
		if (test_small != 0 && strcmp(kind->name, "sftp") != 0)
			continue;
		printf("server: %s\n", kind->name);
		test_fsync();
		test_no_flush();
		test_fsync_times();
		test_fsync_at_the_end();
		test_conflict();
		test_other_between_fsyncs();
		test_other_after_close();
		test_other_after_failure();
		test_other_appends();
		test_other_truncates();
		test_other_renames_in_round();
		test_other_at_the_time();
		test_other_unchanged();
		test_judged_handle();
		test_time_refused();
		test_partial_room();
		test_no_room();
		test_no_room_appended();
		test_no_room_overwriting();
		test_grown_resumed();
		test_grown_refused();
		test_grown_eio();
		test_flush_late();
		test_shrink_appended();
		test_taken_over_restore();
		test_single_failures();
		test_sweep();
		test_cut_answer();
		test_cut_resaved();
		test_cut_part();
		test_cut_other();
		test_cut_other_read();
		test_cut_unknown();
		test_cut_marks();
		test_cut_unreadable();
		test_cut_moving();
		test_cut_resumed();
		test_cut_shrunk();
		test_cut_grown();
		test_cut_theirs_shrunk();
		test_cut_failing();
		test_cut_saved_sending();
		test_cut_unflushed();
		test_cut_resend();
		test_cut_sweep();
		test_cut_random(1, RANDOM_ORDINARY);
	}
	kind = &server_kinds[0];
	test_close_silent();
	CHECK(spy.name_sets == 0U);

	printf("remote-change-host-test: %d failures\n", test_failures);
	return test_failures != 0;
}

/* The bytes of the file of marks of the one change; -1 when there is none. */
static ssize_t
marks_load(
	struct world *world,
	unsigned char *bytes,
	size_t size)
{
	DIR *directory;
	struct dirent *item;
	char path[1500];
	FILE *file;
	char newest[22];
	ssize_t length;
	size_t name;

	length = -1;
	newest[0] = '\0';
	directory = opendir(world->edit_dir);
	if (directory == NULL)
		return -1;
	while ((item = readdir(directory)) != NULL) {
		name = strlen(item->d_name);
		if (name != 21U || strcmp(item->d_name + 16, ".hash") != 0 || strcmp(item->d_name, newest) < 0)
			continue;
		memcpy(newest, item->d_name, sizeof(newest));
		snprintf(path, sizeof(path), "%s/%s", world->edit_dir, item->d_name);
		file = fopen(path, "r");
		if (file == NULL)
			continue;
		length = (ssize_t)fread(bytes, 1, size, file);
		(void)fclose(file);
	}
	(void)closedir(directory);
	return length;
}

/* A number of count bytes, the lowest first. */
static uint64_t
marks_number(
	const unsigned char *bytes,
	unsigned count)
{
	uint64_t number;
	unsigned index;

	number = 0;
	for (index = 0; index < count; index++)
		number |= (uint64_t)bytes[index] << (8U * index);
	return number;
}

/* The spy's action: keeps what the marks and the record say now. */
static void
marks_capture(
	void *server)
{
	(void)server;
	marks_seen.length = marks_load(marks_seen.world, marks_seen.bytes, sizeof(marks_seen.bytes));
	marks_seen.sending = record_says(marks_seen.world, "sending 1");
	marks_seen.reads = spy_calls(SPY_READ);
	marks_seen.writes = spy_calls(SPY_WRITE);
}

/* Has the marks kept right before the nth call of op. */
static void
marks_watch(
	struct world *world,
	int op,
	unsigned nth)
{
	memset(&marks_seen, 0, sizeof(marks_seen));
	marks_seen.world = world;
	marks_seen.length = -1;
	spy_before(op, nth, marks_capture);
}

/* The first 16 bytes of the SHA-256 of each 32 KiB begun, the rest zero. */
static void
marks_piece_hashes(
	const unsigned char *bytes,
	size_t size,
	unsigned char *hashes)
{
	struct cryc_sha256 hash;
	unsigned char digest[CRYC_SHA256_SIZE];
	size_t piece;
	size_t length;

	memset(hashes, 0, 32);
	for (piece = 0; piece < 2U && piece * 32768U < size; piece++) {
		length = size - piece * 32768U;
		if (length > 32768U)
			length = 32768U;
		cryc_sha256_init(&hash);
		cryc_sha256_update(&hash, bytes + piece * 32768U, length);
		cryc_sha256_final(&hash, digest);
		memcpy(hashes + piece * 16U, digest, 16);
	}
}

/* The marks kept are a file of marks for a server's file of size bytes, to be left target bytes long. */
static int
marks_has_header(
	uint64_t size,
	uint64_t target)
{
	if (marks_seen.length < 64 || memcmp(marks_seen.bytes, "RFMARKS1", 8) != 0)
		return 0;
	return marks_number(marks_seen.bytes + 16, 4) == UNIT && marks_number(marks_seen.bytes + 20, 4) == 32768U &&
	       marks_number(marks_seen.bytes + 24, 8) == size && marks_number(marks_seen.bytes + 32, 8) == target;
}

/* The marks kept say that the unit held (after: was sent) size bytes of these. */
static int
marks_holds(
	uint64_t unit,
	int after,
	const unsigned char *bytes,
	size_t size)
{
	const unsigned char *entry;
	unsigned char hashes[32];
	size_t at;

	at = 64U + (size_t)unit * 80U;
	if (marks_seen.length < 0 || (size_t)marks_seen.length < at + 80U)
		return 0;
	entry = marks_seen.bytes + at;
	if (marks_number(entry + (after != 0 ? 4 : 0), 4) != size)
		return 0;
	marks_piece_hashes(bytes, size, hashes);
	return memcmp(entry + (after != 0 ? 40 : 8), hashes, 32) == 0;
}

/* A truncating open of a file the server has. */
static void
empty_begin(
	struct world *world,
	const char *path,
	struct rf_change **change,
	int *descriptor)
{
	struct rf_info info;
	struct rf_version version;

	server_look(world, path, &info);
	rf_version_of(&info, &version);
	CHECK(rf_changes_begin_empty(world->changes, NODE, path, &version, change, descriptor) == 0);
}

/* The program that opened it closes it. */
static void
empty_release(
	struct world *world,
	struct rf_change *change,
	int descriptor)
{
	struct timespec modified;

	modified.tv_sec = 3000;
	modified.tv_nsec = 0;
	rf_changes_leave(world->changes, change, RF_CHANGE_CHANGED, &modified, &modified);
	(void)close(descriptor);
}

/* Waits until no file of a change is left. */
static int
wait_no_edits(
	struct world *world,
	int ms)
{
	int64_t until;

	until = now_ms() + ms;
	while (edit_files(world) != 0U) {
		if (now_ms() >= until)
			return 0;
		pause_ms(2);
	}
	return 1;
}

/* The marks on the disk: what the server had, before the first write, and gone with the change. */
static void
test_marks(void)
{
	struct world world;
	struct content content;
	struct rf_change *change;
	struct rf_change *newer;
	unsigned char *old;
	unsigned char *bytes;
	char name[64];
	char path[1500];
	char hash_path[1500];
	DIR *directory;
	struct dirent *item;
	FILE *file;
	size_t size;
	size_t length;
	uint64_t unit;
	int descriptor;
	int newer_descriptor;
	int ended;
	struct fsync_result result;

	/* A MODIFY hashed its bytes: nothing is read from the server, and every unit is kept before the first write. */
	size = 300U * 1024U;
	old = malloc(size);
	if (old == NULL)
		exit(2);
	pattern(old, size, 1);
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", size, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, UNIT + 5U, 100, 2);
	bytes = content_bytes(&content, &length);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	marks_watch(&world, SPY_WRITE, 1);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(marks_seen.sending != 0 && marks_seen.reads == 0U);
	CHECK(marks_has_header(size, size));
	for (unit = 0; unit < 5U; unit++) {
		length = size - (size_t)unit * UNIT;
		if (length > UNIT)
			length = UNIT;
		CHECK(marks_holds(unit, 0, old + unit * UNIT, length));
	}
	CHECK(marks_holds(1, 1, bytes + UNIT, UNIT));
	CHECK(edit_files(&world) == 0U);
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	free(old);
	content_close(&content);
	world_close(&world);

	/* While an fsync waits, the hashes are read for hash_ms only; what is past it is sent without being known. */
	world_hash_ms = 100;
	world_open(&world, 2, 20);
	world_hash_ms = 0;
	size = 40U * (size_t)UNIT;
	old = malloc(size);
	if (old == NULL)
		exit(2);
	pattern(old, size, 5);
	server_put(&world, "big", size, 5);
	empty_begin(&world, "big", &change, &descriptor);
	CHECK(pwrite(descriptor, old, size, 0) == (ssize_t)size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_delay_plan(SPY_READ, 1, 400);
	empty_release(&world, change, descriptor);
	wait_calls(SPY_READ, 1);
	if (spy_calls(SPY_READ) != 0) {
		/* The change is there while its read is held back. */
		result_open(&result);
		rf_changes_sync(world.changes, change, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == 0);
	}
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(spy_calls(SPY_READ) == 1U);
	CHECK(spy.writes == 2U && spy.write_offset[0] == 16U * UNIT && spy.write_size[0] == 16U * UNIT);
	CHECK(spy.writes == 2U && spy.write_offset[1] == 32U * UNIT && spy.write_size[1] == 8U * UNIT);
	CHECK(server_is(&world, "big", old, size));
	world_close(&world);

	/* With no fsync waiting, the time does not stop the reading. */
	world_hash_ms = 100;
	world_open(&world, 2, 20);
	world_hash_ms = 0;
	server_put(&world, "big", size, 5);
	empty_begin(&world, "big", &change, &descriptor);
	CHECK(pwrite(descriptor, old, size, 0) == (ssize_t)size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_delay_plan(SPY_READ, 1, 400);
	empty_release(&world, change, descriptor);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(spy_calls(SPY_READ) == 3U && spy.writes == 0U);
	CHECK(server_is(&world, "big", old, size));
	free(old);
	world_close(&world);

	/* A new size of 0: nothing is read, the marks are made for the old size, and the file is only cut. */
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 200000, 3);
	empty_begin(&world, "a.txt", &change, &descriptor);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	marks_watch(&world, SPY_RESIZE, 1);
	empty_release(&world, change, descriptor);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(spy_calls(SPY_READ) == 0U);
	CHECK(marks_has_header(200000, 0));
	CHECK(server_is(&world, "a.txt", NULL, 0));
	CHECK(edit_files(&world) == 0U);
	world_close(&world);

	/* Marks that cannot be written (a folder in their place): the change is sent all the same. */
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 20, 2);
	bytes = content_bytes(&content, &length);
	name[0] = '\0';
	directory = opendir(world.edit_dir);
	CHECK(directory != NULL);
	while (directory != NULL && (item = readdir(directory)) != NULL) {
		if (strlen(item->d_name) == 21U && strcmp(item->d_name + 16, ".edit") == 0)
			snprintf(name, sizeof(name), "%.16s", item->d_name);
	}
	if (directory != NULL)
		(void)closedir(directory);
	CHECK(name[0] != '\0');
	snprintf(hash_path, sizeof(hash_path), "%s/%s.hash", world.edit_dir, name);
	CHECK(mkdir(hash_path, 0700) == 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", bytes, length));
	CHECK(record_says(&world, "number") == 0);
	free(bytes);
	content_close(&content);
	world_close(&world);

	/* A change that is thrown away takes its marks with it. */
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 20, 2);
	spy_plan(SPY_WRITE, 1, SPY_ERRNO, EACCES, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(marks_load(&world, marks_seen.bytes, sizeof(marks_seen.bytes)) >= 64);
	content_close(&content);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	empty_begin(&world, "a.txt", &newer, &newer_descriptor);
	CHECK(pwrite(newer_descriptor, "new", 3, 0) == 3);
	empty_release(&world, newer, newer_descriptor);
	CHECK(wait_no_edits(&world, LONG_MS));
	CHECK(server_is(&world, "a.txt", (const unsigned char *)"new", 3));
	world_close(&world);

	/* Marks of no change, left by a run that stopped, go when the edits are opened again. */
	world_open(&world, 2, 20);
	snprintf(path, sizeof(path), "%s/0000000000000099.hash", world.edit_dir);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file != NULL)
		(void)fclose(file);
	world_stop(&world);
	world_start(&world);
	ended = access(path, F_OK);
	CHECK(ended != 0 && errno == ENOENT);
	world_close(&world);
	printf("marks: kept before the first write, limited by hash_ms, gone with the change\n");
}

/* The units whose hashes are not known are read from the server before the first write. */
static void
test_learn(void)
{
	struct world world;
	struct rf_change *change;
	struct rf_change *newer;
	unsigned char *old;
	unsigned char *bytes;
	size_t size;
	size_t length;
	uint64_t unit;
	int64_t started;
	int descriptor;
	int newer_descriptor;

	/* A truncating open: what the server had is read and kept, and only the unit that differs is sent. */
	size = 3U * (size_t)UNIT - 100U;
	old = malloc(size);
	bytes = malloc(size);
	if (old == NULL || bytes == NULL)
		exit(2);
	pattern(old, size, 1);
	memcpy(bytes, old, size);
	pattern(bytes + UNIT, UNIT, 9);
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", size, 1);
	empty_begin(&world, "a.txt", &change, &descriptor);
	CHECK(pwrite(descriptor, bytes, size, 0) == (ssize_t)size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	marks_watch(&world, SPY_WRITE, 1);
	empty_release(&world, change, descriptor);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(marks_seen.sending != 0 && marks_seen.reads >= 1U);
	CHECK(marks_has_header(size, size));
	for (unit = 0; unit < 3U; unit++) {
		length = size - (size_t)unit * UNIT;
		if (length > UNIT)
			length = UNIT;
		CHECK(marks_holds(unit, 0, old + unit * UNIT, length));
	}
	CHECK(spy.writes == 1U && spy.write_offset[0] == UNIT && spy.write_size[0] == UNIT);
	CHECK(server_is(&world, "a.txt", bytes, size));
	CHECK(edit_files(&world) == 0U);
	world_close(&world);

	/* A server's file that cannot be opened to read is sent without reading. */
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", size, 1);
	empty_begin(&world, "a.txt", &change, &descriptor);
	CHECK(pwrite(descriptor, bytes, size, 0) == (ssize_t)size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.deny_read = 1;
	(void)pthread_mutex_unlock(&spy.lock);
	empty_release(&world, change, descriptor);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(spy_calls(SPY_READ) == 0U && spy_calls(SPY_OPEN_FILE) == 2U);
	CHECK(spy.writes == 1U && spy.write_offset[0] == 0 && spy.write_size[0] == size);
	CHECK(server_is(&world, "a.txt", bytes, size));
	world_close(&world);

	/* A connection lost while reading is waited out like one lost while writing. */
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", size, 1);
	empty_begin(&world, "a.txt", &change, &descriptor);
	CHECK(pwrite(descriptor, bytes, size, 0) == (ssize_t)size);
	spy_plan(SPY_READ, 1, SPY_CUT_BEFORE, 0, 0);
	empty_release(&world, change, descriptor);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(spy_calls(SPY_READ) >= 2U);
	CHECK(spy.writes == 1U && spy.write_offset[0] == UNIT && spy.write_size[0] == UNIT);
	CHECK(server_is(&world, "a.txt", bytes, size));
	world_close(&world);
	free(old);
	free(bytes);

	/* One who waits for the change ends the reading at once; what was read is kept. */
	size = 40U * (size_t)UNIT;
	old = malloc(size);
	if (old == NULL)
		exit(2);
	pattern(old, size, 5);
	pattern(old + 20U * UNIT, UNIT, 9);
	world_open(&world, 2, 20);
	server_put(&world, "big", size, 5);
	empty_begin(&world, "big", &change, &descriptor);
	CHECK(pwrite(descriptor, old, size, 0) == (ssize_t)size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_delay_plan(SPY_READ, 2, 10000);
	empty_release(&world, change, descriptor);
	wait_calls(SPY_READ, 2);
	started = now_ms();
	empty_begin(&world, "big", &newer, &newer_descriptor);
	CHECK(now_ms() - started < 3000);
	rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
	(void)close(newer_descriptor);
	CHECK(wait_no_edits(&world, LONG_MS));
	CHECK(spy_calls(SPY_READ) == 4U);
	CHECK(spy.read_offset[2] == 16U * UNIT && spy.read_offset[3] == 32U * UNIT);
	CHECK(spy.writes == 1U && spy.write_offset[0] == 20U * UNIT && spy.write_size[0] == UNIT);
	CHECK(server_is(&world, "big", old, size));
	world_close(&world);

	/* A halt ends the reading at once. */
	world_open(&world, 2, 20);
	server_put(&world, "big", size, 5);
	empty_begin(&world, "big", &change, &descriptor);
	CHECK(pwrite(descriptor, old, size, 0) == (ssize_t)size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_delay_plan(SPY_READ, 1, 10000);
	empty_release(&world, change, descriptor);
	wait_calls(SPY_READ, 1);
	started = now_ms();
	rf_changes_halt(world.changes);
	CHECK(now_ms() - started < 3000);
	CHECK(spy_calls(SPY_WRITE) == 0U && spy_calls(SPY_READ) == 1U);
	world.forgotten = 1;
	world_close(&world);
	free(old);
	printf("learn: read before writing, the same kept back, yields to a taker and to a halt\n");
}

/* Another client writes the first unit of the file, of its own bytes and the same size. */
static void
rewrite_as_theirs(
	void *server)
{
	theirs_change(server, "a.txt", 0, UNIT, 0);
}

/*
 * Another writes before the nth call of op, after the first read and before the
 * first write or cut of a change that makes the file new_size bytes: the change
 * stops, nothing is written or cut, and theirs stays.
 */
static void
other_before(
	int op,
	unsigned nth,
	size_t old_size,
	size_t new_size)
{
	struct world world;
	struct rf_change *change;
	unsigned char *old;
	unsigned char *bytes;
	unsigned char *theirs;
	int descriptor;

	old = malloc(old_size);
	bytes = malloc(old_size);
	theirs = malloc(old_size);
	if (old == NULL || bytes == NULL || theirs == NULL)
		exit(2);
	pattern(old, old_size, 1);
	memcpy(bytes, old, old_size);
	bytes[new_size - 10U] ^= 0xffU;
	memcpy(theirs, old, old_size);
	pattern(theirs, UNIT, 77);
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", old_size, 1);
	empty_begin(&world, "a.txt", &change, &descriptor);
	CHECK(pwrite(descriptor, bytes, new_size, 0) == (ssize_t)new_size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_before(op, nth, rewrite_as_theirs);
	empty_release(&world, change, descriptor);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(spy_calls(op) >= nth);
	CHECK(spy_calls(SPY_WRITE) == 0U && spy_calls(SPY_RESIZE) == 0U);
	CHECK(server_is(&world, "a.txt", theirs, old_size));
	world_close(&world);
	free(theirs);
	free(bytes);
	free(old);
}

/*
 * A file that shrinks to new_size, with the byte at changed changed: the
 * server's file is cut first, after the head of the unit the cut is in was read
 * and kept as what that unit holds after, and then the units that differ are
 * written.
 */
static void
test_shrink_marks(
	size_t old_size,
	size_t new_size,
	size_t changed)
{
	struct world world;
	struct rf_change *change;
	unsigned char *old;
	unsigned char *bytes;
	size_t length;
	size_t unit;
	size_t start;
	int descriptor;

	old = malloc(old_size);
	bytes = malloc(old_size);
	if (old == NULL || bytes == NULL)
		exit(2);
	pattern(old, old_size, 1);
	memcpy(bytes, old, old_size);
	if (new_size != 0)
		bytes[changed] ^= 0xffU;
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", old_size, 1);
	empty_begin(&world, "a.txt", &change, &descriptor);
	if (new_size != 0)
		CHECK(pwrite(descriptor, bytes, new_size, 0) == (ssize_t)new_size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	marks_watch(&world, SPY_RESIZE, 1);
	empty_release(&world, change, descriptor);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(marks_seen.sending != 0 && marks_seen.writes == 0U);
	CHECK(marks_has_header(old_size, new_size));
	CHECK(server_is(&world, "a.txt", bytes, new_size));
	CHECK(spy_calls(SPY_RESIZE) == 1U);
	if (new_size == 0) {
		CHECK(spy_calls(SPY_READ) == 0U && spy_calls(SPY_WRITE) == 0U);
	} else {
		/* The unit the cut is in: all of it before, its head after, and the head read once. */
		unit = new_size / UNIT;
		start = unit * UNIT;
		length = old_size - start;
		if (length > UNIT)
			length = UNIT;
		CHECK(marks_holds(unit, 0, old + start, length));
		CHECK(marks_holds(unit, 1, old + start, new_size - start));
		CHECK(marks_seen.reads == 2U && spy.read_offset[1] == start && spy.read_size[1] == new_size - start);
		start = changed / UNIT * UNIT;
		length = new_size - start;
		if (length > UNIT)
			length = UNIT;
		CHECK(spy.writes == 1U && spy.write_offset[0] == start && spy.write_size[0] == length);
	}
	world_close(&world);
	free(bytes);
	free(old);
}

/*
 * A file that grows from old_size, in the middle of a unit, to new_size: the
 * head of that unit is read from the server, the first write ends at a multiple
 * of 32 KiB, and what that unit holds after it is the head and what was sent.
 * A byte of the head is changed when the server's end is in the first piece,
 * so that the unit is sent again at the end.
 */
static void
test_grow_marks(
	size_t old_size,
	size_t new_size)
{
	struct world world;
	struct rf_change *change;
	unsigned char *old;
	unsigned char *bytes;
	unsigned char *first;
	size_t piece_end;
	unsigned writes;
	int descriptor;

	old = malloc(old_size);
	bytes = malloc(new_size);
	first = malloc(new_size);
	if (old == NULL || bytes == NULL || first == NULL)
		exit(2);
	pattern(old, old_size, 1);
	pattern(bytes, new_size, 9);
	memcpy(bytes, old, old_size);
	piece_end = (old_size / 32768U + 1U) * 32768U;
	writes = 2U;
	if (piece_end == 32768U) {
		bytes[100] ^= 0xffU;
		writes = 4U;
	}
	memcpy(first, bytes, new_size);
	memcpy(first, old, old_size);
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", old_size, 1);
	empty_begin(&world, "a.txt", &change, &descriptor);
	CHECK(pwrite(descriptor, bytes, new_size, 0) == (ssize_t)new_size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	marks_watch(&world, SPY_WRITE, 1);
	empty_release(&world, change, descriptor);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(marks_seen.sending != 0 && marks_has_header(old_size, new_size));
	CHECK(marks_holds(0, 0, old, old_size));
	CHECK(marks_holds(0, 1, first, piece_end));
	CHECK(spy_calls(SPY_READ) == 2U && spy.read_offset[1] == 0 && spy.read_size[1] == old_size);
	CHECK(spy.writes == writes && spy.write_offset[0] == old_size && spy.write_size[0] == piece_end - old_size);
	if (piece_end < UNIT) {
		CHECK(spy.write_offset[1] == piece_end && spy.write_size[1] == UNIT - piece_end);
		CHECK(spy.write_offset[2] == UNIT && spy.write_size[2] == new_size - UNIT);
		CHECK(spy.write_offset[3] == 0 && spy.write_size[3] == UNIT);
	} else {
		CHECK(spy.write_offset[1] == UNIT && spy.write_size[1] == new_size - UNIT);
	}
	CHECK(server_is(&world, "a.txt", bytes, new_size));
	world_close(&world);
	free(first);
	free(bytes);
	free(old);
}

/*
 * A save over a change being sent: the newer one reads what the server has
 * now, and writes only what differs from it.
 */
static void
test_resave_marks(void)
{
	struct world world;
	struct rf_change *change;
	struct rf_change *newer;
	unsigned char *old;
	unsigned char *first;
	unsigned char *second;
	size_t size;
	int descriptor;
	int newer_descriptor;

	size = 40U * (size_t)UNIT;
	old = malloc(size);
	first = malloc(size);
	second = malloc(size);
	if (old == NULL || first == NULL || second == NULL)
		exit(2);
	pattern(old, size, 1);
	pattern(first, size, 5);
	memcpy(second, old, size);
	memcpy(second, first, 16U * UNIT);
	pattern(second + 5U * UNIT, UNIT, 9);
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", size, 1);
	empty_begin(&world, "a.txt", &change, &descriptor);
	CHECK(pwrite(descriptor, first, size, 0) == (ssize_t)size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_delay_plan(SPY_WRITE, 2, 10000);
	empty_release(&world, change, descriptor);
	wait_calls(SPY_WRITE, 2);
	empty_begin(&world, "a.txt", &newer, &newer_descriptor);
	CHECK(pwrite(newer_descriptor, second, size, 0) == (ssize_t)size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	marks_watch(&world, SPY_WRITE, 1);
	empty_release(&world, newer, newer_descriptor);
	CHECK(wait_no_edits(&world, LONG_MS));
	CHECK(spy_calls(SPY_READ) == 3U);
	CHECK(marks_holds(0, 0, first, UNIT));
	CHECK(marks_holds(16, 0, old + 16U * UNIT, UNIT));
	CHECK(spy.writes == 1U && spy.write_offset[0] == 5U * UNIT && spy.write_size[0] == UNIT);
	CHECK(server_is(&world, "a.txt", second, size));
	world_close(&world);
	free(second);
	free(first);
	free(old);
	printf("edges: cut first, heads from the server, a save over one being sent reads again\n");
}

/*
 * A round after one that ended: the marks are made again, so a unit written in
 * the round before and not in this one says only what the server has of it
 * now, not what it had before that write, which another may bring back.
 */
static void
test_round_marks(void)
{
	struct world world;
	struct content content;
	struct fsync_result first;
	struct fsync_result second;
	unsigned char *sent;
	unsigned char *bytes;
	size_t size;
	size_t length;

	size = 3U * (size_t)UNIT;
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", size, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	result_open(&first);
	rf_changes_sync(world.changes, content.change, result_done, &first);
	CHECK(result_wait(&first, LONG_MS) == 0);
	sent = content_bytes(&content, &length);
	content_write(&content, UNIT + 10U, 100, 3);
	bytes = content_bytes(&content, &length);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	marks_watch(&world, SPY_WRITE, 1);
	result_open(&second);
	rf_changes_sync(world.changes, content.change, result_done, &second);
	CHECK(result_wait(&second, LONG_MS) == 0);
	CHECK(marks_holds(0, 0, sent, UNIT));
	CHECK(marks_seen.length >= 64 + 80 && marks_number(marks_seen.bytes + 64 + 4, 4) == UINT32_MAX);
	CHECK(spy.writes == 1U && spy.write_offset[0] == UNIT);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	free(sent);
	content_close(&content);
	world_close(&world);
	printf("edges: a later round's marks say only what the server has now\n");
}

/*
 * After a close that failed (how 0), or after a flush that failed and then a
 * save over the change (how 1) or a new run and a save (how 2), everything is
 * sent again: the server may show bytes it did not keep.
 */
static void
test_resend(
	int how)
{
	struct world world;
	struct content content;
	struct rf_change *change;
	unsigned char *bytes;
	size_t size;
	size_t length;
	int descriptor;

	size = 3U * (size_t)UNIT;
	world_open(&world, 2, 5);
	server_put(&world, "a.txt", size, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, size, 2);
	bytes = content_bytes(&content, &length);
	if (how == 0)
		spy_plan(SPY_CLOSE_FILE, 1, SPY_ERRNO, EIO, 0);
	else
		spy_plan(SPY_FLUSH, 1, SPY_ERRNO, EIO, 1);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	if (how == 0) {
		CHECK(wait_ended(&world, 1, LONG_MS));
		/* The server may be read, only to keep what is there: all of it is still written again, as it was saved. */
		CHECK(spy.writes == 2U && spy.write_size[0] == size && spy.write_size[1] == size);
		CHECK(spy.write_offset[0] == 0 && spy.write_offset[1] == 0);
		CHECK(server_is(&world, "a.txt", bytes, size));
	} else {
		CHECK(wait_blocked(&world, 1, LONG_MS));
		content_close(&content);
		if (how == 2) {
			world_stop(&world);
			world_start(&world);
		}
		spy_plan(0, 0, SPY_PASS, 0, 0);
		empty_begin(&world, "a.txt", &change, &descriptor);
		CHECK(pwrite(descriptor, bytes, size, 0) == (ssize_t)size);
		empty_release(&world, change, descriptor);
		/* The older one, held, ends too; the one of the earlier run stays. */
		CHECK(wait_ended(&world, how == 1 ? 2U : 1U, LONG_MS));
		/* The server may be read, only to keep what is there: all of it is still written, once, from the start. */
		CHECK(spy.writes == 1U && spy.write_offset[0] == 0 && spy.write_size[0] == size);
		CHECK(server_is(&world, "a.txt", bytes, size));
	}
	free(bytes);
	if (how == 0)
		content_close(&content);
	world_close(&world);
	printf("edges: all is sent again after a failed %s\n", how == 0 ? "close" : how == 1 ? "flush, saved over" : "flush, a new run");
}

/*
 * A MODIFY of a file an earlier run left half flushed: the bytes of the copy
 * are not taken as what the server has, so everything is sent again.
 */
static void
test_resend_modify(void)
{
	struct world world;
	struct content content;
	unsigned char *bytes;
	size_t size;
	size_t length;

	size = 3U * (size_t)UNIT;
	world_open(&world, 2, 5);
	server_put(&world, "a.txt", size, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, size, 2);
	spy_plan(SPY_FLUSH, 1, SPY_ERRNO, EIO, 1);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	content_close(&content);
	world_stop(&world);
	world_start(&world);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 3);
	bytes = content_bytes(&content, &length);
	content_release(&world, &content, RF_CHANGE_CHANGED, 3000);
	CHECK(wait_ended(&world, 1, LONG_MS));
	/* The server may be read, only to keep what is there: all of it is still written, once, from the start. */
	CHECK(spy.writes == 1U && spy.write_offset[0] == 0 && spy.write_size[0] == size);
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("edges: a MODIFY after an unflushed run sends all of it again\n");
}

/*
 * A flush that was late, then a close that went well, then the server loses
 * its power: it keeps the time of the overwrite and not its bytes.  On the new
 * connection the file is read again and what differs is sent.
 */
static void
test_late_flush_lost(void)
{
	struct world world;
	struct content content;
	struct rf_info info;
	unsigned char *bytes;
	unsigned char *old;
	size_t size;
	size_t length;

	kind = &server_kinds[1];
	size = 3U * (size_t)UNIT;
	world_open(&world, 2, 1500);
	server_put(&world, "a.txt", size, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, size, 2);
	bytes = content_bytes(&content, &length);
	spy_plan(SPY_FLUSH, 1, SPY_ERRNO, ETIMEDOUT, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	wait_calls(SPY_CLOSE_FILE, 1);
	pause_ms(50);
	server_look(&world, "a.txt", &info);
	server_away(&world);
	rf_fake_cut(world.host);
	old = malloc(size);
	if (old == NULL)
		exit(2);
	pattern(old, size, 1);
	CHECK(rf_fake_put(world.host, "a.txt", old, size, 0644, info.modified.tv_sec) == 0);
	pause_ms(100);
	server_back(&world);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	free(old);
	content_close(&content);
	world_close(&world);
	kind = &server_kinds[0];
	printf("edges: bytes a server lost with its power are sent again\n");
}

/* Another writes while the marks go to the disk, before the first write: the change stops and theirs stays. */
static void
test_other_at_marks(void)
{
	struct world world;
	struct content content;
	size_t size;

	size = 100000U;
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", size, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 20, 2);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&fault_lock);
	marks_write_of_theirs = size;
	(void)pthread_mutex_unlock(&fault_lock);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(spy_calls(SPY_WRITE) == 0U);
	CHECK(theirs_is(&world, "a.txt", size));
	content_close(&content);
	world_close(&world);
	printf("edges: another's writing while the marks are kept stops the change\n");
}

/* The known units of a long file, past one batch of entries, are all in the marks before the first write. */
static void
test_marks_batch(void)
{
	struct world world;
	struct content content;
	unsigned char *old;
	unsigned char *bytes;
	size_t size;
	size_t length;
	uint64_t unit;
	unsigned index;
	static const uint64_t units[] = { 0, 1, 255, 256, 299 };

	size = 300U * (size_t)UNIT;
	old = malloc(size);
	if (old == NULL)
		exit(2);
	pattern(old, size, 1);
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", size, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &length);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	marks_watch(&world, SPY_WRITE, 1);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(marks_has_header(size, size));
	for (index = 0; index < sizeof(units) / sizeof(units[0]); index++) {
		unit = units[index];
		CHECK(marks_holds(unit, 0, old + unit * UNIT, UNIT));
	}
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	free(old);
	content_close(&content);
	world_close(&world);
	printf("marks: more than one batch of entries is kept\n");
}

/*
 * Marks of an earlier round that cannot be made again (the file is read only)
 * are taken away before anything is written; when they cannot be taken away
 * either, nothing is written until they can.
 */
static void
test_stale_marks(
	int removable)
{
	struct world world;
	struct content content;
	unsigned char *bytes;
	char name[64];
	char path[1500];
	DIR *directory;
	struct dirent *item;
	FILE *file;
	size_t length;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 20, 2);
	bytes = content_bytes(&content, &length);
	name[0] = '\0';
	directory = opendir(world.edit_dir);
	CHECK(directory != NULL);
	while (directory != NULL && (item = readdir(directory)) != NULL) {
		if (strlen(item->d_name) == 21U && strcmp(item->d_name + 16, ".edit") == 0)
			snprintf(name, sizeof(name), "%.16s", item->d_name);
	}
	if (directory != NULL)
		(void)closedir(directory);
	CHECK(name[0] != '\0');
	snprintf(path, sizeof(path), "%s/%s.hash", world.edit_dir, name);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file != NULL) {
		(void)fputs("older marks", file);
		(void)fclose(file);
	}
	CHECK(chmod(path, 0400) == 0);
	atomic_store(&unlink_refused, removable == 0);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	marks_watch(&world, SPY_WRITE, 1);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	if (removable == 0) {
		pause_ms(500);
		CHECK(spy_calls(SPY_WRITE) == 0U);
		CHECK(record_says(&world, "sending 0"));
		atomic_store(&unlink_refused, 0);
	}
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(marks_seen.sending != 0 && marks_seen.length == -1);
	CHECK(server_is(&world, "a.txt", bytes, length));
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("marks: older ones that cannot be made again %s\n", removable != 0 ? "are taken away" : "hold the write back until they can be taken away");
}

/*
 * A write that the server answers with its own errno may speak for an earlier
 * one as well: nothing is read back, and all is sent again.
 */
static void
test_write_error(
	int error)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct fsync_result result;
	unsigned char *bytes;
	size_t size;
	size_t length;
	int descriptor;

	size = 40U * (size_t)UNIT;
	world_open(&world, 2, 5);
	server_put(&world, "a.txt", size, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, size, 2);
	bytes = content_bytes(&content, &length);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	spy_plan(SPY_WRITE, 2, SPY_ERRNO, error, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	if (error == ENOSPC) {
		CHECK(wait_blocked(&world, 1, LONG_MS));
		result_open(&result);
		rf_changes_sync(world.changes, joined, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == 0);
	}
	rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
	CHECK(wait_ended(&world, 1, LONG_MS));
	/* The server may be read, only to keep what is there: the same writes follow, all of it again from the start. */
	CHECK(spy.writes == 5U && spy.write_offset[2] == 0 && spy.write_size[2] == 16U * UNIT);
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("edges: all is sent again after a write refused with %s\n", error == ENOSPC ? "ENOSPC" : "EIO");
}

/* Unlinks, unless it is a file of marks and the test refuses it. */
int
__wrap_unlink(
	const char *path)
{
	size_t length;
	int refused;

	refused = atomic_load(&unlink_refused);
	length = strlen(path);
	if (refused != 0 && length > 5U && strcmp(path + length - 5U, ".hash") == 0) {
		errno = EPERM;
		return -1;
	}
	return __real_unlink(path);
}

/* Flushes through the fault. */
int
__wrap_fsync(
	int descriptor)
{
	struct stat status;
	char link[64];
	char target[1500];
	size_t theirs;
	ssize_t named_length;
	int named;
	int fail;
	int error;

	meet_fsync();
	theirs = 0;
	named = snprintf(link, sizeof(link), "/proc/self/fd/%d", descriptor);
	named_length = readlink(link, target, sizeof(target) - 1U);
	(void)pthread_mutex_lock(&fault_lock);
	if (named > 0 && named_length > 5 && memcmp(target + named_length - 5, ".hash", 5) == 0) {
		theirs = marks_write_of_theirs;
		marks_write_of_theirs = 0;
	}
	(void)pthread_mutex_unlock(&fault_lock);
	if (theirs != 0)
		theirs_put(spy.host, "a.txt", theirs);
	fail = 0;
	error = 0;
	(void)pthread_mutex_lock(&fault_lock);

	if (fsync_quick != 0) {
		(void)pthread_mutex_unlock(&fault_lock);
		return 0;
	}
	if (fault_armed != 0 && fstat(descriptor, &status) == 0 &&
	    (S_ISDIR(status.st_mode) ? 1 : 0) == fault_directories) {
		if (fault_skip != 0) {
			fault_skip--;
		} else {
			fail = 1;
			error = fault_errno;
			fault_hits++;
			if (fault_persist == 0)
				fault_armed = 0;
		}
	}

	(void)pthread_mutex_unlock(&fault_lock);

	if (fail != 0) {
		errno = error;
		return -1;
	}
	return disk_fake_fsync(descriptor);
}

/* Reads through the slowing. */
ssize_t
__wrap_pread(
	int descriptor,
	void *bytes,
	size_t size,
	off_t offset)
{
	int slow;

	slow = 0;
	(void)pthread_mutex_lock(&read_lock);
	if (slow_reads != 0 && size == UNIT) {
		slow = 1;
		unit_reads++;
	}
	(void)pthread_mutex_unlock(&read_lock);
	if (slow != 0)
		pause_ms(2);
	return __real_pread(descriptor, bytes, size, offset);
}

static void
check(
	int condition,
	const char *text,
	int line)
{
	if (condition)
		return;
	test_failures++;
	fprintf(stderr, "FAIL line %d: %s\n", line, text);
}

static void
fault_arm(
	int directories,
	unsigned skip,
	int persist,
	int error)
{
	(void)pthread_mutex_lock(&fault_lock);
	fault_armed = 1;
	fault_skip = skip;
	fault_directories = directories;
	fault_persist = persist;
	fault_errno = error;
	(void)pthread_mutex_unlock(&fault_lock);
}

static void
fault_disarm(void)
{
	(void)pthread_mutex_lock(&fault_lock);
	fault_armed = 0;
	(void)pthread_mutex_unlock(&fault_lock);
}

static unsigned
fault_count(void)
{
	unsigned hits;

	(void)pthread_mutex_lock(&fault_lock);
	hits = fault_hits;
	(void)pthread_mutex_unlock(&fault_lock);
	return hits;
}

static int64_t
now_ms(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void
pause_ms(
	int ms)
{
	struct timespec wait;

	wait.tv_sec = ms / 1000;
	wait.tv_nsec = (long)(ms % 1000) * 1000000L;
	(void)nanosleep(&wait, NULL);
}

static void
pattern(
	unsigned char *bytes,
	size_t size,
	unsigned seed)
{
	size_t index;

	for (index = 0; index < size; index++)
		bytes[index] = (unsigned char)(index * 31U + index / 4096U + seed * 101U);
}

/* Counts a call and says what is to be done to it. */
static int
spy_step(
	int op,
	void *server,
	int *error)
{
	spy_action action;
	int mode;
	int replace;

	mode = SPY_PASS;
	replace = 0;
	action = NULL;
	(void)pthread_mutex_lock(&spy.lock);

	spy.counts[op]++;
	if (spy.before != NULL && op == spy.before_op && spy.counts[op] == spy.before_nth) {
		action = spy.before;
		spy.before = NULL;
	}
	if (spy.mode != SPY_PASS && op == spy.op &&
	    (spy.counts[op] == spy.nth || (spy.persist != 0 && spy.counts[op] > spy.nth))) {
		mode = spy.mode;
		*error = spy.error;
		spy.failures++;
		replace = spy.replace_at_fault;
		spy.replace_at_fault = 0;
	}

	(void)pthread_mutex_unlock(&spy.lock);
	if (action != NULL)
		action(server);
	if (replace != 0) {
		(void)rf_fake_take(spy.host, "a.txt");
		theirs_put(spy.host, "a.txt", 3U * UNIT + 40000U);
	}
	return mode;
}

static int
spy_open_file(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned flags,
	unsigned mode,
	struct rf_info *info,
	struct rf_file **file)
{
	int what;
	int error;
	int denied;

	/* A refused open is refused to write only as well: the two are one attempt, counted once. */
	(void)pthread_mutex_lock(&spy.lock);
	error = 0;
	if (spy.refused_error != 0 && flags == RF_OPEN_WRITE && strcmp(spy.refused_path, path) == 0)
		error = spy.refused_error;
	spy.refused_error = 0;
	(void)pthread_mutex_unlock(&spy.lock);
	if (error != 0)
		return error;
	what = spy_step(SPY_OPEN_FILE, server, &error);
	if (what == SPY_ERRNO) {
		if ((flags & RF_OPEN_READ) != 0) {
			(void)pthread_mutex_lock(&spy.lock);
			spy.refused_error = error;
			snprintf(spy.refused_path, sizeof(spy.refused_path), "%s", path);
			(void)pthread_mutex_unlock(&spy.lock);
		}
		return error;
	}
	(void)pthread_mutex_lock(&spy.lock);
	denied = spy.deny_read != 0 && (flags & RF_OPEN_READ) != 0;
	(void)pthread_mutex_unlock(&spy.lock);
	if (denied != 0)
		return EACCES;
	error = spy_delay(SPY_OPEN_FILE, call);
	if (error != 0)
		return error;
	if (what == SPY_CUT_BEFORE)
		spy_cut_connection();
	spy_changes_file();
	error = spy_inner->open_file(server, call, path, flags, mode, info, file);
	if (error == 0) {
		(void)pthread_mutex_lock(&spy.lock);
		spy.opened++;
		if (*file == spy.watched)
			spy.watched = NULL;
		(void)pthread_mutex_unlock(&spy.lock);
	}
	if (what == SPY_CUT_AFTER && error == 0) {
		/* The handle goes with the connection; the store lets it go at close. */
		spy_cut_connection();
		call->unsure = 1;
		(void)spy_inner->close_file(server, call, *file, info);
		*file = NULL;
		return ENOTCONN;
	}
	return error;
}

/* Has the server do only some requests of a write, and ends the connection. */
static int
spy_write_part(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	struct rf_fake_plan plan;
	int error;

	server_plain(&plan);
	plan.operation = "write";
	plan.cut = 2;
	(void)pthread_mutex_lock(&spy.lock);
	plan.request = spy.part_request;
	plan.requests = spy.part_requests;
	(void)pthread_mutex_unlock(&spy.lock);
	rf_fake_set(spy.host, &plan);
	error = spy_inner->write(server, call, file, offset, bytes, size);
	spy_go_away();
	spy_count_cut();
	return error;
}

static int
spy_read(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	uint64_t length,
	int (*sink)(void *context, uint64_t offset, const void *bytes, size_t size),
	void *context,
	uint64_t *end)
{
	int what;
	int error;
	int failing;

	error = 0;
	what = spy_step(SPY_READ, server, &error);
	(void)pthread_mutex_lock(&spy.lock);
	if (spy.reads < SPY_WRITES) {
		spy.read_offset[spy.reads] = offset;
		spy.read_size[spy.reads] = length;
		spy.reads++;
	}
	(void)pthread_mutex_unlock(&spy.lock);
	if (what == SPY_ERRNO)
		return error;
	(void)pthread_mutex_lock(&spy.lock);
	failing = spy.read_fail_from != 0 && spy.counts[SPY_READ] >= spy.read_fail_from;
	(void)pthread_mutex_unlock(&spy.lock);
	if (failing != 0)
		return EIO;
	error = spy_delay(SPY_READ, call);
	if (error != 0)
		return error;
	if (what == SPY_CUT_BEFORE)
		spy_cut_connection();
	error = spy_inner->read(server, call, file, offset, length, sink, context, end);
	if (what == SPY_CUT_AFTER && error == 0) {
		spy_cut_connection();
		return ENOTCONN;
	}
	return error;
}

static int
spy_write(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t offset,
	const void *bytes,
	size_t size)
{
	int what;
	int error;
	int delay;
	int waited;
	int ended;

	error = 0;
	what = spy_step(SPY_WRITE, server, &error);
	if (what == SPY_STALL)
		stall_start();
	(void)pthread_mutex_lock(&spy.lock);
	spy.last_file = file;
	if (spy.writes < SPY_WRITES) {
		spy.write_offset[spy.writes] = offset;
		spy.write_size[spy.writes] = size;
		spy.writes++;
	}
	(void)pthread_mutex_unlock(&spy.lock);

	/* A slow or a stalled write, which the framework may give up; only a slow one is heard from. */
	for (waited = 0; ; waited += 5) {
		(void)pthread_mutex_lock(&spy.lock);
		delay = spy.write_delay_ms;
		(void)pthread_mutex_unlock(&spy.lock);
		if (waited >= delay)
			break;
		ended = rf_call_ended(call);
		if (ended != 0) {
			spy_wrote_failed();
			return ended;
		}
		if (delay < 1000)
			rf_call_progress(call);
		pause_ms(5);
	}

	spy_retry(SPY_WRITE);
	spy_changes_file();
	if (what == SPY_ERRNO) {
		spy_wrote_failed();
		return error;
	}
	error = spy_delay(SPY_WRITE, call);
	if (error != 0) {
		spy_wrote_failed();
		return error;
	}
	if (what == SPY_PART) {
		error = spy_write_part(server, call, file, offset, bytes, size);
		return error;
	}
	if (what == SPY_CUT_BEFORE)
		spy_cut_connection();
	error = spy_inner->write(server, call, file, offset, bytes, size);
	if (what == SPY_CUT_AFTER && error == 0) {
		spy_cut_connection();
		call->unsure = 1;
		return ENOTCONN;
	}
	return error;
}

static int
spy_resize(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	uint64_t size)
{
	int what;
	int error;

	error = 0;
	what = spy_step(SPY_RESIZE, server, &error);
	(void)pthread_mutex_lock(&spy.lock);
	spy.closes_before_resize = spy.watched_closes;
	(void)pthread_mutex_unlock(&spy.lock);
	spy_changes_file();
	if (what == SPY_ERRNO)
		return error;
	error = spy_delay(SPY_RESIZE, call);
	if (error != 0)
		return error;
	if (what == SPY_CUT_BEFORE)
		spy_cut_connection();
	error = spy_inner->resize(server, call, file, size);
	if (what == SPY_CUT_AFTER && error == 0) {
		spy_cut_connection();
		call->unsure = 1;
		return ENOTCONN;
	}
	return error;
}

static int
spy_flush(
	void *server,
	struct rf_call *call,
	struct rf_file *file)
{
	int what;
	int error;

	error = 0;
	what = spy_step(SPY_FLUSH, server, &error);
	if (what == SPY_ERRNO)
		return error;
	error = spy_delay(SPY_FLUSH, call);
	if (error != 0)
		return error;
	if (what == SPY_CUT_BEFORE)
		spy_cut_connection();
	error = spy_inner->flush(server, call, file);
	if (what == SPY_CUT_AFTER && error == 0) {
		spy_cut_connection();
		return ENOTCONN;
	}
	return error;
}

static int
spy_close_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	struct rf_info *info)
{
	int what;
	int error;
	int closed;
	int silent;
	int late;

	/* The handle is let go of whatever is answered. */
	error = 0;
	what = spy_step(SPY_CLOSE_FILE, server, &error);
	(void)pthread_mutex_lock(&spy.lock);
	if (spy.watched != NULL && file == spy.watched)
		spy.watched_closes++;
	(void)pthread_mutex_unlock(&spy.lock);
	late = spy_delay(SPY_CLOSE_FILE, call);
	if (what == SPY_CUT_BEFORE)
		spy_cut_connection();
	closed = spy_inner->close_file(server, call, file, info);
	if (late != 0)
		closed = late;
	(void)pthread_mutex_lock(&spy.lock);
	spy.closed++;
	spy.write_failed = 0;
	(void)pthread_mutex_unlock(&spy.lock);
	spy_retry(SPY_CLOSE_FILE);
	(void)pthread_mutex_lock(&spy.lock);
	silent = spy.close_silent;
	(void)pthread_mutex_unlock(&spy.lock);
	if (silent != 0)
		info->kind = RF_KIND_NONE;
	if (what == SPY_ERRNO)
		return error;
	if (what == SPY_CUT_AFTER) {
		spy_cut_connection();
		return ENOTCONN;
	}
	return closed;
}

static int
spy_set(
	void *server,
	struct rf_call *call,
	const char *path,
	unsigned which,
	const struct rf_info *info)
{
	int what;
	int error;

	/* Counted apart, and met by the faults of a setting of the time. */
	(void)pthread_mutex_lock(&spy.lock);
	spy.name_sets++;
	(void)pthread_mutex_unlock(&spy.lock);
	spy_meddle();
	error = 0;
	what = spy_step(SPY_SET_FILE, server, &error);
	if (what == SPY_ERRNO)
		return error;
	if (what == SPY_CUT_BEFORE)
		rf_fake_cut(spy.host);
	error = spy_inner->set(server, call, path, which, info);
	if (what == SPY_CUT_AFTER && error == 0) {
		rf_fake_cut(spy.host);
		return ENOTCONN;
	}
	return error;
}

static int
spy_set_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	unsigned which,
	const struct rf_info *info)
{
	int what;
	int error;

	error = 0;
	what = spy_step(SPY_SET_FILE, server, &error);
	spy_changes_file();
	if (what == SPY_ERRNO)
		return error;
	error = spy_delay(SPY_SET_FILE, call);
	if (error != 0)
		return error;
	if (what == SPY_CUT_BEFORE)
		spy_cut_connection();
	error = spy_inner->set_file(server, call, file, which, info);
	if (what == SPY_CUT_AFTER && error == 0) {
		spy_cut_connection();
		return ENOTCONN;
	}
	return error;
}

static int
spy_look_file(
	void *server,
	struct rf_call *call,
	struct rf_file *file,
	struct rf_info *info)
{
	int what;
	int error;
	int refused;

	error = 0;
	what = spy_step(SPY_LOOK_FILE, server, &error);
	if (what == SPY_ERRNO)
		return error;
	(void)pthread_mutex_lock(&spy.lock);
	refused = spy.look_file_error;
	(void)pthread_mutex_unlock(&spy.lock);
	if (refused != 0)
		return refused;
	error = spy_delay(SPY_LOOK_FILE, call);
	if (error != 0)
		return error;
	if (what == SPY_CUT_BEFORE)
		spy_cut_connection();
	error = spy_inner->look_file(server, call, file, info);
	if (what == SPY_CUT_AFTER && error == 0) {
		spy_cut_connection();
		return ENOTCONN;
	}
	return error;
}

static int
spy_look(
	void *server,
	struct rf_call *call,
	const char *path,
	int follow,
	struct rf_info *info)
{
	int what;
	int error;
	int lie;

	/* The keeper's probe looks at the top and is not one of the changes'. */
	if (path[0] == '\0')
		return spy_inner->look(server, call, path, follow, info);

	spy_meddle();
	error = 0;
	what = spy_step(SPY_LOOK, server, &error);
	if (what == SPY_ERRNO)
		return error;
	error = spy_delay(SPY_LOOK, call);
	if (error != 0)
		return error;
	if (what == SPY_CUT_BEFORE)
		rf_fake_cut(spy.host);
	error = spy_inner->look(server, call, path, follow, info);
	if (what == SPY_CUT_AFTER && error == 0) {
		rf_fake_cut(spy.host);
		return ENOTCONN;
	}
	(void)pthread_mutex_lock(&spy.lock);
	lie = spy.look_lie;
	(void)pthread_mutex_unlock(&spy.lock);
	if (error == 0 && lie != 0)
		info->size += 1U;
	return error;
}

/* Another client writes the file between a close and what follows it, once. */
static void
spy_meddle(void)
{
	size_t size;

	(void)pthread_mutex_lock(&spy.lock);
	size = 0;
	if (spy.counts[SPY_CLOSE_FILE] != 0U) {
		size = spy.meddle_size;
		spy.meddle_size = 0;
	}
	(void)pthread_mutex_unlock(&spy.lock);
	if (size != 0)
		theirs_put(spy.host, "a.txt", size);
}

/* Has the connection checked, once, after an operation. */
static void
spy_retry(
	int op)
{
	struct rf_server *server;

	(void)pthread_mutex_lock(&spy.lock);
	server = NULL;
	if (spy.retry_after == op && spy.counts[op] >= spy.nth) {
		server = spy.server;
		spy.retry_after = SPY_OPS;
	}
	(void)pthread_mutex_unlock(&spy.lock);
	if (server != NULL)
		rf_server_retry(server);
}

/* What another client writes. */
static void
theirs_put(
	const char *host,
	const char *path,
	size_t size)
{
	unsigned char *bytes;

	bytes = malloc(size + 1U);
	if (bytes == NULL)
		exit(2);
	pattern(bytes, size, 77);
	if (rf_fake_put(host, path, bytes, size, 0644, 2000000) != 0)
		exit(2);
	free(bytes);
}

static int
theirs_is(
	struct world *world,
	const char *path,
	size_t size)
{
	unsigned char *bytes;
	int same;

	bytes = malloc(size + 1U);
	if (bytes == NULL)
		exit(2);
	pattern(bytes, size, 77);
	same = server_is(world, path, bytes, size);
	free(bytes);
	return same;
}

static void
spy_setup(void)
{
	spy_backend = rf_fake_backend;
	spy_backend.open_file = spy_open_file;
	spy_backend.read = spy_read;
	spy_backend.write = spy_write;
	spy_backend.resize = spy_resize;
	spy_backend.flush = spy_flush;
	spy_backend.close_file = spy_close_file;
	spy_backend.set = spy_set;
	spy_backend.set_file = spy_set_file;
	spy_backend.look_file = spy_look_file;
	spy_backend.look = spy_look;
	(void)pthread_mutex_init(&spy.lock, NULL);
}

static void
spy_reset(
	const char *host)
{
	(void)pthread_mutex_lock(&spy.lock);
	spy.op = 0;
	spy.nth = 0;
	spy.mode = SPY_PASS;
	spy.error = 0;
	spy.persist = 0;
	memset(spy.counts, 0, sizeof(spy.counts));
	spy.failures = 0;
	spy.writes = 0;
	spy.reads = 0;
	spy.deny_read = 0;
	spy.away = 0;
	spy.cuts = 0;
	spy.read_fail_from = 0;
	spy.refused_error = 0;
	spy.write_delay_ms = 0;
	spy.look_lie = 0;
	spy.meddle_size = 0;
	spy.retry_after = SPY_OPS;
	spy.replace_at_fault = 0;
	spy.before_op = SPY_OPS;
	spy.before_nth = 0;
	spy.before = NULL;
	spy.close_silent = 0;
	spy.look_file_error = 0;
	spy.delay_op = SPY_OPS;
	spy.delay_nth = 0;
	spy.delay_ms = 0;
	spy.opened = 0;
	spy.closed = 0;
	spy.watched = NULL;
	spy.watched_closes = 0;
	spy.last_file = NULL;
	spy.closes_before_resize = 0;
	spy.write_failed = 0;
	spy.used_after_failure = 0;
	spy.server = NULL;
	snprintf(spy.host, sizeof(spy.host), "%s", host);
	(void)pthread_mutex_unlock(&spy.lock);
}

/* Plans a fault and counts from now on. */
static void
spy_plan(
	int op,
	unsigned nth,
	int mode,
	int error,
	int persist)
{
	(void)pthread_mutex_lock(&spy.lock);
	memset(spy.counts, 0, sizeof(spy.counts));
	spy.failures = 0;
	spy.writes = 0;
	spy.reads = 0;
	spy.away = 0;
	spy.cuts = 0;
	spy.read_fail_from = 0;
	spy.op = op;
	spy.nth = nth;
	spy.mode = mode;
	spy.error = error;
	spy.persist = persist;
	(void)pthread_mutex_unlock(&spy.lock);
}

/* A server of the kind being tried: what it can do, what it tells and how finely it keeps a time. */
static void
server_plain(
	struct rf_fake_plan *plan)
{
	rf_fake_plain(plan);
	plan->hide = kind->hide;
	plan->grain_ns = kind->grain_ns;
}

/* Has the action run once, right before the nth call of op from now on. */
static void
spy_before(
	int op,
	unsigned nth,
	spy_action action)
{
	(void)pthread_mutex_lock(&spy.lock);
	spy.before_op = op;
	spy.before_nth = nth;
	spy.before = action;
	(void)pthread_mutex_unlock(&spy.lock);
}

static unsigned
spy_calls(
	int op)
{
	unsigned count;

	(void)pthread_mutex_lock(&spy.lock);
	count = spy.counts[op];
	(void)pthread_mutex_unlock(&spy.lock);
	return count;
}

static unsigned
spy_failed(void)
{
	unsigned count;

	(void)pthread_mutex_lock(&spy.lock);
	count = spy.failures;
	(void)pthread_mutex_unlock(&spy.lock);
	return count;
}

/* Makes new directories and a new server, and opens everything. */
static void
world_open(
	struct world *world,
	unsigned senders,
	int64_t retry_ms)
{
	struct rf_fake_plan plan;
	char server[1100];

	memset(world, 0, sizeof(*world));
	world->boot = BOOT_ONE;
	world->senders = senders;
	world->retry_ms = retry_ms;
	world->sync_ms = 10000;
	world->still_ms = 5000;
	snprintf(world->host, sizeof(world->host), "host%u", ++world_count);
	snprintf(world->root, sizeof(world->root), "%s/w-XXXXXX", test_top);
	if (mkdtemp(world->root) == NULL) {
		perror("mkdtemp");
		exit(2);
	}
	snprintf(server, sizeof(server), "%s/srv", world->root);
	if (mkdir(server, 0700) != 0) {
		perror("mkdir");
		exit(2);
	}
	snprintf(world->cache_dir, sizeof(world->cache_dir), "%s/cache", world->root);
	snprintf(world->edit_dir, sizeof(world->edit_dir), "%s/srv/edit", world->root);
	(void)pthread_mutex_init(&world->lock, NULL);
	(void)pthread_cond_init(&world->wake, NULL);
	rf_fake_reset(world->host);
	server_plain(&plan);
	rf_fake_set(world->host, &plan);
	spy_reset(world->host);
	disk_fake_reset();
	world_start(world);
}

/* Starts the cache, edits, server and changes on the directories the world has. */
static void
world_start(
	struct world *world)
{
	struct rf_cache_options cache_options;
	struct rf_edits_options edits_options;
	struct rf_server_options server_options;
	struct rf_changes_options options;
	int error;

	memset(&cache_options, 0, sizeof(cache_options));
	cache_options.directory = world->cache_dir;
	cache_options.boot = world->boot;
	error = rf_cache_open(&cache_options, &world->store);
	if (error != 0) {
		fprintf(stderr, "rf_cache_open: %s\n", strerror(error));
		exit(2);
	}
	memset(&edits_options, 0, sizeof(edits_options));
	edits_options.directory = world->edit_dir;
	edits_options.boot = world->boot;
	edits_options.cache = world->store;
	error = rf_edits_open(&edits_options, &world->edits);
	if (error != 0) {
		fprintf(stderr, "rf_edits_open: %s\n", strerror(error));
		exit(2);
	}

	rf_server_defaults(&server_options);
	server_options.backend = &spy_backend;
	server_options.target.host = world->host;
	server_options.target.user = "";
	server_options.target.domain = "";
	server_options.target.place = "";
	server_options.target.folder = "";
	server_options.target.key_file = "";
	server_options.open_ms = 5000;
	server_options.retry_ms = 10;
	server_options.grace_ms = 300;
	server_options.probe_ms = 1000;
	server_options.wake_ms = 500;
	if (world_silence_ms != 0)
		server_options.silence_ms = world_silence_ms;
	server_options.changed = on_phase;
	server_options.context = world;
	error = rf_server_open(&server_options, &world->server);
	if (error != 0) {
		fprintf(stderr, "rf_server_open: %s\n", strerror(error));
		exit(2);
	}
	wait_connected(world);

	rf_changes_defaults(&options);
	options.server = world->server;
	options.edits = world->edits;
	options.stored = on_stored;
	options.ended = on_ended;
	options.troubled = on_troubled;
	options.context = world;
	options.senders = world->senders;
	options.patience_ms = 5000;
	options.hash_ms = 60000;
	if (world_hash_ms != 0)
		options.hash_ms = world_hash_ms;
	options.sync_ms = world->sync_ms;
	options.still_ms = world->still_ms;
	options.retry_ms = world->retry_ms;
	if (world->grow_ms != 0)
		options.grow_ms = world->grow_ms;
	error = rf_changes_open(&options, &world->changes);
	if (error != 0) {
		fprintf(stderr, "rf_changes_open: %s\n", strerror(error));
		exit(2);
	}
}

/* Lets go of everything in the order of the mount; the directories stay. */
static void
world_stop(
	struct world *world)
{
	rf_changes_halt(world->changes);
	rf_server_stop(world->server);
	rf_changes_close(world->changes);
	rf_edits_close(world->edits);
	rf_server_close(world->server);
	rf_cache_close(world->store);
}

static void
world_close(
	struct world *world)
{
	check_handles(world);
	world_stop(world);
	(void)pthread_mutex_destroy(&world->lock);
	(void)pthread_cond_destroy(&world->wake);
}

static void
on_stored(
	void *context,
	uint64_t node,
	const struct rf_info *info,
	const struct timespec *modified,
	const struct timespec *changed)
{
	struct world *world;
	struct rf_change *sync;
	struct fsync_result *result;
	int arm;

	(void)node;
	(void)changed;
	world = context;
	(void)pthread_mutex_lock(&world->lock);
	world->stored++;
	world->stored_info = *info;
	world->stored_modified = *modified;
	arm = world->arm_fsync_on_stored;
	world->arm_fsync_on_stored = 0;
	sync = world->sync_on_stored;
	result = world->sync_result;
	world->sync_on_stored = NULL;
	(void)pthread_mutex_unlock(&world->lock);
	if (sync != NULL)
		rf_changes_sync(world->changes, sync, result_done, result);
	if (arm != 0)
		fault_arm(1, 0, arm == 2, EIO);
}

static int
count_one(
	void *context,
	const struct rf_change_state *state)
{
	(void)state;
	(*(unsigned *)context)++;
	return 0;
}

static void
on_troubled(
	void *context,
	const struct rf_change_state *state)
{
	struct world *world;
	unsigned which;
	unsigned listed;

	world = context;
	listed = 0;
	CHECK(rf_changes_list(world->changes, count_one, &listed) == 0);
	which = state->node == NODE ? 0U : 1U;
	(void)pthread_mutex_lock(&world->lock);
	if (world->troubles[which] == 0U && which == 0U)
		world->listed_in_callback = listed;
	world->troubles[which]++;
	world->trouble[which] = *state;
	snprintf(world->trouble_path[which], sizeof(world->trouble_path[0]), "%s", state->path);
	(void)pthread_cond_broadcast(&world->wake);
	(void)pthread_mutex_unlock(&world->lock);
}

static void
on_ended(
	void *context,
	uint64_t node)
{
	struct world *world;

	(void)node;
	world = context;
	(void)pthread_mutex_lock(&world->lock);
	world->ended++;
	(void)pthread_cond_broadcast(&world->wake);
	(void)pthread_mutex_unlock(&world->lock);
}

static unsigned
ended_count(
	struct world *world)
{
	unsigned count;

	(void)pthread_mutex_lock(&world->lock);
	count = world->ended;
	(void)pthread_mutex_unlock(&world->lock);
	return count;
}

static int
wait_ended(
	struct world *world,
	unsigned count,
	int ms)
{
	int64_t until;

	until = now_ms() + ms;
	while (ended_count(world) < count) {
		if (now_ms() >= until)
			return 0;
		pause_ms(2);
	}
	return 1;
}

static void
counts(
	struct world *world,
	unsigned *waiting,
	unsigned *blocked)
{
	rf_changes_count(world->changes, waiting, blocked);
}

static int
wait_blocked(
	struct world *world,
	unsigned count,
	int ms)
{
	unsigned waiting;
	unsigned blocked;
	int64_t until;

	until = now_ms() + ms;
	for (;;) {
		counts(world, &waiting, &blocked);
		if (blocked >= count)
			return 1;
		if (now_ms() >= until)
			return 0;
		pause_ms(2);
	}
}

static void
wait_connected(
	struct world *world)
{
	int64_t until;

	until = now_ms() + LONG_MS;
	while (rf_server_phase(world->server) != RF_PHASE_CONNECTED) {
		if (now_ms() >= until) {
			fprintf(stderr, "no connection\n");
			exit(2);
		}
		pause_ms(2);
	}
}

static void
server_put(
	struct world *world,
	const char *path,
	size_t size,
	unsigned seed)
{
	unsigned char *bytes;

	bytes = malloc(size + 1U);
	if (bytes == NULL)
		exit(2);
	pattern(bytes, size, seed);
	if (rf_fake_put(world->host, path, bytes, size, 0644, 1000000) != 0)
		exit(2);
	free(bytes);
}

static int
server_is(
	struct world *world,
	const char *path,
	const unsigned char *bytes,
	size_t size)
{
	void *there;
	size_t length;
	int same;

	there = NULL;
	length = 0;
	if (rf_fake_get(world->host, path, &there, &length) != 0)
		return 0;
	same = length == size && (size == 0 || memcmp(there, bytes, size) == 0);
	free(there);
	return same;
}

static void
server_look(
	struct world *world,
	const char *path,
	struct rf_info *info)
{
	struct rf_turn turn;
	int error;

	error = rf_server_enter(world->server, &turn, 5000, 5000, 0);
	if (error != 0)
		exit(2);
	error = spy_inner->look(turn.object, &turn.call, path, 1, info);
	rf_server_leave(world->server, &turn, error);
	if (error != 0)
		exit(2);
}

/* A content of the file the server has: a copy of the cache with every byte there. */
static void
content_open(
	struct world *world,
	const char *path,
	struct content *content)
{
	struct rf_info info;
	struct rf_version version;
	void *bytes;
	size_t size;
	int error;

	memset(content, 0, sizeof(*content));
	server_look(world, path, &info);
	rf_version_of(&info, &version);
	error = rf_cache_take(world->store, path, &version, &content->copy, &content->descriptor);
	if (error != 0)
		exit(2);
	bytes = NULL;
	size = 0;
	if (rf_fake_get(world->host, path, &bytes, &size) != 0)
		exit(2);
	if (size != 0 && size <= (64U * 1024U * 1024U)) {
		if (pwrite(content->descriptor, bytes, size, 0) != (ssize_t)size)
			exit(2);
	}
	free(bytes);
	rf_units_add(&content->copy->units, 0, content->copy->units.count);
}

static void
content_close(
	struct content *content)
{
	(void)close(content->descriptor);
	rf_copy_free(content->copy);
}

static void
content_write(
	struct content *content,
	size_t offset,
	size_t size,
	unsigned seed)
{
	unsigned char *bytes;

	bytes = malloc(size + 1U);
	if (bytes == NULL)
		exit(2);
	pattern(bytes, size, seed);
	if (pwrite(content->descriptor, bytes, size, (off_t)offset) != (ssize_t)size)
		exit(2);
	free(bytes);
}

static unsigned char *
content_bytes(
	struct content *content,
	size_t *size)
{
	struct stat status;
	unsigned char *bytes;

	if (fstat(content->descriptor, &status) != 0)
		exit(2);
	*size = (size_t)status.st_size;
	bytes = malloc(*size + 1U);
	if (bytes == NULL)
		exit(2);
	if (*size != 0 && pread(content->descriptor, bytes, *size, 0) != (ssize_t)*size)
		exit(2);
	return bytes;
}

static void
content_begin(
	struct world *world,
	struct content *content)
{
	int error;

	error = rf_changes_begin(world->changes, NODE, content->copy, &content->change);
	CHECK(error == 0);
	if (error != 0)
		exit(2);
}

static void
content_release(
	struct world *world,
	struct content *content,
	enum rf_change_end end,
	long second)
{
	struct timespec modified;

	modified.tv_sec = second;
	modified.tv_nsec = 111;
	rf_changes_leave(world->changes, content->change, end, &modified, &modified);
	content->change = NULL;
}

static void
result_open(
	struct fsync_result *result)
{
	pthread_condattr_t attributes;

	memset(result, 0, sizeof(*result));
	(void)pthread_mutex_init(&result->lock, NULL);
	(void)pthread_condattr_init(&attributes);
	(void)pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	(void)pthread_cond_init(&result->wake, &attributes);
	(void)pthread_condattr_destroy(&attributes);
}

static void
result_done(
	void *context,
	int error)
{
	struct fsync_result *result;

	result = context;
	(void)pthread_mutex_lock(&result->lock);
	result->calls++;
	result->error = error;
	(void)pthread_cond_broadcast(&result->wake);
	(void)pthread_mutex_unlock(&result->lock);
}

/* The errno of the fsync; -1 when it was not answered in ms. */
static int
result_wait(
	struct fsync_result *result,
	int ms)
{
	struct timespec until;
	int64_t end;
	int error;

	end = now_ms() + ms;
	until.tv_sec = (time_t)(end / 1000);
	until.tv_nsec = (long)(end % 1000) * 1000000L;
	(void)pthread_mutex_lock(&result->lock);
	while (result->calls == 0) {
		if (pthread_cond_timedwait(&result->wake, &result->lock, &until) == ETIMEDOUT)
			break;
	}
	error = result->calls == 0 ? -1 : result->error;
	CHECK(result->calls <= 1);
	(void)pthread_mutex_unlock(&result->lock);
	return error;
}

/* 1 when a change in the directory has a record and exactly these bytes. */
static int
local_holds(
	struct world *world,
	const unsigned char *bytes,
	size_t size)
{
	DIR *directory;
	struct dirent *item;
	char path[1500];
	char record[1600];
	struct stat status;
	unsigned char *there;
	int found;
	int opened;

	found = 0;
	directory = opendir(world->edit_dir);
	if (directory == NULL)
		return 0;
	while (found == 0 && (item = readdir(directory)) != NULL) {
		if (strlen(item->d_name) != 16U)
			continue;
		snprintf(path, sizeof(path), "%s/%s", world->edit_dir, item->d_name);
		snprintf(record, sizeof(record), "%s.edit", path);
		if (stat(record, &status) != 0 || stat(path, &status) != 0 || (size_t)status.st_size != size)
			continue;
		there = malloc(size + 1U);
		opened = open(path, O_RDONLY);
		if (there != NULL && opened >= 0 && (size == 0 || pread(opened, there, size, 0) == (ssize_t)size))
			found = size == 0 || memcmp(there, bytes, size) == 0;
		if (opened >= 0)
			(void)close(opened);
		free(there);
	}
	(void)closedir(directory);
	return found;
}

/* 1 when some record in the directory has this line. */
static int
record_says(
	struct world *world,
	const char *line)
{
	return record_count(world, line) != 0U;
}

/* The records in the directory that have this line. */
static unsigned
record_count(
	struct world *world,
	const char *line)
{
	DIR *directory;
	struct dirent *item;
	char path[1500];
	char text[4096];
	size_t length;
	FILE *file;
	unsigned found;

	found = 0;
	directory = opendir(world->edit_dir);
	if (directory == NULL)
		return 0;
	while ((item = readdir(directory)) != NULL) {
		length = strlen(item->d_name);
		if (length != 21U || strcmp(item->d_name + 16, ".edit") != 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s", world->edit_dir, item->d_name);
		file = fopen(path, "r");
		if (file == NULL)
			continue;
		length = fread(text, 1, sizeof(text) - 1U, file);
		text[length] = '\0';
		(void)fclose(file);
		if (strstr(text, line) != NULL)
			found++;
	}
	(void)closedir(directory);
	return found;
}

/* The files of the directory of the changes. */
static unsigned
edit_files(
	struct world *world)
{
	DIR *directory;
	struct dirent *item;
	unsigned count;

	count = 0;
	directory = opendir(world->edit_dir);
	if (directory == NULL)
		return 0;
	while ((item = readdir(directory)) != NULL) {
		if (item->d_name[0] != '.')
			count++;
	}
	(void)closedir(directory);
	return count;
}

/* A release is sent: one write of the unit that changed, and nothing is left. */
static void
test_release(void)
{
	struct world world;
	struct content content;
	struct content again;
	unsigned char *bytes;
	size_t size;
	unsigned waiting;
	unsigned blocked;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 300U * 1024U, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, UNIT + 5U, 100, 2);
	bytes = content_bytes(&content, &size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", bytes, size));
	CHECK(spy.writes == 1U && spy.write_offset[0] == UNIT && spy.write_size[0] == UNIT);
	CHECK(world.stored == 1U && world.stored_modified.tv_sec == 2000 && world.stored_modified.tv_nsec == 111);
	CHECK(world.stored_info.size == size);
	counts(&world, &waiting, &blocked);
	CHECK(waiting == 0 && blocked == 0);
	CHECK(edit_files(&world) == 0U);

	/* The file went back to the cache as the version the server has. */
	content_open(&world, "a.txt", &again);
	CHECK(again.copy->units.present == again.copy->units.count);
	content_close(&again);
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("release: one write of 64 KiB, ended\n");
}

/* A MODIFY with nothing changed sends no byte. */
static void
test_unchanged(void)
{
	struct world world;
	struct content content;
	unsigned char *bytes;
	size_t size;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 200U * 1024U, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	bytes = content_bytes(&content, &size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(spy.writes == 0U);
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("unchanged: no write\n");
}

/* One byte of a sparse file of 1 GiB is one write of 64 KiB. */
static void
test_sparse(void)
{
	struct world world;
	struct content content;
	unsigned char *zeros;
	unsigned char byte;
	void *there;
	size_t length;
	size_t size;
	size_t at;
	int same;

	size = (size_t)1 << 30;
	at = (size_t)512 << 20;
	world_open(&world, 2, 20);
	zeros = calloc(1, size);
	if (zeros == NULL)
		exit(2);
	CHECK(rf_fake_put(world.host, "big", zeros, size, 0644, 1000000) == 0);
	content_open(&world, "big", &content);
	content_begin(&world, &content);
	byte = 9;
	CHECK(pwrite(content.descriptor, &byte, 1, (off_t)at) == 1);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, 600000));
	CHECK(spy.writes == 1U && spy.write_offset[0] == at / UNIT * UNIT && spy.write_size[0] == UNIT);
	there = NULL;
	length = 0;
	CHECK(rf_fake_get(world.host, "big", &there, &length) == 0 && length == size);
	zeros[at] = 9;
	same = length == size && memcmp(there, zeros, size) == 0;
	CHECK(same);
	free(there);
	free(zeros);
	content_close(&content);
	world_close(&world);
	printf("sparse: 1 byte of 1 GiB sent as one write of 64 KiB\n");
}

/* A server that takes no changes refuses a MODIFY and a truncating open, and the copy stays in the cache. */
static void
test_read_only(void)
{
	struct world world;
	struct content content;
	struct rf_fake_plan plan;
	struct rf_change *change;
	struct rf_version version;
	struct rf_info info;
	int descriptor;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 1000, 1);
	content_open(&world, "a.txt", &content);
	server_plain(&plan);
	plan.read_only = 1;
	rf_fake_set(world.host, &plan);
	content_close(&content);
	world_stop(&world);
	world_start(&world);
	content_open(&world, "a.txt", &content);
	CHECK(rf_changes_begin(world.changes, NODE, content.copy, &change) == EROFS);
	CHECK(content.copy->number != 0);
	server_look(&world, "a.txt", &info);
	rf_version_of(&info, &version);
	CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &change, &descriptor) == EROFS);
	CHECK(edit_files(&world) == 0U);
	content_close(&content);
	world_close(&world);

	/* A server that tells no time and no count of changes is read only for writing. */
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 1000, 1);
	content_open(&world, "a.txt", &content);
	content.copy->version.known &= (unsigned)RF_INFO_ID;
	CHECK(rf_changes_begin(world.changes, NODE, content.copy, &change) == EROFS);
	CHECK(content.copy->number != 0);
	server_look(&world, "a.txt", &info);
	rf_version_of(&info, &version);
	version.known &= (unsigned)RF_INFO_ID;
	CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &change, &descriptor) == EROFS);
	CHECK(edit_files(&world) == 0U);
	content_close(&content);
	world_close(&world);
	printf("read-only, and no time or count of changes: EROFS\n");
}

/* Without a connection a MODIFY is taken, the record is CLOSED, an fsync is ENETUNREACH, and it goes when the server is back. */
static void
test_offline(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct rf_fake_plan plan;
	unsigned char *bytes;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	int64_t until;

	world_open(&world, 2, 30);
	server_put(&world, "a.txt", 100U * 1024U, 1);
	content_open(&world, "a.txt", &content);

	/* The server goes away. */
	server_plain(&plan);
	plan.operation = "open";
	plan.error = ECONNREFUSED;
	rf_fake_set(world.host, &plan);
	rf_fake_cut(world.host);
	rf_server_retry(world.server);
	until = now_ms() + LONG_MS;
	while (rf_server_phase(world.server) == RF_PHASE_CONNECTED && now_ms() < until)
		pause_ms(5);
	CHECK(rf_server_phase(world.server) != RF_PHASE_CONNECTED);

	content_begin(&world, &content);
	content_write(&content, 10, 20, 2);
	bytes = content_bytes(&content, &size);

	result_open(&result);
	rf_changes_sync(world.changes, content.change, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == ENETUNREACH);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	until = now_ms() + LONG_MS;
	while (record_says(&world, "phase closed") == 0 && now_ms() < until)
		pause_ms(5);
	CHECK(record_says(&world, "phase closed"));
	counts(&world, &waiting, &blocked);
	CHECK(waiting == 1 && blocked == 0);
	CHECK(local_holds(&world, bytes, size));
	CHECK(ended_count(&world) == 0U);

	server_plain(&plan);
	rf_fake_set(world.host, &plan);
	rf_server_retry(world.server);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("offline: taken, kept CLOSED, fsync ENETUNREACH, sent on return\n");
}

/* A truncating open that nobody uses keeps the old contents; one that was used sends the new ones. */
static void
test_truncate(void)
{
	struct world world;
	struct rf_change *change;
	struct rf_version version;
	struct rf_info info;
	struct timespec modified;
	unsigned char old[5000];
	unsigned char *bytes;
	int descriptor;
	int used;

	for (used = 0; used < 2; used++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", sizeof(old), 1);
		pattern(old, sizeof(old), 1);
		server_look(&world, "a.txt", &info);
		rf_version_of(&info, &version);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &change, &descriptor) == 0);
		CHECK(record_says(&world, "truncated 1"));
		modified.tv_sec = 3000;
		modified.tv_nsec = 0;
		if (used == 0) {
			rf_changes_leave(world.changes, change, RF_CHANGE_UNUSED, NULL, NULL);
			CHECK(wait_ended(&world, 1, LONG_MS));
			CHECK(spy_calls(SPY_OPEN_FILE) == 0U && spy.writes == 0U);
			CHECK(server_is(&world, "a.txt", old, sizeof(old)));
		} else {
			bytes = malloc(100);
			pattern(bytes, 100, 4);
			CHECK(pwrite(descriptor, bytes, 100, 0) == 100);
			rf_changes_leave(world.changes, change, RF_CHANGE_CHANGED, &modified, &modified);
			CHECK(wait_ended(&world, 1, LONG_MS));
			CHECK(server_is(&world, "a.txt", bytes, 100));
			free(bytes);
		}
		CHECK(edit_files(&world) == 0U);
		(void)close(descriptor);
		world_close(&world);
	}
	printf("truncate: unused keeps the old, used sends the new (and resizes)\n");
}

/* Starts a change that is being sent, one slow write at a time. */
static void
slow_change(
	struct world *world,
	struct content *content,
	unsigned char **bytes,
	size_t *size)
{
	int unit;

	server_put(world, "a.txt", 8U * UNIT, 1);
	content_open(world, "a.txt", content);
	content_begin(world, content);
	for (unit = 0; unit < 8; unit += 2)
		content_write(content, (size_t)unit * UNIT, 1000, 2);
	*bytes = content_bytes(content, size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 150;
	(void)pthread_mutex_unlock(&spy.lock);
	content_release(world, content, RF_CHANGE_CHANGED, 2000);
	while (spy_calls(SPY_WRITE) == 0U)
		pause_ms(2);
}

static void
held_begin(
	struct world *world,
	struct rf_change **change,
	int *descriptor)
{
	struct rf_info info;
	struct rf_version version;

	/* The version the content opened before the sending began, which the framework takes over from the held change. */
	server_look(world, "a.txt", &info);
	rf_version_of(&info, &version);
	CHECK(rf_changes_begin_empty(world->changes, NODE, "a.txt", &version, change, descriptor) == 0);
}

/* A truncating open over a change being sent, then unused: the older one goes on and reaches the server. */
static void
test_held_unused(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	unsigned char *bytes;
	size_t size;
	int descriptor;
	int64_t began;

	world_open(&world, 2, 20);
	slow_change(&world, &content, &bytes, &size);
	began = now_ms();
	held_begin(&world, &newer, &descriptor);
	CHECK(now_ms() - began < 2000);
	CHECK(ended_count(&world) == 0U);
	pause_ms(300);
	rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
	CHECK(wait_ended(&world, 2, LONG_MS));
	CHECK(server_is(&world, "a.txt", bytes, size));
	CHECK(edit_files(&world) == 0U);
	free(bytes);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("held, newer unused: the older one reaches the server\n");
}

/* The newer one used: the older one is dropped once the new file is on the disk, and the new one reaches the server. */
static void
test_held_used(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	struct timespec modified;
	unsigned char *bytes;
	unsigned char fresh[3000];
	size_t size;
	int descriptor;
	unsigned waiting;
	unsigned blocked;

	world_open(&world, 2, 20);
	slow_change(&world, &content, &bytes, &size);
	held_begin(&world, &newer, &descriptor);
	pattern(fresh, sizeof(fresh), 9);
	CHECK(pwrite(descriptor, fresh, sizeof(fresh), 0) == (ssize_t)sizeof(fresh));
	modified.tv_sec = 4000;
	modified.tv_nsec = 0;
	rf_changes_leave(world.changes, newer, RF_CHANGE_CHANGED, &modified, &modified);
	CHECK(wait_ended(&world, 2, LONG_MS));
	counts(&world, &waiting, &blocked);
	CHECK(waiting == 0 && blocked == 0);
	CHECK(server_is(&world, "a.txt", fresh, sizeof(fresh)));
	CHECK(edit_files(&world) == 0U);
	free(bytes);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("held, newer used: the new one reaches the server\n");
}

/* Halted before the newer one is released: both records and both files stay. */
static void
test_held_halt(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	unsigned char *bytes;
	unsigned char fresh[10];
	size_t size;
	int descriptor;

	world_open(&world, 2, 20);
	slow_change(&world, &content, &bytes, &size);
	held_begin(&world, &newer, &descriptor);
	pattern(fresh, sizeof(fresh), 9);
	CHECK(pwrite(descriptor, fresh, sizeof(fresh), 0) == (ssize_t)sizeof(fresh));
	rf_changes_halt(world.changes);
	world.forgotten = 1;
	/* The bytes, the record and the marks of each: the newer one took a copy of the marks of the one that was sent. */
	CHECK(edit_files(&world) == 6U);
	CHECK(local_holds(&world, bytes, size));
	CHECK(local_holds(&world, fresh, sizeof(fresh)));
	free(bytes);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("held, halted: both stay\n");
}

/* A join of a change that waits is answered from the local bytes. */
static void
test_join(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	unsigned char *bytes;
	unsigned char *read;
	size_t size;
	int descriptor;
	int error;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 70000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, 100, 2);
	bytes = content_bytes(&content, &size);
	CHECK(rf_changes_join(world.changes, NODE + 1U, &joined, &info, &descriptor) == ENOENT);
	CHECK(rf_changes_shown(world.changes, NODE + 1U, &info) == 0);
	CHECK(rf_changes_shown(world.changes, NODE, &info) == 1 && info.size == size);

	error = rf_changes_join(world.changes, NODE, &joined, &info, &descriptor);
	CHECK(error == 0);
	CHECK(info.size == size && info.kind == RF_KIND_FILE);
	read = malloc(size);
	CHECK(pread(descriptor, read, size, 0) == (ssize_t)size && memcmp(read, bytes, size) == 0);
	free(read);

	/* The join writes: the record says OPEN again, and the sending waits for both. */
	CHECK(rf_changes_modify(world.changes, joined) == 0);
	CHECK(record_says(&world, "phase open"));
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	pause_ms(100);
	CHECK(ended_count(&world) == 0U);
	rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &info.modified, &info.changed);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", bytes, size));
	(void)close(descriptor);
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("join: local bytes, modify after join\n");
}

/* An fsync of a file that is still written is answered when the server has it. */
static void
test_fsync(void)
{
	struct world world;
	struct content content;
	struct fsync_result first;
	struct fsync_result second;
	unsigned char *bytes;
	size_t size;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 3U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	result_open(&first);
	rf_changes_sync(world.changes, content.change, result_done, &first);
	CHECK(result_wait(&first, LONG_MS) == 0);
	CHECK(server_is(&world, "a.txt", bytes, size));
	CHECK(spy_calls(SPY_FLUSH) >= 1U && spy_calls(SPY_CLOSE_FILE) == 0U);
	CHECK(record_says(&world, "phase open"));
	CHECK(ended_count(&world) == 0U);

	/* More writes, and a second fsync; then the release. */
	content_write(&content, 2U * UNIT, 100, 3);
	free(bytes);
	bytes = content_bytes(&content, &size);
	result_open(&second);
	rf_changes_sync(world.changes, content.change, result_done, &second);
	CHECK(result_wait(&second, LONG_MS) == 0);
	CHECK(server_is(&world, "a.txt", bytes, size));
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", bytes, size));
	CHECK(edit_files(&world) == 0U);
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("fsync: flushed with the file open, then released\n");
}

/* Without a flush to the server's disk an fsync looks at the file by its name; a size that differs is EIO. */
static void
test_no_flush(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct rf_fake_plan plan;
	unsigned char *bytes;
	size_t size;
	int lie;

	for (lie = 0; lie < 2; lie++) {
		world_open(&world, 2, 20);
		server_plain(&plan);
		plan.can &= ~RF_CAN_FLUSH;
		rf_fake_set(world.host, &plan);
		world_stop(&world);
		world_start(&world);
		server_put(&world, "a.txt", 100000, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 10, 100, 2);
		bytes = content_bytes(&content, &size);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		(void)pthread_mutex_lock(&spy.lock);
		spy.look_lie = lie;
		(void)pthread_mutex_unlock(&spy.lock);
		result_open(&result);
		rf_changes_sync(world.changes, content.change, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == (lie == 0 ? 0 : EIO));
		CHECK(spy_calls(SPY_CLOSE_FILE) >= 1U && spy_calls(SPY_LOOK) >= 1U);
		CHECK(server_is(&world, "a.txt", bytes, size));
		CHECK(local_holds(&world, bytes, size));
		(void)pthread_mutex_lock(&spy.lock);
		spy.look_lie = 0;
		(void)pthread_mutex_unlock(&spy.lock);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(wait_ended(&world, 1, LONG_MS));
		CHECK(server_is(&world, "a.txt", bytes, size));
		free(bytes);
		content_close(&content);
		world_close(&world);
	}
	printf("no flush: close and look; a size that differs is EIO\n");
}

/* At the end of its wait an fsync is 0 while the bytes go, else ETIMEDOUT. */
static void
test_fsync_times(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	int slow;
	int unit;
	int64_t began;

	for (slow = 0; slow < 2; slow++) {
		world_open(&world, 2, 20);
		world.sync_ms = 700;
		world.still_ms = 300;
		world_stop(&world);
		world_start(&world);
		server_put(&world, "a.txt", 40U * UNIT, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		for (unit = 0; unit < 40; unit += 2)
			content_write(&content, (size_t)unit * UNIT, 100, 2);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		(void)pthread_mutex_lock(&spy.lock);
		spy.write_delay_ms = slow ? 100 : 100000;
		(void)pthread_mutex_unlock(&spy.lock);
		result_open(&result);
		began = now_ms();
		rf_changes_sync(world.changes, content.change, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == (slow ? 0 : ETIMEDOUT));
		CHECK(now_ms() - began < 3000);
		(void)pthread_mutex_lock(&spy.lock);
		spy.write_delay_ms = 0;
		(void)pthread_mutex_unlock(&spy.lock);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(wait_ended(&world, 1, LONG_MS));
		content_close(&content);
		world_close(&world);
	}
	printf("fsync times: ETIMEDOUT without progress, 0 with it\n");
}

/* What the server refuses blocks the change; another fsync or release tries once more. */
static void
test_refused(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct fsync_result again;
	unsigned char *bytes;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	int by_release;

	for (by_release = 0; by_release < 2; by_release++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 100000, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 10, 100, 2);
		bytes = content_bytes(&content, &size);
		spy_plan(SPY_WRITE, 1, SPY_ERRNO, EACCES, 1);
		result_open(&result);
		rf_changes_sync(world.changes, content.change, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == EACCES);
		counts(&world, &waiting, &blocked);
		CHECK(waiting == 0 && blocked == 1);
		CHECK(local_holds(&world, bytes, size));
		pause_ms(150);
		CHECK(spy_calls(SPY_WRITE) == 1U);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		if (by_release != 0) {
			content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		} else {
			result_open(&again);
			rf_changes_sync(world.changes, content.change, result_done, &again);
			CHECK(result_wait(&again, LONG_MS) == 0);
			content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		}
		CHECK(wait_ended(&world, 1, LONG_MS));
		CHECK(server_is(&world, "a.txt", bytes, size));
		free(bytes);
		content_close(&content);
		world_close(&world);
	}
	printf("refused: blocked with the errno, tried again by fsync and by release\n");
}

/* Somebody else changed the file: it is not written over, and the change stays. */
static void
test_conflict(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct rf_change *joined;
	struct rf_info info;
	int descriptor;
	unsigned char *bytes;
	unsigned char theirs[500];
	size_t size;
	unsigned waiting;
	unsigned blocked;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &size);
	pattern(theirs, sizeof(theirs), 7);
	CHECK(rf_fake_put(world.host, "a.txt", theirs, sizeof(theirs), 0644, 2000000) == 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", theirs, sizeof(theirs)));
	CHECK(local_holds(&world, bytes, size));
	CHECK(record_says(&world, "phase closed"));

	/* A further fsync compares again, and it still differs. */
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	result_open(&result);
	rf_changes_sync(world.changes, joined, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == EIO);
	rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
	(void)close(descriptor);
	counts(&world, &waiting, &blocked);
	CHECK(blocked == 1);
	CHECK(server_is(&world, "a.txt", theirs, sizeof(theirs)));
	CHECK(ended_count(&world) == 0U);
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("conflict: ESTALE, not written over\n");
}

/* EBUSY and three EIOs are tried again; a fourth EIO blocks. */
static void
test_retries(void)
{
	struct world world;
	struct content content;
	unsigned char *bytes;
	size_t size;
	int which;

	for (which = 0; which < 3; which++) {
		world_open(&world, 2, 10);
		server_put(&world, "a.txt", 100000, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 10, 100, 2);
		bytes = content_bytes(&content, &size);
		if (which == 0)
			spy_plan(SPY_OPEN_FILE, 1, SPY_ERRNO, EBUSY, 0);
		else if (which == 1)
			spy_plan(SPY_OPEN_FILE, 1, SPY_ERRNO, EIO, 0);
		else
			spy_plan(SPY_WRITE, 1, SPY_ERRNO, EIO, 1);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		if (which < 2) {
			CHECK(wait_ended(&world, 1, LONG_MS));
			CHECK(server_is(&world, "a.txt", bytes, size));
		} else {
			CHECK(wait_blocked(&world, 1, LONG_MS));
			CHECK(spy_calls(SPY_WRITE) == 4U);
			CHECK(local_holds(&world, bytes, size));
		}
		free(bytes);
		content_close(&content);
		world_close(&world);
	}
	printf("retries: EBUSY and EIO tried again; EIO blocks after the third\n");
}

/* A change another program still reads ends at its last release. */
static void
test_sent(void)
{
	struct world world;
	struct content content;
	struct content again;
	struct rf_change *reader;
	struct rf_info info;
	unsigned char *bytes;
	size_t size;
	int descriptor;
	int64_t until;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &size);
	CHECK(rf_changes_join(world.changes, NODE, &reader, &info, &descriptor) == 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	until = now_ms() + LONG_MS;
	while (record_says(&world, "phase sent") == 0 && now_ms() < until)
		pause_ms(5);
	CHECK(record_says(&world, "phase sent"));
	CHECK(server_is(&world, "a.txt", bytes, size));
	CHECK(ended_count(&world) == 0U);
	CHECK(rf_changes_shown(world.changes, NODE, &info) == 1 && info.modified.tv_sec == 2000);
	rf_changes_leave(world.changes, reader, RF_CHANGE_SAME, NULL, NULL);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(edit_files(&world) == 0U);
	content_open(&world, "a.txt", &again);
	CHECK(again.copy->units.present == again.copy->units.count);
	content_close(&again);
	(void)close(descriptor);
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("sent with a reader: kept until the last release, then a copy of the cache\n");
}

/* A halt while a write hangs ends within a second, and what was released is durable and CLOSED. */
static void
test_halt(void)
{
	struct world world;
	struct content content;
	struct content other;
	struct fsync_result result;
	unsigned char *bytes;
	unsigned char *more;
	size_t size;
	size_t more_size;
	int64_t began;

	world_open(&world, 1, 20);
	server_put(&world, "a.txt", 100000, 1);
	server_put(&world, "b.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 100000;
	(void)pthread_mutex_unlock(&spy.lock);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	while (spy_calls(SPY_WRITE) == 0U)
		pause_ms(2);

	/* A second change waits behind the one sender, with an fsync. */
	content_open(&world, "b.txt", &other);
	CHECK(rf_changes_begin(world.changes, NODE + 1U, other.copy, &other.change) == 0);
	content_write(&other, 20, 100, 3);
	more = content_bytes(&other, &more_size);
	result_open(&result);
	rf_changes_sync(world.changes, other.change, result_done, &result);
	content_release(&world, &other, RF_CHANGE_CHANGED, 2000);

	began = now_ms();
	rf_changes_halt(world.changes);
	world.forgotten = 1;
	CHECK(now_ms() - began < 1000);
	CHECK(result_wait(&result, LONG_MS) == ECANCELED);
	CHECK(local_holds(&world, bytes, size));
	CHECK(local_holds(&world, more, more_size));
	CHECK(record_count(&world, "phase closed") == 2U);
	CHECK(ended_count(&world) == 0U);
	free(bytes);
	free(more);
	content_close(&content);
	content_close(&other);
	world_close(&world);
	printf("halt: within a second, what was released is CLOSED and kept\n");
}

/* A record the end could not write may say SENT: a join or MODIFY saves OPEN first, and fails when it cannot. */
static void
test_end_failure(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	unsigned char *bytes;
	size_t size;
	int descriptor;
	int64_t until;
	int persist;
	int error;
	struct timespec modified;

	for (persist = 0; persist < 2; persist++) {
		world_open(&world, 2, 10000);
		server_put(&world, "a.txt", 100000, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 10, 100, 2);
		bytes = content_bytes(&content, &size);

		/* The flush of the directory after the SENT record fails; the record in place says SENT. */
		(void)pthread_mutex_lock(&world.lock);
		world.arm_fsync_on_stored = persist == 0 ? 1 : 2;
		(void)pthread_mutex_unlock(&world.lock);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		until = now_ms() + LONG_MS;
		while (record_says(&world, "phase sent") == 0 && now_ms() < until)
			pause_ms(5);
		while (fault_count() == 0U && now_ms() < until)
			pause_ms(5);
		pause_ms(50);
		CHECK(record_says(&world, "phase sent"));
		CHECK(ended_count(&world) == 0U);

		error = rf_changes_join(world.changes, NODE, &joined, &info, &descriptor);
		if (persist == 0) {
			CHECK(error == 0);
			CHECK(record_says(&world, "phase open"));
			CHECK(rf_changes_modify(world.changes, joined) == 0);
			content_write(&content, 500, 100, 5);
			free(bytes);
			bytes = content_bytes(&content, &size);
			memset(&modified, 0, sizeof(modified));
			modified.tv_sec = 5000;
			rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &modified, &modified);
			CHECK(wait_ended(&world, 1, LONG_MS));
			CHECK(server_is(&world, "a.txt", bytes, size));
			(void)close(descriptor);
		} else {
			/* The disk still refuses: no write is taken. */
			CHECK(error != 0);
			fault_disarm();
			CHECK(local_holds(&world, bytes, size) || server_is(&world, "a.txt", bytes, size));
		}
		fault_disarm();
		free(bytes);
		content_close(&content);
		world_close(&world);
		(void)pthread_mutex_lock(&fault_lock);
		fault_hits = 0;
		(void)pthread_mutex_unlock(&fault_lock);
	}
	printf("end failed: OPEN saved before the next write, or the write refused\n");
}

/* The flush after the bytes moved fails: the MODIFY is EIO, the bytes are readable, nothing is sent later by itself. */
static void
test_take_after_move(void)
{
	struct world world;
	struct content content;
	struct rf_change *change;
	unsigned char *bytes;
	unsigned char *read_back;
	size_t size;
	unsigned waiting;
	unsigned blocked;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	bytes = content_bytes(&content, &size);

	/* rf_edits_take flushes the directory for the record, then for the moved bytes: the second fails. */
	fault_arm(1, 1, 0, EIO);
	CHECK(rf_changes_begin(world.changes, NODE, content.copy, &change) == EIO);
	fault_disarm();
	CHECK(content.copy->number == 0);
	read_back = malloc(size);
	CHECK(pread(content.descriptor, read_back, size, 0) == (ssize_t)size && memcmp(read_back, bytes, size) == 0);
	free(read_back);
	CHECK(record_says(&world, "phase open"));
	CHECK(local_holds(&world, bytes, size));

	/* The next run keeps it and sends nothing. */
	world_stop(&world);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	world_start(&world);
	pause_ms(200);
	CHECK(spy_calls(SPY_WRITE) == 0U && spy_calls(SPY_OPEN_FILE) == 0U);
	counts(&world, &waiting, &blocked);
	CHECK(waiting == 1 && blocked == 0);
	CHECK(local_holds(&world, bytes, size));
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("take failed after the move: EIO, readable, not sent by itself\n");
}

/* A flush of the bytes that fails leaves the record OPEN and tells the fsync; nothing is sent. */
static void
test_sync_failure(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct rf_change *joined;
	struct rf_change *newer;
	struct rf_info info;
	struct rf_version version;
	unsigned char *bytes;
	unsigned char original[100000];
	size_t size;
	unsigned waiting;
	unsigned blocked;
	int descriptor;
	struct fsync_result again;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", sizeof(original), 1);
	pattern(original, sizeof(original), 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &size);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	fault_arm(0, 0, 0, EIO);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(record_says(&world, "phase open"));
	CHECK(server_is(&world, "a.txt", original, sizeof(original)));
	CHECK(spy_calls(SPY_OPEN_FILE) == 0U);

	/* Every fsync hears of it, though the disk works again. */
	result_open(&result);
	rf_changes_sync(world.changes, joined, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == EIO);
	result_open(&again);
	rf_changes_sync(world.changes, joined, result_done, &again);
	CHECK(result_wait(&again, LONG_MS) == EIO);

	/* Later writes are kept here, and nothing of them is sent. */
	CHECK(rf_changes_modify(world.changes, joined) == 0);
	CHECK(pwrite(descriptor, "later", 5, 200) == 5);
	result_open(&result);
	rf_changes_sync(world.changes, joined, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == EIO);
	rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, NULL, NULL);
	pause_ms(200);
	counts(&world, &waiting, &blocked);
	CHECK(waiting == 0 && blocked == 1);
	CHECK(server_is(&world, "a.txt", original, sizeof(original)));
	CHECK(spy_calls(SPY_OPEN_FILE) == 0U);
	(void)close(descriptor);

	/* A save from empty is sent, and the old change goes. */
	server_look(&world, "a.txt", &info);
	rf_version_of(&info, &version);
	CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &newer, &descriptor) == 0);
	CHECK(pwrite(descriptor, "saved again", 11, 0) == 11);
	rf_changes_leave(world.changes, newer, RF_CHANGE_CHANGED, NULL, NULL);
	CHECK(wait_ended(&world, 2, LONG_MS));
	CHECK(server_is(&world, "a.txt", (const unsigned char *)"saved again", 11));
	CHECK(edit_files(&world) == 0U);
	counts(&world, &waiting, &blocked);
	CHECK(waiting == 0 && blocked == 0);
	(void)close(descriptor);
	free(bytes);
	content_close(&content);
	world_close(&world);
	(void)pthread_mutex_lock(&fault_lock);
	fault_hits = 0;
	(void)pthread_mutex_unlock(&fault_lock);
	printf("flush of the bytes failed: record OPEN, every fsync EIO, nothing sent, healed by a save from empty\n");
}

/*
 * The disk loses a part of what a program wrote when it writes it back: the
 * server's file stays as it was, every fsync says EIO, and nothing is sent.
 * In the second turn the program's own fsync is told first, and only the
 * descriptor opened when the change began still sees it.
 */
static void
test_disk_lost(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct fsync_result again;
	struct rf_change *joined;
	struct rf_info info;
	unsigned char original[100000];
	int descriptor;
	int by_program;
	int flushed;
	int same;

	for (by_program = 0; by_program < 2; by_program++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", sizeof(original), 1);
		pattern(original, sizeof(original), 1);
		content_open(&world, "a.txt", &content);
		disk_fake_arm(world.edit_dir, EIO, 110, 100, 1);
		content_begin(&world, &content);
		CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
		content_write(&content, 10, 200, 2);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		if (by_program != 0) {
			flushed = fsync(descriptor);
			CHECK(flushed != 0 && errno == EIO);
		}
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(wait_blocked(&world, 1, LONG_MS));
		result_open(&result);
		rf_changes_sync(world.changes, joined, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == EIO);
		result_open(&again);
		rf_changes_sync(world.changes, joined, result_done, &again);
		CHECK(result_wait(&again, LONG_MS) == EIO);
		pause_ms(200);
		same = server_is(&world, "a.txt", original, sizeof(original));
		if (same == 0)
			fprintf(stderr, "the server holds torn bytes\n");
		CHECK(same);
		CHECK(record_says(&world, "phase open"));
		CHECK(disk_fake_failures() != 0U);
		rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
		(void)close(descriptor);
		content_close(&content);
		world_close(&world);
		if (by_program == 0)
			printf("disk lost bytes after the close: fsync EIO twice, the server keeps the old file\n");
		else
			printf("disk lost bytes, the program told first: the close sends nothing, the server keeps the old file\n");
	}
}

/*
 * A file that stays open and grows: the system writes it back by itself,
 * fails and drops a part before the framework reads it.  What grew is flushed
 * before it is sent, so the torn bytes never reach the server.
 */
static void
test_disk_grow(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	unsigned char original[100000];
	int same;

	world_open(&world, 2, 20);
	world_stop(&world);
	world.grow_ms = 500;
	world_start(&world);
	server_put(&world, "a.txt", sizeof(original), 1);
	pattern(original, sizeof(original), 1);
	content_open(&world, "a.txt", &content);
	disk_fake_arm(world.edit_dir, EIO, 3U * UNIT, 1000, 1);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	content_begin(&world, &content);
	content_write(&content, sizeof(original), 5U * UNIT - sizeof(original), 2);
	disk_fake_write_back();
	pause_ms(1500);
	same = server_is(&world, "a.txt", original, sizeof(original));
	if (same == 0)
		fprintf(stderr, "the server holds torn bytes\n");
	CHECK(same);
	CHECK(spy.writes == 0U);
	CHECK(disk_fake_failures() == 1U);
	result_open(&result);
	rf_changes_sync(world.changes, content.change, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == EIO);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	pause_ms(200);
	CHECK(server_is(&world, "a.txt", original, sizeof(original)));
	CHECK(record_says(&world, "phase open"));
	content_close(&content);
	world_close(&world);
	printf("disk lost bytes of a growing file: flushed before sending, nothing sent\n");
}

/* A flush that fails for want of memory loses nothing: tried again until it passes, and a halt does not wait for it. */
static void
test_disk_passing(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct rf_change *joined;
	struct rf_info info;
	unsigned char *bytes;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	int descriptor;
	int64_t began;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	disk_fake_arm(world.edit_dir, ENOMEM, 0, 0, 3);
	content_begin(&world, &content);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	content_write(&content, 10, 200, 2);
	bytes = content_bytes(&content, &size);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	result_open(&result);
	rf_changes_sync(world.changes, joined, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == 0);
	CHECK(disk_fake_failures() == 3U);
	CHECK(server_is(&world, "a.txt", bytes, size));
	counts(&world, &waiting, &blocked);
	CHECK(blocked == 0);
	rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
	CHECK(wait_ended(&world, 1, LONG_MS));
	(void)close(descriptor);
	free(bytes);
	content_close(&content);
	world_close(&world);

	/* One that goes on failing is waited for by nobody at the halt. */
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	disk_fake_arm(world.edit_dir, ENOMEM, 0, 0, 1000000);
	content_begin(&world, &content);
	content_write(&content, 10, 200, 2);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	pause_ms(200);
	counts(&world, &waiting, &blocked);
	CHECK(waiting == 1 && blocked == 0);
	CHECK(record_says(&world, "phase open"));
	content_close(&content);
	began = now_ms();
	world_close(&world);
	CHECK(now_ms() - began < 3000);
	printf("flush failed for want of memory: tried again until it passed, then sent\n");
}

/* A release already whole on the disk is not flushed again, so a disk that fails later does not stop it. */
static void
test_disk_settled(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct rf_change *joined;
	struct rf_info info;
	unsigned char *bytes;
	size_t size;
	int descriptor;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	disk_fake_arm(world.edit_dir, EIO, 0, 0, 0);
	content_begin(&world, &content);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	content_write(&content, 10, 200, 2);
	bytes = content_bytes(&content, &size);
	spy_plan(SPY_OPEN_FILE, 1, SPY_ERRNO, EACCES, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(record_says(&world, "phase closed"));
	disk_fake_arm(world.edit_dir, EIO, 0, 100000, 1);
	result_open(&result);
	rf_changes_sync(world.changes, joined, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == 0);
	CHECK(disk_fake_failures() == 0U);
	CHECK(server_is(&world, "a.txt", bytes, size));
	rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
	CHECK(wait_ended(&world, 1, LONG_MS));
	(void)close(descriptor);
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("a release on the disk: not flushed again\n");
}

/*
 * A newer save from empty whose own flush fails keeps the older change too.
 * And the fsyncs of an unused save from empty that move to a change whose disk
 * lost bytes are answered at once.
 */
static void
test_disk_newer(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct rf_change *newer;
	struct rf_info info;
	struct rf_version version;
	unsigned char original[100000];
	int descriptor;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", sizeof(original), 1);
	pattern(original, sizeof(original), 1);
	content_open(&world, "a.txt", &content);
	disk_fake_arm(world.edit_dir, EIO, 0, 0, 0);
	content_begin(&world, &content);
	content_write(&content, 10, 200, 2);
	spy_plan(SPY_OPEN_FILE, 1, SPY_ERRNO, EACCES, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	server_look(&world, "a.txt", &info);
	rf_version_of(&info, &version);
	CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &newer, &descriptor) == 0);
	CHECK(pwrite(descriptor, "newer", 5, 0) == 5);
	disk_fake_arm(world.edit_dir, EIO, 0, 5, 1);
	rf_changes_leave(world.changes, newer, RF_CHANGE_CHANGED, NULL, NULL);
	CHECK(wait_blocked(&world, 2, LONG_MS));
	CHECK(edit_files(&world) == 4U);
	CHECK(server_is(&world, "a.txt", original, sizeof(original)));
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);

	/* The older one is doubtful; the newer one is unused while an fsync of it waits. */
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", sizeof(original), 1);
	content_open(&world, "a.txt", &content);
	disk_fake_arm(world.edit_dir, EIO, 0, 100, 1);
	content_begin(&world, &content);
	content_write(&content, 10, 200, 2);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	server_look(&world, "a.txt", &info);
	rf_version_of(&info, &version);
	rf_fake_stall(world.host, 1);
	CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &newer, &descriptor) == 0);
	result_open(&result);
	rf_changes_sync(world.changes, newer, result_done, &result);
	pause_ms(100);
	rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
	CHECK(result_wait(&result, 1000) == EIO);
	rf_fake_stall(world.host, 0);
	CHECK(server_is(&world, "a.txt", original, sizeof(original)));
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("a doubtful change: kept under a newer one that fails too, and fsyncs moved to it hear EIO\n");
}

/* What an earlier run left, of any phase that is not SENT, is counted and not sent. */
static void
test_left(void)
{
	struct world world;
	struct content content;
	struct content other;
	unsigned char *bytes;
	unsigned char *more;
	unsigned char original[50000];
	size_t size;
	size_t more_size;
	unsigned waiting;
	unsigned blocked;
	struct rf_fake_plan plan;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", sizeof(original), 1);
	server_put(&world, "b.txt", sizeof(original), 1);
	pattern(original, sizeof(original), 1);

	/* The server is away: one released, one still open when everything stops. */
	server_plain(&plan);
	plan.operation = "open_file";
	plan.error = ENOTCONN;
	rf_fake_set(world.host, &plan);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &size);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	content_open(&world, "b.txt", &other);
	CHECK(rf_changes_begin(world.changes, NODE + 1U, other.copy, &other.change) == 0);
	content_write(&other, 10, 100, 3);
	more = content_bytes(&other, &more_size);
	world_stop(&world);
	server_plain(&plan);
	rf_fake_set(world.host, &plan);
	spy_plan(0, 0, SPY_PASS, 0, 0);

	/* The machine has started again. */
	world.boot = BOOT_TWO;
	world_start(&world);
	pause_ms(300);
	counts(&world, &waiting, &blocked);
	CHECK(waiting == 2 && blocked == 0);
	CHECK(spy_calls(SPY_OPEN_FILE) == 0U && spy_calls(SPY_WRITE) == 0U);
	CHECK(server_is(&world, "a.txt", original, sizeof(original)));
	CHECK(server_is(&world, "b.txt", original, sizeof(original)));
	CHECK(local_holds(&world, bytes, size) && local_holds(&world, more, more_size));
	free(bytes);
	free(more);
	content_close(&content);
	content_close(&other);
	world_close(&world);
	printf("left by an earlier run: counted, not sent\n");
}

/* A thread that keeps writing the content while it is sent. */
struct writer {
	struct content *content;
	int stop;
	pthread_mutex_t lock;
};

static void *
writer_main(
	void *argument)
{
	struct writer *writer;
	unsigned round;
	int stop;

	writer = argument;
	for (round = 3; ; round++) {
		(void)pthread_mutex_lock(&writer->lock);
		stop = writer->stop;
		(void)pthread_mutex_unlock(&writer->lock);
		if (stop)
			break;
		content_write(writer->content, (size_t)(round % 16U) * UNIT + round % 100U, 500, round);
		pause_ms(1);
	}
	return NULL;
}

static void
test_concurrent(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct writer writer;
	pthread_t thread;
	unsigned char *bytes;
	size_t size;
	int round;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 16U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	writer.content = &content;
	writer.stop = 0;
	(void)pthread_mutex_init(&writer.lock, NULL);
	CHECK(pthread_create(&thread, NULL, writer_main, &writer) == 0);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 5;
	(void)pthread_mutex_unlock(&spy.lock);
	for (round = 0; round < 5; round++) {
		result_open(&result);
		rf_changes_sync(world.changes, content.change, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == 0);
	}
	(void)pthread_mutex_lock(&writer.lock);
	writer.stop = 1;
	(void)pthread_mutex_unlock(&writer.lock);
	(void)pthread_join(thread, NULL);
	content_write(&content, 3, 10, 200);
	bytes = content_bytes(&content, &size);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	content_close(&content);
	(void)pthread_mutex_destroy(&writer.lock);
	world_close(&world);
	printf("written while sent: the server ends with the last bytes\n");
}

/* Asks once more for a change that is still there, as a program would. */
static void
sweep_ask(
	struct world *world)
{
	struct fsync_result result;
	struct rf_change *joined;
	struct rf_info info;
	int descriptor;
	int error;

	error = rf_changes_join(world->changes, NODE, &joined, &info, &descriptor);
	if (error != 0)
		return;
	result_open(&result);
	rf_changes_sync(world->changes, joined, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) != -1);
	rf_changes_leave(world->changes, joined, RF_CHANGE_SAME, NULL, NULL);
	(void)close(descriptor);
}

/*
 * One point of the sweep: a change of three units and a shrink, or (grows) one
 * that only adds three units to five, with the fault at the nth call of op.
 * synced: it is also synced while it is written, twice.  other 1: another client puts its file at the name when the fault
 * fires; other 2: it writes into the file once the change is blocked.  Returns
 * 0 when the op was never called that often.
 */
/* The server stops answering; a reader waits long enough to show it, then it answers again. */
static void
stall_start(void)
{
	rf_fake_stall(spy.host, 1);
	CHECK(pthread_create(&stall_thread, NULL, stall_main, NULL) == 0);
	stalling = 1;
}

static void *
stall_main(
	void *argument)
{
	pthread_t reader;
	int64_t until;
	int64_t end;
	int started;
	int seen;

	(void)argument;
	started = pthread_create(&reader, NULL, reader_main, stall_world);
	CHECK(started == 0);

	/* The silence is asked after, as the mount's watcher does. */
	seen = 0;
	end = now_ms() + 4 * STALL_SILENCE_MS;
	while (now_ms() < end) {
		if (rf_server_silent(stall_world->server, now_ms(), &until) != 0)
			seen = 1;
		pause_ms(20);
	}
	CHECK(seen != 0);
	rf_fake_stall(spy.host, 0);
	if (started == 0)
		(void)pthread_join(reader, NULL);
	return NULL;
}

static void
stall_end(void)
{
	if (stalling != 0)
		(void)pthread_join(stall_thread, NULL);
	stalling = 0;
}

static int
sweep_point(
	int op,
	unsigned nth,
	int mode,
	int error,
	int persist,
	int synced,
	int other,
	int grows)
{
	struct world world;
	struct content content;
	struct fsync_result first;
	struct fsync_result second;
	unsigned char *bytes;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	int64_t until;
	int before;
	int reached;
	int replaced;
	int single;
	int ended;
	int theirs;
	int good;

	before = test_failures;
	if (mode == SPY_STALL)
		world_silence_ms = STALL_SILENCE_MS;
	world_open(&world, 2, 5);
	world_silence_ms = 0;
	stall_world = &world;
	server_put(&world, "a.txt", 5U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	if (grows != 0)
		content_write(&content, 5U * UNIT, UNIT, 2);
	else
		content_write(&content, 10, 100, 2);
	spy_plan(op, nth, mode, error, persist);
	(void)pthread_mutex_lock(&spy.lock);
	spy.replace_at_fault = other == 1;
	(void)pthread_mutex_unlock(&spy.lock);
	if (synced != 0) {
		result_open(&first);
		rf_changes_sync(world.changes, content.change, result_done, &first);
		CHECK(result_wait(&first, LONG_MS) != -1);
	}
	if (grows != 0) {
		content_write(&content, 6U * UNIT, 2U * UNIT, 2);
	} else {
		content_write(&content, 2U * UNIT + 10U, 100, 2);
		CHECK(ftruncate(content.descriptor, (off_t)(3U * UNIT + 40000U)) == 0);
	}
	if (synced != 0) {
		result_open(&second);
		rf_changes_sync(world.changes, content.change, result_done, &second);
		CHECK(result_wait(&second, LONG_MS) != -1);
	}
	bytes = content_bytes(&content, &size);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);

	/* Waits until it ended, is blocked, or the fault has been met a few times. */
	until = now_ms() + (persist ? 600 : 3000);
	for (;;) {
		counts(&world, &waiting, &blocked);
		if (ended_count(&world) != 0U || blocked != 0)
			break;
		if (persist != 0 && spy_failed() >= 3U)
			break;
		if (now_ms() >= until)
			break;
		pause_ms(2);
	}
	reached = spy_calls(op) >= nth;
	CHECK(reached == 0 || spy_failed() != 0U);
	replaced = other == 1 && spy_failed() != 0U;

	/* What is not ended is whole here. */
	ended = ended_count(&world) != 0U;
	CHECK(ended != 0 || local_holds(&world, bytes, size));
	if (ended != 0 && replaced == 0)
		CHECK(server_is(&world, "a.txt", bytes, size));

	/* The trouble goes: what is not blocked must reach the server, or find the other's file. */
	spy_plan(0, 0, SPY_PASS, 0, 0);
	if (ended == 0 && blocked == 0) {
		until = now_ms() + LONG_MS;
		for (;;) {
			counts(&world, &waiting, &blocked);
			if (ended_count(&world) != 0U || blocked != 0 || now_ms() >= until)
				break;
			pause_ms(2);
		}
		CHECK(ended_count(&world) != 0U || blocked != 0);
	}
	theirs = replaced;
	if (other == 2 && ended_count(&world) == 0U && blocked != 0) {
		theirs_put(world.host, "a.txt", 3U * UNIT + 40000U);
		theirs = 1;
	}

	/* One failure with the connection kept never stops a change for good. */
	single = persist == 0 && mode == SPY_ERRNO && error != ENOTCONN;
	if (ended_count(&world) == 0U && blocked != 0 && (single != 0 || theirs != 0)) {
		sweep_ask(&world);
		if (theirs == 0)
			CHECK(wait_ended(&world, 1, LONG_MS));
	}
	if (theirs != 0) {
		/* What the other wrote is left as it is, unless the change had ended before. */
		if (ended == 0) {
			good = theirs_is(&world, "a.txt", 3U * UNIT + 40000U);
			CHECK(good);
			CHECK(ended_count(&world) == 0U && local_holds(&world, bytes, size));
		}
	} else if (ended_count(&world) != 0U) {
		CHECK(server_is(&world, "a.txt", bytes, size));
	} else {
		CHECK(local_holds(&world, bytes, size));
		if (single != 0)
			CHECK(reached == 0);
	}
	/*
	 * A server without room has the file as it was or as it was synced or
	 * released, never a part of what it grew by.
	 */
	if (grows != 0 && persist != 0 && error == ENOSPC) {
		CHECK(server_is(&world, "a.txt", bytes, 5U * UNIT) || server_is(&world, "a.txt", bytes, 6U * UNIT) ||
		      server_is(&world, "a.txt", bytes, size));
	}
	/* A short silence stops nothing: all of it arrives. */
	if (mode == SPY_STALL) {
		CHECK(wait_ended(&world, 1, LONG_MS));
		counts(&world, &waiting, &blocked);
		CHECK(blocked == 0U);
		CHECK(server_is(&world, "a.txt", bytes, size));
	}
	stall_end();
	if (test_failures != before)
		fprintf(stderr, "sweep: op %d nth %u mode %d errno %d persist %d synced %d other %d grows %d\n", op, nth, mode, error, persist, synced, other, grows);

	free(bytes);
	content_close(&content);
	world_close(&world);
	return reached;
}

/* Another client writes between two fsyncs of one program: the second finds it and writes nothing over it. */
static void
test_other_between_fsyncs(void)
{
	struct world world;
	struct content content;
	struct fsync_result first;
	struct fsync_result second;
	struct rf_turn turn;
	unsigned char *bytes;
	size_t size;
	int replace;
	int error;

	for (replace = 0; replace < 2; replace++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 4U * UNIT, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 10, 100, 2);
		result_open(&first);
		rf_changes_sync(world.changes, content.change, result_done, &first);
		CHECK(result_wait(&first, LONG_MS) == 0);

		/* The other one writes into the file, or renames another over it. */
		if (replace == 0) {
			theirs_put(world.host, "a.txt", 4U * UNIT);
		} else {
			theirs_put(world.host, "a.tmp", 4U * UNIT);
			error = rf_server_enter(world.server, &turn, 5000, 5000, 0);
			CHECK(error == 0);
			error = spy_inner->rename(turn.object, &turn.call, "a.tmp", "a.txt", RF_RENAME_REPLACE);
			rf_server_leave(world.server, &turn, error);
			CHECK(error == 0);
		}

		content_write(&content, 2U * UNIT + 5U, 100, 3);
		bytes = content_bytes(&content, &size);
		result_open(&second);
		rf_changes_sync(world.changes, content.change, result_done, &second);
		CHECK(result_wait(&second, LONG_MS) == EIO);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(wait_blocked(&world, 1, LONG_MS));
		CHECK(theirs_is(&world, "a.txt", 4U * UNIT));
		CHECK(local_holds(&world, bytes, size));
		CHECK(ended_count(&world) == 0U);
		free(bytes);
		content_close(&content);
		world_close(&world);
	}
	printf("another between fsyncs: found, not written over\n");
}

/* Another client writes between the close and the look: nothing is done to its file. */
static void
test_other_after_close(void)
{
	struct world world;
	struct content content;
	struct rf_info info;
	unsigned char *bytes;
	size_t size;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.meddle_size = 100000;
	(void)pthread_mutex_unlock(&spy.lock);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, 3000));
	CHECK(theirs_is(&world, "a.txt", 100000));
	server_look(&world, "a.txt", &info);
	CHECK(info.modified.tv_sec == 2000000);
	CHECK(local_holds(&world, bytes, size));
	CHECK(ended_count(&world) == 0U);
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("another after the close: found, its time left alone\n");
}

/* A write fails in passing and another client writes before the next try. */
static void
test_other_after_failure(void)
{
	struct world world;
	struct content content;
	unsigned char *bytes;
	size_t size;
	int64_t until;

	world_open(&world, 2, 500);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &size);
	spy_plan(SPY_WRITE, 1, SPY_ERRNO, EIO, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	until = now_ms() + LONG_MS;
	while (spy_failed() == 0U && now_ms() < until)
		pause_ms(2);
	pause_ms(100);
	theirs_put(world.host, "a.txt", 100000);
	CHECK(wait_blocked(&world, 1, 3000));
	CHECK(theirs_is(&world, "a.txt", 100000));
	CHECK(local_holds(&world, bytes, size));
	CHECK(ended_count(&world) == 0U);
	free(bytes);
	content_close(&content);
	world_close(&world);
	printf("another after a failed write: found, not written over\n");
}

/*
 * Another client opens the file through the connection, writes size bytes of
 * its own at offset, cuts it to cut when that is not 0, and closes it.
 */
static void
theirs_change(
	void *server,
	const char *path,
	uint64_t offset,
	size_t size,
	uint64_t cut)
{
	struct rf_call call;
	struct rf_info info;
	struct rf_file *file;
	unsigned char *bytes;
	atomic_int given_up;

	atomic_init(&given_up, 0);
	bytes = malloc(size + 1U);
	if (bytes == NULL)
		exit(2);
	pattern(bytes, size, 77);
	rf_call_begin(&call, &given_up, 5000, 0);
	if (rf_fake_backend.open_file(server, &call, path, RF_OPEN_WRITE, 0, &info, &file) != 0)
		exit(2);
	if (size != 0 && rf_fake_backend.write(server, &call, file, offset, bytes, size) != 0)
		exit(2);
	if (cut != 0 && rf_fake_backend.resize(server, &call, file, cut) != 0)
		exit(2);
	(void)rf_fake_backend.close_file(server, &call, file, &info);
	free(bytes);
}

/* Another client renames a file of theirs_size bytes of its own over a.txt. */
static void
rename_as_theirs(
	void *server)
{
	struct rf_call call;
	atomic_int given_up;

	atomic_init(&given_up, 0);
	theirs_put(spy.host, "a.tmp", theirs_size);
	rf_call_begin(&call, &given_up, 5000, 0);
	if (rf_fake_backend.rename(server, &call, "a.tmp", "a.txt", RF_RENAME_REPLACE) != 0)
		exit(2);
}

/* Another client writes theirs_size bytes into a.txt itself. */
static void
write_as_theirs(
	void *server)
{
	(void)server;
	theirs_put(spy.host, "a.txt", theirs_size);
}

/*
 * Another client appends to the file while it is sent; the program saves
 * again meanwhile, or does not.  The other's end of the file stays.
 */
static void
test_other_appends(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct rf_turn turn;
	unsigned char *mine;
	unsigned char tail[5000];
	unsigned char *there;
	void *bytes;
	size_t size;
	size_t length;
	int descriptor;
	int saved;
	int error;

	for (saved = 0; saved < 2; saved++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 40U * UNIT, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 0, 40U * UNIT, 2);
		CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		(void)pthread_mutex_lock(&spy.lock);
		spy.write_delay_ms = 300;
		(void)pthread_mutex_unlock(&spy.lock);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		while (spy_calls(SPY_WRITE) < 2U)
			pause_ms(2);
		error = rf_server_enter(world.server, &turn, 5000, 5000, 0);
		CHECK(error == 0);
		theirs_change(turn.object, "a.txt", 40U * UNIT, sizeof(tail), 0);
		rf_server_leave(world.server, &turn, 0);
		if (saved != 0) {
			CHECK(rf_changes_modify(world.changes, joined) == 0);
			content_write(&content, 10, 100, 3);
			rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &info.modified, &info.changed);
		} else {
			rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
		}
		mine = content_bytes(&content, &size);
		CHECK(wait_blocked(&world, 1, LONG_MS));
		CHECK(ended_count(&world) == 0U);
		bytes = NULL;
		length = 0;
		CHECK(rf_fake_get(world.host, "a.txt", &bytes, &length) == 0);
		there = bytes;
		pattern(tail, sizeof(tail), 77);
		CHECK(length == 40U * UNIT + sizeof(tail));
		CHECK(length == 40U * UNIT + sizeof(tail) && memcmp(there + 40U * UNIT, tail, sizeof(tail)) == 0);
		CHECK(local_holds(&world, mine, size));
		free(bytes);
		free(mine);
		(void)close(descriptor);
		content_close(&content);
		world_close(&world);
	}
	printf("another appends while it is sent: found, its end left\n");
}

/* Another client cuts the file short while it is sent, before the last units are written. */
static void
test_other_truncates(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct rf_turn turn;
	unsigned char *mine;
	void *bytes;
	size_t size;
	size_t length;
	int descriptor;
	int error;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 40U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, 40U * UNIT, 2);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 300;
	(void)pthread_mutex_unlock(&spy.lock);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	while (spy_calls(SPY_WRITE) < 1U)
		pause_ms(2);
	error = rf_server_enter(world.server, &turn, 5000, 5000, 0);
	CHECK(error == 0);
	theirs_change(turn.object, "a.txt", 0, 0, 10U * UNIT);
	rf_server_leave(world.server, &turn, 0);
	CHECK(rf_changes_modify(world.changes, joined) == 0);
	content_write(&content, 10, 100, 3);
	mine = content_bytes(&content, &size);
	rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &info.modified, &info.changed);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(ended_count(&world) == 0U);
	bytes = NULL;
	length = 0;
	CHECK(rf_fake_get(world.host, "a.txt", &bytes, &length) == 0);
	CHECK(length < 40U * UNIT);
	CHECK(local_holds(&world, mine, size));
	free(bytes);
	free(mine);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("another cuts the file while it is sent: found, not filled again\n");
}

/*
 * Another client puts a file of the same size at the name between the flush and
 * the look of an fsync; after a lost connection the next save finds it too.
 */
static void
test_other_renames_in_round(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	unsigned char *mine;
	size_t size;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 4U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	theirs_size = 4U * UNIT;
	spy_before(SPY_LOOK, 1, rename_as_theirs);
	result_open(&result);
	rf_changes_sync(world.changes, content.change, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) == EIO);
	CHECK(theirs_is(&world, "a.txt", 4U * UNIT));
	rf_fake_cut(world.host);
	pause_ms(200);
	wait_connected(&world);
	content_write(&content, 2U * UNIT + 5U, 100, 3);
	mine = content_bytes(&content, &size);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(theirs_is(&world, "a.txt", 4U * UNIT));
	CHECK(local_holds(&world, mine, size));
	CHECK(ended_count(&world) == 0U);
	free(mine);
	content_close(&content);
	world_close(&world);
	printf("another renames over it in an fsync: found, not written over\n");
}

/* Another client puts its file at the name right before the time of a save is set: neither it nor its time is touched. */
static void
test_other_at_the_time(void)
{
	struct world world;
	struct content content;
	struct rf_info info;
	unsigned char *mine;
	size_t size;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	mine = content_bytes(&content, &size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	theirs_size = 100000;
	spy_before(SPY_SET_FILE, 1, rename_as_theirs);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(theirs_is(&world, "a.txt", 100000));
	server_look(&world, "a.txt", &info);
	CHECK(info.modified.tv_sec == 2000000);
	CHECK(local_holds(&world, mine, size));
	CHECK(ended_count(&world) == 0U);
	free(mine);
	content_close(&content);
	world_close(&world);
	printf("another at the time of the setting: found, its time left alone\n");
}

/* A save that changed nothing while another wrote: no time is set on the other's file. */
static void
test_other_unchanged(void)
{
	struct world world;
	struct content content;
	struct rf_info info;
	unsigned char *mine;
	size_t size;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	mine = content_bytes(&content, &size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	theirs_size = 100000;
	spy_before(SPY_FLUSH, 1, write_as_theirs);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(theirs_is(&world, "a.txt", 100000));
	server_look(&world, "a.txt", &info);
	CHECK(info.modified.tv_sec == 2000000);
	CHECK(spy_calls(SPY_SET_FILE) == 0U);
	CHECK(local_holds(&world, mine, size));
	CHECK(ended_count(&world) == 0U);
	free(mine);
	content_close(&content);
	world_close(&world);
	printf("unchanged while another wrote: found, its time left alone\n");
}

/* A server that refuses the time only: the save stands, with the time of the writing. */
static void
test_time_refused(void)
{
	static const int errors[] = { EACCES, ETIMEDOUT };
	struct world world;
	struct content content;
	struct rf_info info;
	unsigned char *mine;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	unsigned which;

	for (which = 0; which < sizeof(errors) / sizeof(errors[0]); which++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 100000, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 10, 100, 2);
		mine = content_bytes(&content, &size);
		spy_plan(SPY_SET_FILE, 1, SPY_ERRNO, errors[which], 1);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(wait_ended(&world, 1, LONG_MS));
		CHECK(server_is(&world, "a.txt", mine, size));
		server_look(&world, "a.txt", &info);
		CHECK(info.modified.tv_sec > 1000000000);
		counts(&world, &waiting, &blocked);
		CHECK(blocked == 0);
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("the time refused: saved, with the time of the writing\n");
}

/*
 * A write that fills the server writes a part of it, which is cut off again:
 * the file is still the change's own when room is made.
 */
static void
test_partial_room(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_fake_plan plan;
	struct rf_info info;
	unsigned char *mine;
	void *bytes;
	size_t size;
	size_t length;
	int descriptor;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 2U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 2U * UNIT, 4U * UNIT, 2);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	server_plain(&plan);
	plan.partial = 1;
	plan.room = UNIT + 1000U;
	rf_fake_set(world.host, &plan);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_stopped(&world));
	bytes = NULL;
	length = 0;
	CHECK(rf_fake_get(world.host, "a.txt", &bytes, &length) == 0);
	CHECK(length == 2U * UNIT);
	free(bytes);

	/* Room is made and the program saves again. */
	server_plain(&plan);
	rf_fake_set(world.host, &plan);
	CHECK(rf_changes_modify(world.changes, joined) == 0);
	content_write(&content, 10, 100, 3);
	mine = content_bytes(&content, &size);
	rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &info.modified, &info.changed);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", mine, size));
	free(mine);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("a write partly taken by a full server: cut off again, sent whole when there is room\n");
}

/*
 * A server that does not tell what a closed file is: the change is sent once
 * and then blocked, not sent over and over; also one that refuses to tell what
 * an open file is, with and without a byte changed.
 */
static void
test_close_silent(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct fsync_result result;
	struct fsync_result healed;
	unsigned char original[100000];
	unsigned char *mine;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	unsigned opens;
	int descriptor;
	int which;
	int error;

	pattern(original, sizeof(original), 1);
	for (which = 0; which < 3; which++) {
		world_open(&world, 2, 10);
		server_put(&world, "a.txt", 100000, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		if (which != 2)
			content_write(&content, 10, 100, 2);
		mine = content_bytes(&content, &size);
		CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		(void)pthread_mutex_lock(&spy.lock);
		spy.close_silent = 1;
		if (which != 0)
			spy.look_file_error = EACCES;
		(void)pthread_mutex_unlock(&spy.lock);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(wait_blocked(&world, 1, LONG_MS));
		opens = spy_calls(SPY_OPEN_FILE);
		pause_ms(500);
		CHECK(spy_calls(SPY_OPEN_FILE) == opens && opens <= CHANGE_ROUNDS_MOST);
		counts(&world, &waiting, &blocked);
		CHECK(waiting == 0 && blocked == 1);
		CHECK(local_holds(&world, mine, size));
		CHECK(ended_count(&world) == 0U);

		/*
		 * Where the version of the open file cannot be asked, nothing is
		 * written: the server keeps what it had.
		 */
		if (which == 0) {
			CHECK(server_is(&world, "a.txt", mine, size));
		} else {
			CHECK(spy.writes == 0U);
			CHECK(server_is(&world, "a.txt", original, sizeof(original)));
		}

		/* An fsync tries once more, and hears of it: the other version, or again a close that tells nothing. */
		result_open(&result);
		rf_changes_sync(world.changes, joined, result_done, &result);
		error = result_wait(&result, LONG_MS);
		CHECK(error == (which == 0 ? EIO : EACCES));

		/* Once the version can be asked, what was kept here is sent. */
		if (which != 0) {
			(void)pthread_mutex_lock(&spy.lock);
			spy.look_file_error = 0;
			spy.close_silent = 0;
			(void)pthread_mutex_unlock(&spy.lock);
			result_open(&healed);
			rf_changes_sync(world.changes, joined, result_done, &healed);
			CHECK(result_wait(&healed, LONG_MS) == 0);
			CHECK(server_is(&world, "a.txt", mine, size));
		}
		rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
		if (which != 0)
			CHECK(wait_ended(&world, 1, LONG_MS));
		(void)close(descriptor);
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("a close that tells nothing: sent once, then blocked with the reason\n");
}

/* Holds the call it runs before until the test lets it go. */
static void
hold_call(
	void *server)
{
	(void)server;
	(void)pthread_mutex_lock(&hold.lock);
	hold.entered = 1;
	(void)pthread_cond_broadcast(&hold.wake);
	while (hold.released == 0)
		(void)pthread_cond_wait(&hold.wake, &hold.lock);
	(void)pthread_mutex_unlock(&hold.lock);
}

/*
 * A truncating open closed unused while the emptying of the server's file is
 * under way: the server is being changed, so the change is not thrown away and
 * the empty file is sent.
 */
static void
test_emptying_unused(void)
{
	struct world world;
	struct rf_change *change;
	struct rf_version version;
	struct rf_info info;
	struct fsync_result result;
	int descriptor;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	server_look(&world, "a.txt", &info);
	rf_version_of(&info, &version);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&hold.lock);
	hold.entered = 0;
	hold.released = 0;
	(void)pthread_mutex_unlock(&hold.lock);
	spy_before(SPY_RESIZE, 1, hold_call);
	CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &change, &descriptor) == 0);
	result_open(&result);
	rf_changes_sync(world.changes, change, result_done, &result);
	(void)pthread_mutex_lock(&hold.lock);
	while (hold.entered == 0)
		(void)pthread_cond_wait(&hold.wake, &hold.lock);
	(void)pthread_mutex_unlock(&hold.lock);
	rf_changes_leave(world.changes, change, RF_CHANGE_UNUSED, NULL, NULL);
	(void)pthread_mutex_lock(&hold.lock);
	hold.released = 1;
	(void)pthread_cond_broadcast(&hold.wake);
	(void)pthread_mutex_unlock(&hold.lock);
	CHECK(result_wait(&result, LONG_MS) == 0);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", (const unsigned char *)"", 0));
	CHECK(edit_files(&world) == 0U);
	(void)close(descriptor);
	world_close(&world);
	printf("unused while the server is being emptied: kept, and the empty file sent\n");
}

/*
 * A second change of the same path, through another node, is refused while the
 * first is there; once it ended, one is taken.
 */
static void
test_same_path(void)
{
	struct world world;
	struct content content;
	struct content second;
	struct rf_change *change;
	struct rf_version version;
	struct rf_info info;
	unsigned char *bytes;
	size_t size;
	int descriptor;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_open(&world, "a.txt", &second);
	server_look(&world, "a.txt", &info);
	rf_version_of(&info, &version);
	content_begin(&world, &content);
	CHECK(rf_changes_begin(world.changes, NODE + 1U, second.copy, &change) == EBUSY);
	CHECK(second.copy->number != 0);
	CHECK(rf_changes_begin_empty(world.changes, NODE + 1U, "a.txt", &version, &change, &descriptor) == EBUSY);
	CHECK(edit_files(&world) == 2U);
	content_write(&content, 10, 100, 2);
	bytes = content_bytes(&content, &size);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_ended(&world, 1, LONG_MS));

	/* The older version the second one holds never goes over the first one's bytes. */
	CHECK(rf_changes_begin(world.changes, NODE + 1U, second.copy, &second.change) == 0);
	rf_changes_leave(world.changes, second.change, RF_CHANGE_SAME, NULL, NULL);
	pause_ms(300);
	CHECK(server_is(&world, "a.txt", bytes, size));
	free(bytes);
	content_close(&content);
	content_close(&second);
	world_close(&world);
	printf("another node of a changed path: EBUSY while the change is there\n");
}

/*
 * A change stopped by a version that cannot be told: every fsync is answered
 * EIO, nothing is sent again by itself, and the server and the record keep the
 * bytes, also for a later run.
 */
static void
check_unsure(
	struct world *world,
	const unsigned char *bytes,
	size_t size)
{
	struct fsync_result result;
	struct rf_change *joined;
	struct rf_info info;
	unsigned char *there;
	unsigned writes;
	unsigned resizes;
	unsigned times;
	unsigned waiting;
	unsigned blocked;
	unsigned round;
	int descriptor;

	CHECK(wait_blocked(world, 1, LONG_MS));
	CHECK(server_is(world, "a.txt", bytes, size));
	writes = spy_calls(SPY_WRITE);
	resizes = spy_calls(SPY_RESIZE);
	times = spy_calls(SPY_SET_FILE);

	/* Opened again, the file reads as it was saved. */
	CHECK(rf_changes_join(world->changes, NODE, &joined, &info, &descriptor) == 0);
	there = malloc(size + 1U);
	if (there == NULL)
		exit(2);
	CHECK(pread(descriptor, there, size, 0) == (ssize_t)size && memcmp(there, bytes, size) == 0);
	free(there);
	for (round = 0; round < 2U; round++) {
		result_open(&result);
		rf_changes_sync(world->changes, joined, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == EIO);
	}
	rf_changes_leave(world->changes, joined, RF_CHANGE_SAME, NULL, NULL);
	(void)close(descriptor);

	pause_ms(600);
	CHECK(wait_blocked(world, 1, LONG_MS));
	CHECK(ended_count(world) == 0U);
	CHECK(spy_calls(SPY_WRITE) == writes && spy_calls(SPY_RESIZE) == resizes && spy_calls(SPY_SET_FILE) == times);
	CHECK(server_is(world, "a.txt", bytes, size));
	CHECK(local_holds(world, bytes, size));

	/* A later run keeps the record and the bytes, and sends nothing. */
	world_stop(world);
	world->boot = BOOT_TWO;
	world_start(world);
	pause_ms(300);
	counts(world, &waiting, &blocked);
	CHECK(waiting == 1U && blocked == 0U);
	CHECK(local_holds(world, bytes, size));
	CHECK(spy_calls(SPY_WRITE) == writes && spy_calls(SPY_RESIZE) == resizes && spy_calls(SPY_SET_FILE) == times);
	CHECK(server_is(world, "a.txt", bytes, size));
}

/* One failure at a call after the first write: the change still reaches the server, or says that it cannot tell. */
static void
test_single_failures(void)
{
	static const struct {
		const char *name;
		int op;
		unsigned nth;
		int mode;
		int error;
		int retry;
		int unsure;
	} cases[] = {
		{ "second write ENOSPC", SPY_WRITE, 2, SPY_ERRNO, ENOSPC, SPY_OPS, 0 },
		{ "flush EIO", SPY_FLUSH, 1, SPY_ERRNO, EIO, SPY_OPS, 0 },
		{ "close EIO", SPY_CLOSE_FILE, 1, SPY_ERRNO, EIO, SPY_OPS, 0 },
		{ "first look ETIMEDOUT", SPY_LOOK, 1, SPY_ERRNO, ETIMEDOUT, SPY_OPS, 0 },
		{ "second look ENOSPC", SPY_LOOK, 2, SPY_ERRNO, ENOSPC, SPY_OPS, 0 },
		{ "set not answered", SPY_SET_FILE, 1, SPY_CUT_AFTER, 0, SPY_OPS, 0 },
		{ "set not answered, the file only written", SPY_SET_FILE, 1, SPY_CUT_AFTER, 0, SPY_OPS, 1 },
		{ "check of the connection after the close", SPY_CLOSE_FILE, 1, SPY_PASS, 0, SPY_CLOSE_FILE, 0 },
		{ "check of the connection at a failed write", SPY_WRITE, 2, SPY_ERRNO, ENOSPC, SPY_WRITE, 0 },
	};
	struct world world;
	struct content content;
	struct fsync_result result;
	struct rf_change *joined;
	struct rf_info info;
	unsigned char *bytes;
	size_t size;
	int64_t until;
	unsigned which;
	int descriptor;
	int error;
	int ok;

	for (which = 0; which < sizeof(cases) / sizeof(cases[0]); which++) {
		world_open(&world, 2, 5);
		server_put(&world, "a.txt", 40U * UNIT, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 10, 100, 2);
		content_write(&content, 30U * UNIT, 100, 2);
		bytes = content_bytes(&content, &size);
		spy_plan(cases[which].op, cases[which].nth, cases[which].mode, cases[which].error, 0);
		(void)pthread_mutex_lock(&spy.lock);
		spy.retry_after = cases[which].retry;
		spy.server = world.server;
		spy.deny_read = cases[which].unsure;
		(void)pthread_mutex_unlock(&spy.lock);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		/* The failure comes before the fsync below: one asked earlier is answered by it and nothing asks again. */
		until = now_ms() + LONG_MS;
		while (cases[which].mode != SPY_PASS && spy_failed() == 0U && now_ms() < until)
			pause_ms(2);
		pause_ms(600);

		/*
		 * The connection was lost after the writing, and the file may not be
		 * read back: whether the version the server shows is the change's own
		 * or another's cannot be told, so the change stops and says so, though
		 * the server has all of it.
		 */
		if (cases[which].unsure != 0) {
			check_unsure(&world, bytes, size);
			free(bytes);
			content_close(&content);
			world_close(&world);
			continue;
		}

		/* What is left blocked is asked for once more. */
		error = rf_changes_join(world.changes, NODE, &joined, &info, &descriptor);
		if (error == 0) {
			result_open(&result);
			rf_changes_sync(world.changes, joined, result_done, &result);
			(void)result_wait(&result, LONG_MS);
			rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
			(void)close(descriptor);
		}
		ok = wait_ended(&world, 1, 3000) && server_is(&world, "a.txt", bytes, size);
		CHECK(ok);
		if (ok == 0)
			fprintf(stderr, "single failure: %s\n", cases[which].name);
		free(bytes);
		content_close(&content);
		world_close(&world);
	}
	printf("single failures: all reach the server, or stop when the version cannot be told\n");
}

/* The record may say CLOSED though its save failed: a MODIFY saves OPEN before anything is written. */
static void
test_closed_unsure(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	int descriptor;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);

	/* The flush of the directory after the CLOSED record took the old one's place fails. */
	fault_arm(1, 0, 0, EIO);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, 3000));
	CHECK(record_says(&world, "phase closed"));
	CHECK(rf_changes_modify(world.changes, joined) == 0);
	CHECK(record_says(&world, "phase open"));
	rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &info.modified, &info.changed);
	CHECK(wait_ended(&world, 1, LONG_MS));
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	(void)pthread_mutex_lock(&fault_lock);
	fault_hits = 0;
	(void)pthread_mutex_unlock(&fault_lock);
	printf("CLOSED not known to be written: OPEN saved before the next write\n");
}

/* An fsync that comes while the end is being told is answered at once, with a reader keeping the change. */
static void
test_fsync_at_the_end(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	struct rf_change *reader;
	struct rf_info info;
	int descriptor;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 100000, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	CHECK(rf_changes_join(world.changes, NODE, &reader, &info, &descriptor) == 0);
	result_open(&result);
	(void)pthread_mutex_lock(&world.lock);
	world.sync_on_stored = reader;
	world.sync_result = &result;
	(void)pthread_mutex_unlock(&world.lock);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(result_wait(&result, 3000) == 0);
	rf_changes_leave(world.changes, reader, RF_CHANGE_SAME, NULL, NULL);
	CHECK(wait_ended(&world, 1, LONG_MS));
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("fsync while the end is told: answered at once\n");
}

/* Releases a change of 1024 units, whose comparing then takes over 2 s. */
static void
slow_compare(
	struct world *world,
	struct content *content)
{
	unsigned char *zeros;
	unsigned char byte;
	size_t size;

	size = (size_t)1024U * UNIT;
	zeros = calloc(1, size);
	if (zeros == NULL)
		exit(2);
	CHECK(rf_fake_put(world->host, "big", zeros, size, 0644, 1000000) == 0);
	free(zeros);
	content_open(world, "big", content);
	content_begin(world, content);
	byte = 9;
	CHECK(pwrite(content->descriptor, &byte, 1, (off_t)(size - 1U)) == 1);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&read_lock);
	slow_reads = 1;
	unit_reads = 0;
	(void)pthread_mutex_unlock(&read_lock);
	content_release(world, content, RF_CHANGE_CHANGED, 2000);
	while (reads_so_far() < 20U)
		pause_ms(2);
}

static unsigned
reads_so_far(void)
{
	unsigned count;

	(void)pthread_mutex_lock(&read_lock);
	count = unit_reads;
	(void)pthread_mutex_unlock(&read_lock);
	return count;
}

/* While a long file is compared, a halt and a truncating open are not kept waiting, and the comparing goes on from where it was. */
static void
test_long_compare(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	struct rf_version version;
	struct rf_info info;
	int descriptor;
	int64_t began;
	int which;
	int round;

	for (which = 0; which < 3; which++) {
		world_open(&world, 2, 20);
		slow_compare(&world, &content);
		server_look(&world, "big", &info);
		rf_version_of(&info, &version);
		if (which == 0) {
			began = now_ms();
			rf_changes_halt(world.changes);
			world.forgotten = 1;
			CHECK(now_ms() - began < 1000);
		} else if (which == 1) {
			began = now_ms();
			CHECK(rf_changes_begin_empty(world.changes, NODE, "big", &version, &newer, &descriptor) == 0);
			CHECK(now_ms() - began < 1000);
			rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
			(void)close(descriptor);
			CHECK(wait_ended(&world, 2, LONG_MS));
		} else {
			/* Six interruptions, after which the units already compared are not read again. */
			for (round = 0; round < 6; round++) {
				pause_ms(250);
				CHECK(rf_changes_begin_empty(world.changes, NODE, "big", &version, &newer, &descriptor) == 0);
				rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
				(void)close(descriptor);
			}
			CHECK(wait_ended(&world, 7, LONG_MS));
			CHECK(reads_so_far() <= 1024U + 32U);
		}
		(void)pthread_mutex_lock(&read_lock);
		slow_reads = 0;
		(void)pthread_mutex_unlock(&read_lock);
		content_close(&content);
		world_close(&world);
	}
	printf("long comparing: a halt and a truncating open within a second, not from the head again\n");
}

/*
 * The local disk has no room for a record, once: the change is not blocked as
 * by a full server, and goes by itself when there is room.
 */
static void
test_disk_full(void)
{
	struct world world;
	struct content content;
	unsigned char *bytes;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	unsigned skip;
	unsigned turn;
	int failure;
	int64_t until;

	/* The flushes of files after a release: the bytes, then the records CLOSED, sending and seen. */
	for (turn = 0; turn < 6U; turn++) {
		skip = turn % 3U + 1U;
		failure = ENOSPC;
		if (turn >= 3U)
			failure = ENOMEM;
		world_open(&world, 2, 200);
		server_put(&world, "a.txt", 100000, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 10, 100, 2);
		bytes = content_bytes(&content, &size);
		fault_arm(0, skip, 0, failure);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		until = now_ms() + LONG_MS;
		while (fault_count() == 0U && now_ms() < until)
			pause_ms(2);
		pause_ms(20);
		counts(&world, &waiting, &blocked);
		CHECK(blocked == 0);
		CHECK(wait_ended(&world, 1, 3000));
		CHECK(server_is(&world, "a.txt", bytes, size));
		fault_disarm();
		free(bytes);
		content_close(&content);
		world_close(&world);
		(void)pthread_mutex_lock(&fault_lock);
		fault_hits = 0;
		(void)pthread_mutex_unlock(&fault_lock);
	}
	printf("no room or no memory for a record: tried again by itself\n");
}

/* A release while a refused write is under way: the bytes are still made CLOSED, and tried once more. */
static void
test_refused_release(void)
{
	struct world world;
	struct content content;
	struct fsync_result result;
	unsigned char *bytes;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	int persist;

	for (persist = 0; persist < 2; persist++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 100000, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 10, 100, 2);
		bytes = content_bytes(&content, &size);
		spy_plan(SPY_WRITE, 1, SPY_ERRNO, ENOSPC, persist);
		spy.write_delay_ms = 300;
		result_open(&result);
		rf_changes_sync(world.changes, content.change, result_done, &result);
		wait_calls(SPY_WRITE, 1);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(result_wait(&result, LONG_MS) == ENOSPC);
		if (persist == 0) {
			CHECK(wait_ended(&world, 1, LONG_MS));
			CHECK(server_is(&world, "a.txt", bytes, size));
		} else {
			pause_ms(800);
			counts(&world, &waiting, &blocked);
			CHECK(waiting == 0 && blocked == 1);
			CHECK(spy_calls(SPY_WRITE) == 2U);
			CHECK(record_says(&world, "phase closed"));
			CHECK(local_holds(&world, bytes, size));
		}
		free(bytes);
		content_close(&content);
		world_close(&world);
	}
	printf("refused during a release: CLOSED, tried once more\n");
}

/* Every call of each operation, failing with each errno or cut before or after. */
static void
test_sweep(void)
{
	static const int errors[] = { EIO, ENOSPC, EACCES, EBUSY, ENOTCONN, ETIMEDOUT };
	static const int ops[] = { SPY_OPEN_FILE, SPY_WRITE, SPY_RESIZE, SPY_FLUSH, SPY_CLOSE_FILE, SPY_SET_FILE, SPY_LOOK_FILE, SPY_LOOK };
	unsigned points;
	unsigned op;
	unsigned which;
	unsigned nth;
	int persist;
	int mode;
	int error;
	int reached;
	int synced;
	int other;

	points = 0;
	(void)pthread_mutex_lock(&fault_lock);
	fsync_quick = 1;
	(void)pthread_mutex_unlock(&fault_lock);
	for (op = 0; op < sizeof(ops) / sizeof(ops[0]); op++) {
		for (which = 0; which < sizeof(errors) / sizeof(errors[0]) + 2U; which++) {
			mode = SPY_ERRNO;
			error = 0;
			if (which < sizeof(errors) / sizeof(errors[0]))
				error = errors[which];
			else if (which == sizeof(errors) / sizeof(errors[0]))
				mode = SPY_CUT_BEFORE;
			else
				mode = SPY_CUT_AFTER;
			for (persist = 0; persist < 2; persist++) {
				for (synced = 0; synced < 2; synced++) {
					/* Another client's writing is tried with the single faults. */
					for (other = 0; other < (persist ? 1 : 3); other++) {
						for (nth = 1; nth <= 12U; nth++) {
							reached = sweep_point(ops[op], nth, mode, error, persist, synced, other, 0);
							if (reached == 0)
								break;
							points++;
						}
					}

					/* The growing file, without another client. */
					for (nth = 1; nth <= 12U; nth++) {
						reached = sweep_point(ops[op], nth, mode, error, persist, synced, 0, 1);
						if (reached == 0)
							break;
						points++;
					}
				}
			}
		}
	}
	/* The server falls silent for a short while in each write. */
	for (synced = 0; synced < 2; synced++) {
		for (nth = 1; nth <= 12U; nth++) {
			reached = sweep_point(SPY_WRITE, nth, SPY_STALL, 0, 0, synced, 0, 0);
			if (reached == 0)
				break;
			points++;
		}
		for (nth = 1; nth <= 12U; nth++) {
			reached = sweep_point(SPY_WRITE, nth, SPY_STALL, 0, 0, synced, 0, 1);
			if (reached == 0)
				break;
			points++;
		}
	}
	(void)pthread_mutex_lock(&fault_lock);
	fsync_quick = 0;
	(void)pthread_mutex_unlock(&fault_lock);
	printf("sweep (%s): %u points\n", kind->name, points);
}

/* Waits, if threads are to meet at their first flush. */
static void
meet_fsync(void)
{
	struct timespec until;
	int waited;

	(void)pthread_mutex_lock(&meet.lock);
	if (meet.wanted > 0) {
		meet.arrived++;
		if (meet.arrived >= meet.wanted) {
			meet.wanted = 0;
			(void)pthread_cond_broadcast(&meet.wake);
		}
		(void)clock_gettime(CLOCK_REALTIME, &until);
		until.tv_sec += 2;
		waited = 0;
		while (meet.wanted > 0 && waited != ETIMEDOUT)
			waited = pthread_cond_timedwait(&meet.wake, &meet.lock, &until);
		meet.wanted = 0;
	}
	(void)pthread_mutex_unlock(&meet.lock);
}

static void
meet_arm(
	int threads)
{
	(void)pthread_mutex_lock(&meet.lock);
	meet.wanted = threads;
	meet.arrived = 0;
	(void)pthread_mutex_unlock(&meet.lock);
}

static void *
starter_main(
	void *argument)
{
	struct starter *starter;

	starter = argument;
	if (starter->copy != NULL)
		starter->error = rf_changes_begin(starter->world->changes, starter->node, starter->copy, &starter->change);
	else
		starter->error = rf_changes_begin_empty(starter->world->changes, starter->node, "a.txt", starter->seen, &starter->change, &starter->descriptor);
	return NULL;
}

/* Two nodes of one path begin at once: one of them gets the change, the other EBUSY. */
static void
test_begin_together(void)
{
	struct world world;
	struct content content[2];
	struct starter starter[2];
	struct rf_version version;
	struct rf_info info;
	pthread_t threads[2];
	unsigned char *old;
	int empty;
	int index;
	int winner;

	for (empty = 0; empty < 2; empty++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 100000, 1);
		old = malloc(100000);
		pattern(old, 100000, 1);
		content_open(&world, "a.txt", &content[0]);
		content_open(&world, "a.txt", &content[1]);
		server_look(&world, "a.txt", &info);
		rf_version_of(&info, &version);
		memset(starter, 0, sizeof(starter));
		meet_arm(2);
		for (index = 0; index < 2; index++) {
			starter[index].world = &world;
			starter[index].node = NODE + (uint64_t)index;
			starter[index].copy = empty != 0 ? NULL : content[index].copy;
			starter[index].seen = &version;
			starter[index].descriptor = -1;
			CHECK(pthread_create(&threads[index], NULL, starter_main, &starter[index]) == 0);
		}
		for (index = 0; index < 2; index++)
			(void)pthread_join(threads[index], NULL);
		winner = starter[0].error == 0 ? 0 : 1;
		CHECK(starter[winner].error == 0);
		CHECK(starter[1 - winner].error == EBUSY);
		CHECK(starter[1 - winner].change == NULL && starter[1 - winner].descriptor == -1);

		/* Nothing of the refused one is left: the record and the bytes of the other. */
		CHECK(edit_files(&world) == 2U);
		if (starter[0].error == 0 && starter[1].error == 0) {
			rf_changes_leave(world.changes, starter[1].change, RF_CHANGE_SAME, NULL, NULL);
			if (starter[1].descriptor >= 0)
				(void)close(starter[1].descriptor);
		}
		if (starter[winner].error == 0)
			rf_changes_leave(world.changes, starter[winner].change, empty != 0 ? RF_CHANGE_UNUSED : RF_CHANGE_SAME, NULL, NULL);
		if (starter[winner].descriptor >= 0)
			(void)close(starter[winner].descriptor);
		CHECK(wait_ended(&world, 1, LONG_MS));
		CHECK(server_is(&world, "a.txt", old, 100000));
		free(old);
		content_close(&content[0]);
		content_close(&content[1]);
		world_close(&world);
	}
	printf("two nodes of a path at once: one change, the other EBUSY\n");
}

/* Another client appends, so that what the open file tells is not the change's own... */
static void
grow_as_theirs(
	void *server)
{
	theirs_change(server, "a.txt", 8U * UNIT, 5000, 0);
	spy_before(SPY_CLOSE_FILE, 1, shrink_as_theirs);
}

/* ...and before the close cuts the file back to the size it had, with other bytes in it. */
static void
shrink_as_theirs(
	void *server)
{
	theirs_change(server, "a.txt", 4U * UNIT, 5000, 8U * UNIT);
}

/*
 * A handle whose look found another's size is not believed again, whatever its
 * close tells: the next try finds the other's file and leaves it.
 */
static void
test_judged_handle(void)
{
	struct world world;
	struct content content;
	struct fsync_result first;
	struct fsync_result second;
	unsigned char expected[5000];
	unsigned char *mine;
	void *there;
	size_t size;
	size_t length;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 8U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	mine = content_bytes(&content, &size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_before(SPY_LOOK_FILE, 2, grow_as_theirs);
	result_open(&first);
	rf_changes_sync(world.changes, content.change, result_done, &first);
	CHECK(result_wait(&first, LONG_MS) == EIO);
	CHECK(wait_blocked(&world, 1, LONG_MS));

	/* The other's bytes, at the size the change had. */
	there = NULL;
	length = 0;
	CHECK(rf_fake_get(world.host, "a.txt", &there, &length) == 0);
	CHECK(length == 8U * UNIT);
	pattern(expected, sizeof(expected), 77);
	CHECK(length == 8U * UNIT && memcmp((unsigned char *)there + 4U * UNIT, expected, sizeof(expected)) == 0);

	/* A new try does not put the change over them. */
	result_open(&second);
	rf_changes_sync(world.changes, content.change, result_done, &second);
	CHECK(result_wait(&second, LONG_MS) == EIO);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(length == 8U * UNIT && server_is(&world, "a.txt", there, length));
	CHECK(local_holds(&world, mine, size));
	CHECK(ended_count(&world) == 0U);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(length == 8U * UNIT && server_is(&world, "a.txt", there, length));
	free(there);
	free(mine);
	content_close(&content);
	world_close(&world);
	printf("a handle that found another's size: not believed again\n");
}

/* Holds back the answer of the planned call; a call given up ends at once. */
static int
spy_delay(
	int op,
	struct rf_call *call)
{
	int delay;
	int waited;
	int ended;

	(void)pthread_mutex_lock(&spy.lock);
	delay = 0;
	if (op == spy.delay_op && spy.counts[op] == spy.delay_nth) {
		delay = spy.delay_ms;
		spy.delay_op = SPY_OPS;
	}
	(void)pthread_mutex_unlock(&spy.lock);
	for (waited = 0; waited < delay; waited += 5) {
		ended = rf_call_ended(call);
		if (ended != 0)
			return ended;
		pause_ms(5);
	}
	return 0;
}

static void
spy_delay_plan(
	int op,
	unsigned nth,
	int ms)
{
	(void)pthread_mutex_lock(&spy.lock);
	spy.delay_op = op;
	spy.delay_nth = nth;
	spy.delay_ms = ms;
	(void)pthread_mutex_unlock(&spy.lock);
}

static void
spy_wrote_failed(void)
{
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_failed = 1;
	(void)pthread_mutex_unlock(&spy.lock);
}

/* After a failed write its handle is only closed: no change through it, and no other one before. */
static void
spy_changes_file(void)
{
	(void)pthread_mutex_lock(&spy.lock);
	if (spy.write_failed != 0)
		spy.used_after_failure++;
	(void)pthread_mutex_unlock(&spy.lock);
}

static void
on_phase(
	void *context,
	enum rf_phase phase,
	int error,
	const char *detail)
{
	struct world *world;

	(void)error;
	(void)detail;
	world = context;
	(void)pthread_mutex_lock(&world->lock);
	if (phase == RF_PHASE_CONNECTED)
		world->was_connected = 1;
	else if (world->was_connected != 0)
		world->lost = 1;
	(void)pthread_mutex_unlock(&world->lock);
}

/* While the connection stayed, every handle given is closed again. */
static void
check_handles(
	struct world *world)
{
	int64_t until;
	unsigned opened;
	unsigned closed;
	int lost;

	(void)pthread_mutex_lock(&world->lock);
	lost = world->lost;
	(void)pthread_mutex_unlock(&world->lock);
	if (lost != 0 || world->forgotten != 0)
		return;
	until = now_ms() + 3000;
	for (;;) {
		(void)pthread_mutex_lock(&spy.lock);
		opened = spy.opened;
		closed = spy.closed;
		(void)pthread_mutex_unlock(&spy.lock);
		if (opened == closed || now_ms() >= until)
			break;
		pause_ms(2);
	}
	CHECK(opened == closed);
}

/* Waits for the count-th call of an operation to begin. */
static void
wait_calls(
	int op,
	unsigned count)
{
	int64_t until;

	until = now_ms() + LONG_MS;
	while (spy_calls(op) < count && now_ms() < until)
		pause_ms(2);
	CHECK(spy_calls(op) >= count);
}

/* A look that another program makes: it waits, so the silence is seen. */
static void *
reader_main(
	void *argument)
{
	struct world *world;
	struct rf_turn turn;
	struct rf_info info;
	int error;

	world = argument;
	error = rf_server_enter(world->server, &turn, 20000, 20000, 0);
	if (error == 0) {
		error = rf_fake_backend.look(turn.object, &turn.call, "a.txt", 1, &info);
		rf_server_leave(world->server, &turn, error);
	}
	return NULL;
}

/* Sends 40 units and lets the server fall silent in the second write; a reader waits. */
static void
silent_start(
	struct world *world,
	unsigned char **mine,
	size_t *size,
	struct content *content,
	pthread_t *thread)
{
	world_open(world, 2, 20);
	server_put(world, "a.txt", 40U * UNIT, 1);
	content_open(world, "a.txt", content);
	content_begin(world, content);
	content_write(content, 0, 40U * UNIT, 2);
	*mine = content_bytes(content, size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 300;
	(void)pthread_mutex_unlock(&spy.lock);
	content_release(world, content, RF_CHANGE_CHANGED, 2000);
	wait_calls(SPY_WRITE, 2);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 9000;
	(void)pthread_mutex_unlock(&spy.lock);
	rf_fake_stall(world->host, 1);
	CHECK(pthread_create(thread, NULL, reader_main, world) == 0);
}

/* The server says nothing for a while in the middle of a send, and nobody else writes. */
static void
test_silent_server(void)
{
	struct world world;
	struct content content;
	pthread_t thread;
	unsigned char *mine;
	size_t size;
	unsigned waiting;
	unsigned blocked;

	silent_start(&world, &mine, &size, &content, &thread);
	pause_ms(5600);
	rf_fake_stall(world.host, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 0;
	(void)pthread_mutex_unlock(&spy.lock);
	(void)pthread_join(thread, NULL);
	CHECK(wait_ended(&world, 1, LONG_MS));
	counts(&world, &waiting, &blocked);
	CHECK(blocked == 0U);
	CHECK(server_is(&world, "a.txt", mine, size));
	CHECK(spy.used_after_failure == 0U);
	free(mine);
	content_close(&content);
	world_close(&world);
	printf("silent in a send: the handle kept, closed after, all sent\n");
}

/* A MODIFY while the sender is in a slow call of the server: answered at once. */
static void
test_take_during_call(void)
{
	static const int ops[] = { SPY_OPEN_FILE, SPY_WRITE, SPY_RESIZE, SPY_FLUSH, SPY_SET_FILE, SPY_LOOK_FILE, SPY_LOOK };
	static const char *const names[] = { "open", "write", "resize", "flush", "set_file", "look_file", "look" };
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct timespec modified;
	unsigned char *mine;
	unsigned char extra[10];
	size_t size;
	unsigned waiting;
	unsigned blocked;
	unsigned op;
	int64_t began;
	int descriptor;
	int before;

	modified.tv_sec = 3000;
	modified.tv_nsec = 0;
	for (op = 0; op < sizeof(ops) / sizeof(ops[0]); op++) {
		before = test_failures;
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 5U * UNIT, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		if (ops[op] == SPY_RESIZE)
			CHECK(ftruncate(content.descriptor, (off_t)(3U * UNIT + 100U)) == 0);
		else if (ops[op] != SPY_LOOK_FILE)
			content_write(&content, 10, 100, 2);
		CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		spy_delay_plan(ops[op], 1, 3000);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		wait_calls(ops[op], 1);
		began = now_ms();
		CHECK(rf_changes_modify(world.changes, joined) == 0);
		CHECK(now_ms() - began < 1000);
		pattern(extra, sizeof(extra), 9);
		CHECK(pwrite(descriptor, extra, sizeof(extra), 20) == (ssize_t)sizeof(extra));
		mine = content_bytes(&content, &size);
		rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &modified, &modified);
		CHECK(wait_ended(&world, 1, LONG_MS));
		counts(&world, &waiting, &blocked);
		CHECK(blocked == 0U);
		CHECK(server_is(&world, "a.txt", mine, size));
		if (test_failures != before)
			fprintf(stderr, "taken during %s\n", names[op]);
		free(mine);
		(void)close(descriptor);
		content_close(&content);
		world_close(&world);
	}
	printf("MODIFY during a slow call: answered at once, then sent\n");
}

/* A close is not given up: the MODIFY waits for it. */
static void
test_take_during_close(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct timespec modified;
	unsigned char *mine;
	size_t size;
	int64_t began;
	int descriptor;

	modified.tv_sec = 3000;
	modified.tv_nsec = 0;
	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 5U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 10, 100, 2);
	CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_delay_plan(SPY_CLOSE_FILE, 1, 2000);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	wait_calls(SPY_CLOSE_FILE, 1);
	began = now_ms();
	CHECK(rf_changes_modify(world.changes, joined) == 0);
	CHECK(now_ms() - began >= 1000);
	mine = content_bytes(&content, &size);
	rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &modified, &modified);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(server_is(&world, "a.txt", mine, size));
	free(mine);
	(void)close(descriptor);
	content_close(&content);
	world_close(&world);
	printf("MODIFY during a close: waits for it\n");
}

/*
 * A truncating open while a send is under way: answered at once.  The new one
 * takes the older one's handle and sends; one nobody used leaves the older one
 * to close its own and go on.
 */
static void
test_truncate_during_call(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	struct rf_version version;
	struct rf_info info;
	struct timespec modified;
	unsigned char fresh[100];
	unsigned char *mine;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	int64_t began;
	int descriptor;
	int used;

	modified.tv_sec = 3000;
	modified.tv_nsec = 0;
	for (used = 0; used < 2; used++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 40U * UNIT, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 0, 40U * UNIT, 2);
		mine = content_bytes(&content, &size);
		server_look(&world, "a.txt", &info);
		rf_version_of(&info, &version);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		spy_delay_plan(SPY_WRITE, 2, 3000);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		wait_calls(SPY_WRITE, 2);
		began = now_ms();
		CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &newer, &descriptor) == 0);
		CHECK(now_ms() - began < 1000);
		if (used != 0) {
			pattern(fresh, sizeof(fresh), 4);
			CHECK(pwrite(descriptor, fresh, sizeof(fresh), 0) == (ssize_t)sizeof(fresh));
			rf_changes_leave(world.changes, newer, RF_CHANGE_CHANGED, &modified, &modified);
		} else {
			rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
		}
		CHECK(wait_ended(&world, 2, LONG_MS));
		counts(&world, &waiting, &blocked);
		CHECK(blocked == 0U);
		if (used != 0)
			CHECK(server_is(&world, "a.txt", fresh, sizeof(fresh)));
		else
			CHECK(server_is(&world, "a.txt", mine, size));
		(void)close(descriptor);
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("truncating open during a send: at once; the new takes over, or the old goes on\n");
}

/* A change blocked while the connection is checked closes its handle all the same. */
static void
test_blocked_left(void)
{
	struct world world;
	struct content content;
	unsigned char *mine;
	size_t size;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 40U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, 40U * UNIT, 2);
	mine = content_bytes(&content, &size);
	spy_plan(SPY_WRITE, 2, SPY_ERRNO, EACCES, 1);
	(void)pthread_mutex_lock(&spy.lock);
	spy.retry_after = SPY_WRITE;
	spy.server = world.server;
	(void)pthread_mutex_unlock(&spy.lock);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(local_holds(&world, mine, size));
	free(mine);
	content_close(&content);
	world_close(&world);
	printf("blocked with a connection being checked: the handle is closed\n");
}

/* A halt during a silence does not wait for the handle. */
static void
test_halt_silent(void)
{
	struct world world;
	struct content content;
	pthread_t thread;
	unsigned char *mine;
	size_t size;
	int64_t until;
	int64_t began;
	int failed;

	silent_start(&world, &mine, &size, &content, &thread);
	until = now_ms() + LONG_MS;
	for (;;) {
		(void)pthread_mutex_lock(&spy.lock);
		failed = spy.write_failed;
		(void)pthread_mutex_unlock(&spy.lock);
		if (failed != 0 || now_ms() >= until)
			break;
		pause_ms(5);
	}
	CHECK(failed != 0);
	pause_ms(200);
	began = now_ms();
	rf_changes_halt(world.changes);
	CHECK(now_ms() - began < 1000);
	world.forgotten = 1;
	rf_fake_stall(world.host, 0);
	(void)pthread_join(thread, NULL);
	CHECK(local_holds(&world, mine, size));
	free(mine);
	content_close(&content);
	world_close(&world);
	printf("halt in a silence: at once\n");
}

/*
 * Waits until newer has taken the handle and no sender has it or the older one
 * it holds, then keeps both from the senders, and notes that handle.  1 when
 * done; 0 when it did not happen in time.
 */
static int
keep_from_senders(
	struct world *world,
	struct rf_change *newer)
{
	int64_t until;
	int done;

	until = now_ms() + LONG_MS;
	for (;;) {
		(void)pthread_mutex_lock(&world->changes->lock);
		done = newer->file != NULL && newer->busy == 0 && newer->over != NULL && newer->over->busy == 0;
		if (done != 0) {
			newer->wanted++;
			newer->over->wanted++;
			(void)pthread_mutex_lock(&spy.lock);
			spy.watched = newer->file;
			(void)pthread_mutex_unlock(&spy.lock);
		}
		(void)pthread_mutex_unlock(&world->changes->lock);
		if (done != 0 || now_ms() >= until)
			return done;
		pause_ms(2);
	}
}

/* Gives the senders back what keep_from_senders held; the test holds no other. */
static void
let_go_to_senders(
	struct world *world)
{
	struct rf_change *change;

	(void)pthread_mutex_lock(&world->changes->lock);
	for (change = world->changes->list; change != NULL; change = change->next) {
		if (change->wanted != 0)
			change->wanted--;
	}
	(void)pthread_cond_broadcast(&world->changes->wake);
	(void)pthread_mutex_unlock(&world->changes->lock);
}

/*
 * A truncating open that took the older one's handle, to send for an fsync,
 * and then is thrown away as unused: the older one goes on and knows its own
 * writing, whether the handle was closed (silent 0) or not yet (silent 1).
 */
static void
test_unused_takes_over(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	struct rf_version version;
	struct fsync_result result;
	pthread_t thread;
	unsigned char *mine;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	int descriptor;
	int silent;
	unsigned closes;

	closes = 0;
	for (silent = 0; silent < 2; silent++) {
		if (silent != 0) {
			/* A silence seen soon, so that no close is sent to the silent server. */
			world_silence_ms = 500;
			silent_start(&world, &mine, &size, &content, &thread);
			world_silence_ms = 0;
			version = content.copy->version;
			pause_ms(5600);
			closes = spy_calls(SPY_CLOSE_FILE);
		} else {
			world_open(&world, 2, 20);
			server_put(&world, "a.txt", 40U * UNIT, 1);
			content_open(&world, "a.txt", &content);
			content_begin(&world, &content);
			content_write(&content, 0, 40U * UNIT, 2);
			mine = content_bytes(&content, &size);
			version = content.copy->version;
			spy_plan(0, 0, SPY_PASS, 0, 0);
			spy_delay_plan(SPY_WRITE, 2, 3000);
			content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
			wait_calls(SPY_WRITE, 2);
		}
		CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &newer, &descriptor) == 0);

		/* The newer one takes the handle; its own open is then refused, or the server is silent. */
		if (silent == 0)
			spy_plan(SPY_OPEN_FILE, 1, SPY_ERRNO, EACCES, 0);
		result_open(&result);
		rf_changes_sync(world.changes, newer, result_done, &result);
		if (silent == 0) {
			CHECK(result_wait(&result, LONG_MS) == EACCES);
			CHECK(spy_calls(SPY_CLOSE_FILE) >= 1U);
		} else {
			/*
			 * The newer one still has the handle, not closed.  Both are
			 * kept from the senders until the newer one is thrown away: a
			 * round that only looks at the silent server would otherwise
			 * now and then be under way just then.
			 */
			CHECK(keep_from_senders(&world, newer));
			CHECK(spy_calls(SPY_CLOSE_FILE) == closes);
		}
		rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
		if (silent != 0)
			let_go_to_senders(&world);
		CHECK(result_wait(&result, LONG_MS) == (silent == 0 ? EACCES : EIO));
		if (silent != 0) {
			rf_fake_stall(world.host, 0);
			(void)pthread_mutex_lock(&spy.lock);
			spy.write_delay_ms = 0;
			(void)pthread_mutex_unlock(&spy.lock);
			(void)pthread_join(thread, NULL);
		}
		CHECK(wait_ended(&world, 2, LONG_MS));
		counts(&world, &waiting, &blocked);
		CHECK(blocked == 0U);
		CHECK(server_is(&world, "a.txt", mine, size));
		if (silent != 0) {
			(void)pthread_mutex_lock(&spy.lock);
			CHECK(spy.watched_closes == 1U);
			(void)pthread_mutex_unlock(&spy.lock);
		}
		(void)close(descriptor);
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("a truncating open thrown away after it took the handle: the older one goes on\n");
}

/*
 * A release is in its second write when a truncating open takes the file and
 * its handle.
 */
static void
taken_begin(
	struct world *world,
	struct content *content,
	unsigned char **mine,
	size_t *size,
	struct rf_change **newer,
	int *descriptor)
{
	struct rf_version version;

	world_open(world, 2, 20);
	server_put(world, "a.txt", 40U * UNIT, 1);
	content_open(world, "a.txt", content);
	content_begin(world, content);
	content_write(content, 0, 40U * UNIT, 2);
	*mine = content_bytes(content, size);
	version = content->copy->version;
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_delay_plan(SPY_WRITE, 2, 3000);
	content_release(world, content, RF_CHANGE_CHANGED, 2000);
	wait_calls(SPY_WRITE, 2);
	CHECK(rf_changes_begin_empty(world->changes, NODE, "a.txt", &version, newer, descriptor) == 0);
}

/*
 * Another client writes after the newer one closed the handle it took: the
 * newer one is thrown away, and the older one still finds the other's writing.
 */
static void
test_unused_after_theirs(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	struct fsync_result result;
	unsigned char *mine;
	size_t size;
	int descriptor;

	taken_begin(&world, &content, &mine, &size, &newer, &descriptor);
	theirs_size = 100000;
	spy_before(SPY_OPEN_FILE, spy_calls(SPY_OPEN_FILE) + 1U, write_as_theirs);
	result_open(&result);
	rf_changes_sync(world.changes, newer, result_done, &result);
	CHECK(result_wait(&result, LONG_MS) != 0);
	CHECK(spy_calls(SPY_CLOSE_FILE) >= 1U);
	rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
	CHECK(wait_ended(&world, 1, LONG_MS));
	CHECK(wait_blocked(&world, 1, LONG_MS));
	CHECK(theirs_is(&world, "a.txt", theirs_size));
	CHECK(local_holds(&world, mine, size));
	CHECK(ended_count(&world) == 1U);
	(void)close(descriptor);
	free(mine);
	content_close(&content);
	world_close(&world);
	printf("thrown away after another wrote: the other's writing stays, the older one blocked\n");
}

/*
 * The older one's version is not the server's when it goes on: the file is
 * compared, so it goes on when only its own writing is there, and stops when
 * another wrote bytes of the same length.
 */
static void
test_unused_after_older_learned(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	struct rf_change *older;
	struct fsync_result result;
	unsigned char *mine;
	size_t size;
	int descriptor;
	int another;

	for (another = 0; another < 2; another++) {
		taken_begin(&world, &content, &mine, &size, &newer, &descriptor);
		spy_plan(SPY_OPEN_FILE, 1, SPY_ERRNO, EACCES, 0);
		result_open(&result);
		rf_changes_sync(world.changes, newer, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == EACCES);
		CHECK(spy_calls(SPY_CLOSE_FILE) >= 1U);

		(void)pthread_mutex_lock(&world.changes->lock);
		older = newer->over;
		older->edit->seen.size++;
		(void)pthread_mutex_unlock(&world.changes->lock);
		if (another != 0)
			theirs_put(world.host, "a.txt", 40U * UNIT);

		rf_changes_leave(world.changes, newer, RF_CHANGE_UNUSED, NULL, NULL);
		if (another == 0) {
			/* Compared and found the change's own, so it goes on: before, a version not seen stopped it. */
			CHECK(wait_ended(&world, 2, LONG_MS));
			CHECK(server_is(&world, "a.txt", mine, size));
			CHECK(edit_files(&world) == 0U);
		} else {
			CHECK(wait_ended(&world, 1, LONG_MS));
			CHECK(wait_blocked(&world, 1, LONG_MS));
			CHECK(theirs_is(&world, "a.txt", 40U * UNIT));
			CHECK(local_holds(&world, mine, size));
		}
		(void)close(descriptor);
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("thrown away after the older one's version changed: its own goes on, another's stops it\n");
}

/*
 * A silence that no other call shows until the sender's close gave up too: the
 * version may be lost, and then the change is refused and keeps its bytes.
 */
static void
test_silent_long(void)
{
	struct world world;
	struct content content;
	pthread_t thread;
	unsigned char *mine;
	size_t size;
	unsigned waiting;
	unsigned blocked;
	int64_t until;

	world_silence_ms = 60000;
	silent_start(&world, &mine, &size, &content, &thread);
	world_silence_ms = 0;
	pause_ms(11500);
	rf_fake_stall(world.host, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 0;
	(void)pthread_mutex_unlock(&spy.lock);
	(void)pthread_join(thread, NULL);
	until = now_ms() + LONG_MS;
	blocked = 0;
	while (ended_count(&world) == 0U && blocked == 0U && now_ms() < until) {
		pause_ms(20);
		counts(&world, &waiting, &blocked);
	}
	if (blocked != 0U) {
		CHECK(local_holds(&world, mine, size));
		printf("silent past two patiences: refused, the bytes kept\n");
	} else {
		CHECK(ended_count(&world) == 1U);
		CHECK(server_is(&world, "a.txt", mine, size));
		printf("silent past two patiences: all sent\n");
	}
	free(mine);
	content_close(&content);
	world_close(&world);
}

/*
 * Waits until a change is blocked and no sender has any, so that what its
 * round did after blocking it is done.
 */
static int
wait_stopped(
	struct world *world)
{
	struct rf_change *change;
	unsigned waiting;
	unsigned blocked;
	int64_t until;
	int busy;

	until = now_ms() + LONG_MS;
	for (;;) {
		counts(world, &waiting, &blocked);
		busy = 0;
		(void)pthread_mutex_lock(&world->changes->lock);
		for (change = world->changes->list; change != NULL; change = change->next) {
			if (change->busy != 0)
				busy = 1;
		}
		(void)pthread_mutex_unlock(&world->changes->lock);
		if (blocked != 0 && busy == 0)
			return 1;
		if (now_ms() >= until)
			return 0;
		pause_ms(2);
	}
}

/* 1 when the change the node has is blocked with error. */
static int
stopped_with(
	struct world *world,
	int error)
{
	struct rf_change *change;
	int found;

	found = 0;
	(void)pthread_mutex_lock(&world->changes->lock);
	for (change = world->changes->list; change != NULL; change = change->next) {
		if (change->held_by == NULL && change->blocked == error)
			found = 1;
	}
	(void)pthread_mutex_unlock(&world->changes->lock);
	return found;
}

static size_t
server_length(
	struct world *world,
	const char *path)
{
	void *there;
	size_t length;

	there = NULL;
	length = 0;
	if (rf_fake_get(world->host, path, &there, &length) != 0)
		return 0;
	free(there);
	return length;
}

/* 1 when the server's file begins with these bytes. */
static int
server_starts(
	struct world *world,
	const char *path,
	const unsigned char *bytes,
	size_t size)
{
	void *there;
	size_t length;
	int same;

	there = NULL;
	length = 0;
	if (rf_fake_get(world->host, path, &there, &length) != 0)
		return 0;
	same = length >= size && memcmp(there, bytes, size) == 0;
	free(there);
	return same;
}

/* Another client appends 5000 bytes of its own far past the end. */
static void
append_far(
	void *server)
{
	theirs_change(server, "a.txt", 100U * UNIT, 5000, 0);
}

/* 1 when the 5000 bytes another appended at offset are still there, and nothing was cut after them. */
static int
tail_there(
	struct world *world,
	const char *path,
	size_t offset)
{
	unsigned char tail[5000];
	unsigned char *there;
	void *bytes;
	size_t length;
	int same;

	bytes = NULL;
	length = 0;
	if (rf_fake_get(world->host, path, &bytes, &length) != 0)
		return 0;
	there = bytes;
	pattern(tail, sizeof(tail), 77);
	same = length == offset + sizeof(tail) && memcmp(there + offset, tail, sizeof(tail)) == 0;
	free(bytes);
	return same;
}

/*
 * A file that grows past the room of the server: what the server had stays as
 * it was, size too, and the whole new file stays here, until there is room.
 */
static void
test_no_room(void)
{
	static const struct {
		size_t old;
		uint64_t room;
		int partial;
	} cases[] = {
		{ 40U * UNIT, 0, 0 },
		{ 40U * UNIT, 10U * UNIT, 1 },
		{ 100000, 0, 0 },
		{ 100000, 5U * UNIT, 1 },
	};
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_fake_plan plan;
	struct rf_info info;
	struct fsync_result result;
	unsigned char *old;
	unsigned char *mine;
	size_t size;
	int descriptor;
	unsigned which;

	for (which = 0; which < sizeof(cases) / sizeof(cases[0]); which++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", cases[which].old, 1);
		old = malloc(cases[which].old);
		if (old == NULL)
			exit(2);
		pattern(old, cases[which].old, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 0, 80U * UNIT, 2);
		mine = content_bytes(&content, &size);
		CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
		server_plain(&plan);
		plan.room = cases[which].room;
		plan.partial = cases[which].partial;
		rf_fake_set(world.host, &plan);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(wait_stopped(&world));
		CHECK(stopped_with(&world, ENOSPC));
		CHECK(server_is(&world, "a.txt", old, cases[which].old));
		CHECK(record_says(&world, "sending 0"));
		CHECK(local_holds(&world, mine, size));

		/* Asked again with no more room, it stops the same way and leaves the same. */
		result_open(&result);
		rf_changes_sync(world.changes, joined, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == ENOSPC);
		CHECK(wait_stopped(&world));
		CHECK(server_is(&world, "a.txt", old, cases[which].old));
		CHECK(ended_count(&world) == 0U);
		free(mine);

		/* With room, the next save is sent whole. */
		server_plain(&plan);
		rf_fake_set(world.host, &plan);
		CHECK(rf_changes_modify(world.changes, joined) == 0);
		content_write(&content, 10, 100, 3);
		mine = content_bytes(&content, &size);
		rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &info.modified, &info.changed);
		CHECK(wait_ended(&world, 1, LONG_MS));
		CHECK(server_is(&world, "a.txt", mine, size));
		free(mine);
		free(old);
		(void)close(descriptor);
		content_close(&content);
		world_close(&world);
	}
	printf("no room for what a file grew by: the server's file as it was, then sent with room\n");
}

/*
 * The room ends while another appended past what is sent, before the next
 * write or before the server's file is asked about: nothing is cut off.
 */
static void
test_no_room_appended(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	struct fsync_result result;
	unsigned char *mine;
	size_t size;
	int descriptor;
	int look;

	for (look = 0; look < 2; look++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 40U * UNIT, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 0, 80U * UNIT, 2);
		mine = content_bytes(&content, &size);
		CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
		spy_plan(SPY_WRITE, 2, SPY_ERRNO, ENOSPC, 0);
		if (look != 0)
			spy_before(SPY_LOOK_FILE, 2, append_far);
		else
			spy_before(SPY_WRITE, 2, append_far);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		CHECK(wait_stopped(&world));
		CHECK(stopped_with(&world, ESTALE));
		CHECK(spy_calls(SPY_RESIZE) == 0U);
		CHECK(tail_there(&world, "a.txt", 100U * UNIT));
		CHECK(record_says(&world, "sending 1"));
		CHECK(local_holds(&world, mine, size));

		/* Asked again, it is found to be another's. */
		result_open(&result);
		rf_changes_sync(world.changes, joined, result_done, &result);
		CHECK(result_wait(&result, LONG_MS) == EIO);
		CHECK(wait_stopped(&world));
		CHECK(spy_calls(SPY_RESIZE) == 0U);
		CHECK(tail_there(&world, "a.txt", 100U * UNIT));
		rf_changes_leave(world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
		(void)close(descriptor);
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("no room after another appended: nothing cut off\n");
}

/* The growth fits, and a write over what was there is refused: nothing is cut off, a part stays. */
static void
test_no_room_overwriting(void)
{
	struct world world;
	struct content content;
	unsigned char *old;
	unsigned char *mine;
	size_t size;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 40U * UNIT, 1);
	old = malloc(40U * UNIT);
	if (old == NULL)
		exit(2);
	pattern(old, 40U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, 80U * UNIT, 2);
	mine = content_bytes(&content, &size);
	spy_plan(SPY_WRITE, 4, SPY_ERRNO, ENOSPC, 0);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_stopped(&world));
	CHECK(stopped_with(&world, ENOSPC));
	CHECK(spy_calls(SPY_RESIZE) == 0U);
	CHECK(server_length(&world, "a.txt") == 80U * UNIT);
	CHECK(server_starts(&world, "a.txt", old, 40U * UNIT));
	CHECK(record_says(&world, "sending 1"));
	CHECK(local_holds(&world, mine, size));
	free(mine);
	free(old);
	content_close(&content);
	world_close(&world);
	printf("no room over what was there: the grown file is left as it is\n");
}

/*
 * The sending of the growth stopped goes on from what the server has: after a
 * cut before anything arrived, and after giving way to a write.  A cut after
 * bytes arrived loses the version told, and the change stops.
 */
static void
test_grown_resumed(void)
{
	struct world world;
	struct content content;
	struct rf_change *joined;
	struct rf_info info;
	unsigned char *mine;
	size_t size;
	int descriptor;
	int which;

	for (which = 0; which < 4; which++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 40U * UNIT, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 0, 80U * UNIT, 2);
		CHECK(rf_changes_join(world.changes, NODE, &joined, &info, &descriptor) == 0);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		if (which == 0) {
			spy_plan(SPY_WRITE, 1, SPY_CUT_BEFORE, 0, 0);
		} else if (which == 1) {
			(void)pthread_mutex_lock(&spy.lock);
			spy.write_delay_ms = 300;
			(void)pthread_mutex_unlock(&spy.lock);
		} else {
			spy_plan(SPY_WRITE, 2, SPY_CUT_AFTER, 0, 0);
			/* Another writes, at the length the two writes left, before the file is opened again. */
			if (which == 3) {
				theirs_size = 72U * UNIT;
				spy_before(SPY_OPEN_FILE, 2, write_as_theirs);
			}
		}
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		if (which == 1) {
			wait_calls(SPY_WRITE, 2);
			CHECK(rf_changes_modify(world.changes, joined) == 0);
			(void)pthread_mutex_lock(&spy.lock);
			spy.write_delay_ms = 0;
			(void)pthread_mutex_unlock(&spy.lock);
		} else {
			CHECK(rf_changes_modify(world.changes, joined) == 0);
		}
		content_write(&content, 10, 100, 3);
		mine = content_bytes(&content, &size);
		rf_changes_leave(world.changes, joined, RF_CHANGE_CHANGED, &info.modified, &info.changed);
		if (which == 3) {
			CHECK(wait_stopped(&world));
			CHECK(stopped_with(&world, ESTALE));
			CHECK(spy_calls(SPY_RESIZE) == 0U);
			CHECK(theirs_is(&world, "a.txt", 72U * UNIT));
			CHECK(local_holds(&world, mine, size));
		} else if (which == 2) {
			/* The answer of the second write is lost: the file is compared and goes on; before, it stopped. */
			CHECK(wait_ended(&world, 1, LONG_MS));
			CHECK(spy_calls(SPY_RESIZE) == 0U);
			CHECK(server_is(&world, "a.txt", mine, size));
		} else {
			CHECK(wait_ended(&world, 1, LONG_MS));
			CHECK(server_is(&world, "a.txt", mine, size));
			(void)pthread_mutex_lock(&spy.lock);
			CHECK(spy.write_offset[0] == 40U * UNIT);
			CHECK(spy.write_offset[1] == (which == 0 ? 40U * UNIT : 56U * UNIT));
			CHECK(which == 0 || spy.write_offset[2] == 56U * UNIT);
			(void)pthread_mutex_unlock(&spy.lock);
		}
		(void)close(descriptor);
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("the growth stopped: sent on from the server's end; a lost answer is compared, another's write stops it\n");
}

/*
 * The room ends while a file is sent as it grows: once closed it stops, and the
 * server has the file as it was before it grew.
 */
static void
test_grown_refused(void)
{
	struct world world;
	struct content content;
	struct rf_fake_plan plan;
	unsigned char *old;
	unsigned char *mine;
	size_t size;

	world_open(&world, 2, 20);
	world_stop(&world);
	world.grow_ms = 50;
	world_start(&world);
	server_put(&world, "a.txt", 40U * UNIT, 1);
	old = malloc(40U * UNIT);
	if (old == NULL)
		exit(2);
	pattern(old, 40U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	server_plain(&plan);
	plan.room = 10U * UNIT;
	plan.partial = 1;
	rf_fake_set(world.host, &plan);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	content_begin(&world, &content);
	content_write(&content, 0, 80U * UNIT, 2);
	mine = content_bytes(&content, &size);
	wait_calls(SPY_WRITE, 2);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_stopped(&world));
	CHECK(stopped_with(&world, ENOSPC));
	CHECK(server_is(&world, "a.txt", old, 40U * UNIT));
	CHECK(record_says(&world, "sending 0"));
	CHECK(local_holds(&world, mine, size));
	free(mine);
	free(old);
	content_close(&content);
	world_close(&world);
	printf("no room while a file grows: the server's file as it was before\n");
}

/* The growth is answered EIO every time: tried three times more, then stopped with the server as it was. */
static void
test_grown_eio(void)
{
	struct world world;
	struct content content;
	unsigned char *old;
	unsigned char *mine;
	size_t size;

	world_open(&world, 2, 5);
	server_put(&world, "a.txt", 40U * UNIT, 1);
	old = malloc(40U * UNIT);
	if (old == NULL)
		exit(2);
	pattern(old, 40U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, 80U * UNIT, 2);
	mine = content_bytes(&content, &size);
	spy_plan(SPY_WRITE, 2, SPY_ERRNO, EIO, 1);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_stopped(&world));
	CHECK(stopped_with(&world, EIO));
	CHECK(spy_calls(SPY_RESIZE) == 1U);
	CHECK(server_is(&world, "a.txt", old, 40U * UNIT));
	CHECK(record_says(&world, "sending 0"));
	CHECK(local_holds(&world, mine, size));
	free(mine);
	free(old);
	content_close(&content);
	world_close(&world);
	printf("EIO for the growth: tried again, then the server's file as it was\n");
}

/*
 * A flush that is late does not send the bytes again; one that fails sends all
 * of them again.
 */
static void
test_flush_late(void)
{
	struct world world;
	struct content content;
	unsigned char *mine;
	size_t size;
	unsigned writes;
	int failing;

	for (failing = 0; failing < 2; failing++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 4U * UNIT, 1);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 0, 4U * UNIT, 2);
		mine = content_bytes(&content, &size);
		if (failing != 0)
			spy_plan(SPY_FLUSH, 1, SPY_ERRNO, EIO, 0);
		else
			spy_plan(SPY_FLUSH, 1, SPY_ERRNO, ETIMEDOUT, 1);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		if (failing != 0) {
			CHECK(wait_ended(&world, 1, LONG_MS));
			(void)pthread_mutex_lock(&spy.lock);
			writes = spy.writes;
			(void)pthread_mutex_unlock(&spy.lock);
			CHECK(writes == 2U);
		} else {
			wait_calls(SPY_FLUSH, 3);
			(void)pthread_mutex_lock(&spy.lock);
			writes = spy.writes;
			(void)pthread_mutex_unlock(&spy.lock);
			CHECK(writes == 1U);
			spy_plan(0, 0, SPY_PASS, 0, 0);
			CHECK(wait_ended(&world, 1, LONG_MS));
			(void)pthread_mutex_lock(&spy.lock);
			writes = spy.writes;
			(void)pthread_mutex_unlock(&spy.lock);
			CHECK(writes == 0U);
		}
		CHECK(server_is(&world, "a.txt", mine, size));
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("a late flush: asked again, the bytes not sent again; a failed one: all sent again\n");
}

/*
 * A file that shrinks while another appends to the server's: the file is not
 * cut, and the other's end stays.
 */
static void
test_shrink_appended(void)
{
	struct world world;
	struct content content;
	unsigned char *mine;
	size_t size;

	world_open(&world, 2, 20);
	server_put(&world, "a.txt", 40U * UNIT, 1);
	content_open(&world, "a.txt", &content);
	content_begin(&world, &content);
	content_write(&content, 0, 20U * UNIT, 2);
	CHECK(ftruncate(content.descriptor, (off_t)(20U * UNIT)) == 0);
	mine = content_bytes(&content, &size);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_before(SPY_LOOK_FILE, 1, append_far);
	content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
	CHECK(wait_stopped(&world));
	CHECK(stopped_with(&world, ESTALE));
	CHECK(spy_calls(SPY_RESIZE) == 0U);
	CHECK(tail_there(&world, "a.txt", 100U * UNIT));
	CHECK(local_holds(&world, mine, size));
	free(mine);
	content_close(&content);
	world_close(&world);
	printf("another appends while a file shrinks: not cut\n");
}

/*
 * A truncating open takes over the handle of a growing file under way, and
 * finds no room: the server's file is cut back through its own handle, opened
 * after the one taken over was closed.  When another appended meanwhile,
 * nothing is cut.
 */
static void
test_taken_over_restore(void)
{
	struct world world;
	struct content content;
	struct rf_change *newer;
	struct rf_fake_plan plan;
	struct rf_info info;
	struct rf_version version;
	unsigned char *old;
	unsigned char *mine;
	int descriptor;
	int other;

	for (other = 0; other < 2; other++) {
		world_open(&world, 2, 20);
		server_put(&world, "a.txt", 40U * UNIT, 1);
		old = malloc(40U * UNIT);
		mine = malloc(80U * UNIT);
		if (old == NULL || mine == NULL)
			exit(2);
		pattern(old, 40U * UNIT, 1);
		pattern(mine, 80U * UNIT, 3);
		server_look(&world, "a.txt", &info);
		rf_version_of(&info, &version);
		content_open(&world, "a.txt", &content);
		content_begin(&world, &content);
		content_write(&content, 0, 80U * UNIT, 2);
		spy_plan(0, 0, SPY_PASS, 0, 0);
		(void)pthread_mutex_lock(&spy.lock);
		spy.write_delay_ms = 300;
		(void)pthread_mutex_unlock(&spy.lock);
		content_release(&world, &content, RF_CHANGE_CHANGED, 2000);
		wait_calls(SPY_WRITE, 2);
		(void)pthread_mutex_lock(&spy.lock);
		spy.watched = spy.last_file;
		spy.watched_closes = 0;
		spy.write_delay_ms = 0;
		(void)pthread_mutex_unlock(&spy.lock);
		if (other != 0)
			spy_before(SPY_CLOSE_FILE, 1, append_far);
		CHECK(rf_changes_begin_empty(world.changes, NODE, "a.txt", &version, &newer, &descriptor) == 0);
		CHECK(pwrite(descriptor, mine, 80U * UNIT, 0) == (ssize_t)(80U * UNIT));
		/* Another's append needs room; without it the growth is refused. */
		server_plain(&plan);
		if (other == 0)
			plan.room = 0;
		rf_fake_set(world.host, &plan);
		rf_changes_leave(world.changes, newer, RF_CHANGE_CHANGED, &info.modified, &info.changed);
		CHECK(wait_stopped(&world));
		if (other != 0) {
			CHECK(stopped_with(&world, ESTALE));
			CHECK(spy_calls(SPY_RESIZE) == 0U);
			CHECK(tail_there(&world, "a.txt", 100U * UNIT));
		} else {
			CHECK(stopped_with(&world, ENOSPC));
			CHECK(spy_calls(SPY_RESIZE) == 1U);
			(void)pthread_mutex_lock(&spy.lock);
			CHECK(spy.closes_before_resize == 1U);
			(void)pthread_mutex_unlock(&spy.lock);
			CHECK(server_is(&world, "a.txt", old, 40U * UNIT));
		}
		CHECK(local_holds(&world, mine, 80U * UNIT));
		(void)close(descriptor);
		free(old);
		free(mine);
		content_close(&content);
		world_close(&world);
	}
	printf("no room for a truncating open over a growing file: cut back only through its own handle\n");
}

/* A flush waits longer for more bytes, up to ten minutes. */
static void
test_flush_wait(void)
{
	static struct rf_changes changes;
	static struct rf_change change;

	changes.options.patience_ms = 20000;
	change.loose = 0;
	CHECK(rf_change_flush_ms(&changes, &change) == 20000);
	change.loose = 5U * 1024U * 1024U + 512U * 1024U;
	CHECK(rf_change_flush_ms(&changes, &change) == 25500);
	change.loose = 1024U * 1024U * 1024U;
	CHECK(rf_change_flush_ms(&changes, &change) == 600000);
	printf("a flush: longer for more bytes, at most ten minutes\n");
}

/*
 * A change cut off while it is sent goes on when the connection comes back,
 * if all the server has is the change's own; else it stops and leaves what
 * another wrote.  A scene holds one such change and the bytes it should end
 * with.
 */

/* Opens a world with a file of base bytes on the server, and the program's copy of it. */
static void
scene_open(
	struct scene *scene,
	size_t base)
{
	struct rf_info info;

	memset(scene, 0, sizeof(*scene));
	world_open(&scene->world, 2, 5);
	server_put(&scene->world, "a.txt", base, 1);
	server_look(&scene->world, "a.txt", &info);
	rf_version_of(&info, &scene->seen);
	content_open(&scene->world, "a.txt", &scene->content);
}

static void
scene_close(
	struct scene *scene)
{
	free(scene->mine);
	content_close(&scene->content);
	world_close(&scene->world);
}

/*
 * Writes a save on a descriptor: the file becomes size bytes, what it grows by
 * is of seed, and then all of it, or 100 bytes at three places, is of seed.
 */
static void
scene_write(
	int descriptor,
	size_t size,
	unsigned seed,
	int whole)
{
	unsigned char *bytes;
	struct stat status;
	size_t places[3];
	size_t length;
	size_t old;
	unsigned place;

	if (fstat(descriptor, &status) != 0)
		exit(2);
	old = (size_t)status.st_size;
	bytes = malloc(size + 1U);
	if (bytes == NULL)
		exit(2);
	pattern(bytes, size, seed);
	CHECK(ftruncate(descriptor, (off_t)size) == 0);
	if (size > old)
		CHECK(pwrite(descriptor, bytes + old, size - old, (off_t)old) == (ssize_t)(size - old));
	if (whole != 0 && size != 0) {
		CHECK(pwrite(descriptor, bytes, size, 0) == (ssize_t)size);
	} else if (whole == 0) {
		places[0] = 10;
		places[1] = size / 2U;
		places[2] = size > 200U ? size - 200U : 0;
		for (place = 0; place < 3U; place++) {
			if (places[place] >= size)
				continue;
			length = size - places[place] < 100U ? size - places[place] : 100U;
			CHECK(pwrite(descriptor, bytes + places[place], length, (off_t)places[place]) == (ssize_t)length);
		}
	}
	free(bytes);
}

/* The bytes of a descriptor become what the scene should end with. */
static void
scene_keep(
	struct scene *scene,
	int descriptor)
{
	struct content content;

	content.descriptor = descriptor;
	free(scene->mine);
	scene->mine = content_bytes(&content, &scene->size);
}

/* The first save of the program's own copy, released. */
static void
scene_first(
	struct scene *scene,
	size_t size,
	unsigned seed,
	int whole)
{
	content_begin(&scene->world, &scene->content);
	scene_write(scene->content.descriptor, size, seed, whole);
	scene_keep(scene, scene->content.descriptor);
	content_release(&scene->world, &scene->content, RF_CHANGE_CHANGED, 2000);
}

/* A first save that replaces the file: an open with O_TRUNC, written and released. */
static void
scene_whole(
	struct scene *scene,
	size_t size,
	unsigned seed)
{
	struct rf_change *change;
	int descriptor;

	CHECK(rf_changes_begin_empty(scene->world.changes, NODE, "a.txt", &scene->seen, &change, &descriptor) == 0);
	scene_write(descriptor, size, seed, 1);
	scene_keep(scene, descriptor);
	empty_release(&scene->world, change, descriptor);
}

/* Saves again in place; 0 when the change has ended. */
static int
scene_again(
	struct scene *scene,
	size_t size,
	unsigned seed,
	int whole)
{
	struct rf_change *joined;
	struct rf_info info;
	struct timespec modified;
	int descriptor;
	int error;

	error = rf_changes_join(scene->world.changes, NODE, &joined, &info, &descriptor);
	if (error != 0)
		return 0;
	CHECK(rf_changes_modify(scene->world.changes, joined) == 0);
	scene_write(descriptor, size, seed, whole);
	scene_keep(scene, descriptor);
	modified.tv_sec = 4000;
	modified.tv_nsec = 0;
	rf_changes_leave(scene->world.changes, joined, RF_CHANGE_CHANGED, &modified, &modified);
	(void)close(descriptor);
	return 1;
}

/* Saves again with an open with O_TRUNC over the change there is; 0 when it has ended. */
static int
scene_over(
	struct scene *scene,
	size_t size,
	unsigned seed)
{
	struct rf_change *joined;
	struct rf_info info;
	int descriptor;
	int error;

	/* Joined first, so that it cannot end while the new one begins. */
	error = rf_changes_join(scene->world.changes, NODE, &joined, &info, &descriptor);
	if (error != 0)
		return 0;
	scene_whole(scene, size, seed);
	rf_changes_leave(scene->world.changes, joined, RF_CHANGE_SAME, NULL, NULL);
	(void)close(descriptor);
	return 1;
}

/* The next planned cut: the n-th call of an operation from now, leaving the server away. */
static void
scene_cut(
	int op,
	unsigned nth,
	int mode)
{
	spy_plan(op, nth, mode, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.away = 1;
	(void)pthread_mutex_unlock(&spy.lock);
}

/* A cut in the middle of a write: the requests of size request marked in requests are done. */
static void
scene_cut_part(
	unsigned nth,
	uint64_t request,
	uint64_t requests)
{
	scene_cut(SPY_WRITE, nth, SPY_PART);
	(void)pthread_mutex_lock(&spy.lock);
	spy.part_request = request;
	spy.part_requests = requests;
	(void)pthread_mutex_unlock(&spy.lock);
}

/* Waits for the planned cut; 0 when the change ended or stopped without it. */
static int
scene_offline(
	struct scene *scene)
{
	unsigned waiting;
	unsigned blocked;
	unsigned cuts;
	int64_t until;

	until = now_ms() + SCENE_MS;
	while (now_ms() < until) {
		(void)pthread_mutex_lock(&spy.lock);
		cuts = spy.cuts;
		(void)pthread_mutex_unlock(&spy.lock);
		if (cuts != 0)
			return 1;
		counts(&scene->world, &waiting, &blocked);
		if (blocked != 0 || edit_files(&scene->world) == 0U)
			return 0;
		pause_ms(2);
	}
	return 0;
}

/* The server comes back. */
static void
scene_back(
	struct scene *scene)
{
	server_back(&scene->world);
}

/* Waits until the change is gone, 0, or stopped, 1; -1 when neither comes. */
static int
scene_settle(
	struct scene *scene)
{
	unsigned waiting;
	unsigned blocked;
	int64_t until;

	until = now_ms() + SCENE_MS;
	for (;;) {
		if (edit_files(&scene->world) == 0U)
			return 0;
		counts(&scene->world, &waiting, &blocked);
		if (blocked != 0) {
			pause_ms(100);
			counts(&scene->world, &waiting, &blocked);
			if (blocked != 0)
				return 1;
		}
		if (now_ms() >= until)
			return -1;
		pause_ms(5);
	}
}

/* The errno the change is stopped by; 0: none. */
static int
scene_error(
	struct scene *scene)
{
	struct listed listed;
	unsigned index;

	list_changes(&scene->world, &listed);
	for (index = 0; index < listed.count && index < 4U; index++) {
		if (listed.states[index].error != 0)
			return listed.states[index].error;
	}
	return 0;
}

/* The change ends, with the server holding the last save. */
static void
scene_done(
	struct scene *scene,
	const char *name)
{
	int settled;
	int good;

	settled = scene_settle(scene);
	good = settled == 0 && server_is(&scene->world, "a.txt", scene->mine, scene->size);
	CHECK(good);
	if (good == 0)
		fprintf(stderr, "cut: %s (%s): settled %d errno %d\n", name, kind->name, settled, settled == 0 ? 0 : scene_error(scene));
}

/* The change stops as another's writing, the server holding what there was before it came back. */
static void
scene_blocked(
	struct scene *scene,
	const char *name,
	const unsigned char *there,
	size_t length)
{
	int settled;
	int good;

	settled = scene_settle(scene);
	good = settled == 1 && scene_error(scene) == ESTALE;
	if (good != 0) {
		pause_ms(100);
		good = server_is(&scene->world, "a.txt", there, length) && local_holds(&scene->world, scene->mine, scene->size);
	}
	CHECK(good);
	if (good == 0)
		fprintf(stderr, "cut: %s (%s): settled %d errno %d\n", name, kind->name, settled, scene_error(scene));
}

/* The bytes of the server's file now; the caller frees them. */
static unsigned char *
scene_server(
	struct scene *scene,
	size_t *length)
{
	void *there;

	there = NULL;
	*length = 0;
	CHECK(rf_fake_get(scene->world.host, "a.txt", &there, length) == 0);
	return there;
}

/* Another client puts length bytes at the name. */
static void
scene_theirs_put(
	struct scene *scene,
	const unsigned char *bytes,
	size_t length)
{
	static int64_t second = 2000000;

	CHECK(rf_fake_put(scene->world.host, "a.txt", bytes, length, 0644, ++second) == 0);
}

/*
 * Another client changes the byte at place to one that neither the server nor
 * the local file has, nor the original.
 */
static void
scene_theirs_byte(
	struct scene *scene,
	size_t place)
{
	unsigned char *bytes;
	unsigned char *original;
	unsigned value;
	size_t length;

	bytes = scene_server(scene, &length);
	CHECK(place < length);
	original = malloc(length + 1U);
	if (original == NULL)
		exit(2);
	pattern(original, length, 1);
	for (value = 1; value < 256U; value++) {
		if (value != bytes[place] && value != original[place] && (place >= scene->size || value != scene->mine[place]))
			break;
	}
	bytes[place] = (unsigned char)value;
	scene_theirs_put(scene, bytes, length);
	free(original);
	free(bytes);
}

/* Another client makes the file size bytes long, appending bytes of its own. */
static void
scene_theirs_size(
	struct scene *scene,
	size_t size)
{
	unsigned char *bytes;
	unsigned char *made;
	size_t length;

	bytes = scene_server(scene, &length);
	made = malloc(size + 1U);
	if (made == NULL)
		exit(2);
	pattern(made, size, 77);
	memcpy(made, bytes, length < size ? length : size);
	scene_theirs_put(scene, made, size);
	free(made);
	free(bytes);
}

/* Scenes 1 and 2: a lost answer, or a call that did not arrive. */
static void
test_cut_answer(void)
{
	static const struct {
		const char *name;
		size_t base;
		size_t size;
		int op;
		unsigned nth;
		int mode;
	} cases[] = {
		{ "answer of the second write", 40U * UNIT - 100U, 40U * UNIT - 100U, SPY_WRITE, 2, SPY_CUT_AFTER },
		{ "second write not arrived", 40U * UNIT - 100U, 40U * UNIT - 100U, SPY_WRITE, 2, SPY_CUT_BEFORE },
		{ "answer of the write of one unit", 60000U, 60000U, SPY_WRITE, 1, SPY_CUT_AFTER },
		{ "answer of the flush", 100000U, 100000U, SPY_FLUSH, 1, SPY_CUT_AFTER },
		{ "flush not arrived", 100000U, 100000U, SPY_FLUSH, 1, SPY_CUT_BEFORE },
		{ "answer of the resize", 100U * 1024U, 90U * 1024U, SPY_RESIZE, 1, SPY_CUT_AFTER },
		{ "answer of the time", 100000U, 100000U, SPY_SET_FILE, 1, SPY_CUT_AFTER },
		{ "answer of the close", 100000U, 100000U, SPY_CLOSE_FILE, 1, SPY_CUT_AFTER },
	};
	struct scene scene;
	unsigned which;

	for (which = 0; which < sizeof(cases) / sizeof(cases[0]); which++) {
		scene_open(&scene, cases[which].base);
		scene_cut(cases[which].op, cases[which].nth, cases[which].mode);
		scene_first(&scene, cases[which].size, 2, 1);
		CHECK(scene_offline(&scene));
		scene_back(&scene);
		scene_done(&scene, cases[which].name);
		scene_close(&scene);
	}
	printf("cut answers: the sending goes on\n");
}

/* Scene 3: saved again, in place or with O_TRUNC, before the server comes back. */
static void
test_cut_resaved(void)
{
	struct scene scene;
	int over;

	for (over = 0; over < 2; over++) {
		scene_open(&scene, 40U * UNIT - 100U);
		scene_cut(SPY_WRITE, 2, SPY_CUT_AFTER);
		scene_first(&scene, 40U * UNIT - 100U, 2, 1);
		CHECK(scene_offline(&scene));
		if (over != 0)
			CHECK(scene_over(&scene, 5U * UNIT + 123U, 4));
		else
			CHECK(scene_again(&scene, 40U * UNIT - 5000U, 3, 0));
		scene_back(&scene);
		scene_done(&scene, over != 0 ? "saved over with O_TRUNC" : "saved again in place");
		scene_close(&scene);
	}
	printf("cut, saved again: the new save arrives\n");
}

/* Scenes 4 and 5: a write done only in part, also with a hole of zeros. */
static void
test_cut_part(void)
{
	static const struct {
		const char *name;
		size_t base;
		size_t size;
		uint64_t request;
		uint64_t requests;
		unsigned nth;
		int again;
	} cases[] = {
		{ "the first 32 KiB of a unit", 100000U, 100000U, 32768U, 1U, 1, 0 },
		{ "the first 32 KiB, saved again", 100000U, 100000U, 32768U, 1U, 1, 1 },
		{ "one request of 229376 bytes", 40U * UNIT - 100U, 40U * UNIT - 100U, 229376U, 1U, 1, 0 },
		{ "scattered requests of 64 KiB", 40U * UNIT - 100U, 40U * UNIT - 100U, 65536U, 0x5aU, 2, 1 },
		{ "a hole in what a file grew by", 40000U, 200000U, 32768U, 5U, 2, 0 },
		{ "a hole, saved again", 40000U, 200000U, 32768U, 5U, 2, 1 },
	};
	struct scene scene;
	unsigned which;

	for (which = 0; which < sizeof(cases) / sizeof(cases[0]); which++) {
		scene_open(&scene, cases[which].base);
		scene_cut_part(cases[which].nth, cases[which].request, cases[which].requests);
		scene_first(&scene, cases[which].size, 2, 1);
		CHECK(scene_offline(&scene));
		if (cases[which].again != 0)
			CHECK(scene_again(&scene, cases[which].size, 3, 0));
		scene_back(&scene);
		scene_done(&scene, cases[which].name);
		scene_close(&scene);
	}
	printf("cut writes done in part: the sending goes on\n");
}

/* Scenes 6, 7 and 8: another writes before the server comes back; it stays as written. */
static void
test_cut_other(void)
{
	static const char *const names[] = {
		"a byte of a unit sent", "a byte of a unit not sent", "the last byte", "appended", "cut to a size of its own",
		"another file at the name", "a unit the answer of which was lost", "a byte of one unit partly sent"
	};
	struct scene scene;
	unsigned char *there;
	unsigned char *other;
	size_t length;
	unsigned which;

	for (which = 0; which < sizeof(names) / sizeof(names[0]); which++) {
		scene_open(&scene, 40U * UNIT - 100U);
		if (which == 7U)
			scene_cut_part(1, 32768U, 1U);
		else
			scene_cut(SPY_WRITE, which == 6U ? 2U : 1U, SPY_CUT_AFTER);
		scene_first(&scene, 40U * UNIT - 100U, 2, 1);
		CHECK(scene_offline(&scene));
		switch (which) {
		case 0:
			scene_theirs_byte(&scene, 5);
			break;
		case 1:
			scene_theirs_byte(&scene, 20U * UNIT + 7U);
			break;
		case 2:
			scene_theirs_byte(&scene, 40U * UNIT - 101U);
			break;
		case 3:
			scene_theirs_size(&scene, 40U * UNIT - 90U);
			break;
		case 4:
			scene_theirs_size(&scene, 17U * UNIT + 3U);
			break;
		case 5:
			(void)rf_fake_take(scene.world.host, "a.txt");
			other = malloc(3U * UNIT + 40000U);
			if (other == NULL)
				exit(2);
			pattern(other, 3U * UNIT + 40000U, 77);
			scene_theirs_put(&scene, other, 3U * UNIT + 40000U);
			free(other);
			break;
		case 6:
			there = scene_server(&scene, &length);
			pattern(there + 20U * UNIT, UNIT, 77);
			scene_theirs_put(&scene, there, length);
			free(there);
			break;
		default:
			scene_theirs_byte(&scene, 40000);
			break;
		}
		there = scene_server(&scene, &length);
		scene_back(&scene);
		scene_blocked(&scene, names[which], there, length);
		free(there);
		scene_close(&scene);
	}
	printf("cut, another wrote meanwhile: stops, its bytes kept\n");
}

/* What another left at the name while the file was read again. */
static struct {
	struct scene *scene;
	unsigned char *bytes;
	size_t length;
} meanwhile;

/* Another writes one byte past where the shrinking save cuts. */
static void
theirs_in_read(
	void *server)
{
	(void)server;
	scene_theirs_byte(meanwhile.scene, 53652U);
	meanwhile.bytes = scene_server(meanwhile.scene, &meanwhile.length);
}

/*
 * A cut that did not arrive leaves the version seen, so the file is read again;
 * another's write made then, where the cut would drop it, is not kept as what
 * was there before: the change stops.
 */
static void
test_cut_other_read(void)
{
	struct scene scene;
	int settled;

	scene_open(&scene, 114347U);
	scene_cut(SPY_RESIZE, 1, SPY_CUT_BEFORE);
	scene_first(&scene, 40223U, 2, 1);
	CHECK(scene_offline(&scene));
	spy_plan(0, 0, SPY_PASS, 0, 0);
	meanwhile.scene = &scene;
	meanwhile.bytes = NULL;
	spy_before(SPY_READ, 1, theirs_in_read);
	scene_back(&scene);
	settled = scene_settle(&scene);
	spy_before(SPY_OPS, 0, NULL);
	CHECK(settled == 1 && meanwhile.bytes != NULL);
	if (meanwhile.bytes != NULL)
		scene_blocked(&scene, "another's write while the file was read again", meanwhile.bytes, meanwhile.length);
	free(meanwhile.bytes);
	scene_close(&scene);
	printf("cut before it arrived, another wrote while the file was read: stops\n");
}

/* Scene 9: an original unit nothing is known of stops the change. */
static void
test_cut_unknown(void)
{
	struct scene scene;
	unsigned char *there;
	size_t length;

	scene_open(&scene, 40U * UNIT - 100U);
	scene_cut(SPY_WRITE, 1, SPY_CUT_AFTER);
	(void)pthread_mutex_lock(&spy.lock);
	spy.read_fail_from = 2;
	(void)pthread_mutex_unlock(&spy.lock);
	scene_whole(&scene, 40U * UNIT - 100U, 4);
	CHECK(scene_offline(&scene));
	there = scene_server(&scene, &length);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	scene_back(&scene);
	scene_blocked(&scene, "an original unit not read", there, length);
	free(there);
	scene_close(&scene);
	printf("cut with a unit not read: stops\n");
}

/* The newest file of hashes of the edits. */
static void
scene_marks_path(
	struct scene *scene,
	char *path,
	size_t size)
{
	DIR *directory;
	struct dirent *item;
	size_t name;

	path[0] = '\0';
	directory = opendir(scene->world.edit_dir);
	CHECK(directory != NULL);
	if (directory == NULL)
		return;
	while ((item = readdir(directory)) != NULL) {
		name = strlen(item->d_name);
		if (name == 21U && strcmp(item->d_name + 16, ".hash") == 0)
			(void)snprintf(path, size, "%s/%s", scene->world.edit_dir, item->d_name);
	}
	(void)closedir(directory);
}

/*
 * Scene 10: without the hashes, or with broken ones, the change stops.  The
 * running change keeps its file of hashes open, so a lost name or header is
 * met by the change that replaces it, which copies them; broken entries are
 * met by the change itself.
 */
static void
test_cut_marks(void)
{
	static const char *const names[] = { "no hashes", "a broken header", "broken entries" };
	static unsigned char junk[64U * 80U];
	struct scene scene;
	unsigned char *there;
	char path[1500];
	char moved[1600];
	size_t length;
	int descriptor;
	int which;

	memset(junk, 'X', sizeof(junk));
	for (which = 0; which < 3; which++) {
		scene_open(&scene, 40U * UNIT - 100U);
		scene_cut(SPY_WRITE, 1, SPY_CUT_AFTER);
		scene_first(&scene, 40U * UNIT - 100U, 2, 1);
		CHECK(scene_offline(&scene));
		scene_marks_path(&scene, path, sizeof(path));
		if (which == 0) {
			(void)snprintf(moved, sizeof(moved), "%s.gone", path);
			CHECK(rename(path, moved) == 0);
		} else {
			descriptor = open(path, O_WRONLY);
			CHECK(descriptor >= 0 && pwrite(descriptor, junk, which == 1 ? 8U : sizeof(junk), which == 1 ? 0 : 64) >= 8);
			(void)close(descriptor);
		}
		if (which != 2)
			CHECK(scene_over(&scene, 40U * UNIT - 100U, 3));
		there = scene_server(&scene, &length);
		scene_back(&scene);
		scene_blocked(&scene, names[which], there, length);
		free(there);
		scene_close(&scene);
	}
	printf("cut without hashes: stops\n");
}

/* Scene 11: a file that may only be written cannot be told, and stops. */
static void
test_cut_unreadable(void)
{
	struct scene scene;
	unsigned char *there;
	size_t length;

	scene_open(&scene, 100000U);
	scene_cut(SPY_WRITE, 1, SPY_CUT_AFTER);
	(void)pthread_mutex_lock(&spy.lock);
	spy.deny_read = 1;
	(void)pthread_mutex_unlock(&spy.lock);
	scene_first(&scene, 100000U, 2, 1);
	CHECK(scene_offline(&scene));
	there = scene_server(&scene, &length);
	scene_back(&scene);
	scene_blocked(&scene, "a file not read", there, length);
	free(there);
	scene_close(&scene);
	printf("cut on a file only written: stops\n");
}

/* The server's version moves, its bytes as they were, as by the change's own write that arrives late. */
static void
move_version(
	void *server)
{
	static int64_t second = 3000000;
	void *there;
	size_t length;

	(void)server;
	there = NULL;
	length = 0;
	CHECK(rf_fake_get(spy.host, "a.txt", &there, &length) == 0);
	CHECK(rf_fake_put(spy.host, "a.txt", there, length, 0644, ++second) == 0);
	free(there);
}

static void
move_version_twice(
	void *server)
{
	move_version(server);
	spy_before(SPY_LOOK_FILE, spy_calls(SPY_LOOK_FILE) + 1U, move_version);
}

static void
move_version_always(
	void *server)
{
	move_version(server);
	spy_before(SPY_LOOK_FILE, spy_calls(SPY_LOOK_FILE) + 1U, move_version_always);
}

/* The write that was lost arrives now, with the bytes and place it had. */
static void
late_write(
	void *server)
{
	struct rf_call call;
	struct rf_info info;
	struct rf_file *file;
	atomic_int given_up;

	atomic_init(&given_up, 0);
	rf_call_begin(&call, &given_up, 5000, 0);
	CHECK(rf_fake_backend.open_file(server, &call, "a.txt", RF_OPEN_WRITE, 0, &info, &file) == 0);
	CHECK(rf_fake_backend.write(server, &call, file, late.offset, late.bytes, late.length) == 0);
	(void)rf_fake_backend.close_file(server, &call, file, &info);
}

/* Scenes 12 and 19: the version moves while it is compared, or right after. */
static void
test_cut_moving(void)
{
	static const spy_action actions[] = { move_version, move_version_twice };
	struct scene scene;
	unsigned char *there;
	size_t length;
	int settled;
	int which;

	/* Once or twice: compared again, and the sending ends. */
	for (which = 0; which < 2; which++) {
		scene_open(&scene, 3U * UNIT - 100U);
		scene_cut(SPY_WRITE, 1, SPY_CUT_AFTER);
		scene_first(&scene, 3U * UNIT - 100U, 2, 1);
		CHECK(scene_offline(&scene));
		spy_plan(0, 0, SPY_PASS, 0, 0);
		spy_before(SPY_LOOK_FILE, 1, actions[which]);
		scene_back(&scene);
		scene_done(&scene, which != 0 ? "moved twice" : "moved once");
		scene_close(&scene);
	}

	/* Every time: it stops after a few tries, and nothing is written. */
	scene_open(&scene, 3U * UNIT - 100U);
	scene_cut(SPY_WRITE, 1, SPY_CUT_AFTER);
	scene_first(&scene, 3U * UNIT - 100U, 2, 1);
	CHECK(scene_offline(&scene));
	there = scene_server(&scene, &length);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_before(SPY_LOOK_FILE, 1, move_version_always);
	scene_back(&scene);
	settled = scene_settle(&scene);
	CHECK(settled == 1 && scene_error(&scene) == EIO);
	spy_before(SPY_OPS, 0, NULL);
	CHECK(server_is(&scene.world, "a.txt", there, length));
	free(there);
	scene_close(&scene);

	/* A lost write arrives after the comparing, before the first write: compared again. */
	scene_open(&scene, 40U * UNIT - 100U);
	scene_cut(SPY_WRITE, 2, SPY_CUT_BEFORE);
	scene_first(&scene, 40U * UNIT - 100U, 2, 1);
	CHECK(scene_offline(&scene));
	(void)pthread_mutex_lock(&spy.lock);
	late.offset = spy.write_offset[1];
	late.length = (size_t)spy.write_size[1];
	(void)pthread_mutex_unlock(&spy.lock);
	late.bytes = scene.mine + late.offset;
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_before(SPY_LOOK_FILE, 2, late_write);
	scene_back(&scene);
	scene_done(&scene, "a lost write after the comparing");
	(void)pthread_mutex_lock(&spy.lock);
	CHECK(spy.before == NULL);
	(void)pthread_mutex_unlock(&spy.lock);
	scene_close(&scene);
	printf("cut, the version moving: compared again; always moving: stops\n");
}

/* Scene 13: a comparing cut off or given way goes on from where it was. */
static void
test_cut_resumed(void)
{
	struct scene scene;
	uint64_t offset;

	scene_open(&scene, 40U * UNIT - 100U);
	scene_cut(SPY_WRITE, 2, SPY_CUT_AFTER);
	scene_first(&scene, 40U * UNIT - 100U, 2, 1);
	CHECK(scene_offline(&scene));
	scene_cut(SPY_READ, 2, SPY_CUT_BEFORE);
	scene_back(&scene);
	CHECK(scene_offline(&scene));
	spy_plan(0, 0, SPY_PASS, 0, 0);
	scene_back(&scene);
	scene_done(&scene, "cut while compared");
	(void)pthread_mutex_lock(&spy.lock);
	offset = spy.reads != 0 ? spy.read_offset[0] : UINT64_MAX;
	(void)pthread_mutex_unlock(&spy.lock);
	CHECK(offset == 16U * UNIT);
	scene_close(&scene);

	/* A save while it is compared makes it give way. */
	scene_open(&scene, 40U * UNIT - 100U);
	scene_cut(SPY_WRITE, 2, SPY_CUT_AFTER);
	scene_first(&scene, 40U * UNIT - 100U, 2, 1);
	CHECK(scene_offline(&scene));
	spy_plan(0, 0, SPY_PASS, 0, 0);
	spy_delay_plan(SPY_READ, 2, 300);
	scene_back(&scene);
	wait_calls(SPY_READ, 2);
	CHECK(scene_again(&scene, 40U * UNIT - 100U, 3, 0));
	scene_done(&scene, "a save while compared");
	scene_close(&scene);
	printf("cut while compared: goes on from where it was\n");
}

/* Scenes 14 and 15: a shrinking change cut at the cut or a write, also saved again. */
static void
test_cut_shrunk(void)
{
	static const size_t sizes[2][2] = { { 20U * 1024U, 19U * 1024U }, { 100U * 1024U, 90U * 1024U } };
	static const size_t resaved[] = { 95U * 1024U, 200U * 1024U, 0 };
	static const struct {
		const char *name;
		int op;
		int mode;
	} cuts[] = {
		{ "answer of the cut", SPY_RESIZE, SPY_CUT_AFTER },
		{ "cut not arrived", SPY_RESIZE, SPY_CUT_BEFORE },
		{ "write after the cut in part", SPY_WRITE, SPY_PART },
		{ "answer of the write", SPY_WRITE, SPY_CUT_AFTER },
	};
	struct scene scene;
	unsigned which;
	unsigned cut;
	unsigned save;

	for (which = 0; which < 2U; which++) {
		for (cut = 0; cut < sizeof(cuts) / sizeof(cuts[0]); cut++) {
			scene_open(&scene, sizes[which][0]);
			if (cuts[cut].mode == SPY_PART)
				scene_cut_part(1, 32768U, 5U);
			else
				scene_cut(cuts[cut].op, 1, cuts[cut].mode);
			scene_first(&scene, sizes[which][1], 2, 0);
			CHECK(scene_offline(&scene));
			scene_back(&scene);
			scene_done(&scene, cuts[cut].name);
			scene_close(&scene);
		}
	}
	for (save = 0; save < 2U * sizeof(resaved) / sizeof(resaved[0]); save++) {
		scene_open(&scene, 100U * 1024U);
		scene_cut(SPY_WRITE, 1, SPY_CUT_AFTER);
		scene_first(&scene, 90U * 1024U, 2, 0);
		CHECK(scene_offline(&scene));
		if (save % 2U != 0)
			CHECK(scene_over(&scene, resaved[save / 2U], 3));
		else
			CHECK(scene_again(&scene, resaved[save / 2U], 3, 0));
		scene_back(&scene);
		scene_done(&scene, "shrunk, saved again");
		scene_close(&scene);
	}
	printf("cut while shrinking: the sending goes on\n");
}

/* Scene 16: a growing change cut at its edge write, saved again. */
static void
test_cut_grown(void)
{
	static const int modes[] = { SPY_CUT_BEFORE, SPY_PART, SPY_CUT_AFTER };
	struct scene scene;
	unsigned which;
	int over;

	for (which = 0; which < sizeof(modes) / sizeof(modes[0]); which++) {
		for (over = 0; over < 2; over++) {
			scene_open(&scene, 40000U);
			/* The edge write goes as one request; a write in part is the one of the units after it. */
			if (modes[which] == SPY_PART)
				scene_cut_part(2, 32768U, 5U);
			else
				scene_cut(SPY_WRITE, 1, modes[which]);
			scene_first(&scene, 200000U, 2, 0);
			CHECK(scene_offline(&scene));
			if (over != 0)
				CHECK(scene_over(&scene, 3000U, 3));
			else
				CHECK(scene_again(&scene, 150000U, 3, 0));
			scene_back(&scene);
			scene_done(&scene, "grown, saved again");
			scene_close(&scene);
		}
	}
	printf("cut while growing: the sending goes on\n");
}

/* Scene 17: another cuts a shrinking file to a size of its own; it stays so. */
static void
test_cut_theirs_shrunk(void)
{
	struct scene scene;
	unsigned char *there;
	size_t length;
	int after;

	for (after = 0; after < 2; after++) {
		scene_open(&scene, 1024U * 1024U);
		scene_cut(SPY_RESIZE, 1, after != 0 ? SPY_CUT_AFTER : SPY_CUT_BEFORE);
		scene_first(&scene, 100U * 1024U, 2, 0);
		CHECK(scene_offline(&scene));
		scene_theirs_size(&scene, 512U * 1024U);
		there = scene_server(&scene, &length);
		scene_back(&scene);
		scene_blocked(&scene, "cut by another while shrinking", there, length);
		CHECK(length == 512U * 1024U);
		free(there);
		scene_close(&scene);
	}
	printf("cut while shrinking, cut again by another: stops\n");
}

/* Scene 18: a read or a look that fails while comparing stops nothing. */
static void
test_cut_failing(void)
{
	static const int errors[] = { ETIMEDOUT, EBUSY, EIO };
	static const int ops[] = { SPY_READ, SPY_LOOK_FILE };
	struct scene scene;
	unsigned which;
	unsigned op;

	for (op = 0; op < 2U; op++) {
		for (which = 0; which < 3U; which++) {
			scene_open(&scene, 3U * UNIT - 100U);
			scene_cut(SPY_WRITE, 1, SPY_CUT_AFTER);
			scene_first(&scene, 3U * UNIT - 100U, 2, 1);
			CHECK(scene_offline(&scene));
			spy_plan(ops[op], 1, SPY_ERRNO, errors[which], 0);
			scene_back(&scene);
			scene_done(&scene, "a failure while compared");
			scene_close(&scene);
		}
	}
	printf("cut, a failure while compared: tried again\n");
}

/* Scene 20: saved while it is sent, then cut once. */
static void
test_cut_saved_sending(void)
{
	struct scene scene;
	struct rf_change *joined;
	struct rf_info info;
	struct timespec modified;
	int descriptor;

	scene_open(&scene, 40U * UNIT - 100U);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 50;
	(void)pthread_mutex_unlock(&spy.lock);
	scene_first(&scene, 40U * UNIT - 100U, 2, 1);
	wait_calls(SPY_WRITE, 2);
	CHECK(rf_changes_join(scene.world.changes, NODE, &joined, &info, &descriptor) == 0);
	CHECK(rf_changes_modify(scene.world.changes, joined) == 0);
	scene_write(descriptor, 40U * UNIT - 100U, 3, 0);
	scene_keep(&scene, descriptor);
	scene_cut(SPY_WRITE, 1, SPY_CUT_AFTER);
	modified.tv_sec = 4000;
	modified.tv_nsec = 0;
	rf_changes_leave(scene.world.changes, joined, RF_CHANGE_CHANGED, &modified, &modified);
	(void)close(descriptor);
	CHECK(scene_offline(&scene));
	scene_back(&scene);
	scene_done(&scene, "saved while sent, then cut");
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 0;
	(void)pthread_mutex_unlock(&spy.lock);
	scene_close(&scene);

	/*
	 * The same with a save over it, and its first write done only in part: the
	 * new change reads what the server has before it writes, so what the older
	 * one sent and this write did not reach is known.
	 */
	scene_open(&scene, 40U * UNIT - 100U);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 50;
	(void)pthread_mutex_unlock(&spy.lock);
	scene_first(&scene, 40U * UNIT - 100U, 2, 1);
	wait_calls(SPY_WRITE, 2);
	CHECK(scene_over(&scene, 40U * UNIT - 100U, 3));
	scene_cut_part(1, 32768U, 1U);
	CHECK(scene_offline(&scene));
	spy_plan(0, 0, SPY_PASS, 0, 0);
	scene_back(&scene);
	scene_done(&scene, "saved over while sent, then cut");
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 0;
	(void)pthread_mutex_unlock(&spy.lock);
	scene_close(&scene);
	printf("saved while sent, then cut: the new save arrives\n");
}

/*
 * With a flush owed, the server is still read before it is written over, so
 * that what it has from the last writing is kept as what was there: a second
 * cut does not stop the change.
 */
static void
test_cut_unflushed(void)
{
	static const char *const names[] = { "the answer of a close lost, saved again", "a flush refused, saved again" };
	struct scene scene;
	unsigned which;

	for (which = 0; which < 2U; which++) {
		scene_open(&scene, 3U * UNIT);
		if (which == 0U)
			scene_cut(SPY_CLOSE_FILE, 1, SPY_CUT_AFTER);
		else
			spy_plan(SPY_FLUSH, 1, SPY_ERRNO, EIO, 0);
		spy_before(SPY_OPEN_FILE, 2, away_now);
		scene_first(&scene, 5U * UNIT - 7U, 2, 1);
		CHECK(scene_offline(&scene));
		CHECK(scene_over(&scene, 3U * UNIT, 3));
		scene_cut(SPY_WRITE, 1, SPY_CUT_BEFORE);
		scene_back(&scene);
		CHECK(scene_offline(&scene));
		spy_plan(0, 0, SPY_PASS, 0, 0);
		scene_back(&scene);
		scene_done(&scene, names[which]);
		scene_close(&scene);
	}

	/* A growth with a flush owed: what it wrote of the unit the end was in is kept as what is there. */
	scene_open(&scene, 4U * UNIT - 100U);
	scene_cut(SPY_FLUSH, 1, SPY_CUT_BEFORE);
	scene_first(&scene, 41832U, 2, 1);
	CHECK(scene_offline(&scene));
	CHECK(scene_over(&scene, 297389U, 3));
	scene_cut(SPY_WRITE, 3, SPY_CUT_BEFORE);
	scene_back(&scene);
	CHECK(scene_offline(&scene));
	CHECK(scene_over(&scene, 2299U, 4));
	spy_plan(0, 0, SPY_PASS, 0, 0);
	scene_back(&scene);
	scene_done(&scene, "grown with a flush owed, cut, then saved shorter");
	scene_close(&scene);
	printf("cut with a flush owed: the new save arrives\n");
}

/*
 * A write the server refused, so that nothing is read back until a flush goes
 * well, then a cut: the sending goes on, or stops with the server as the cut
 * left it.
 */
static void
resend_cut(
	void *server)
{
	(void)server;
	scene_cut(SPY_WRITE, 2, SPY_CUT_AFTER);
}

/* The connection ends before the next round opens, and the server stays away. */
static void
away_now(
	void *server)
{
	(void)server;
	(void)pthread_mutex_lock(&spy.lock);
	spy.away = 1;
	(void)pthread_mutex_unlock(&spy.lock);
	spy_cut_connection();
}

static void
test_cut_resend(void)
{
	struct scene scene;
	unsigned char *there;
	size_t length;
	uint64_t sent;
	unsigned index;
	int resaved;
	int settled;
	int good;

	for (resaved = 0; resaved < 2; resaved++) {
		scene_open(&scene, 40U * UNIT - 100U);
		spy_plan(SPY_WRITE, 2, SPY_ERRNO, EIO, 0);
		spy_before(SPY_OPEN_FILE, 2, resend_cut);
		scene_first(&scene, 40U * UNIT - 100U, 2, 1);
		CHECK(scene_offline(&scene));
		if (resaved != 0)
			CHECK(scene_again(&scene, 40U * UNIT - 100U, 3, 0));
		there = scene_server(&scene, &length);
		scene_back(&scene);
		settled = scene_settle(&scene);
		if (resaved == 0)
			good = settled == 0 && server_is(&scene.world, "a.txt", scene.mine, scene.size);
		else
			good = (settled == 0 && server_is(&scene.world, "a.txt", scene.mine, scene.size)) ||
			       (settled == 1 && scene_error(&scene) == ESTALE && server_is(&scene.world, "a.txt", there, length));
		CHECK(good);
		printf("a refused write, then a cut%s (%s): %s\n", resaved != 0 ? ", saved again" : "", kind->name,
		       settled == 0 ? "sent" : "stopped, the server as the cut left it");
		free(there);
		scene_close(&scene);
	}

	/*
	 * Refused, saved again, and the next write cut before it arrives: the
	 * hashes on the disk do not say what the refused round left, so it may
	 * stop, with the server left as it is, but never writes over another's.
	 */
	scene_open(&scene, 40U * UNIT - 100U);
	spy_plan(SPY_WRITE, 2, SPY_ERRNO, EIO, 0);
	spy_before(SPY_OPEN_FILE, 2, away_now);
	scene_first(&scene, 40U * UNIT - 100U, 2, 1);
	CHECK(scene_offline(&scene));
	CHECK(scene_again(&scene, 40U * UNIT - 100U, 3, 1));
	scene_cut(SPY_WRITE, 1, SPY_CUT_BEFORE);
	scene_back(&scene);
	CHECK(scene_offline(&scene));
	there = scene_server(&scene, &length);
	spy_plan(0, 0, SPY_PASS, 0, 0);
	scene_back(&scene);
	settled = scene_settle(&scene);
	good = (settled == 0 && server_is(&scene.world, "a.txt", scene.mine, scene.size)) ||
	       (settled == 1 && scene_error(&scene) == ESTALE && server_is(&scene.world, "a.txt", there, length));
	CHECK(good);
	printf("a refused write, saved again, then a write not arrived (%s): %s\n", kind->name,
	       settled == 0 ? "sent" : "stopped, the server as the cut left it");
	free(there);
	scene_close(&scene);

	/* A cut at a flush: what the server shows may not be on its disk, so all of it is sent again. */
	scene_open(&scene, 40U * UNIT - 100U);
	scene_cut(SPY_FLUSH, 1, SPY_CUT_BEFORE);
	scene_first(&scene, 40U * UNIT - 100U, 2, 1);
	CHECK(scene_offline(&scene));
	spy_plan(0, 0, SPY_PASS, 0, 0);
	scene_back(&scene);
	scene_done(&scene, "cut at the flush");
	sent = 0;
	(void)pthread_mutex_lock(&spy.lock);
	for (index = 0; index < spy.writes; index++)
		sent += spy.write_size[index];
	(void)pthread_mutex_unlock(&spy.lock);
	CHECK(sent >= scene.size);
	scene_close(&scene);
}

/* Every call of each operation from the first write of a change cut before or after. */
static void
test_cut_sweep(void)
{
	static const struct {
		const char *name;
		size_t base;
		size_t size;
		int whole;
		int over;
	} shapes[] = {
		{ "changed", 100000U, 100000U, 0, 0 },
		{ "shrunk", 100U * 1024U, 90U * 1024U, 0, 0 },
		{ "grown", 40000U, 200000U, 0, 0 },
		{ "emptied", 20000U, 0, 0, 0 },
		{ "replaced", 150000U, 70000U, 1, 1 },
	};
	static const int ops[] = { SPY_WRITE, SPY_RESIZE, SPY_FLUSH, SPY_SET_FILE, SPY_CLOSE_FILE, SPY_LOOK_FILE, SPY_READ };
	static const int modes[] = { SPY_CUT_BEFORE, SPY_CUT_AFTER };
	struct scene scene;
	unsigned points;
	unsigned shape;
	unsigned op;
	unsigned nth;
	unsigned mode;
	int reached;
	int before;

	points = 0;
	(void)pthread_mutex_lock(&fault_lock);
	fsync_quick = 1;
	(void)pthread_mutex_unlock(&fault_lock);
	for (shape = 0; shape < sizeof(shapes) / sizeof(shapes[0]); shape++) {
		for (op = 0; op < sizeof(ops) / sizeof(ops[0]); op++) {
			for (mode = 0; mode < 2U; mode++) {
				for (nth = 1; nth <= 6U; nth++) {
					before = test_failures;
					scene_open(&scene, shapes[shape].base);
					scene_cut(ops[op], nth, modes[mode]);
					if (shapes[shape].over != 0)
						scene_whole(&scene, shapes[shape].size, 2);
					else
						scene_first(&scene, shapes[shape].size, 2, shapes[shape].whole);
					reached = scene_offline(&scene);
					if (reached != 0) {
						points++;
						scene_back(&scene);
					}
					scene_done(&scene, shapes[shape].name);
					scene_close(&scene);
					if (test_failures != before)
						fprintf(stderr, "cut sweep: shape %s op %d nth %u mode %d\n", shapes[shape].name, ops[op], nth, modes[mode]);
					if (reached == 0)
						break;
				}
			}
		}
	}
	(void)pthread_mutex_lock(&fault_lock);
	fsync_quick = 0;
	(void)pthread_mutex_unlock(&fault_lock);
	printf("cut sweep (%s): %u points\n", kind->name, points);
}

/*
 * Random sequences of the sending of one change: sizes, a save that replaces
 * or changes, one or two cuts, saves while it is sent or while the server is
 * gone, and at times a write of another before the first write of a round.
 * With nobody else writing, every sequence ends with the server holding the
 * last save; after another's write it stops with that write kept, or, when the
 * other only made the file shorter, may end with the save.
 */

/* The next number below limit, from a generator that a seed repeats. */
static unsigned
random_below(
	struct dice *dice,
	unsigned limit)
{
	dice->state ^= dice->state << 13;
	dice->state ^= dice->state >> 7;
	dice->state ^= dice->state << 17;
	return (unsigned)(dice->state % limit);
}

/* A size of a file: up to five units, half of them on a multiple of RF_PIECE. */
static size_t
random_size(
	struct dice *dice)
{
	if (random_below(dice, 2) != 0U)
		return (size_t)random_below(dice, 11) * RF_PIECE;
	return random_below(dice, 5U * UNIT + 1U);
}

/* The next cut: an operation and the call of it, before, after or, for a write, in part. */
static void
random_cut(
	struct dice *dice)
{
	static const int ops[] = { SPY_WRITE, SPY_WRITE, SPY_WRITE, SPY_RESIZE, SPY_FLUSH, SPY_SET_FILE, SPY_CLOSE_FILE, SPY_LOOK_FILE, SPY_READ };
	uint64_t request;
	uint64_t requests;
	unsigned nth;
	int op;

	op = ops[random_below(dice, sizeof(ops) / sizeof(ops[0]))];
	nth = 1U + random_below(dice, 3);
	if (op == SPY_WRITE && random_below(dice, 2) != 0U) {
		request = random_below(dice, 3) == 0U ? 229376U : UINT64_C(32768) << random_below(dice, 3);
		requests = random_below(dice, 256);
		scene_cut_part(nth, request, requests);
		return;
	}
	scene_cut(op, nth, random_below(dice, 2) != 0U ? SPY_CUT_AFTER : SPY_CUT_BEFORE);
}

/* The bytes of the save that is the last one now are kept for another's bytes to differ from. */
static void
random_remember(
	struct random_run *run)
{
	if (run->versions >= RANDOM_VERSIONS)
		return;
	run->saved[run->versions] = malloc(run->scene.size + 1U);
	if (run->saved[run->versions] == NULL)
		exit(2);
	memcpy(run->saved[run->versions], run->scene.mine, run->scene.size);
	run->saved_size[run->versions] = run->scene.size;
	run->versions++;
}

/* A byte for place that neither the server, the original, any save nor a hole has. */
static unsigned char
random_strange(
	struct random_run *run,
	size_t place,
	unsigned char there)
{
	unsigned value;
	unsigned version;
	int taken;

	for (value = 1U + random_below(&run->dice, 255); ; value = value % 255U + 1U) {
		taken = value == there || (place < run->base && value == run->original[place]);
		for (version = 0; version < run->versions; version++) {
			if (place < run->saved_size[version] && value == run->saved[version][place])
				taken = 1;
		}
		if (taken == 0)
			return (unsigned char)value;
	}
}

/* Another client writes: one byte, one unit, bytes at the end, or cuts the file. */
static void
random_theirs(
	struct random_run *run)
{
	unsigned char *bytes;
	unsigned char *made;
	size_t length;
	size_t size;
	size_t start;
	size_t finish;
	size_t place;

	bytes = scene_server(&run->scene, &length);
	size = length;
	if (run->other == OTHER_APPEND)
		size = length + 1U + random_below(&run->dice, 70000);
	made = malloc(size + 1U);
	if (made == NULL)
		exit(2);
	memcpy(made, bytes, length);
	start = 0;
	finish = 0;
	if (run->other == OTHER_BYTE && length != 0) {
		start = random_below(&run->dice, (unsigned)length);
		finish = start + 1U;
	} else if (run->other == OTHER_UNIT && length != 0) {
		start = (size_t)random_below(&run->dice, (unsigned)((length + UNIT - 1U) / UNIT)) * UNIT;
		finish = start + UNIT < length ? start + UNIT : length;
	} else if (run->other == OTHER_APPEND) {
		start = length;
		finish = size;
	} else if (run->other == OTHER_CUT && length > 1U) {
		size = 1U + random_below(&run->dice, (unsigned)length - 1U);
	}

	/* A file too short for it is left as it is. */
	if (start != finish || size != length) {
		for (place = start; place < finish; place++)
			made[place] = random_strange(run, place, place < length ? bytes[place] : 0);
		scene_theirs_put(&run->scene, made, size);
		run->snapshot = made;
		run->length = size;
		made = NULL;
		run->written = 1;
	}
	free(made);
	free(bytes);
}

/* Another writes before the first write or cut of a round, while it compares or looks. */
static void
random_meanwhile(
	void *server)
{
	unsigned writes;
	unsigned resizes;
	unsigned times;

	(void)server;
	(void)pthread_mutex_lock(&spy.lock);
	writes = spy.writes;
	resizes = spy.counts[SPY_RESIZE];
	times = spy.counts[SPY_SET_FILE];
	(void)pthread_mutex_unlock(&spy.lock);
	if (writes == 0U && resizes == 0U && times == 0U && random_run->written == 0)
		random_theirs(random_run);
}

/* Saves again, in place or over, when the change has not ended. */
static void
random_again(
	struct random_run *run)
{
	size_t size;
	int saved;

	size = random_size(&run->dice);
	if (random_below(&run->dice, 2) != 0U)
		saved = scene_over(&run->scene, size, 10U + run->versions);
	else
		saved = scene_again(&run->scene, size, 10U + run->versions, (int)random_below(&run->dice, 2));
	if (saved != 0)
		random_remember(run);
}

/* One sequence; returns 1 when it failed. */
static int
random_sequence(
	uint64_t seed,
	struct random_counts *counts)
{
	struct random_run run;
	char host[64];
	size_t size;
	unsigned cuts;
	unsigned saves;
	unsigned version;
	unsigned during;
	int comparing;
	int settled;
	int done;
	int held;
	int good;

	memset(&run, 0, sizeof(run));
	run.dice.state = (seed + 1U) * UINT64_C(0x9e3779b97f4a7c15) | 1U;
	random_run = &run;
	run.base = random_size(&run.dice);
	size = random_below(&run.dice, 7) == 0U ? 0 : random_size(&run.dice);
	cuts = 1U + random_below(&run.dice, 2);
	saves = random_below(&run.dice, 3);
	run.other = random_below(&run.dice, 3) == 0U ? 1U + random_below(&run.dice, 4) : OTHER_NONE;
	comparing = (int)random_below(&run.dice, 2);
	run.original = malloc(run.base + 1U);
	if (run.original == NULL)
		exit(2);
	pattern(run.original, run.base, 1);
	scene_open(&run.scene, run.base);
	(void)snprintf(host, sizeof(host), "%s", run.scene.world.host);

	/* The first save, cut where the first cut says, and saves while it is sent. */
	random_cut(&run.dice);
	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = saves != 0U ? 5 : 0;
	(void)pthread_mutex_unlock(&spy.lock);
	if (random_below(&run.dice, 2) != 0U)
		scene_whole(&run.scene, size, 2);
	else
		scene_first(&run.scene, size, 2, (int)random_below(&run.dice, 2));
	random_remember(&run);
	for (;;) {
		during = saves != 0U && random_below(&run.dice, 2) != 0U;
		if (during != 0U) {
			pause_ms((int)random_below(&run.dice, 30));
			random_again(&run);
			saves--;
		}
		if (scene_offline(&run.scene) == 0)
			break;
		cuts--;

		/* What happens while the server is gone. */
		if (saves != 0U && random_below(&run.dice, 2) != 0U) {
			random_again(&run);
			saves--;
		}
		if (run.other != OTHER_NONE && comparing == 0 && run.written == 0)
			random_theirs(&run);
		if (cuts != 0U)
			random_cut(&run.dice);
		else
			spy_plan(0, 0, SPY_PASS, 0, 0);
		if (run.other != OTHER_NONE && comparing != 0 && run.written == 0)
			spy_before(random_below(&run.dice, 2) != 0U ? SPY_READ : SPY_LOOK_FILE, 1, random_meanwhile);
		scene_back(&run.scene);
	}

	settled = scene_settle(&run.scene);
	spy_before(SPY_OPS, 0, NULL);
	done = settled == 0 && server_is(&run.scene.world, "a.txt", run.scene.mine, run.scene.size);
	held = settled == 1 && scene_error(&run.scene) == ESTALE && run.written != 0 &&
	       server_is(&run.scene.world, "a.txt", run.snapshot, run.length);
	if (run.written == 0)
		good = done;
	else if (run.other == OTHER_CUT)
		good = done || held;
	else
		good = held;
	if (good == 0) {
		fprintf(stderr, "random: seed %llu (%s): settled %d errno %d other %u written %d base %zu size %zu server %s\n",
			(unsigned long long)seed, kind->name, settled, settled == 1 ? scene_error(&run.scene) : 0, run.other, run.written,
			run.base, run.scene.size,
			server_is(&run.scene.world, "a.txt", run.scene.mine, run.scene.size) ? "mine" :
			run.written != 0 && server_is(&run.scene.world, "a.txt", run.snapshot, run.length) ? "theirs" : "other");
		counts->failed++;
	} else if (run.written == 0) {
		counts->sent++;
	} else if (held != 0) {
		counts->stopped++;
	} else {
		counts->shortened++;
	}

	(void)pthread_mutex_lock(&spy.lock);
	spy.write_delay_ms = 0;
	(void)pthread_mutex_unlock(&spy.lock);
	scene_close(&run.scene);
	rf_fake_reset(host);
	for (version = 0; version < run.versions; version++)
		free(run.saved[version]);
	free(run.snapshot);
	free(run.original);
	random_run = NULL;
	return good == 0;
}

/* count sequences from seed with the kind of server now set. */
static void
test_cut_random(
	uint64_t seed,
	unsigned count)
{
	struct random_counts counts;
	unsigned index;
	int failed;

	memset(&counts, 0, sizeof(counts));
	(void)pthread_mutex_lock(&fault_lock);
	fsync_quick = 1;
	(void)pthread_mutex_unlock(&fault_lock);
	for (index = 0; index < count; index++) {
		failed = random_sequence(seed + index, &counts);
		CHECK(failed == 0);
		if (index % 500U == 499U)
			printf("random (%s): %u of %u done, %u failed\n", kind->name, index + 1U, count, counts.failed);
	}
	(void)pthread_mutex_lock(&fault_lock);
	fsync_quick = 0;
	(void)pthread_mutex_unlock(&fault_lock);
	printf("random (%s): %u sequences from seed %llu: %u sent, %u stopped at another's write, %u sent after another made it shorter, %u failed\n",
	       kind->name, count, (unsigned long long)seed, counts.sent, counts.stopped, counts.shortened, counts.failed);
}

/* The hashes of length bytes of a unit, or not known. */
static void
table_hash(
	const unsigned char *bytes,
	size_t length,
	struct rf_unit_hash *hash)
{
	if (length == RF_HASH_UNKNOWN) {
		memset(hash, 0, sizeof(*hash));
		hash->length = RF_HASH_UNKNOWN;
		return;
	}
	rf_unit_hash_take(bytes, length, hash);
}

/*
 * Which pieces of the server's file are the change's own: what was sent, the
 * local bytes, or what was there before followed by local bytes or zeros.
 */
static void
test_piece_own(void)
{
	static unsigned char old[65536];
	static unsigned char new[65536];
	static unsigned char local[65536];
	static unsigned char server[65536];
	static const struct {
		const char *name;
		size_t length;		/* of the server's piece */
		size_t local_length;
		size_t before;		/* of the unit; RF_HASH_UNKNOWN */
		size_t after;
		int make;		/* 0 after, 1 local, 2 before then local, 3 before then zeros */
		size_t at;		/* where one byte is changed; SIZE_MAX: nowhere */
		unsigned piece;
		int own;
	} cases[] = {
		{ "what was sent", 20000, 0, RF_HASH_UNKNOWN, 20000, 0, SIZE_MAX, 0, 1 },
		{ "the local bytes", 20000, 30000, RF_HASH_UNKNOWN, RF_HASH_UNKNOWN, 1, SIZE_MAX, 0, 1 },
		{ "what was there", 20000, 0, 20000, RF_HASH_UNKNOWN, 2, SIZE_MAX, 0, 1 },
		{ "what was there, then local", 20000, 20000, 5000, RF_HASH_UNKNOWN, 2, SIZE_MAX, 0, 1 },
		{ "what was there, then zeros", 20000, 0, 5000, RF_HASH_UNKNOWN, 3, SIZE_MAX, 0, 1 },
		{ "nothing there, zeros", 20000, 0, 0, RF_HASH_UNKNOWN, 3, SIZE_MAX, 0, 1 },
		{ "a byte of another after what was there", 20000, 20000, 5000, RF_HASH_UNKNOWN, 2, 15000, 0, 0 },
		{ "a byte of another in what was sent", 20000, 0, 20000, 20000, 0, 10, 0, 0 },
		{ "what was there, not known", 20000, 0, RF_HASH_UNKNOWN, RF_HASH_UNKNOWN, 2, SIZE_MAX, 0, 0 },
		{ "a byte of another in what was there", 20000, 20000, 5000, RF_HASH_UNKNOWN, 2, 10, 0, 0 },
		{ "past the local bytes and not zeros", 20000, 10000, 5000, RF_HASH_UNKNOWN, 2, SIZE_MAX, 0, 0 },
		{ "what was there where the write sent other", 20000, 0, RF_HASH_UNKNOWN, 20000, 2, SIZE_MAX, 0, 0 },
		{ "what was sent of the second piece", 7232, 0, RF_HASH_UNKNOWN, 40000, 0, SIZE_MAX, 1, 1 },
		{ "shorter than what was there", 100, 0, 20000, RF_HASH_UNKNOWN, 2, SIZE_MAX, 0, 0 },
	};
	struct rf_unit_marks marked;
	size_t before;
	size_t place;
	unsigned which;
	int own;

	pattern(old, sizeof(old), 1);
	pattern(new, sizeof(new), 2);
	pattern(local, sizeof(local), 3);
	for (which = 0; which < sizeof(cases) / sizeof(cases[0]); which++) {
		table_hash(old, cases[which].before, &marked.before);
		table_hash(new, cases[which].after, &marked.after);
		place = (size_t)cases[which].piece * RF_PIECE;
		before = cases[which].before == RF_HASH_UNKNOWN ? cases[which].length : cases[which].before;
		memset(server, 0, sizeof(server));
		if (cases[which].make == 0)
			memcpy(server, new + place, cases[which].length);
		else if (cases[which].make == 1)
			memcpy(server, local + place, cases[which].length);
		else if (cases[which].make == 2)
			memcpy(server, local + place, cases[which].length);
		if (cases[which].make >= 2)
			memcpy(server, old + place, before < cases[which].length ? before : cases[which].length);
		if (cases[which].at != SIZE_MAX)
			server[cases[which].at] ^= 1U;
		own = rf_change_piece_own(server, cases[which].length, local + place, cases[which].local_length, &marked, cases[which].piece);
		CHECK(own == cases[which].own);
		if (own != cases[which].own)
			fprintf(stderr, "piece: %s: %d\n", cases[which].name, own);
	}

	/* A byte of the data that was there, now a zero, is another's even as zeros. */
	table_hash(old, 20000, &marked.before);
	table_hash(new, RF_HASH_UNKNOWN, &marked.after);
	memcpy(server, old, 20000);
	server[100] = 0;
	CHECK(old[100] == 0 || rf_change_piece_own(server, 20000, local, 0, &marked, 0) == 0);
	printf("pieces: what was sent, local, and what was there\n");
}

/* Which sizes of the server's file a round could have left. */
static void
test_size_own(void)
{
	static const struct {
		uint64_t size;
		uint64_t base;
		uint64_t target;
		int own;
	} cases[] = {
		{ 100, 100, 50, 1 }, { 50, 100, 50, 1 }, { 75, 100, 50, 0 }, { 40, 100, 50, 0 }, { 101, 100, 50, 0 },
		{ 99, 100, 200, 0 }, { 100, 100, 200, 1 }, { 150, 100, 200, 1 }, { 200, 100, 200, 1 }, { 201, 100, 200, 0 },
		{ 100, 100, 100, 1 }, { 0, 100, 0, 1 },
	};
	unsigned which;
	int own;

	for (which = 0; which < sizeof(cases) / sizeof(cases[0]); which++) {
		own = rf_change_size_own(cases[which].size, cases[which].base, cases[which].target);
		CHECK(own == cases[which].own);
	}
	printf("sizes: cut once, or grown up to the end\n");
}

/* The hashes of one change copied for another: sizes, entries and nothing left on a failure. */
static void
test_marks_copy(void)
{
	static struct rf_unit_marks entries[600];
	static struct rf_unit_marks read_back[600];
	unsigned char bytes[100];
	struct rf_marks *marks;
	char root[1100];
	unsigned unit;

	snprintf(root, sizeof(root), "%s/copy-XXXXXX", test_top);
	CHECK(mkdtemp(root) != NULL);
	CHECK(rf_marks_copy(root, 3, 9) == ENOENT);
	CHECK(rf_marks_make(root, 3, 600U * (uint64_t)UNIT, &marks) == 0);
	CHECK(rf_marks_base(marks, 600U * (uint64_t)UNIT, 700U * (uint64_t)UNIT) == 0);
	pattern(bytes, sizeof(bytes), 5);
	for (unit = 0; unit < 600U; unit++) {
		memset(&entries[unit], 0, sizeof(entries[unit]));
		rf_unit_hash_take(bytes, unit % 100U, &entries[unit].before);
		entries[unit].after.length = RF_HASH_UNKNOWN;
	}
	CHECK(rf_marks_write(marks, 0, 600U, entries) == 0);
	rf_marks_close(marks);
	CHECK(rf_marks_copy(root, 3, 9) == 0);
	marks = NULL;
	CHECK(rf_marks_open(root, 9, &marks) == 0);
	if (marks != NULL) {
		CHECK(rf_marks_size(marks) == 600U * (uint64_t)UNIT);
		CHECK(rf_marks_target(marks) == 700U * (uint64_t)UNIT);
		CHECK(rf_marks_read(marks, 0, 600U, read_back) == 0);
		CHECK(memcmp(entries, read_back, sizeof(entries)) == 0);
		rf_marks_close(marks);
	}
	printf("hashes copied: sizes and every entry\n");
}

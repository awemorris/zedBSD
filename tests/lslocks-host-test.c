/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for userland/base/lslocks/main.c against a fake procfile_source.
 */

#define main lslocks_program_main
#include "userland/base/lslocks/main.c"
#undef main

/* Synthetic process entry for lslocks host tests. */
struct lslocks_test_proc {
	struct process_info info;
	size_t lock_count;
	const struct system_process_lock *locks;
};

/* Fake source state passed to lslocks_run. */
struct lslocks_test_state {
	size_t proc_count;
	const struct lslocks_test_proc *procs;
};

/* Number of failed assertions. */
static unsigned failures;

/* Working directory inside build/tmp for capturing stdout/stderr. */
static const char *test_workdir;

static void check_true(const char *what, int cond);
static void check_contains(const char *what, const char *haystack, const char *needle);
static void check_not_contains(const char *what, const char *haystack, const char *needle);
static int fake_next_process(void *context, int32_t after_pid, struct process_info *out);
static int fake_next_file(void *context, int32_t pid, uint32_t last_slot, int32_t last_index, struct system_process_file *out);
static int fake_next_lock(void *context, int32_t pid, int32_t last_descriptor, uint32_t last_ordinal, struct system_process_lock *out);
static int run_lslocks_capture(const struct procfile_source *source, int argc, char **argv, char *out_buf, size_t out_size, char *err_buf, size_t err_size);
static void test_holders_coalescing_and_ranges(void);
static void test_formats_and_options(void);

/*
 * Runs all lslocks host tests and prints PASS or FAIL.
 */
int
main(
	int argc,
	char **argv)
{
	if (argc < 2 || argv[1] == NULL || argv[1][0] == '\0') {
		fprintf(stderr, "usage: %s WORKDIR\n", argv[0]);
		return 1;
	}
	test_workdir = argv[1];

	test_holders_coalescing_and_ranges();
	test_formats_and_options();

	if (failures != 0U) {
		printf("lslocks-host-test: FAIL (%u failures)\n", failures);
		return 1;
	}

	printf("lslocks-host-test: PASS\n");

	/* Succeeded. */
	return 0;
}

/* Records a failure when cond is zero. */
static void
check_true(
	const char *what,
	int cond)
{
	if (!cond) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* Records a failure when needle is absent from haystack. */
static void
check_contains(
	const char *what,
	const char *haystack,
	const char *needle)
{
	if (strstr(haystack, needle) == NULL) {
		fprintf(stderr,
			"FAIL: %s: expected substring '%s' in:\n%s\n",
			what,
			needle,
			haystack);
		failures++;
	}
}

/* Records a failure when needle is present in haystack. */
static void
check_not_contains(
	const char *what,
	const char *haystack,
	const char *needle)
{
	if (strstr(haystack, needle) != NULL) {
		fprintf(stderr,
			"FAIL: %s: unexpected substring '%s' in:\n%s\n",
			what,
			needle,
			haystack);
		failures++;
	}
}

/* Returns the next synthetic process after after_pid. */
static int
fake_next_process(
	void *context,
	int32_t after_pid,
	struct process_info *out)
{
	const struct lslocks_test_state *state;
	size_t index;

	state = (const struct lslocks_test_state *)context;
	for (index = 0U; index < state->proc_count; index++) {
		if (state->procs[index].info.pid > after_pid) {
			*out = state->procs[index].info;
			return 0;
		}
	}

	return ENOENT;
}

/* Unused file stub for procfile_source completeness. */
static int
fake_next_file(
	void *context,
	int32_t pid,
	uint32_t last_slot,
	int32_t last_index,
	struct system_process_file *out)
{
	(void)context;
	(void)pid;
	(void)last_slot;
	(void)last_index;
	(void)out;
	return ENOENT;
}

/* Returns the next synthetic record lock for pid. */
static int
fake_next_lock(
	void *context,
	int32_t pid,
	int32_t last_descriptor,
	uint32_t last_ordinal,
	struct system_process_lock *out)
{
	const struct lslocks_test_state *state;
	const struct lslocks_test_proc *proc;
	size_t index;

	state = (const struct lslocks_test_state *)context;
	proc = NULL;
	for (index = 0U; index < state->proc_count; index++) {
		if (state->procs[index].info.pid == pid) {
			proc = &state->procs[index];
			break;
		}
	}
	if (proc == NULL)
		return ESRCH;

	for (index = 0U; index < proc->lock_count; index++) {
		const struct system_process_lock *rec;

		rec = &proc->locks[index];
		if (last_descriptor < 0 ||
		    rec->descriptor > last_descriptor ||
		    (rec->descriptor == last_descriptor && rec->ordinal > last_ordinal)) {
			*out = *rec;
			return 0;
		}
	}

	return ENOENT;
}

/* Runs lslocks_run capturing stdout and stderr into caller-supplied buffers. */
static int
run_lslocks_capture(
	const struct procfile_source *source,
	int argc,
	char **argv,
	char *out_buf,
	size_t out_size,
	char *err_buf,
	size_t err_size)
{
	char out_path[512];
	char err_path[512];
	FILE *out_fp;
	FILE *err_fp;
	size_t nread;
	int status;

	snprintf(out_path, sizeof(out_path), "%s/lslocks.out", test_workdir);
	snprintf(err_path, sizeof(err_path), "%s/lslocks.err", test_workdir);

	out_fp = fopen(out_path, "w+");
	err_fp = fopen(err_path, "w+");
	if (out_fp == NULL || err_fp == NULL) {
		if (out_fp != NULL)
			fclose(out_fp);
		if (err_fp != NULL)
			fclose(err_fp);
		failures++;
		return 1;
	}

	status = lslocks_run(argc, argv, source, out_fp, err_fp);

	rewind(out_fp);
	nread = fread(out_buf, 1U, out_size - 1U, out_fp);
	out_buf[nread] = '\0';

	rewind(err_fp);
	nread = fread(err_buf, 1U, err_size - 1U, err_fp);
	err_buf[nread] = '\0';

	fclose(out_fp);
	fclose(err_fp);
	return status;
}

/*
 * Verifies HOLDERS coalescing across forks, lowest-PID selection,
 * distinct range preservation, INT64_MAX -> 0 END mapping, and POSIX isolation.
 */
static void
test_holders_coalescing_and_ranges(
	void)
{
	struct system_process_lock locks_p100[3];
	struct system_process_lock locks_p105[2];
	struct system_process_lock locks_p120[1];
	struct lslocks_test_proc procs[3];
	struct lslocks_test_state state;
	struct procfile_source source;
	char out[8192];
	char err[2048];
	char *argv_json[] = {
		"lslocks",
		"-J",
		"-o",
		"COMMAND,PID,TYPE,SIZE,MODE,M,START,END,PATH,HOLDERS,INODE,DEV",
		NULL
	};
	char *argv_def[] = { "lslocks", NULL };
	int status;

	memset(locks_p100, 0, sizeof(locks_p100));
	memset(locks_p105, 0, sizeof(locks_p105));
	memset(locks_p120, 0, sizeof(locks_p120));
	memset(procs, 0, sizeof(procs));

	/*
	 * PID 100 holds:
	 *   0: FLOCK WRITE whole-file (description 700, INT64_MAX -> END 0)
	 *   1: OFD READ range [0..99] (description 800)
	 *   2: OFD READ range [200..299] (same description 800, distinct range!)
	 */
	locks_p100[0].version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	locks_p100[0].struct_size = sizeof(locks_p100[0]);
	locks_p100[0].pid = 100;
	locks_p100[0].descriptor = 3;
	locks_p100[0].ordinal = 0U;
	locks_p100[0].kind = KERN_SYSTEM_LOCK_FLOCK;
	locks_p100[0].type = KERN_SYSTEM_LOCK_WRITE;
	locks_p100[0].flags = 0U;
	locks_p100[0].start = 0;
	locks_p100[0].end = INT64_MAX;
	locks_p100[0].device = makedev(2, 1);
	locks_p100[0].inode = 4001ULL;
	locks_p100[0].description = 700ULL;
	locks_p100[0].size = 4096ULL;
	snprintf(locks_p100[0].path, sizeof(locks_p100[0].path), "/var/lock/db.lock");

	locks_p100[1].version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	locks_p100[1].struct_size = sizeof(locks_p100[1]);
	locks_p100[1].pid = 100;
	locks_p100[1].descriptor = 4;
	locks_p100[1].ordinal = 0U;
	locks_p100[1].kind = KERN_SYSTEM_LOCK_OFD;
	locks_p100[1].type = KERN_SYSTEM_LOCK_READ;
	locks_p100[1].start = 0;
	locks_p100[1].end = 99;
	locks_p100[1].device = makedev(2, 1);
	locks_p100[1].inode = 4002ULL;
	locks_p100[1].description = 800ULL;
	locks_p100[1].size = 1024ULL;
	snprintf(locks_p100[1].path, sizeof(locks_p100[1].path), "/var/lock/range.dat");

	locks_p100[2] = locks_p100[1];
	locks_p100[2].ordinal = 1U;
	locks_p100[2].start = 200;
	locks_p100[2].end = 299;

	/*
	 * PID 105 (forked child) shares description 700 (with WAITERS flag)
	 * and description 800 range [0..99].
	 */
	locks_p105[0] = locks_p100[0];
	locks_p105[0].pid = 105;
	locks_p105[0].flags = KERN_SYSTEM_LOCK_WAITERS;

	locks_p105[1] = locks_p100[1];
	locks_p105[1].pid = 105;

	/*
	 * PID 120 holds a POSIX lock (description == 0) on the same inode/range
	 * as a separate lock row, plus shares description 700 with PID 100 and 105.
	 */
	locks_p120[0].version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	locks_p120[0].struct_size = sizeof(locks_p120[0]);
	locks_p120[0].pid = 120;
	locks_p120[0].descriptor = 5;
	locks_p120[0].ordinal = 0U;
	locks_p120[0].kind = KERN_SYSTEM_LOCK_POSIX;
	locks_p120[0].type = KERN_SYSTEM_LOCK_READ;
	locks_p120[0].flags = KERN_SYSTEM_LOCK_WAITERS;
	locks_p120[0].start = 10;
	locks_p120[0].end = 50;
	locks_p120[0].device = makedev(2, 1);
	locks_p120[0].inode = 4002ULL;
	locks_p120[0].description = 0ULL;
	locks_p120[0].size = 1024ULL;
	snprintf(locks_p120[0].path, sizeof(locks_p120[0].path), "/var/lock/range.dat");

	procs[0].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[0].info.struct_size = sizeof(procs[0].info);
	procs[0].info.pid = 100;
	snprintf(procs[0].info.command, sizeof(procs[0].info.command), "parent");
	procs[0].lock_count = 3U;
	procs[0].locks = locks_p100;

	procs[1].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[1].info.struct_size = sizeof(procs[1].info);
	procs[1].info.pid = 105;
	snprintf(procs[1].info.command, sizeof(procs[1].info.command), "worker");
	procs[1].lock_count = 2U;
	procs[1].locks = locks_p105;

	procs[2].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[2].info.struct_size = sizeof(procs[2].info);
	procs[2].info.pid = 120;
	snprintf(procs[2].info.command, sizeof(procs[2].info.command), "posixd");
	procs[2].lock_count = 1U;
	procs[2].locks = locks_p120;

	state.proc_count = 3U;
	state.procs = procs;
	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	status = run_lslocks_capture(&source, 4, argv_json, out, sizeof(out), err, sizeof(err));
	check_true("lslocks -J exits 0", status == 0);
	check_contains("JSON root locks", out, "\"locks\": [");
	check_contains("FLOCK coalesced holders 100,105",
		       out,
		       "\"command\": \"parent\", \"pid\": 100, \"type\": \"FLOCK\", \"size\": \"4K\", \"mode\": \"WRITE*\", \"m\": 0, \"start\": 0, \"end\": 0, \"path\": \"/var/lock/db.lock\", \"holders\": \"100,105\", \"inode\": 4001, \"dev\": \"2:1\"");
	check_contains("OFDLCK range 0..99 coalesced",
		       out,
		       "\"type\": \"OFDLCK\", \"size\": \"1K\", \"mode\": \"READ\", \"m\": 0, \"start\": 0, \"end\": 99, \"path\": \"/var/lock/range.dat\", \"holders\": \"100,105\"");
	check_contains("OFDLCK range 200..299 kept separate",
		       out,
		       "\"type\": \"OFDLCK\", \"size\": \"1K\", \"mode\": \"READ\", \"m\": 0, \"start\": 200, \"end\": 299, \"path\": \"/var/lock/range.dat\", \"holders\": \"100\"");
	check_contains("POSIX lock with waiters",
		       out,
		       "\"command\": \"posixd\", \"pid\": 120, \"type\": \"POSIX\", \"size\": \"1K\", \"mode\": \"READ*\", \"m\": 0, \"start\": 10, \"end\": 50, \"path\": \"/var/lock/range.dat\", \"holders\": \"120\"");
	check_not_contains("worker command not used as lowest-PID holder", out, "\"command\": \"worker\"");

	status = run_lslocks_capture(&source, 1, argv_def, out, sizeof(out), err, sizeof(err));
	check_true("default lslocks exits 0", status == 0);
	check_contains("default header", out, "COMMAND");
	check_contains("default M column", out, " M ");
	check_contains("WRITE*", out, "WRITE*");
}

/* Verifies -b, -p, -r, -n, -u, -l, -h, and error handling. */
static void
test_formats_and_options(
	void)
{
	struct system_process_lock locks_p1[1];
	struct system_process_lock locks_p2[1];
	struct lslocks_test_proc procs[2];
	struct lslocks_test_state state;
	struct procfile_source source;
	char out[8192];
	char err[2048];
	char *argv_bytes[] = { "lslocks", "-b", "-n", "-r", "-u", "-p", "20", "-o", "PID,SIZE,END", NULL };
	char *argv_list[] = { "lslocks", "-l", NULL };
	char *argv_help[] = { "lslocks", "-h", NULL };
	char *argv_bad[] = { "lslocks", "-p", "abc", NULL };
	int status;

	memset(locks_p1, 0, sizeof(locks_p1));
	memset(locks_p2, 0, sizeof(locks_p2));
	memset(procs, 0, sizeof(procs));

	locks_p1[0].version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	locks_p1[0].struct_size = sizeof(locks_p1[0]);
	locks_p1[0].pid = 10;
	locks_p1[0].descriptor = 1;
	locks_p1[0].kind = KERN_SYSTEM_LOCK_POSIX;
	locks_p1[0].type = KERN_SYSTEM_LOCK_READ;
	locks_p1[0].size = 2048ULL;
	locks_p1[0].end = 100;

	locks_p2[0].version = KERN_SYSTEM_PROCESS_LOCK_VERSION;
	locks_p2[0].struct_size = sizeof(locks_p2[0]);
	locks_p2[0].pid = 20;
	locks_p2[0].descriptor = 2;
	locks_p2[0].kind = KERN_SYSTEM_LOCK_FLOCK;
	locks_p2[0].type = KERN_SYSTEM_LOCK_WRITE;
	locks_p2[0].size = 8192ULL;
	locks_p2[0].end = INT64_MAX;

	procs[0].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[0].info.struct_size = sizeof(procs[0].info);
	procs[0].info.pid = 10;
	snprintf(procs[0].info.command, sizeof(procs[0].info.command), "one");
	procs[0].lock_count = 1U;
	procs[0].locks = locks_p1;

	procs[1].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[1].info.struct_size = sizeof(procs[1].info);
	procs[1].info.pid = 20;
	snprintf(procs[1].info.command, sizeof(procs[1].info.command), "two");
	procs[1].lock_count = 1U;
	procs[1].locks = locks_p2;

	state.proc_count = 2U;
	state.procs = procs;
	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	status = run_lslocks_capture(&source, 9, argv_bytes, out, sizeof(out), err, sizeof(err));
	check_true("lslocks -b -n -r -u -p 20 exits 0", status == 0);
	check_not_contains("-n omits header", out, "PID SIZE");
	check_not_contains("-p 20 omits pid 10", out, "10 ");
	check_contains("-b prints 8192 and END 0", out, "20 8192 0");

	status = run_lslocks_capture(&source, 2, argv_list, out, sizeof(out), err, sizeof(err));
	check_true("lslocks -l exits 0", status == 0);
	check_contains("-l lists HOLDERS", out, "HOLDERS");

	status = run_lslocks_capture(&source, 2, argv_help, out, sizeof(out), err, sizeof(err));
	check_true("lslocks -h exits 0", status == 0);
	check_contains("-h prints usage", out, "usage: lslocks");

	status = run_lslocks_capture(&source, 3, argv_bad, out, sizeof(out), err, sizeof(err));
	check_true("invalid -p fails", status != 0);
}

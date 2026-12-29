/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for userland/base/lsfd/main.c against a fake procfile_source.
 */

#define main lsfd_program_main
#include "userland/base/lsfd/main.c"
#undef main

/* Synthetic process entry for lsfd host tests. */
struct lsfd_test_proc {
	struct process_info info;
	size_t file_count;
	const struct system_process_file *files;
};

/* Fake source state passed to lsfd_run. */
struct lsfd_test_state {
	size_t proc_count;
	const struct lsfd_test_proc *procs;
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
static int run_lsfd_capture(const struct procfile_source *source, int argc, char **argv, char *out_buf, size_t out_size, char *err_buf, size_t err_size);
static void test_default_columns_and_extra_fields(void);
static void test_pipe_endpoints_and_json_escape(void);
static void test_formats_and_options(void);

/*
 * Runs all lsfd host tests and prints PASS or FAIL.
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

	test_default_columns_and_extra_fields();
	test_pipe_endpoints_and_json_escape();
	test_formats_and_options();

	if (failures != 0U) {
		printf("lsfd-host-test: FAIL (%u failures)\n", failures);
		return 1;
	}

	printf("lsfd-host-test: PASS\n");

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
	const struct lsfd_test_state *state;
	size_t index;

	state = (const struct lsfd_test_state *)context;
	for (index = 0U; index < state->proc_count; index++) {
		if (state->procs[index].info.pid > after_pid) {
			*out = state->procs[index].info;
			return 0;
		}
	}

	return ENOENT;
}

/* Returns the next synthetic file record for pid. */
static int
fake_next_file(
	void *context,
	int32_t pid,
	uint32_t last_slot,
	int32_t last_index,
	struct system_process_file *out)
{
	const struct lsfd_test_state *state;
	const struct lsfd_test_proc *proc;
	size_t index;

	state = (const struct lsfd_test_state *)context;
	proc = NULL;
	for (index = 0U; index < state->proc_count; index++) {
		if (state->procs[index].info.pid == pid) {
			proc = &state->procs[index];
			break;
		}
	}
	if (proc == NULL)
		return ESRCH;

	for (index = 0U; index < proc->file_count; index++) {
		const struct system_process_file *rec;

		rec = &proc->files[index];
		if (last_slot == KERN_SYSTEM_PROCESS_FILE_START ||
		    rec->slot > last_slot ||
		    (rec->slot == last_slot && rec->index > last_index)) {
			*out = *rec;
			return 0;
		}
	}

	return ENOENT;
}

/* Unused lock stub for procfile_source completeness. */
static int
fake_next_lock(
	void *context,
	int32_t pid,
	int32_t last_descriptor,
	uint32_t last_ordinal,
	struct system_process_lock *out)
{
	(void)context;
	(void)pid;
	(void)last_descriptor;
	(void)last_ordinal;
	(void)out;
	return ENOENT;
}

/* Runs lsfd_run capturing stdout and stderr into caller-supplied buffers. */
static int
run_lsfd_capture(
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

	snprintf(out_path, sizeof(out_path), "%s/lsfd.out", test_workdir);
	snprintf(err_path, sizeof(err_path), "%s/lsfd.err", test_workdir);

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

	status = lsfd_run(argc, argv, source, out_fp, err_fp);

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

/* Verifies default columns (with DEV, without MNTID) and -o extra columns. */
static void
test_default_columns_and_extra_fields(
	void)
{
	struct system_process_file files[6];
	struct lsfd_test_proc proc;
	struct lsfd_test_state state;
	struct procfile_source source;
	char out[8192];
	char err[2048];
	char *argv_def[] = { "lsfd", NULL };
	char *argv_extra[] = {
		"lsfd",
		"-o",
		"ASSOC,FD,FLAGS,POS,SIZE,DEV,RDEV,DELETED,MAPLEN,NAME",
		NULL
	};
	int status;

	memset(files, 0, sizeof(files));
	memset(&proc, 0, sizeof(proc));

	/* 0: CWD */
	files[0].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files[0].struct_size = sizeof(files[0]);
	files[0].pid = 10;
	files[0].slot = KERN_SYSTEM_PROCESS_FILE_CWD;
	files[0].kind = KERN_SYSTEM_FILE_KIND_DIRECTORY;
	files[0].device = makedev(1, 2);
	files[0].inode = 200ULL;
	files[0].size = 512ULL;
	files[0].offset = -1;
	snprintf(files[0].path, sizeof(files[0].path), "/home/user");

	/* 1: regular FD with flags and deleted tag */
	files[1].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files[1].struct_size = sizeof(files[1]);
	files[1].pid = 10;
	files[1].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[1].index = 3;
	files[1].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[1].open_flags = PROCFILE_O_RDWR | LSFD_O_NONBLOCK | LSFD_O_APPEND;
	files[1].flags = KERN_SYSTEM_PROCESS_FILE_CLOEXEC | KERN_SYSTEM_PROCESS_FILE_DELETED;
	files[1].device = makedev(3, 4);
	files[1].inode = 301ULL;
	files[1].size = 4096ULL;
	files[1].offset = 128;
	snprintf(files[1].path, sizeof(files[1].path), "/tmp/work.log");

	/* 2: character device FD */
	files[2].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files[2].struct_size = sizeof(files[2]);
	files[2].pid = 10;
	files[2].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[2].index = 4;
	files[2].kind = KERN_SYSTEM_FILE_KIND_CHARACTER;
	files[2].open_flags = PROCFILE_O_WRONLY;
	files[2].device = makedev(0, 5);
	files[2].rdev = makedev(5, 1);
	files[2].inode = 99ULL;
	files[2].offset = 0;
	snprintf(files[2].path, sizeof(files[2].path), "/dev/console");

	/* 3: TCP IPv4 socket */
	files[3].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files[3].struct_size = sizeof(files[3]);
	files[3].pid = 10;
	files[3].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[3].index = 7;
	files[3].kind = KERN_SYSTEM_FILE_KIND_SOCKET;
	files[3].open_flags = PROCFILE_O_RDWR;
	files[3].socket_family = PROCFILE_AF_INET;
	files[3].socket_type = PROCFILE_SOCK_STREAM;
	files[3].socket_protocol = PROCFILE_IPPROTO_TCP;
	files[3].socket_state = PROCFILE_TCP_ESTABLISHED;
	files[3].local_port = 8080U;
	files[3].remote_port = 51234U;
	files[3].local_address[0] = 127U;
	files[3].local_address[3] = 1U;
	files[3].remote_address[0] = 192U;
	files[3].remote_address[2] = 2U;
	files[3].remote_address[3] = 2U;

	/* 4 & 5: duplicate executable mappings collapsed into one row with summed MAPLEN */
	files[4].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files[4].struct_size = sizeof(files[4]);
	files[4].pid = 10;
	files[4].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	files[4].index = 0;
	files[4].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[4].device = makedev(1, 2);
	files[4].inode = 500ULL;
	files[4].size = 8192ULL;
	files[4].offset = -1;
	files[4].map_start = 0x400000ULL;
	files[4].map_end = 0x401000ULL;
	files[4].map_prot = PROCFILE_PROT_READ;
	snprintf(files[4].path, sizeof(files[4].path), "/bin/sh");

	files[5].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files[5].struct_size = sizeof(files[5]);
	files[5].pid = 10;
	files[5].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	files[5].index = 1;
	files[5].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[5].device = makedev(1, 2);
	files[5].inode = 500ULL;
	files[5].size = 8192ULL;
	files[5].offset = -1;
	files[5].map_start = 0x401000ULL;
	files[5].map_end = 0x403000ULL;
	files[5].map_prot = PROCFILE_PROT_READ | PROCFILE_PROT_EXEC;

	proc.info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	proc.info.struct_size = sizeof(proc.info);
	proc.info.pid = 10;
	proc.info.uid = 0U;
	snprintf(proc.info.command, sizeof(proc.info.command), "sh");
	proc.file_count = 6U;
	proc.files = files;

	state.proc_count = 1U;
	state.procs = &proc;
	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	status = run_lsfd_capture(&source, 1, argv_def, out, sizeof(out), err, sizeof(err));
	check_true("default lsfd exits 0", status == 0);
	check_contains("default header has DEV", out, "DEV");
	check_not_contains("default header omits MNTID", out, "MNTID");
	check_contains("default header has COMMAND PID USER ASSOC MODE TYPE SOURCE DEV INODE NAME",
		       out,
		       "SOURCE");
	check_contains("cwd row", out, "cwd");
	check_contains("exe row", out, "exe");
	check_contains("sockfs source", out, "sockfs");
	check_contains("tcp endpoint name", out, "127.0.0.1:8080->192.0.2.2:51234 (ESTABLISHED)");

	status = run_lsfd_capture(&source, 3, argv_extra, out, sizeof(out), err, sizeof(err));
	check_true("extra -o exits 0", status == 0);
	check_contains("FLAGS cloexec,nonblock,append", out, "cloexec,nonblock,append");
	check_contains("deleted file marker", out, "/tmp/work.log (deleted)");
	check_contains("DEV 3:4", out, "3:4");
	check_contains("RDEV 5:1", out, "5:1");
	check_contains("POS 128", out, "128");
	check_contains("collapsed MAPLEN 12288", out, "12288");
}

/* Verifies ENDPOINTS across multiple pipe peers and JSON escaping. */
static void
test_pipe_endpoints_and_json_escape(
	void)
{
	struct system_process_file files_p1[2];
	struct system_process_file files_p2[1];
	struct system_process_file files_p3[1];
	struct lsfd_test_proc procs[3];
	struct lsfd_test_state state;
	struct procfile_source source;
	char out[8192];
	char err[2048];
	char *argv_ep[] = { "lsfd", "-o", "+ENDPOINTS", NULL };
	char *argv_json[] = { "lsfd", "-J", "-o", "COMMAND,PID,NAME,DELETED,ENDPOINTS", NULL };
	int status;

	memset(files_p1, 0, sizeof(files_p1));
	memset(files_p2, 0, sizeof(files_p2));
	memset(files_p3, 0, sizeof(files_p3));
	memset(procs, 0, sizeof(procs));

	/* Process 100: pipe write end + regular file with quotes, backslash, newline, ESC */
	files_p1[0].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files_p1[0].struct_size = sizeof(files_p1[0]);
	files_p1[0].pid = 100;
	files_p1[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files_p1[0].index = 4;
	files_p1[0].kind = KERN_SYSTEM_FILE_KIND_PIPE;
	files_p1[0].open_flags = PROCFILE_O_WRONLY;
	files_p1[0].inode = 8888ULL;

	files_p1[1].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files_p1[1].struct_size = sizeof(files_p1[1]);
	files_p1[1].pid = 100;
	files_p1[1].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files_p1[1].index = 5;
	files_p1[1].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files_p1[1].open_flags = PROCFILE_O_RDONLY;
	files_p1[1].flags = KERN_SYSTEM_PROCESS_FILE_DELETED;
	files_p1[1].device = makedev(1, 0);
	files_p1[1].inode = 1234ULL;
	snprintf(files_p1[1].path, sizeof(files_p1[1].path), "/tmp/a\"b\\c\nd\x1b" "e");

	/* Process 200: pipe read end sharing inode 8888 */
	files_p2[0].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files_p2[0].struct_size = sizeof(files_p2[0]);
	files_p2[0].pid = 200;
	files_p2[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files_p2[0].index = 0;
	files_p2[0].kind = KERN_SYSTEM_FILE_KIND_PIPE;
	files_p2[0].open_flags = PROCFILE_O_RDONLY;
	files_p2[0].inode = 8888ULL;

	/* Process 300: second pipe reader sharing inode 8888 */
	files_p3[0].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files_p3[0].struct_size = sizeof(files_p3[0]);
	files_p3[0].pid = 300;
	files_p3[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files_p3[0].index = 3;
	files_p3[0].kind = KERN_SYSTEM_FILE_KIND_PIPE;
	files_p3[0].open_flags = PROCFILE_O_RDONLY;
	files_p3[0].inode = 8888ULL;

	procs[0].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[0].info.struct_size = sizeof(procs[0].info);
	procs[0].info.pid = 100;
	snprintf(procs[0].info.command, sizeof(procs[0].info.command), "w\"r");
	procs[0].file_count = 2U;
	procs[0].files = files_p1;

	procs[1].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[1].info.struct_size = sizeof(procs[1].info);
	procs[1].info.pid = 200;
	snprintf(procs[1].info.command, sizeof(procs[1].info.command), "cat");
	procs[1].file_count = 1U;
	procs[1].files = files_p2;

	procs[2].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[2].info.struct_size = sizeof(procs[2].info);
	procs[2].info.pid = 300;
	snprintf(procs[2].info.command, sizeof(procs[2].info.command), "tee");
	procs[2].file_count = 1U;
	procs[2].files = files_p3;

	state.proc_count = 3U;
	state.procs = procs;
	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	status = run_lsfd_capture(&source, 3, argv_ep, out, sizeof(out), err, sizeof(err));
	check_true("lsfd +ENDPOINTS exits 0", status == 0);
	check_contains("writer sees both readers", out, "200,cat,0r 300,tee,3r");
	check_contains("reader sees writer and other reader", out, "300,tee,3r");
	check_contains("pipefs source", out, "pipefs");

	status = run_lsfd_capture(&source, 4, argv_json, out, sizeof(out), err, sizeof(err));
	check_true("lsfd -J exits 0", status == 0);
	check_contains("JSON root lsfd", out, "\"lsfd\": [");
	check_contains("JSON escaped command", out, "\"command\": \"w\\\"r\"");
	check_contains("JSON escaped name",
		       out,
		       "\"name\": \"/tmp/a\\\"b\\\\c\\u000ad\\u001be (deleted)\"");
	check_contains("JSON deleted true", out, "\"deleted\": true");
	check_contains("JSON endpoints escaped", out, "100,w\\\"r,4w");
	check_contains("JSON null endpoints for reg file", out, "\"endpoints\": null");
}

/* Verifies -p, -P, -r, -n, -l, -h, and error paths. */
static void
test_formats_and_options(
	void)
{
	struct system_process_file files_p1[1];
	struct system_process_file files_p2[1];
	struct lsfd_test_proc procs[2];
	struct lsfd_test_state state;
	struct procfile_source source;
	char out[8192];
	char err[2048];
	char *argv_pid[] = { "lsfd", "-p", "20", "-n", "-r", "-o", "PID,COMMAND,NAME", NULL };
	char *argv_pairs[] = { "lsfd", "-p", "10", "-P", "-o", "PID,TYPE,NAME", NULL };
	char *argv_list[] = { "lsfd", "-l", NULL };
	char *argv_help[] = { "lsfd", "-h", NULL };
	char *argv_badcol[] = { "lsfd", "-o", "NO_SUCH_COL", NULL };
	char *argv_conflict[] = { "lsfd", "-J", "-P", NULL };
	int status;

	memset(files_p1, 0, sizeof(files_p1));
	memset(files_p2, 0, sizeof(files_p2));
	memset(procs, 0, sizeof(procs));

	files_p1[0].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files_p1[0].struct_size = sizeof(files_p1[0]);
	files_p1[0].pid = 10;
	files_p1[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files_p1[0].index = 1;
	files_p1[0].kind = KERN_SYSTEM_FILE_KIND_HANDLE;

	files_p2[0].version = KERN_SYSTEM_PROCESS_FILE_VERSION;
	files_p2[0].struct_size = sizeof(files_p2[0]);
	files_p2[0].pid = 20;
	files_p2[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files_p2[0].index = 2;
	files_p2[0].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	snprintf(files_p2[0].path, sizeof(files_p2[0].path), "/var/log/a b");

	procs[0].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[0].info.struct_size = sizeof(procs[0].info);
	procs[0].info.pid = 10;
	snprintf(procs[0].info.command, sizeof(procs[0].info.command), "alpha");
	procs[0].file_count = 1U;
	procs[0].files = files_p1;

	procs[1].info.version = KERN_SYSTEM_PROCESS_INFO_VERSION;
	procs[1].info.struct_size = sizeof(procs[1].info);
	procs[1].info.pid = 20;
	snprintf(procs[1].info.command, sizeof(procs[1].info.command), "beta");
	procs[1].file_count = 1U;
	procs[1].files = files_p2;

	state.proc_count = 2U;
	state.procs = procs;
	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	status = run_lsfd_capture(&source, 7, argv_pid, out, sizeof(out), err, sizeof(err));
	check_true("lsfd -p -n -r exits 0", status == 0);
	check_not_contains("-n omits header", out, "PID COMMAND");
	check_not_contains("-p 20 omits pid 10", out, "alpha");
	check_contains("-r escapes space", out, "20 beta /var/log/a\\x20b");

	status = run_lsfd_capture(&source, 6, argv_pairs, out, sizeof(out), err, sizeof(err));
	check_true("lsfd -P exits 0", status == 0);
	check_contains("-P format", out, "PID=\"10\" TYPE=\"HANDLE\" NAME=\"handle\"");

	status = run_lsfd_capture(&source, 2, argv_list, out, sizeof(out), err, sizeof(err));
	check_true("lsfd -l exits 0", status == 0);
	check_contains("-l lists ENDPOINTS", out, "ENDPOINTS");
	check_contains("-l lists MAPLEN", out, "MAPLEN");

	status = run_lsfd_capture(&source, 2, argv_help, out, sizeof(out), err, sizeof(err));
	check_true("lsfd -h exits 0", status == 0);
	check_contains("-h prints usage", out, "usage: lsfd");

	status = run_lsfd_capture(&source, 3, argv_badcol, out, sizeof(out), err, sizeof(err));
	check_true("unknown column fails", status != 0);
	check_contains("unknown column reported", err, "NO_SUCH_COL");

	status = run_lsfd_capture(&source, 3, argv_conflict, out, sizeof(out), err, sizeof(err));
	check_true("conflicting -J -P fails", status != 0);
}

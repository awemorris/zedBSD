/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host unit tests for userland/base/lsof/main.c against a fake procfile_source.
 */

#define main lsof_program_main
#include "userland/base/lsof/main.c"
#undef main

/* Synthetic process table for lsof command tests. */
struct lsof_test_proc {
	struct process_info info;
	int file_error_after;
	int file_error_code;
	size_t file_count;
	const struct system_process_file *files;
};

/* Fake source state passed to lsof_run. */
struct lsof_test_state {
	size_t proc_count;
	const struct lsof_test_proc *procs;
	int flood_fds;
};

/* Number of failed assertions. */
static unsigned failures;

/* Working directory inside build/tmp for file/dir/+D fixtures. */
static const char *test_workdir;

static void check_true(const char *what, int cond);
static void check_contains(const char *what, const char *haystack, const char *needle);
static void check_not_contains(const char *what, const char *haystack, const char *needle);
static int fake_next_process(void *context, int32_t after_pid, struct process_info *out);
static int fake_next_file(void *context, int32_t pid, uint32_t last_slot, int32_t last_index, struct system_process_file *out);
static int fake_next_lock(void *context, int32_t pid, int32_t last_descriptor, uint32_t last_ordinal, struct system_process_lock *out);
static int run_lsof_capture(const struct procfile_source *source, int argc, char **argv, char *out_buf, size_t out_size, char *err_buf, size_t err_size);
static void test_formatting_and_escaping(void);
static void test_filters_and_and_mode(void);
static void test_all_i_forms(void);
static void test_dir_and_file_operands(void);
static void test_limits_and_empty_exit(void);

/*
 * Runs all lsof host tests and prints PASS or FAIL.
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

	test_formatting_and_escaping();
	test_filters_and_and_mode();
	test_all_i_forms();
	test_dir_and_file_operands();
	test_limits_and_empty_exit();

	if (failures != 0U) {
		printf("lsof-host-test: FAIL (%u failures)\n", failures);
		return 1;
	}

	printf("lsof-host-test: PASS\n");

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
	const struct lsof_test_state *state;
	size_t index;

	state = (const struct lsof_test_state *)context;
	if (state->flood_fds != 0) {
		if (after_pid < 0) {
			memset(out, 0, sizeof(*out));
			out->version = KERN_SYSTEM_PROCESS_INFO_VERSION;
			out->struct_size = sizeof(*out);
			out->pid = 77;
			snprintf(out->command, sizeof(out->command), "flood");
			return 0;
		}
		return ENOENT;
	}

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
	const struct lsof_test_state *state;
	const struct lsof_test_proc *proc;
	size_t index;

	state = (const struct lsof_test_state *)context;
	if (state->flood_fds != 0) {
		int32_t next_fd;

		if (pid != 77)
			return ESRCH;
		next_fd = last_slot == KERN_SYSTEM_PROCESS_FILE_START ? 0 : last_index + 1;
		if ((unsigned int)next_fd > PROCFILE_PROCESS_FD_MAX)
			return ENOENT;
		memset(out, 0, sizeof(*out));
		out->version = KERN_SYSTEM_PROCESS_FILE_VERSION;
		out->struct_size = sizeof(*out);
		out->pid = pid;
		out->slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
		out->index = next_fd;
		out->kind = KERN_SYSTEM_FILE_KIND_REGULAR;
		out->device = 1ULL;
		out->inode = (uint64_t)(next_fd + 1);
		return 0;
	}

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
			if (proc->file_error_code != 0 &&
			    index == (size_t)proc->file_error_after)
				return proc->file_error_code;
			*out = *rec;
			return 0;
		}
	}

	if (proc->file_error_code != 0 &&
	    proc->file_count == (size_t)proc->file_error_after)
		return proc->file_error_code;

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

/* Runs lsof_run capturing stdout and stderr into caller-supplied buffers. */
static int
run_lsof_capture(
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

	snprintf(out_path, sizeof(out_path), "%s/lsof.out", test_workdir);
	snprintf(err_path, sizeof(err_path), "%s/lsof.err", test_workdir);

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

	status = lsof_run(argc, argv, source, out_fp, err_fp);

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

/* Verifies columns, locks, deleted files, control char escaping, and -V/-t/-h. */
static void
test_formatting_and_escaping(
	void)
{
	struct system_process_file files[12];
	struct lsof_test_proc procs[3];
	struct lsof_test_state state;
	struct procfile_source source;
	char out[8192];
	char err[2048];
	char *argv_all[] = { "lsof", NULL };
	char *argv_v[] = { "lsof", "-V", NULL };
	char *argv_t[] = { "lsof", "-t", NULL };
	char *argv_h[] = { "lsof", "-h", NULL };
	int status;

	memset(files, 0, sizeof(files));
	memset(procs, 0, sizeof(procs));

	/* 0: cwd */
	files[0].slot = KERN_SYSTEM_PROCESS_FILE_CWD;
	files[0].kind = KERN_SYSTEM_FILE_KIND_DIRECTORY;
	files[0].device = makedev(1, 2);
	files[0].inode = 10U;
	snprintf(files[0].path, sizeof(files[0].path), "/home/test");

	/* 1: rtd */
	files[1].slot = KERN_SYSTEM_PROCESS_FILE_ROOT;
	files[1].kind = KERN_SYSTEM_FILE_KIND_DIRECTORY;
	files[1].device = makedev(1, 2);
	files[1].inode = 2U;
	snprintf(files[1].path, sizeof(files[1].path), "/");

	/* 2: deleted regular file with range write lock (0u + w) and control chars */
	files[2].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[2].index = 0;
	files[2].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[2].open_flags = PROCFILE_O_RDWR;
	files[2].flags = KERN_SYSTEM_PROCESS_FILE_DELETED |
			 KERN_SYSTEM_PROCESS_FILE_LOCK_WRITE;
	files[2].device = makedev(1, 2);
	files[2].inode = 200U;
	files[2].offset = 128;
	snprintf(files[2].path, sizeof(files[2].path), "/tmp/bad\x1b[31m\n\x7fname");

	/* 3: read-only whole-file lock (3rR) on BLK */
	files[3].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[3].index = 3;
	files[3].kind = KERN_SYSTEM_FILE_KIND_BLOCK;
	files[3].open_flags = PROCFILE_O_RDONLY;
	files[3].flags = KERN_SYSTEM_PROCESS_FILE_LOCK_READ |
			 KERN_SYSTEM_PROCESS_FILE_LOCK_WHOLE;
	files[3].rdev = makedev(8, 0);
	files[3].inode = 300U;
	files[3].offset = 512;
	snprintf(files[3].path, sizeof(files[3].path), "/dev/da0");

	/* 4: write-only CHR (4w) */
	files[4].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[4].index = 4;
	files[4].kind = KERN_SYSTEM_FILE_KIND_CHARACTER;
	files[4].open_flags = PROCFILE_O_WRONLY;
	files[4].rdev = makedev(5, 1);
	files[4].inode = 301U;
	files[4].offset = -1;
	snprintf(files[4].path, sizeof(files[4].path), "/dev/tty0");

	/* 5: anonymous pipe (FIFO) */
	files[5].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[5].index = 5;
	files[5].kind = KERN_SYSTEM_FILE_KIND_PIPE;
	files[5].open_flags = PROCFILE_O_RDONLY;
	files[5].inode = 9001U;
	files[5].offset = -1;

	/* 6: unix socket */
	files[6].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[6].index = 6;
	files[6].kind = KERN_SYSTEM_FILE_KIND_SOCKET;
	files[6].socket_family = PROCFILE_AF_UNIX;
	files[6].open_flags = PROCFILE_O_RDWR;
	files[6].inode = 9002U;
	files[6].offset = -1;
	snprintf(files[6].path, sizeof(files[6].path), "/var/run/app.sock");

	/* 7: IPv4 TCP ESTABLISHED */
	files[7].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[7].index = 7;
	files[7].kind = KERN_SYSTEM_FILE_KIND_SOCKET;
	files[7].socket_family = PROCFILE_AF_INET;
	files[7].socket_type = PROCFILE_SOCK_STREAM;
	files[7].socket_protocol = PROCFILE_IPPROTO_TCP;
	files[7].socket_state = PROCFILE_TCP_ESTABLISHED;
	files[7].local_address[0] = 127;
	files[7].local_address[3] = 1;
	files[7].local_port = 50000U;
	files[7].remote_address[0] = 127;
	files[7].remote_address[3] = 1;
	files[7].remote_port = 8080U;
	files[7].open_flags = PROCFILE_O_RDWR;
	files[7].offset = -1;

	/* 8: HANDLE */
	files[8].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[8].index = 8;
	files[8].kind = KERN_SYSTEM_FILE_KIND_HANDLE;
	files[8].open_flags = PROCFILE_O_RDWR;
	files[8].offset = -1;

	/* 9..10: duplicate mappings collapsing into txt */
	files[9].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	files[9].index = 0;
	files[9].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[9].device = makedev(1, 2);
	files[9].inode = 100U;
	files[9].size = 4096U;
	files[9].map_start = 0x1000U;
	files[9].map_end = 0x2000U;
	files[9].map_prot = PROCFILE_PROT_READ;
	snprintf(files[9].path, sizeof(files[9].path), "/usr/bin/prog");

	files[10].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	files[10].index = 1;
	files[10].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[10].device = makedev(1, 2);
	files[10].inode = 100U;
	files[10].size = 4096U;
	files[10].map_start = 0x2000U;
	files[10].map_end = 0x3000U;
	files[10].map_prot = PROCFILE_PROT_READ | PROCFILE_PROT_EXEC;

	/* 11: non-exec mapping -> mem */
	files[11].slot = KERN_SYSTEM_PROCESS_FILE_MAPPED;
	files[11].index = 2;
	files[11].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[11].device = makedev(1, 2);
	files[11].inode = 101U;
	files[11].size = 8192U;
	files[11].map_prot = PROCFILE_PROT_READ;
	snprintf(files[11].path, sizeof(files[11].path), "/lib/libfoo.so");

	procs[0].info.pid = 101;
	procs[0].info.uid = (uint32_t)getuid();
	snprintf(procs[0].info.command, sizeof(procs[0].info.command), "app\x1b\t");
	procs[0].file_count = 12U;
	procs[0].files = files;

	/* EACCES process */
	procs[1].info.pid = 102;
	procs[1].info.uid = 0U;
	procs[1].file_error_after = 0;
	procs[1].file_error_code = EACCES;

	/* ESRCH mid-walk process */
	procs[2].info.pid = 103;
	procs[2].info.uid = (uint32_t)getuid();
	snprintf(procs[2].info.command, sizeof(procs[2].info.command), "vanish");
	procs[2].file_count = 1U;
	procs[2].files = files;
	procs[2].file_error_after = 0;
	procs[2].file_error_code = ESRCH;

	state.proc_count = 3U;
	state.procs = procs;
	state.flood_fds = 0;

	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	status = run_lsof_capture(&source, 1, argv_all, out, sizeof(out), err, sizeof(err));
	check_true("lsof default exit 0", status == 0);
	check_true("no stderr without -V", err[0] == '\0');
	check_contains("header present", out, "COMMAND");
	check_contains("header SIZE/OFF", out, "SIZE/OFF");
	check_contains("escaped command", out, "app\\033\\011");
	check_contains("cwd", out, "cwd");
	check_contains("rtd", out, "rtd");
	check_contains("txt collapsed", out, "txt");
	check_contains("mem", out, "mem");
	check_contains("0uw lock", out, "0uw");
	check_contains("3rR lock", out, "3rR");
	check_contains("4w CHR", out, "4w");
	check_contains("CHR device", out, "5,1");
	check_contains("BLK device", out, "8,0");
	check_contains("FIFO pipe", out, "pipe");
	check_contains("unix socket", out, "unix");
	check_contains("unix path", out, "/var/run/app.sock");
	check_contains("IPv4 TCP", out, "127.0.0.1:50000->127.0.0.1:8080 (ESTABLISHED)");
	check_contains("HANDLE type", out, "HANDLE");
	check_contains("escaped deleted path", out, "/tmp/bad\\033[31m\\012\\177name (deleted)");
	check_not_contains("raw ESC stripped", out, "\x1b");

	status = run_lsof_capture(&source, 2, argv_v, out, sizeof(out), err, sizeof(err));
	check_true("lsof -V exit 0", status == 0);
	check_contains("-V reports 1 skipped process", err, "1 process(es) skipped");

	status = run_lsof_capture(&source, 2, argv_t, out, sizeof(out), err, sizeof(err));
	check_true("lsof -t exit 0", status == 0);
	check_true("lsof -t prints single pid", strcmp(out, "101\n") == 0);

	status = run_lsof_capture(&source, 2, argv_h, out, sizeof(out), err, sizeof(err));
	check_true("lsof -h exit 0", status == 0);
	check_contains("-h prints usage", out, "usage: lsof");
}

/* Exercises -p, -u, -c prefix, and -a (AND) vs default OR. */
static void
test_filters_and_and_mode(
	void)
{
	struct system_process_file f10[2];
	struct system_process_file f20[1];
	struct lsof_test_proc procs[2];
	struct lsof_test_state state;
	struct procfile_source source;
	char out[4096];
	char err[1024];
	char *argv_or[] = { "lsof", "-p", "10", "-i:8080", NULL };
	char *argv_and[] = { "lsof", "-a", "-p", "10", "-i:8080", NULL };
	char *argv_and_ok[] = { "lsof", "-a", "-p", "10", "-c", "alp", "-i:9000", NULL };
	char *argv_uid[] = { "lsof", "-u", "2000", "-t", NULL };
	int status;

	memset(f10, 0, sizeof(f10));
	memset(f20, 0, sizeof(f20));
	memset(procs, 0, sizeof(procs));

	f10[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	f10[0].index = 3;
	f10[0].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	snprintf(f10[0].path, sizeof(f10[0].path), "/var/log/a");

	f10[1].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	f10[1].index = 4;
	f10[1].kind = KERN_SYSTEM_FILE_KIND_SOCKET;
	f10[1].socket_family = PROCFILE_AF_INET;
	f10[1].socket_type = PROCFILE_SOCK_STREAM;
	f10[1].local_port = 9000U;

	f20[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	f20[0].index = 5;
	f20[0].kind = KERN_SYSTEM_FILE_KIND_SOCKET;
	f20[0].socket_family = PROCFILE_AF_INET;
	f20[0].socket_type = PROCFILE_SOCK_STREAM;
	f20[0].local_port = 8080U;

	procs[0].info.pid = 10;
	procs[0].info.uid = 1000U;
	snprintf(procs[0].info.command, sizeof(procs[0].info.command), "alpha");
	procs[0].file_count = 2U;
	procs[0].files = f10;

	procs[1].info.pid = 20;
	procs[1].info.uid = 2000U;
	snprintf(procs[1].info.command, sizeof(procs[1].info.command), "beta");
	procs[1].file_count = 1U;
	procs[1].files = f20;

	state.proc_count = 2U;
	state.procs = procs;
	state.flood_fds = 0;

	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	/* Without -a, -p 10 -i:8080 matches pid 10 files AND pid 20's :8080 socket. */
	status = run_lsof_capture(&source, 4, argv_or, out, sizeof(out), err, sizeof(err));
	check_true("OR mode exit 0", status == 0);
	check_contains("OR includes alpha", out, "alpha");
	check_contains("OR includes beta", out, "beta");

	/* With -a, -p 10 -i:8080 matches nothing -> exit 1. */
	status = run_lsof_capture(&source, 5, argv_and, out, sizeof(out), err, sizeof(err));
	check_true("AND mismatch exit 1", status == 1);
	check_true("AND mismatch empty out", out[0] == '\0');

	/* With -a, -p 10 -c alp -i:9000 matches only pid 10 port 9000. */
	status = run_lsof_capture(&source, 7, argv_and_ok, out, sizeof(out), err, sizeof(err));
	check_true("AND match exit 0", status == 0);
	check_contains("AND match port 9000", out, ":9000");
	check_not_contains("AND excludes /var/log/a", out, "/var/log/a");

	/* -u numeric UID */
	status = run_lsof_capture(&source, 4, argv_uid, out, sizeof(out), err, sizeof(err));
	check_true("-u numeric exit 0", status == 0);
	check_true("-u numeric selects pid 20", strcmp(out, "20\n") == 0);
}

/* Exercises all forms of -i[4|6][TCP|UDP][@host][:port] and invalid specs. */
static void
test_all_i_forms(
	void)
{
	struct system_process_file socks[4];
	struct lsof_test_proc proc;
	struct lsof_test_state state;
	struct procfile_source source;
	char out[4096];
	char err[1024];
	char *v_all[] = { "lsof", "-i", "-n", "-P", NULL };
	char *v_4[] = { "lsof", "-i4", NULL };
	char *v_6[] = { "lsof", "-i6", NULL };
	char *v_tcp[] = { "lsof", "-iTCP", NULL };
	char *v_udp[] = { "lsof", "-iUDP", NULL };
	char *v_4tcp[] = { "lsof", "-i4TCP@192.0.2.2:443", NULL };
	char *v_6udp[] = { "lsof", "-i6UDP@[::1]:5353", NULL };
	char *v_6host[] = { "lsof", "-i6@::1", NULL };
	char *v_4host[] = { "lsof", "-i@127.0.0.1", NULL };
	char *v_port[] = { "lsof", "-i:53", NULL };
	char *v_range[] = { "lsof", "-i:400-450", NULL };
	char *bad_host[] = { "lsof", "-i@localhost", NULL };
	char *bad_v4_v6[] = { "lsof", "-i4@[::1]", NULL };
	char *bad_port[] = { "lsof", "-i:http", NULL };
	int status;

	memset(socks, 0, sizeof(socks));
	memset(&proc, 0, sizeof(proc));

	/* 0: IPv4 TCP 192.0.2.1:12345 -> 192.0.2.2:443 */
	socks[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	socks[0].index = 3;
	socks[0].kind = KERN_SYSTEM_FILE_KIND_SOCKET;
	socks[0].socket_family = PROCFILE_AF_INET;
	socks[0].socket_type = PROCFILE_SOCK_STREAM;
	socks[0].socket_protocol = PROCFILE_IPPROTO_TCP;
	socks[0].socket_state = PROCFILE_TCP_ESTABLISHED;
	socks[0].local_address[0] = 192;
	socks[0].local_address[2] = 2;
	socks[0].local_address[3] = 1;
	socks[0].local_port = 12345U;
	socks[0].remote_address[0] = 192;
	socks[0].remote_address[2] = 2;
	socks[0].remote_address[3] = 2;
	socks[0].remote_port = 443U;

	/* 1: IPv4 UDP 127.0.0.1:53 */
	socks[1].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	socks[1].index = 4;
	socks[1].kind = KERN_SYSTEM_FILE_KIND_SOCKET;
	socks[1].socket_family = PROCFILE_AF_INET;
	socks[1].socket_type = PROCFILE_SOCK_DGRAM;
	socks[1].socket_protocol = PROCFILE_IPPROTO_UDP;
	socks[1].local_address[0] = 127;
	socks[1].local_address[3] = 1;
	socks[1].local_port = 53U;

	/* 2: IPv6 TCP [2001:db8::1]:80 */
	socks[2].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	socks[2].index = 5;
	socks[2].kind = KERN_SYSTEM_FILE_KIND_SOCKET;
	socks[2].socket_family = PROCFILE_AF_INET6;
	socks[2].socket_type = PROCFILE_SOCK_STREAM;
	socks[2].socket_protocol = PROCFILE_IPPROTO_TCP;
	socks[2].socket_state = PROCFILE_TCP_LISTEN;
	socks[2].local_address[0] = 0x20;
	socks[2].local_address[1] = 0x01;
	socks[2].local_address[2] = 0x0d;
	socks[2].local_address[3] = 0xb8;
	socks[2].local_address[15] = 0x01;
	socks[2].local_port = 80U;

	/* 3: IPv6 UDP [::1]:5353 */
	socks[3].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	socks[3].index = 6;
	socks[3].kind = KERN_SYSTEM_FILE_KIND_SOCKET;
	socks[3].socket_family = PROCFILE_AF_INET6;
	socks[3].socket_type = PROCFILE_SOCK_DGRAM;
	socks[3].socket_protocol = PROCFILE_IPPROTO_UDP;
	socks[3].local_address[15] = 0x01;
	socks[3].local_port = 5353U;

	proc.info.pid = 50;
	snprintf(proc.info.command, sizeof(proc.info.command), "netd");
	proc.file_count = 4U;
	proc.files = socks;

	state.proc_count = 1U;
	state.procs = &proc;
	state.flood_fds = 0;

	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	status = run_lsof_capture(&source, 4, v_all, out, sizeof(out), err, sizeof(err));
	check_true("-i -n -P exit 0", status == 0);
	check_contains("-i shows IPv4", out, "IPv4");
	check_contains("-i shows IPv6", out, "IPv6");

	status = run_lsof_capture(&source, 2, v_4, out, sizeof(out), err, sizeof(err));
	check_true("-i4 exit 0", status == 0);
	check_contains("-i4 has IPv4", out, "IPv4");
	check_not_contains("-i4 excludes IPv6", out, "IPv6");

	status = run_lsof_capture(&source, 2, v_6, out, sizeof(out), err, sizeof(err));
	check_true("-i6 exit 0", status == 0);
	check_contains("-i6 has IPv6", out, "[2001:db8::1]:80 (LISTEN)");
	check_not_contains("-i6 excludes IPv4", out, "IPv4");

	status = run_lsof_capture(&source, 2, v_tcp, out, sizeof(out), err, sizeof(err));
	check_true("-iTCP exit 0", status == 0);
	check_contains("-iTCP has TCP", out, "TCP");
	check_not_contains("-iTCP excludes UDP", out, "UDP");

	status = run_lsof_capture(&source, 2, v_udp, out, sizeof(out), err, sizeof(err));
	check_true("-iUDP exit 0", status == 0);
	check_contains("-iUDP has UDP", out, "UDP");
	check_not_contains("-iUDP excludes TCP", out, "TCP");

	status = run_lsof_capture(&source, 2, v_4tcp, out, sizeof(out), err, sizeof(err));
	check_true("-i4TCP@192.0.2.2:443 exit 0", status == 0);
	check_contains("-i4TCP matches remote", out, "192.0.2.1:12345->192.0.2.2:443");
	check_not_contains("-i4TCP excludes UDP", out, "5353");

	status = run_lsof_capture(&source, 2, v_6udp, out, sizeof(out), err, sizeof(err));
	check_true("-i6UDP@[::1]:5353 exit 0", status == 0);
	check_contains("-i6UDP matches [::1]:5353", out, "[::1]:5353");
	check_not_contains("-i6UDP excludes port 80", out, ":80 ");

	status = run_lsof_capture(&source, 2, v_6host, out, sizeof(out), err, sizeof(err));
	check_true("-i6@::1 exit 0", status == 0);
	check_contains("-i6@::1 matches [::1]:5353", out, "[::1]:5353");

	status = run_lsof_capture(&source, 2, v_4host, out, sizeof(out), err, sizeof(err));
	check_true("-i@127.0.0.1 exit 0", status == 0);
	check_contains("-i@127.0.0.1 matches 127.0.0.1:53", out, "127.0.0.1:53");
	check_not_contains("-i@127.0.0.1 excludes 192.0.2.1", out, "192.0.2.1");

	status = run_lsof_capture(&source, 2, v_port, out, sizeof(out), err, sizeof(err));
	check_true("-i:53 exit 0", status == 0);
	check_contains("-i:53 matches 53", out, "127.0.0.1:53");
	check_not_contains("-i:53 excludes 5353", out, "5353");

	status = run_lsof_capture(&source, 2, v_range, out, sizeof(out), err, sizeof(err));
	check_true("-i:400-450 exit 0", status == 0);
	check_contains("-i:400-450 matches 443", out, ":443");

	status = run_lsof_capture(&source, 2, bad_host, out, sizeof(out), err, sizeof(err));
	check_true("reject hostname in -i", status == 1);

	status = run_lsof_capture(&source, 2, bad_v4_v6, out, sizeof(out), err, sizeof(err));
	check_true("reject -i4 with IPv6", status == 1);

	status = run_lsof_capture(&source, 2, bad_port, out, sizeof(out), err, sizeof(err));
	check_true("reject service name port", status == 1);
}

/* Exercises +D (without following symlinks), file operand, and mount root /. */
static void
test_dir_and_file_operands(
	void)
{
	char tree_dir[512];
	char sub_dir[512];
	char outside_dir[512];
	char inside_file[512];
	char outside_file[512];
	char link_path[512];
	FILE *fp;
	struct stat st_in;
	struct stat st_out;
	struct stat st_root;
	struct system_process_file files[3];
	struct lsof_test_proc proc;
	struct lsof_test_state state;
	struct procfile_source source;
	char out[4096];
	char err[1024];
	char *argv_plus_d[4];
	char *argv_file[3];
	char *argv_root[] = { "lsof", "/", NULL };
	int status;

	snprintf(tree_dir, sizeof(tree_dir), "%s/tree", test_workdir);
	snprintf(sub_dir, sizeof(sub_dir), "%s/tree/sub", test_workdir);
	snprintf(outside_dir, sizeof(outside_dir), "%s/outside", test_workdir);
	snprintf(inside_file, sizeof(inside_file), "%s/tree/sub/inside.txt", test_workdir);
	snprintf(outside_file, sizeof(outside_file), "%s/outside/secret.txt", test_workdir);
	snprintf(link_path, sizeof(link_path), "%s/tree/link_out", test_workdir);

	mkdir(tree_dir, 0755);
	mkdir(sub_dir, 0755);
	mkdir(outside_dir, 0755);

	fp = fopen(inside_file, "w");
	check_true("create inside file", fp != NULL);
	if (fp != NULL)
		fclose(fp);

	fp = fopen(outside_file, "w");
	check_true("create outside file", fp != NULL);
	if (fp != NULL)
		fclose(fp);

	(void)symlink(outside_dir, link_path);

	check_true("stat inside file", stat(inside_file, &st_in) == 0);
	check_true("stat outside file", stat(outside_file, &st_out) == 0);
	check_true("stat /", stat("/", &st_root) == 0);

	memset(files, 0, sizeof(files));
	files[0].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[0].index = 3;
	files[0].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[0].device = (uint64_t)st_in.st_dev;
	files[0].inode = (uint64_t)st_in.st_ino;
	snprintf(files[0].path, sizeof(files[0].path), "%.255s", inside_file);

	files[1].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[1].index = 4;
	files[1].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[1].device = (uint64_t)st_out.st_dev;
	files[1].inode = (uint64_t)st_out.st_ino;
	snprintf(files[1].path, sizeof(files[1].path), "%.255s", outside_file);

	files[2].slot = KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR;
	files[2].index = 5;
	files[2].kind = KERN_SYSTEM_FILE_KIND_REGULAR;
	files[2].device = (uint64_t)st_root.st_dev;
	files[2].inode = 999999999ULL;
	snprintf(files[2].path, sizeof(files[2].path), "/root_device_file");

	memset(&proc, 0, sizeof(proc));
	proc.info.pid = 60;
	snprintf(proc.info.command, sizeof(proc.info.command), "treeapp");
	proc.file_count = 3U;
	proc.files = files;

	state.proc_count = 1U;
	state.procs = &proc;
	state.flood_fds = 0;

	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	argv_plus_d[0] = "lsof";
	argv_plus_d[1] = "+D";
	argv_plus_d[2] = tree_dir;
	argv_plus_d[3] = NULL;
	status = run_lsof_capture(&source, 3, argv_plus_d, out, sizeof(out), err, sizeof(err));
	check_true("+D exit 0", status == 0);
	check_contains("+D matches inside file", out, "inside.txt");
	check_not_contains("+D skips symlinked outside dir", out, "secret.txt");

	argv_file[0] = "lsof";
	argv_file[1] = outside_file;
	argv_file[2] = NULL;
	status = run_lsof_capture(&source, 2, argv_file, out, sizeof(out), err, sizeof(err));
	check_true("file operand exit 0", status == 0);
	check_contains("file operand matches secret.txt", out, "secret.txt");
	check_not_contains("file operand excludes inside.txt", out, "inside.txt");

	/* Mount root / matches any file on root st_dev regardless of inode. */
	status = run_lsof_capture(&source, 2, argv_root, out, sizeof(out), err, sizeof(err));
	check_true("/ mount operand exit 0", status == 0);
	check_contains("/ mount operand matches root device file", out, "/root_device_file");
}

/* Verifies exit 1 when empty and limit-exceeded logging + exit 1. */
static void
test_limits_and_empty_exit(
	void)
{
	struct lsof_test_state state;
	struct procfile_source source;
	char out[1024];
	char err[1024];
	char *argv_plain[] = { "lsof", NULL };
	int status;

	memset(&state, 0, sizeof(state));
	source.context = &state;
	source.next_process = fake_next_process;
	source.next_file = fake_next_file;
	source.next_lock = fake_next_lock;

	status = run_lsof_capture(&source, 1, argv_plain, out, sizeof(out), err, sizeof(err));
	check_true("empty list exits 1", status == 1);
	check_true("empty list prints no header", out[0] == '\0');

	state.flood_fds = 1;
	status = run_lsof_capture(&source, 1, argv_plain, out, sizeof(out), err, sizeof(err));
	check_true("limit exceeded exits 1", status == 1);
	check_contains("limit exceeded logs error", err, "limit exceeded");
}

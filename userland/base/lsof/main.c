/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lsof command: lists open files, directories, file-backed memory
 * mappings, pipes, and sockets held by processes.
 */

#include <sys/ioctl.h>

#include "userland/base/common/procfile.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

/* Initial capacity for dynamic filter lists and formatted rows. */
#define LSOF_FIRST_CAPACITY	16U

/* Maximum port number accepted by -i. */
#define LSOF_PORT_MAX		65535UL

/* Text buffer sizes for formatted columns. */
#define LSOF_FD_TEXT_MAX	32U
#define LSOF_TYPE_TEXT_MAX	16U
#define LSOF_DEVICE_TEXT_MAX	32U
#define LSOF_SIZE_TEXT_MAX	32U
#define LSOF_NODE_TEXT_MAX	32U
#define LSOF_USER_TEXT_MAX	64U
#define LSOF_COMMAND_TEXT_MAX	264U
#define LSOF_NAME_TEXT_MAX	1088U
#define LSOF_INET_ADDR_MAX	64U

/* Network protocol filter values for -i. */
#define LSOF_PROTO_ANY		0U
#define LSOF_PROTO_TCP		1U
#define LSOF_PROTO_UDP		2U

/* Network address family filter values for -i. */
#define LSOF_FAMILY_ANY		0U
#define LSOF_FAMILY_IPV4	4U
#define LSOF_FAMILY_IPV6	6U

/*
 * One parsed -i network selection clause.
 *
 * Each field restricts matching IPv4/IPv6 sockets when its corresponding
 * flag is set; otherwise that attribute matches any value.
 */
struct lsof_net_spec {
	unsigned int family;
	unsigned int protocol;
	int has_host;
	unsigned int host_family;
	uint8_t host[16];
	int has_port;
	uint16_t port_min;
	uint16_t port_max;
};

/*
 * One filesystem target device/inode pair from +D or a file operand.
 *
 * When whole_device is nonzero (a mount root operand), any filesystem record
 * with matching device matches regardless of inode.
 */
struct lsof_file_target {
	uint64_t device;
	uint64_t inode;
	int whole_device;
};

/*
 * Parsed command-line options and selection lists for one lsof invocation.
 */
struct lsof_options {
	int32_t *pids;
	size_t pid_count;
	size_t pid_capacity;

	uint32_t *uids;
	size_t uid_count;
	size_t uid_capacity;

	char **commands;
	size_t command_count;
	size_t command_capacity;

	struct lsof_net_spec *nets;
	size_t net_count;
	size_t net_capacity;

	struct lsof_file_target *files;
	size_t file_count;
	size_t file_capacity;

	int and_mode;
	int terse;
	int verbose;
	int show_help;
};

/*
 * Cached numeric UID to user name mapping to avoid repeated passwd queries.
 */
struct lsof_uid_cache_entry {
	uint32_t uid;
	char name[LSOF_USER_TEXT_MAX];
};

/*
 * Table of formatted output rows for width calculation and printing.
 */
struct lsof_row {
	char command[LSOF_COMMAND_TEXT_MAX];
	char pid[32];
	char user[LSOF_USER_TEXT_MAX];
	char fd[LSOF_FD_TEXT_MAX];
	char type[LSOF_TYPE_TEXT_MAX];
	char device[LSOF_DEVICE_TEXT_MAX];
	char size_off[LSOF_SIZE_TEXT_MAX];
	char node[LSOF_NODE_TEXT_MAX];
	char name[LSOF_NAME_TEXT_MAX];
};

/*
 * Growable list of formatted rows.
 */
struct lsof_table {
	struct lsof_row *rows;
	size_t count;
	size_t capacity;
};

static int lsof_run(int argc, char **argv, const struct procfile_source *source, FILE *out, FILE *err);
static void lsof_usage(FILE *out);
static void lsof_options_free(struct lsof_options *options);
static int lsof_parse_args(int argc, char **argv, struct lsof_options *options, FILE *err);
static int lsof_add_pid_list(struct lsof_options *options, const char *list, FILE *err);
static int lsof_add_uid_list(struct lsof_options *options, const char *list, FILE *err);
static int lsof_add_command_list(struct lsof_options *options, const char *list, FILE *err);
static int lsof_add_net_spec(struct lsof_options *options, const char *spec, FILE *err);
static int lsof_add_dir_tree(struct lsof_options *options, const char *dir, FILE *err);
static int lsof_walk_dir(struct lsof_options *options, const char *dir, FILE *err);
static int lsof_add_file_operand(struct lsof_options *options, const char *path, FILE *err);
static int lsof_append_file_target(struct lsof_options *options, uint64_t device, uint64_t inode, int whole_device);
static int lsof_parse_ipv4(const char *text, uint8_t out[4]);
static int lsof_parse_ipv6(const char *text, uint8_t out[16]);
static int lsof_parse_port_range(const char *text, uint16_t *low_out, uint16_t *high_out);
static int lsof_entry_matches(const struct lsof_options *options, const struct procfile_filter *proc_filter, const struct procfile_file_entry *entry);
static int lsof_net_matches(const struct lsof_options *options, const struct system_process_file *file);
static int lsof_one_net_matches(const struct lsof_net_spec *spec, const struct system_process_file *file);
static int lsof_file_matches(const struct lsof_options *options, const struct system_process_file *file);
static int lsof_is_filesystem_record(const struct system_process_file *file);
static int lsof_build_row(const struct procfile_file_entry *entry, struct lsof_uid_cache_entry **cache, size_t *cache_count, size_t *cache_capacity, struct lsof_row *row);
static void lsof_lookup_user(uint32_t uid, struct lsof_uid_cache_entry **cache, size_t *cache_count, size_t *cache_capacity, char *out, size_t size);
static void lsof_escape_text(const char *text, char *out, size_t size);
static void lsof_format_fd(const struct system_process_file *file, char *out, size_t size);
static const char *lsof_type_name(const struct system_process_file *file);
static void lsof_format_device(const struct system_process_file *file, char *out, size_t size);
static void lsof_format_size_off(const struct system_process_file *file, char *out, size_t size);
static void lsof_format_node(const struct system_process_file *file, char *out, size_t size);
static void lsof_format_name(const struct system_process_file *file, char *out, size_t size);
static void lsof_format_ipv4(const uint8_t addr[4], char *out, size_t size);
static void lsof_format_ipv6(const uint8_t addr[16], char *out, size_t size);
static const char *lsof_tcp_state_name(uint32_t state);
static int lsof_table_add(struct lsof_table *table, const struct lsof_row *row);
static int lsof_print_table(const struct lsof_table *table, FILE *out);
static int lsof_print_terse(const struct procfile_file_list *list, const struct lsof_options *options, const struct procfile_filter *proc_filter, FILE *out, size_t *printed_count);

/*
 * Lists open files, mappings, and sockets matching command-line criteria.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Uses the environment locale for passwd and error text handling. */
	setlocale(LC_ALL, "");

	/* Executes lsof against the real /dev/system device. */
	status = lsof_run(argc, argv, NULL, stdout, stderr);

	/* Reports exit status to the caller. */
	return status;
}

/* Executes lsof with an optional fake procfile_source and explicit streams. */
static int
lsof_run(
	int argc,
	char **argv,
	const struct procfile_source *source,
	FILE *out,
	FILE *err)
{
	struct lsof_options options;
	struct procfile_source system_source;
	const struct procfile_source *active_source;
	struct procfile_filter proc_filter;
	struct procfile_filter collect_filter;
	struct procfile_file_list list;
	struct lsof_table table;
	struct lsof_uid_cache_entry *uid_cache;
	struct lsof_row row;
	size_t uid_cache_count;
	size_t uid_cache_capacity;
	size_t index;
	size_t matched_count;
	int system_fd;
	int has_process_filter;
	int has_entry_filter;
	int matches;
	int flushed;
	int failed;
	int error;
	int exit_status;

	memset(&options, 0, sizeof(options));
	memset(&proc_filter, 0, sizeof(proc_filter));
	memset(&collect_filter, 0, sizeof(collect_filter));
	memset(&list, 0, sizeof(list));
	memset(&table, 0, sizeof(table));
	uid_cache = NULL;
	uid_cache_count = 0U;
	uid_cache_capacity = 0U;
	system_fd = -1;
	exit_status = 1;

	/* Parses command-line options and file operands. */
	error = lsof_parse_args(argc, argv, &options, err);
	if (error != 0)
		goto cleanup;

	/* Prints help text when requested and exits successfully. */
	if (options.show_help != 0) {
		lsof_usage(out);
		flushed = fflush(out);
		failed = ferror(out);
		if (flushed != 0 || failed != 0) {
			fprintf(err, "lsof: write error\n");
			goto cleanup;
		}
		exit_status = 0;
		goto cleanup;
	}

	/* Opens /dev/system unless the caller supplied a test source. */
	if (source != NULL) {
		active_source = source;
	} else {
		error = procfile_open_system_source(&system_source, &system_fd);
		if (error != 0) {
			fprintf(err, "lsof: /dev/system: %s\n", strerror(error));
			goto cleanup;
		}
		active_source = &system_source;
	}

	/* Prepares process-level filter parameters. */
	proc_filter.pids = options.pids;
	proc_filter.pid_count = options.pid_count;
	proc_filter.uids = options.uids;
	proc_filter.uid_count = options.uid_count;
	proc_filter.commands = (const char *const *)options.commands;
	proc_filter.command_count = options.command_count;
	proc_filter.match_all = options.and_mode;

	has_process_filter = options.pid_count != 0U ||
			     options.uid_count != 0U ||
			     options.command_count != 0U;
	has_entry_filter = options.net_count != 0U ||
			   options.file_count != 0U;

	/*
	 * Pre-filters processes during collection unless OR mode combines
	 * process filters with file or network filters.
	 */
	if (has_process_filter && (!has_entry_filter || options.and_mode != 0))
		collect_filter = proc_filter;

	/* Collects process file and mapping records from the kernel source. */
	error = procfile_collect_files(active_source, &collect_filter, &list);
	if (error != 0) {
		if (list.limit_exceeded == PROCFILE_LIMIT_PROCESS_FDS) {
			fprintf(err, "lsof: process descriptor limit exceeded\n");
		} else if (list.limit_exceeded == PROCFILE_LIMIT_TOTAL_RECORDS) {
			fprintf(err, "lsof: total record limit exceeded\n");
		} else {
			fprintf(err, "lsof: %s\n", strerror(error));
		}
		goto cleanup;
	}

	/* Reports unreadable processes when -V was requested. */
	if (options.verbose != 0 && list.unreadable_processes != 0U) {
		fprintf(err,
			"lsof: %lu process(es) skipped (permission denied)\n",
			(unsigned long)list.unreadable_processes);
	}

	/* Formats terse PID output or full table rows for matching entries. */
	matched_count = 0U;
	if (options.terse != 0) {
		error = lsof_print_terse(&list,
					 &options,
					 &proc_filter,
					 out,
					 &matched_count);
		if (error != 0) {
			fprintf(err, "lsof: write error\n");
			goto cleanup;
		}
	} else {
		/* Collects matching formatted rows before computing column widths. */
		for (index = 0U; index < list.count; index++) {
			matches = lsof_entry_matches(&options,
						     &proc_filter,
						     &list.entries[index]);
			if (!matches)
				continue;

			error = lsof_build_row(&list.entries[index],
					       &uid_cache,
					       &uid_cache_count,
					       &uid_cache_capacity,
					       &row);
			if (error != 0) {
				fprintf(err, "lsof: out of memory\n");
				goto cleanup;
			}

			error = lsof_table_add(&table, &row);
			if (error != 0) {
				fprintf(err, "lsof: out of memory\n");
				goto cleanup;
			}
		}

		matched_count = table.count;
		if (matched_count != 0U) {
			error = lsof_print_table(&table, out);
			if (error != 0) {
				fprintf(err, "lsof: write error\n");
				goto cleanup;
			}
		}
	}

	/* Flushes output and checks stream errors before deciding exit code. */
	flushed = fflush(out);
	failed = ferror(out);
	if (flushed != 0 || failed != 0) {
		fprintf(err, "lsof: write error\n");
		goto cleanup;
	}

	/* Exits 0 only when at least one matching record was written. */
	if (matched_count != 0U)
		exit_status = 0;

cleanup:
	/* Frees all temporary allocations and closes /dev/system if opened. */
	free(uid_cache);
	free(table.rows);
	procfile_file_list_free(&list);
	procfile_close_system_source(&system_fd);
	lsof_options_free(&options);
	return exit_status;
}

/* Prints command usage text. */
static void
lsof_usage(
	FILE *out)
{
	fprintf(out,
		"usage: lsof [-a] [-c command] [-i[4|6][TCP|UDP][@host][:port]] "
		"[-n] [-P] [-p pid] [-t] [-u user] [-V] [+D dir] [-h] [file ...]\n");
}

/* Frees arrays allocated inside options. */
static void
lsof_options_free(
	struct lsof_options *options)
{
	size_t index;

	/* Frees copied command prefixes. */
	for (index = 0U; index < options->command_count; index++)
		free(options->commands[index]);

	free(options->commands);
	free(options->pids);
	free(options->uids);
	free(options->nets);
	free(options->files);
	memset(options, 0, sizeof(*options));
}

/* Parses options (including +D) and file operands from argv. */
static int
lsof_parse_args(
	int argc,
	char **argv,
	struct lsof_options *options,
	FILE *err)
{
	int arg_index;
	int stop_options;
	int is_end_marker;
	int error;
	const char *arg;
	const char *cursor;
	const char *dir_arg;
	const char *value;
	char letter;

	stop_options = 0;

	/* Walks each command-line argument in order. */
	for (arg_index = 1; arg_index < argc; arg_index++) {
		arg = argv[arg_index];
		is_end_marker = strcmp(arg, "--") == 0;
		if (!stop_options && is_end_marker) {
			stop_options = 1;
			continue;
		}

		/* Handles +D dir before file operands. */
		if (!stop_options && arg[0] == '+') {
			if (arg[1] != 'D') {
				fprintf(err, "lsof: invalid option: %s\n", arg);
				return EINVAL;
			}
			if (arg[2] != '\0') {
				dir_arg = arg + 2;
			} else {
				arg_index++;
				if (arg_index >= argc) {
					fprintf(err, "lsof: option requires an argument: +D\n");
					return EINVAL;
				}
				dir_arg = argv[arg_index];
			}

			error = lsof_add_dir_tree(options, dir_arg, err);
			if (error != 0)
				return error;
			continue;
		}

		/* Handles file operands once options end or a non-option appears. */
		if (stop_options || arg[0] != '-' || arg[1] == '\0') {
			error = lsof_add_file_operand(options, arg, err);
			if (error != 0)
				return error;
			continue;
		}

		/* Parses a cluster or option starting with '-'. */
		cursor = arg + 1;
		while (*cursor != '\0') {
			letter = *cursor;
			cursor++;

			/* Dispatches one option letter. */
			switch (letter) {
			case 'a':
				options->and_mode = 1;
				break;
			case 'n':
			case 'P':
				break;
			case 't':
				options->terse = 1;
				break;
			case 'V':
				options->verbose = 1;
				break;
			case 'h':
				options->show_help = 1;
				break;
			case 'i':
				/* Accepts optional inline -i specification. */
				error = lsof_add_net_spec(options, cursor, err);
				if (error != 0)
					return error;
				cursor = "";
				break;
			case 'p':
			case 'u':
			case 'c':
				/* Reads inline or next-argument parameter for -p, -u, -c. */
				if (*cursor != '\0') {
					value = cursor;
					cursor = "";
				} else {
					arg_index++;
					if (arg_index >= argc) {
						fprintf(err,
							"lsof: option requires an argument: -%c\n",
							letter);
						return EINVAL;
					}
					value = argv[arg_index];
				}
				if (letter == 'p')
					error = lsof_add_pid_list(options, value, err);
				else if (letter == 'u')
					error = lsof_add_uid_list(options, value, err);
				else
					error = lsof_add_command_list(options, value, err);
				if (error != 0)
					return error;
				break;
			default:
				fprintf(err, "lsof: invalid option: -%c\n", letter);
				return EINVAL;
			}
		}
	}

	/* Succeeded. */
	return 0;
}

/* Parses a comma-separated list of PIDs into options->pids. */
static int
lsof_add_pid_list(
	struct lsof_options *options,
	const char *list,
	FILE *err)
{
	char *copy;
	char *token;
	char *next;
	char *end;
	long parsed;
	int32_t *grown;
	size_t capacity;
	size_t length;

	/* Rejects empty PID lists cleanly. */
	if (list == NULL || *list == '\0') {
		fprintf(err, "lsof: empty PID list\n");
		return EINVAL;
	}

	length = strlen(list);
	copy = malloc(length + 1U);
	if (copy == NULL) {
		fprintf(err, "lsof: out of memory\n");
		return ENOMEM;
	}
	strcpy(copy, list);

	/* Splits on commas and validates each integer PID. */
	token = copy;
	for (;;) {
		next = strchr(token, ',');
		if (next != NULL)
			*next = '\0';

		if (*token == '\0' || *token == '-') {
			fprintf(err, "lsof: invalid PID: %s\n", token);
			free(copy);
			return EINVAL;
		}

		errno = 0;
		parsed = strtol(token, &end, 10);
		if (errno != 0 || *end != '\0' || parsed < 0 || parsed > INT32_MAX) {
			fprintf(err, "lsof: invalid PID: %s\n", token);
			free(copy);
			return EINVAL;
		}

		if (options->pid_count == options->pid_capacity) {
			capacity = options->pid_capacity == 0U ? LSOF_FIRST_CAPACITY : options->pid_capacity * 2U;
			grown = realloc(options->pids, capacity * sizeof(*grown));
			if (grown == NULL) {
				fprintf(err, "lsof: out of memory\n");
				free(copy);
				return ENOMEM;
			}
			options->pids = grown;
			options->pid_capacity = capacity;
		}

		options->pids[options->pid_count] = (int32_t)parsed;
		options->pid_count++;

		if (next == NULL)
			break;
		token = next + 1;
	}

	free(copy);

	/* Succeeded. */
	return 0;
}

/* Parses a comma-separated list of user names or numeric UIDs. */
static int
lsof_add_uid_list(
	struct lsof_options *options,
	const char *list,
	FILE *err)
{
	char *copy;
	char *token;
	char *next;
	char *end;
	struct passwd *pw;
	uint32_t uid;
	uint32_t *grown;
	unsigned long parsed;
	size_t capacity;
	size_t length;

	/* Rejects empty user lists cleanly. */
	if (list == NULL || *list == '\0') {
		fprintf(err, "lsof: empty user list\n");
		return EINVAL;
	}

	length = strlen(list);
	copy = malloc(length + 1U);
	if (copy == NULL) {
		fprintf(err, "lsof: out of memory\n");
		return ENOMEM;
	}
	strcpy(copy, list);

	/* Resolves each comma-separated token via getpwnam or numeric parse. */
	token = copy;
	for (;;) {
		next = strchr(token, ',');
		if (next != NULL)
			*next = '\0';

		if (*token == '\0') {
			fprintf(err, "lsof: invalid user: %s\n", token);
			free(copy);
			return EINVAL;
		}

		pw = getpwnam(token);
		if (pw != NULL) {
			uid = (uint32_t)pw->pw_uid;
		} else {
			if (*token == '-') {
				fprintf(err, "lsof: unknown user: %s\n", token);
				free(copy);
				return EINVAL;
			}
			errno = 0;
			parsed = strtoul(token, &end, 10);
			if (errno != 0 || *end != '\0' || parsed > UINT32_MAX) {
				fprintf(err, "lsof: unknown user: %s\n", token);
				free(copy);
				return EINVAL;
			}
			uid = (uint32_t)parsed;
		}

		if (options->uid_count == options->uid_capacity) {
			capacity = options->uid_capacity == 0U ? LSOF_FIRST_CAPACITY : options->uid_capacity * 2U;
			grown = realloc(options->uids, capacity * sizeof(*grown));
			if (grown == NULL) {
				fprintf(err, "lsof: out of memory\n");
				free(copy);
				return ENOMEM;
			}
			options->uids = grown;
			options->uid_capacity = capacity;
		}

		options->uids[options->uid_count] = uid;
		options->uid_count++;

		if (next == NULL)
			break;
		token = next + 1;
	}

	free(copy);

	/* Succeeded. */
	return 0;
}

/* Parses a comma-separated list of command prefixes into options->commands. */
static int
lsof_add_command_list(
	struct lsof_options *options,
	const char *list,
	FILE *err)
{
	char *copy;
	char *token;
	char *next;
	char *prefix;
	char **grown;
	size_t capacity;
	size_t length;

	/* Rejects empty command lists cleanly. */
	if (list == NULL || *list == '\0') {
		fprintf(err, "lsof: empty command list\n");
		return EINVAL;
	}

	length = strlen(list);
	copy = malloc(length + 1U);
	if (copy == NULL) {
		fprintf(err, "lsof: out of memory\n");
		return ENOMEM;
	}
	strcpy(copy, list);

	/* Copies each non-empty prefix into the command filter array. */
	token = copy;
	for (;;) {
		next = strchr(token, ',');
		if (next != NULL)
			*next = '\0';

		if (*token == '\0') {
			fprintf(err, "lsof: empty command prefix\n");
			free(copy);
			return EINVAL;
		}

		if (options->command_count == options->command_capacity) {
			capacity = options->command_capacity == 0U ? LSOF_FIRST_CAPACITY : options->command_capacity * 2U;
			grown = realloc(options->commands, capacity * sizeof(*grown));
			if (grown == NULL) {
				fprintf(err, "lsof: out of memory\n");
				free(copy);
				return ENOMEM;
			}
			options->commands = grown;
			options->command_capacity = capacity;
		}

		length = strlen(token);
		prefix = malloc(length + 1U);
		if (prefix == NULL) {
			fprintf(err, "lsof: out of memory\n");
			free(copy);
			return ENOMEM;
		}
		strcpy(prefix, token);

		options->commands[options->command_count] = prefix;
		options->command_count++;

		if (next == NULL)
			break;
		token = next + 1;
	}

	free(copy);

	/* Succeeded. */
	return 0;
}

/* Parses -i[4|6][TCP|UDP][@host][:port] without name resolution. */
static int
lsof_add_net_spec(
	struct lsof_options *options,
	const char *spec,
	FILE *err)
{
	struct lsof_net_spec parsed;
	struct lsof_net_spec *grown;
	const char *cursor;
	const char *close_bracket;
	const char *colon;
	const char *second_colon;
	char host_text[LSOF_INET_ADDR_MAX];
	size_t host_len;
	size_t capacity;
	int parse_error;
	int error;

	memset(&parsed, 0, sizeof(parsed));
	cursor = spec != NULL ? spec : "";

	/* Reads optional IP version selector 4 or 6. */
	if (*cursor == '4') {
		parsed.family = LSOF_FAMILY_IPV4;
		cursor++;
	} else if (*cursor == '6') {
		parsed.family = LSOF_FAMILY_IPV6;
		cursor++;
	}

	/* Reads optional case-insensitive TCP or UDP transport selector. */
	if ((cursor[0] == 'T' || cursor[0] == 't') &&
	    (cursor[1] == 'C' || cursor[1] == 'c') &&
	    (cursor[2] == 'P' || cursor[2] == 'p')) {
		parsed.protocol = LSOF_PROTO_TCP;
		cursor += 3;
	} else if ((cursor[0] == 'U' || cursor[0] == 'u') &&
		   (cursor[1] == 'D' || cursor[1] == 'd') &&
		   (cursor[2] == 'P' || cursor[2] == 'p')) {
		parsed.protocol = LSOF_PROTO_UDP;
		cursor += 3;
	}

	/* Reads optional numeric @host selector before optional :port. */
	if (*cursor == '@') {
		cursor++;
		parsed.has_host = 1;

		if (*cursor == '[') {
			cursor++;
			close_bracket = strchr(cursor, ']');
			if (close_bracket == NULL) {
				fprintf(err, "lsof: invalid -i address: %s\n", spec);
				return EINVAL;
			}
			host_len = (size_t)(close_bracket - cursor);
			if (host_len == 0U || host_len >= sizeof(host_text)) {
				fprintf(err, "lsof: invalid -i address: %s\n", spec);
				return EINVAL;
			}
			memcpy(host_text, cursor, host_len);
			host_text[host_len] = '\0';

			parse_error = lsof_parse_ipv6(host_text, parsed.host);
			if (parsed.family == LSOF_FAMILY_IPV4 || parse_error != 0) {
				fprintf(err, "lsof: invalid IPv6 address: %s\n", host_text);
				return EINVAL;
			}
			parsed.host_family = LSOF_FAMILY_IPV6;
			cursor = close_bracket + 1;
		} else {
			colon = strchr(cursor, ':');
			second_colon = colon != NULL ? strchr(colon + 1, ':') : NULL;
			if (second_colon != NULL) {
				/* Bare IPv6 address without brackets consumes the remainder. */
				parse_error = lsof_parse_ipv6(cursor, parsed.host);
				if (parsed.family == LSOF_FAMILY_IPV4 || parse_error != 0) {
					fprintf(err, "lsof: invalid IPv6 address: %s\n", cursor);
					return EINVAL;
				}
				parsed.host_family = LSOF_FAMILY_IPV6;
				cursor += strlen(cursor);
			} else {
				host_len = colon != NULL ? (size_t)(colon - cursor) : strlen(cursor);
				if (host_len == 0U || host_len >= sizeof(host_text)) {
					fprintf(err, "lsof: invalid -i address: %s\n", spec);
					return EINVAL;
				}
				memcpy(host_text, cursor, host_len);
				host_text[host_len] = '\0';

				parse_error = lsof_parse_ipv4(host_text, parsed.host);
				if (parsed.family == LSOF_FAMILY_IPV6 || parse_error != 0) {
					fprintf(err, "lsof: invalid IPv4 address: %s\n", host_text);
					return EINVAL;
				}
				parsed.host_family = LSOF_FAMILY_IPV4;
				cursor += host_len;
			}
		}
	}

	/* Reads optional numeric :port or :low-high port range. */
	if (*cursor == ':') {
		cursor++;
		if (*cursor == '\0') {
			fprintf(err, "lsof: missing port in -i: %s\n", spec);
			return EINVAL;
		}
		error = lsof_parse_port_range(cursor, &parsed.port_min, &parsed.port_max);
		if (error != 0) {
			fprintf(err, "lsof: invalid port in -i: %s\n", spec);
			return EINVAL;
		}
		parsed.has_port = 1;
		cursor += strlen(cursor);
	}

	/* Rejects unconsumed trailing characters. */
	if (*cursor != '\0') {
		fprintf(err, "lsof: invalid -i specification: %s\n", spec);
		return EINVAL;
	}

	/* Appends the parsed clause to options->nets. */
	if (options->net_count == options->net_capacity) {
		capacity = options->net_capacity == 0U ? LSOF_FIRST_CAPACITY : options->net_capacity * 2U;
		grown = realloc(options->nets, capacity * sizeof(*grown));
		if (grown == NULL) {
			fprintf(err, "lsof: out of memory\n");
			return ENOMEM;
		}
		options->nets = grown;
		options->net_capacity = capacity;
	}

	options->nets[options->net_count] = parsed;
	options->net_count++;

	/* Succeeded. */
	return 0;
}

/* Validates +D dir and walks its filesystem tree without following symlinks. */
static int
lsof_add_dir_tree(
	struct lsof_options *options,
	const char *dir,
	FILE *err)
{
	struct stat status;
	int stat_result;
	int error;

	/* Uses lstat so a symlink at the +D root is not followed either. */
	stat_result = lstat(dir, &status);
	if (stat_result != 0) {
		error = errno;
		fprintf(err, "lsof: %s: %s\n", dir, strerror(error));
		return error;
	}
	if (!S_ISDIR(status.st_mode)) {
		fprintf(err, "lsof: %s: not a directory\n", dir);
		return ENOTDIR;
	}

	error = lsof_append_file_target(options,
					(uint64_t)status.st_dev,
					(uint64_t)status.st_ino,
					0);
	if (error != 0) {
		fprintf(err, "lsof: out of memory\n");
		return error;
	}

	/* Walks subdirectories recursively without following symlinks. */
	error = lsof_walk_dir(options, dir, err);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Recursively records entries inside dir using lstat and skipping symlinks. */
static int
lsof_walk_dir(
	struct lsof_options *options,
	const char *dir,
	FILE *err)
{
	DIR *handle;
	struct dirent *entry;
	struct stat child_status;
	char *child_path;
	size_t dir_len;
	size_t name_len;
	int has_slash;
	int is_dot;
	int is_dotdot;
	int stat_result;
	int error;

	handle = opendir(dir);
	if (handle == NULL) {
		error = errno;
		fprintf(err, "lsof: %s: %s\n", dir, strerror(error));
		return error;
	}

	dir_len = strlen(dir);

	/* Inspects every directory entry without dereferencing symlinks. */
	for (;;) {
		errno = 0;
		entry = readdir(handle);
		if (entry == NULL) {
			error = errno;
			if (error != 0) {
				fprintf(err, "lsof: %s: %s\n", dir, strerror(error));
				(void)closedir(handle);
				return error;
			}
			break;
		}

		is_dot = strcmp(entry->d_name, ".") == 0;
		is_dotdot = strcmp(entry->d_name, "..") == 0;
		if (is_dot || is_dotdot)
			continue;

		name_len = strlen(entry->d_name);
		has_slash = dir_len != 0U && dir[dir_len - 1U] == '/';
		child_path = malloc(dir_len + name_len + 2U);
		if (child_path == NULL) {
			fprintf(err, "lsof: out of memory\n");
			(void)closedir(handle);
			return ENOMEM;
		}
		if (has_slash)
			sprintf(child_path, "%s%s", dir, entry->d_name);
		else
			sprintf(child_path, "%s/%s", dir, entry->d_name);

		stat_result = lstat(child_path, &child_status);
		if (stat_result != 0) {
			error = errno;
			if (error != ENOENT) {
				fprintf(err, "lsof: %s: %s\n", child_path, strerror(error));
			}
			free(child_path);
			continue;
		}

		error = lsof_append_file_target(options,
						(uint64_t)child_status.st_dev,
						(uint64_t)child_status.st_ino,
						0);
		if (error != 0) {
			fprintf(err, "lsof: out of memory\n");
			free(child_path);
			(void)closedir(handle);
			return error;
		}

		/* Recurses only into real subdirectories, never symlinks. */
		if (S_ISDIR(child_status.st_mode)) {
			error = lsof_walk_dir(options, child_path, err);
			if (error != 0) {
				free(child_path);
				(void)closedir(handle);
				return error;
			}
		}

		free(child_path);
	}

	(void)closedir(handle);

	/* Succeeded. */
	return 0;
}

/* Resolves a file operand and detects mount roots via parent device change. */
static int
lsof_add_file_operand(
	struct lsof_options *options,
	const char *path,
	FILE *err)
{
	struct stat status;
	struct stat parent_status;
	char *parent_path;
	size_t path_len;
	int stat_result;
	int whole_device;
	int error;

	/* Stats the operand, falling back to lstat on a dangling symlink. */
	stat_result = stat(path, &status);
	if (stat_result != 0) {
		stat_result = lstat(path, &status);
		if (stat_result != 0) {
			error = errno;
			fprintf(err, "lsof: %s: %s\n", path, strerror(error));
			return error;
		}
	}

	/* Treats a directory whose device differs from its parent (or /) as a mount root. */
	whole_device = 0;
	if (S_ISDIR(status.st_mode)) {
		path_len = strlen(path);
		parent_path = malloc(path_len + 4U);
		if (parent_path == NULL) {
			fprintf(err, "lsof: out of memory\n");
			return ENOMEM;
		}
		sprintf(parent_path, "%s/..", path);
		stat_result = stat(parent_path, &parent_status);
		if (stat_result == 0) {
			if (parent_status.st_dev != status.st_dev ||
			    parent_status.st_ino == status.st_ino)
				whole_device = 1;
		}
		free(parent_path);
	}

	error = lsof_append_file_target(options,
					(uint64_t)status.st_dev,
					(uint64_t)status.st_ino,
					whole_device);
	if (error != 0) {
		fprintf(err, "lsof: out of memory\n");
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Appends one target device/inode selector to options->files. */
static int
lsof_append_file_target(
	struct lsof_options *options,
	uint64_t device,
	uint64_t inode,
	int whole_device)
{
	struct lsof_file_target *grown;
	size_t capacity;

	/* Grows options->files when full. */
	if (options->file_count == options->file_capacity) {
		capacity = options->file_capacity == 0U ? LSOF_FIRST_CAPACITY : options->file_capacity * 2U;
		grown = realloc(options->files, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		options->files = grown;
		options->file_capacity = capacity;
	}

	options->files[options->file_count].device = device;
	options->files[options->file_count].inode = inode;
	options->files[options->file_count].whole_device = whole_device;
	options->file_count++;

	/* Succeeded. */
	return 0;
}

/* Parses a dotted-decimal IPv4 address into 4 network-order bytes. */
static int
lsof_parse_ipv4(
	const char *text,
	uint8_t out[4])
{
	const char *cursor;
	int octet_index;
	unsigned int value;
	int digits;

	if (text == NULL || *text == '\0')
		return EINVAL;

	cursor = text;

	/* Reads four decimal octets separated by dots. */
	for (octet_index = 0; octet_index < 4; octet_index++) {
		if (octet_index > 0) {
			if (*cursor != '.')
				return EINVAL;
			cursor++;
		}

		if (*cursor < '0' || *cursor > '9')
			return EINVAL;

		/* Rejects leading zeros to keep canonical decimal octets. */
		if (cursor[0] == '0' && cursor[1] >= '0' && cursor[1] <= '9')
			return EINVAL;

		value = 0U;
		digits = 0;
		while (*cursor >= '0' && *cursor <= '9') {
			value = value * 10U + (unsigned int)(*cursor - '0');
			if (value > 255U)
				return EINVAL;
			cursor++;
			digits++;
			if (digits > 3)
				return EINVAL;
		}
		out[octet_index] = (uint8_t)value;
	}

	if (*cursor != '\0')
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/* Parses a numeric IPv6 address (with optional :: and embedded IPv4) into 16 bytes. */
static int
lsof_parse_ipv6(
	const char *text,
	uint8_t out[16])
{
	uint16_t head[8];
	uint16_t tail[8];
	uint8_t v4[4];
	size_t head_count;
	size_t tail_count;
	size_t index;
	size_t zero_count;
	size_t pos;
	const char *cursor;
	const char *dot;
	const char *next_colon;
	unsigned int group;
	unsigned int nibble;
	int hex_digits;
	int seen_double;
	int error;

	if (text == NULL || *text == '\0')
		return EINVAL;

	memset(head, 0, sizeof(head));
	memset(tail, 0, sizeof(tail));
	head_count = 0U;
	tail_count = 0U;
	seen_double = 0;
	cursor = text;

	/* Handles a leading :: compression marker. */
	if (cursor[0] == ':' && cursor[1] == ':') {
		seen_double = 1;
		cursor += 2;
		if (*cursor == '\0') {
			memset(out, 0, 16U);
			return 0;
		}
	} else if (cursor[0] == ':') {
		return EINVAL;
	}

	/* Reads 16-bit hex groups or an embedded trailing IPv4 address. */
	while (*cursor != '\0') {
		dot = strchr(cursor, '.');
		next_colon = strchr(cursor, ':');
		if (dot != NULL && (next_colon == NULL || dot < next_colon)) {
			error = lsof_parse_ipv4(cursor, v4);
			if (error != 0)
				return EINVAL;
			if (seen_double) {
				if (head_count + tail_count + 2U >= 8U)
					return EINVAL;
				tail[tail_count++] = ((uint16_t)v4[0] << 8) | v4[1];
				tail[tail_count++] = ((uint16_t)v4[2] << 8) | v4[3];
			} else {
				if (head_count + 2U != 8U)
					return EINVAL;
				head[head_count++] = ((uint16_t)v4[0] << 8) | v4[1];
				head[head_count++] = ((uint16_t)v4[2] << 8) | v4[3];
			}
			cursor += strlen(cursor);
			break;
		}

		group = 0U;
		hex_digits = 0;
		while ((*cursor >= '0' && *cursor <= '9') ||
		       (*cursor >= 'a' && *cursor <= 'f') ||
		       (*cursor >= 'A' && *cursor <= 'F')) {
			if (*cursor >= '0' && *cursor <= '9')
				nibble = (unsigned int)(*cursor - '0');
			else if (*cursor >= 'a' && *cursor <= 'f')
				nibble = (unsigned int)(*cursor - 'a' + 10);
			else
				nibble = (unsigned int)(*cursor - 'A' + 10);

			group = (group << 4) | nibble;
			hex_digits++;
			if (hex_digits > 4)
				return EINVAL;
			cursor++;
		}

		if (hex_digits == 0)
			return EINVAL;

		if (seen_double) {
			if (head_count + tail_count >= 7U)
				return EINVAL;
			tail[tail_count++] = (uint16_t)group;
		} else {
			if (head_count >= 8U)
				return EINVAL;
			head[head_count++] = (uint16_t)group;
		}

		if (*cursor == '\0')
			break;
		if (*cursor != ':')
			return EINVAL;
		cursor++;
		if (*cursor == ':') {
			if (seen_double)
				return EINVAL;
			seen_double = 1;
			cursor++;
			if (*cursor == '\0')
				break;
		} else if (*cursor == '\0') {
			return EINVAL;
		}
	}

	if (!seen_double && head_count != 8U)
		return EINVAL;

	/* Expands head, zero-run, and tail groups into 16 network-order bytes. */
	memset(out, 0, 16U);
	for (index = 0U; index < head_count; index++) {
		out[index * 2U] = (uint8_t)((head[index] >> 8) & 0xffU);
		out[index * 2U + 1U] = (uint8_t)(head[index] & 0xffU);
	}
	zero_count = 8U - head_count - tail_count;
	for (index = 0U; index < tail_count; index++) {
		pos = (head_count + zero_count + index) * 2U;
		out[pos] = (uint8_t)((tail[index] >> 8) & 0xffU);
		out[pos + 1U] = (uint8_t)(tail[index] & 0xffU);
	}

	/* Succeeded. */
	return 0;
}

/* Parses a numeric port or low-high port range (0..65535). */
static int
lsof_parse_port_range(
	const char *text,
	uint16_t *low_out,
	uint16_t *high_out)
{
	const char *dash;
	char *end;
	unsigned long low;
	unsigned long high;

	if (text == NULL || *text == '\0')
		return EINVAL;

	dash = strchr(text, '-');
	if (dash == NULL) {
		if (*text < '0' || *text > '9')
			return EINVAL;
		errno = 0;
		low = strtoul(text, &end, 10);
		if (errno != 0 || *end != '\0' || low > LSOF_PORT_MAX)
			return EINVAL;
		*low_out = (uint16_t)low;
		*high_out = (uint16_t)low;
		return 0;
	}

	if (*text < '0' || *text > '9')
		return EINVAL;
	errno = 0;
	low = strtoul(text, &end, 10);
	if (errno != 0 || end != dash || low > LSOF_PORT_MAX)
		return EINVAL;

	dash++;
	if (*dash < '0' || *dash > '9')
		return EINVAL;
	errno = 0;
	high = strtoul(dash, &end, 10);
	if (errno != 0 || *end != '\0' || high > LSOF_PORT_MAX || high < low)
		return EINVAL;

	*low_out = (uint16_t)low;
	*high_out = (uint16_t)high;

	/* Succeeded. */
	return 0;
}

/* Evaluates OR (default) or AND (-a) selection across all active filters. */
static int
lsof_entry_matches(
	const struct lsof_options *options,
	const struct procfile_filter *proc_filter,
	const struct procfile_file_entry *entry)
{
	int has_pid;
	int has_uid;
	int has_command;
	int has_net;
	int has_file;
	int match_pid;
	int match_uid;
	int match_command;
	int match_net;
	int match_file;
	struct procfile_filter single;

	has_pid = options->pid_count != 0U;
	has_uid = options->uid_count != 0U;
	has_command = options->command_count != 0U;
	has_net = options->net_count != 0U;
	has_file = options->file_count != 0U;

	/* Matches everything when no selection criteria were provided. */
	if (!has_pid && !has_uid && !has_command && !has_net && !has_file)
		return 1;

	/* Evaluates each active category independently for AND vs OR logic. */
	match_pid = 0;
	if (has_pid) {
		memset(&single, 0, sizeof(single));
		single.pids = proc_filter->pids;
		single.pid_count = proc_filter->pid_count;
		match_pid = procfile_filter_matches_process(&single, &entry->process);
	}

	match_uid = 0;
	if (has_uid) {
		memset(&single, 0, sizeof(single));
		single.uids = proc_filter->uids;
		single.uid_count = proc_filter->uid_count;
		match_uid = procfile_filter_matches_process(&single, &entry->process);
	}

	match_command = 0;
	if (has_command) {
		memset(&single, 0, sizeof(single));
		single.commands = proc_filter->commands;
		single.command_count = proc_filter->command_count;
		match_command = procfile_filter_matches_process(&single, &entry->process);
	}

	match_net = 0;
	if (has_net)
		match_net = lsof_net_matches(options, &entry->file);

	match_file = 0;
	if (has_file)
		match_file = lsof_file_matches(options, &entry->file);

	/* Requires every active category to match when -a is active. */
	if (options->and_mode != 0) {
		if (has_pid && !match_pid)
			return 0;
		if (has_uid && !match_uid)
			return 0;
		if (has_command && !match_command)
			return 0;
		if (has_net && !match_net)
			return 0;
		if (has_file && !match_file)
			return 0;
		return 1;
	}

	/* Matches when any active category succeeds under default OR mode. */
	if (match_pid || match_uid || match_command || match_net || match_file)
		return 1;

	/* Reports no match. */
	return 0;
}

/* Tests whether a record matches any -i clause. */
static int
lsof_net_matches(
	const struct lsof_options *options,
	const struct system_process_file *file)
{
	size_t index;
	int matched;

	if (file->kind != KERN_SYSTEM_FILE_KIND_SOCKET)
		return 0;
	if (file->socket_family != PROCFILE_AF_INET &&
	    file->socket_family != PROCFILE_AF_INET6)
		return 0;

	/* Matches if any -i clause matches this socket. */
	for (index = 0U; index < options->net_count; index++) {
		matched = lsof_one_net_matches(&options->nets[index], file);
		if (matched)
			return 1;
	}

	/* Reports no matching -i clause. */
	return 0;
}

/* Tests whether a socket record satisfies one parsed -i clause. */
static int
lsof_one_net_matches(
	const struct lsof_net_spec *spec,
	const struct system_process_file *file)
{
	int is_tcp;
	int is_udp;
	size_t addr_len;
	int local_ok;
	int remote_ok;

	/* Checks IPv4/IPv6 family filter. */
	if (spec->family == LSOF_FAMILY_IPV4 &&
	    file->socket_family != PROCFILE_AF_INET)
		return 0;
	if (spec->family == LSOF_FAMILY_IPV6 &&
	    file->socket_family != PROCFILE_AF_INET6)
		return 0;

	/* Checks TCP/UDP transport filter. */
	is_tcp = file->socket_type == PROCFILE_SOCK_STREAM &&
		 (file->socket_protocol == 0U ||
		  file->socket_protocol == PROCFILE_IPPROTO_TCP);
	is_udp = file->socket_type == PROCFILE_SOCK_DGRAM &&
		 (file->socket_protocol == 0U ||
		  file->socket_protocol == PROCFILE_IPPROTO_UDP);

	if (spec->protocol == LSOF_PROTO_TCP && !is_tcp)
		return 0;
	if (spec->protocol == LSOF_PROTO_UDP && !is_udp)
		return 0;

	/* Checks numeric host address against local or remote endpoint. */
	if (spec->has_host != 0) {
		if (spec->host_family == LSOF_FAMILY_IPV4 &&
		    file->socket_family != PROCFILE_AF_INET)
			return 0;
		if (spec->host_family == LSOF_FAMILY_IPV6 &&
		    file->socket_family != PROCFILE_AF_INET6)
			return 0;

		addr_len = spec->host_family == LSOF_FAMILY_IPV4 ? 4U : 16U;
		local_ok = memcmp(file->local_address, spec->host, addr_len) == 0;
		remote_ok = memcmp(file->remote_address, spec->host, addr_len) == 0 &&
			    file->remote_port != 0U;
		if (!local_ok && !remote_ok)
			return 0;
	}

	/* Checks port or port range against local or connected remote port. */
	if (spec->has_port != 0) {
		local_ok = file->local_port >= spec->port_min &&
			   file->local_port <= spec->port_max;
		remote_ok = file->remote_port != 0U &&
			    file->remote_port >= spec->port_min &&
			    file->remote_port <= spec->port_max;
		if (!local_ok && !remote_ok)
			return 0;
	}

	/* Succeeded. */
	return 1;
}

/* Tests whether a record matches any +D or file operand target. */
static int
lsof_file_matches(
	const struct lsof_options *options,
	const struct system_process_file *file)
{
	size_t index;
	const struct lsof_file_target *target;
	int is_fs;

	/* Only filesystem-backed objects carry comparable st_dev / st_ino pairs. */
	is_fs = lsof_is_filesystem_record(file);
	if (!is_fs)
		return 0;

	/* Compares against each collected device/inode target. */
	for (index = 0U; index < options->file_count; index++) {
		target = &options->files[index];
		if (file->device != target->device)
			continue;
		if (target->whole_device != 0 || file->inode == target->inode)
			return 1;
	}

	/* Reports no matching file target. */
	return 0;
}

/* Returns 1 if file represents an object backed by a filesystem inode. */
static int
lsof_is_filesystem_record(
	const struct system_process_file *file)
{
	if (file->kind == KERN_SYSTEM_FILE_KIND_PIPE ||
	    file->kind == KERN_SYSTEM_FILE_KIND_HANDLE)
		return 0;
	if (file->kind == KERN_SYSTEM_FILE_KIND_SOCKET &&
	    file->socket_family != PROCFILE_AF_UNIX)
		return 0;
	if (file->kind == KERN_SYSTEM_FILE_KIND_SOCKET && file->inode == 0ULL)
		return 0;

	/* Succeeded: record represents a filesystem inode. */
	return 1;
}

/* Populates all nine formatted text columns for one process-file entry. */
static int
lsof_build_row(
	const struct procfile_file_entry *entry,
	struct lsof_uid_cache_entry **cache,
	size_t *cache_count,
	size_t *cache_capacity,
	struct lsof_row *row)
{
	memset(row, 0, sizeof(*row));

	lsof_escape_text(entry->process.command, row->command, sizeof(row->command));
	snprintf(row->pid, sizeof(row->pid), "%ld", (long)entry->process.pid);
	lsof_lookup_user(entry->process.uid,
			 cache,
			 cache_count,
			 cache_capacity,
			 row->user,
			 sizeof(row->user));
	lsof_format_fd(&entry->file, row->fd, sizeof(row->fd));
	snprintf(row->type, sizeof(row->type), "%s", lsof_type_name(&entry->file));
	lsof_format_device(&entry->file, row->device, sizeof(row->device));
	lsof_format_size_off(&entry->file, row->size_off, sizeof(row->size_off));
	lsof_format_node(&entry->file, row->node, sizeof(row->node));
	lsof_format_name(&entry->file, row->name, sizeof(row->name));

	/* Succeeded. */
	return 0;
}

/* Resolves uid to a user name, caching each lookup by UID. */
static void
lsof_lookup_user(
	uint32_t uid,
	struct lsof_uid_cache_entry **cache,
	size_t *cache_count,
	size_t *cache_capacity,
	char *out,
	size_t size)
{
	size_t index;
	struct passwd *pw;
	struct lsof_uid_cache_entry *grown;
	size_t capacity;
	char resolved[LSOF_USER_TEXT_MAX];

	/* Checks the cache before calling getpwuid. */
	for (index = 0U; index < *cache_count; index++) {
		if ((*cache)[index].uid == uid) {
			snprintf(out, size, "%s", (*cache)[index].name);
			return;
		}
	}

	pw = getpwuid((uid_t)uid);
	if (pw != NULL && pw->pw_name != NULL && pw->pw_name[0] != '\0')
		snprintf(resolved, sizeof(resolved), "%s", pw->pw_name);
	else
		snprintf(resolved, sizeof(resolved), "%lu", (unsigned long)uid);

	/* Records the resolved name in the cache if space allows. */
	if (*cache_count == *cache_capacity) {
		capacity = *cache_capacity == 0U ? LSOF_FIRST_CAPACITY : *cache_capacity * 2U;
		grown = realloc(*cache, capacity * sizeof(*grown));
		if (grown != NULL) {
			*cache = grown;
			*cache_capacity = capacity;
		}
	}
	if (*cache_count < *cache_capacity) {
		(*cache)[*cache_count].uid = uid;
		snprintf((*cache)[*cache_count].name,
			 sizeof((*cache)[*cache_count].name),
			 "%s",
			 resolved);
		(*cache_count)++;
	}

	snprintf(out, size, "%s", resolved);
}

/* Escapes ASCII control bytes in text as \ooo octal sequences. */
static void
lsof_escape_text(
	const char *text,
	char *out,
	size_t size)
{
	size_t pos;
	unsigned char ch;

	if (size == 0U)
		return;

	pos = 0U;

	/* Copies printable bytes and expands control bytes to three-digit octal. */
	while (text != NULL && *text != '\0' && pos + 1U < size) {
		ch = (unsigned char)*text;
		text++;

		if (ch < 0x20U || ch == 0x7fU) {
			if (pos + 4U >= size)
				break;
			out[pos++] = '\\';
			out[pos++] = (char)('0' + ((ch >> 6) & 0x7U));
			out[pos++] = (char)('0' + ((ch >> 3) & 0x7U));
			out[pos++] = (char)('0' + (ch & 0x7U));
		} else {
			out[pos++] = (char)ch;
		}
	}
	out[pos] = '\0';
}

/* Formats the FD column (cwd, rtd, txt, mem, or <num><r|w|u>[R|r|W|w]). */
static void
lsof_format_fd(
	const struct system_process_file *file,
	char *out,
	size_t size)
{
	char mode_char;
	char lock_char;
	unsigned int accmode;

	if (file->slot == KERN_SYSTEM_PROCESS_FILE_CWD) {
		snprintf(out, size, "cwd");
		return;
	}
	if (file->slot == KERN_SYSTEM_PROCESS_FILE_ROOT) {
		snprintf(out, size, "rtd");
		return;
	}
	if (file->slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
		if ((file->map_prot & PROCFILE_PROT_EXEC) != 0U)
			snprintf(out, size, "txt");
		else
			snprintf(out, size, "mem");
		return;
	}

	/* Maps O_ACCMODE bits to r/w/u. */
	accmode = file->open_flags & PROCFILE_O_ACCMODE;
	if (accmode == PROCFILE_O_WRONLY)
		mode_char = 'w';
	else if (accmode == PROCFILE_O_RDWR)
		mode_char = 'u';
	else
		mode_char = 'r';

	/* Maps read/write and whole-file lock flags to R/r/W/w. */
	lock_char = '\0';
	if ((file->flags & KERN_SYSTEM_PROCESS_FILE_LOCK_WRITE) != 0U) {
		if ((file->flags & KERN_SYSTEM_PROCESS_FILE_LOCK_WHOLE) != 0U)
			lock_char = 'W';
		else
			lock_char = 'w';
	} else if ((file->flags & KERN_SYSTEM_PROCESS_FILE_LOCK_READ) != 0U) {
		if ((file->flags & KERN_SYSTEM_PROCESS_FILE_LOCK_WHOLE) != 0U)
			lock_char = 'R';
		else
			lock_char = 'r';
	}

	if (lock_char != '\0')
		snprintf(out, size, "%d%c%c", (int)file->index, mode_char, lock_char);
	else
		snprintf(out, size, "%d%c", (int)file->index, mode_char);
}

/* Returns the TYPE column string for file. */
static const char *
lsof_type_name(
	const struct system_process_file *file)
{
	/* Maps kernel file kind and socket family to lsof type strings. */
	switch (file->kind) {
	case KERN_SYSTEM_FILE_KIND_REGULAR:
		return "REG";
	case KERN_SYSTEM_FILE_KIND_DIRECTORY:
		return "DIR";
	case KERN_SYSTEM_FILE_KIND_CHARACTER:
		return "CHR";
	case KERN_SYSTEM_FILE_KIND_BLOCK:
		return "BLK";
	case KERN_SYSTEM_FILE_KIND_FIFO:
	case KERN_SYSTEM_FILE_KIND_PIPE:
		return "FIFO";
	case KERN_SYSTEM_FILE_KIND_SYMLINK:
		return "LNK";
	case KERN_SYSTEM_FILE_KIND_HANDLE:
		return "HANDLE";
	case KERN_SYSTEM_FILE_KIND_SOCKET:
		if (file->socket_family == PROCFILE_AF_UNIX)
			return "unix";
		if (file->socket_family == PROCFILE_AF_INET)
			return "IPv4";
		if (file->socket_family == PROCFILE_AF_INET6)
			return "IPv6";
		return "sock";
	default:
		return "unknown";
	}
}

/* Formats the DEVICE column as major,minor for devices and filesystem objects. */
static void
lsof_format_device(
	const struct system_process_file *file,
	char *out,
	size_t size)
{
	int is_fs;

	if (file->kind == KERN_SYSTEM_FILE_KIND_CHARACTER ||
	    file->kind == KERN_SYSTEM_FILE_KIND_BLOCK) {
		snprintf(out,
			 size,
			 "%u,%u",
			 (unsigned int)major((dev_t)file->rdev),
			 (unsigned int)minor((dev_t)file->rdev));
		return;
	}

	is_fs = lsof_is_filesystem_record(file);
	if (is_fs && file->device != 0ULL) {
		snprintf(out,
			 size,
			 "%u,%u",
			 (unsigned int)major((dev_t)file->device),
			 (unsigned int)minor((dev_t)file->device));
		return;
	}

	out[0] = '\0';
}

/* Formats the SIZE/OFF column using offset for open FDs or file size otherwise. */
static void
lsof_format_size_off(
	const struct system_process_file *file,
	char *out,
	size_t size)
{
	if (file->slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR && file->offset >= 0) {
		snprintf(out, size, "%lld", (long long)file->offset);
		return;
	}

	if (file->kind == KERN_SYSTEM_FILE_KIND_REGULAR ||
	    file->kind == KERN_SYSTEM_FILE_KIND_DIRECTORY ||
	    file->kind == KERN_SYSTEM_FILE_KIND_CHARACTER ||
	    file->kind == KERN_SYSTEM_FILE_KIND_BLOCK ||
	    file->kind == KERN_SYSTEM_FILE_KIND_FIFO ||
	    file->slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
		snprintf(out, size, "%llu", (unsigned long long)file->size);
		return;
	}

	out[0] = '\0';
}

/* Formats the NODE column (TCP/UDP for IP sockets, inode otherwise). */
static void
lsof_format_node(
	const struct system_process_file *file,
	char *out,
	size_t size)
{
	if (file->kind == KERN_SYSTEM_FILE_KIND_SOCKET &&
	    (file->socket_family == PROCFILE_AF_INET ||
	     file->socket_family == PROCFILE_AF_INET6)) {
		if (file->socket_type == PROCFILE_SOCK_STREAM &&
		    (file->socket_protocol == 0U ||
		     file->socket_protocol == PROCFILE_IPPROTO_TCP)) {
			snprintf(out, size, "TCP");
			return;
		}
		if (file->socket_type == PROCFILE_SOCK_DGRAM &&
		    (file->socket_protocol == 0U ||
		     file->socket_protocol == PROCFILE_IPPROTO_UDP)) {
			snprintf(out, size, "UDP");
			return;
		}
		snprintf(out, size, "%lu", (unsigned long)file->socket_protocol);
		return;
	}

	if (file->inode != 0ULL) {
		snprintf(out, size, "%llu", (unsigned long long)file->inode);
		return;
	}

	out[0] = '\0';
}

/* Formats the NAME column with escaped paths, deleted tags, and socket endpoints. */
static void
lsof_format_name(
	const struct system_process_file *file,
	char *out,
	size_t size)
{
	static const uint8_t zero_addr[16] = { 0 };
	char local_addr[LSOF_INET_ADDR_MAX + 4U];
	char remote_addr[LSOF_INET_ADDR_MAX + 4U];
	char raw_v6[LSOF_INET_ADDR_MAX];
	char escaped[LSOF_NAME_TEXT_MAX - 16U];
	size_t addr_len;
	int is_tcp;
	int connected;

	/* Formats IPv4 and IPv6 sockets as local:port[->remote:port][ (state)]. */
	if (file->kind == KERN_SYSTEM_FILE_KIND_SOCKET &&
	    (file->socket_family == PROCFILE_AF_INET ||
	     file->socket_family == PROCFILE_AF_INET6)) {
		addr_len = file->socket_family == PROCFILE_AF_INET ? 4U : 16U;
		connected = file->remote_port != 0U ||
			    memcmp(file->remote_address, zero_addr, addr_len) != 0;

		if (file->socket_family == PROCFILE_AF_INET) {
			lsof_format_ipv4(file->local_address, local_addr, sizeof(local_addr));
			if (connected)
				lsof_format_ipv4(file->remote_address, remote_addr, sizeof(remote_addr));
		} else {
			lsof_format_ipv6(file->local_address, raw_v6, sizeof(raw_v6));
			snprintf(local_addr, sizeof(local_addr), "[%s]", raw_v6);
			if (connected) {
				lsof_format_ipv6(file->remote_address, raw_v6, sizeof(raw_v6));
				snprintf(remote_addr, sizeof(remote_addr), "[%s]", raw_v6);
			}
		}

		is_tcp = file->socket_type == PROCFILE_SOCK_STREAM &&
			 (file->socket_protocol == 0U ||
			  file->socket_protocol == PROCFILE_IPPROTO_TCP);

		if (connected && is_tcp) {
			snprintf(out,
				 size,
				 "%s:%u->%s:%u (%s)",
				 local_addr,
				 (unsigned int)file->local_port,
				 remote_addr,
				 (unsigned int)file->remote_port,
				 lsof_tcp_state_name(file->socket_state));
		} else if (connected) {
			snprintf(out,
				 size,
				 "%s:%u->%s:%u",
				 local_addr,
				 (unsigned int)file->local_port,
				 remote_addr,
				 (unsigned int)file->remote_port);
		} else if (is_tcp) {
			snprintf(out,
				 size,
				 "%s:%u (%s)",
				 local_addr,
				 (unsigned int)file->local_port,
				 lsof_tcp_state_name(file->socket_state));
		} else {
			snprintf(out,
				 size,
				 "%s:%u",
				 local_addr,
				 (unsigned int)file->local_port);
		}
		return;
	}

	lsof_escape_text(file->path, escaped, sizeof(escaped));

	/* Handles anonymous pipes, handles, and unbound unix sockets. */
	if (escaped[0] == '\0') {
		if (file->kind == KERN_SYSTEM_FILE_KIND_PIPE) {
			snprintf(out, size, "pipe");
			return;
		}
		if (file->kind == KERN_SYSTEM_FILE_KIND_HANDLE) {
			snprintf(out, size, "handle");
			return;
		}
		if (file->kind == KERN_SYSTEM_FILE_KIND_SOCKET) {
			snprintf(out, size, "socket");
			return;
		}
		if ((file->flags & KERN_SYSTEM_PROCESS_FILE_DELETED) != 0U) {
			snprintf(out, size, "(deleted)");
			return;
		}
		out[0] = '\0';
		return;
	}

	if ((file->flags & KERN_SYSTEM_PROCESS_FILE_DELETED) != 0U)
		snprintf(out, size, "%s (deleted)", escaped);
	else
		snprintf(out, size, "%s", escaped);
}

/* Formats 4 network-order bytes as dotted-decimal IPv4. */
static void
lsof_format_ipv4(
	const uint8_t addr[4],
	char *out,
	size_t size)
{
	snprintf(out,
		 size,
		 "%u.%u.%u.%u",
		 (unsigned int)addr[0],
		 (unsigned int)addr[1],
		 (unsigned int)addr[2],
		 (unsigned int)addr[3]);
}

/* Formats 16 network-order bytes as canonical compressed IPv6 text. */
static void
lsof_format_ipv6(
	const uint8_t addr[16],
	char *out,
	size_t size)
{
	static const uint8_t v4_mapped_prefix[12] = {
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff
	};
	uint16_t words[8];
	size_t best_start;
	size_t best_len;
	size_t run_start;
	size_t run_len;
	size_t index;
	size_t pos;
	int written;

	/* Formats IPv4-mapped IPv6 addresses using dotted-decimal suffix. */
	if (memcmp(addr, v4_mapped_prefix, sizeof(v4_mapped_prefix)) == 0) {
		snprintf(out,
			 size,
			 "::ffff:%u.%u.%u.%u",
			 (unsigned int)addr[12],
			 (unsigned int)addr[13],
			 (unsigned int)addr[14],
			 (unsigned int)addr[15]);
		return;
	}

	for (index = 0U; index < 8U; index++)
		words[index] = ((uint16_t)addr[index * 2U] << 8) | addr[index * 2U + 1U];

	/* Finds the longest run of two or more zero 16-bit groups. */
	best_start = 8U;
	best_len = 0U;
	run_start = 0U;
	run_len = 0U;
	for (index = 0U; index < 8U; index++) {
		if (words[index] == 0U) {
			if (run_len == 0U)
				run_start = index;
			run_len++;
			if (run_len > best_len) {
				best_start = run_start;
				best_len = run_len;
			}
		} else {
			run_len = 0U;
		}
	}
	if (best_len < 2U) {
		best_start = 8U;
		best_len = 0U;
	}

	pos = 0U;
	index = 0U;

	/* Emits groups while collapsing the chosen zero run to "::". */
	while (index < 8U && pos + 1U < size) {
		if (index == best_start) {
			if (pos + 2U < size) {
				out[pos++] = ':';
				out[pos++] = ':';
			}
			index += best_len;
			continue;
		}
		if (index > 0U && !(best_len != 0U && index == best_start + best_len)) {
			out[pos++] = ':';
			if (pos + 1U >= size)
				break;
		}
		written = snprintf(out + pos, size - pos, "%x", (unsigned int)words[index]);
		if (written < 0 || (size_t)written >= size - pos) {
			pos = size - 1U;
			break;
		}
		pos += (size_t)written;
		index++;
	}
	out[pos] = '\0';
}

/* Maps a kernel TCP state number to its lsof state string. */
static const char *
lsof_tcp_state_name(
	uint32_t state)
{
	/* Translates tcp_state enum values to standard TCP state labels. */
	switch (state) {
	case PROCFILE_TCP_CLOSED:
		return "CLOSED";
	case PROCFILE_TCP_LISTEN:
		return "LISTEN";
	case PROCFILE_TCP_SYN_SENT:
		return "SYN_SENT";
	case PROCFILE_TCP_SYN_RECEIVED:
		return "SYN_RECV";
	case PROCFILE_TCP_ESTABLISHED:
		return "ESTABLISHED";
	case PROCFILE_TCP_FIN_WAIT_1:
		return "FIN_WAIT1";
	case PROCFILE_TCP_FIN_WAIT_2:
		return "FIN_WAIT2";
	case PROCFILE_TCP_CLOSE_WAIT:
		return "CLOSE_WAIT";
	case PROCFILE_TCP_LAST_ACK:
		return "LAST_ACK";
	case PROCFILE_TCP_TIME_WAIT:
		return "TIME_WAIT";
	case PROCFILE_TCP_CLOSING:
		return "CLOSING";
	default:
		return "UNKNOWN";
	}
}

/* Appends one formatted row to table. */
static int
lsof_table_add(
	struct lsof_table *table,
	const struct lsof_row *row)
{
	struct lsof_row *grown;
	size_t capacity;

	if (table->count == table->capacity) {
		capacity = table->capacity == 0U ? LSOF_FIRST_CAPACITY : table->capacity * 2U;
		if (capacity > SIZE_MAX / sizeof(*grown))
			return ENOMEM;
		grown = realloc(table->rows, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		table->rows = grown;
		table->capacity = capacity;
	}

	table->rows[table->count] = *row;
	table->count++;

	/* Succeeded. */
	return 0;
}

/* Prints aligned columns with headers, padding every column except NAME. */
static int
lsof_print_table(
	const struct lsof_table *table,
	FILE *out)
{
	size_t widths[8];
	size_t index;
	size_t len;
	const struct lsof_row *row;
	const char *headers[9] = {
		"COMMAND",
		"PID",
		"USER",
		"FD",
		"TYPE",
		"DEVICE",
		"SIZE/OFF",
		"NODE",
		"NAME"
	};

	/* Initializes column widths from the header lengths. */
	for (index = 0U; index < 8U; index++)
		widths[index] = strlen(headers[index]);

	/* Expands each column width to fit the widest cell. */
	for (index = 0U; index < table->count; index++) {
		row = &table->rows[index];
		len = strlen(row->command);
		if (len > widths[0])
			widths[0] = len;
		len = strlen(row->pid);
		if (len > widths[1])
			widths[1] = len;
		len = strlen(row->user);
		if (len > widths[2])
			widths[2] = len;
		len = strlen(row->fd);
		if (len > widths[3])
			widths[3] = len;
		len = strlen(row->type);
		if (len > widths[4])
			widths[4] = len;
		len = strlen(row->device);
		if (len > widths[5])
			widths[5] = len;
		len = strlen(row->size_off);
		if (len > widths[6])
			widths[6] = len;
		len = strlen(row->node);
		if (len > widths[7])
			widths[7] = len;
	}

	/* Prints the header line without trailing spaces. */
	fprintf(out,
		"%-*s %*s %-*s %-*s %-*s %-*s %*s %*s %s\n",
		(int)widths[0], headers[0],
		(int)widths[1], headers[1],
		(int)widths[2], headers[2],
		(int)widths[3], headers[3],
		(int)widths[4], headers[4],
		(int)widths[5], headers[5],
		(int)widths[6], headers[6],
		(int)widths[7], headers[7],
		headers[8]);

	/* Prints each row without trailing spaces after NAME. */
	for (index = 0U; index < table->count; index++) {
		row = &table->rows[index];
		if (row->name[0] != '\0') {
			fprintf(out,
				"%-*s %*s %-*s %-*s %-*s %-*s %*s %*s %s\n",
				(int)widths[0], row->command,
				(int)widths[1], row->pid,
				(int)widths[2], row->user,
				(int)widths[3], row->fd,
				(int)widths[4], row->type,
				(int)widths[5], row->device,
				(int)widths[6], row->size_off,
				(int)widths[7], row->node,
				row->name);
		} else {
			fprintf(out,
				"%-*s %*s %-*s %-*s %-*s %-*s %*s %*s\n",
				(int)widths[0], row->command,
				(int)widths[1], row->pid,
				(int)widths[2], row->user,
				(int)widths[3], row->fd,
				(int)widths[4], row->type,
				(int)widths[5], row->device,
				(int)widths[6], row->size_off,
				(int)widths[7], row->node);
		}
	}

	if (ferror(out) != 0)
		return EIO;

	/* Succeeded. */
	return 0;
}

/* Prints unique matching PIDs one per line when -t is set. */
static int
lsof_print_terse(
	const struct procfile_file_list *list,
	const struct lsof_options *options,
	const struct procfile_filter *proc_filter,
	FILE *out,
	size_t *printed_count)
{
	size_t index;
	int32_t last_pid;
	int32_t pid;
	int has_last;
	int matches;

	has_last = 0;
	last_pid = -1;
	*printed_count = 0U;

	/* Entries are ordered by ascending process PID, so comparing last_pid deduplicates. */
	for (index = 0U; index < list->count; index++) {
		matches = lsof_entry_matches(options, proc_filter, &list->entries[index]);
		if (!matches)
			continue;

		pid = list->entries[index].process.pid;
		if (has_last && pid == last_pid)
			continue;

		fprintf(out, "%ld\n", (long)pid);
		last_pid = pid;
		has_last = 1;
		(*printed_count)++;
	}

	if (ferror(out) != 0)
		return EIO;

	/* Succeeded. */
	return 0;
}

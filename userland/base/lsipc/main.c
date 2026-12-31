/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lsipc command: shows the limits and the use of the System V IPC
 * facilities, their objects, and the POSIX shared memory objects, named
 * semaphores and message queues.
 */

#include "userland/base/common/command.h"
#include "userland/base/common/lstable.h"
#include "userland/base/lsipc/lsipc.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/ipc-slot.h>
#include <time.h>
#include <unistd.h>
#include <uapi/system.h>

/* Marks an argument a function does not read. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/* What the command shows: the summary, one System V facility, or one kind of POSIX object. */
#define MODE_SUMMARY		0
#define MODE_QUEUES		1
#define MODE_SHMEMS		2
#define MODE_SEMAPHORES		3
#define MODE_POSIX_SHMEMS	4
#define MODE_POSIX_SEMAPHORES	5
#define MODE_POSIX_MQUEUES	6

/* The facilities whose rows the summary shows, as bits of a mask. */
#define FACILITY_MESSAGE	0x01U
#define FACILITY_SHARED		0x02U
#define FACILITY_SEMAPHORE	0x04U
#define FACILITY_ALL		0x07U

/* How a time is written (--time-format). */
#define TIME_SHORT	0
#define TIME_FULL	1
#define TIME_ISO	2

/* The return values of getopt_long for the options that have no letter. */
#define OPTION_OUTPUT_ALL	1000
#define OPTION_NUMERIC_PERMS	1001
#define OPTION_TIME_FORMAT	1002

/* The most -o lists one command line may carry. */
#define LIST_MAX	16U

/* What a cell of the summary holds: nothing, a plain number, or a size in bytes. */
#define CELL_NONE	0
#define CELL_NUMBER	1
#define CELL_SIZE	2

/* The directory where POSIX shared memory objects and named semaphores live. */
#define POSIX_DIRECTORY	"/dev/shm"

/* The size of the text of a time, a permission, an owner or a command. */
#define TEXT_MAX	96U

/* The columns of the summary. */
#define SUMMARY_RESOURCE	0U
#define SUMMARY_DESCRIPTION	1U
#define SUMMARY_LIMIT		2U
#define SUMMARY_USED		3U
#define SUMMARY_PERCENT		4U
#define SUMMARY_COUNT		5U

/* The columns of the list of message queues. */
#define QUEUE_KEY		0U
#define QUEUE_ID		1U
#define QUEUE_PERMS		2U
#define QUEUE_OWNER		3U
#define QUEUE_USEDBYTES		4U
#define QUEUE_MSGS		5U
#define QUEUE_LSPID		6U
#define QUEUE_LRPID		7U
#define QUEUE_CUID		8U
#define QUEUE_CGID		9U
#define QUEUE_UID		10U
#define QUEUE_GID		11U
#define QUEUE_SEND		12U
#define QUEUE_RECV		13U
#define QUEUE_CTIME		14U
#define QUEUE_COUNT		15U

/* The columns of the list of shared memory segments. */
#define SHARED_KEY		0U
#define SHARED_ID		1U
#define SHARED_PERMS		2U
#define SHARED_OWNER		3U
#define SHARED_SIZE		4U
#define SHARED_NATTCH		5U
#define SHARED_CTIME		6U
#define SHARED_CPID		7U
#define SHARED_LPID		8U
#define SHARED_COMMAND		9U
#define SHARED_CUID		10U
#define SHARED_CGID		11U
#define SHARED_UID		12U
#define SHARED_GID		13U
#define SHARED_ATTACH		14U
#define SHARED_DETACH		15U
#define SHARED_COUNT		16U

/* The columns of the list of semaphore sets. */
#define SEMAPHORE_KEY		0U
#define SEMAPHORE_ID		1U
#define SEMAPHORE_PERMS		2U
#define SEMAPHORE_OWNER		3U
#define SEMAPHORE_NSEMS		4U
#define SEMAPHORE_OTIME		5U
#define SEMAPHORE_CTIME		6U
#define SEMAPHORE_CUID		7U
#define SEMAPHORE_CGID		8U
#define SEMAPHORE_UID		9U
#define SEMAPHORE_GID		10U
#define SEMAPHORE_COUNT		11U

/* The columns of the list of POSIX shared memory objects. */
#define POSIX_SHARED_NAME	0U
#define POSIX_SHARED_OWNER	1U
#define POSIX_SHARED_PERMS	2U
#define POSIX_SHARED_SIZE	3U
#define POSIX_SHARED_MTIME	4U
#define POSIX_SHARED_UID	5U
#define POSIX_SHARED_GID	6U
#define POSIX_SHARED_COUNT	7U

/* The columns of the list of POSIX named semaphores. */
#define POSIX_SEM_NAME		0U
#define POSIX_SEM_OWNER		1U
#define POSIX_SEM_PERMS		2U
#define POSIX_SEM_MTIME		3U
#define POSIX_SEM_UID		4U
#define POSIX_SEM_GID		5U
#define POSIX_SEM_COUNT		6U

/*
 * What one System V object looks like to the kernel, whichever facility
 * it belongs to (the three descriptions differ, and __ipc_stat_slot fills
 * the one of the facility it is asked about).
 */
union ipc_description {
	struct kern_msqid_ds message;
	struct kern_shmid_ds shared;
	struct kern_semid_ds semaphore;
};

/*
 * What the command line asked for.
 *
 * mode is one of MODE_*; global and id_given narrow a list; lists keep each
 * -o argument in order, because a later "+COL" adds to an earlier choice.
 */
struct options {
	int mode;
	int global;
	int id_given;
	int id;
	int bytes;
	int output_all;
	int numeric_perms;
	int time_format;
	int help;
	unsigned int format;
	unsigned int flags;
	const char *lists[LIST_MAX];
	size_t list_count;
};

/*
 * The state of one run: the options, the table being filled, the time the
 * run started (for the short form of times), the totals the summary adds up
 * while it walks the System V tables, and the descriptor of /dev/system
 * (opened the first time a command name is wanted).
 */
struct context {
	const struct options *options;
	struct lstable *table;
	struct tm today;
	uint64_t message_bytes;
	uint64_t message_count;
	uint64_t shared_bytes;
	uint64_t semaphore_total;
	uint64_t matched;
	int system_descriptor;
	int system_tried;
};

/*
 * What a walk of one System V table found: how many slots the table has
 * and how many are in use (readable or not).
 */
struct walk_result {
	uint64_t slot_count;
	uint64_t used_count;
};

/* What a walk does with each readable object of a table. */
typedef int (*visit_function)(struct context *context, int id, const union ipc_description *description);

/*
 * The columns that are the same in every list of a System V facility, in
 * the order set_common_cells takes them: key, permissions, owner, creator's
 * user and group, owner's user and group.
 */
static const size_t queue_common_columns[7] = {
	QUEUE_KEY, QUEUE_PERMS, QUEUE_OWNER, QUEUE_CUID, QUEUE_CGID, QUEUE_UID, QUEUE_GID
};
static const size_t shared_common_columns[7] = {
	SHARED_KEY, SHARED_PERMS, SHARED_OWNER, SHARED_CUID, SHARED_CGID, SHARED_UID, SHARED_GID
};
static const size_t semaphore_common_columns[7] = {
	SEMAPHORE_KEY, SEMAPHORE_PERMS, SEMAPHORE_OWNER, SEMAPHORE_CUID, SEMAPHORE_CGID, SEMAPHORE_UID, SEMAPHORE_GID
};

/* The long options. */
static const struct option long_options[] = {
	{ "queues", no_argument, NULL, 'q' },
	{ "shmems", no_argument, NULL, 'm' },
	{ "semaphores", no_argument, NULL, 's' },
	{ "posix-shmems", no_argument, NULL, 'M' },
	{ "posix-semaphores", no_argument, NULL, 'S' },
	{ "posix-mqueues", no_argument, NULL, 'Q' },
	{ "global", no_argument, NULL, 'g' },
	{ "id", required_argument, NULL, 'i' },
	{ "bytes", no_argument, NULL, 'b' },
	{ "json", no_argument, NULL, 'J' },
	{ "pairs", no_argument, NULL, 'P' },
	{ "raw", no_argument, NULL, 'r' },
	{ "noheadings", no_argument, NULL, 'n' },
	{ "output", required_argument, NULL, 'o' },
	{ "output-all", no_argument, NULL, OPTION_OUTPUT_ALL },
	{ "numeric-perms", no_argument, NULL, OPTION_NUMERIC_PERMS },
	{ "time-format", required_argument, NULL, OPTION_TIME_FORMAT },
	{ "help", no_argument, NULL, 'h' },
	{ NULL, 0, NULL, 0 }
};

/* The columns of the summary. */
static const struct lstable_column summary_columns[SUMMARY_COUNT] = {
	{ "RESOURCE", "Resource name", LSTABLE_COLUMN_DEFAULT },
	{ "DESCRIPTION", "Resource description", LSTABLE_COLUMN_DEFAULT },
	{ "LIMIT", "Limit of the resource", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "USED", "Currently used", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "USE%", "Currently used, as a percentage of the limit", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT }
};

/* The columns of the list of message queues. */
static const struct lstable_column queue_columns[QUEUE_COUNT] = {
	{ "KEY", "Queue key", LSTABLE_COLUMN_DEFAULT },
	{ "ID", "Queue ID", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "PERMS", "Permissions", LSTABLE_COLUMN_DEFAULT },
	{ "OWNER", "Owner", LSTABLE_COLUMN_DEFAULT },
	{ "USEDBYTES", "Bytes used in the queue", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "MSGS", "Messages in the queue", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "LSPID", "Process ID of the last sender", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "LRPID", "Process ID of the last receiver", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "CUID", "Creator's user ID", LSTABLE_COLUMN_RIGHT },
	{ "CGID", "Creator's group ID", LSTABLE_COLUMN_RIGHT },
	{ "UID", "Owner's user ID", LSTABLE_COLUMN_RIGHT },
	{ "GID", "Owner's group ID", LSTABLE_COLUMN_RIGHT },
	{ "SEND", "Time of the last send", 0 },
	{ "RECV", "Time of the last receive", 0 },
	{ "CTIME", "Time of the last change", 0 }
};

/* The columns of the list of shared memory segments. */
static const struct lstable_column shared_columns[SHARED_COUNT] = {
	{ "KEY", "Segment key", LSTABLE_COLUMN_DEFAULT },
	{ "ID", "Segment ID", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "PERMS", "Permissions", LSTABLE_COLUMN_DEFAULT },
	{ "OWNER", "Owner", LSTABLE_COLUMN_DEFAULT },
	{ "SIZE", "Size of the segment", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "NATTCH", "Number of attached processes", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "CTIME", "Time of the last change", LSTABLE_COLUMN_DEFAULT },
	{ "CPID", "Process ID of the creator", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "LPID", "Process ID of the last attach or detach", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "COMMAND", "Command of the creator", LSTABLE_COLUMN_DEFAULT },
	{ "CUID", "Creator's user ID", LSTABLE_COLUMN_RIGHT },
	{ "CGID", "Creator's group ID", LSTABLE_COLUMN_RIGHT },
	{ "UID", "Owner's user ID", LSTABLE_COLUMN_RIGHT },
	{ "GID", "Owner's group ID", LSTABLE_COLUMN_RIGHT },
	{ "ATTACH", "Time of the last attach", 0 },
	{ "DETACH", "Time of the last detach", 0 }
};

/* The columns of the list of semaphore sets. */
static const struct lstable_column semaphore_columns[SEMAPHORE_COUNT] = {
	{ "KEY", "Semaphore set key", LSTABLE_COLUMN_DEFAULT },
	{ "ID", "Semaphore set ID", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "PERMS", "Permissions", LSTABLE_COLUMN_DEFAULT },
	{ "OWNER", "Owner", LSTABLE_COLUMN_DEFAULT },
	{ "NSEMS", "Number of semaphores in the set", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "OTIME", "Time of the last semaphore operation", 0 },
	{ "CTIME", "Time of the last change", 0 },
	{ "CUID", "Creator's user ID", LSTABLE_COLUMN_RIGHT },
	{ "CGID", "Creator's group ID", LSTABLE_COLUMN_RIGHT },
	{ "UID", "Owner's user ID", LSTABLE_COLUMN_RIGHT },
	{ "GID", "Owner's group ID", LSTABLE_COLUMN_RIGHT }
};

/* The columns of the list of POSIX shared memory objects. */
static const struct lstable_column posix_shared_columns[POSIX_SHARED_COUNT] = {
	{ "NAME", "Name of the object", LSTABLE_COLUMN_DEFAULT },
	{ "OWNER", "Owner", LSTABLE_COLUMN_DEFAULT },
	{ "PERMS", "Permissions", LSTABLE_COLUMN_DEFAULT },
	{ "SIZE", "Size of the object", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "MTIME", "Time of the last change of the contents", LSTABLE_COLUMN_DEFAULT },
	{ "UID", "Owner's user ID", LSTABLE_COLUMN_RIGHT },
	{ "GID", "Owner's group ID", LSTABLE_COLUMN_RIGHT }
};

/* The columns of the list of POSIX named semaphores. */
static const struct lstable_column posix_semaphore_columns[POSIX_SEM_COUNT] = {
	{ "NAME", "Name of the semaphore", LSTABLE_COLUMN_DEFAULT },
	{ "OWNER", "Owner", LSTABLE_COLUMN_DEFAULT },
	{ "PERMS", "Permissions", LSTABLE_COLUMN_DEFAULT },
	{ "MTIME", "Time of the last change", LSTABLE_COLUMN_DEFAULT },
	{ "UID", "Owner's user ID", LSTABLE_COLUMN_RIGHT },
	{ "GID", "Owner's group ID", LSTABLE_COLUMN_RIGHT }
};

static void usage(FILE *out);
static int parse_options(int argc, char **argv, struct options *options);
static int set_mode(struct options *options, int mode);
static int parse_id(const char *text, int *id);
static int parse_time_format(const char *text, int *time_format);
static int check_options(const struct options *options);
static struct lstable *create_table(int mode);
static int choose_columns(struct lstable *table, const struct options *options);
static int fill_table(struct context *context);
static int fill_summary(struct context *context, unsigned int facilities);
static int add_summary_row(struct context *context, const char *resource, const char *description, int limit_type, uint64_t limit, int used_type, uint64_t used, int percent);
static int set_summary_value(struct lstable_row *row, size_t column, int type, uint64_t value);
static int walk_facility(struct context *context, int facility, const char *name, visit_function visit, struct walk_result *result);
static int total_message(struct context *context, int id, const union ipc_description *description);
static int total_shared(struct context *context, int id, const union ipc_description *description);
static int total_semaphore(struct context *context, int id, const union ipc_description *description);
static int list_message(struct context *context, int id, const union ipc_description *description);
static int list_shared(struct context *context, int id, const union ipc_description *description);
static int list_semaphore(struct context *context, int id, const union ipc_description *description);
static int skip_object(const struct context *context, int id);
static int set_common_cells(struct context *context, struct lstable_row *row, const struct kern_sysv_perm *perm, const size_t *columns);
static int fill_posix(struct context *context);
static int set_posix_shared_cells(const struct context *context, struct lstable_row *row, const struct lsipc_posix_object *object);
static int set_posix_semaphore_cells(const struct context *context, struct lstable_row *row, const struct lsipc_posix_object *object);
static int fill_posix_mqueues(struct context *context);
static int set_posix_mqueue_cells(const struct context *context, struct lstable_row *row, const struct system_mqueue_info *queue);
static int set_owner_cell(struct lstable_row *row, size_t column, uint32_t uid);
static int set_perms_cell(const struct context *context, struct lstable_row *row, size_t column, unsigned int mode);
static int set_time_cell(const struct context *context, struct lstable_row *row, size_t column, int64_t seconds);
static void format_time(const struct context *context, int64_t seconds, char *text, size_t size);
static void lookup_command(struct context *context, int32_t pid, char *text, size_t size);
static int report_error(const char *what, int error);

/*
 * Shows the IPC facilities as the options ask.
 */
int
main(
	int argc,
	char **argv)
{
	struct options options;
	struct context context;
	struct lstable *table;
	time_t now;
	struct tm *local;
	int error;
	int status;

	/* Reads the command line. */
	error = parse_options(argc, argv, &options);
	if (error != 0)
		return EXIT_FAILURE;

	/* Refuses options that do not go with the mode chosen. */
	error = check_options(&options);
	if (error != 0)
		return EXIT_FAILURE;

	/* Creates the table of the mode chosen. */
	table = create_table(options.mode);
	if (table == NULL) {
		fprintf(stderr, "lsipc: out of memory\n");
		return EXIT_FAILURE;
	}

	/* Applies the choice of columns and the form of output. */
	error = choose_columns(table, &options);
	if (error != 0) {
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Prints the usage and the columns the table has, for the form chosen. */
	if (options.help) {
		usage(stdout);
		printf("\nColumns:\n");
		error = lstable_list_columns(table, stdout);
		lstable_destroy(table);
		if (error != 0) {
			fprintf(stderr, "lsipc: write error\n");
			return EXIT_FAILURE;
		}

		/* Writes out standard output, reporting a write failure. */
		status = command_finish_output(EXIT_SUCCESS);
		if (status != EXIT_SUCCESS)
			return EXIT_FAILURE;

		/* Succeeded: the help is written. */
		return EXIT_SUCCESS;
	}

	/* Starts the state of the run, with the local date that "today" means for short times. */
	memset(&context, 0, sizeof(context));
	context.options = &options;
	context.table = table;
	context.system_descriptor = -1;
	now = time(NULL);
	local = localtime(&now);
	if (local != NULL)
		context.today = *local;

	/* Fills the table from the kernel or from /dev/shm. */
	error = fill_table(&context);
	if (context.system_descriptor >= 0)
		(void)close(context.system_descriptor);
	if (error != 0) {
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Shows nothing, and fails, when the one object asked for with -i is not there. */
	if (options.id_given && context.matched == 0) {
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Prints the table. */
	error = lstable_print(table, stdout);
	lstable_destroy(table);
	if (error != 0) {
		fprintf(stderr, "lsipc: write error\n");
		return EXIT_FAILURE;
	}

	/* Writes out standard output, reporting a write failure. */
	status = command_finish_output(EXIT_SUCCESS);
	if (status != EXIT_SUCCESS)
		return EXIT_FAILURE;

	/* Succeeded: the table is printed. */
	return EXIT_SUCCESS;
}

/*
 * Writes the usage line.
 */
static void
usage(
	FILE *out)
{
	/* Writes the synopsis. */
	fprintf(out, "usage: lsipc [-q | -m | -s | -M | -S | -Q] [-g] [-i ID] [-b] [-J | -P | -r] [-n]\n");
	fprintf(out, "             [-o LIST] [--output-all] [--numeric-perms]\n");
	fprintf(out, "             [--time-format=short|full|iso] [-h]\n");
}

/*
 * Reads the options of the command line into the options record.
 *
 * Returns 0, or 1 after writing the reason (and the usage) to stderr.
 */
static int
parse_options(
	int argc,
	char **argv,
	struct options *options)
{
	int option;
	int error;

	/* Starts from the defaults: the summary, aligned, short times. */
	memset(options, 0, sizeof(*options));
	options->mode = MODE_SUMMARY;
	options->format = LSTABLE_FORMAT_ALIGNED;
	options->time_format = TIME_SHORT;

	/* Reads each option; the last of the output forms wins. */
	for (option = getopt_long(argc, argv, "qmsMSQgi:bJPrno:h", long_options, NULL);
	     option != -1;
	     option = getopt_long(argc, argv, "qmsMSQgi:bJPrno:h", long_options, NULL)) {
		error = 0;

		/* Records what the option asks for. */
		switch (option) {
		case 'q':
			error = set_mode(options, MODE_QUEUES);
			break;
		case 'm':
			error = set_mode(options, MODE_SHMEMS);
			break;
		case 's':
			error = set_mode(options, MODE_SEMAPHORES);
			break;
		case 'M':
			error = set_mode(options, MODE_POSIX_SHMEMS);
			break;
		case 'S':
			error = set_mode(options, MODE_POSIX_SEMAPHORES);
			break;
		case 'Q':
			error = set_mode(options, MODE_POSIX_MQUEUES);
			break;
		case 'g':
			options->global = 1;
			break;
		case 'i':
			error = parse_id(optarg, &options->id);
			options->id_given = 1;
			break;
		case 'b':
			options->bytes = 1;
			break;
		case 'J':
			options->format = LSTABLE_FORMAT_JSON;
			break;
		case 'P':
			options->format = LSTABLE_FORMAT_PAIRS;
			break;
		case 'r':
			options->format = LSTABLE_FORMAT_RAW;
			break;
		case 'n':
			options->flags |= LSTABLE_NO_HEADINGS;
			break;
		case 'o':
			if (options->list_count >= LIST_MAX) {
				fprintf(stderr, "lsipc: too many -o options\n");
				error = 1;
			} else {
				options->lists[options->list_count] = optarg;
				options->list_count++;
			}
			break;
		case OPTION_OUTPUT_ALL:
			options->output_all = 1;
			break;
		case OPTION_NUMERIC_PERMS:
			options->numeric_perms = 1;
			break;
		case OPTION_TIME_FORMAT:
			error = parse_time_format(optarg, &options->time_format);
			break;
		case 'h':
			options->help = 1;
			break;
		default:
			/* An option nobody knows, which getopt_long has already reported. */
			error = 1;
			break;
		}

		/* Stops at the first wrong option. */
		if (error != 0) {
			usage(stderr);
			return 1;
		}
	}

	/* Refuses an operand, which the command does not take. */
	if (optind != argc) {
		fprintf(stderr, "lsipc: unexpected argument: %s\n", argv[optind]);
		usage(stderr);
		return 1;
	}

	/* Succeeded: the options are read. */
	return 0;
}

/*
 * Chooses what to show; choosing two different things is a wrong use.
 */
static int
set_mode(
	struct options *options,
	int mode)
{
	/* Refuses a second, different choice among -q -m -s -M -S -Q. */
	if (options->mode != MODE_SUMMARY && options->mode != mode) {
		fprintf(stderr, "lsipc: only one of -q, -m, -s, -M, -S and -Q may be given\n");
		return 1;
	}

	/* Records the choice. */
	options->mode = mode;

	/* Succeeded: the mode is chosen. */
	return 0;
}

/*
 * Reads the ID of -i: a decimal number that fits an int.
 */
static int
parse_id(
	const char *text,
	int *id)
{
	char *end;
	long value;

	/* Refuses an empty text, a sign, a letter and a number out of range. */
	errno = 0;
	value = strtol(text, &end, 10);
	if (text[0] == '\0' || *end != '\0' || errno != 0 || value < 0 || value > INT_MAX) {
		fprintf(stderr, "lsipc: invalid ID: %s\n", text);
		return 1;
	}

	/* Records the ID. */
	*id = (int)value;

	/* Succeeded: the ID is read. */
	return 0;
}

/*
 * Reads the argument of --time-format: short, full or iso.
 */
static int
parse_time_format(
	const char *text,
	int *time_format)
{
	int same;

	/* Accepts "short". */
	same = strcmp(text, "short");
	if (same == 0) {
		*time_format = TIME_SHORT;
		return 0;
	}

	/* Accepts "full". */
	same = strcmp(text, "full");
	if (same == 0) {
		*time_format = TIME_FULL;
		return 0;
	}

	/* Accepts "iso". */
	same = strcmp(text, "iso");
	if (same == 0) {
		*time_format = TIME_ISO;
		return 0;
	}

	/* Refuses any other word. */
	fprintf(stderr, "lsipc: invalid time format: %s\n", text);
	return 1;
}

/*
 * Refuses options that do not go with the mode: -g and -i belong to a list of a System V facility, and not together.
 */
static int
check_options(
	const struct options *options)
{
	int system_v;

	/* Tells a System V list from the other modes. */
	system_v = 0;
	if (options->mode == MODE_QUEUES || options->mode == MODE_SHMEMS || options->mode == MODE_SEMAPHORES)
		system_v = 1;

	/* Refuses -g and -i outside a System V list. */
	if ((options->global || options->id_given) && !system_v) {
		fprintf(stderr, "lsipc: -g and -i go with -q, -m or -s\n");
		usage(stderr);
		return 1;
	}

	/* Refuses -g and -i together. */
	if (options->global && options->id_given) {
		fprintf(stderr, "lsipc: -g and -i cannot be used together\n");
		usage(stderr);
		return 1;
	}

	/* Succeeded: the options go together. */
	return 0;
}

/*
 * Creates the table of columns that the mode shows, with its JSON root.
 */
static struct lstable *
create_table(
	int mode)
{
	struct lstable *table;

	/* Creates the table of the mode. */
	table = NULL;
	switch (mode) {
	case MODE_QUEUES:
		table = lstable_create(queue_columns, QUEUE_COUNT, "messages");
		break;
	case MODE_SHMEMS:
		table = lstable_create(shared_columns, SHARED_COUNT, "sharedmemory");
		break;
	case MODE_SEMAPHORES:
		table = lstable_create(semaphore_columns, SEMAPHORE_COUNT, "semaphores");
		break;
	case MODE_POSIX_SHMEMS:
		table = lstable_create(posix_shared_columns, POSIX_SHARED_COUNT, "posixsharedmemory");
		break;
	case MODE_POSIX_SEMAPHORES:
		table = lstable_create(posix_semaphore_columns, POSIX_SEM_COUNT, "posixsemaphores");
		break;
	case MODE_POSIX_MQUEUES:
		table = lstable_create(lsipc_mqueue_columns, LSIPC_MQUEUE_COUNT, "posixmessages");
		break;
	default:
		table = lstable_create(summary_columns, SUMMARY_COUNT, "ipclimits");
		break;
	}

	/* Hands the table, or NULL when memory ran out, to the caller. */
	return table;
}

/*
 * Applies the form of output and the choice of columns of the options to the table.
 */
static int
choose_columns(
	struct lstable *table,
	const struct options *options)
{
	char unknown[LSTABLE_NAME_MAX];
	unsigned int flags;
	size_t index;
	int error;

	/* Sets the form of output; -b shows the sizes in bytes. */
	flags = options->flags;
	if (options->bytes)
		flags |= LSTABLE_BYTES;
	error = lstable_set_format(table, options->format, flags);
	if (error != 0)
		return report_error("cannot set the output form", error);

	/* Chooses every column when asked, before the lists add to or replace the choice. */
	if (options->output_all) {
		error = lstable_select_all(table);
		if (error != 0)
			return report_error("cannot choose the columns", error);
	}

	/* Applies each -o list in the order given. */
	for (index = 0;
	     index < options->list_count;
	     index++) {
		error = lstable_select(table, options->lists[index], unknown, sizeof(unknown));
		if (error != 0) {
			if (unknown[0] != '\0')
				fprintf(stderr, "lsipc: unknown column: %s\n", unknown);
			else
				fprintf(stderr, "lsipc: invalid list of columns: %s\n", options->lists[index]);
			return 1;
		}
	}

	/* Succeeded: the table is set up. */
	return 0;
}

/*
 * Fills the table with the rows of the mode chosen.
 */
static int
fill_table(
	struct context *context)
{
	const struct options *options;
	unsigned int facilities;
	struct walk_result walk;
	int error;

	/* Reads the mode. */
	options = context->options;

	/* Fills the summary, of one facility with -g and of all of them otherwise. */
	if (options->mode == MODE_SUMMARY) {
		error = fill_summary(context, FACILITY_ALL);
		return error;
	}

	/* Fills the summary rows of the facility of -g. */
	if (options->global) {
		facilities = FACILITY_MESSAGE;
		if (options->mode == MODE_SHMEMS)
			facilities = FACILITY_SHARED;
		else if (options->mode == MODE_SEMAPHORES)
			facilities = FACILITY_SEMAPHORE;
		error = fill_summary(context, facilities);
		return error;
	}

	/* Lists the objects of a facility, one row each, in the order of the slots. */
	if (options->mode == MODE_QUEUES) {
		error = walk_facility(context, IPC_SLOT_MSG, "message queues", list_message, &walk);
		return error;
	}
	if (options->mode == MODE_SHMEMS) {
		error = walk_facility(context, IPC_SLOT_SHM, "shared memory", list_shared, &walk);
		return error;
	}
	if (options->mode == MODE_SEMAPHORES) {
		error = walk_facility(context, IPC_SLOT_SEM, "semaphores", list_semaphore, &walk);
		return error;
	}

	/* Lists the POSIX message queues, which the kernel names. */
	if (options->mode == MODE_POSIX_MQUEUES) {
		error = fill_posix_mqueues(context);
		return error;
	}

	/* Lists the POSIX objects of /dev/shm. */
	error = fill_posix(context);
	return error;
}

/*
 * Fills the summary rows of the facilities in the mask.
 *
 * The tables are walked first so that the sums are known; the rows are added
 * in the order of the summary: message queues, shared memory, semaphores.
 */
static int
fill_summary(
	struct context *context,
	unsigned int facilities)
{
	struct walk_result message;
	struct walk_result shared;
	struct walk_result semaphore;
	int error;

	/* Walks the tables the summary needs and adds up what they hold. */
	memset(&message, 0, sizeof(message));
	memset(&shared, 0, sizeof(shared));
	memset(&semaphore, 0, sizeof(semaphore));
	if ((facilities & FACILITY_MESSAGE) != 0) {
		error = walk_facility(context, IPC_SLOT_MSG, "message queues", total_message, &message);
		if (error != 0)
			return error;
	}
	if ((facilities & FACILITY_SHARED) != 0) {
		error = walk_facility(context, IPC_SLOT_SHM, "shared memory", total_shared, &shared);
		if (error != 0)
			return error;
	}
	if ((facilities & FACILITY_SEMAPHORE) != 0) {
		error = walk_facility(context, IPC_SLOT_SEM, "semaphores", total_semaphore, &semaphore);
		if (error != 0)
			return error;
	}

	/* Adds the rows of the message queues. */
	if ((facilities & FACILITY_MESSAGE) != 0) {
		error = add_summary_row(context, "MSGMNI", "Number of message queues",
					CELL_NUMBER, message.slot_count, CELL_NUMBER, message.used_count, 1);
		if (error != 0)
			return error;
		error = add_summary_row(context, "MSGMAX", "Max size of message (bytes)",
					CELL_SIZE, KERN_SYSV_MSGMAX, CELL_NONE, 0, 0);
		if (error != 0)
			return error;
		error = add_summary_row(context, "MSGMNB", "Default max size of queue (bytes)",
					CELL_SIZE, KERN_SYSV_MSGMNB, CELL_NONE, 0, 0);
		if (error != 0)
			return error;
		error = add_summary_row(context, "MSGTOTALBYTES", "Bytes in all message queues",
					CELL_SIZE, KERN_SYSV_MSG_TOTAL_BYTES, CELL_SIZE, context->message_bytes, 1);
		if (error != 0)
			return error;
		error = add_summary_row(context, "MSGTOTALMSGS", "Messages in all message queues",
					CELL_NUMBER, KERN_SYSV_MSG_TOTAL_COUNT, CELL_NUMBER, context->message_count, 1);
		if (error != 0)
			return error;
	}

	/* Adds the rows of the shared memory. */
	if ((facilities & FACILITY_SHARED) != 0) {
		error = add_summary_row(context, "SHMMNI", "Number of shared memory segments",
					CELL_NUMBER, shared.slot_count, CELL_NUMBER, shared.used_count, 1);
		if (error != 0)
			return error;
		error = add_summary_row(context, "SHMALL", "Shared memory in use (bytes)",
					CELL_NONE, 0, CELL_SIZE, context->shared_bytes, 0);
		if (error != 0)
			return error;
		error = add_summary_row(context, "SHMMAX", "Max size of shared memory segment (bytes)",
					CELL_SIZE, KERN_SYSV_SHMMAX, CELL_NONE, 0, 0);
		if (error != 0)
			return error;
		error = add_summary_row(context, "SHMMIN", "Min size of shared memory segment (bytes)",
					CELL_SIZE, KERN_SYSV_SHMMIN, CELL_NONE, 0, 0);
		if (error != 0)
			return error;
	}

	/* Adds the rows of the semaphores. */
	if ((facilities & FACILITY_SEMAPHORE) != 0) {
		error = add_summary_row(context, "SEMMNI", "Number of semaphore identifiers",
					CELL_NUMBER, semaphore.slot_count, CELL_NUMBER, semaphore.used_count, 1);
		if (error != 0)
			return error;
		error = add_summary_row(context, "SEMMNS", "Total number of semaphores",
					CELL_NONE, 0, CELL_NUMBER, context->semaphore_total, 0);
		if (error != 0)
			return error;
		error = add_summary_row(context, "SEMMSL", "Max semaphores per semaphore set",
					CELL_NUMBER, KERN_SYSV_SEMMSL, CELL_NONE, 0, 0);
		if (error != 0)
			return error;
		error = add_summary_row(context, "SEMOPM", "Max number of operations per semop(2)",
					CELL_NUMBER, KERN_SYSV_SEMOPM, CELL_NONE, 0, 0);
		if (error != 0)
			return error;
		error = add_summary_row(context, "SEMVMX", "Semaphore max value",
					CELL_NUMBER, (uint64_t)KERN_SYSV_SEMVMX, CELL_NONE, 0, 0);
		if (error != 0)
			return error;
	}

	/* Succeeded: the rows are added. */
	return 0;
}

/*
 * Adds one row of the summary.
 *
 * A cell of type CELL_NONE shows "-".  The USE% cell is calculated from the
 * used value and the limit when percent is nonzero, and is "-" otherwise.
 */
static int
add_summary_row(
	struct context *context,
	const char *resource,
	const char *description,
	int limit_type,
	uint64_t limit,
	int used_type,
	uint64_t used,
	int percent)
{
	struct lstable_row *row;
	char text[LSIPC_PERCENT_TEXT_MAX];
	int error;

	/* Adds the row. */
	row = lstable_add_row(context->table, NULL);
	if (row == NULL)
		return report_error("cannot add a row", errno);

	/* Sets the name and the description of the resource. */
	error = lstable_set_text(row, SUMMARY_RESOURCE, resource);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_text(row, SUMMARY_DESCRIPTION, description);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the limit and the use. */
	error = set_summary_value(row, SUMMARY_LIMIT, limit_type, limit);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = set_summary_value(row, SUMMARY_USED, used_type, used);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets how much of the limit is used, or "-" where it has no meaning. */
	strcpy(text, "-");
	if (percent) {
		error = lsipc_use_percent(used, limit, text, sizeof(text));
		if (error != 0)
			return report_error("cannot calculate a percentage", error);
	}
	error = lstable_set_text(row, SUMMARY_PERCENT, text);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Succeeded: the row is added. */
	return 0;
}

/*
 * Sets a cell of the summary to a number, a size, or "-".
 */
static int
set_summary_value(
	struct lstable_row *row,
	size_t column,
	int type,
	uint64_t value)
{
	int error;

	/* Sets a size cell, which the table shows with a unit unless -b was given. */
	if (type == CELL_SIZE) {
		error = lstable_set_size(row, column, value);
		return error;
	}

	/* Sets a number cell. */
	if (type == CELL_NUMBER) {
		error = lstable_set_number(row, column, value);
		return error;
	}

	/* Sets "-" for a cell that has no value. */
	error = lstable_set_text(row, column, "-");
	return error;
}

/*
 * Walks the slots of one System V table and calls the visit function for each readable object.
 *
 * An empty slot is passed over; a slot in use that the user may not read
 * counts as used but is not visited.  A facility the kernel does not have
 * is a table of no slots.  Returns 0, or 1 after reporting the error.
 */
static int
walk_facility(
	struct context *context,
	int facility,
	const char *name,
	visit_function visit,
	struct walk_result *result)
{
	union ipc_description description;
	int slot_count;
	int slot;
	int id;
	int error;

	/* Asks how many slots the table has. */
	result->slot_count = 0;
	result->used_count = 0;
	slot_count = __ipc_slot_count(facility);
	if (slot_count < 0) {
		error = errno;

		/* A kernel without the facility has nothing to show. */
		if (error == ENOSYS)
			return 0;

		/* Reports a table that could not be asked about. */
		fprintf(stderr, "lsipc: %s: %s\n", name, strerror(error));
		return 1;
	}
	result->slot_count = (uint64_t)slot_count;

	/* Reads each slot of the table. */
	for (slot = 0;
	     slot < slot_count;
	     slot++) {
		memset(&description, 0, sizeof(description));
		id = __ipc_stat_slot(facility, slot, &description);
		if (id < 0) {
			error = errno;

			/* An empty slot is no object. */
			if (error == EINVAL)
				continue;

			/* An object the user may not read is used, and cannot be shown. */
			if (error == EACCES) {
				result->used_count++;
				continue;
			}

			/* Reports a slot that could not be read. */
			fprintf(stderr, "lsipc: %s: %s\n", name, strerror(error));
			return 1;
		}

		/* Counts the object and lets the visit function use it. */
		result->used_count++;
		error = visit(context, id, &description);
		if (error != 0)
			return 1;
	}

	/* Succeeded: every slot is walked. */
	return 0;
}

/*
 * Adds a message queue to the sums of the summary.
 */
static int
total_message(
	struct context *context,
	int id,
	const union ipc_description *description)
{
	/* Adds the bytes and the messages the queue holds. */
	UNUSED_PARAMETER(id);
	context->message_bytes += description->message.cbytes;
	context->message_count += description->message.qnum;

	/* Succeeded: the queue is added. */
	return 0;
}

/*
 * Adds a shared memory segment to the sums of the summary.
 */
static int
total_shared(
	struct context *context,
	int id,
	const union ipc_description *description)
{
	UNUSED_PARAMETER(id);

	/* Adds the bytes of the segment. */
	context->shared_bytes += description->shared.segsz;

	/* Succeeded: the segment is added. */
	return 0;
}

/*
 * Adds a semaphore set to the sums of the summary.
 */
static int
total_semaphore(
	struct context *context,
	int id,
	const union ipc_description *description)
{
	UNUSED_PARAMETER(id);

	/* Adds the semaphores of the set. */
	context->semaphore_total += description->semaphore.nsems;

	/* Succeeded: the set is added. */
	return 0;
}

/*
 * Tells whether -i asked for another object than this one.  Returns 1 to skip it.
 *
 * An object that is not skipped counts as matched, so that the command can
 * tell that the object asked for exists.
 */
static int
skip_object(
	const struct context *context,
	int id)
{
	const struct options *options;

	/* Shows every object when no ID was given. */
	options = context->options;
	if (!options->id_given)
		return 0;

	/* Skips the objects of other IDs. */
	if (options->id != id)
		return 1;

	/* Succeeded: the object is the one asked for. */
	return 0;
}

/*
 * Adds a message queue to the list.
 */
static int
list_message(
	struct context *context,
	int id,
	const union ipc_description *description)
{
	const struct kern_msqid_ds *queue;
	struct lstable_row *row;
	int error;

	/* Passes over a queue other than the one -i asked for. */
	if (skip_object(context, id))
		return 0;
	context->matched++;
	queue = &description->message;

	/* Adds the row. */
	row = lstable_add_row(context->table, NULL);
	if (row == NULL)
		return report_error("cannot add a row", errno);

	/* Sets the cells every facility has. */
	error = set_common_cells(context, row, &queue->perm, queue_common_columns);
	if (error != 0)
		return error;

	/* Sets the identifier and what the queue holds. */
	error = lstable_set_number(row, QUEUE_ID, (uint64_t)id);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_size(row, QUEUE_USEDBYTES, queue->cbytes);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, QUEUE_MSGS, queue->qnum);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the last sender and the last receiver. */
	error = lstable_set_signed(row, QUEUE_LSPID, queue->lspid);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_signed(row, QUEUE_LRPID, queue->lrpid);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the times. */
	error = set_time_cell(context, row, QUEUE_SEND, queue->stime);
	if (error != 0)
		return error;
	error = set_time_cell(context, row, QUEUE_RECV, queue->rtime);
	if (error != 0)
		return error;
	error = set_time_cell(context, row, QUEUE_CTIME, queue->ctime);
	if (error != 0)
		return error;

	/* Succeeded: the queue is listed. */
	return 0;
}

/*
 * Adds a shared memory segment to the list.
 */
static int
list_shared(
	struct context *context,
	int id,
	const union ipc_description *description)
{
	const struct kern_shmid_ds *segment;
	struct lstable_row *row;
	char command[TEXT_MAX];
	int shown;
	int error;

	/* Passes over a segment other than the one -i asked for. */
	if (skip_object(context, id))
		return 0;
	context->matched++;
	segment = &description->shared;

	/* Adds the row. */
	row = lstable_add_row(context->table, NULL);
	if (row == NULL)
		return report_error("cannot add a row", errno);

	/* Sets the cells every facility has. */
	error = set_common_cells(context, row, &segment->perm, shared_common_columns);
	if (error != 0)
		return error;

	/* Sets the identifier, the size and the processes attached. */
	error = lstable_set_number(row, SHARED_ID, (uint64_t)id);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_size(row, SHARED_SIZE, segment->segsz);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, SHARED_NATTCH, segment->nattch);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the creator and the last process to attach or detach. */
	error = lstable_set_signed(row, SHARED_CPID, segment->cpid);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_signed(row, SHARED_LPID, segment->lpid);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the command of the creator, asking the kernel only when the column is shown. */
	shown = lstable_column_shown(context->table, SHARED_COMMAND);
	command[0] = '\0';
	if (shown)
		lookup_command(context, segment->cpid, command, sizeof(command));
	error = lstable_set_text(row, SHARED_COMMAND, command);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the times. */
	error = set_time_cell(context, row, SHARED_CTIME, segment->ctime);
	if (error != 0)
		return error;
	error = set_time_cell(context, row, SHARED_ATTACH, segment->atime);
	if (error != 0)
		return error;
	error = set_time_cell(context, row, SHARED_DETACH, segment->dtime);
	if (error != 0)
		return error;

	/* Succeeded: the segment is listed. */
	return 0;
}

/*
 * Adds a semaphore set to the list.
 */
static int
list_semaphore(
	struct context *context,
	int id,
	const union ipc_description *description)
{
	const struct kern_semid_ds *set;
	struct lstable_row *row;
	int error;

	/* Passes over a set other than the one -i asked for. */
	if (skip_object(context, id))
		return 0;
	context->matched++;
	set = &description->semaphore;

	/* Adds the row. */
	row = lstable_add_row(context->table, NULL);
	if (row == NULL)
		return report_error("cannot add a row", errno);

	/* Sets the cells every facility has. */
	error = set_common_cells(context, row, &set->perm, semaphore_common_columns);
	if (error != 0)
		return error;

	/* Sets the identifier and the number of semaphores. */
	error = lstable_set_number(row, SEMAPHORE_ID, (uint64_t)id);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, SEMAPHORE_NSEMS, set->nsems);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the times. */
	error = set_time_cell(context, row, SEMAPHORE_OTIME, set->otime);
	if (error != 0)
		return error;
	error = set_time_cell(context, row, SEMAPHORE_CTIME, set->ctime);
	if (error != 0)
		return error;

	/* Succeeded: the set is listed. */
	return 0;
}

/*
 * Sets the cells that a row of any System V facility has: the key, the
 * permissions, the owner, and the creator's and owner's user and group.
 *
 * columns: the seven columns in the order key, permissions, owner,
 * creator's user, creator's group, owner's user, owner's group.
 */
static int
set_common_cells(
	struct context *context,
	struct lstable_row *row,
	const struct kern_sysv_perm *perm,
	const size_t *columns)
{
	char text[TEXT_MAX];
	int error;

	/* Sets the key, as the eight hexadecimal digits of its bits. */
	snprintf(text, sizeof(text), "0x%08x", (unsigned int)(uint32_t)perm->key);
	error = lstable_set_text(row, columns[0], text);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the permissions and the owner. */
	error = set_perms_cell(context, row, columns[1], perm->mode & 0777U);
	if (error != 0)
		return error;
	error = set_owner_cell(row, columns[2], perm->uid);
	if (error != 0)
		return error;

	/* Sets the numbers of the creator and of the owner. */
	error = lstable_set_number(row, columns[3], perm->cuid);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, columns[4], perm->cgid);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, columns[5], perm->uid);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, columns[6], perm->gid);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Succeeded: the common cells are set. */
	return 0;
}

/*
 * Fills the table with the POSIX objects of /dev/shm: the shared memory
 * objects or the named semaphores, as the mode says.
 */
static int
fill_posix(
	struct context *context)
{
	struct lsipc_posix_object *objects;
	struct lstable_row *row;
	unsigned int wanted;
	size_t count;
	size_t index;
	int error;

	/* Lists the directory; a system without it shows nothing. */
	error = lsipc_posix_scan(POSIX_DIRECTORY, &objects, &count);
	if (error == ENOENT)
		return 0;
	if (error != 0) {
		fprintf(stderr, "lsipc: %s: %s\n", POSIX_DIRECTORY, strerror(error));
		return 1;
	}

	/* Chooses the kind of object this mode shows. */
	wanted = LSIPC_POSIX_SEM;
	if (context->options->mode == MODE_POSIX_SHMEMS)
		wanted = LSIPC_POSIX_SHM;

	/* Adds a row for each object of the kind, in the order of the scan. */
	for (index = 0;
	     index < count;
	     index++) {
		if (objects[index].kind != wanted)
			continue;

		/* Adds the row. */
		row = lstable_add_row(context->table, NULL);
		if (row == NULL) {
			free(objects);
			return report_error("cannot add a row", errno);
		}

		/* Sets the cells of the kind of object. */
		if (wanted == LSIPC_POSIX_SHM)
			error = set_posix_shared_cells(context, row, &objects[index]);
		else
			error = set_posix_semaphore_cells(context, row, &objects[index]);
		if (error != 0) {
			free(objects);
			return error;
		}
	}

	/* Frees the list of the scan. */
	free(objects);

	/* Succeeded: the objects are listed. */
	return 0;
}

/*
 * Sets the cells of a row of the list of POSIX shared memory objects.
 */
static int
set_posix_shared_cells(
	const struct context *context,
	struct lstable_row *row,
	const struct lsipc_posix_object *object)
{
	int error;

	/* Sets the name. */
	error = lstable_set_text(row, POSIX_SHARED_NAME, object->name);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the owner and the permissions. */
	error = set_owner_cell(row, POSIX_SHARED_OWNER, object->uid);
	if (error != 0)
		return error;
	error = set_perms_cell(context, row, POSIX_SHARED_PERMS, object->mode);
	if (error != 0)
		return error;

	/* Sets the size and the time of the last change. */
	error = lstable_set_size(row, POSIX_SHARED_SIZE, object->size);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = set_time_cell(context, row, POSIX_SHARED_MTIME, object->mtime);
	if (error != 0)
		return error;

	/* Sets the numbers of the owner. */
	error = lstable_set_number(row, POSIX_SHARED_UID, object->uid);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, POSIX_SHARED_GID, object->gid);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Succeeded: the cells are set. */
	return 0;
}

/*
 * Sets the cells of a row of the list of POSIX named semaphores.
 */
static int
set_posix_semaphore_cells(
	const struct context *context,
	struct lstable_row *row,
	const struct lsipc_posix_object *object)
{
	int error;

	/* Sets the name. */
	error = lstable_set_text(row, POSIX_SEM_NAME, object->name);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the owner and the permissions. */
	error = set_owner_cell(row, POSIX_SEM_OWNER, object->uid);
	if (error != 0)
		return error;
	error = set_perms_cell(context, row, POSIX_SEM_PERMS, object->mode);
	if (error != 0)
		return error;

	/* Sets the time of the last change. */
	error = set_time_cell(context, row, POSIX_SEM_MTIME, object->mtime);
	if (error != 0)
		return error;

	/* Sets the numbers of the owner. */
	error = lstable_set_number(row, POSIX_SEM_UID, object->uid);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, POSIX_SEM_GID, object->gid);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Succeeded: the cells are set. */
	return 0;
}

/*
 * Fills the table with the POSIX message queues, in the order of their names.
 */
static int
fill_posix_mqueues(
	struct context *context)
{
	struct system_mqueue_info *queues;
	struct lstable_row *row;
	size_t count;
	size_t index;
	int error;

	/* Reads the queues the kernel names. */
	error = lsipc_mqueue_read(&queues, &count);
	if (error == ENOTTY) {
		fprintf(stderr, "lsipc: this kernel does not list the POSIX message queues\n");
		return 1;
	}

	/* Reports any other failure of the reading. */
	if (error != 0)
		return report_error("/dev/system", error);

	/* Adds a row for each queue. */
	for (index = 0;
	     index < count;
	     index++) {
		row = lstable_add_row(context->table, NULL);
		if (row == NULL) {
			error = errno;
			free(queues);
			return report_error("cannot add a row", error);
		}

		/* Sets the cells of the queue. */
		error = set_posix_mqueue_cells(context, row, &queues[index]);
		if (error != 0) {
			free(queues);
			return error;
		}
	}

	/* Frees the list of the reading. */
	free(queues);

	/* Succeeded: the queues are listed. */
	return 0;
}

/*
 * Sets the cells of a row of the list of POSIX message queues.
 */
static int
set_posix_mqueue_cells(
	const struct context *context,
	struct lstable_row *row,
	const struct system_mqueue_info *queue)
{
	int error;

	/* Sets the name. */
	error = lstable_set_text(row, LSIPC_MQUEUE_NAME, queue->name);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the owner and the permissions. */
	error = set_owner_cell(row, LSIPC_MQUEUE_OWNER, queue->uid);
	if (error != 0)
		return error;
	error = set_perms_cell(context, row, LSIPC_MQUEUE_PERMS, queue->mode);
	if (error != 0)
		return error;

	/* Sets what the queue holds now. */
	error = lstable_set_size(row, LSIPC_MQUEUE_USEDBYTES, queue->used_bytes);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, LSIPC_MQUEUE_MSGS, queue->messages);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the shape the queue was created with. */
	error = lstable_set_number(row, LSIPC_MQUEUE_MAXMSG, (uint64_t)queue->maximum_messages);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_size(row, LSIPC_MQUEUE_MSGSIZE, (uint64_t)queue->message_size);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Sets the numbers of the owner. */
	error = lstable_set_number(row, LSIPC_MQUEUE_UID, queue->uid);
	if (error != 0)
		return report_error("cannot set a cell", error);
	error = lstable_set_number(row, LSIPC_MQUEUE_GID, queue->gid);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Succeeded: the cells are set. */
	return 0;
}

/*
 * Sets an owner cell to the name of the user, or the number when no user has it.
 */
static int
set_owner_cell(
	struct lstable_row *row,
	size_t column,
	uint32_t uid)
{
	struct passwd *entry;
	char text[TEXT_MAX];
	int error;

	/* Looks the user up. */
	entry = getpwuid((uid_t)uid);
	if (entry != NULL && entry->pw_name != NULL)
		snprintf(text, sizeof(text), "%s", entry->pw_name);
	else
		snprintf(text, sizeof(text), "%u", (unsigned int)uid);

	/* Sets the cell. */
	error = lstable_set_text(row, column, text);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Succeeded: the owner is set. */
	return 0;
}

/*
 * Sets a permissions cell: nine letters like "rw-r--r--", or the octal number with --numeric-perms.
 */
static int
set_perms_cell(
	const struct context *context,
	struct lstable_row *row,
	size_t column,
	unsigned int mode)
{
	static const char letters[] = "rwxrwxrwx";
	char text[TEXT_MAX];
	unsigned int bit;
	int error;

	/* Writes the permissions in octal when asked. */
	if (context->options->numeric_perms) {
		snprintf(text, sizeof(text), "%o", mode & 0777U);
	} else {
		/* Writes one letter for each of the nine bits, or '-' for a bit that is clear. */
		for (bit = 0;
		     bit < 9U;
		     bit++) {
			text[bit] = '-';
			if ((mode & (0400U >> bit)) != 0)
				text[bit] = letters[bit];
		}
		text[9] = '\0';
	}

	/* Sets the cell. */
	error = lstable_set_text(row, column, text);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Succeeded: the permissions are set. */
	return 0;
}

/*
 * Sets a time cell to the time in the form chosen, or "-" for a time that never happened.
 */
static int
set_time_cell(
	const struct context *context,
	struct lstable_row *row,
	size_t column,
	int64_t seconds)
{
	char text[TEXT_MAX];
	int error;

	/* Writes the time. */
	format_time(context, seconds, text, sizeof(text));

	/* Sets the cell. */
	error = lstable_set_text(row, column, text);
	if (error != 0)
		return report_error("cannot set a cell", error);

	/* Succeeded: the time is set. */
	return 0;
}

/*
 * Writes a time as --time-format asks; 0 is "-".
 *
 * short: the hour and minute for today, the month and day for this year,
 * the year for any other.  full: "Tue Dec  8 09:30:00 2026".  iso:
 * "2026-12-08T09:30:00+0900".
 */
static void
format_time(
	const struct context *context,
	int64_t seconds,
	char *text,
	size_t size)
{
	struct tm *local;
	struct tm when;
	time_t value;
	const char *pattern;
	size_t length;

	/* A time of 0 never happened. */
	if (seconds == 0) {
		snprintf(text, size, "-");
		return;
	}

	/* Breaks the time into the local date and clock. */
	value = (time_t)seconds;
	local = localtime(&value);
	if (local == NULL) {
		snprintf(text, size, "%lld", (long long)seconds);
		return;
	}
	when = *local;

	/* Chooses the pattern of the form. */
	if (context->options->time_format == TIME_FULL) {
		pattern = "%a %b %e %H:%M:%S %Y";
	} else if (context->options->time_format == TIME_ISO) {
		pattern = "%Y-%m-%dT%H:%M:%S%z";
	} else if (when.tm_year == context->today.tm_year &&
		   when.tm_mon == context->today.tm_mon &&
		   when.tm_mday == context->today.tm_mday) {
		/* Today: the clock is enough. */
		pattern = "%H:%M";
	} else if (when.tm_year == context->today.tm_year) {
		/* This year: the month and the day. */
		pattern = "%b%d";
	} else {
		/* Another year: the year. */
		pattern = "%Y";
	}

	/* Writes the time; a text that does not fit is left empty. */
	length = strftime(text, size, pattern, &when);
	if (length == 0)
		text[0] = '\0';
}

/*
 * Writes the command of a process, or an empty text when it cannot be known.
 *
 * The kernel answers with the first process after the process ID it is
 * given, so the ID before the one wanted is asked for; any other process
 * in the answer means that the process is gone.  /dev/system is opened the
 * first time and kept for the rest of the run.
 */
static void
lookup_command(
	struct context *context,
	int32_t pid,
	char *text,
	size_t size)
{
	struct process_info info;
	int status;

	/* Starts with no command. */
	text[0] = '\0';

	/* Knows nothing of a process that has no valid ID. */
	if (pid < 1)
		return;

	/* Opens /dev/system once. */
	if (context->system_descriptor < 0 && !context->system_tried) {
		context->system_tried = 1;
		context->system_descriptor = open("/dev/system", O_RDONLY);
	}
	if (context->system_descriptor < 0)
		return;

	/* Asks for the process after the one before the wanted one. */
	memset(&info, 0, sizeof(info));
	info.pid = pid - 1;
	status = ioctl(context->system_descriptor, KERN_SYSTEM_GET_PROCESS, &info);
	if (status != 0)
		return;

	/* Refuses an answer of another version or size. */
	if (info.version != KERN_SYSTEM_PROCESS_INFO_VERSION || info.struct_size != sizeof(info))
		return;

	/* Refuses the answer for another process: the wanted one is gone. */
	if (info.pid != pid)
		return;

	/* Keeps the command, cut to fit. */
	info.command[sizeof(info.command) - 1U] = '\0';
	snprintf(text, size, "%s", info.command);
}

/*
 * Writes an error to stderr; returns 1, the value the callers pass up.
 */
static int
report_error(
	const char *what,
	int error)
{
	/* Writes what failed and why. */
	fprintf(stderr, "lsipc: %s: %s\n", what, strerror(error));

	/* Reports the failure to the caller. */
	return 1;
}

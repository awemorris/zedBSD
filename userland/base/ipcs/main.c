/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD ipcs userland command.
 *
 * The report is made from the kernel's System V tables: each table is
 * walked slot by slot and one line is written for each object found.
 */

#include <assert.h>
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc-slot.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/common/command.h"
#include "format.h"

/* The most columns a report line has: the common ones and every optional one. */
#define MAX_COLUMNS	20

/* The size of the text of one cell, large enough for any value written to it. */
#define CELL_SIZE	32

/*
 * The columns the user asked for with -b -c -o -p -t (and -a for all five).
 *
 * Each field is nonzero when the columns of that option are written.
 */
struct report_options {
	int creator;
	int bytes;
	int outstanding;
	int pid;
	int time;
};

/*
 * One facility of the three the report covers.
 *
 * It names the table the kernel walks, the letter written in the T
 * column, and the words the report prints for it.
 */
struct facility {
	int slot_facility;
	char kind;
	const char *title;
	const char *name;
};

/*
 * One column of a report line: its heading, its width and the text of
 * the current line.  A negative width left-justifies the text.
 */
struct column {
	const char *title;
	int width;
	char text[CELL_SIZE];
};

/*
 * One report line, built column by column.
 *
 * The same builder makes the heading line and each object's line, so the
 * two always have the same columns in the same order.
 */
struct row {
	struct column cell[MAX_COLUMNS];
	int count;
};

/*
 * The kernel's description of one object, whichever facility it is from.
 */
union kernel_description {
	struct kern_msqid_ds message;
	struct kern_shmid_ds shared_memory;
	struct kern_semid_ds semaphore;
};

/*
 * The facilities in the order the report lists them.
 */
static const struct facility facilities[] = {
	{ IPC_SLOT_MSG, 'q', "Message Queues", "Message Queue" },
	{ IPC_SLOT_SHM, 'm', "Shared Memory", "Shared Memory" },
	{ IPC_SLOT_SEM, 's', "Semaphores", "Semaphore" }
};

static void usage(void);
static int write_banner(void);
static int report_facility(const struct report_options *options, const struct facility *facility);
static void build_row(const struct report_options *options, const struct facility *facility, int id, const union kernel_description *description, struct row *row);
static void build_message(const struct report_options *options, const struct facility *facility, int id, const struct kern_msqid_ds *description, struct row *row);
static void build_shared_memory(const struct report_options *options, const struct facility *facility, int id, const struct kern_shmid_ds *description, struct row *row);
static void build_semaphore(const struct report_options *options, const struct facility *facility, int id, const struct kern_semid_ds *description, struct row *row);
static void add_common(struct row *row, const struct facility *facility, int id, const struct kern_sysv_perm *perm, const char *mode_text);
static void add_creator(const struct report_options *options, struct row *row, const struct kern_sysv_perm *perm);
static void add_name(struct row *row, const char *title, uint32_t number, int is_user);
static void add_key(struct row *row, int32_t key);
static void add_time(struct row *row, const char *title, int64_t seconds);
static void add_text(struct row *row, const char *title, int width, const char *text);
static void add_signed(struct row *row, const char *title, int width, long long value);
static void add_unsigned(struct row *row, const char *title, int width, unsigned long long value);
static struct column *next_cell(struct row *row, const char *title, int width);
static void write_row(const struct row *row, int heading);

/*
 * Runs the ipcs command.
 */
int
main(
	int argc,
	char **argv)
{
	struct report_options options;
	int messages;
	int shared_memory;
	int semaphores;
	int option;
	int failed;
	int status;

	/* Starts with no facility chosen and no optional column asked for. */
	messages = 0;
	shared_memory = 0;
	semaphores = 0;
	memset(&options, 0, sizeof(options));

	/* Reads each command-line option. */
	for (option = getopt(argc, argv, "qmsabcopt");
	     option != -1;
	     option = getopt(argc, argv, "qmsabcopt")) {
		/* Records what the option asks for. */
		switch (option) {
		case 'q':
			messages = 1;
			break;
		case 'm':
			shared_memory = 1;
			break;
		case 's':
			semaphores = 1;
			break;
		case 'a':
			options.creator = 1;
			options.bytes = 1;
			options.outstanding = 1;
			options.pid = 1;
			options.time = 1;
			break;
		case 'b':
			options.bytes = 1;
			break;
		case 'c':
			options.creator = 1;
			break;
		case 'o':
			options.outstanding = 1;
			break;
		case 'p':
			options.pid = 1;
			break;
		case 't':
			options.time = 1;
			break;
		default:
			usage();

			/* Reports a wrong option. */
			return 1;
		}
	}

	/* Refuses an operand, which the command does not take. */
	if (optind != argc) {
		usage();
		return 1;
	}

	/* Reports every facility when none was chosen. */
	if (!messages && !shared_memory && !semaphores) {
		messages = 1;
		shared_memory = 1;
		semaphores = 1;
	}

	/* Writes the line that says where and when the report was taken. */
	failed = 0;
	status = write_banner();
	if (status != 0)
		failed = 1;

	/* Reports the message queues when they were chosen. */
	if (messages) {
		status = report_facility(&options, &facilities[0]);
		if (status != 0)
			failed = 1;
	}

	/* Reports the shared memory segments when they were chosen. */
	if (shared_memory) {
		status = report_facility(&options, &facilities[1]);
		if (status != 0)
			failed = 1;
	}

	/* Reports the semaphore sets when they were chosen. */
	if (semaphores) {
		status = report_facility(&options, &facilities[2]);
		if (status != 0)
			failed = 1;
	}

	/* Writes out standard output, reporting a write failure. */
	failed = command_finish_output(failed);
	if (failed != 0)
		return failed;

	/* Succeeded: every chosen table was written. */
	return 0;
}

/* Writes the usage message. */
static void
usage(
	void)
{
	fprintf(stderr, "usage: ipcs [-qms] [-a | -bcopt]\n");
}

/*
 * Writes the first line of the report: the source of the information
 * (the kernel) and the time of the report in the form date writes it in
 * the POSIX locale.
 */
static int
write_banner(
	void)
{
	char text[64];
	time_t now;
	struct tm broken_down;
	struct tm *converted;
	size_t length;

	/* Takes the time of the report. */
	now = time(NULL);
	converted = localtime_r(&now, &broken_down);
	if (converted == NULL) {
		fprintf(stderr, "ipcs: cannot convert the time\n");
		return -1;
	}

	/* Writes the time the way date does in the POSIX locale. */
	length = strftime(text, sizeof(text), "%a %b %e %H:%M:%S %Z %Y",
			  &broken_down);
	if (length == 0) {
		fprintf(stderr, "ipcs: cannot format the time\n");
		return -1;
	}

	/* Writes the line. */
	printf("IPC status from kernel as of %s\n", text);

	/* Succeeded: the line is written. */
	return 0;
}

/*
 * Writes the report of one facility.
 *
 * An absent facility is one line saying so.  A present facility with no
 * object still has its heading, so the reader sees that none exists.  An
 * empty slot and a slot the user may not read are left out; any other
 * failure is reported and makes the result nonzero.
 */
static int
report_facility(
	const struct report_options *options,
	const struct facility *facility)
{
	union kernel_description description;
	struct row row;
	int slot_count;
	int slot;
	int id;
	int error;
	int failed;

	/* Asks how many slots the facility's table has. */
	slot_count = __ipc_slot_count(facility->slot_facility);
	if (slot_count < 0) {
		error = errno;

		/* Says that the system has no such facility. */
		if (error == ENOSYS) {
			printf("%s facility not in system.\n", facility->name);
			return 0;
		}

		/* Reports a table that could not be asked about. */
		fprintf(stderr, "ipcs: %s: %s\n", facility->name,
			strerror(error));
		return 1;
	}

	/* Writes the title and the column headings. */
	memset(&description, 0, sizeof(description));
	memset(&row, 0, sizeof(row));
	build_row(options, facility, 0, &description, &row);
	printf("%s:\n", facility->title);
	write_row(&row, 1);

	/* Writes one line for each object found in the table. */
	failed = 0;
	for (slot = 0;
	     slot < slot_count;
	     slot++) {
		/* Reads the object in the slot. */
		memset(&description, 0, sizeof(description));
		id = __ipc_stat_slot(facility->slot_facility, slot,
				     &description);
		if (id < 0) {
			error = errno;

			/* An empty slot and an unreadable object are not listed. */
			if (error == EINVAL || error == EACCES)
				continue;

			/* Reports a slot that could not be read. */
			fprintf(stderr, "ipcs: %s: %s\n", facility->name,
				strerror(error));
			failed = 1;
			continue;
		}

		/* Writes the line of the object. */
		memset(&row, 0, sizeof(row));
		build_row(options, facility, id, &description, &row);
		write_row(&row, 0);
	}

	/* Reports whether every slot could be read. */
	return failed;
}

/* Builds the line of one object, or the heading line when the description is zero. */
static void
build_row(
	const struct report_options *options,
	const struct facility *facility,
	int id,
	const union kernel_description *description,
	struct row *row)
{
	/* Chooses the builder of the facility the object belongs to. */
	switch (facility->kind) {
	case 'q':
		build_message(options, facility, id, &description->message,
			      row);
		break;
	case 'm':
		build_shared_memory(options, facility, id,
				    &description->shared_memory, row);
		break;
	default:
		build_semaphore(options, facility, id,
				&description->semaphore, row);
		break;
	}
}

/* Builds the columns of a message queue. */
static void
build_message(
	const struct report_options *options,
	const struct facility *facility,
	int id,
	const struct kern_msqid_ds *description,
	struct row *row)
{
	char mode_text[IPCS_MODE_SIZE];

	/* Writes the columns every facility has. */
	ipcs_format_mode(mode_text, facility->kind, description->perm.mode,
			 description->send_waiters,
			 description->receive_waiters);
	add_common(row, facility, id, &description->perm, mode_text);

	/* Writes the creator when it was asked for. */
	add_creator(options, row, &description->perm);

	/* Writes the bytes and messages now in the queue when asked for. */
	if (options->outstanding) {
		add_unsigned(row, "CBYTES", 8, description->cbytes);
		add_unsigned(row, "QNUM", 6, description->qnum);
	}

	/* Writes the size limit of the queue when asked for. */
	if (options->bytes)
		add_unsigned(row, "QBYTES", 8, description->qbytes);

	/* Writes the last sender and receiver when asked for. */
	if (options->pid) {
		add_signed(row, "LSPID", 6, description->lspid);
		add_signed(row, "LRPID", 6, description->lrpid);
	}

	/* Writes the times of the last send, receive and change when asked for. */
	if (options->time) {
		add_time(row, "STIME", description->stime);
		add_time(row, "RTIME", description->rtime);
		add_time(row, "CTIME", description->ctime);
	}
}

/* Builds the columns of a shared memory segment. */
static void
build_shared_memory(
	const struct report_options *options,
	const struct facility *facility,
	int id,
	const struct kern_shmid_ds *description,
	struct row *row)
{
	char mode_text[IPCS_MODE_SIZE];

	/* Writes the columns every facility has. */
	ipcs_format_mode(mode_text, facility->kind, description->perm.mode, 0U,
			 0U);
	add_common(row, facility, id, &description->perm, mode_text);

	/* Writes the creator when it was asked for. */
	add_creator(options, row, &description->perm);

	/* Writes the number of attaches when asked for. */
	if (options->outstanding)
		add_unsigned(row, "NATTCH", 6, description->nattch);

	/* Writes the size of the segment when asked for. */
	if (options->bytes)
		add_unsigned(row, "SEGSZ", 10, description->segsz);

	/* Writes the creator and last operator processes when asked for. */
	if (options->pid) {
		add_signed(row, "CPID", 6, description->cpid);
		add_signed(row, "LPID", 6, description->lpid);
	}

	/* Writes the times of the last attach, detach and change when asked for. */
	if (options->time) {
		add_time(row, "ATIME", description->atime);
		add_time(row, "DTIME", description->dtime);
		add_time(row, "CTIME", description->ctime);
	}
}

/* Builds the columns of a semaphore set. */
static void
build_semaphore(
	const struct report_options *options,
	const struct facility *facility,
	int id,
	const struct kern_semid_ds *description,
	struct row *row)
{
	char mode_text[IPCS_MODE_SIZE];

	/* Writes the columns every facility has. */
	ipcs_format_mode(mode_text, facility->kind, description->perm.mode, 0U,
			 0U);
	add_common(row, facility, id, &description->perm, mode_text);

	/* Writes the creator when it was asked for. */
	add_creator(options, row, &description->perm);

	/* Writes the number of semaphores in the set when asked for. */
	if (options->bytes)
		add_unsigned(row, "NSEMS", 6, description->nsems);

	/* Writes the times of the last operation and change when asked for. */
	if (options->time) {
		add_time(row, "OTIME", description->otime);
		add_time(row, "CTIME", description->ctime);
	}
}

/* Adds the type, identifier, key, mode, owner and group columns. */
static void
add_common(
	struct row *row,
	const struct facility *facility,
	int id,
	const struct kern_sysv_perm *perm,
	const char *mode_text)
{
	char kind_text[2];

	/* Adds the one-letter type of the facility. */
	kind_text[0] = facility->kind;
	kind_text[1] = '\0';
	add_text(row, "T", 1, kind_text);

	/* Adds the identifier. */
	add_signed(row, "ID", 6, id);

	/* Adds the key. */
	add_key(row, perm->key);

	/* Adds the mode text. */
	add_text(row, "MODE", 12, mode_text);

	/* Adds the owner and the group of the object. */
	add_name(row, "OWNER", perm->uid, 1);
	add_name(row, "GROUP", perm->gid, 0);
}

/* Adds the creator's user and group columns when they were asked for. */
static void
add_creator(
	const struct report_options *options,
	struct row *row,
	const struct kern_sysv_perm *perm)
{
	/* Leaves the columns out unless -c or -a asked for them. */
	if (!options->creator)
		return;

	/* Adds the user and group that created the object. */
	add_name(row, "CREATOR", perm->cuid, 1);
	add_name(row, "CGROUP", perm->cgid, 0);
}

/*
 * Adds a user or group column: the name from the database when the
 * number has one, and the number itself when it has not.
 */
static void
add_name(
	struct row *row,
	const char *title,
	uint32_t number,
	int is_user)
{
	struct passwd *user;
	struct group *group;
	char numeric[CELL_SIZE];

	/* Looks the number up in the user or the group database. */
	if (is_user) {
		user = getpwuid((uid_t)number);
		if (user != NULL) {
			add_text(row, title, -8, user->pw_name);
			return;
		}
	} else {
		group = getgrgid((gid_t)number);
		if (group != NULL) {
			add_text(row, title, -8, group->gr_name);
			return;
		}
	}

	/* Writes the number for a user or group the database does not know. */
	snprintf(numeric, sizeof(numeric), "%d", (int)number);
	add_text(row, title, -8, numeric);
}

/* Adds the key column, written in hexadecimal with a 0x prefix. */
static void
add_key(
	struct row *row,
	int32_t key)
{
	char text[CELL_SIZE];

	/* Writes the key. */
	snprintf(text, sizeof(text), "0x%x", (unsigned)key);
	add_text(row, "KEY", 10, text);
}

/* Adds a time column. */
static void
add_time(
	struct row *row,
	const char *title,
	int64_t seconds)
{
	char text[CELL_SIZE];

	/* Writes the time of day, or the text for an operation never done. */
	ipcs_format_time(text, sizeof(text), seconds);
	add_text(row, title, 9, text);
}

/* Adds a column whose text is given. */
static void
add_text(
	struct row *row,
	const char *title,
	int width,
	const char *text)
{
	struct column *cell;

	/* Takes the next column of the line. */
	cell = next_cell(row, title, width);

	/* Copies the text, cut to the room the cell has. */
	snprintf(cell->text, sizeof(cell->text), "%s", text);
}

/* Adds a column holding a signed number. */
static void
add_signed(
	struct row *row,
	const char *title,
	int width,
	long long value)
{
	struct column *cell;

	/* Takes the next column of the line. */
	cell = next_cell(row, title, width);

	/* Writes the number. */
	snprintf(cell->text, sizeof(cell->text), "%lld", value);
}

/* Adds a column holding an unsigned number. */
static void
add_unsigned(
	struct row *row,
	const char *title,
	int width,
	unsigned long long value)
{
	struct column *cell;

	/* Takes the next column of the line. */
	cell = next_cell(row, title, width);

	/* Writes the number. */
	snprintf(cell->text, sizeof(cell->text), "%llu", value);
}

/* Takes the next free column of a line and gives it its heading and width. */
static struct column *
next_cell(
	struct row *row,
	const char *title,
	int width)
{
	struct column *cell;

	assert(row->count < MAX_COLUMNS);

	/* Takes the column and fills in what is the same on every line. */
	cell = &row->cell[row->count];
	row->count++;
	cell->title = title;
	cell->width = width;

	/* Succeeded: the column is ready to take its text. */
	return cell;
}

/*
 * Writes a line, one space between the columns.  The headings are written
 * for a heading line and the text of each column for an object's line.
 */
static void
write_row(
	const struct row *row,
	int heading)
{
	int index;
	int width;
	const char *text;

	/* Writes each column of the line in order. */
	for (index = 0;
	     index < row->count;
	     index++) {
		/* Separates the column from the one before it. */
		if (index > 0)
			putchar(' ');

		/* Chooses the heading or the text of the column. */
		text = row->cell[index].text;
		if (heading)
			text = row->cell[index].title;

		/* Leaves no blanks after the last column. */
		width = row->cell[index].width;
		if (index == row->count - 1 && width < 0)
			width = 0;

		/* Writes the column justified in its width. */
		printf("%*s", width, text);
	}

	/* Ends the line. */
	putchar('\n');
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPU card's list of processes: the CPU time each used between two
 * samples, the rows of the busiest, and ending one.  A press of End asks
 * again (End?) for three seconds, a second press sends SIGTERM, and a
 * process still there five seconds later offers Force, which asks the same
 * way and sends SIGKILL.  Before a signal is sent the process is read again:
 * one whose ID another process took gets nothing.
 */

#include "processes.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long End? and Force? wait for the second press, and how long a signalled process may stay before Force. */
#define PROCESSES_ASK_MS	3000U
#define PROCESSES_FORCE_MS	5000U

/* The smallest share of one CPU, in percent, a process is listed for. */
#define PROCESSES_SHARE_MIN	0.5

/* The programs of the desktop that are never offered to be ended. */
static const char *const processes_kept[] = { "wayland", "sessiond" };

static int processes_compare_pid(const void *left, const void *right);
static int processes_compare_use(const void *left, const void *right);
static int processes_read(struct sm_processes *list);
static const struct sm_process *processes_find(const struct sm_process *processes, unsigned count, int pid);
static int processes_same(const struct sm_process *process, uint64_t started, uint64_t cpu_us);
static void processes_ends_check(struct sm_processes *list);
static void processes_rows_make(struct sm_processes *list, uint64_t elapsed_us);
static void processes_row_fill(struct sm_processes *list, struct sm_process_row *row, const struct sm_process *process, uint64_t used_us, uint64_t elapsed_us);
static void processes_row_place(struct sm_processes *list);
static struct sm_process_end *processes_end_find(struct sm_processes *list, int pid, uint64_t started);
static struct sm_process_end *processes_end_new(struct sm_processes *list);
static void processes_ask_drop(struct sm_processes *list);
static void processes_states(struct sm_processes *list);
static void processes_signal(struct sm_processes *list, struct sm_process_end *end, int number, uint64_t now_ms);
static void processes_note(struct sm_processes *list, int failed, const char *format, const char *name);
static void processes_name(char *out, size_t size, const char *command);

/*
 * Sets the list up for the person's user ID and the monitor's own process
 * ID, which is never offered to be ended.
 */
void
sm_processes_init(
	struct sm_processes *list,
	uint32_t uid,
	int self)
{
	/* Nothing read yet, no handle open. */
	memset(list, 0, sizeof(*list));
	list->descriptor = -1;
	list->uid = uid;
	list->self = self;
}

/*
 * Releases the samples' arrays.
 */
void
sm_processes_release(
	struct sm_processes *list)
{
	/* The two arrays. */
	free(list->current);
	list->current = NULL;
	free(list->previous);
	list->previous = NULL;
	list->current_count = 0U;
	list->previous_count = 0U;
	list->have_previous = 0;
}

/*
 * Starts measuring afresh, as the card comes forward: the last samples are
 * too old to compare with, and a question not answered is over.
 */
void
sm_processes_restart(
	struct sm_processes *list)
{
	/* No rows until two new samples make them. */
	list->have_previous = 0;
	list->measured = 0;
	list->row_count = 0U;
	list->button_count = 0U;
	list->pressed = 0;
	processes_ask_drop(list);
}

/*
 * Takes a sample of every process at a time and makes the rows from what
 * each used since the sample before.
 *
 * Returns 0, or an errno value when the processes cannot be read.
 */
int
sm_processes_sample(
	struct sm_processes *list,
	uint64_t now_us)
{
	struct sm_process *swap;
	uint64_t elapsed_us;
	int error;

	/* The arrays, made once and reused. */
	if (list->current == NULL)
		list->current = calloc(SM_PROCESSES_MAX, sizeof(list->current[0]));
	if (list->previous == NULL)
		list->previous = calloc(SM_PROCESSES_MAX, sizeof(list->previous[0]));
	if (list->current == NULL || list->previous == NULL)
		return ENOMEM;

	/* Every process now, in the order of its ID. */
	error = processes_read(list);
	if (error != 0)
		return error;

	/* Those being ended that have gone. */
	processes_ends_check(list);

	/* The rows, when there is a sample before to measure from. */
	elapsed_us = 0U;
	if (list->have_previous && now_us > list->sampled_us)
		elapsed_us = now_us - list->sampled_us;
	list->measured = 0;
	list->row_count = 0U;
	if (elapsed_us != 0U) {
		processes_rows_make(list, elapsed_us);
		list->measured = 1;
	}

	/* This sample is the next one's measure. */
	swap = list->previous;
	list->previous = list->current;
	list->current = swap;
	list->previous_count = list->current_count;
	list->sampled_us = now_us;
	list->have_previous = 1;

	/* Succeeded: the sample is taken. */
	return 0;
}

/*
 * Takes a press of a row's button: the first asks, the second within three
 * seconds sends the signal (SIGTERM, or SIGKILL after Force).
 */
void
sm_processes_press(
	struct sm_processes *list,
	int pid,
	uint64_t started,
	uint64_t now_ms)
{
	struct sm_process_end *end;
	struct sm_process_row *row;
	unsigned index;

	/* The row pressed, which may be gone from the list since it was drawn. */
	row = NULL;
	for (index = 0U; index < list->row_count; index++) {
		if (list->rows[index].pid == pid && list->rows[index].started == started) {
			row = &list->rows[index];
			break;
		}
	}

	/* Only a process the person may end. */
	if (row == NULL || !row->endable)
		return;

	/* The first press: a question, which takes the place of any other question. */
	end = processes_end_find(list, pid, started);
	if (end == NULL) {
		processes_ask_drop(list);
		end = processes_end_new(list);
		if (end == NULL)
			return;
		end->used = 1;
		end->pid = pid;
		end->started = started;
		end->cpu_us = row->cpu_us;
		end->time_ms = now_ms;
		end->state = SM_END_ASK;
		end->row = index;
		(void)snprintf(end->name, sizeof(end->name), "%s", row->name);
		processes_states(list);
		return;
	}

	/* The second press within the time, or the press of Force or Force?. */
	switch (end->state) {
	case SM_END_ASK:
		if (now_ms < end->time_ms + PROCESSES_ASK_MS)
			processes_signal(list, end, SIGTERM, now_ms);
		break;
	case SM_END_FORCE:
		processes_ask_drop(list);
		end->state = SM_END_ASK_FORCE;
		end->time_ms = now_ms;
		end->row = index;
		break;
	case SM_END_ASK_FORCE:
		if (now_ms < end->time_ms + PROCESSES_ASK_MS)
			processes_signal(list, end, SIGKILL, now_ms);
		break;
	default:
		break;
	}

	/* The rows say where each has got to. */
	processes_states(list);
}

/*
 * Keeps the time of the questions and the signalled processes: a question
 * not answered in three seconds is over, and a process still there five
 * seconds after its signal offers Force.
 *
 * Returns 1 when a row changed.
 */
int
sm_processes_tick(
	struct sm_processes *list,
	uint64_t now_ms)
{
	struct sm_process_end *end;
	unsigned index;
	int changed;

	/* Each process being ended. */
	changed = 0;
	for (index = 0U; index < SM_PROCESS_ENDS; index++) {
		end = &list->ends[index];
		if (!end->used)
			continue;

		/* Its time in the state it is in. */
		if (end->state == SM_END_ASK && now_ms >= end->time_ms + PROCESSES_ASK_MS) {
			end->used = 0;
			changed = 1;
		} else if (end->state == SM_END_ASK_FORCE && now_ms >= end->time_ms + PROCESSES_ASK_MS) {
			end->state = SM_END_FORCE;
			changed = 1;
		} else if (end->state == SM_END_SENT && now_ms >= end->time_ms + PROCESSES_FORCE_MS) {
			end->state = SM_END_FORCE;
			changed = 1;
		}
	}

	/* The rows follow. */
	if (changed)
		processes_states(list);
	return changed;
}

/*
 * Gives the oldest line waiting for Events; returns 1 when there was one.
 */
int
sm_processes_take_note(
	struct sm_processes *list,
	struct sm_process_note *note)
{
	/* None waiting. */
	if (list->note_count == 0U)
		return 0;

	/* The oldest, and the rest move up. */
	*note = list->notes[0];
	list->note_count--;
	memmove(&list->notes[0], &list->notes[1], (size_t)list->note_count * sizeof(list->notes[0]));

	/* Succeeded: a line was given. */
	return 1;
}

/* Orders two processes by their ID. */
static int
processes_compare_pid(
	const void *left,
	const void *right)
{
	const struct sm_process *first;
	const struct sm_process *second;

	/* By the ID alone, which no two share. */
	first = left;
	second = right;
	if (first->pid < second->pid)
		return -1;
	if (first->pid > second->pid)
		return 1;

	/* The same process. */
	return 0;
}

/* Orders two rows by the CPU time they used, the most first, and then by their ID. */
static int
processes_compare_use(
	const void *left,
	const void *right)
{
	const struct sm_process_row *first;
	const struct sm_process_row *second;

	/* The most used first. */
	first = left;
	second = right;
	if (first->used_us > second->used_us)
		return -1;
	if (first->used_us < second->used_us)
		return 1;

	/* The same use: the smaller ID first. */
	if (first->pid < second->pid)
		return -1;
	if (first->pid > second->pid)
		return 1;

	/* The same process. */
	return 0;
}

/* Reads every process into the current sample, sorted by ID; 0 or an errno value. */
static int
processes_read(
	struct sm_processes *list)
{
	struct sm_process process;
	int error;
	unsigned count;

	/* A pass over the system's processes. */
	error = sm_processes_begin(list);
	if (error != 0)
		return error;

	/* Each one, up to the most a sample takes. */
	count = 0U;
	for (;;) {
		error = sm_processes_next(list, &process);
		if (error != 0)
			break;

		/* Past the most, they are not looked at, which is said once. */
		if (count >= SM_PROCESSES_MAX) {
			if (!list->truncated_said)
				printf("ZMON PROC truncated at=%u\n", SM_PROCESSES_MAX);
			list->truncated_said = 1;
			error = ENOENT;
			break;
		}

		/* Kept in the sample. */
		list->current[count] = process;
		count++;
	}

	/* The pass is over; its end is not a failure. */
	sm_processes_end(list);
	if (error != ENOENT)
		return error;

	/* In the order of their IDs, so that the next sample finds each quickly. */
	qsort(list->current, count, sizeof(list->current[0]), processes_compare_pid);
	list->current_count = count;

	/* Succeeded: the sample is read. */
	return 0;
}

/* Finds a process by ID in a sample sorted by ID, or NULL. */
static const struct sm_process *
processes_find(
	const struct sm_process *processes,
	unsigned count,
	int pid)
{
	struct sm_process key;

	/* A search by halves. */
	key.pid = pid;
	return bsearch(&key, processes, count, sizeof(processes[0]), processes_compare_pid);
}

/* Whether a process read now is the one that had started and had used cpu_us before. */
static int
processes_same(
	const struct sm_process *process,
	uint64_t started,
	uint64_t cpu_us)
{
	/* Another process under the same ID started at another time, or has used less. */
	if (process->started != started)
		return 0;
	if (process->cpu_us < cpu_us)
		return 0;

	/* Succeeded: the same process. */
	return 1;
}

/* Drops the processes being ended that are no longer there, saying the signalled ones ended. */
static void
processes_ends_check(
	struct sm_processes *list)
{
	const struct sm_process *process;
	struct sm_process_end *end;
	unsigned index;
	int same;

	/* A sample cut short cannot say that a process has gone. */
	if (list->current_count >= SM_PROCESSES_MAX)
		return;

	/* Each one being ended, against the new sample. */
	for (index = 0U; index < SM_PROCESS_ENDS; index++) {
		end = &list->ends[index];
		if (!end->used)
			continue;

		/* Still there: it keeps what it has used now. */
		process = processes_find(list->current, list->current_count, end->pid);
		same = 0;
		if (process != NULL)
			same = processes_same(process, end->started, end->cpu_us);
		if (same) {
			end->cpu_us = process->cpu_us;
			continue;
		}

		/* Gone: said when a signal was sent to it. */
		if (end->state != SM_END_ASK)
			processes_note(list, 0, "Ended %s", end->name);
		end->used = 0;
	}
}

/* Makes the rows: the processes being ended, then the busiest, in the order of their use. */
static void
processes_rows_make(
	struct sm_processes *list,
	uint64_t elapsed_us)
{
	const struct sm_process *process;
	const struct sm_process *before;
	struct sm_process_row candidate;
	struct sm_process_end *end;
	uint64_t used_us;
	double share;
	unsigned kept;
	unsigned index;
	unsigned place;
	int same;
	int order;

	/* The processes being ended have their rows whatever they use. */
	kept = 0U;
	for (index = 0U; index < list->current_count && kept < SM_PROCESS_ROWS; index++) {
		process = &list->current[index];
		end = processes_end_find(list, process->pid, process->started);
		if (end == NULL)
			continue;

		/* What it used since the last sample. */
		used_us = 0U;
		before = processes_find(list->previous, list->previous_count, process->pid);
		same = 0;
		if (before != NULL)
			same = processes_same(process, before->started, before->cpu_us);
		if (same)
			used_us = process->cpu_us - before->cpu_us;
		processes_row_fill(list, &list->rows[kept], process, used_us, elapsed_us);
		kept++;
	}

	/* The busiest of the others take the rows left, the least of them giving way to a busier one. */
	list->row_count = kept;
	for (index = 0U; index < list->current_count; index++) {
		process = &list->current[index];
		end = processes_end_find(list, process->pid, process->started);
		if (end != NULL)
			continue;

		/* Only one seen before, the same one, has a use to measure. */
		before = processes_find(list->previous, list->previous_count, process->pid);
		if (before == NULL)
			continue;
		same = processes_same(process, before->started, before->cpu_us);
		if (!same)
			continue;

		/* A share too small to show. */
		used_us = process->cpu_us - before->cpu_us;
		share = 100.0 * (double)used_us / (double)elapsed_us;
		if (share < PROCESSES_SHARE_MIN)
			continue;
		processes_row_fill(list, &candidate, process, used_us, elapsed_us);

		/* A free row, or the place of the least used one that is not being ended. */
		if (list->row_count < SM_PROCESS_ROWS) {
			list->rows[list->row_count] = candidate;
			list->row_count++;
			continue;
		}

		/* The least used of the rows that may give way. */
		place = SM_PROCESS_ROWS;
		for (order = (int)kept; order < (int)list->row_count; order++) {
			if (place == SM_PROCESS_ROWS || processes_compare_use(&list->rows[place], &list->rows[order]) < 0)
				place = (unsigned)order;
		}

		/* It gives way to a busier one. */
		if (place != SM_PROCESS_ROWS && processes_compare_use(&candidate, &list->rows[place]) < 0)
			list->rows[place] = candidate;
	}

	/* In the order of their use, the one asked about kept where it was pressed. */
	qsort(list->rows, list->row_count, sizeof(list->rows[0]), processes_compare_use);
	processes_row_place(list);
	processes_states(list);

	/* The log's line. */
	if (list->row_count != 0U)
		printf("ZMON PROC count=%u top=%s pid=%d cpu=%u\n", list->current_count, list->rows[0].name, list->rows[0].pid, list->rows[0].percent);
	else
		printf("ZMON PROC count=%u top=- pid=0 cpu=0\n", list->current_count);
}

/* Fills a row for a process. */
static void
processes_row_fill(
	struct sm_processes *list,
	struct sm_process_row *row,
	const struct sm_process *process,
	uint64_t used_us,
	uint64_t elapsed_us)
{
	unsigned index;
	int same;

	/* The process and its share of one CPU, rounded. */
	memset(row, 0, sizeof(*row));
	row->pid = process->pid;
	row->started = process->started;
	row->cpu_us = process->cpu_us;
	row->used_us = used_us;
	row->percent = (unsigned)(100.0 * (double)used_us / (double)elapsed_us + 0.5);
	processes_name(row->name, sizeof(row->name), process->name);

	/* The person's own processes may be ended, but not the first one, the monitor or the desktop's own. */
	row->endable = 0;
	if (process->uid != list->uid || process->pid <= 1 || process->pid == list->self)
		return;
	for (index = 0U; index < sizeof(processes_kept) / sizeof(processes_kept[0]); index++) {
		same = strcmp(row->name, processes_kept[index]);
		if (same == 0)
			return;
	}

	/* Succeeded: it may be ended. */
	row->endable = 1;
}

/* Moves the row of the process asked about back to where it was pressed, so that the order cannot move the button. */
static void
processes_row_place(
	struct sm_processes *list)
{
	const struct sm_process_end *end;
	struct sm_process_row asked;
	unsigned index;
	unsigned at;
	unsigned place;

	/* The one question there may be. */
	for (index = 0U; index < SM_PROCESS_ENDS; index++) {
		end = &list->ends[index];
		if (!end->used)
			continue;
		if (end->state != SM_END_ASK && end->state != SM_END_ASK_FORCE)
			continue;

		/* Its row now. */
		for (at = 0U; at < list->row_count; at++) {
			if (list->rows[at].pid == end->pid && list->rows[at].started == end->started)
				break;
		}

		/* Not listed any more. */
		if (at >= list->row_count)
			return;

		/* Where it was pressed, within the rows there are. */
		place = end->row;
		if (place >= list->row_count)
			place = list->row_count - 1U;
		asked = list->rows[at];
		if (place < at)
			memmove(&list->rows[place + 1U], &list->rows[place], (size_t)(at - place) * sizeof(list->rows[0]));
		else
			memmove(&list->rows[at], &list->rows[at + 1U], (size_t)(place - at) * sizeof(list->rows[0]));
		list->rows[place] = asked;
		return;
	}
}

/* Finds the record of a process being ended, or NULL. */
static struct sm_process_end *
processes_end_find(
	struct sm_processes *list,
	int pid,
	uint64_t started)
{
	unsigned index;

	/* The one with its ID and its start. */
	for (index = 0U; index < SM_PROCESS_ENDS; index++) {
		if (list->ends[index].used && list->ends[index].pid == pid && list->ends[index].started == started)
			return &list->ends[index];
	}

	/* It is not being ended. */
	return NULL;
}

/* Gives a free record, or NULL when all are used. */
static struct sm_process_end *
processes_end_new(
	struct sm_processes *list)
{
	unsigned index;

	/* The first free one. */
	for (index = 0U; index < SM_PROCESS_ENDS; index++) {
		if (!list->ends[index].used)
			return &list->ends[index];
	}

	/* All are used. */
	return NULL;
}

/* Ends the question there is: End? goes back to End, Force? to Force. */
static void
processes_ask_drop(
	struct sm_processes *list)
{
	unsigned index;

	/* Each one that asks. */
	for (index = 0U; index < SM_PROCESS_ENDS; index++) {
		if (!list->ends[index].used)
			continue;
		if (list->ends[index].state == SM_END_ASK)
			list->ends[index].used = 0;
		else if (list->ends[index].state == SM_END_ASK_FORCE)
			list->ends[index].state = SM_END_FORCE;
	}
}

/* Gives each row the state of its ending. */
static void
processes_states(
	struct sm_processes *list)
{
	const struct sm_process_end *end;
	unsigned index;

	/* Each row. */
	for (index = 0U; index < list->row_count; index++) {
		end = processes_end_find(list, list->rows[index].pid, list->rows[index].started);
		list->rows[index].state = SM_END_NONE;
		if (end != NULL)
			list->rows[index].state = end->state;
	}
}

/* Sends a signal to the process of a record, after reading it again: another process under its ID gets nothing. */
static void
processes_signal(
	struct sm_processes *list,
	struct sm_process_end *end,
	int number,
	uint64_t now_ms)
{
	struct sm_process process;
	int error;
	int result;
	int same;

	/* Never the first process, a group, or the monitor itself. */
	if (end->pid <= 1 || end->pid == list->self) {
		end->used = 0;
		return;
	}

	/* The process as it is now: gone, or no longer the person's, gets nothing. */
	error = sm_processes_one(list, end->pid, &process);
	if (error != 0) {
		end->used = 0;
		return;
	}

	/* Another process took the ID. */
	same = processes_same(&process, end->started, end->cpu_us);
	if (!same || process.uid != list->uid) {
		printf("ZMON PROC end pid=%d name=%s changed, not signalled\n", end->pid, end->name);
		end->used = 0;
		return;
	}

	/* The signal. */
	error = 0;
	result = kill((pid_t)end->pid, number);
	if (result != 0)
		error = errno;
	printf("ZMON PROC end pid=%d name=%s signal=%d error=%d\n", end->pid, end->name, number, error);
	if (error != 0) {
		processes_note(list, 1, "Could not end %s", end->name);
		end->used = 0;
		return;
	}

	/* Ending: Force is offered if it stays. */
	end->state = SM_END_SENT;
	end->time_ms = now_ms;
}

/* Queues a line for Events (the newest is dropped when the queue is full). */
static void
processes_note(
	struct sm_processes *list,
	int failed,
	const char *format,
	const char *name)
{
	struct sm_process_note *note;

	/* No room: the line is lost, the log has it. */
	if (list->note_count >= SM_PROCESS_NOTES)
		return;

	/* The line and its kind. */
	note = &list->notes[list->note_count];
	list->note_count++;
	(void)snprintf(note->text, sizeof(note->text), format, name);
	note->failed = failed;
}

/* Writes the name shown for a command: without its path, up to 30 characters, bytes the atlas lacks as '?'. */
static void
processes_name(
	char *out,
	size_t size,
	const char *command)
{
	const char *slash;
	const char *start;
	unsigned char byte;
	size_t index;

	/* After the last slash. */
	start = command;
	slash = strrchr(command, '/');
	if (slash != NULL)
		start = slash + 1;

	/* An empty command is the kernel's own. */
	if (*start == '\0')
		start = "kernel";

	/* Printable ASCII as it is, anything else as '?'. */
	for (index = 0U; index + 1U < size && start[index] != '\0'; index++) {
		byte = (unsigned char)start[index];
		out[index] = (char)byte;
		if (byte < 32U || byte > 126U)
			out[index] = '?';
	}

	/* The end of the name. */
	out[index] = '\0';
}

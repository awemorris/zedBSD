/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the System Monitor's process list: the real
 * processes.c over a table of processes of the test's own, with kill()
 * taken over.  The shares and their order, the names, the processes that
 * may not be ended, End asked twice and timed, Force, a process ID taken
 * over by another process (which must get nothing), and the lines for
 * Events.
 *
 * Built and run by monitor-processes-host-test.sh.
 */

#include "processes.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int __wrap_kill(pid_t pid, int number);

/* The person's user ID and the monitor's own process ID in the tests. */
#define TEST_UID	1000U
#define TEST_SELF	50

/* The processes the fake system has (pid 0: an empty slot). */
#define TEST_PROCESSES	32U
static struct sm_process test_table[TEST_PROCESSES];
static unsigned test_cursor;

/* The signals that would have been sent, and what kill() answers. */
static unsigned test_kills;
static pid_t test_killed;
static int test_signal;
static int test_kill_error;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

int
sm_processes_begin(struct sm_processes *list)
{
	(void)list;
	test_cursor = 0U;
	return 0;
}

int
sm_processes_next(struct sm_processes *list, struct sm_process *process)
{
	(void)list;
	while (test_cursor < TEST_PROCESSES && test_table[test_cursor].pid == 0)
		test_cursor++;
	if (test_cursor >= TEST_PROCESSES)
		return ENOENT;
	*process = test_table[test_cursor];
	test_cursor++;
	return 0;
}

void
sm_processes_end(struct sm_processes *list)
{
	(void)list;
}

int
sm_processes_one(struct sm_processes *list, int pid, struct sm_process *process)
{
	unsigned index;

	(void)list;
	for (index = 0U; index < TEST_PROCESSES; index++) {
		if (test_table[index].pid == pid) {
			*process = test_table[index];
			return 0;
		}
	}
	return ENOENT;
}

int
__wrap_kill(pid_t pid, int number)
{
	test_kills++;
	test_killed = pid;
	test_signal = number;
	if (test_kill_error != 0) {
		errno = test_kill_error;
		return -1;
	}
	return 0;
}

/* Counts one check and says a failed one. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	printf("FAIL: %s\n", what);
}

/* Puts a process into the table (or changes the one of its ID). */
static void
test_put(
	int pid,
	uint32_t uid,
	const char *name,
	uint64_t cpu_us)
{
	unsigned index;
	unsigned slot;

	slot = TEST_PROCESSES;
	for (index = 0U; index < TEST_PROCESSES; index++) {
		if (test_table[index].pid == pid) {
			slot = index;
			break;
		}
		if (test_table[index].pid == 0 && slot == TEST_PROCESSES)
			slot = index;
	}
	test_table[slot].pid = pid;
	test_table[slot].uid = uid;
	test_table[slot].started = (uint64_t)pid * 7U;
	test_table[slot].cpu_us = cpu_us;
	(void)snprintf(test_table[slot].name, sizeof(test_table[slot].name), "%s", name);
}

/* Adds CPU time to a process. */
static void
test_use(
	int pid,
	uint64_t used_us)
{
	unsigned index;

	for (index = 0U; index < TEST_PROCESSES; index++) {
		if (test_table[index].pid == pid)
			test_table[index].cpu_us += used_us;
	}
}

/* Removes a process. */
static void
test_drop(
	int pid)
{
	unsigned index;

	for (index = 0U; index < TEST_PROCESSES; index++) {
		if (test_table[index].pid == pid)
			test_table[index].pid = 0;
	}
}

/* The row of a process, or NULL. */
static const struct sm_process_row *
test_row(
	const struct sm_processes *list,
	int pid)
{
	unsigned index;

	for (index = 0U; index < list->row_count; index++) {
		if (list->rows[index].pid == pid)
			return &list->rows[index];
	}
	return NULL;
}

/* Presses the row of a process, as the card's button does. */
static void
test_press(
	struct sm_processes *list,
	int pid,
	uint64_t now_ms)
{
	const struct sm_process_row *row;

	row = test_row(list, pid);
	if (row != NULL)
		sm_processes_press(list, pid, row->started, now_ms);
}

/* The state of a process's row (SM_END_NONE without one). */
static enum sm_end_state
test_state(
	const struct sm_processes *list,
	int pid)
{
	const struct sm_process_row *row;

	row = test_row(list, pid);
	if (row == NULL)
		return SM_END_NONE;
	return row->state;
}

/*
 * A fresh system of a few processes and the list, sampled twice a second
 * apart with what each used in between: 100 a whole core, 101 half, 102
 * half, 103 less than 0.5%, 104 a whole core of another user.
 */
static void
test_start(
	struct sm_processes *list)
{
	memset(test_table, 0, sizeof(test_table));
	test_kills = 0U;
	test_kill_error = 0;
	test_put(100, TEST_UID, "/usr/bin/browser", 5000000U);
	test_put(101, TEST_UID, "a-very-long-program-name-over-thirty", 0U);
	test_put(102, TEST_UID, "na\xc3\xafve", 0U);
	test_put(103, TEST_UID, "idle", 0U);
	test_put(104, 0U, "root-thing", 0U);
	test_put(1, TEST_UID, "init", 0U);
	test_put(TEST_SELF, TEST_UID, "monitor", 0U);
	test_put(105, TEST_UID, "wayland", 0U);
	test_put(106, TEST_UID, "/usr/bin/sessiond", 0U);
	sm_processes_init(list, TEST_UID, TEST_SELF);
	(void)sm_processes_sample(list, 1000000U);
	test_check(!list->measured && list->row_count == 0U, "no rows from the first sample");
	test_use(100, 1000000U);
	test_use(101, 500000U);
	test_use(102, 500000U);
	test_use(103, 4000U);
	test_use(104, 900000U);
	test_use(1, 100000U);
	test_use(TEST_SELF, 100000U);
	test_use(105, 100000U);
	test_use(106, 100000U);
	(void)sm_processes_sample(list, 2000000U);
}

/* Another second in which the same processes use the same again. */
static void
test_again(
	struct sm_processes *list,
	uint64_t now_us)
{
	test_use(100, 1000000U);
	test_use(101, 500000U);
	test_use(102, 500000U);
	test_use(104, 900000U);
	test_use(1, 100000U);
	test_use(TEST_SELF, 100000U);
	test_use(105, 100000U);
	test_use(106, 100000U);
	(void)sm_processes_sample(list, now_us);
}

/* The shares, the order, the names and the processes that may not be ended. */
static void
test_rows(
	void)
{
	struct sm_processes list;
	const struct sm_process_row *row;
	struct sm_process_note note;
	unsigned index;
	int same;

	test_start(&list);
	test_check(list.measured, "rows from the second sample");
	test_check(list.row_count == 8U, "eight rows");
	test_check(list.rows[0].pid == 100 && list.rows[0].percent == 100U, "the busiest first, at 100%");
	same = strcmp(list.rows[0].name, "browser");
	test_check(same == 0, "the name without its path");
	test_check(list.rows[1].pid == 104 && list.rows[1].percent == 90U, "then the next");
	test_check(list.rows[2].pid == 101 && list.rows[3].pid == 102, "the same use: the smaller ID first");
	same = strcmp(list.rows[2].name, "a-very-long-program-name-over-");
	test_check(same == 0, "a name of 30 characters at most");
	same = strcmp(list.rows[3].name, "na??ve");
	test_check(same == 0, "other bytes as question marks");
	row = test_row(&list, 103);
	test_check(row == NULL, "less than 0.5% is not listed");
	test_check(test_row(&list, 100)->endable, "the person's own may be ended");
	test_check(!test_row(&list, 104)->endable, "another user's may not");
	test_check(!test_row(&list, 1)->endable, "nor process 1");
	test_check(!test_row(&list, TEST_SELF)->endable, "nor the monitor");
	test_check(!test_row(&list, 105)->endable, "nor the compositor");
	test_check(!test_row(&list, 106)->endable, "nor sessiond");

	/* A press on a row without a button does nothing. */
	test_press(&list, 104, 100U);
	test_press(&list, 104, 200U);
	test_check(test_kills == 0U && test_state(&list, 104) == SM_END_NONE, "no press on another user's");

	/* A process gone from the system goes from the list. */
	test_drop(101);
	test_again(&list, 3000000U);
	test_check(test_row(&list, 101) == NULL, "a process gone is not listed");
	index = (unsigned)sm_processes_take_note(&list, &note);
	test_check(index == 0U, "and says nothing when not ended by the person");
	sm_processes_release(&list);

	/* More than eight: the eight busiest. */
	test_start(&list);
	for (index = 0U; index < 6U; index++)
		test_put(200 + (int)index, TEST_UID, "more", 0U);
	test_again(&list, 3000000U);
	for (index = 0U; index < 6U; index++)
		test_use(200 + (int)index, 700000U);
	test_again(&list, 4000000U);
	test_check(list.row_count == 8U, "eight rows at most");
	test_check(list.rows[0].pid == 100 && list.rows[1].pid == 104 && list.rows[2].pid == 200, "the busiest of more");
	test_check(test_row(&list, 1) == NULL, "the least busy give way");
	sm_processes_release(&list);

	/* Nothing using the CPU. */
	memset(test_table, 0, sizeof(test_table));
	test_put(100, TEST_UID, "idle", 0U);
	sm_processes_init(&list, TEST_UID, TEST_SELF);
	(void)sm_processes_sample(&list, 1000000U);
	(void)sm_processes_sample(&list, 2000000U);
	test_check(list.measured && list.row_count == 0U, "measured, nothing using the CPU");
	sm_processes_restart(&list);
	test_check(!list.measured, "a new start measures again");
	sm_processes_release(&list);
}

/* End, the second press, the timing, Force and Ended. */
static void
test_end(
	void)
{
	struct sm_processes list;
	struct sm_process_note note;
	int took;
	int same;

	/* One press asks; three seconds later it is End again, and nothing is sent. */
	test_start(&list);
	test_press(&list, 101, 1000U);
	test_check(test_state(&list, 101) == SM_END_ASK, "the first press asks");
	test_check(test_kills == 0U, "and sends nothing");
	(void)sm_processes_tick(&list, 3999U);
	test_check(test_state(&list, 101) == SM_END_ASK, "still asking within 3 seconds");
	(void)sm_processes_tick(&list, 4000U);
	test_check(test_state(&list, 101) == SM_END_NONE, "back after 3 seconds");

	/* Two presses send SIGTERM; five seconds later it offers Force, which asks and sends SIGKILL. */
	test_press(&list, 101, 5000U);
	test_press(&list, 101, 6000U);
	test_check(test_kills == 1U && test_killed == 101 && test_signal == SIGTERM, "the second press sends SIGTERM");
	test_check(test_state(&list, 101) == SM_END_SENT, "the row says Ending");
	test_press(&list, 101, 7000U);
	test_check(test_kills == 1U, "a press while Ending does nothing");
	(void)sm_processes_tick(&list, 10999U);
	test_check(test_state(&list, 101) == SM_END_SENT, "not Force before 5 seconds");
	(void)sm_processes_tick(&list, 11000U);
	test_check(test_state(&list, 101) == SM_END_FORCE, "Force after 5 seconds");
	test_press(&list, 101, 11500U);
	test_check(test_state(&list, 101) == SM_END_ASK_FORCE && test_kills == 1U, "Force asks first");
	(void)sm_processes_tick(&list, 14500U);
	test_check(test_state(&list, 101) == SM_END_FORCE, "Force? goes back to Force");
	test_press(&list, 101, 15000U);
	test_press(&list, 101, 15500U);
	test_check(test_kills == 2U && test_signal == SIGKILL, "the second press of Force sends SIGKILL");

	/* A process that stops using the CPU stays listed while it is being ended. */
	test_again(&list, 3000000U);
	test_again(&list, 4000000U);
	test_check(test_row(&list, 101) != NULL, "the ending process stays listed");

	/* Gone: Events says it ended. */
	test_drop(101);
	test_again(&list, 5000000U);
	took = sm_processes_take_note(&list, &note);
	same = strcmp(note.text, "Ended a-very-long-program-name-over-");
	test_check(took && same == 0 && !note.failed, "Ended is said");
	took = sm_processes_take_note(&list, &note);
	test_check(!took, "and said once");
	sm_processes_release(&list);

	/* A kill refused: Could not end, and End again. */
	test_start(&list);
	test_kill_error = EPERM;
	test_press(&list, 101, 1000U);
	test_press(&list, 101, 1500U);
	took = sm_processes_take_note(&list, &note);
	same = strncmp(note.text, "Could not end ", 14U);
	test_check(took && same == 0 && note.failed, "Could not end is said");
	test_check(test_state(&list, 101) == SM_END_NONE, "and the row is End again");
	sm_processes_release(&list);

	/* A question on another row takes this one's place. */
	test_start(&list);
	test_press(&list, 101, 1000U);
	test_press(&list, 102, 1100U);
	test_check(test_state(&list, 101) == SM_END_NONE && test_state(&list, 102) == SM_END_ASK, "one question at a time");
	sm_processes_release(&list);

	/* The row asked about stays where it was pressed, however the use changes. */
	test_start(&list);
	test_press(&list, 102, 1000U);
	test_check(list.rows[3].pid == 102, "pressed in the fourth row");
	test_use(102, 900000U);
	test_again(&list, 3000000U);
	test_check(list.rows[3].pid == 102 && list.rows[3].state == SM_END_ASK, "it stays there while asking");
	sm_processes_release(&list);
}

/* A process ID another process has taken gets no signal. */
static void
test_reuse(
	void)
{
	struct sm_processes list;
	unsigned index;

	/* Another start time under the same ID, between the presses. */
	test_start(&list);
	test_press(&list, 101, 1000U);
	for (index = 0U; index < TEST_PROCESSES; index++) {
		if (test_table[index].pid == 101)
			test_table[index].started = 9999U;
	}
	test_press(&list, 101, 1500U);
	test_check(test_kills == 0U, "a new start under the ID gets nothing");
	sm_processes_release(&list);

	/* The same start but less CPU time used (a system without start times). */
	test_start(&list);
	test_press(&list, 101, 1000U);
	test_put(101, TEST_UID, "a-very-long-program-name-over-thirty", 1U);
	for (index = 0U; index < TEST_PROCESSES; index++) {
		if (test_table[index].pid == 101)
			test_table[index].started = 101U * 7U;
	}
	test_press(&list, 101, 1500U);
	test_check(test_kills == 0U, "less CPU time under the ID gets nothing");
	sm_processes_release(&list);

	/* Another user's process under the ID. */
	test_start(&list);
	test_press(&list, 101, 1000U);
	for (index = 0U; index < TEST_PROCESSES; index++) {
		if (test_table[index].pid == 101)
			test_table[index].uid = 0U;
	}
	test_press(&list, 101, 1500U);
	test_check(test_kills == 0U, "another user's under the ID gets nothing");
	sm_processes_release(&list);

	/* Gone before the second press. */
	test_start(&list);
	test_press(&list, 101, 1000U);
	test_drop(101);
	test_press(&list, 101, 1500U);
	test_check(test_kills == 0U, "a process gone gets nothing");
	sm_processes_release(&list);
}

int
main(
	void)
{
	test_rows();
	test_end();
	test_reuse();
	if (test_failures != 0U) {
		printf("monitor-processes-host-test: FAIL (%u of %u)\n", test_failures, test_checks);
		return 1;
	}
	printf("monitor-processes-host-test: PASS (%u checks)\n", test_checks);
	return 0;
}

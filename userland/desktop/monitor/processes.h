/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The processes that use the CPU, listed on the CPU's card, and ending one
 * of them: the samples and what they make (processes.c), and the reading of
 * the system's processes, one file for each system (processes-zedbsd.c,
 * processes-linux.c, processes-freebsd.c).  Nothing here touches Wayland or
 * Vulkan, so that the host test builds it with a reader of its own.
 */

#ifndef MONITOR_PROCESSES_H
#define MONITOR_PROCESSES_H

#include <stddef.h>
#include <stdint.h>

/* The longest command a reader gives, with its NUL, and the longest name shown (30 characters). */
#define SM_PROCESS_NAME_MAX	64U
#define SM_PROCESS_SHOWN_MAX	31U

/* The most processes one sample takes, the most rows listed, the most processes being ended, and the most lines kept for Events. */
#define SM_PROCESSES_MAX	4096U
#define SM_PROCESS_ROWS		8U
#define SM_PROCESS_ENDS		16U
#define SM_PROCESS_NOTES	4U

/*
 * A process as a reader gives it.  started tells two processes with the
 * same ID apart (the time it started, or a value of the system's that does
 * not change while it runs), and cpu_us is the CPU time it has used.
 */
struct sm_process {
	int pid;
	uint32_t uid;
	uint64_t started;
	uint64_t cpu_us;
	char name[SM_PROCESS_NAME_MAX];
};

/* How far a row's ending has gone: its button says End, End?, Ending, Force or Force?. */
enum sm_end_state {
	SM_END_NONE,
	SM_END_ASK,
	SM_END_SENT,
	SM_END_FORCE,
	SM_END_ASK_FORCE
};

/* One row of the list: the process, its share of one CPU in percent, whether the person may end it, and how far that has gone. */
struct sm_process_row {
	int pid;
	uint64_t started;
	uint64_t cpu_us;
	uint64_t used_us;
	unsigned percent;
	int endable;
	enum sm_end_state state;
	char name[SM_PROCESS_SHOWN_MAX];
};

/*
 * A process the person is ending, from the first press of its End until it
 * has gone: kept by its ID and started, so that no other process takes it
 * over.  time_ms is when the state was entered, and row where the list
 * showed it when it was pressed (the list keeps it there while it asks).
 */
struct sm_process_end {
	int used;
	int pid;
	uint64_t started;
	uint64_t cpu_us;
	uint64_t time_ms;
	enum sm_end_state state;
	unsigned row;
	char name[SM_PROCESS_SHOWN_MAX];
};

/* A line for the Events strip, and whether it says a failure. */
struct sm_process_note {
	char text[80];
	int failed;
};

/* A button drawn on the card and the process it ends (in the window's pixels). */
struct sm_process_button {
	float x;
	float y;
	float width;
	float height;
	int pid;
	uint64_t started;
};

/*
 * The list's state: the reader's handles and place, the person's own user and process
 * ID, the last two samples sorted by ID, the rows made of them, the
 * processes being ended, the lines waiting for Events, and what the card
 * drew and was pressed.  listed is set while the card may show the list
 * (the system's source, a running clock and a reader that works), measured
 * once two samples made rows.  The arrays of the samples are made at the
 * first one and kept.
 */
struct sm_processes {
	int descriptor;
	int cursor;
	void *directory;
	uint32_t uid;
	int self;
	struct sm_process *current;
	struct sm_process *previous;
	unsigned current_count;
	unsigned previous_count;
	uint64_t sampled_us;
	int have_previous;
	int measured;
	int listed;
	int unavailable;
	int truncated_said;
	struct sm_process_row rows[SM_PROCESS_ROWS];
	unsigned row_count;
	struct sm_process_end ends[SM_PROCESS_ENDS];
	struct sm_process_note notes[SM_PROCESS_NOTES];
	unsigned note_count;
	struct sm_process_button buttons[SM_PROCESS_ROWS];
	unsigned button_count;
	int pressed;
	int pressed_pid;
	uint64_t pressed_started;
};

/* processes.c */
void sm_processes_init(struct sm_processes *list, uint32_t uid, int self);
void sm_processes_release(struct sm_processes *list);
void sm_processes_restart(struct sm_processes *list);
int sm_processes_sample(struct sm_processes *list, uint64_t now_us);
void sm_processes_press(struct sm_processes *list, int pid, uint64_t started, uint64_t now_ms);
int sm_processes_tick(struct sm_processes *list, uint64_t now_ms);
int sm_processes_take_note(struct sm_processes *list, struct sm_process_note *note);

/*
 * The reader of the system (processes-*.c).  begin starts a pass over the
 * processes, next gives each in turn (0, ENOENT at the end, or an errno
 * value), end closes the pass, and one reads a single process by its ID
 * (0, ENOENT when there is none, or an errno value).
 */
int sm_processes_begin(struct sm_processes *list);
int sm_processes_next(struct sm_processes *list, struct sm_process *process);
void sm_processes_end(struct sm_processes *list);
int sm_processes_one(struct sm_processes *list, int pid, struct sm_process *process);

#endif
